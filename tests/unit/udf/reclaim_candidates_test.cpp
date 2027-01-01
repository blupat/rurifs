#include "rurifs/udf/reclaim_candidates.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

namespace rurifs {
namespace {

using Ranges = std::vector<BlockRange>;

constexpr PartitionRef kPhysical = 0;
constexpr PartitionRef kMetadata = 1;

// `used` だけが使用中の、`block_count` ブロックのビット列（1 が空き）
std::vector<std::byte> bitmap_of(std::uint32_t block_count,
                                 std::initializer_list<std::uint32_t> used) {
  std::vector<std::byte> bitmap((block_count + 7) / 8, std::byte{0xFF});
  for (const std::uint32_t block : used) {
    bitmap[block / 8] &= static_cast<std::byte>(~(1U << (block % 8)));
  }
  return bitmap;
}

RecordedBitmap recorded(std::uint32_t block_count, std::span<const std::byte> bitmap) {
  return RecordedBitmap(FreeSpaceMap(bitmap, block_count, {}));
}

BlockCandidates both(const Ranges& ranges) {
  return BlockCandidates{.physical = ranges, .metadata = ranges};
}

LogicalBlockAddress address(PartitionRef partition, std::uint32_t block) {
  return LogicalBlockAddress{.logical_block_number = block,
                             .partition_reference_number = partition};
}

// TU-111-01
TEST(RecordedBitmapTest, ReportsABlockThatBecomesUsed) {
  // Given
  const RecordedBitmap bitmap = recorded(64, bitmap_of(64, {}));

  // When
  const BitmapChange change = bitmap.compare(bitmap_of(64, {3}), {0, 64});

  // Then
  EXPECT_EQ(change.used, (Ranges{{3, 1}}));
  EXPECT_TRUE(change.freed.empty());
}

// TU-111-02
TEST(RecordedBitmapTest, ReportsABlockThatBecomesFree) {
  // Given
  const RecordedBitmap bitmap = recorded(64, bitmap_of(64, {3}));

  // When
  const BitmapChange change = bitmap.compare(bitmap_of(64, {}), {0, 64});

  // Then
  EXPECT_TRUE(change.used.empty());
  EXPECT_EQ(change.freed, (Ranges{{3, 1}}));
}

// TU-111-03
TEST(RecordedBitmapTest, ReportsNothingForTheSameBitmap) {
  // Given
  const RecordedBitmap bitmap = recorded(64, bitmap_of(64, {3}));

  // When
  const BitmapChange change = bitmap.compare(bitmap_of(64, {3}), {0, 64});

  // Then
  EXPECT_TRUE(change.used.empty());
  EXPECT_TRUE(change.freed.empty());
}

// TU-111-04
TEST(RecordedBitmapTest, TreatsTheBlocksBeyondItsEndAsFree) {
  // Given
  const std::vector<std::byte> all_used(2);
  const RecordedBitmap bitmap = recorded(12, all_used);

  // When
  const BitmapChange change =
      bitmap.compare(bitmap_of(20, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 15}), {0, 20});

  // Then
  EXPECT_EQ(change.used, (Ranges{{15, 1}}));
  EXPECT_TRUE(change.freed.empty());
}

// TU-111-05
TEST(RecordedBitmapTest, ComparesOnlyTheGivenRange) {
  // Given
  const RecordedBitmap bitmap = recorded(64, bitmap_of(64, {}));

  // When
  const BitmapChange change = bitmap.compare(bitmap_of(64, {3, 4, 5, 9}), {4, 10});

  // Then
  EXPECT_EQ(change.used, (Ranges{{4, 2}, {9, 1}}));
}

// TU-111-06
TEST(RecordedBitmapTest, AssignsOnlyTheGivenRange) {
  // Given
  RecordedBitmap bitmap = recorded(64, bitmap_of(64, {}));
  const std::vector<std::byte> written = bitmap_of(64, {3, 40});

  // When
  bitmap.assign(written, {0, 32});

  // Then
  EXPECT_EQ(bitmap.compare(written, {0, 64}).used, (Ranges{{40, 1}}));
}

// TU-111-07
TEST(RecordedBitmapTest, GrowsWhenTheAssignedRangeEndsBeyondIt) {
  // Given
  const std::vector<std::byte> all_used(3);
  RecordedBitmap bitmap = recorded(12, all_used);

  // When
  bitmap.assign(bitmap_of(20, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 15}), {0, 20});

  // Then
  EXPECT_EQ(bitmap.compare(all_used, {0, 20}).used, (Ranges{{12, 3}, {16, 4}}));
}

// TU-111-08
TEST(CandidateSetTest, KeepsThePartitionsApart) {
  // Given
  CandidateSet set;
  set.add(both({{10, 5}}));

  // When
  set.remove(BlockCandidates{.physical = {{10, 2}}, .metadata = {{13, 2}}});

  // Then
  EXPECT_EQ(set.blocks(), (BlockCandidates{.physical = {{12, 3}}, .metadata = {{10, 3}}}));
}

// TU-111-09
TEST(ReferenceFilterTest, RemovesReferencedPhysicalBlocks) {
  // Given
  ReferenceFilter filter(both({{10, 5}}), kPhysical, kMetadata);

  // When
  filter.mark(address(kPhysical, 10), 2);

  // Then
  EXPECT_EQ(filter.unreferenced(), (BlockCandidates{.physical = {{12, 3}}, .metadata = {{10, 5}}}));
}

// TU-111-10
TEST(ReferenceFilterTest, RemovesReferencedMetadataBlocks) {
  // Given
  ReferenceFilter filter(both({{10, 5}}), kPhysical, kMetadata);

  // When
  filter.mark(address(kMetadata, 10), 2);

  // Then
  EXPECT_EQ(filter.unreferenced(), (BlockCandidates{.physical = {{10, 5}}, .metadata = {{12, 3}}}));
}

// TU-111-11
TEST(ReferenceFilterTest, IgnoresOtherPartitions) {
  // Given
  ReferenceFilter filter(both({{10, 5}}), kPhysical, kMetadata);

  // When
  filter.mark(address(2, 10), 2);

  // Then
  EXPECT_EQ(filter.unreferenced(), both({{10, 5}}));
}

// TU-111-12
TEST(BlockCandidatesTest, IsEmptyWithoutRanges) { EXPECT_TRUE(BlockCandidates{}.empty()); }

// TU-111-13
TEST(BlockCandidatesTest, IsNotEmptyWithAPhysicalRange) {
  EXPECT_FALSE((BlockCandidates{.physical = {{1, 1}}, .metadata = {}}).empty());
}

// TU-111-14
TEST(BlockCandidatesTest, IsNotEmptyWithAMetadataRange) {
  EXPECT_FALSE((BlockCandidates{.physical = {}, .metadata = {{1, 1}}}).empty());
}

}  // namespace
}  // namespace rurifs
