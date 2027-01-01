#include "rurifs/udf/free_space.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"

namespace rurifs {

namespace {

constexpr std::uint32_t kBitsPerByte = 8;

[[nodiscard]] bool is_bit_set(std::span<const std::byte> bitmap, std::uint64_t block) noexcept {
  const std::uint64_t index = block / kBitsPerByte;
  if (index >= bitmap.size()) {
    return false;
  }
  const auto bit = static_cast<unsigned>(block % kBitsPerByte);
  return (std::to_integer<unsigned>(bitmap[index]) >> bit & 1U) != 0;
}

constexpr std::uint32_t kBitsPerWord = 32;
constexpr std::uint64_t kManyGapBlocks = 512;
constexpr int kHalfFreeBlocks = 16;

[[nodiscard]] std::size_t words_for(std::uint64_t blocks) noexcept {
  return static_cast<std::size_t>((blocks + kBitsPerWord - 1) / kBitsPerWord);
}

// ブロックの範囲のうち、1 語に入る部分
struct WordPart {
  std::size_t word = 0;
  std::uint32_t mask = 0;
  std::uint64_t end = 0;
};

// `block` から始まり、`end` を越えない、1 語の部分
[[nodiscard]] WordPart part_at(std::uint64_t block, std::uint64_t end) noexcept {
  const std::uint64_t word_end = ((block / kBitsPerWord) + 1) * kBitsPerWord;
  const std::uint64_t part_end = std::min(end, word_end);
  const auto count = static_cast<std::uint32_t>(part_end - block);
  const auto low = static_cast<std::uint32_t>((std::uint64_t{1} << count) - 1);
  return WordPart{.word = static_cast<std::size_t>(block / kBitsPerWord),
                  .mask = low << (block % kBitsPerWord),
                  .end = part_end};
}

[[nodiscard]] std::uint64_t first_missing_block(const WordPart& part, std::uint32_t bits) noexcept {
  return (std::uint64_t{part.word} * kBitsPerWord) +
         static_cast<std::uint64_t>(std::countr_zero(part.mask & ~bits));
}

[[nodiscard]] std::uint64_t positions_past(std::uint64_t start, std::uint64_t wanted,
                                           std::uint64_t used,
                                           AllocationDirection direction) noexcept {
  if (direction == AllocationDirection::kForward) {
    return ((used - start) / kLogicalBlocksPerEccBlock) + 1;
  }
  return (start + wanted - used + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock;
}

void add_ecc_block(std::vector<DataRun>& runs, std::size_t span_begin, std::uint64_t start,
                   AllocationDirection direction) {
  const auto first_block = static_cast<std::uint32_t>(start);
  if (runs.size() > span_begin) {
    DataRun& last = runs.back();
    if (direction == AllocationDirection::kForward &&
        last.first_block + (last.ecc_blocks * kLogicalBlocksPerEccBlock) == first_block) {
      ++last.ecc_blocks;
      return;
    }
    if (direction == AllocationDirection::kBackward &&
        first_block + kLogicalBlocksPerEccBlock == last.first_block) {
      last.first_block = first_block;
      ++last.ecc_blocks;
      return;
    }
  }
  runs.push_back(DataRun{.first_block = first_block, .ecc_blocks = 1});
}

[[nodiscard]] std::optional<std::uint64_t> first_marked(std::span<const BlockBits> words,
                                                        std::uint64_t first_block,
                                                        std::uint64_t block_count) noexcept {
  const std::uint64_t end = first_block + block_count;
  for (std::uint64_t block = first_block; block < end;) {
    const WordPart part = part_at(block, end);
    const std::uint32_t marked = words[part.word].load() & part.mask;
    if (marked != 0) {
      return (std::uint64_t{part.word} * kBitsPerWord) +
             static_cast<std::uint64_t>(std::countr_zero(marked));
    }
    block = part.end;
  }
  return std::nullopt;
}

void set_blocks(std::span<BlockBits> words, std::uint64_t first_block,
                std::uint64_t block_count) noexcept {
  const std::uint64_t end = first_block + block_count;
  for (std::uint64_t block = first_block; block < end;) {
    const WordPart part = part_at(block, end);
    words[part.word].set(part.mask);
    block = part.end;
  }
}

}  // namespace

std::optional<std::uint64_t> take_blocks(std::span<BlockBits> words, std::uint64_t first_block,
                                         std::uint64_t block_count) noexcept {
  const std::uint64_t end = first_block + block_count;
  for (std::uint64_t block = first_block; block < end;) {
    const WordPart part = part_at(block, end);
    const std::uint32_t taken = words[part.word].take(part.mask);
    if (taken != part.mask) {
      words[part.word].set(taken);
      set_blocks(words, first_block, block - first_block);
      return first_missing_block(part, taken);
    }
    block = part.end;
  }
  return std::nullopt;
}

FreeSpaceMap::FreeSpaceMap(std::span<const std::byte> bitmap, std::uint32_t block_count,
                           std::vector<FreeSpaceSpan> spans)
    : words_(words_for(block_count)),
      avoided_(words_for(block_count)),
      block_count_(block_count),
      spans_(std::move(spans)) {
  for (std::uint64_t block = 0; block < block_count; ++block) {
    if (is_bit_set(bitmap, block)) {
      set_blocks(words_, block, 1);
    }
  }
}

std::uint64_t FreeSpaceMap::free_ecc_blocks() const noexcept {
  std::uint64_t count = 0;
  for (const FreeSpaceSpan& span : spans_) {
    const std::uint64_t first = first_ecc_block_in(span);
    const std::uint64_t positions = positions_in(span, kLogicalBlocksPerEccBlock);
    for (std::uint64_t index = 0; index < positions; ++index) {
      if (!first_used_block(first + (index * kLogicalBlocksPerEccBlock), kLogicalBlocksPerEccBlock)
               .has_value()) {
        ++count;
      }
    }
  }
  return count;
}

std::uint32_t FreeSpaceMap::free_mask(std::uint32_t first_block) const noexcept {
  const std::size_t word = first_block / kBitsPerWord;
  std::uint64_t bits = 0;
  if (word < words_.size()) {
    bits = words_[word].load();
  }
  if (word + 1 < words_.size()) {
    bits |= std::uint64_t{words_[word + 1].load()} << kBitsPerWord;
  }
  return static_cast<std::uint32_t>(bits >> (first_block % kBitsPerWord));
}

std::uint64_t FreeSpaceMap::free_blocks() const noexcept {
  std::uint64_t count = 0;
  for (const BlockBits& word : words_) {
    count += static_cast<std::uint64_t>(std::popcount(word.load()));
  }
  return count;
}

std::uint32_t FreeSpaceMap::block_count() const noexcept { return block_count_; }

std::vector<PartialEccBlock> FreeSpaceMap::ecc_blocks() const {
  std::vector<PartialEccBlock> blocks;
  for (const FreeSpaceSpan& span : spans_) {
    const std::uint64_t first = first_ecc_block_in(span);
    const std::uint64_t positions = positions_in(span, kLogicalBlocksPerEccBlock);
    for (std::uint64_t index = 0; index < positions; ++index) {
      const auto start = static_cast<std::uint32_t>(first + (index * kLogicalBlocksPerEccBlock));
      blocks.push_back(PartialEccBlock{.first_block = start, .free_mask = free_mask(start)});
    }
  }
  return blocks;
}

GapUsage FreeSpaceMap::gap_usage() const {
  GapUsage usage;
  for (const PartialEccBlock& block : ecc_blocks()) {
    if (block.free_mask != kAllBlocksFree) {
      ++usage.used_ecc_blocks;
      usage.free_blocks += static_cast<std::uint64_t>(std::popcount(block.free_mask));
    }
  }
  return usage;
}

bool FreeSpaceMap::has_many_gaps() const {
  const GapUsage usage = gap_usage();
  return usage.free_blocks > kManyGapBlocks &&
         usage.free_blocks * 2 >= usage.used_ecc_blocks * kLogicalBlocksPerEccBlock;
}

std::vector<PartialEccBlock> FreeSpaceMap::half_free_ecc_blocks() const {
  std::vector<PartialEccBlock> blocks = ecc_blocks();
  std::erase_if(blocks, [](const PartialEccBlock& block) {
    return block.free_mask == kAllBlocksFree || std::popcount(block.free_mask) < kHalfFreeBlocks;
  });
  std::ranges::stable_sort(blocks, std::ranges::greater{}, [](const PartialEccBlock& block) {
    return std::popcount(block.free_mask);
  });
  return blocks;
}

bool FreeSpaceMap::is_placeable(std::uint64_t start, std::uint64_t wanted, std::uint64_t alignment,
                                const AllocationWindow& window) noexcept {
  if (start < window.first_block || start + wanted > window.end_block) {
    return false;
  }
  return start % alignment == 0;
}

std::uint64_t FreeSpaceMap::positions_in(const FreeSpaceSpan& span,
                                         std::uint64_t wanted) const noexcept {
  const std::uint64_t first = first_ecc_block_in(span);
  const std::uint64_t end =
      std::min<std::uint64_t>(std::uint64_t{span.first_block} + span.block_count, block_count_);
  if (first + wanted > end) {
    return 0;
  }
  return ((end - wanted - first) / kLogicalBlocksPerEccBlock) + 1;
}

std::optional<std::uint64_t> FreeSpaceMap::take_if_free(std::uint64_t start, std::uint64_t wanted,
                                                        bool includes_avoided) noexcept {
  const std::optional<std::uint64_t> used = first_used_block(start, wanted);
  if (used.has_value()) {
    return used;
  }
  if (!includes_avoided) {
    const std::optional<std::uint64_t> avoided = first_marked(avoided_, start, wanted);
    if (avoided.has_value()) {
      return avoided;
    }
  }
  return take_blocks(words_, start, wanted);
}

std::optional<std::uint64_t> FreeSpaceMap::take_in_span(const FreeSpaceSpan& span,
                                                        std::uint64_t wanted,
                                                        std::uint64_t alignment,
                                                        const AllocationWindow& window) noexcept {
  const std::uint64_t first = first_ecc_block_in(span);
  const std::uint64_t positions = positions_in(span, wanted);
  std::uint64_t index = 0;
  while (index < positions) {
    const std::uint64_t step =
        window.direction == AllocationDirection::kForward ? index : positions - 1 - index;
    const std::uint64_t start = first + (step * kLogicalBlocksPerEccBlock);
    if (!is_placeable(start, wanted, alignment, window)) {
      ++index;
      continue;
    }
    const std::optional<std::uint64_t> used = take_if_free(start, wanted, window.includes_avoided);
    if (!used.has_value()) {
      return start;
    }
    index += positions_past(start, wanted, *used, window.direction);
  }
  return std::nullopt;
}

std::uint32_t FreeSpaceMap::take_scattered_in_span(const FreeSpaceSpan& span,
                                                   std::uint32_t ecc_blocks,
                                                   const AllocationWindow& window,
                                                   std::vector<DataRun>& runs) {
  const std::uint64_t first = first_ecc_block_in(span);
  const std::uint64_t positions = positions_in(span, kLogicalBlocksPerEccBlock);
  const std::size_t span_begin = runs.size();
  std::uint32_t taken = 0;
  for (std::uint64_t index = 0; index < positions && taken < ecc_blocks; ++index) {
    const std::uint64_t step =
        window.direction == AllocationDirection::kForward ? index : positions - 1 - index;
    const std::uint64_t start = first + (step * kLogicalBlocksPerEccBlock);
    if (!is_placeable(start, kLogicalBlocksPerEccBlock, 1, window) ||
        take_if_free(start, kLogicalBlocksPerEccBlock, window.includes_avoided).has_value()) {
      continue;
    }
    add_ecc_block(runs, span_begin, start, window.direction);
    ++taken;
  }
  return taken;
}

std::uint32_t FreeSpaceMap::allocate_scattered(std::uint32_t ecc_blocks,
                                               const AllocationWindow& window,
                                               std::vector<DataRun>& runs) {
  std::uint32_t taken = 0;
  for (std::size_t index = 0; index < spans_.size(); ++index) {
    const std::size_t position =
        window.direction == AllocationDirection::kForward ? index : spans_.size() - 1 - index;
    taken += take_scattered_in_span(spans_[position], ecc_blocks - taken, window, runs);
  }
  return taken;
}

std::optional<std::uint32_t> FreeSpaceMap::allocate(std::uint32_t ecc_blocks,
                                                    std::uint32_t alignment_blocks,
                                                    const AllocationWindow& window) {
  const std::uint64_t alignment = std::max<std::uint64_t>(alignment_blocks, 1);
  const std::uint64_t wanted = std::uint64_t{ecc_blocks} * kLogicalBlocksPerEccBlock;
  for (std::size_t index = 0; index < spans_.size(); ++index) {
    const std::size_t position =
        window.direction == AllocationDirection::kForward ? index : spans_.size() - 1 - index;
    const std::optional<std::uint64_t> start =
        take_in_span(spans_[position], wanted, alignment, window);
    if (start.has_value()) {
      return static_cast<std::uint32_t>(*start);
    }
  }
  return std::nullopt;
}

void FreeSpaceMap::append_span(const FreeSpaceSpan& span) {
  block_count_ = std::max(block_count_, span.first_block + span.block_count);
  words_.resize(std::max(words_.size(), words_for(block_count_)));
  avoided_.resize(words_.size());
  set_blocks(words_, span.first_block, span.block_count);
  spans_.push_back(span);
}

std::optional<Lba> FreeSpaceMap::lba_of(std::uint32_t block) const noexcept {
  for (const FreeSpaceSpan& span : spans_) {
    if (block >= span.first_block && block - span.first_block < span.block_count) {
      return span.first_lba + (block - span.first_block);
    }
  }
  return std::nullopt;
}

std::vector<std::byte> FreeSpaceMap::to_bitmap() const {
  constexpr std::size_t kBytesPerWord = kBitsPerWord / kBitsPerByte;
  std::vector<std::byte> bitmap((std::size_t{block_count_} + kBitsPerByte - 1) / kBitsPerByte);
  for (std::size_t index = 0; index < bitmap.size(); ++index) {
    const std::uint32_t bits = words_[index / kBytesPerWord].load();
    bitmap[index] =
        static_cast<std::byte>((bits >> (index % kBytesPerWord * kBitsPerByte)) & 0xFFU);
  }
  return bitmap;
}

std::span<const FreeSpaceSpan> FreeSpaceMap::spans() const noexcept { return spans_; }

void FreeSpaceMap::release(std::uint32_t first_block, std::uint32_t block_count) {
  const std::uint64_t end =
      std::min<std::uint64_t>(std::uint64_t{first_block} + block_count, block_count_);
  if (first_block < end) {
    set_blocks(words_, first_block, end - first_block);
  }
}

void FreeSpaceMap::mark_used(std::uint32_t first_block, std::uint32_t block_count) noexcept {
  const std::uint64_t end = std::uint64_t{first_block} + block_count;
  for (std::uint64_t block = first_block; block < end;) {
    const WordPart part = part_at(block, end);
    static_cast<void>(words_[part.word].take(part.mask));
    block = part.end;
  }
}

void FreeSpaceMap::avoid(std::uint32_t first_block, std::uint32_t block_count) noexcept {
  set_blocks(avoided_, first_block, block_count);
}

bool FreeSpaceMap::is_avoided(std::uint32_t first_block, std::uint32_t block_count) const noexcept {
  return first_marked(avoided_, first_block, block_count).has_value();
}

std::uint64_t FreeSpaceMap::first_ecc_block_in(const FreeSpaceSpan& span) noexcept {
  const std::uint64_t misalignment = span.first_lba % kLogicalBlocksPerEccBlock;
  const std::uint64_t offset =
      (kLogicalBlocksPerEccBlock - misalignment) % kLogicalBlocksPerEccBlock;
  return std::uint64_t{span.first_block} + offset;
}

std::optional<std::uint64_t> FreeSpaceMap::first_used_block(
    std::uint64_t first_block, std::uint64_t block_count) const noexcept {
  const std::uint64_t end = first_block + block_count;
  for (std::uint64_t block = first_block; block < end;) {
    const WordPart part = part_at(block, end);
    const std::uint32_t bits = words_[part.word].load();
    if ((bits & part.mask) != part.mask) {
      return first_missing_block(part, bits);
    }
    block = part.end;
  }
  return std::nullopt;
}

std::vector<FreeSpaceSpan> spans_of(std::span<const MetadataPartition::PhysicalRun> runs) {
  std::vector<FreeSpaceSpan> spans;
  for (const MetadataPartition::PhysicalRun& run : runs) {
    if (run.kind == ExtentKind::kNotAllocated) {
      continue;
    }
    spans.push_back(FreeSpaceSpan{
        .first_block = static_cast<std::uint32_t>(run.file_offset / kLogicalBlockSize),
        .block_count =
            static_cast<std::uint32_t>((run.length + kLogicalBlockSize - 1) / kLogicalBlockSize),
        .first_lba = run.physical_start});
  }
  return spans;
}

FreeSpace write_once_free_space_of(std::span<const MetadataPartition::PhysicalRun> metadata_runs,
                                   Lba partition_start, std::uint32_t partition_blocks) {
  std::vector<FreeSpaceSpan> metadata_spans = spans_of(metadata_runs);
  std::uint32_t metadata_blocks = 0;
  for (const FreeSpaceSpan& span : metadata_spans) {
    metadata_blocks = std::max(metadata_blocks, span.first_block + span.block_count);
  }
  return FreeSpace{.physical = FreeSpaceMap({}, partition_blocks,
                                            {FreeSpaceSpan{.first_block = 0,
                                                           .block_count = partition_blocks,
                                                           .first_lba = partition_start}}),
                   .metadata = FreeSpaceMap({}, metadata_blocks, std::move(metadata_spans)),
                   .metadata_last_lba = metadata_last_lba_of(metadata_runs).value_or(0)};
}

std::optional<Lba> metadata_last_lba_of(
    std::span<const MetadataPartition::PhysicalRun> metadata_runs) noexcept {
  std::optional<Lba> last;
  for (const MetadataPartition::PhysicalRun& run : metadata_runs) {
    if (run.kind == ExtentKind::kNotAllocated) {
      continue;
    }
    last = run.physical_start + ((run.length + kLogicalBlockSize - 1) / kLogicalBlockSize) - 1;
  }
  return last;
}

std::optional<std::uint32_t> first_free_run(std::uint32_t free_mask,
                                            std::uint32_t blocks) noexcept {
  if (blocks > kLogicalBlocksPerEccBlock) {
    return std::nullopt;
  }
  // starts のビットは、そこから続けて空いているブロックがそこまでの長さだけある位置
  std::uint32_t starts = free_mask;
  for (std::uint32_t length = 1; length < blocks; ++length) {
    starts &= free_mask >> length;
  }
  if (starts == 0) {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(std::countr_zero(starts));
}

std::size_t rewrite_runs(const std::set<std::uint64_t>& ecc_blocks,
                         std::uint32_t run_ecc_blocks) noexcept {
  std::size_t runs = 0;
  std::uint64_t previous = 0;
  std::uint32_t length = 0;
  for (const std::uint64_t block : ecc_blocks) {
    if (length == 0 || block != previous + 1 || length >= run_ecc_blocks) {
      ++runs;
      length = 0;
    }
    ++length;
    previous = block;
  }
  return runs;
}

}  // namespace rurifs
