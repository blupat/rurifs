#include "rurifs/block/metadata_prefetcher.hpp"

#include <algorithm>
#include <atomic>
#include <utility>

#include "rurifs/device/sense_data.hpp"

namespace rurifs {
namespace {

std::vector<Chunk> to_sorted_chunks(std::span<const PhysicalExtent> extents) {
  std::vector<Chunk> regions;
  regions.reserve(extents.size());
  for (const PhysicalExtent& extent : extents) {
    regions.push_back(Chunk{.start_lba = extent.start_lba, .block_count = extent.block_count});
  }
  std::ranges::sort(regions, {}, &Chunk::start_lba);
  return regions;
}

std::vector<Chunk> coalesce(const std::vector<Chunk>& regions, std::uint64_t slack) {
  std::vector<Chunk> merged;
  for (const Chunk& region : regions) {
    if (merged.empty()) {
      merged.push_back(region);
      continue;
    }
    Chunk& last = merged.back();
    const std::uint64_t last_end = last.start_lba + last.block_count;
    if (region.start_lba > last_end + slack) {
      merged.push_back(region);
      continue;
    }
    const std::uint64_t end = std::max(last_end, region.start_lba + region.block_count);
    last.block_count = end - last.start_lba;
  }
  return merged;
}

std::vector<Chunk> clip_to_recorded(const std::vector<Chunk>& regions,
                                    const RecordedRangeMap& range) {
  std::vector<Chunk> clipped;
  clipped.reserve(regions.size());
  for (const Chunk& region : regions) {
    const std::vector<Chunk> parts = range.recorded_parts(region);
    clipped.insert(clipped.end(), parts.begin(), parts.end());
  }
  return clipped;
}

void append_aligned_chunks(const Chunk& region, std::uint64_t chunk_blocks,
                           std::vector<Chunk>& out) {
  constexpr std::uint64_t kEccBlocks = kLogicalBlocksPerEccBlock;
  const std::uint64_t start = (region.start_lba / kEccBlocks) * kEccBlocks;
  const std::uint64_t last = region.start_lba + region.block_count;
  const std::uint64_t end = ((last + kEccBlocks - 1) / kEccBlocks) * kEccBlocks;

  for (std::uint64_t lba = start; lba < end; lba += chunk_blocks) {
    out.push_back(Chunk{.start_lba = lba, .block_count = std::min(chunk_blocks, end - lba)});
  }
}

std::uint64_t total_bytes(const std::vector<Chunk>& regions) {
  std::uint64_t total = 0;
  for (const Chunk& region : regions) {
    total += region.byte_length();
  }
  return total;
}

void set_counter(std::atomic<std::uint64_t>& counter, std::uint64_t value) noexcept {
  counter.store(value, std::memory_order_relaxed);
}

std::vector<Chunk> align_to_ecc(const std::vector<Chunk>& regions) {
  constexpr std::uint64_t kEccBlocks = kLogicalBlocksPerEccBlock;
  std::vector<Chunk> aligned;
  aligned.reserve(regions.size());
  for (const Chunk& region : regions) {
    const std::uint64_t start = (region.start_lba / kEccBlocks) * kEccBlocks;
    const std::uint64_t last = region.start_lba + region.block_count;
    const std::uint64_t end = ((last + kEccBlocks - 1) / kEccBlocks) * kEccBlocks;
    aligned.push_back(Chunk{.start_lba = start, .block_count = end - start});
  }
  return aligned;
}

std::span<std::byte> part_of(std::span<std::byte> whole_bytes, const Chunk& whole,
                             const Chunk& part) {
  return whole_bytes.subspan((part.start_lba - whole.start_lba) * kLogicalBlockSize,
                             part.block_count * kLogicalBlockSize);
}

bool is_unreadable_block_error(const Error& error) noexcept {
  if (!error.sense.has_value()) {
    return false;
  }
  return is_unreadable_block(*error.sense);
}

}  // namespace

void ChunkStore::insert(const Chunk& chunk, std::vector<std::byte> bytes) {
  entries_.push_back(Entry{.chunk = chunk, .bytes = std::move(bytes)});
}

std::span<const std::byte> ChunkStore::bytes(Lba lba, std::uint64_t block_count) const noexcept {
  for (const Entry& entry : entries_) {
    const std::uint64_t end = entry.chunk.start_lba + entry.chunk.block_count;
    if (lba < entry.chunk.start_lba || lba + block_count > end) {
      continue;
    }
    const std::size_t offset = (lba - entry.chunk.start_lba) * kLogicalBlockSize;
    return std::span<const std::byte>{entry.bytes}.subspan(offset, block_count * kLogicalBlockSize);
  }
  return {};
}

std::vector<std::byte> ChunkStore::copy_blocks(std::span<const PhysicalExtent> extents) const {
  std::vector<std::byte> copied;
  for (const PhysicalExtent& extent : extents) {
    for (std::uint64_t index = 0; index < extent.block_count; ++index) {
      const std::span<const std::byte> block = bytes(extent.start_lba + index, 1);
      if (block.empty()) {
        return {};
      }
      copied.insert(copied.end(), block.begin(), block.end());
    }
  }
  return copied;
}

MetadataPrefetcher::MetadataPrefetcher(DeviceIoLock& lock, const RecordedRangeMap& range,
                                       RetryingBlockReader& reader, Statistics& statistics,
                                       ChunkSize chunk, TransferUnit transfer) noexcept
    : lock_(lock),
      range_(range),
      reader_(reader),
      statistics_(statistics),
      chunk_(chunk),
      transfer_(transfer) {}

std::vector<Chunk> MetadataPrefetcher::plan(std::span<const PhysicalExtent> extents) const {
  const std::uint64_t chunk_blocks = chunk_.bytes() / kLogicalBlockSize;

  const std::vector<Chunk> normalized = coalesce(to_sorted_chunks(extents), 0);

  // 隙間が C 未満なら不要領域ごと連結する。シーク 1 回の削減が余分な読み出しより安い。
  const std::vector<Chunk> absorbed = coalesce(normalized, chunk_blocks - 1);
  const std::vector<Chunk> clipped = clip_to_recorded(absorbed, range_);

  std::vector<Chunk> chunks;
  for (const Chunk& region : clipped) {
    append_aligned_chunks(region, chunk_blocks, chunks);
  }
  return chunks;
}

Result<ChunkStore> MetadataPrefetcher::load(std::span<const Chunk> chunks) {
  struct Pending {
    Chunk chunk;
    std::vector<std::byte> bytes;
    std::vector<Chunk> missing;
  };

  ChunkStore store;
  std::vector<Pending> pending;
  for (const Chunk& chunk : chunks) {
    // 未記録部分はここで確保したゼロがそのまま残る。ゼロを書く処理を別に持たない。
    std::vector<std::byte> bytes(chunk.byte_length(), std::byte{0});
    std::vector<Chunk> missing = copy_held(chunk, bytes);
    if (missing.empty()) {
      store.insert(chunk, std::move(bytes));
      continue;
    }
    pending.push_back(
        Pending{.chunk = chunk, .bytes = std::move(bytes), .missing = std::move(missing)});
  }
  if (pending.empty()) {
    return store;
  }

  // コマンド列は 1 つに保つ。チャンクごとにセッションを取ると、その隙間に
  // 他の要求が割り込み、シークが増える (F-20)。
  DeviceSession session = lock_.begin_session("metadata-prefetch");
  for (Pending& request : pending) {
    fill_missing(session, request.missing);
    for (const Chunk& run : request.missing) {
      const std::span<std::byte> target = part_of(request.bytes, request.chunk, run);
      for (const Chunk& unread : copy_held(run, target)) {
        const Result<void> read = read_chunk(session, unread, part_of(target, run, unread));
        const Error* failure = read.error_if_failed();
        if (failure != nullptr) {
          return *failure;
        }
      }
    }
    store.insert(request.chunk, std::move(request.bytes));
  }
  return store;
}

void MetadataPrefetcher::set_cache_limit(std::uint64_t bytes) noexcept {
  cache_limit_bytes_ = bytes;
}

void MetadataPrefetcher::cache(std::span<const PhysicalExtent> extents) {
  // KPI の分母は隙間を吸収する前の量である。吸収後にすると、吸収するほど
  // 基準が緩む指標になる。
  set_counter(statistics_.metadata_extent_bytes,
              total_bytes(coalesce(to_sorted_chunks(extents), 0)));
  set_counter(statistics_.chunk_bytes, chunk_.bytes());
  set_counter(statistics_.transfer_bytes, transfer_.bytes());
  cacheable_ = plan_cacheable(extents);
  held_.clear();
  held_total_ = 0;
  has_filled_ = false;
}

std::vector<Chunk> MetadataPrefetcher::plan_cacheable(
    std::span<const PhysicalExtent> extents) const {
  const std::uint64_t chunk_blocks = chunk_.bytes() / kLogicalBlockSize;
  const std::vector<Chunk> aligned =
      coalesce(align_to_ecc(coalesce(to_sorted_chunks(extents), chunk_blocks - 1)), 0);
  const std::vector<Chunk> clipped = clip_to_recorded(aligned, range_);

  std::vector<Chunk> chunks;
  for (const Chunk& region : clipped) {
    append_aligned_chunks(region, chunk_blocks, chunks);
  }
  return chunks;
}

bool MetadataPrefetcher::can_cache() const noexcept { return cache_limit_bytes_ >= chunk_.bytes(); }

std::optional<std::size_t> MetadataPrefetcher::cacheable_index(Lba lba) const noexcept {
  if (!can_cache()) {
    return std::nullopt;
  }
  const auto after = std::ranges::upper_bound(cacheable_, lba, {}, &Chunk::start_lba);
  if (after == cacheable_.begin()) {
    return std::nullopt;
  }
  const auto candidate = std::prev(after);
  if (lba >= candidate->start_lba + candidate->block_count) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(candidate - cacheable_.begin());
}

std::vector<Chunk> MetadataPrefetcher::copy_held(const Chunk& chunk, std::span<std::byte> out) {
  constexpr std::uint64_t kEccBlocks = kLogicalBlocksPerEccBlock;
  const std::uint64_t end = chunk.start_lba + chunk.block_count;
  std::vector<Chunk> missing;
  for (std::uint64_t block = (chunk.start_lba / kEccBlocks) * kEccBlocks; block < end;
       block += kEccBlocks) {
    const std::uint64_t first = std::max<std::uint64_t>(block, chunk.start_lba);
    const Chunk part{.start_lba = first, .block_count = std::min(block + kEccBlocks, end) - first};
    if (copy_block(block, part, part_of(out, chunk, part))) {
      continue;
    }
    if (!missing.empty() &&
        missing.back().start_lba + missing.back().block_count == part.start_lba) {
      missing.back().block_count += part.block_count;
      continue;
    }
    missing.push_back(part);
  }
  return missing;
}

bool MetadataPrefetcher::copy_block(Lba block, const Chunk& part, std::span<std::byte> target) {
  const std::optional<std::size_t> index = cacheable_index(block);
  if (!index.has_value()) {
    return false;
  }
  const auto found = held_.find(*index);
  if (found == held_.end()) {
    return false;
  }
  const Chunk& cached = cacheable_[*index];
  HeldChunk& held = found->second;
  if (!held.readable[(block - cached.start_lba) / kLogicalBlocksPerEccBlock]) {
    return false;
  }
  const std::span<const std::byte> source = part_of(held.bytes, cached, part);
  std::ranges::copy(source, target.begin());
  held.last_use = ++clock_;
  return true;
}

void MetadataPrefetcher::fill_missing(DeviceSession& session, std::span<const Chunk> missing) {
  constexpr std::uint64_t kEccBlocks = kLogicalBlocksPerEccBlock;
  for (const Chunk& run : missing) {
    const std::uint64_t end = run.start_lba + run.block_count;
    for (std::uint64_t block = (run.start_lba / kEccBlocks) * kEccBlocks; block < end;
         block += kEccBlocks) {
      const std::optional<std::size_t> index = cacheable_index(block);
      if (!index.has_value()) {
        continue;
      }
      if (!fill(session, *index)) {
        return;
      }
    }
  }
}

bool MetadataPrefetcher::fill(DeviceSession& session, std::size_t index) {
  if (!has_filled_) {
    has_filled_ = true;
    std::size_t end = 0;
    std::uint64_t bytes = 0;
    while (end < cacheable_.size() && bytes + cacheable_[end].byte_length() <= cache_limit_bytes_) {
      bytes += cacheable_[end].byte_length();
      ++end;
    }
    if (!fill_range(session, 0, end)) {
      return false;
    }
    if (index < end) {
      return true;
    }
  }
  if (held_.contains(index)) {
    return true;
  }
  std::size_t end = index + 1;
  if (end < cacheable_.size() &&
      cacheable_[index].byte_length() + cacheable_[end].byte_length() <= cache_limit_bytes_) {
    ++end;
  }
  std::uint64_t needed = 0;
  for (std::size_t i = index; i < end; ++i) {
    const auto found = held_.find(i);
    if (found != held_.end()) {
      found->second.last_use = ++clock_;
      continue;
    }
    needed += cacheable_[i].byte_length();
  }
  evict_for(needed);
  return fill_range(session, index, end);
}

bool MetadataPrefetcher::fill_range(DeviceSession& session, std::size_t first, std::size_t last) {
  for (std::size_t index = first; index < last; ++index) {
    if (held_.contains(index)) {
      continue;
    }
    if (!fill_chunk(session, index)) {
      return false;
    }
  }
  return true;
}

bool MetadataPrefetcher::fill_chunk(DeviceSession& session, std::size_t index) {
  constexpr std::uint64_t kEccBlocks = kLogicalBlocksPerEccBlock;
  const Chunk chunk = cacheable_[index];
  HeldChunk held{.bytes = std::vector<std::byte>(chunk.byte_length(), std::byte{0}),
                 .readable = std::vector<bool>((chunk.block_count + kEccBlocks - 1) / kEccBlocks),
                 .last_use = 0};
  bool completed = true;
  const std::uint64_t unit = transfer_.blocks();
  for (std::uint64_t done = 0; done < chunk.block_count; done += unit) {
    const std::uint64_t count = std::min(unit, chunk.block_count - done);
    const Chunk transfer{.start_lba = chunk.start_lba + done, .block_count = count};
    const Result<BlockReadOutcome> outcome =
        reader_.read(session, transfer.start_lba, static_cast<std::uint16_t>(count),
                     part_of(held.bytes, chunk, transfer));
    const BlockReadOutcome* value = outcome.value_or_null();
    if (value == nullptr) {
      if (!is_unreadable_block_error(*outcome.error_if_failed())) {
        completed = false;
        break;
      }
    } else if (!value->is_unrecorded()) {
      mark_readable(held, chunk, transfer);
      continue;
    }
    if (!salvage_transfer(session, chunk, transfer, held)) {
      completed = false;
      break;
    }
  }
  held.last_use = ++clock_;
  held_total_ += held.bytes.size();
  held_.emplace(index, std::move(held));
  return completed;
}

bool MetadataPrefetcher::salvage_transfer(DeviceSession& session, const Chunk& chunk,
                                          const Chunk& transfer, HeldChunk& held) {
  constexpr std::uint64_t kStep = kLogicalBlocksPerEccBlock;
  for (std::uint64_t done = 0; done < transfer.block_count; done += kStep) {
    const std::uint64_t count = std::min(kStep, transfer.block_count - done);
    const Chunk block{.start_lba = transfer.start_lba + done, .block_count = count};
    const std::span<std::byte> target = part_of(held.bytes, chunk, block);
    std::ranges::fill(target, std::byte{0});
    const Result<BlockReadOutcome> outcome =
        reader_.read(session, block.start_lba, static_cast<std::uint16_t>(count), target);
    if (outcome.value_or_null() != nullptr) {
      mark_readable(held, chunk, block);
      continue;
    }
    if (!is_unreadable_block_error(*outcome.error_if_failed())) {
      return false;
    }
  }
  return true;
}

void MetadataPrefetcher::mark_readable(HeldChunk& held, const Chunk& chunk,
                                       const Chunk& part) noexcept {
  constexpr std::uint64_t kEccBlocks = kLogicalBlocksPerEccBlock;
  const std::uint64_t first = (part.start_lba - chunk.start_lba) / kEccBlocks;
  const std::uint64_t last =
      (part.start_lba + part.block_count - chunk.start_lba + kEccBlocks - 1) / kEccBlocks;
  for (std::uint64_t block = first; block < last; ++block) {
    held.readable[block] = true;
  }
}

void MetadataPrefetcher::evict_for(std::uint64_t bytes) {
  std::vector<std::map<std::size_t, HeldChunk>::iterator> oldest_first;
  oldest_first.reserve(held_.size());
  for (auto entry = held_.begin(); entry != held_.end(); ++entry) {
    oldest_first.push_back(entry);
  }
  std::ranges::sort(oldest_first, {}, [](const auto& entry) { return entry->second.last_use; });
  for (const auto& entry : oldest_first) {
    if (held_total_ + bytes <= cache_limit_bytes_) {
      return;
    }
    held_total_ -= entry->second.bytes.size();
    held_.erase(entry);
  }
}

Result<void> MetadataPrefetcher::read_chunk(DeviceSession& session, const Chunk& chunk,
                                            std::span<std::byte> out) {
  const std::uint64_t unit = transfer_.blocks();
  for (std::uint64_t done = 0; done < chunk.block_count; done += unit) {
    const std::uint64_t count = std::min(unit, chunk.block_count - done);
    const Chunk transfer{.start_lba = chunk.start_lba + done, .block_count = count};
    const std::span<std::byte> target =
        out.subspan(done * kLogicalBlockSize, count * kLogicalBlockSize);

    const Result<BlockReadOutcome> outcome =
        reader_.read(session, transfer.start_lba, static_cast<std::uint16_t>(count), target);
    const BlockReadOutcome* value = outcome.value_or_null();
    if (value == nullptr) {
      return *outcome.error_if_failed();
    }
    if (!value->is_unrecorded()) {
      continue;
    }
    const Result<void> reread = reread_by_ecc_block(session, transfer, target);
    const Error* failure = reread.error_if_failed();
    if (failure != nullptr) {
      return *failure;
    }
  }
  return {};
}

Result<void> MetadataPrefetcher::reread_by_ecc_block(DeviceSession& session, const Chunk& transfer,
                                                     std::span<std::byte> out) {
  constexpr std::uint64_t kStep = kLogicalBlocksPerEccBlock;
  for (std::uint64_t done = 0; done < transfer.block_count; done += kStep) {
    const std::uint64_t count = std::min(kStep, transfer.block_count - done);
    const std::span<std::byte> target =
        out.subspan(done * kLogicalBlockSize, count * kLogicalBlockSize);
    std::ranges::fill(target, std::byte{0});
    const Result<BlockReadOutcome> outcome =
        reader_.read(session, transfer.start_lba + done, static_cast<std::uint16_t>(count), target);
    const Error* failure = outcome.error_if_failed();
    if (failure != nullptr) {
      return *failure;
    }
  }
  return {};
}

}  // namespace rurifs
