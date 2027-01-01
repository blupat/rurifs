#include "rurifs/fs/flush_plan.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/extent_edit.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kKiB = 1024;
constexpr std::uint64_t kEcc = kEccBlockSize;
constexpr PartitionRef kPhysical = 0;
constexpr std::uint64_t kMaxExtentLength = 0x3FFFF800;

ByteRange piece(std::uint64_t offset, std::uint64_t length) {
  return ByteRange{.offset = offset, .length = length};
}

FileExtent recorded(std::uint64_t file_offset, std::uint64_t length, std::uint32_t block,
                    PartitionRef partition = kPhysical) {
  return FileExtent{.file_offset = file_offset,
                    .length = length,
                    .location = LogicalBlockAddress{.logical_block_number = block,
                                                    .partition_reference_number = partition},
                    .kind = ExtentKind::kRecorded};
}

FileExtent unallocated(std::uint64_t file_offset, std::uint64_t length) {
  return FileExtent{.file_offset = file_offset,
                    .length = length,
                    .location = {},
                    .kind = ExtentKind::kNotAllocated};
}

bool same_range(const FlushRange& range, std::uint64_t offset, std::uint64_t length) {
  return range.offset == offset && range.length == length;
}

// TU-87-01
TEST(FlushPlanTest, WidensASmallWriteToItsEccBlock) {
  // Given
  const std::vector<ByteRange> pieces{piece(10, 5)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 100 * kKiB, 100 * kKiB, false);

  // Then
  ASSERT_EQ(ranges.size(), 1U);
  EXPECT_TRUE(same_range(ranges[0], 0, kEcc));
}

// TU-87-02
TEST(FlushPlanTest, CutsTheRangeAtTheLogicalSize) {
  // Given
  const std::vector<ByteRange> pieces{piece(70 * kKiB, 1)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 100 * kKiB, 100 * kKiB, false);

  // Then
  ASSERT_EQ(ranges.size(), 1U);
  EXPECT_TRUE(same_range(ranges[0], kEcc, 36 * kKiB));
}

// TU-87-03
TEST(FlushPlanTest, JoinsAdjacentEccBlocks) {
  // Given
  const std::vector<ByteRange> pieces{piece(60 * kKiB, 10 * kKiB)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 200 * kKiB, 200 * kKiB, false);

  // Then
  ASSERT_EQ(ranges.size(), 1U);
  EXPECT_TRUE(same_range(ranges[0], 0, 2 * kEcc));
}

// TU-87-04
TEST(FlushPlanTest, KeepsDistantRangesApart) {
  // Given
  const std::vector<ByteRange> pieces{piece(0, 10), piece(200 * kKiB, 10)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 300 * kKiB, 300 * kKiB, false);

  // Then
  ASSERT_EQ(ranges.size(), 2U);
  EXPECT_TRUE(same_range(ranges[0], 0, kEcc));
  EXPECT_TRUE(same_range(ranges[1], 3 * kEcc, kEcc));
}

// TU-87-08
TEST(FlushPlanTest, RewritesTheEccBlockOfTheCurrentEndWhenTheFileGrows) {
  // Given
  const std::vector<ByteRange> pieces{piece(200 * kKiB, 10)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 3 * kKiB, (200 * kKiB) + 10, false);

  // Then
  ASSERT_EQ(ranges.size(), 2U);
  EXPECT_TRUE(same_range(ranges[0], 0, kEcc));
  EXPECT_TRUE(same_range(ranges[1], 3 * kEcc, (8 * kKiB) + 10));
}

// TU-87-09
TEST(FlushPlanTest, KeepsTheCurrentEndWhenItIsOnABlockBoundary) {
  // Given
  const std::vector<ByteRange> pieces{piece(200 * kKiB, 10)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 4 * kKiB, (200 * kKiB) + 10, false);

  // Then
  ASSERT_EQ(ranges.size(), 1U);
  EXPECT_TRUE(same_range(ranges[0], 3 * kEcc, (8 * kKiB) + 10));
}

// TU-87-10
TEST(FlushPlanTest, MovesEmbeddedDataWhateverTheTrigger) {
  // Given
  const std::vector<ByteRange> pieces{piece(200 * kKiB, 10)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 100, (200 * kKiB) + 10, true);

  // Then
  ASSERT_FALSE(ranges.empty());
  EXPECT_TRUE(same_range(ranges[0], 0, kEcc));
}

// TU-87-11
TEST(FlushPlanTest, HasNothingToWriteForAnEmptyEmbeddedFile) {
  // Given
  const std::vector<ByteRange> pieces;

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 0, 0, true);

  // Then
  EXPECT_TRUE(ranges.empty());
}

// TU-87-12
TEST(FlushPlanTest, SplitsTheTailFromTheWholeEccBlocks) {
  // Given
  const std::vector<ByteRange> pieces{piece(0, 100 * kKiB)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 100 * kKiB, 100 * kKiB, false);

  // Then
  ASSERT_EQ(ranges.size(), 2U);
  EXPECT_TRUE(same_range(ranges[0], 0, kEcc));
  EXPECT_TRUE(same_range(ranges[1], kEcc, 36 * kKiB));
}

// TU-87-13
TEST(FlushPlanTest, TellsATailFromWholeEccBlocks) {
  // Given
  const FlushRange whole{.offset = 0, .length = kEcc};
  const FlushRange tail{.offset = 0, .length = 100};

  // When
  const bool is_whole_a_tail = is_tail(whole);
  const bool is_tail_a_tail = is_tail(tail);

  // Then
  EXPECT_FALSE(is_whole_a_tail);
  EXPECT_TRUE(is_tail_a_tail);
}

// TU-87-14
TEST(FlushPlanTest, CutsAnExtentAroundTheWrittenMiddle) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, 3 * kEcc, 100)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = kEcc, .length = kEcc, .first_block = 500}};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, placement, kPhysical, 3 * kEcc);

  // Then
  ASSERT_EQ(result.size(), 3U);
  EXPECT_EQ(result[0].location.logical_block_number, 100U);
  EXPECT_EQ(result[0].length, kEcc);
  EXPECT_EQ(result[1].location.logical_block_number, 500U);
  EXPECT_EQ(result[2].file_offset, 2 * kEcc);
  EXPECT_EQ(result[2].location.logical_block_number, 100U + (2 * kLogicalBlocksPerEccBlock));
}

// TU-87-15
TEST(FlushPlanTest, LeavesAHoleBetweenTheOldEndAndTheWrittenRange) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kEcc, 100)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 3 * kEcc, .length = kEcc, .first_block = 500}};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, placement, kPhysical, 4 * kEcc);

  // Then
  ASSERT_EQ(result.size(), 3U);
  EXPECT_EQ(result[1].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(result[1].file_offset, kEcc);
  EXPECT_EQ(result[1].length, 2 * kEcc);
}

// TU-87-16
TEST(FlushPlanTest, JoinsAWrittenRangeThatContinuesAnExtent) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kEcc, 100)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = kEcc, .length = kEcc, .first_block = 132}};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, placement, kPhysical, 2 * kEcc);

  // Then
  ASSERT_EQ(result.size(), 1U);
  EXPECT_EQ(result[0].length, 2 * kEcc);
}

// TU-87-17
TEST(FlushPlanTest, SplitsAnExtentLongerThanTheLimit) {
  // Given
  const std::uint64_t length = kMaxExtentLength + kEcc;
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 0, .length = length, .first_block = 1000}};

  // When
  const std::vector<FileExtent> result = replace_extents({}, placement, kPhysical, length);

  // Then
  ASSERT_EQ(result.size(), 2U);
  EXPECT_EQ(result[0].length, kMaxExtentLength);
  EXPECT_EQ(result[1].length, kEcc);
  EXPECT_EQ(result[1].location.logical_block_number,
            1000U + static_cast<std::uint32_t>(kMaxExtentLength / kLogicalBlockSize));
}

// TU-87-18
TEST(FlushPlanTest, MakesAnExtentForAFileThatHadNone) {
  // Given
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 0, .length = 100, .first_block = 700}};

  // When
  const std::vector<FileExtent> result = replace_extents({}, placement, kPhysical, 100);

  // Then
  ASSERT_EQ(result.size(), 1U);
  EXPECT_EQ(result[0].length, 100U);
  EXPECT_EQ(result[0].kind, ExtentKind::kRecorded);
}

// TU-87-19
TEST(FlushPlanTest, EndsWithTheWrittenRangeThatReplacesTheOldTail) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, (100 * kKiB) + 100, 100)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = kEcc, .length = kEcc + 200, .first_block = 900}};

  // When
  const std::vector<FileExtent> result =
      replace_extents(extents, placement, kPhysical, (2 * kEcc) + 200);

  // Then
  ASSERT_EQ(result.size(), 2U);
  EXPECT_EQ(result[0].length, kEcc);
  EXPECT_EQ(result[1].location.logical_block_number, 900U);
  EXPECT_EQ(result[1].file_offset + result[1].length, (2 * kEcc) + 200);
}

// TU-87-20
TEST(FlushPlanTest, JoinsAdjacentHoles) {
  // Given
  const std::vector<FileExtent> extents{unallocated(0, kEcc), unallocated(kEcc, kEcc)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 3 * kEcc, .length = 10, .first_block = 900}};

  // When
  const std::vector<FileExtent> result =
      replace_extents(extents, placement, kPhysical, (3 * kEcc) + 10);

  // Then
  ASSERT_EQ(result.size(), 2U);
  EXPECT_EQ(result[0].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(result[0].length, 3 * kEcc);
}

// TU-87-21
TEST(FlushPlanTest, DoesNotJoinExtentsInDifferentPartitions) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kEcc, 100), recorded(kEcc, kEcc, 132, 1)};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, {}, kPhysical, 2 * kEcc);

  // Then
  EXPECT_EQ(result.size(), 2U);
}

// TU-87-22
TEST(FlushPlanTest, DoesNotJoinAfterAnExtentWithAPartialBlock) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, 3000, 100), recorded(3000, 2048, 102)};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, {}, kPhysical, 5048);

  // Then
  EXPECT_EQ(result.size(), 2U);
}

// TU-87-23
TEST(FlushPlanTest, KeepsAReservationAfterAWrittenTailOnABlockBoundary) {
  // Given
  FileExtent reserved = recorded(0, kEcc, 100);
  reserved.kind = ExtentKind::kNotRecorded;
  const std::vector<FileExtent> extents{reserved};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 0, .length = 10, .first_block = 500}};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, placement, kPhysical, 10);

  // Then
  ASSERT_EQ(result.size(), 2U);
  EXPECT_EQ(result[0].kind, ExtentKind::kRecorded);
  EXPECT_EQ(result[0].length, kLogicalBlockSize);
  EXPECT_EQ(result[1].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(result[1].file_offset, kLogicalBlockSize);
  EXPECT_EQ(result[1].length, kEcc - kLogicalBlockSize);
  EXPECT_EQ(result[1].location.logical_block_number, 101U);
}

// TU-87-24
TEST(FlushPlanTest, CutsEveryExtentThatAWrittenRangeCovers) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kEcc, 100), recorded(2 * kEcc, kEcc, 300)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 32 * kKiB, .length = 2 * kEcc, .first_block = 900}};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, placement, kPhysical, 3 * kEcc);

  // Then
  ASSERT_EQ(result.size(), 3U);
  EXPECT_EQ(result[0].length, 32 * kKiB);
  EXPECT_EQ(result[1].location.logical_block_number, 900U);
  EXPECT_EQ(result[2].file_offset, (2 * kEcc) + (32 * kKiB));
  EXPECT_EQ(result[2].location.logical_block_number, 316U);
}

// TU-87-25
TEST(FlushPlanTest, LeavesOutEccBlocksAfterTheLogicalSize) {
  // Given
  const std::vector<ByteRange> pieces{piece(0, 10), piece(200 * kKiB, 10)};

  // When
  const std::vector<FlushRange> ranges = flush_ranges(pieces, 100 * kKiB, 100 * kKiB, false);

  // Then
  ASSERT_EQ(ranges.size(), 1U);
  EXPECT_TRUE(same_range(ranges[0], 0, kEcc));
}

// TU-87-26
TEST(FlushPlanTest, KeepsExtentsAfterTheFileSize) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kEcc, 100), recorded(kEcc, kEcc, 300)};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, {}, kPhysical, 10);

  // Then
  ASSERT_EQ(result.size(), 2U);
  EXPECT_EQ(result[0].length, kEcc);
  EXPECT_EQ(result[1].location.logical_block_number, 300U);
}

// TU-87-27
TEST(FlushPlanTest, EndsWithAHoleUpToTheFileSize) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kEcc, 100)};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, {}, kPhysical, 2 * kEcc);

  // Then
  ASSERT_EQ(result.size(), 2U);
  EXPECT_EQ(result[0].kind, ExtentKind::kRecorded);
  EXPECT_EQ(result[1].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(result[1].file_offset, kEcc);
  EXPECT_EQ(result[1].length, kEcc);
}

// TU-87-28
TEST(FlushPlanTest, KeepsAnExtentAfterTheWrittenRange) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kEcc, 100), recorded(kEcc, kEcc, 300)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 0, .length = kEcc, .first_block = 500}};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, placement, kPhysical, 2 * kEcc);

  // Then
  ASSERT_EQ(result.size(), 2U);
  EXPECT_EQ(result[0].location.logical_block_number, 500U);
  EXPECT_EQ(result[1].file_offset, kEcc);
  EXPECT_EQ(result[1].length, kEcc);
  EXPECT_EQ(result[1].location.logical_block_number, 300U);
}

// TU-87-29
TEST(FlushPlanTest, SplitsAHoleLongerThanTheMaximumExtentLength) {
  // Given
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 0, .length = kEcc, .first_block = 500}};
  const std::uint64_t size = kEcc + kMaxExtentLength + kEcc;

  // When
  const std::vector<FileExtent> result = replace_extents({}, placement, kPhysical, size);

  // Then
  ASSERT_EQ(result.size(), 3U);
  EXPECT_EQ(result[1].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(result[1].length, kMaxExtentLength);
  EXPECT_EQ(result[2].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(result[2].file_offset, kEcc + kMaxExtentLength);
  EXPECT_EQ(result[2].length, kEcc);
}

// TU-87-30
TEST(FlushPlanTest, DoesNotMoveTheLocationOfAHole) {
  // Given
  const std::vector<FileExtent> extents{unallocated(0, 3 * kEcc)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = kEcc, .length = kEcc, .first_block = 500}};

  // When
  const std::vector<FileExtent> result = replace_extents(extents, placement, kPhysical, 3 * kEcc);

  // Then
  ASSERT_EQ(result.size(), 3U);
  EXPECT_EQ(result[0].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(result[0].location.logical_block_number, 0U);
  EXPECT_EQ(result[2].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(result[2].location.logical_block_number, 0U);
}

// TU-87-31
TEST(FlushPlanTest, PacksTheLongestTailsFirstIntoTheFirstEccBlockTheyFit) {
  // Given
  const std::vector<std::uint64_t> lengths{10000, 40000, 30000};

  // When
  const std::vector<TailSlot> slots = pack_tails(lengths);

  // Then
  ASSERT_EQ(slots.size(), 3U);
  EXPECT_EQ(slots[1].ecc_block, 0U);
  EXPECT_EQ(slots[1].block_offset, 0U);
  EXPECT_EQ(slots[0].ecc_block, 0U);
  EXPECT_EQ(slots[0].block_offset, 20U);
  EXPECT_EQ(slots[2].ecc_block, 1U);
  EXPECT_EQ(slots[2].block_offset, 0U);
  EXPECT_EQ(slots[0].tail, 0U);
  EXPECT_EQ(slots[2].tail, 2U);
}

// TU-87-32
TEST(FlushPlanTest, PacksNothingWithoutTails) {
  // Given
  const std::vector<std::uint64_t> lengths;

  // When
  const std::vector<TailSlot> slots = pack_tails(lengths);

  // Then
  EXPECT_TRUE(slots.empty());
}

// TU-87-33
TEST(FlushPlanTest, RoundsATailUpToLogicalBlocks) {
  // Given
  const std::vector<std::uint64_t> lengths{2049, 2049};

  // When
  const std::vector<TailSlot> slots = pack_tails(lengths);

  // Then
  ASSERT_EQ(slots.size(), 2U);
  EXPECT_EQ(slots[0].ecc_block, 0U);
  EXPECT_EQ(slots[0].block_offset, 0U);
  EXPECT_EQ(slots[1].ecc_block, 0U);
  EXPECT_EQ(slots[1].block_offset, 2U);
}

// TU-87-34
TEST(FlushPlanTest, TakesNoTailFromNoRanges) {
  // Given
  std::vector<FlushRange> ranges;

  // When
  const std::optional<FlushRange> tail = take_tail(ranges);

  // Then
  EXPECT_FALSE(tail.has_value());
}

// TU-87-35
TEST(FlushPlanTest, TakesNoTailWhenTheLastRangeIsWhole) {
  // Given
  std::vector<FlushRange> ranges{FlushRange{.offset = 0, .length = kEccBlockSize}};

  // When
  const std::optional<FlushRange> tail = take_tail(ranges);

  // Then
  EXPECT_FALSE(tail.has_value());
  EXPECT_EQ(ranges.size(), 1U);
}

// TU-87-36
TEST(FlushPlanTest, TakesTheTailOffTheRanges) {
  // Given
  std::vector<FlushRange> ranges{FlushRange{.offset = 0, .length = kEccBlockSize},
                                 FlushRange{.offset = kEccBlockSize, .length = 100}};

  // When
  const std::optional<FlushRange> tail = take_tail(ranges);

  // Then
  ASSERT_TRUE(tail.has_value());
  EXPECT_EQ(tail->offset, kEccBlockSize);
  EXPECT_EQ(tail->length, 100U);
  ASSERT_EQ(ranges.size(), 1U);
  EXPECT_EQ(ranges.front().length, kEccBlockSize);
}

constexpr DataArea kArea{.physical = 0, .first_ecc_block = 0, .block_count = 4096};

FileExtent extent_of(ExtentKind kind, std::uint64_t file_offset, std::uint64_t length,
                     std::uint32_t block, PartitionRef partition = 0) {
  return FileExtent{.file_offset = file_offset,
                    .length = length,
                    .location = LogicalBlockAddress{.logical_block_number = block,
                                                    .partition_reference_number = partition},
                    .kind = kind};
}

FileExtent reserved_at(std::uint64_t file_offset, std::uint64_t length, std::uint32_t block) {
  return extent_of(ExtentKind::kNotRecorded, file_offset, length, block);
}

// 分けた部分を、予約の位置（予約でなければ値なし）と長さの列にする。
using Parts = std::vector<std::pair<std::optional<std::uint32_t>, std::uint64_t>>;

Parts parts_of(const std::vector<FileExtent>& extents, std::uint64_t length,
               const DataArea& area = kArea) {
  Parts parts;
  const std::array<FlushRange, 1> range{FlushRange{.offset = 0, .length = length}};
  for (const PlannedRange& planned : split_reserved(range, extents, area)) {
    parts.emplace_back(planned.first_block, planned.range.length);
  }
  return parts;
}

// TU-87-37
TEST(FlushPlanTest, PlansAWholeRangeIntoItsReservation) {
  EXPECT_EQ(parts_of({reserved_at(0, std::uint64_t{2} * kEccBlockSize, 320)},
                     std::uint64_t{2} * kEccBlockSize),
            (Parts{{320U, std::uint64_t{2} * kEccBlockSize}}));
}

// TU-87-38
TEST(FlushPlanTest, SplitsTheReservedPartOutOfARange) {
  const std::vector<FileExtent> extents{
      extent_of(ExtentKind::kRecorded, 0, kEccBlockSize, 64),
      reserved_at(kEccBlockSize, kEccBlockSize, 320),
      extent_of(ExtentKind::kRecorded, std::uint64_t{2} * kEccBlockSize, kEccBlockSize, 128)};

  EXPECT_EQ(
      parts_of(extents, std::uint64_t{3} * kEccBlockSize),
      (Parts{{std::nullopt, kEccBlockSize}, {320U, kEccBlockSize}, {std::nullopt, kEccBlockSize}}));
}

// TU-87-39
TEST(FlushPlanTest, IgnoresAReservationThatDoesNotStartAtAnEccBlock) {
  EXPECT_EQ(parts_of({reserved_at(0, std::uint64_t{2} * kEccBlockSize, 321)}, kEccBlockSize),
            (Parts{{std::nullopt, kEccBlockSize}}));
}

// TU-87-40
TEST(FlushPlanTest, PlansATailIntoAWhollyReservedEccBlock) {
  EXPECT_EQ(parts_of({reserved_at(0, kEccBlockSize, 320)}, 100), (Parts{{320U, 100}}));
}

// TU-87-41
TEST(FlushPlanTest, IgnoresAReservationBeyondThePartition) {
  EXPECT_EQ(parts_of({reserved_at(0, kEccBlockSize, 4096)}, kEccBlockSize),
            (Parts{{std::nullopt, kEccBlockSize}}));
}

// TU-87-42
TEST(FlushPlanTest, IgnoresAPartlyReservedEccBlock) {
  EXPECT_EQ(parts_of({reserved_at(0, kEccBlockSize / 2, 320)}, 100), (Parts{{std::nullopt, 100}}));
}

// TU-87-43
TEST(FlushPlanTest, SeparatesReservationsThatDoNotContinue) {
  EXPECT_EQ(
      parts_of({reserved_at(0, kEccBlockSize, 320), reserved_at(kEccBlockSize, kEccBlockSize, 640)},
               std::uint64_t{2} * kEccBlockSize),
      (Parts{{320U, kEccBlockSize}, {640U, kEccBlockSize}}));
}

// TU-87-44
TEST(FlushPlanTest, IgnoresAReservationInAnotherPartition) {
  EXPECT_EQ(
      parts_of({extent_of(ExtentKind::kNotRecorded, 0, kEccBlockSize, 320, 1)}, kEccBlockSize),
      (Parts{{std::nullopt, kEccBlockSize}}));
}

// TU-87-45
TEST(FlushPlanTest, IgnoresAReservationAfterTheRange) {
  EXPECT_EQ(parts_of({reserved_at(kEccBlockSize, kEccBlockSize, 320)}, kEccBlockSize),
            (Parts{{std::nullopt, kEccBlockSize}}));
}

// TU-87-46
TEST(FlushPlanTest, AlignsTheReservationToTheFirstEccBlock) {
  EXPECT_EQ(parts_of({reserved_at(0, kEccBlockSize, 36)}, kEccBlockSize,
                     DataArea{.physical = 0, .first_ecc_block = 4, .block_count = 4096}),
            (Parts{{36U, kEccBlockSize}}));
}

// TU-87-47
TEST(FlushPlanTest, PlansThePartBeyondTheExtentsOutsideTheReservation) {
  EXPECT_EQ(parts_of({reserved_at(0, kEccBlockSize, 320)}, std::uint64_t{2} * kEccBlockSize),
            (Parts{{320U, kEccBlockSize}, {std::nullopt, kEccBlockSize}}));
}

// TU-87-48
TEST(FlushPlanTest, JoinsReservationsThatContinue) {
  constexpr std::uint64_t kHalfMore = kEccBlockSize + (kEccBlockSize / 2);
  EXPECT_EQ(parts_of({reserved_at(0, kHalfMore, 320), reserved_at(kHalfMore, kHalfMore, 368)},
                     std::uint64_t{3} * kEccBlockSize),
            (Parts{{320U, std::uint64_t{3} * kEccBlockSize}}));
}

// TU-87-49
TEST(FlushPlanTest, PlansOutsideAnyReservationWithoutExtents) {
  EXPECT_EQ(parts_of({}, kEccBlockSize), (Parts{{std::nullopt, kEccBlockSize}}));
}

Node file_node(std::uint64_t size, FileContent content) {
  InodeAttr attr;
  attr.kind = FileKind::kRegular;
  attr.size = size;
  return Node(attr, {}, std::move(content), size, false, nullptr, {});
}

// TU-87-50
TEST(FlushPlanTest, SeparatesTheTailThatCanBePacked) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, (2 * kEcc) + 100)};

  // When
  const FilePlan packed = plan_file(file_node(0, std::vector<FileExtent>{}), dirty,
                                    (2 * kEcc) + 100, kArea, true, 65536);

  // Then
  ASSERT_EQ(packed.ranges.size(), 1U);
  EXPECT_TRUE(same_range(packed.ranges[0].range, 0, 2 * kEcc));
  ASSERT_TRUE(packed.tail.has_value());
  EXPECT_TRUE(same_range(*packed.tail, 2 * kEcc, 100));
}

// TU-87-53
TEST(FlushPlanTest, KeepsTheTailInItsReservation) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, 100)};
  const FileContent content = std::vector<FileExtent>{reserved_at(0, kEccBlockSize, 320)};

  // When
  const FilePlan plan = plan_file(file_node(100, content), dirty, 100, kArea, true, 65536);

  // Then
  EXPECT_FALSE(plan.tail.has_value());
  ASSERT_EQ(plan.ranges.size(), 1U);
  EXPECT_EQ(plan.ranges[0].first_block, 320U);
}

// TU-87-54
TEST(FlushPlanTest, KeepsTheTailOfAFileWithManyExtents) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, 100)};
  const FileContent content = std::vector<FileExtent>{unallocated(0, 100)};

  // When
  const FilePlan plan = plan_file(file_node(100, content), dirty, 100, kArea, true, 2);

  // Then
  EXPECT_FALSE(plan.tail.has_value());
  EXPECT_EQ(plan.ranges.size(), 1U);
}

std::uint64_t packed_blocks(const std::vector<std::uint64_t>& lengths) {
  std::uint64_t blocks = 0;
  for (const TailSlot& slot : pack_tails(lengths)) {
    blocks = std::max<std::uint64_t>(blocks, slot.ecc_block + 1);
  }
  return blocks;
}

// TU-87-51
TEST(FlushPlanTest, CountsTailsAsTheyArePacked) {
  const std::vector<std::vector<std::uint64_t>> cases{
      {100},
      {kEcc - 1, 1},
      {40 * kKiB, 40 * kKiB, 20 * kKiB, 20 * kKiB, 4 * kKiB},
      {30 * kKiB, 30 * kKiB, 30 * kKiB, 4 * kKiB, 4 * kKiB, 34 * kKiB},
      std::vector<std::uint64_t>(33, 2 * kKiB),
      std::vector<std::uint64_t>(5, 20 * kKiB),
      {20 * kKiB, 20 * kKiB, 20 * kKiB, 20 * kKiB, 4 * kKiB, 4 * kKiB, 44 * kKiB}};
  for (const std::vector<std::uint64_t>& lengths : cases) {
    EccDemand demand;
    for (const std::uint64_t length : lengths) {
      demand.add_tail(length);
    }
    EXPECT_EQ(demand.ecc_blocks(), packed_blocks(lengths)) << lengths.size();
  }
}

// TU-87-52
TEST(FlushPlanTest, RemovesADemandThatWasAdded) {
  // Given
  EccDemand demand;
  demand.add_blocks(3);
  demand.add_tail(40 * kKiB);
  EccDemand other;
  other.add_blocks(5);
  other.add_tail(40 * kKiB);

  // When
  demand.add(other);
  const std::uint64_t both = demand.ecc_blocks();
  demand.remove(other);

  // Then
  EXPECT_EQ(both, 10U);
  EXPECT_EQ(demand.ecc_blocks(), 4U);
}

bool same_piece(const ByteRange& range, std::uint64_t offset, std::uint64_t length) {
  return range.offset == offset && range.length == length;
}

bool same_placement(const DataPlacement& placed, const DataPlacement& expected) {
  return placed.file_offset == expected.file_offset && placed.length == expected.length &&
         placed.first_block == expected.first_block && placed.kind == expected.kind;
}

// TU-87-55
TEST(FlushPlanTest, KeepsTheUnwrittenPartsOfAReservation) {
  // Given
  const std::vector<ByteRange> dirty{piece(5000, 100)};
  const FileContent content = std::vector<FileExtent>{reserved_at(0, kEcc, 320)};

  // When
  const FilePlan plan = plan_file(file_node(kEcc, content), dirty, 5100, kArea, true, 65536);

  // Then
  ASSERT_EQ(plan.ranges.size(), 1U);
  const std::vector<ByteRange>& kept = plan.ranges[0].kept;
  ASSERT_EQ(kept.size(), 2U);
  EXPECT_TRUE(same_piece(kept[0], 0, 4096));
  EXPECT_TRUE(same_piece(kept[1], 6144, kEcc - 6144));
}

// TU-87-56
TEST(FlushPlanTest, WritesATailBesideAReservationWithoutPackingIt) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, 100)};
  const FileContent content =
      std::vector<FileExtent>{recorded(0, 2048, 64), reserved_at(2048, kEcc - 2048, 321)};

  // When
  const FilePlan plan = plan_file(file_node(100, content), dirty, 100, kArea, true, 65536);

  // Then
  EXPECT_FALSE(plan.tail.has_value());
  ASSERT_EQ(plan.ranges.size(), 1U);
  EXPECT_FALSE(plan.ranges[0].first_block.has_value());
  EXPECT_FALSE(plan.moving.empty());
}

// TU-87-57
TEST(FlushPlanTest, RecordsTheWholeReservationOfAFileWithManyExtents) {
  // Given
  const std::vector<ByteRange> dirty{piece(5000, 100)};
  const FileContent content = std::vector<FileExtent>{reserved_at(0, kEcc, 320)};

  // When: エクステント 1 個に、残す予約 2 個の 2 倍を足した 5 が、上限 10 の半分になる
  const FilePlan plan = plan_file(file_node(kEcc, content), dirty, 5100, kArea, true, 10);

  // Then
  ASSERT_EQ(plan.ranges.size(), 1U);
  EXPECT_TRUE(plan.ranges[0].kept.empty());
}

// TU-87-58
TEST(FlushPlanTest, MovesTheRegionOfRecordedData) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, 100)};
  const FileContent content =
      std::vector<FileExtent>{recorded(0, kEcc, 64), reserved_at(kEcc, kEcc, 320)};

  // When
  const FilePlan plan = plan_file(file_node(2 * kEcc, content), dirty, 100, kArea, true, 65536);

  // Then
  ASSERT_EQ(plan.ranges.size(), 1U);
  EXPECT_FALSE(plan.moving.empty());
}

// TU-87-59
TEST(FlushPlanTest, PlacesOnlyTheWrittenPartsInAReservation) {
  // Given
  const PlannedRange planned{.range = FlushRange{.offset = kEcc, .length = kEcc},
                             .first_block = 320,
                             .kept = {piece(kEcc + 4096, 8192)}};
  const std::array<DataRun, 1> runs{DataRun{.first_block = 320, .ecc_blocks = 1}};

  // When
  const std::vector<DataPlacement> placed = place_range(planned, runs);

  // Then
  ASSERT_EQ(placed.size(), 2U);
  EXPECT_TRUE(same_placement(
      placed[0], DataPlacement{.file_offset = kEcc, .length = 4096, .first_block = 320}));
  EXPECT_TRUE(same_placement(
      placed[1],
      DataPlacement{.file_offset = kEcc + 12288, .length = kEcc - 12288, .first_block = 326}));
}

// TU-87-60
TEST(FlushPlanTest, MovesTheUnwrittenReservationToTheNewRun) {
  // Given
  const PlannedRange planned{.range = FlushRange{.offset = kEcc, .length = 100},
                             .first_block = std::nullopt,
                             .kept = {piece(kEcc + 4096, kEcc - 4096)}};
  const std::array<DataRun, 1> runs{DataRun{.first_block = 640, .ecc_blocks = 1}};

  // When
  const std::vector<DataPlacement> placed = place_range(planned, runs);

  // Then
  ASSERT_EQ(placed.size(), 2U);
  EXPECT_TRUE(same_placement(
      placed[0], DataPlacement{.file_offset = kEcc, .length = 100, .first_block = 640}));
  EXPECT_TRUE(same_placement(placed[1], DataPlacement{.file_offset = kEcc + 4096,
                                                      .length = kEcc - 4096,
                                                      .first_block = 642,
                                                      .kind = ExtentKind::kNotRecorded}));
}

// TU-87-61
TEST(FlushPlanTest, SplitsAnUnwrittenReservationAcrossRuns) {
  // Given
  const PlannedRange planned{.range = FlushRange{.offset = 0, .length = 2 * kEcc},
                             .first_block = std::nullopt,
                             .kept = {piece(kEcc / 2, kEcc)}};
  const std::array<DataRun, 2> runs{DataRun{.first_block = 640, .ecc_blocks = 1},
                                    DataRun{.first_block = 960, .ecc_blocks = 1}};

  // When
  const std::vector<DataPlacement> placed = place_range(planned, runs);

  // Then
  ASSERT_EQ(placed.size(), 4U);
  EXPECT_TRUE(same_placement(placed[1], DataPlacement{.file_offset = kEcc / 2,
                                                      .length = kEcc / 2,
                                                      .first_block = 656,
                                                      .kind = ExtentKind::kNotRecorded}));
  EXPECT_TRUE(same_placement(placed[2], DataPlacement{.file_offset = kEcc,
                                                      .length = kEcc / 2,
                                                      .first_block = 960,
                                                      .kind = ExtentKind::kNotRecorded}));
}

// TU-87-62
TEST(FlushPlanTest, EndsTheExtentsWithTheMovedReservationBeyondTheSize) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, 2048, 64), reserved_at(2048, kEcc - 2048, 321)};
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 0, .length = 100, .first_block = 640},
      DataPlacement{.file_offset = 2048,
                    .length = kEcc - 2048,
                    .first_block = 641,
                    .kind = ExtentKind::kNotRecorded}};

  // When
  const std::vector<FileExtent> replaced = replace_extents(extents, placement, kPhysical, 100);

  // Then
  ASSERT_EQ(replaced.size(), 2U);
  EXPECT_EQ(replaced[0].length, 2048U);
  EXPECT_EQ(replaced[1].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(replaced[1].location.logical_block_number, 641U);
  EXPECT_EQ(replaced[1].file_offset + replaced[1].length, kEcc);
}

PlannedRange planned_at(std::uint64_t offset, std::uint64_t length,
                        std::optional<std::uint32_t> block = std::nullopt) {
  return PlannedRange{
      .range = FlushRange{.offset = offset, .length = length}, .first_block = block, .kept = {}};
}

// TU-87-63
TEST(FlushPlanTest, CutsThePlanWhereTheSpaceRunsOut) {
  // Given
  FilePlan plan;
  plan.ranges = {planned_at(0, kEcc), planned_at(2 * kEcc, 3 * kEcc), planned_at(8 * kEcc, kEcc)};
  plan.moving = {0, 2, 3, 4, 8};

  // When
  const FilePlan part = leading_part(plan, 3, {});

  // Then
  ASSERT_EQ(part.ranges.size(), 2U);
  EXPECT_TRUE(same_range(part.ranges[0].range, 0, kEcc));
  EXPECT_TRUE(same_range(part.ranges[1].range, 2 * kEcc, 2 * kEcc));
}

// TU-87-64
TEST(FlushPlanTest, TakesOnlyTheLeadingReservedRangeWithoutSpace) {
  // Given
  FilePlan plan;
  plan.ranges = {planned_at(0, kEcc, 320), planned_at(kEcc, kEcc), planned_at(2 * kEcc, kEcc, 640)};
  plan.moving = {1};

  // When
  const FilePlan part = leading_part(plan, 0, {});

  // Then
  ASSERT_EQ(part.ranges.size(), 1U);
  EXPECT_EQ(part.ranges[0].first_block, 320U);
}

// TU-87-65
TEST(FlushPlanTest, TakesEveryRangeButTheTailWhenTheSpaceSuffices) {
  // Given
  FilePlan plan;
  plan.ranges = {planned_at(0, kEcc), planned_at(2 * kEcc, 100)};
  plan.tail = FlushRange{.offset = 4 * kEcc, .length = 100};
  plan.moving = {0, 2};

  // When
  const FilePlan part = leading_part(plan, 2, {});

  // Then
  ASSERT_EQ(part.ranges.size(), 2U);
  EXPECT_TRUE(same_range(part.ranges[1].range, 2 * kEcc, 100));
  EXPECT_FALSE(part.tail.has_value());
}

// TU-87-68
TEST(FlushPlanTest, MovesNoRegionWhenWritingOutsideTheExtents) {
  // Given
  const std::vector<ByteRange> dirty{piece(kEcc, kEcc)};
  const FileContent content =
      std::vector<FileExtent>{recorded(0, kEcc, 64), unallocated(kEcc, kEcc)};

  // When
  const FilePlan plan =
      plan_file(file_node(2 * kEcc, content), dirty, 2 * kEcc, kArea, true, 65536);

  // Then
  ASSERT_EQ(plan.ranges.size(), 1U);
  EXPECT_TRUE(plan.moving.empty());
}

// TU-87-69
TEST(FlushPlanTest, MovesNoRegionWhenWritingIntoAReservation) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, kEcc)};
  const FileContent content = std::vector<FileExtent>{reserved_at(0, kEcc, 320)};

  // When
  const FilePlan plan = plan_file(file_node(kEcc, content), dirty, kEcc, kArea, true, 65536);

  // Then
  ASSERT_EQ(plan.ranges.size(), 1U);
  EXPECT_TRUE(plan.ranges[0].first_block.has_value());
  EXPECT_TRUE(plan.moving.empty());
}

// TU-87-70
TEST(FlushPlanTest, HoldsSpaceForARequiredPieceBehindTheCut) {
  // Given
  FilePlan plan;
  plan.ranges = {planned_at(0, 4 * kEcc), planned_at(6 * kEcc, 3 * kEcc)};
  const std::array<std::uint64_t, 1> required{7};
  plan.moving = {0, 1, 2, 3, 6, 7, 8};

  // When
  const FilePlan part = leading_part(plan, 3, required);

  // Then
  ASSERT_EQ(part.ranges.size(), 2U);
  EXPECT_TRUE(same_range(part.ranges[0].range, 0, 2 * kEcc));
  EXPECT_TRUE(same_range(part.ranges[1].range, 7 * kEcc, kEcc));
}

// TU-87-71
TEST(FlushPlanTest, HoldsSpaceForARequiredTail) {
  // Given
  FilePlan plan;
  plan.ranges = {planned_at(0, 4 * kEcc)};
  plan.tail = FlushRange{.offset = 5 * kEcc, .length = 100};
  const std::array<std::uint64_t, 1> required{5};
  plan.moving = {0, 1, 2, 3};

  // When
  const FilePlan part = leading_part(plan, 3, required);

  // Then
  ASSERT_EQ(part.ranges.size(), 1U);
  EXPECT_TRUE(same_range(part.ranges[0].range, 0, 2 * kEcc));
  ASSERT_TRUE(part.tail.has_value());
  EXPECT_TRUE(same_range(*part.tail, 5 * kEcc, 100));
}

// TU-87-72
TEST(FlushPlanTest, TakesNothingWhenTheRequiredPiecesDoNotFit) {
  // Given
  FilePlan plan;
  plan.ranges = {planned_at(0, 4 * kEcc)};
  plan.tail = FlushRange{.offset = 5 * kEcc, .length = 100};
  const std::array<std::uint64_t, 3> required{1, 2, 5};
  plan.moving = {0, 1, 2, 3};

  // When
  const FilePlan part = leading_part(plan, 2, required);

  // Then
  EXPECT_TRUE(part.ranges.empty());
  EXPECT_FALSE(part.tail.has_value());
}

// TU-87-73
TEST(FlushPlanTest, TakesARequiredPieceFromTheMiddleOfAReservation) {
  // Given
  FilePlan plan;
  plan.ranges = {planned_at(0, kEcc), planned_at(2 * kEcc, 3 * kEcc, 320)};
  plan.ranges[1].kept = {piece((2 * kEcc) + 4096, 2 * kEcc)};
  const std::array<std::uint64_t, 1> required{3};
  plan.moving = {0};

  // When
  const FilePlan part = leading_part(plan, 0, required);

  // Then
  ASSERT_EQ(part.ranges.size(), 1U);
  EXPECT_TRUE(same_range(part.ranges[0].range, 3 * kEcc, kEcc));
  EXPECT_EQ(part.ranges[0].first_block, 352U);
  ASSERT_FALSE(part.ranges[0].kept.empty());
  EXPECT_EQ(part.ranges[0].kept.front().offset, 3 * kEcc);
}

// TU-87-74
TEST(FlushPlanTest, MovesNoRegionWhenTheExtentsAreBehindTheWrite) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, kEcc)};
  const FileContent content =
      std::vector<FileExtent>{unallocated(0, kEcc), recorded(kEcc, kEcc, 64)};

  // When
  const FilePlan plan = plan_file(file_node(2 * kEcc, content), dirty, kEcc, kArea, true, 65536);

  // Then
  ASSERT_EQ(plan.ranges.size(), 1U);
  EXPECT_TRUE(plan.moving.empty());
}

// TU-87-75
TEST(FlushPlanTest, PacksATailWhenTheReservationIsBehindItsEccBlock) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, 100)};
  const FileContent content =
      std::vector<FileExtent>{recorded(0, kEcc, 64), reserved_at(kEcc, kEcc, 320)};

  // When
  const FilePlan plan = plan_file(file_node(100, content), dirty, 100, kArea, true, 65536);

  // Then
  EXPECT_TRUE(plan.tail.has_value());
  EXPECT_TRUE(plan.ranges.empty());
}

// TU-87-76
TEST(FlushPlanTest, LeavesPartsThatFreeNothingOutOfAPartialPlan) {
  // Given
  FilePlan plan;
  plan.ranges = {planned_at(0, 4 * kEcc)};
  plan.moving = {2};

  // When
  const FilePlan part = leading_part(plan, 3, {});

  // Then
  ASSERT_EQ(part.ranges.size(), 1U);
  EXPECT_EQ(part.ranges[0].range.offset, 2 * kEcc);
  EXPECT_EQ(part.ranges[0].range.length, kEcc);
}

// TU-87-77
TEST(FlushPlanTest, ListsOnlyThePartsThatMoveARegion) {
  // Given
  const std::vector<ByteRange> dirty{piece(0, 3 * kEcc)};
  const FileContent content = std::vector<FileExtent>{recorded(kEcc, kEcc, 64)};

  // When
  const FilePlan plan =
      plan_file(file_node(2 * kEcc, content), dirty, 3 * kEcc, kArea, true, 65536);

  // Then
  ASSERT_EQ(plan.ranges.size(), 1U);
  EXPECT_EQ(plan.moving, (std::vector<std::uint64_t>{1}));
}

// TU-87-78
TEST(FlushPlanTest, MovesOnlyTheChosenReservedRange) {
  // Given
  FilePlan plan;
  plan.ranges = {
      PlannedRange{
          .range = FlushRange{.offset = kEccBlockSize, .length = std::uint64_t{2} * kEccBlockSize},
          .first_block = 64,
          .kept = {}},
      PlannedRange{
          .range = FlushRange{.offset = std::uint64_t{4} * kEccBlockSize, .length = kEccBlockSize},
          .first_block = 256,
          .kept = {}},
      PlannedRange{
          .range = FlushRange{.offset = std::uint64_t{6} * kEccBlockSize, .length = kEccBlockSize},
          .first_block = std::nullopt,
          .kept = {}}};
  plan.moving = {6};

  // When
  const FilePlan moved = move_reserved(plan, {0});

  // Then
  ASSERT_EQ(moved.ranges.size(), 3U);
  EXPECT_EQ(moved.ranges[0].first_block, std::nullopt);
  EXPECT_EQ(moved.ranges[0].range.length, std::uint64_t{2} * kEccBlockSize);
  EXPECT_EQ(moved.ranges[1].first_block, 256U);
  EXPECT_EQ(moved.moving, (std::vector<std::uint64_t>{1, 2, 6}));
}

}  // namespace
}  // namespace rurifs
