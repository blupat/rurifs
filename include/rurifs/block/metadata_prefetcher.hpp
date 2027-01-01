#ifndef RURIFS_BLOCK_METADATA_PREFETCHER_HPP
#define RURIFS_BLOCK_METADATA_PREFETCHER_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "rurifs/block/chunk.hpp"
#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"

namespace rurifs {

class ChunkStore {
 public:
  void insert(const Chunk& chunk, std::vector<std::byte> bytes);

  [[nodiscard]] std::span<const std::byte> bytes(Lba lba, std::uint64_t block_count) const noexcept;

  [[nodiscard]] std::vector<std::byte> copy_blocks(std::span<const PhysicalExtent> extents) const;

  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

 private:
  struct Entry {
    Chunk chunk;
    std::vector<std::byte> bytes;
  };

  std::vector<Entry> entries_;
};

class MetadataPrefetcher {
 public:
  MetadataPrefetcher(DeviceIoLock& lock, const RecordedRangeMap& range, RetryingBlockReader& reader,
                     Statistics& statistics, ChunkSize chunk, TransferUnit transfer) noexcept;

  [[nodiscard]] std::vector<Chunk> plan(std::span<const PhysicalExtent> extents) const;

  [[nodiscard]] Result<ChunkStore> load(std::span<const Chunk> chunks);

  void set_cache_limit(std::uint64_t bytes) noexcept;

  void cache(std::span<const PhysicalExtent> extents);

 private:
  struct HeldChunk {
    std::vector<std::byte> bytes;
    std::vector<bool> readable;
    std::uint64_t last_use = 0;
  };

  [[nodiscard]] std::vector<Chunk> plan_cacheable(std::span<const PhysicalExtent> extents) const;

  [[nodiscard]] bool can_cache() const noexcept;

  [[nodiscard]] std::optional<std::size_t> cacheable_index(Lba lba) const noexcept;

  [[nodiscard]] std::vector<Chunk> copy_held(const Chunk& chunk, std::span<std::byte> out);

  [[nodiscard]] bool copy_block(Lba block, const Chunk& part, std::span<std::byte> target);

  void fill_missing(DeviceSession& session, std::span<const Chunk> missing);

  [[nodiscard]] bool fill(DeviceSession& session, std::size_t index);

  [[nodiscard]] bool fill_range(DeviceSession& session, std::size_t first, std::size_t last);

  [[nodiscard]] bool fill_chunk(DeviceSession& session, std::size_t index);

  [[nodiscard]] bool salvage_transfer(DeviceSession& session, const Chunk& chunk,
                                      const Chunk& transfer, HeldChunk& held);

  static void mark_readable(HeldChunk& held, const Chunk& chunk, const Chunk& part) noexcept;

  void evict_for(std::uint64_t bytes);

  [[nodiscard]] Result<void> read_chunk(DeviceSession& session, const Chunk& chunk,
                                        std::span<std::byte> out);

  [[nodiscard]] Result<void> reread_by_ecc_block(DeviceSession& session, const Chunk& transfer,
                                                 std::span<std::byte> out);

  DeviceIoLock& lock_;
  const RecordedRangeMap& range_;
  RetryingBlockReader& reader_;
  Statistics& statistics_;
  ChunkSize chunk_;
  TransferUnit transfer_;
  std::uint64_t cache_limit_bytes_ = 0;
  std::vector<Chunk> cacheable_;
  std::map<std::size_t, HeldChunk> held_;
  std::uint64_t held_total_ = 0;
  std::uint64_t clock_ = 0;
  bool has_filled_ = false;
};

}  // namespace rurifs

#endif  // RURIFS_BLOCK_METADATA_PREFETCHER_HPP
