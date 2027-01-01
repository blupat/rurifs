#include "rurifs/block/block_cache.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kTotalBlocks = 256;

void no_sleep(std::chrono::milliseconds /*duration*/) {}

std::vector<std::byte> make_image(std::uint64_t blocks) {
  std::vector<std::byte> image(blocks * kLogicalBlockSize, std::byte{0});
  for (std::uint64_t block = 0; block < blocks; ++block) {
    const std::size_t offset = block * kLogicalBlockSize;
    image[offset] = static_cast<std::byte>(block & 0xFFU);
    image[offset + 1] = static_cast<std::byte>((block >> 8U) & 0xFFU);
  }
  return image;
}

std::uint32_t marker_at(std::span<const std::byte> ecc_block, std::uint64_t index) {
  const std::size_t offset = index * kLogicalBlockSize;
  return static_cast<std::uint32_t>(ecc_block[offset]) |
         (static_cast<std::uint32_t>(ecc_block[offset + 1]) << 8U);
}

struct CacheSetup {
  std::uint64_t total_blocks = kTotalBlocks;
  std::uint32_t max_transfer_blocks = 128;
  std::size_t limit_bytes = std::size_t{256} * 1024 * 1024;

  std::optional<Lba> unrecorded_start;

  BlockCache::ReadBarrier barrier = &BlockCache::no_barrier;
};

struct Harness {
  Harness() : Harness(CacheSetup{}) {}

  explicit Harness(const CacheSetup& setup)
      : device(make_image(setup.total_blocks), device_config(setup)),
        lock(device, statistics, logger),
        reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep),
        cache(lock, reader, statistics, cache_config(setup)) {}

  static ImageOpticalDevice::Config device_config(const CacheSetup& setup) {
    ImageOpticalDevice::Config config;
    config.max_transfer_blocks = setup.max_transfer_blocks;
    config.media.unrecorded_start = setup.unrecorded_start;
    return config;
  }

  static BlockCache::Config cache_config(const CacheSetup& setup) {
    return BlockCache::Config{.limit_bytes = setup.limit_bytes,
                              .medium_blocks = setup.total_blocks,
                              .before_device_read = setup.barrier};
  }

  [[nodiscard]] std::uint64_t commands() const { return statistics.snapshot().commands_issued; }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RetryingBlockReader reader;
  BlockCache cache;
};

void inject_always(ImageOpticalDevice& device, SenseData sense) {
  device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                          .lba = std::nullopt,
                                          .skip_count = 0,
                                          .fire_count = 0,
                                          .sense = sense});
}

SenseData medium_error() {
  return SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0x00};
}

struct BarrierState {
  EccBlockNo target = 0;
  std::atomic<bool> entered{false};
  std::atomic<bool> released{false};
};

BarrierState* g_barrier = nullptr;

void stop_at_barrier(EccBlockNo no) {
  BarrierState* state = g_barrier;
  if (state->target != no) {
    return;
  }
  state->entered.store(true);
  while (!state->released.load()) {
    std::this_thread::yield();
  }
}

void wait_until_entered(const BarrierState& state) {
  while (!state.entered.load()) {
    std::this_thread::yield();
  }
}

// `coalesced` は待ちに入る直前にキャッシュのロックの下で数えられるため、
// この値が増えたことは後続が待ちへ入ったことを表す。
void wait_until_coalesced(const BlockCache& cache) {
  while (cache.statistics().coalesced == 0) {
    std::this_thread::yield();
  }
}

// TU-45-01
TEST(LruListTest, ReturnsNothingWhenEmpty) {
  const LruList lru;

  EXPECT_TRUE(lru.oldest_first().empty());
}

// TU-45-02
TEST(LruListTest, KeepsTouchedNumbersInInsertionOrder) {
  LruList lru;
  lru.touch(1);
  lru.touch(2);
  lru.touch(3);

  const std::list<EccBlockNo> expected{1, 2, 3};
  EXPECT_EQ(lru.oldest_first(), expected);
}

// TU-45-03
TEST(LruListTest, MovesRetouchedNumberToTheNewestPosition) {
  LruList lru;
  lru.touch(1);
  lru.touch(2);
  lru.touch(3);
  lru.touch(1);

  const std::list<EccBlockNo> expected{2, 3, 1};
  EXPECT_EQ(lru.oldest_first(), expected);
}

// TU-45-04
TEST(LruListTest, RemovesTheErasedNumber) {
  LruList lru;
  lru.touch(1);
  lru.touch(2);
  lru.touch(3);
  lru.erase(2);

  const std::list<EccBlockNo> expected{1, 3};
  EXPECT_EQ(lru.oldest_first(), expected);
}

// TU-45-05
TEST(LruListTest, KeepsOrderWhenErasingAnAbsentNumber) {
  LruList lru;
  lru.touch(1);
  lru.touch(2);
  lru.erase(9);

  const std::list<EccBlockNo> expected{1, 2};
  EXPECT_EQ(lru.oldest_first(), expected);
}

// TU-45-06
TEST(BlockRefTest, ReturnsAnEmptySpanWhenItPointsAtNothing) {
  const BlockRef ref;

  EXPECT_TRUE(ref.data().empty());
}

// TU-45-07
TEST(BlockRefTest, MoveConstructionTransfersTheBlock) {
  Harness harness;
  Result<BlockCache::BlockReadResult> read = harness.cache.read_block(0, nullptr);
  BlockCache::BlockReadResult* value = read.value_or_null();
  ASSERT_NE(value, nullptr);

  BlockRef moved(std::move(value->ref));

  EXPECT_EQ(moved.data().size(), kEccBlockSize);
  EXPECT_TRUE(value->ref.data().empty());
}

// TU-45-08
TEST(BlockRefTest, MoveAssignmentReleasesThePreviousBlock) {
  CacheSetup setup;
  setup.limit_bytes = kEccBlockSize;
  Harness harness(setup);
  Result<BlockCache::BlockReadResult> first = harness.cache.read_block(0, nullptr);
  Result<BlockCache::BlockReadResult> second = harness.cache.read_block(1, nullptr);
  ASSERT_NE(first.value_or_null(), nullptr);
  ASSERT_NE(second.value_or_null(), nullptr);

  first.value_or_null()->ref = std::move(second.value_or_null()->ref);

  EXPECT_EQ(marker_at(first.value_or_null()->ref.data(), 0), kLogicalBlocksPerEccBlock);
  EXPECT_EQ(harness.cache.statistics().entry_count, 2U);
}

// TU-45-09
TEST(BlockRefTest, SelfMoveAssignmentKeepsTheBlock) {
  Harness harness;
  Result<BlockCache::BlockReadResult> read = harness.cache.read_block(0, nullptr);
  BlockCache::BlockReadResult* value = read.value_or_null();
  ASSERT_NE(value, nullptr);

  BlockRef* alias = &value->ref;
  value->ref = std::move(*alias);

  EXPECT_EQ(value->ref.data().size(), kEccBlockSize);
}

// TU-46-01
TEST(BlockCacheTest, ReadsOneEccBlockFromTheImage) {
  Harness harness;

  Result<BlockCache::BlockReadResult> read = harness.cache.read_block(1, nullptr);

  BlockCache::BlockReadResult* value = read.value_or_null();
  ASSERT_NE(value, nullptr);
  ASSERT_EQ(value->ref.data().size(), kEccBlockSize);
  EXPECT_EQ(marker_at(value->ref.data(), 0), kLogicalBlocksPerEccBlock);
  EXPECT_EQ(marker_at(value->ref.data(), kLogicalBlocksPerEccBlock - 1),
            (2 * kLogicalBlocksPerEccBlock) - 1);
}

// TU-46-02
TEST(BlockCacheTest, ServesTheSecondReadOfTheSameBlockFromMemory) {
  Harness harness;
  {
    const Result<BlockCache::BlockReadResult> first = harness.cache.read_block(0, nullptr);
  }
  const std::uint64_t baseline = harness.commands();

  const Result<BlockCache::BlockReadResult> second = harness.cache.read_block(0, nullptr);

  EXPECT_EQ(harness.commands(), baseline);
  EXPECT_EQ(harness.statistics.snapshot().cache_hits, 1U);
}

// TU-46-03
TEST(BlockCacheTest, CountsOneMissPerDistinctBlock) {
  Harness harness;

  {
    const Result<BlockCache::BlockReadResult> first = harness.cache.read_block(0, nullptr);
  }
  {
    const Result<BlockCache::BlockReadResult> second = harness.cache.read_block(1, nullptr);
  }

  EXPECT_EQ(harness.statistics.snapshot().cache_misses, 2U);
}

// TU-46-04
TEST(BlockCacheTest, EvictsTheOldestUnreferencedBlockWhenOverTheLimit) {
  CacheSetup setup;
  setup.limit_bytes = 2 * static_cast<std::size_t>(kEccBlockSize);
  Harness harness(setup);

  {
    const Result<BlockCache::BlockReadResult> a = harness.cache.read_block(0, nullptr);
  }
  {
    const Result<BlockCache::BlockReadResult> b = harness.cache.read_block(1, nullptr);
  }
  {
    const Result<BlockCache::BlockReadResult> c = harness.cache.read_block(2, nullptr);
  }

  EXPECT_EQ(harness.statistics.snapshot().cache_evictions, 1U);
  {
    const Result<BlockCache::BlockReadResult> again = harness.cache.read_block(0, nullptr);
  }
  EXPECT_EQ(harness.statistics.snapshot().cache_misses, 4U);
}

// TU-46-05
TEST(BlockCacheTest, KeepsAReferencedBlockEvenWhenOverTheLimit) {
  CacheSetup setup;
  setup.limit_bytes = kEccBlockSize;
  Harness harness(setup);
  Result<BlockCache::BlockReadResult> held = harness.cache.read_block(0, nullptr);
  ASSERT_NE(held.value_or_null(), nullptr);

  {
    const Result<BlockCache::BlockReadResult> other = harness.cache.read_block(1, nullptr);
  }
  {
    const Result<BlockCache::BlockReadResult> again = harness.cache.read_block(0, nullptr);
  }

  EXPECT_EQ(harness.statistics.snapshot().cache_evictions, 0U);
  EXPECT_EQ(harness.statistics.snapshot().cache_hits, 1U);
}

// TU-46-06
TEST(BlockCacheTest, MergesConcurrentReadsOfTheSameBlockIntoOneCommand) {
  BarrierState state;
  g_barrier = &state;
  CacheSetup setup;
  setup.barrier = &stop_at_barrier;
  Harness harness(setup);
  const std::uint64_t baseline = harness.commands();

  std::optional<Result<BlockCache::BlockReadResult>> leader;
  std::thread first([&harness, &leader] { leader.emplace(harness.cache.read_block(0, nullptr)); });
  wait_until_entered(state);
  std::optional<Result<BlockCache::BlockReadResult>> follower;
  std::thread second(
      [&harness, &follower] { follower.emplace(harness.cache.read_block(0, nullptr)); });
  wait_until_coalesced(harness.cache);
  state.released.store(true);
  first.join();
  second.join();

  ASSERT_NE(leader->value_or_null(), nullptr);
  ASSERT_NE(follower->value_or_null(), nullptr);
  EXPECT_EQ(harness.commands() - baseline, 1U);
  EXPECT_EQ(harness.cache.statistics().coalesced, 1U);
  EXPECT_EQ(marker_at(follower->value_or_null()->ref.data(), 0), 0U);
}

// TU-46-07
TEST(BlockCacheTest, GivesTheSameFailureToEveryWaiter) {
  BarrierState state;
  g_barrier = &state;
  CacheSetup setup;
  setup.barrier = &stop_at_barrier;
  Harness harness(setup);
  inject_always(harness.device, medium_error());

  std::optional<Result<BlockCache::BlockReadResult>> leader;
  std::thread first([&harness, &leader] { leader.emplace(harness.cache.read_block(0, nullptr)); });
  wait_until_entered(state);
  std::optional<Result<BlockCache::BlockReadResult>> follower;
  std::thread second(
      [&harness, &follower] { follower.emplace(harness.cache.read_block(0, nullptr)); });
  wait_until_coalesced(harness.cache);
  state.released.store(true);
  first.join();
  second.join();

  ASSERT_EQ(leader->value_or_null(), nullptr);
  ASSERT_EQ(follower->value_or_null(), nullptr);
  EXPECT_EQ(follower->error_if_failed()->code, leader->error_if_failed()->code);
  EXPECT_EQ(harness.cache.statistics().entry_count, 0U);
}

// TU-46-08
TEST(BlockCacheTest, GivesTheUnrecordedVerdictToEveryWaiter) {
  BarrierState state;
  g_barrier = &state;
  CacheSetup setup;
  setup.barrier = &stop_at_barrier;
  setup.unrecorded_start = 0;
  Harness harness(setup);

  std::optional<Result<BlockCache::BlockReadResult>> leader;
  std::thread first([&harness, &leader] { leader.emplace(harness.cache.read_block(0, nullptr)); });
  wait_until_entered(state);
  std::optional<Result<BlockCache::BlockReadResult>> follower;
  std::thread second(
      [&harness, &follower] { follower.emplace(harness.cache.read_block(0, nullptr)); });
  wait_until_coalesced(harness.cache);
  state.released.store(true);
  first.join();
  second.join();

  ASSERT_NE(leader->value_or_null(), nullptr);
  ASSERT_NE(follower->value_or_null(), nullptr);
  EXPECT_TRUE(leader->value_or_null()->unrecorded);
  EXPECT_TRUE(follower->value_or_null()->unrecorded);
}

// TU-46-09
TEST(BlockCacheTest, LetsAnotherBlockBeReadWhileOneIsBeingFetched) {
  BarrierState state;
  g_barrier = &state;
  CacheSetup setup;
  setup.barrier = &stop_at_barrier;
  Harness harness(setup);

  std::optional<Result<BlockCache::BlockReadResult>> leader;
  std::thread first([&harness, &leader] { leader.emplace(harness.cache.read_block(0, nullptr)); });
  wait_until_entered(state);
  const Result<BlockCache::BlockReadResult> other = harness.cache.read_block(1, nullptr);
  state.released.store(true);
  first.join();

  ASSERT_NE(other.value_or_null(), nullptr);
  EXPECT_EQ(marker_at(other.value_or_null()->ref.data(), 0), kLogicalBlocksPerEccBlock);
  EXPECT_NE(leader->value_or_null(), nullptr);
}

// TU-46-10
TEST(BlockCacheTest, ReportsUnrecordedInsteadOfFailingOnBlankCheck) {
  CacheSetup setup;
  setup.unrecorded_start = 0;
  Harness harness(setup);

  const Result<BlockCache::BlockReadResult> read = harness.cache.read_block(0, nullptr);

  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_TRUE(read.value_or_null()->unrecorded);
}

// TU-46-12
TEST(BlockCacheTest, ReturnsTheFailureWhenEveryRetryFails) {
  Harness harness;
  inject_always(harness.device, medium_error());

  const Result<BlockCache::BlockReadResult> read = harness.cache.read_block(0, nullptr);

  ASSERT_EQ(read.value_or_null(), nullptr);
  EXPECT_EQ(read.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-46-13
TEST(BlockCacheTest, SplitsOneEccBlockAcrossTheTransferLimit) {
  CacheSetup setup;
  setup.max_transfer_blocks = 16;
  Harness harness(setup);
  const std::uint64_t baseline = harness.commands();

  const Result<BlockCache::BlockReadResult> read = harness.cache.read_block(1, nullptr);

  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(harness.commands() - baseline, 2U);
  EXPECT_EQ(marker_at(read.value_or_null()->ref.data(), 16), kLogicalBlocksPerEccBlock + 16);
}

// TU-46-14
TEST(BlockCacheTest, ZeroFillsThePartOfAnEccBlockBeyondTheMedium) {
  CacheSetup setup;
  setup.total_blocks = 40;
  Harness harness(setup);

  const Result<BlockCache::BlockReadResult> read = harness.cache.read_block(1, nullptr);

  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(marker_at(read.value_or_null()->ref.data(), 7), 39U);
  EXPECT_EQ(marker_at(read.value_or_null()->ref.data(), 8), 0U);
}

// TU-46-15
TEST(BlockCacheTest, RefusesAnEccBlockThatStartsPastTheMedium) {
  CacheSetup setup;
  setup.total_blocks = 40;
  Harness harness(setup);
  const std::uint64_t baseline = harness.commands();

  const Result<BlockCache::BlockReadResult> read = harness.cache.read_block(2, nullptr);

  ASSERT_EQ(read.value_or_null(), nullptr);
  EXPECT_EQ(read.error_if_failed()->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(harness.commands(), baseline);
}

// TU-46-16
TEST(BlockCacheTest, ReportsItsOwnCountersAndResidency) {
  CacheSetup setup;
  setup.limit_bytes = kEccBlockSize;
  Harness harness(setup);

  {
    const Result<BlockCache::BlockReadResult> a = harness.cache.read_block(0, nullptr);
  }
  {
    const Result<BlockCache::BlockReadResult> b = harness.cache.read_block(1, nullptr);
  }
  {
    const Result<BlockCache::BlockReadResult> again = harness.cache.read_block(1, nullptr);
  }

  const CacheStats stats = harness.cache.statistics();
  EXPECT_EQ(stats.hits, 1U);
  EXPECT_EQ(stats.misses, 2U);
  EXPECT_EQ(stats.evictions, 1U);
  EXPECT_EQ(stats.resident_bytes, kEccBlockSize);
  EXPECT_EQ(stats.entry_count, 1U);
  EXPECT_EQ(stats.limit_bytes, kEccBlockSize);
}

// TU-46-17
TEST(BlockCacheTest, WaitsForTheEarlierTurnBeforeReadingTheDevice) {
  Harness harness(CacheSetup{});
  ReadOrder order;
  std::atomic<bool> earlier_taken{false};
  std::atomic<bool> release_earlier{false};
  std::thread holder([&order, &earlier_taken, &release_earlier] {
    const ReadOrder::Turn earlier = order.begin();
    earlier_taken.store(true);
    while (!release_earlier.load()) {
      std::this_thread::yield();
    }
  });
  while (!earlier_taken.load()) {
    std::this_thread::yield();
  }
  ReadOrder::Turn later = order.begin();
  const std::uint64_t baseline = harness.commands();

  std::atomic<bool> read_done{false};
  std::optional<Result<BlockCache::BlockReadResult>> result;
  std::thread reader([&harness, &later, &result, &read_done] {
    result.emplace(harness.cache.read_block(0, &later));
    read_done.store(true);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds{20});
  EXPECT_FALSE(read_done.load());
  EXPECT_EQ(harness.commands(), baseline);

  release_earlier.store(true);
  holder.join();
  reader.join();

  ASSERT_NE(result->value_or_null(), nullptr);
  EXPECT_EQ(harness.commands() - baseline, 1U);
}

// TU-46-18
TEST(BlockCacheTest, ReturnsACachedBlockWithoutWaitingForTheTurn) {
  Harness harness(CacheSetup{});
  {
    const Result<BlockCache::BlockReadResult> warm = harness.cache.read_block(0, nullptr);
  }
  ReadOrder order;
  const ReadOrder::Turn earlier = order.begin();
  ReadOrder::Turn later = order.begin();

  const Result<BlockCache::BlockReadResult> result = harness.cache.read_block(0, &later);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(harness.cache.statistics().hits, 1U);
}

// TU-46-19
TEST(BlockCacheTest, JoinsAPendingReadWithoutWaitingForTheTurn) {
  BarrierState state;
  g_barrier = &state;
  CacheSetup setup;
  setup.barrier = &stop_at_barrier;
  Harness harness(setup);
  ReadOrder order;
  const ReadOrder::Turn earlier = order.begin();
  ReadOrder::Turn later = order.begin();

  std::optional<Result<BlockCache::BlockReadResult>> leader;
  std::thread first([&harness, &leader] { leader.emplace(harness.cache.read_block(0, nullptr)); });
  wait_until_entered(state);
  std::optional<Result<BlockCache::BlockReadResult>> follower;
  std::thread second(
      [&harness, &later, &follower] { follower.emplace(harness.cache.read_block(0, &later)); });
  wait_until_coalesced(harness.cache);
  state.released.store(true);
  first.join();
  second.join();

  ASSERT_NE(follower->value_or_null(), nullptr);
  EXPECT_EQ(marker_at(follower->value_or_null()->ref.data(), 0), 0U);
}

// TU-46-20
TEST(BlockCacheTest, UsesABlockCachedWhileWaitingForTheTurn) {
  Harness harness(CacheSetup{});
  ReadOrder order;
  std::atomic<bool> earlier_taken{false};
  std::atomic<bool> release_earlier{false};
  std::thread holder([&order, &earlier_taken, &release_earlier] {
    const ReadOrder::Turn earlier = order.begin();
    earlier_taken.store(true);
    while (!release_earlier.load()) {
      std::this_thread::yield();
    }
  });
  while (!earlier_taken.load()) {
    std::this_thread::yield();
  }
  ReadOrder::Turn later = order.begin();
  const std::uint64_t baseline = harness.commands();

  std::optional<Result<BlockCache::BlockReadResult>> result;
  std::thread reader(
      [&harness, &later, &result] { result.emplace(harness.cache.read_block(0, &later)); });
  std::this_thread::sleep_for(std::chrono::milliseconds{20});
  {
    const Result<BlockCache::BlockReadResult> meanwhile = harness.cache.read_block(0, nullptr);
  }
  release_earlier.store(true);
  holder.join();
  reader.join();

  ASSERT_NE(result->value_or_null(), nullptr);
  EXPECT_EQ(harness.commands() - baseline, 1U);
  EXPECT_EQ(harness.cache.statistics().hits, 1U);
}

// TU-46-21
TEST(BlockCacheTest, PrefetchesABlockThatLaterReadsUseWithoutTheDevice) {
  Harness harness(CacheSetup{});
  ReadOrder order;
  ReadOrder::Turn turn = order.begin();
  const std::uint64_t baseline = harness.commands();

  const BlockCache::PrefetchOutcome outcome = harness.cache.prefetch_block(2, turn);
  const std::uint64_t after_prefetch = harness.commands();
  const Result<BlockCache::BlockReadResult> read = harness.cache.read_block(2, nullptr);

  EXPECT_EQ(outcome, BlockCache::PrefetchOutcome::kFetched);
  EXPECT_EQ(after_prefetch - baseline, 1U);
  EXPECT_EQ(harness.commands(), after_prefetch);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(marker_at(read.value_or_null()->ref.data(), 0), 2U * kLogicalBlocksPerEccBlock);
  EXPECT_EQ(harness.cache.statistics().prefetched, 1U);
  EXPECT_EQ(harness.statistics.snapshot().cache_misses, 0U);
}

// TU-46-22
TEST(BlockCacheTest, DoesNotPrefetchACachedOrPendingBlock) {
  BarrierState state;
  state.target = 1;
  g_barrier = &state;
  CacheSetup setup;
  setup.barrier = &stop_at_barrier;
  Harness harness(setup);
  {
    const Result<BlockCache::BlockReadResult> warm = harness.cache.read_block(0, nullptr);
  }
  std::optional<Result<BlockCache::BlockReadResult>> pending;
  std::thread reader(
      [&harness, &pending] { pending.emplace(harness.cache.read_block(1, nullptr)); });
  wait_until_entered(state);
  ReadOrder order;
  ReadOrder::Turn turn = order.begin();
  const std::uint64_t baseline = harness.commands();

  const BlockCache::PrefetchOutcome cached = harness.cache.prefetch_block(0, turn);
  const BlockCache::PrefetchOutcome in_flight = harness.cache.prefetch_block(1, turn);
  const std::uint64_t after = harness.commands();
  state.released.store(true);
  reader.join();

  EXPECT_EQ(cached, BlockCache::PrefetchOutcome::kCached);
  EXPECT_EQ(in_flight, BlockCache::PrefetchOutcome::kCached);
  EXPECT_EQ(after, baseline);
}

// TU-46-23
TEST(BlockCacheTest, StopsPrefetchingAtAFailureWithoutRetrying) {
  Harness harness(CacheSetup{});
  harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                                  .lba = std::nullopt,
                                                  .skip_count = 0,
                                                  .fire_count = 2,
                                                  .sense = medium_error()});
  ReadOrder order;
  ReadOrder::Turn turn = order.begin();
  const std::uint64_t baseline = harness.commands();

  const BlockCache::PrefetchOutcome outcome = harness.cache.prefetch_block(0, turn);
  const std::uint64_t after_prefetch = harness.commands();
  const std::size_t entries = harness.cache.statistics().entry_count;
  const Result<BlockCache::BlockReadResult> read = harness.cache.read_block(0, nullptr);

  EXPECT_EQ(outcome, BlockCache::PrefetchOutcome::kStopped);
  EXPECT_EQ(after_prefetch - baseline, 1U);
  EXPECT_EQ(entries, 0U);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(harness.statistics.snapshot().retries, 1U);
}

// TU-46-24
TEST(BlockCacheTest, StopsPrefetchingAtAnUnrecordedBlockOrPastTheMedium) {
  CacheSetup setup;
  setup.unrecorded_start = kLogicalBlocksPerEccBlock;
  Harness harness(setup);
  ReadOrder order;
  ReadOrder::Turn turn = order.begin();

  const BlockCache::PrefetchOutcome unrecorded = harness.cache.prefetch_block(1, turn);
  const BlockCache::PrefetchOutcome past_end =
      harness.cache.prefetch_block(kTotalBlocks / kLogicalBlocksPerEccBlock, turn);

  EXPECT_EQ(unrecorded, BlockCache::PrefetchOutcome::kStopped);
  EXPECT_EQ(past_end, BlockCache::PrefetchOutcome::kStopped);
  EXPECT_EQ(harness.cache.statistics().entry_count, 0U);
}

// TU-46-25
TEST(BlockCacheTest, WaitsForTheEarlierTurnBeforePrefetching) {
  Harness harness(CacheSetup{});
  ReadOrder order;
  std::atomic<bool> earlier_taken{false};
  std::atomic<bool> release_earlier{false};
  std::thread holder([&order, &earlier_taken, &release_earlier] {
    const ReadOrder::Turn earlier = order.begin();
    earlier_taken.store(true);
    while (!release_earlier.load()) {
      std::this_thread::yield();
    }
  });
  while (!earlier_taken.load()) {
    std::this_thread::yield();
  }
  ReadOrder::Turn later = order.begin();
  const std::uint64_t baseline = harness.commands();

  std::atomic<bool> done{false};
  std::thread prefetcher([&harness, &later, &done] {
    static_cast<void>(harness.cache.prefetch_block(0, later));
    done.store(true);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds{20});
  EXPECT_FALSE(done.load());
  EXPECT_EQ(harness.commands(), baseline);

  release_earlier.store(true);
  holder.join();
  prefetcher.join();

  EXPECT_EQ(harness.commands() - baseline, 1U);
}

std::atomic<int> g_barrier_calls{0};
std::atomic<bool> g_first_released{false};
std::atomic<bool> g_first_entered{false};

void stop_first_call_only(EccBlockNo /*block_no*/) {
  if (g_barrier_calls.fetch_add(1) != 0) {
    return;
  }
  g_first_entered.store(true);
  while (!g_first_released.load()) {
    std::this_thread::yield();
  }
}

// TU-46-26
TEST(BlockCacheTest, ReportsABlockCachedWhileThePrefetchWaitedForItsTurn) {
  Harness harness(CacheSetup{});
  ReadOrder order;
  std::atomic<bool> earlier_taken{false};
  std::atomic<bool> release_earlier{false};
  std::thread holder([&order, &earlier_taken, &release_earlier] {
    const ReadOrder::Turn earlier = order.begin();
    earlier_taken.store(true);
    while (!release_earlier.load()) {
      std::this_thread::yield();
    }
  });
  while (!earlier_taken.load()) {
    std::this_thread::yield();
  }
  ReadOrder::Turn later = order.begin();
  std::optional<BlockCache::PrefetchOutcome> outcome;
  std::thread prefetcher(
      [&harness, &later, &outcome] { outcome = harness.cache.prefetch_block(0, later); });
  std::this_thread::sleep_for(std::chrono::milliseconds{20});
  {
    const Result<BlockCache::BlockReadResult> meanwhile = harness.cache.read_block(0, nullptr);
  }
  const std::uint64_t after_read = harness.commands();
  release_earlier.store(true);
  holder.join();
  prefetcher.join();

  EXPECT_EQ(outcome, BlockCache::PrefetchOutcome::kCached);
  EXPECT_EQ(harness.commands(), after_read);
}

// TU-46-27
TEST(BlockCacheTest, KeepsTheEntryInsertedWhileThePrefetchWasReading) {
  g_barrier_calls.store(0);
  g_first_released.store(false);
  g_first_entered.store(false);
  CacheSetup setup;
  setup.barrier = &stop_first_call_only;
  Harness harness(setup);
  ReadOrder order;
  ReadOrder::Turn turn = order.begin();
  std::optional<BlockCache::PrefetchOutcome> outcome;
  std::thread prefetcher(
      [&harness, &turn, &outcome] { outcome = harness.cache.prefetch_block(0, turn); });
  while (!g_first_entered.load()) {
    std::this_thread::yield();
  }
  {
    const Result<BlockCache::BlockReadResult> meanwhile = harness.cache.read_block(0, nullptr);
  }
  g_first_released.store(true);
  prefetcher.join();

  EXPECT_EQ(outcome, BlockCache::PrefetchOutcome::kCached);
  EXPECT_EQ(harness.cache.statistics().resident_bytes, kEccBlockSize);
  EXPECT_EQ(harness.cache.statistics().prefetched, 0U);
}

// TU-46-28
TEST(BlockCacheTest, ReportsWhetherTheMediumWasChanged) {
  Harness changed;
  Harness unchanged;

  changed.lock.medium().report_change();

  EXPECT_TRUE(changed.cache.medium_changed());
  EXPECT_FALSE(unchanged.cache.medium_changed());
}

// TU-46-29
TEST(BlockCacheTest, ReadsAForgottenBlockFromTheDeviceAgain) {
  // Given
  Harness harness;
  {
    const Result<BlockCache::BlockReadResult> first = harness.cache.read_block(0, nullptr);
    ASSERT_NE(first.value_or_null(), nullptr);
  }
  const std::size_t resident = harness.cache.statistics().resident_bytes;

  // When
  harness.cache.forget(0, 1);
  const std::size_t after_forget = harness.cache.statistics().resident_bytes;
  const Result<BlockCache::BlockReadResult> again = harness.cache.read_block(0, nullptr);

  // Then
  ASSERT_NE(again.value_or_null(), nullptr);
  EXPECT_EQ(harness.cache.statistics().misses, 2U);
  EXPECT_EQ(after_forget, resident - kEccBlockSize);
}

// TU-46-30
TEST(BlockCacheTest, IgnoresAForgottenBlockThatIsNotCached) {
  // Given
  Harness harness;

  // When
  harness.cache.forget(3, 2);

  // Then
  EXPECT_EQ(harness.cache.statistics().resident_bytes, 0U);
}

}  // namespace
}  // namespace rurifs
