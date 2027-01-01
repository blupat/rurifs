#include "rurifs/fs/extent_edit.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "rurifs/common/types.hpp"

namespace rurifs {
namespace {

FileExtent recorded(std::uint64_t offset, std::uint64_t length, std::uint32_t block) {
  return FileExtent{.file_offset = offset,
                    .length = length,
                    .location = LogicalBlockAddress{.logical_block_number = block,
                                                    .partition_reference_number = 0},
                    .kind = ExtentKind::kRecorded};
}

FileExtent hole(std::uint64_t offset, std::uint64_t length) {
  return FileExtent{
      .file_offset = offset, .length = length, .location = {}, .kind = ExtentKind::kNotAllocated};
}

constexpr std::uint64_t kBlock = kLogicalBlockSize;

// TU-89-01
TEST(ExtentEditTest, CutsTheExtentContainingTheNewSize) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, 4 * kBlock, 100),
                                        recorded(4 * kBlock, kBlock, 200)};

  // When
  const std::vector<FileExtent> cut = cut_extents(extents, kBlock + 10);

  // Then
  ASSERT_EQ(cut.size(), 1U);
  EXPECT_EQ(cut[0].length, kBlock + 10);
  EXPECT_EQ(cut[0].location.logical_block_number, 100U);
}

// TU-89-02
TEST(ExtentEditTest, ExtendsAPartialLastExtentToTheBlockBoundary) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kBlock + 10, 100)};

  // When
  const std::vector<FileExtent> extended = extend_last_to_block(extents);

  // Then
  ASSERT_EQ(extended.size(), 1U);
  EXPECT_EQ(extended[0].length, 2 * kBlock);
}

// TU-89-03
TEST(ExtentEditTest, KeepsAnEmptyListWhenExtendingToTheBlockBoundary) {
  EXPECT_TRUE(extend_last_to_block({}).empty());
}

// TU-89-04
TEST(ExtentEditTest, MakesAHoleInTheMiddleOfAnExtent) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, 4 * kBlock, 100)};

  // When
  const std::vector<FileExtent> holed = set_hole(extents, kBlock, 3 * kBlock);

  // Then
  ASSERT_EQ(holed.size(), 3U);
  EXPECT_EQ(holed[0].length, kBlock);
  EXPECT_EQ(holed[1].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(holed[1].length, 2 * kBlock);
  EXPECT_EQ(holed[2].kind, ExtentKind::kRecorded);
  EXPECT_EQ(holed[2].location.logical_block_number, 103U);
}

// TU-89-05
TEST(ExtentEditTest, AddsAHoleBeyondTheCoveredRange) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kBlock, 100)};

  // When
  const std::vector<FileExtent> holed = set_hole(extents, 2 * kBlock, 3 * kBlock);

  // Then
  ASSERT_EQ(holed.size(), 2U);
  EXPECT_EQ(holed[1].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(holed[1].file_offset, kBlock);
  EXPECT_EQ(holed[1].length, 2 * kBlock);
}

// TU-89-06
TEST(ExtentEditTest, SplitsAHoleLongerThanTheLargestExtent) {
  // Given
  constexpr std::uint64_t kMaxExtent = 0x3FFFF800;

  // When
  const std::vector<FileExtent> holed = set_hole({}, 0, kMaxExtent + kBlock);

  // Then
  ASSERT_EQ(holed.size(), 2U);
  EXPECT_EQ(holed[0].length, kMaxExtent);
  EXPECT_EQ(holed[1].length, kBlock);
}

// TU-89-09
TEST(ExtentEditTest, FindsTheHolesAndTheRangeBeyondTheCoveredEnd) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kBlock, 100), hole(kBlock, kBlock)};

  // When
  const std::vector<ByteRange> holes = holes_in(extents, 0, 4 * kBlock);

  // Then
  ASSERT_EQ(holes.size(), 2U);
  EXPECT_EQ(holes[0].offset, kBlock);
  EXPECT_EQ(holes[0].length, kBlock);
  EXPECT_EQ(holes[1].offset, 2 * kBlock);
  EXPECT_EQ(holes[1].length, 2 * kBlock);
}

// TU-89-10
TEST(ExtentEditTest, FindsNoHoleInARecordedRange) {
  const std::vector<FileExtent> extents{recorded(0, 4 * kBlock, 100)};
  EXPECT_TRUE(holes_in(extents, kBlock, 2 * kBlock).empty());
}

// TU-89-11
TEST(ExtentEditTest, PlacesExtentsOverAHoleAndBeyondTheCoveredEnd) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kBlock, 100), hole(kBlock, 2 * kBlock)};
  FileExtent reserved = recorded(kBlock, kBlock, 300);
  reserved.kind = ExtentKind::kNotRecorded;
  FileExtent beyond = recorded(5 * kBlock, kBlock, 400);
  beyond.kind = ExtentKind::kNotRecorded;

  // When
  const std::vector<FileExtent> reservations{reserved, beyond};
  const std::vector<FileExtent> placed = place_extents(extents, reservations);

  // Then
  ASSERT_EQ(placed.size(), 4U);
  EXPECT_EQ(placed[1].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(placed[2].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(placed[2].file_offset, 2 * kBlock);
  EXPECT_EQ(placed[2].length, 3 * kBlock);
  EXPECT_EQ(placed[3].location.logical_block_number, 400U);
}

// TU-89-12
TEST(ExtentEditTest, ReportsTheEndOfTheCoveredRange) {
  const std::vector<FileExtent> extents{recorded(0, kBlock + 5, 100)};
  EXPECT_EQ(covered_end({}), 0U);
  EXPECT_EQ(covered_end(extents), kBlock + 5);
}

// TU-89-14
TEST(ExtentEditTest, FindsNoHoleOutsideTheRange) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kBlock, 100), hole(kBlock, kBlock),
                                        recorded(2 * kBlock, kBlock, 200)};

  // When
  const std::vector<ByteRange> holes = holes_in(extents, 0, kBlock);

  // Then
  EXPECT_TRUE(holes.empty());
}

// TU-89-15
TEST(ExtentEditTest, SplitsTheExtentThatCrossesThePlacedRange) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, 4 * kBlock, 100)};
  FileExtent reserved = recorded(kBlock, kBlock, 300);
  reserved.kind = ExtentKind::kNotRecorded;

  // When
  const std::vector<FileExtent> reservations{reserved};
  const std::vector<FileExtent> placed = place_extents(extents, reservations);

  // Then
  ASSERT_EQ(placed.size(), 3U);
  EXPECT_EQ(placed[0].length, kBlock);
  EXPECT_EQ(placed[1].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(placed[2].file_offset, 2 * kBlock);
  EXPECT_EQ(placed[2].length, 2 * kBlock);
  EXPECT_EQ(placed[2].location.logical_block_number, 102U);
}

// TU-89-16
TEST(ExtentEditTest, ReplacesEveryExtentThatThePlacedRangeCovers) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kBlock, 100), recorded(kBlock, kBlock, 200),
                                        recorded(2 * kBlock, kBlock, 300)};
  FileExtent reserved = recorded(0, 3 * kBlock, 400);
  reserved.kind = ExtentKind::kNotRecorded;

  // When
  const std::vector<FileExtent> reservations{reserved};
  const std::vector<FileExtent> placed = place_extents(extents, reservations);

  // Then
  ASSERT_EQ(placed.size(), 1U);
  EXPECT_EQ(placed[0].location.logical_block_number, 400U);
}

// TU-89-17
TEST(ExtentEditTest, CountsTheBytesBeyondTheExtentsAsUnplaced) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kBlock, 100)};
  const std::vector<ByteRange> ranges{ByteRange{.offset = kBlock, .length = 100}};

  // When
  const std::uint64_t unplaced = unplaced_bytes(extents, ranges);

  // Then
  EXPECT_EQ(unplaced, 100U);
}

// TU-89-18
TEST(ExtentEditTest, CountsOnlyTheHoleInsideARangeAsUnplaced) {
  // Given
  const std::vector<FileExtent> extents{recorded(0, kBlock, 100), hole(kBlock, kBlock),
                                        recorded(2 * kBlock, kBlock, 200)};
  const std::vector<ByteRange> ranges{ByteRange{.offset = 0, .length = 3 * kBlock}};

  // When
  const std::uint64_t unplaced = unplaced_bytes(extents, ranges);

  // Then
  EXPECT_EQ(unplaced, kBlock);
}

// TU-89-19
TEST(ExtentEditTest, TreatsAReservedExtentAsPlaced) {
  // Given
  FileExtent reserved = recorded(0, kBlock, 100);
  reserved.kind = ExtentKind::kNotRecorded;
  const std::vector<FileExtent> extents{reserved};
  const std::vector<ByteRange> ranges{ByteRange{.offset = 10, .length = 100}};

  // When
  const std::uint64_t unplaced = unplaced_bytes(extents, ranges);

  // Then
  EXPECT_EQ(unplaced, 0U);
}

// TU-89-20
TEST(ExtentEditTest, AddsUpTheUnplacedBytesOfEveryRange) {
  // Given
  const std::vector<FileExtent> extents{hole(0, 4 * kBlock)};
  const std::vector<ByteRange> ranges{ByteRange{.offset = 10, .length = 100},
                                      ByteRange{.offset = 2 * kBlock, .length = 200}};

  // When
  const std::uint64_t unplaced = unplaced_bytes(extents, ranges);

  // Then
  EXPECT_EQ(unplaced, 300U);
}

// TU-89-23
TEST(ExtentEditTest, ReleasesOnlyTheBlocksOfThePhysicalPartition) {
  // Given
  FileExtent reserved = recorded(kBlock, kBlock, 200);
  reserved.kind = ExtentKind::kNotRecorded;
  FileExtent elsewhere = recorded(3 * kBlock, kBlock, 300);
  elsewhere.location.partition_reference_number = 1;
  const std::vector<FileExtent> extents{recorded(0, kBlock, 100), reserved,
                                        hole(2 * kBlock, 3 * kBlock), elsewhere};

  // When
  const std::vector<BlockRange> released = released_blocks(extents, {}, 0);

  // Then
  ASSERT_EQ(released.size(), 2U);
  EXPECT_EQ(released[0].first_block, 100U);
  EXPECT_EQ(released[0].block_count, 1U);
  EXPECT_EQ(released[1].first_block, 200U);
  EXPECT_EQ(released[1].block_count, 1U);
}

}  // namespace
}  // namespace rurifs
