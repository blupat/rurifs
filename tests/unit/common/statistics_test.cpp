#include "rurifs/common/statistics.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <thread>

namespace rurifs {
namespace {

// TU-04-01
TEST(StatisticsTest, DefaultConstructedCountersAreZero) {
  const Statistics statistics;
  const StatisticsView view = statistics.snapshot();

  EXPECT_EQ(view.commands_issued, 0U);
  EXPECT_EQ(view.bytes_read, 0U);
  EXPECT_EQ(view.bytes_used, 0U);
  EXPECT_EQ(view.cache_hits, 0U);
  EXPECT_EQ(view.cache_misses, 0U);
  EXPECT_EQ(view.cache_evictions, 0U);
  EXPECT_EQ(view.retries, 0U);
  EXPECT_EQ(view.unit_attention_retries, 0U);
  EXPECT_EQ(view.metadata_extent_bytes, 0U);
  EXPECT_EQ(view.chunk_bytes, 0U);
  EXPECT_EQ(view.transfer_bytes, 0U);
  EXPECT_EQ(view.flush_rounds, 0U);
  EXPECT_EQ(view.flush_rounds_started, 0U);
  EXPECT_EQ(view.flush_throttles, 0U);
  EXPECT_EQ(view.flushed_ecc_blocks, 0U);
  EXPECT_EQ(view.flushed_data_bytes, 0U);
  EXPECT_EQ(view.padding_flush_interval, 0U);
  EXPECT_EQ(view.padding_dirty_limit, 0U);
  EXPECT_EQ(view.padding_low_space, 0U);
  EXPECT_EQ(view.padding_unmount, 0U);
}

// TU-04-02
TEST(StatisticsTest, SnapshotCopiesEveryCounter) {
  Statistics statistics;
  add_counter(statistics.commands_issued, 1);
  add_counter(statistics.bytes_read, 2);
  add_counter(statistics.bytes_used, 3);
  add_counter(statistics.cache_hits, 4);
  add_counter(statistics.cache_misses, 5);
  add_counter(statistics.cache_evictions, 11);
  add_counter(statistics.retries, 6);
  add_counter(statistics.unit_attention_retries, 7);
  add_counter(statistics.metadata_extent_bytes, 8);
  add_counter(statistics.chunk_bytes, 9);
  add_counter(statistics.transfer_bytes, 10);
  add_counter(statistics.flush_rounds, 12);
  add_counter(statistics.flush_rounds_started, 21);
  add_counter(statistics.flush_throttles, 13);
  add_counter(statistics.flushed_ecc_blocks, 14);
  add_counter(statistics.flushed_data_bytes, 15);
  add_counter(statistics.padding_flush_interval, 17);
  add_counter(statistics.padding_dirty_limit, 18);
  add_counter(statistics.padding_low_space, 19);
  add_counter(statistics.padding_unmount, 20);

  const StatisticsView view = statistics.snapshot();

  EXPECT_EQ(view.commands_issued, 1U);
  EXPECT_EQ(view.bytes_read, 2U);
  EXPECT_EQ(view.bytes_used, 3U);
  EXPECT_EQ(view.cache_hits, 4U);
  EXPECT_EQ(view.cache_misses, 5U);
  EXPECT_EQ(view.cache_evictions, 11U);
  EXPECT_EQ(view.retries, 6U);
  EXPECT_EQ(view.unit_attention_retries, 7U);
  EXPECT_EQ(view.metadata_extent_bytes, 8U);
  EXPECT_EQ(view.chunk_bytes, 9U);
  EXPECT_EQ(view.transfer_bytes, 10U);
  EXPECT_EQ(view.flush_rounds, 12U);
  EXPECT_EQ(view.flush_rounds_started, 21U);
  EXPECT_EQ(view.flush_throttles, 13U);
  EXPECT_EQ(view.flushed_ecc_blocks, 14U);
  EXPECT_EQ(view.flushed_data_bytes, 15U);
  EXPECT_EQ(view.padding_flush_interval, 17U);
  EXPECT_EQ(view.padding_dirty_limit, 18U);
  EXPECT_EQ(view.padding_low_space, 19U);
  EXPECT_EQ(view.padding_unmount, 20U);
}

// TU-04-03
TEST(StatisticsTest, ConcurrentIncrementsDoNotLoseCounts) {
  constexpr std::uint64_t kIterations = 1000;
  Statistics statistics;

  const auto increment = [&statistics]() {
    for (std::uint64_t index = 0; index < kIterations; ++index) {
      add_counter(statistics.commands_issued, 1);
    }
  };

  std::thread first(increment);
  std::thread second(increment);
  first.join();
  second.join();

  EXPECT_EQ(statistics.snapshot().commands_issued, 2 * kIterations);
}

// F-10 (UNIT ATTENTION の再実行) と F-13 (読み出しリトライ) は
// 別々のカウンタで数える。片方を加算しても他方は動かない。
// TU-04-04
TEST(StatisticsTest, UnitAttentionRetriesAreCountedApartFromReadRetries) {
  Statistics statistics;
  add_counter(statistics.unit_attention_retries, 3);

  const StatisticsView view = statistics.snapshot();

  EXPECT_EQ(view.unit_attention_retries, 3U);
  EXPECT_EQ(view.retries, 0U);
}

// TU-04-05
TEST(StatisticsTest, CacheEvictionsAreCountedApartFromHitsAndMisses) {
  Statistics statistics;
  add_counter(statistics.cache_evictions, 4);

  const StatisticsView view = statistics.snapshot();

  EXPECT_EQ(view.cache_evictions, 4U);
  EXPECT_EQ(view.cache_hits, 0U);
  EXPECT_EQ(view.cache_misses, 0U);
}

// TU-04-06
TEST(StatisticsTest, ReportsTheFallocateCounters) {
  Statistics statistics;
  add_counter(statistics.fallocate_calls, 2);
  add_counter(statistics.fallocate_bytes, 4096);

  const StatisticsView view = statistics.snapshot();

  EXPECT_EQ(view.fallocate_calls, 2U);
  EXPECT_EQ(view.fallocate_bytes, 4096U);
}

}  // namespace
}  // namespace rurifs
