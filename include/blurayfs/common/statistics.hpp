#ifndef BLURAYFS_COMMON_STATISTICS_HPP
#define BLURAYFS_COMMON_STATISTICS_HPP

#include <atomic>
#include <cstdint>

namespace blurayfs {

struct StatisticsView {
  std::uint64_t commands_issued = 0;
  std::uint64_t bytes_read = 0;
  std::uint64_t bytes_used = 0;
  std::uint64_t cache_hits = 0;
  std::uint64_t cache_misses = 0;
  std::uint64_t cache_evictions = 0;
  std::uint64_t retries = 0;
  std::uint64_t unit_attention_retries = 0;
  std::uint64_t metadata_extent_bytes = 0;
  std::uint64_t chunk_bytes = 0;
  std::uint64_t transfer_bytes = 0;
};

struct Statistics {
  std::atomic<std::uint64_t> commands_issued{0};
  std::atomic<std::uint64_t> bytes_read{0};
  std::atomic<std::uint64_t> bytes_used{0};
  std::atomic<std::uint64_t> cache_hits{0};
  std::atomic<std::uint64_t> cache_misses{0};

  // ヒット・ミスとは別勘定にする。ミスが多いのが初回参照によるものか、
  // 一度読んだものを捨てた結果かを出力から区別できるようにするためである。
  std::atomic<std::uint64_t> cache_evictions{0};
  std::atomic<std::uint64_t> retries{0};

  std::atomic<std::uint64_t> unit_attention_retries{0};

  std::atomic<std::uint64_t> metadata_extent_bytes{0};
  std::atomic<std::uint64_t> chunk_bytes{0};
  std::atomic<std::uint64_t> transfer_bytes{0};

  [[nodiscard]] StatisticsView snapshot() const;
};

void add_counter(std::atomic<std::uint64_t>& counter, std::uint64_t amount) noexcept;

}  // namespace blurayfs

#endif  // BLURAYFS_COMMON_STATISTICS_HPP
