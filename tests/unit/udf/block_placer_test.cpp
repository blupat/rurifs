#include "rurifs/udf/block_placer.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "rurifs/udf/free_space.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kRun = 4;
constexpr std::uint32_t kManyWrites = 8;
constexpr std::uint32_t kLastBlockFree = 0x80000000;
constexpr std::uint32_t kHalfFree = 0x0000FFFF;

std::uint32_t first_block_of(std::uint64_t ecc) { return static_cast<std::uint32_t>(ecc) * 32; }

PartialEccBlock partial(std::uint64_t ecc, std::uint32_t free_mask) {
  return PartialEccBlock{.first_block = first_block_of(ecc), .free_mask = free_mask};
}

PlacementSpace rewritable(const std::vector<std::pair<std::uint64_t, std::uint32_t>>& masks) {
  PlacementSpace space;
  for (const auto& [ecc, free_mask] : masks) {
    space.rewritable.emplace(ecc, partial(ecc, free_mask));
  }
  return space;
}

PlacementSpace gaps(const std::vector<std::uint64_t>& ecc_blocks) {
  PlacementSpace space;
  for (const std::uint64_t ecc : ecc_blocks) {
    space.add_gap(ecc, partial(ecc, kHalfFree));
  }
  return space;
}

BlockPlacer placer_for(const std::set<std::uint64_t>& rewritten, const PlacementSpace& space,
                       std::uint32_t max_gap_writes = kManyWrites) {
  return {write_order(rewritten, {}, kRun), std::make_shared<const PlacementSpace>(space), kRun,
          max_gap_writes};
}

// 置いた ECC ブロック。置けなければ値が無い
std::optional<std::uint64_t> taken_ecc(BlockPlacer& placer, std::uint32_t blocks,
                                       const std::vector<std::uint64_t>& owners) {
  const std::optional<PlacedSpot> spot = placer.take(blocks, owners);
  return spot.has_value() ? std::optional{spot->ecc} : std::nullopt;
}

// TU-115-01
TEST(WriteOrderTest, JoinsAdjacentEccBlocks) {
  // When
  const std::vector<EccBatch> order = write_order({10, 11, 12, 50}, {}, kRun);

  // Then
  EXPECT_EQ(order, (std::vector<EccBatch>{{10, 11, 12}, {50}}));
}

// TU-115-02
TEST(WriteOrderTest, SplitsAtTheTransferLimit) {
  // When
  const std::vector<EccBatch> order = write_order({10, 11, 12, 13, 14}, {}, kRun);

  // Then
  EXPECT_EQ(order, (std::vector<EccBatch>{{10, 11, 12, 13}, {14}}));
}

// TU-115-03
TEST(WriteOrderTest, PutsTheFirstOnesBeforeTheOthers) {
  // When
  const std::vector<EccBatch> order = write_order({10, 11, 50}, {11, 50}, kRun);

  // Then
  EXPECT_EQ(order, (std::vector<EccBatch>{{11}, {50}, {10}}));
}

// TU-115-04
TEST(BlockPlacerTest, PlacesBesideTheEntryThatPointsToIt) {
  // Given
  BlockPlacer placer = placer_for({10, 50}, rewritable({{10, 1}, {50, kLastBlockFree}}));

  // When
  const std::optional<PlacedSpot> spot = placer.take(1, std::array{std::uint64_t{50}});

  // Then
  ASSERT_TRUE(spot.has_value());
  EXPECT_EQ(spot->ecc, 50U);
  EXPECT_EQ(spot->ecc_first_block, first_block_of(50));
  EXPECT_EQ(spot->first_block, first_block_of(50) + 31);
  EXPECT_EQ(spot->free_mask, kLastBlockFree);
}

// TU-115-05
TEST(BlockPlacerTest, UsesAnEccBlockWrittenEarlier) {
  // Given
  BlockPlacer placer = placer_for({10, 50}, rewritable({{10, 1}}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 1, {50}), 10U);
}

// TU-115-06
TEST(BlockPlacerTest, DoesNotUseAnEccBlockWrittenLater) {
  // Given
  BlockPlacer placer = placer_for({10, 50}, rewritable({{50, 1}}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 1, {10}), std::nullopt);
}

// TU-115-07
TEST(BlockPlacerTest, DoesNotUseAnotherEccBlockOfTheSameWrite) {
  // Given
  BlockPlacer placer = placer_for({10, 11}, rewritable({{10, 1}}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 1, {11}), std::nullopt);
}

// TU-115-08
TEST(BlockPlacerTest, UsesAnyEccBlockWhenNothingPointsToIt) {
  // Given
  BlockPlacer placer = placer_for({10, 50}, rewritable({{50, 1}}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 1, {}), 50U);
}

// TU-115-09
TEST(BlockPlacerTest, FollowsTheEarliestOfTwoEntries) {
  // Given
  BlockPlacer placer = placer_for({10, 50}, rewritable({{10, 1}, {50, 1}}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 1, {50, 10}), 10U);
  EXPECT_EQ(taken_ecc(placer, 1, {10, 50}), std::nullopt);
}

// TU-115-10
TEST(BlockPlacerTest, DoesNotPlaceBesideOneOfTwoEntriesInTheSameWrite) {
  // Given
  BlockPlacer placer = placer_for({10, 11}, rewritable({{10, 1}, {11, 1}}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 1, {10, 11}), std::nullopt);
}

// TU-115-11
TEST(BlockPlacerTest, UsesAHalfFreeEccBlock) {
  // Given
  BlockPlacer placer = placer_for({10}, gaps({80}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 1, {10}), 80U);
  EXPECT_EQ(placer.gap_writes(), 1U);
}

// TU-115-12
TEST(BlockPlacerTest, FillsAHalfFreeEccBlockBeforeTheNext) {
  // Given
  BlockPlacer placer = placer_for({10}, gaps({80, 90}));
  ASSERT_EQ(taken_ecc(placer, 1, {10}), 80U);

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 15, {10}), 80U);
  EXPECT_EQ(placer.gap_writes(), 1U);
}

// TU-115-13
TEST(BlockPlacerTest, StopsAtTheLimitOfHalfFreeEccBlocks) {
  // Given
  BlockPlacer placer = placer_for({10}, gaps({80, 90}), 1);
  ASSERT_EQ(taken_ecc(placer, 16, {10}), 80U);

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 2, {10}), std::nullopt);
  EXPECT_EQ(taken_ecc(placer, 1, {10}), std::nullopt);
  EXPECT_EQ(taken_ecc(placer, 1, {10}), std::nullopt);
}

// TU-115-14
TEST(BlockPlacerTest, CountsAdjacentHalfFreeEccBlocksAsOneWrite) {
  // Given
  BlockPlacer after = placer_for({10}, gaps({80, 81}), 1);
  BlockPlacer before = placer_for({10}, gaps({81, 80}), 1);
  ASSERT_EQ(taken_ecc(after, 16, {10}), 80U);
  ASSERT_EQ(taken_ecc(before, 16, {10}), 81U);

  // When / Then
  EXPECT_EQ(taken_ecc(after, 1, {10}), 81U);
  EXPECT_EQ(taken_ecc(before, 1, {10}), 80U);
  EXPECT_EQ(after.gap_writes(), 1U);
}

// TU-115-15
TEST(BlockPlacerTest, DoesNotSplitWhatDoesNotFit) {
  // Given
  PlacementSpace space = rewritable({{10, 0x55555555}});
  space.add_gap(80, partial(80, 0x55555555));
  BlockPlacer placer = placer_for({10}, space);

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 2, {10}), std::nullopt);
}

// TU-115-16
TEST(BlockPlacerTest, DoesNotUseARejectedEccBlock) {
  // Given
  BlockPlacer placer = placer_for({10}, gaps({80, 90}));
  ASSERT_EQ(taken_ecc(placer, 1, {10}), 80U);

  // When
  placer.reject(80);

  // Then
  EXPECT_EQ(placer.gap_writes(), 0U);
  EXPECT_EQ(taken_ecc(placer, 1, {10}), 90U);
}

// TU-115-17
TEST(BlockPlacerTest, DoesNotPlaceMoreThanAnEccBlock) {
  // Given
  BlockPlacer placer = placer_for({10}, gaps({80}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 33, {10}), std::nullopt);
}

// TU-115-18
TEST(BlockPlacerTest, DoesNotTakeARewrittenEccBlockAsAHalfFreeOne) {
  // Given
  PlacementSpace space = gaps({50});
  space.rewritable.emplace(50, partial(50, kHalfFree));
  BlockPlacer placer = placer_for({10, 50}, space);

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 1, {10}), std::nullopt);
}

// TU-115-19
TEST(BlockPlacerTest, SkipsAnEarlierEccBlockWithoutEnoughAdjacentBlocks) {
  // Given
  BlockPlacer placer = placer_for({10, 30, 50}, rewritable({{10, 1}, {30, 0b11}}));

  // When / Then
  EXPECT_EQ(taken_ecc(placer, 2, {50}), 30U);
}

// TU-115-20
TEST(BlockPlacerTest, DoesNotJoinAnEccBlockBeyondTheTransferLimit) {
  // Given
  BlockPlacer placer = placer_for({10}, gaps({80, 81, 82, 83, 84}), 1);

  // When: 80〜83 を埋める
  for (std::uint32_t index = 0; index < kRun; ++index) {
    ASSERT_EQ(taken_ecc(placer, 16, {10}), 80U + index);
  }

  // Then
  EXPECT_EQ(taken_ecc(placer, 1, {10}), std::nullopt);
}

FreshRanges ranges_of(const std::vector<std::uint64_t>& lengths, std::uint64_t extendable) {
  return {lengths, extendable};
}

// 1 が`count`個の後ろに、`last` を足した長さの列
std::vector<std::uint64_t> singles(std::size_t count, std::vector<std::uint64_t> last = {}) {
  std::vector<std::uint64_t> lengths(count, 1);
  lengths.insert(lengths.end(), last.begin(), last.end());
  return lengths;
}

// TU-115-21
TEST(FreshRangesTest, UsesTheFrontForUpToEightRanges) {
  EXPECT_EQ(ranges_of(singles(9), 0).source_for(8), FreshSource::kFront);
}

// TU-115-22
TEST(FreshRangesTest, UsesTheLongestRangeWhenTheFrontIsScattered) {
  EXPECT_EQ(ranges_of(singles(9, {20}), 0).source_for(9), FreshSource::kLongest);
}

// TU-115-23
TEST(FreshRangesTest, ExtendsWhenEveryRangeIsShort) {
  EXPECT_EQ(ranges_of(singles(100), 50).source_for(50), FreshSource::kExtension);
}

// TU-115-24
TEST(FreshRangesTest, DoesNotExtendBeyondTheLimit) {
  EXPECT_EQ(ranges_of(singles(100), 50).source_for(51), FreshSource::kLongest);
}

// TU-115-25
TEST(FreshRangesTest, CountsNothingForNothing) {
  EXPECT_EQ(ranges_of(singles(100), 50).count_for(0), 0U);
}

// TU-115-26
TEST(FreshRangesTest, CountsAnExtensionAsOneRange) {
  EXPECT_EQ(ranges_of(singles(100), 50).count_for(50), 1U);
}

// TU-115-27
TEST(FreshRangesTest, CountsTheLongestRanges) {
  EXPECT_EQ(ranges_of({1, 3, 2}, 0).count_for(5), 2U);
}

// TU-115-28
TEST(FreshRangesTest, CountsTheRestAsOneMoreRange) {
  EXPECT_EQ(ranges_of({1, 3, 2}, 0).count_for(7), 4U);
}

// TU-115-29
TEST(FreshRangesTest, OrdersTheRangesByLength) {
  EXPECT_EQ(ranges_of({2, 3, 2, 3}, 0).longest_first(), (std::vector<std::size_t>{1, 3, 0, 2}));
}

// TU-115-30
TEST(FreshRangesTest, UsesTheFrontWithoutRanges) {
  EXPECT_EQ(ranges_of({}, 0).source_for(1), FreshSource::kFront);
}

// TU-115-31
TEST(FreshRangesTest, UsesTheLongestRangeWhenItCannotExtend) {
  EXPECT_EQ(ranges_of(singles(9), 0).source_for(9), FreshSource::kLongest);
}

}  // namespace
}  // namespace rurifs
