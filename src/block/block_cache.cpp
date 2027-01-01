#include "rurifs/block/block_cache.hpp"

#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "rurifs/block/block_read_outcome.hpp"

namespace rurifs {

BlockRef::BlockRef(BlockCache& owner, EccBlockNo block_no,
                   std::shared_ptr<const ByteBuffer> data) noexcept
    : owner_(&owner), block_no_(block_no), data_(std::move(data)) {}

BlockRef::~BlockRef() { release(); }

BlockRef::BlockRef(BlockRef&& other) noexcept
    : owner_(std::exchange(other.owner_, nullptr)),
      block_no_(other.block_no_),
      data_(std::move(other.data_)) {}

BlockRef& BlockRef::operator=(BlockRef&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  release();
  owner_ = std::exchange(other.owner_, nullptr);
  block_no_ = other.block_no_;
  data_ = std::move(other.data_);
  return *this;
}

std::span<const std::byte> BlockRef::data() const noexcept {
  if (data_ == nullptr) {
    return {};
  }
  return std::span<const std::byte>{*data_};
}

void BlockRef::release() noexcept {
  if (owner_ == nullptr) {
    return;
  }
  owner_->release(block_no_);
  owner_ = nullptr;
  data_.reset();
}

void LruList::touch(EccBlockNo block_no) {
  erase(block_no);
  order_.push_back(block_no);
  position_.emplace(block_no, std::prev(order_.end()));
}

void LruList::erase(EccBlockNo block_no) {
  const auto found = position_.find(block_no);
  if (found == position_.end()) {
    return;
  }
  order_.erase(found->second);
  position_.erase(found);
}

void BlockCache::no_barrier(EccBlockNo /*block_no*/) noexcept {}

BlockCache::BlockCache(DeviceIoLock& lock, RetryingBlockReader& reader, Statistics& statistics,
                       Config config)
    : lock_(lock), reader_(reader), statistics_(statistics), config_(config) {}

Result<BlockCache::BlockReadResult> BlockCache::read_block(EccBlockNo block_no,
                                                           ReadOrder::Turn* turn) {
  const Lba start = block_no * kLogicalBlocksPerEccBlock;
  if (start >= config_.medium_blocks) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = start,
                 .detail = "ecc block starts past the end of the medium"};
  }

  std::unique_lock<std::mutex> guard(mutex_);

  std::optional<Result<BlockReadResult>> cached = use_cached(guard, block_no);
  if (cached.has_value()) {
    return std::move(*cached);
  }
  if (turn != nullptr) {
    guard.unlock();
    turn->wait();
    guard.lock();
    cached = use_cached(guard, block_no);
    if (cached.has_value()) {
      return std::move(*cached);
    }
  }

  auto pending = std::make_shared<PendingRead>();
  // 自分の参照を先に立てておく。装置読み出しのあいだロックを手放すため、
  // 参照が 0 のままだと、その隙に別のスレッドがこの項目を追い出せてしまう。
  map_.emplace(block_no,
               Entry{.data = nullptr, .pending = pending, .refs = 1, .unrecorded = false});
  misses_ += 1;
  add_counter(statistics_.cache_misses, 1);
  return fill(guard, block_no, pending);
}

std::optional<Result<BlockCache::BlockReadResult>> BlockCache::use_cached(
    std::unique_lock<std::mutex>& guard, EccBlockNo block_no) {
  const auto found = map_.find(block_no);
  if (found == map_.end()) {
    return std::nullopt;
  }
  Entry& entry = found->second;
  if (entry.data == nullptr) {
    return join_pending(guard, block_no);
  }
  entry.refs += 1;
  lru_.touch(block_no);
  hits_ += 1;
  add_counter(statistics_.cache_hits, 1);
  return BlockReadResult{.ref = BlockRef{*this, block_no, entry.data},
                         .unrecorded = entry.unrecorded};
}

Result<BlockCache::BlockReadResult> BlockCache::join_pending(std::unique_lock<std::mutex>& guard,
                                                             EccBlockNo block_no) {
  Entry& entry = map_.find(block_no)->second;
  // 待つ前に参照を予約する。先行が読み終えた直後に別のスレッドが
  // この項目を追い出すと、起きたときに実体が消えているためである。
  entry.refs += 1;
  coalesced_ += 1;
  const std::shared_ptr<PendingRead> pending = entry.pending;

  pending->done.wait(guard, [&pending] { return pending->finished; });

  if (pending->error.has_value()) {
    const Error failure = *pending->error;
    drop_reference(block_no);
    return failure;
  }

  Entry& filled = map_.find(block_no)->second;
  lru_.touch(block_no);
  return BlockReadResult{.ref = BlockRef{*this, block_no, filled.data},
                         .unrecorded = filled.unrecorded};
}

Result<BlockCache::BlockReadResult> BlockCache::fill(std::unique_lock<std::mutex>& guard,
                                                     EccBlockNo block_no,
                                                     const std::shared_ptr<PendingRead>& pending) {
  guard.unlock();
  config_.before_device_read(block_no);
  Result<DeviceReadResult> read = read_from_device(block_no);
  guard.lock();

  pending->finished = true;
  DeviceReadResult* value = read.value_or_null();
  if (value == nullptr) {
    const Error failure = *read.error_if_failed();
    pending->error = failure;
    pending->done.notify_all();
    drop_reference(block_no);
    return failure;
  }

  Entry& entry = map_.find(block_no)->second;
  entry.data = std::make_shared<const ByteBuffer>(std::move(value->data));
  entry.unrecorded = value->unrecorded;
  entry.pending = nullptr;
  pending->unrecorded = value->unrecorded;
  resident_bytes_ += kEccBlockSize;
  lru_.touch(block_no);
  pending->done.notify_all();

  BlockReadResult result{.ref = BlockRef{*this, block_no, entry.data},
                         .unrecorded = entry.unrecorded};
  evict_if_needed();
  return result;
}

Result<BlockCache::DeviceReadResult> BlockCache::read_from_device(EccBlockNo block_no) {
  const Lba start = block_no * kLogicalBlocksPerEccBlock;
  const std::uint64_t count =
      std::min<std::uint64_t>(kLogicalBlocksPerEccBlock, config_.medium_blocks - start);

  // 媒体の末尾に掛かる分と、未記録で読めなかった分は、ここで確保したゼロが残る。
  DeviceReadResult out{.data = ByteBuffer(kEccBlockSize, std::byte{0}), .unrecorded = false};

  DeviceSession session = lock_.begin_session("block-cache");
  const std::uint64_t unit =
      std::min<std::uint64_t>(session.max_transfer_blocks(), kLogicalBlocksPerEccBlock);

  for (std::uint64_t done = 0; done < count; done += unit) {
    const std::uint64_t chunk = std::min(unit, count - done);
    const std::span<std::byte> target =
        std::span<std::byte>{out.data}.subspan(done * kLogicalBlockSize, chunk * kLogicalBlockSize);

    const Result<BlockReadOutcome> outcome =
        reader_.read(session, start + done, static_cast<std::uint16_t>(chunk), target);
    const BlockReadOutcome* value = outcome.value_or_null();
    if (value == nullptr) {
      return *outcome.error_if_failed();
    }
    if (value->is_unrecorded()) {
      // 未記録は ECC ブロックの途中から始まらない。以降を読み直さない。
      out.unrecorded = true;
      return out;
    }
  }
  return out;
}

BlockCache::PrefetchOutcome BlockCache::prefetch_block(EccBlockNo block_no, ReadOrder::Turn& turn) {
  if (block_no * kLogicalBlocksPerEccBlock >= config_.medium_blocks) {
    return PrefetchOutcome::kStopped;
  }
  std::unique_lock<std::mutex> guard(mutex_);
  if (map_.contains(block_no)) {
    return PrefetchOutcome::kCached;
  }
  guard.unlock();
  turn.wait();
  guard.lock();
  if (map_.contains(block_no)) {
    return PrefetchOutcome::kCached;
  }
  guard.unlock();

  config_.before_device_read(block_no);
  std::optional<ByteBuffer> data = read_once_from_device(block_no);
  if (!data.has_value()) {
    return PrefetchOutcome::kStopped;
  }

  guard.lock();
  if (map_.contains(block_no)) {
    return PrefetchOutcome::kCached;
  }
  map_.emplace(block_no, Entry{.data = std::make_shared<const ByteBuffer>(std::move(*data)),
                               .pending = nullptr,
                               .refs = 0,
                               .unrecorded = false});
  resident_bytes_ += kEccBlockSize;
  lru_.touch(block_no);
  prefetched_ += 1;
  evict_if_needed();
  return PrefetchOutcome::kFetched;
}

std::optional<ByteBuffer> BlockCache::read_once_from_device(EccBlockNo block_no) {
  const Lba start = block_no * kLogicalBlocksPerEccBlock;
  const std::uint64_t count =
      std::min<std::uint64_t>(kLogicalBlocksPerEccBlock, config_.medium_blocks - start);
  ByteBuffer data(kEccBlockSize, std::byte{0});

  DeviceSession session = lock_.begin_session("block-cache-prefetch");
  const std::uint64_t unit =
      std::min<std::uint64_t>(session.max_transfer_blocks(), kLogicalBlocksPerEccBlock);
  for (std::uint64_t done = 0; done < count; done += unit) {
    const std::uint64_t chunk = std::min(unit, count - done);
    const std::span<std::byte> target =
        std::span<std::byte>{data}.subspan(done * kLogicalBlockSize, chunk * kLogicalBlockSize);
    const Result<std::size_t> read =
        session.read10(start + done, static_cast<std::uint16_t>(chunk), target);
    if (read.value_or_null() == nullptr) {
      return std::nullopt;
    }
  }
  return data;
}

void BlockCache::release(EccBlockNo block_no) noexcept {
  const std::lock_guard<std::mutex> guard(mutex_);
  drop_reference(block_no);
}

void BlockCache::drop_reference(EccBlockNo block_no) noexcept {
  Entry& entry = map_.find(block_no)->second;
  entry.refs -= 1;
  if (entry.refs != 0) {
    return;
  }
  if (entry.data != nullptr) {
    return;
  }
  // 装置読み出しに失敗した項目である。待ち手が全員起きた時点で取り除く。
  map_.erase(block_no);
}

void BlockCache::evict_if_needed() noexcept {
  const std::list<EccBlockNo>& order = lru_.oldest_first();
  for (auto it = order.begin(); it != order.end();) {
    if (resident_bytes_ <= config_.limit_bytes) {
      return;
    }
    const EccBlockNo candidate = *it;
    ++it;
    const auto found = map_.find(candidate);
    if (found->second.refs != 0) {
      continue;
    }
    map_.erase(found);
    lru_.erase(candidate);
    resident_bytes_ -= kEccBlockSize;
    evictions_ += 1;
    add_counter(statistics_.cache_evictions, 1);
  }
}

// 書き出しは Turn を持って呼ぶので、外す ECC ブロックを参照中・読み出し中の要求は無い。
void BlockCache::forget(EccBlockNo first, std::uint64_t count) noexcept {
  const std::lock_guard<std::mutex> guard(mutex_);
  for (EccBlockNo block_no = first; block_no < first + count; ++block_no) {
    if (map_.erase(block_no) == 0) {
      continue;
    }
    lru_.erase(block_no);
    resident_bytes_ -= kEccBlockSize;
  }
}

bool BlockCache::medium_changed() const noexcept { return lock_.medium().has_changed(); }

CacheStats BlockCache::statistics() const {
  const std::lock_guard<std::mutex> guard(mutex_);
  return CacheStats{.hits = hits_,
                    .misses = misses_,
                    .evictions = evictions_,
                    .coalesced = coalesced_,
                    .prefetched = prefetched_,
                    .resident_bytes = resident_bytes_,
                    .entry_count = map_.size(),
                    .limit_bytes = config_.limit_bytes};
}

}  // namespace rurifs
