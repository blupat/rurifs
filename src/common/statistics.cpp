#include "rurifs/common/statistics.hpp"

namespace rurifs {

StatisticsView Statistics::snapshot() const {
  StatisticsView view;
  view.commands_issued = commands_issued.load(std::memory_order_relaxed);
  view.bytes_read = bytes_read.load(std::memory_order_relaxed);
  view.bytes_used = bytes_used.load(std::memory_order_relaxed);
  view.cache_hits = cache_hits.load(std::memory_order_relaxed);
  view.cache_misses = cache_misses.load(std::memory_order_relaxed);
  view.cache_evictions = cache_evictions.load(std::memory_order_relaxed);
  view.retries = retries.load(std::memory_order_relaxed);
  view.unit_attention_retries = unit_attention_retries.load(std::memory_order_relaxed);
  view.metadata_extent_bytes = metadata_extent_bytes.load(std::memory_order_relaxed);
  view.chunk_bytes = chunk_bytes.load(std::memory_order_relaxed);
  view.transfer_bytes = transfer_bytes.load(std::memory_order_relaxed);
  view.flush_rounds = flush_rounds.load(std::memory_order_relaxed);
  view.flush_rounds_started = flush_rounds_started.load(std::memory_order_relaxed);
  view.flush_throttles = flush_throttles.load(std::memory_order_relaxed);
  view.flushed_ecc_blocks = flushed_ecc_blocks.load(std::memory_order_relaxed);
  view.flushed_data_bytes = flushed_data_bytes.load(std::memory_order_relaxed);
  view.padding_flush_interval = padding_flush_interval.load(std::memory_order_relaxed);
  view.padding_dirty_limit = padding_dirty_limit.load(std::memory_order_relaxed);
  view.padding_low_space = padding_low_space.load(std::memory_order_relaxed);
  view.padding_unmount = padding_unmount.load(std::memory_order_relaxed);
  view.fallocate_calls = fallocate_calls.load(std::memory_order_relaxed);
  view.fallocate_bytes = fallocate_bytes.load(std::memory_order_relaxed);
  return view;
}

void add_counter(std::atomic<std::uint64_t>& counter, std::uint64_t amount) noexcept {
  counter.fetch_add(amount, std::memory_order_relaxed);
}

}  // namespace rurifs
