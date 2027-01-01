#ifndef RURIFS_BLOCK_BLOCK_CACHE_HPP
#define RURIFS_BLOCK_BLOCK_CACHE_HPP

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>

#include "rurifs/block/read_order.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"

namespace rurifs {

class BlockCache;

struct CacheStats {
  std::uint64_t hits = 0;
  std::uint64_t misses = 0;
  std::uint64_t evictions = 0;
  std::uint64_t coalesced = 0;
  std::uint64_t prefetched = 0;
  std::size_t resident_bytes = 0;
  std::size_t entry_count = 0;
  std::size_t limit_bytes = 0;
};

class BlockRef {
 public:
  BlockRef() noexcept = default;

  BlockRef(BlockCache& owner, EccBlockNo block_no, std::shared_ptr<const ByteBuffer> data) noexcept;

  ~BlockRef();

  BlockRef(const BlockRef&) = delete;
  BlockRef& operator=(const BlockRef&) = delete;

  BlockRef(BlockRef&& other) noexcept;
  BlockRef& operator=(BlockRef&& other) noexcept;

  [[nodiscard]] std::span<const std::byte> data() const noexcept;

 private:
  void release() noexcept;

  BlockCache* owner_ = nullptr;
  EccBlockNo block_no_ = 0;
  std::shared_ptr<const ByteBuffer> data_;
};

class LruList {
 public:
  void touch(EccBlockNo block_no);

  void erase(EccBlockNo block_no);

  [[nodiscard]] const std::list<EccBlockNo>& oldest_first() const noexcept { return order_; }

 private:
  std::list<EccBlockNo> order_;
  std::unordered_map<EccBlockNo, std::list<EccBlockNo>::iterator> position_;
};

struct PendingRead {
  std::condition_variable done;
  bool finished = false;
  bool unrecorded = false;
  std::optional<Error> error;
};

class BlockCache {
 public:
  using ReadBarrier = void (*)(EccBlockNo);

  static void no_barrier(EccBlockNo block_no) noexcept;

  struct Config {
    std::size_t limit_bytes = std::size_t{256} * 1024 * 1024;

    std::uint64_t medium_blocks;

    ReadBarrier before_device_read = &BlockCache::no_barrier;
  };

  struct BlockReadResult {
    BlockRef ref;
    bool unrecorded = false;
  };

  BlockCache(DeviceIoLock& lock, RetryingBlockReader& reader, Statistics& statistics,
             Config config);

  BlockCache(const BlockCache&) = delete;
  BlockCache& operator=(const BlockCache&) = delete;

  [[nodiscard]] Result<BlockReadResult> read_block(EccBlockNo block_no, ReadOrder::Turn* turn);

  enum class PrefetchOutcome : std::uint8_t { kFetched, kCached, kStopped };

  [[nodiscard]] PrefetchOutcome prefetch_block(EccBlockNo block_no, ReadOrder::Turn& turn);

  // 書き出しが ECC ブロックを書く前に呼ぶ。その ECC ブロックの内容を表から外す
  void forget(EccBlockNo first, std::uint64_t count) noexcept;

  [[nodiscard]] CacheStats statistics() const;

  [[nodiscard]] bool medium_changed() const noexcept;

 private:
  friend class BlockRef;

  struct Entry {
    std::shared_ptr<const ByteBuffer> data;
    std::shared_ptr<PendingRead> pending;
    std::uint32_t refs = 0;
    bool unrecorded = false;
  };

  struct DeviceReadResult {
    ByteBuffer data;
    bool unrecorded = false;
  };

  void release(EccBlockNo block_no) noexcept;

  void drop_reference(EccBlockNo block_no) noexcept;

  [[nodiscard]] std::optional<Result<BlockReadResult>> use_cached(
      std::unique_lock<std::mutex>& guard, EccBlockNo block_no);

  [[nodiscard]] Result<BlockReadResult> join_pending(std::unique_lock<std::mutex>& guard,
                                                     EccBlockNo block_no);

  [[nodiscard]] Result<BlockReadResult> fill(std::unique_lock<std::mutex>& guard,
                                             EccBlockNo block_no,
                                             const std::shared_ptr<PendingRead>& pending);

  [[nodiscard]] Result<DeviceReadResult> read_from_device(EccBlockNo block_no);

  [[nodiscard]] std::optional<ByteBuffer> read_once_from_device(EccBlockNo block_no);

  void evict_if_needed() noexcept;

  DeviceIoLock& lock_;
  RetryingBlockReader& reader_;
  Statistics& statistics_;
  Config config_;

  mutable std::mutex mutex_;
  std::unordered_map<EccBlockNo, Entry> map_;
  LruList lru_;
  std::size_t resident_bytes_ = 0;
  std::uint64_t hits_ = 0;
  std::uint64_t misses_ = 0;
  std::uint64_t evictions_ = 0;
  std::uint64_t coalesced_ = 0;
  std::uint64_t prefetched_ = 0;
};

}  // namespace rurifs

#endif  // RURIFS_BLOCK_BLOCK_CACHE_HPP
