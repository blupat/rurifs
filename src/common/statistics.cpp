#include "blurayfs/common/statistics.hpp"

namespace blurayfs {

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
  return view;
}

void add_counter(std::atomic<std::uint64_t>& counter, std::uint64_t amount) noexcept {
  counter.fetch_add(amount, std::memory_order_relaxed);
}

}  // namespace blurayfs
