#include "rurifs/udf/reclaim_candidates.hpp"

#include <algorithm>

namespace rurifs {
namespace {

constexpr std::uint32_t kBitsPerByte = 8;

bool is_bit_set(std::span<const std::byte> bitmap, std::uint32_t block) {
  return ((std::to_integer<std::uint32_t>(bitmap[block / kBitsPerByte]) >> (block % kBitsPerByte)) &
          1U) != 0;
}

void append_block(std::vector<BlockRange>& ranges, std::uint32_t block) {
  if (!ranges.empty() && ranges.back().first_block + ranges.back().block_count == block) {
    ++ranges.back().block_count;
    return;
  }
  ranges.push_back(BlockRange{.first_block = block, .block_count = 1});
}

}  // namespace

bool BlockCandidates::empty() const noexcept { return physical.empty() && metadata.empty(); }

void CandidateSet::add(const BlockCandidates& blocks) {
  for (const BlockRange& range : blocks.physical) {
    physical_.add(range);
  }
  for (const BlockRange& range : blocks.metadata) {
    metadata_.add(range);
  }
}

void CandidateSet::remove(const BlockCandidates& blocks) {
  for (const BlockRange& range : blocks.physical) {
    physical_.remove(range);
  }
  for (const BlockRange& range : blocks.metadata) {
    metadata_.remove(range);
  }
}

BlockCandidates CandidateSet::blocks() const {
  return BlockCandidates{.physical = physical_.ranges(), .metadata = metadata_.ranges()};
}

RecordedBitmap::RecordedBitmap(const FreeSpaceMap& map)
    : bitmap_(map.to_bitmap()), block_count_(map.block_count()) {}

bool RecordedBitmap::is_free(std::uint32_t block) const noexcept {
  return block >= block_count_ || is_bit_set(bitmap_, block);
}

BitmapChange RecordedBitmap::compare(std::span<const std::byte> bitmap,
                                     const BlockRange& range) const {
  BitmapChange change;
  for (std::uint32_t index = 0; index < range.block_count; ++index) {
    const std::uint32_t block = range.first_block + index;
    const bool was_free = is_free(block);
    if (was_free == is_bit_set(bitmap, block)) {
      continue;
    }
    append_block(was_free ? change.used : change.freed, block);
  }
  return change;
}

void RecordedBitmap::assign(std::span<const std::byte> bitmap, const BlockRange& range) {
  const std::uint32_t end = range.first_block + range.block_count;
  if (end > block_count_) {
    // 足りないビットは、伸ばした分と同じく空きにしておく
    const std::uint32_t old_count = block_count_;
    bitmap_.resize((std::size_t{end} + kBitsPerByte - 1) / kBitsPerByte);
    for (std::uint32_t block = old_count; block < end; ++block) {
      bitmap_[block / kBitsPerByte] |= static_cast<std::byte>(1U << (block % kBitsPerByte));
    }
    block_count_ = end;
  }
  for (std::uint32_t index = 0; index < range.block_count; ++index) {
    const std::uint32_t block = range.first_block + index;
    const auto bit = static_cast<std::byte>(1U << (block % kBitsPerByte));
    std::byte& target = bitmap_[block / kBitsPerByte];
    target = is_bit_set(bitmap, block) ? (target | bit) : (target & ~bit);
  }
}

ReferenceFilter::ReferenceFilter(const BlockCandidates& candidates, PartitionRef physical,
                                 PartitionRef metadata)
    : physical_(physical), metadata_(metadata) {
  candidates_.add(candidates);
}

void ReferenceFilter::mark(const LogicalBlockAddress& first, std::uint32_t block_count) {
  const std::vector<BlockRange> range{
      BlockRange{.first_block = first.logical_block_number, .block_count = block_count}};
  if (first.partition_reference_number == physical_) {
    candidates_.remove(BlockCandidates{.physical = range, .metadata = {}});
  } else if (first.partition_reference_number == metadata_) {
    candidates_.remove(BlockCandidates{.physical = {}, .metadata = range});
  }
}

BlockCandidates ReferenceFilter::unreferenced() const { return candidates_.blocks(); }

}  // namespace rurifs
