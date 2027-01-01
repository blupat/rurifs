#include "rurifs/udf/free_space.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/udf/partition_mapper.hpp"

namespace rurifs {
namespace {

constexpr Lba kAlignedLba = 288;

std::vector<std::byte> all_free(std::uint32_t block_count) {
  return std::vector<std::byte>(block_count / 8, std::byte{0xFF});
}

FreeSpaceMap one_span(const std::vector<std::byte>& bitmap, std::uint32_t block_count,
                      Lba first_lba = kAlignedLba) {
  return FreeSpaceMap(
      bitmap, block_count,
      {FreeSpaceSpan{.first_block = 0, .block_count = block_count, .first_lba = first_lba}});
}

// どの partition よりも広い範囲。partition 全体を前から探す。
constexpr AllocationWindow kWhole{
    .first_block = 0, .end_block = 4'000'000, .direction = AllocationDirection::kForward};
constexpr AllocationWindow kWholeBackward{
    .first_block = 0, .end_block = 4'000'000, .direction = AllocationDirection::kBackward};

FreeSpaceMap two_spans() {
  return FreeSpaceMap(all_free(64), 64,
                      {FreeSpaceSpan{.first_block = 0, .block_count = 32, .first_lba = 288},
                       FreeSpaceSpan{.first_block = 32, .block_count = 32, .first_lba = 576}});
}

// `block_count` ブロックがすべて空きで、`used` だけ使われているビット列
std::vector<std::byte> all_free_but(std::uint32_t block_count, std::uint32_t used) {
  std::vector<std::byte> bitmap = all_free(block_count);
  bitmap[used / 8] &= ~std::byte{static_cast<std::uint8_t>(1U << (used % 8))};
  return bitmap;
}

std::vector<std::byte> all_free_but_block_33() {
  std::vector<std::byte> bitmap = all_free(64);
  bitmap[4] = std::byte{0xFD};
  return bitmap;
}

// TU-80-01
TEST(FreeSpaceMapTest, CountsTheEccBlocksOfAnAlignedSpan) {
  const FreeSpaceMap map = one_span(all_free(64), 64);

  EXPECT_EQ(map.free_ecc_blocks(), 2U);
}

// TU-80-02
TEST(FreeSpaceMapTest, DoesNotCountAnEccBlockWithAUsedBlock) {
  const FreeSpaceMap map = one_span(all_free_but_block_33(), 64);

  EXPECT_EQ(map.free_ecc_blocks(), 1U);
}

// TU-80-03
TEST(FreeSpaceMapTest, DoesNotCountTheEccBlocksPartlyOutsideAnUnalignedSpan) {
  constexpr Lba kUnalignedLba = 300;
  const FreeSpaceMap map = one_span(all_free(64), 64, kUnalignedLba);

  EXPECT_EQ(map.free_ecc_blocks(), 1U);
}

// TU-80-04
TEST(FreeSpaceMapTest, AllocatesConsecutiveFreeEccBlocks) {
  FreeSpaceMap map = one_span(all_free(96), 96);

  const std::optional<std::uint32_t> allocated = map.allocate(2, 1, kWhole);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 0U);
  EXPECT_EQ(map.free_ecc_blocks(), 1U);
}

// TU-80-05
TEST(FreeSpaceMapTest, DoesNotAllocateWithoutEnoughConsecutiveFreeEccBlocks) {
  FreeSpaceMap map = one_span(all_free_but_block_33(), 64);

  EXPECT_FALSE(map.allocate(2, 1, kWhole).has_value());
}

// TU-80-06
TEST(FreeSpaceMapTest, AlignsTheAllocationToTheAlignment) {
  FreeSpaceMap map = one_span(all_free(96), 96);
  ASSERT_TRUE(map.allocate(1, 1, kWhole).has_value());

  const std::optional<std::uint32_t> allocated = map.allocate(1, 64, kWhole);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 64U);
}

// TU-80-07
TEST(FreeSpaceMapTest, DoesNotCountAnEccBlockAcrossTwoSpans) {
  constexpr Lba kSecondLba = 576;
  const FreeSpaceMap map(
      all_free(64), 64,
      {FreeSpaceSpan{.first_block = 0, .block_count = 16, .first_lba = kAlignedLba},
       FreeSpaceSpan{.first_block = 16, .block_count = 48, .first_lba = kSecondLba}});

  EXPECT_EQ(map.free_ecc_blocks(), 1U);
}

// TU-80-09
TEST(FreeSpaceMapTest, AllocatesReleasedBlocks) {
  FreeSpaceMap map = one_span(all_free(64), 64);
  ASSERT_TRUE(map.allocate(2, 1, kWhole).has_value());
  map.release(0, 32);

  const std::optional<std::uint32_t> allocated = map.allocate(1, 1, kWhole);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 0U);
}

// TU-80-10
TEST(FreeSpaceMapTest, ReleasesOnlyTheBlocksInsideThePartition) {
  FreeSpaceMap map = one_span(all_free(64), 64);
  ASSERT_TRUE(map.allocate(2, 1, kWhole).has_value());
  map.release(32, 64);

  EXPECT_EQ(map.free_ecc_blocks(), 1U);
}

// TU-80-11
TEST(FreeSpaceMapTest, TreatsBlocksBeyondTheBitmapAsUsed) {
  const FreeSpaceMap map = one_span(all_free(64), 96);

  EXPECT_EQ(map.free_ecc_blocks(), 2U);
}

// TU-80-12
TEST(FreeSpaceMapTest, TreatsAZeroAlignmentAsOne) {
  FreeSpaceMap map = one_span(all_free(64), 64);

  const std::optional<std::uint32_t> allocated = map.allocate(1, 0, kWhole);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 0U);
}

// TU-80-14
TEST(FreeSpaceMapTest, DoesNotCountAnEccBlockBeyondThePartition) {
  const FreeSpaceMap map(
      all_free(32), 32,
      {FreeSpaceSpan{.first_block = 0, .block_count = 64, .first_lba = kAlignedLba}});

  EXPECT_EQ(map.free_ecc_blocks(), 1U);
}

// TU-80-13
TEST(SpansOfTest, KeepsTheAllocatedRunsInBlocks) {
  const std::array<MetadataPartition::PhysicalRun, 4> runs{
      MetadataPartition::PhysicalRun{
          .file_offset = 0, .length = 2048, .physical_start = 1000, .kind = ExtentKind::kRecorded},
      MetadataPartition::PhysicalRun{.file_offset = 2048,
                                     .length = 4096,
                                     .physical_start = 2000,
                                     .kind = ExtentKind::kNotRecorded},
      MetadataPartition::PhysicalRun{.file_offset = 6144,
                                     .length = 2048,
                                     .physical_start = 0,
                                     .kind = ExtentKind::kNotAllocated},
      MetadataPartition::PhysicalRun{.file_offset = 8192,
                                     .length = 2049,
                                     .physical_start = 3000,
                                     .kind = ExtentKind::kRecorded}};

  const std::vector<FreeSpaceSpan> spans = spans_of(runs);

  ASSERT_EQ(spans.size(), 3U);
  EXPECT_EQ(spans[0].first_block, 0U);
  EXPECT_EQ(spans[0].block_count, 1U);
  EXPECT_EQ(spans[0].first_lba, 1000U);
  EXPECT_EQ(spans[1].first_block, 1U);
  EXPECT_EQ(spans[1].block_count, 2U);
  EXPECT_EQ(spans[2].first_block, 4U);
  EXPECT_EQ(spans[2].block_count, 2U);
  EXPECT_EQ(spans[2].first_lba, 3000U);
}

// TU-80-15
TEST(FreeSpaceMapTest, DoesNotAllocateBeforeTheWindow) {
  FreeSpaceMap map = one_span(all_free(96), 96);

  const std::optional<std::uint32_t> allocated = map.allocate(
      1, 1, {.first_block = 32, .end_block = 96, .direction = AllocationDirection::kForward});

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 32U);
}

// TU-80-16
TEST(FreeSpaceMapTest, AllocatesTheLastCandidateWhenSearchingBackward) {
  FreeSpaceMap map = one_span(all_free(96), 96);

  const std::optional<std::uint32_t> allocated = map.allocate(
      1, 1, {.first_block = 0, .end_block = 96, .direction = AllocationDirection::kBackward});

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 64U);
}

// TU-80-17
TEST(FreeSpaceMapTest, DoesNotAllocateAcrossTheEndOfTheWindow) {
  FreeSpaceMap map = one_span(all_free(96), 96);

  const std::optional<std::uint32_t> allocated = map.allocate(
      2, 1, {.first_block = 0, .end_block = 48, .direction = AllocationDirection::kForward});

  EXPECT_FALSE(allocated.has_value());
}

// TU-80-18
TEST(FreeSpaceMapTest, AllocatesTheStartOfTheDataRangeOfAFormattedBdRe) {
  constexpr std::uint32_t kBlocks = 600'000;
  constexpr std::uint32_t kMetadataStart = 25'312;
  constexpr std::uint32_t kDataStart = 549'600;
  std::vector<std::byte> bitmap(kBlocks / 8, std::byte{0});
  for (std::uint32_t block = kMetadataStart + 512; block < kBlocks; ++block) {
    bitmap[block / 8] |= static_cast<std::byte>(1U << (block % 8));
  }
  FreeSpaceMap map = one_span(bitmap, kBlocks);

  const std::optional<std::uint32_t> allocated =
      map.allocate(1, 32,
                   {.first_block = kDataStart,
                    .end_block = kBlocks,
                    .direction = AllocationDirection::kForward});

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, kDataStart);
}

// TU-80-19
TEST(FreeSpaceMapTest, SearchesTheLastSpanFirstWhenSearchingBackward) {
  FreeSpaceMap map = two_spans();

  const std::optional<std::uint32_t> allocated = map.allocate(1, 1, kWholeBackward);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 32U);
}

// TU-80-20
TEST(FreeSpaceMapTest, CountsFreeBlocks) {
  const FreeSpaceMap map = one_span(all_free_but_block_33(), 64);

  EXPECT_EQ(map.free_blocks(), 63U);
}

// TU-80-21
TEST(FreeSpaceMapTest, ClearsTheBitsOfAllocatedBlocksInTheBitmap) {
  FreeSpaceMap map = one_span(all_free(64), 64);
  ASSERT_TRUE(map.allocate(1, 1, kWhole).has_value());

  const std::vector<std::byte> bitmap = map.to_bitmap();

  ASSERT_EQ(bitmap.size(), 8U);
  for (std::size_t index = 0; index < 4; ++index) {
    EXPECT_EQ(bitmap[index], std::byte{0x00});
    EXPECT_EQ(bitmap[index + 4], std::byte{0xFF});
  }
}

// TU-80-22
TEST(FreeSpaceMapTest, GrowsByAnAppendedSpan) {
  FreeSpaceMap map = one_span(all_free(32), 32);

  map.append_span(FreeSpaceSpan{.first_block = 32, .block_count = 32, .first_lba = 640});

  EXPECT_EQ(map.block_count(), 64U);
  EXPECT_EQ(map.free_ecc_blocks(), 2U);
}

// TU-80-23
TEST(FreeSpaceMapTest, MapsABlockToItsPhysicalLba) {
  const FreeSpaceMap map = two_spans();

  const std::optional<Lba> lba = map.lba_of(40);

  ASSERT_TRUE(lba.has_value());
  EXPECT_EQ(*lba, 584U);
}

// TU-80-24
TEST(FreeSpaceMapTest, MapsNoLbaForABlockOutsideEverySpan) {
  const FreeSpaceMap map = one_span(all_free(64), 64);

  EXPECT_FALSE(map.lba_of(64).has_value());
}

// TU-80-25
TEST(FreeSpaceMapTest, ExposesItsSpans) {
  const FreeSpaceMap map = two_spans();

  EXPECT_EQ(map.spans().size(), 2U);
}

// TU-80-26
TEST(FreeSpaceMapTest, AlignsABackwardAllocation) {
  FreeSpaceMap map = one_span(all_free(96), 96);

  const std::optional<std::uint32_t> allocated = map.allocate(1, 64, kWholeBackward);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 64U);
}

// TU-80-27
TEST(FreeSpaceMapTest, SkipsMisalignedCandidatesWhenSearchingBackward) {
  FreeSpaceMap map = one_span(all_free(96), 96);
  ASSERT_TRUE(map.allocate(1, 64, kWholeBackward).has_value());

  const std::optional<std::uint32_t> allocated = map.allocate(1, 64, kWholeBackward);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 0U);
}

// TU-80-28
TEST(FreeSpaceMapTest, SkipsThePartialEccBlockAtTheEndOfASpanWhenSearchingBackward) {
  FreeSpaceMap map = one_span(all_free(40), 40);

  const std::optional<std::uint32_t> allocated = map.allocate(1, 1, kWholeBackward);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 0U);
}

// TU-80-29
TEST(FreeSpaceMapTest, AllocatesNothingFromASpanShorterThanAnEccBlock) {
  FreeSpaceMap map = one_span(all_free(16), 16);

  EXPECT_FALSE(map.allocate(1, 1, kWholeBackward).has_value());
}

// TU-80-30
TEST(FreeSpaceMapTest, MapsNoLbaForABlockBeforeTheOnlySpan) {
  const FreeSpaceMap map(all_free(64), 64,
                         {FreeSpaceSpan{.first_block = 32, .block_count = 32, .first_lba = 288}});

  EXPECT_FALSE(map.lba_of(5).has_value());
}

// TU-80-31
TEST(FreeSpaceMapTest, AppendsASpanInsideTheBlocksItAlreadyHas) {
  FreeSpaceMap map(std::vector<std::byte>(8, std::byte{0}), 64,
                   {FreeSpaceSpan{.first_block = 0, .block_count = 32, .first_lba = 288}});

  map.append_span(FreeSpaceSpan{.first_block = 32, .block_count = 32, .first_lba = 640});

  EXPECT_EQ(map.block_count(), 64U);
  EXPECT_EQ(map.free_ecc_blocks(), 1U);
}

// TU-80-32
TEST(FreeSpaceMapTest, RestoresTheBlocksTakenBeforeAUsedBlock) {
  std::array<BlockBits, 2> words;
  words[0].set(0xFFFFFFFFU);
  words[1].set(0xFFFFFFFDU);

  const std::optional<std::uint64_t> missing = take_blocks(words, 0, 64);

  EXPECT_EQ(missing, std::optional<std::uint64_t>{33});
  EXPECT_EQ(words[0].load(), 0xFFFFFFFFU);
  EXPECT_EQ(words[1].load(), 0xFFFFFFFDU);
}

// TU-80-33
TEST(FreeSpaceMapTest, AllocatesAnEccBlockThatIsNotAlignedToTheBlockNumbers) {
  constexpr Lba kMisalignedLba = 300;
  FreeSpaceMap map = one_span(all_free(64), 64, kMisalignedLba);

  const std::optional<std::uint32_t> allocated = map.allocate(1, 1, kWhole);

  EXPECT_EQ(allocated, 20U);
  EXPECT_EQ(map.free_blocks(), 32U);
}

// TU-80-34
TEST(FreeSpaceMapTest, KeepsTheOriginalWhenACopyAllocates) {
  const FreeSpaceMap original = one_span(all_free(64), 64);
  FreeSpaceMap copy = original;

  ASSERT_TRUE(copy.allocate(1, 1, kWhole).has_value());

  EXPECT_EQ(original.free_blocks(), 64U);
}

// TU-80-35
TEST(FreeSpaceMapTest, GivesDifferentBlocksToTwoThreads) {
  // Given
  constexpr std::size_t kEach = 16;
  FreeSpaceMap map = one_span(all_free(1024), 1024);
  std::array<std::vector<std::uint32_t>, 2> taken;

  // When
  std::vector<std::thread> threads;
  threads.reserve(taken.size());
  for (std::vector<std::uint32_t>& mine : taken) {
    threads.emplace_back([&map, &mine] {
      while (mine.size() < kEach) {
        mine.push_back(map.allocate(1, 0, kWhole).value_or(0));
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }

  // Then
  std::set<std::uint32_t> distinct(taken[0].begin(), taken[0].end());
  distinct.insert(taken[1].begin(), taken[1].end());
  EXPECT_EQ(distinct.size(), 2 * kEach);
}

// TU-80-36
TEST(FreeSpaceMapTest, MovesTheBlocksByAssignment) {
  FreeSpaceMap source = one_span(all_free(64), 64);
  ASSERT_TRUE(source.allocate(2, 1, kWhole).has_value());
  FreeSpaceMap target = one_span(all_free(64), 64);

  target = std::move(source);

  EXPECT_EQ(target.free_blocks(), 0U);
}

// TU-80-37
TEST(FreeSpaceMapTest, FindsTheFreePositionRightAfterAUsedBlockWhenSearchingForward) {
  FreeSpaceMap map = one_span(all_free_but(128, 33), 128);

  const std::optional<std::uint32_t> allocated = map.allocate(2, 1, kWhole);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 64U);
}

// TU-80-38
TEST(FreeSpaceMapTest, FindsTheFreePositionRightBeforeAUsedBlockWhenSearchingBackward) {
  FreeSpaceMap map = one_span(all_free_but(128, 70), 128);

  const std::optional<std::uint32_t> allocated = map.allocate(2, 1, kWholeBackward);

  ASSERT_TRUE(allocated.has_value());
  EXPECT_EQ(*allocated, 0U);
}

// TU-80-39
TEST(FreeSpaceMapTest, MergesFollowingEccBlocksIntoOneRunWhenScatteringForward) {
  // Given
  FreeSpaceMap map = one_span(all_free_but(160, 40), 160);
  std::vector<DataRun> runs;

  // When
  const std::uint32_t taken = map.allocate_scattered(3, kWhole, runs);

  // Then
  EXPECT_EQ(taken, 3U);
  ASSERT_EQ(runs.size(), 2U);
  EXPECT_EQ(runs[0].first_block, 0U);
  EXPECT_EQ(runs[0].ecc_blocks, 1U);
  EXPECT_EQ(runs[1].first_block, 64U);
  EXPECT_EQ(runs[1].ecc_blocks, 2U);
  EXPECT_EQ(map.free_ecc_blocks(), 1U);
}

// TU-80-40
TEST(FreeSpaceMapTest, MergesFollowingEccBlocksIntoOneRunWhenScatteringBackward) {
  // Given
  FreeSpaceMap map = one_span(all_free_but(128, 40), 128);
  std::vector<DataRun> runs;

  // When
  const std::uint32_t taken = map.allocate_scattered(3, kWholeBackward, runs);

  // Then
  EXPECT_EQ(taken, 3U);
  ASSERT_EQ(runs.size(), 2U);
  EXPECT_EQ(runs[0].first_block, 64U);
  EXPECT_EQ(runs[0].ecc_blocks, 2U);
  EXPECT_EQ(runs[1].first_block, 0U);
  EXPECT_EQ(runs[1].ecc_blocks, 1U);
}

// TU-80-41
TEST(FreeSpaceMapTest, ReturnsTheNumberTakenWhenScatteringRunsShort) {
  // Given
  FreeSpaceMap map = one_span(all_free(64), 64);
  std::vector<DataRun> runs;

  // When
  const std::uint32_t taken = map.allocate_scattered(3, kWhole, runs);

  // Then
  EXPECT_EQ(taken, 2U);
  ASSERT_EQ(runs.size(), 1U);
  EXPECT_EQ(runs[0].first_block, 0U);
  EXPECT_EQ(runs[0].ecc_blocks, 2U);
}

// TU-80-42
TEST(FreeSpaceMapTest, DoesNotMergeEccBlocksOfDifferentSpans) {
  // Given
  FreeSpaceMap map = two_spans();
  std::vector<DataRun> runs;

  // When
  const std::uint32_t taken = map.allocate_scattered(2, kWhole, runs);

  // Then
  EXPECT_EQ(taken, 2U);
  ASSERT_EQ(runs.size(), 2U);
  EXPECT_EQ(runs[0].first_block, 0U);
  EXPECT_EQ(runs[0].ecc_blocks, 1U);
  EXPECT_EQ(runs[1].first_block, 32U);
  EXPECT_EQ(runs[1].ecc_blocks, 1U);
}

// TU-80-43
TEST(FreeSpaceMapTest, DoesNotScatterBeforeTheWindow) {
  // Given
  FreeSpaceMap map = one_span(all_free(96), 96);
  std::vector<DataRun> runs;

  // When
  const std::uint32_t taken = map.allocate_scattered(
      1, {.first_block = 32, .end_block = 96, .direction = AllocationDirection::kForward}, runs);

  // Then
  EXPECT_EQ(taken, 1U);
  ASSERT_EQ(runs.size(), 1U);
  EXPECT_EQ(runs[0].first_block, 32U);
}

std::array<MetadataPartition::PhysicalRun, 2> two_recorded_runs() {
  return {MetadataPartition::PhysicalRun{.file_offset = 0,
                                         .length = 65536,
                                         .physical_start = 25664,
                                         .kind = ExtentKind::kRecorded},
          MetadataPartition::PhysicalRun{.file_offset = 65536,
                                         .length = 32768,
                                         .physical_start = 30000,
                                         .kind = ExtentKind::kRecorded}};
}

std::array<MetadataPartition::PhysicalRun, 2> recorded_then_unallocated_runs() {
  return {MetadataPartition::PhysicalRun{.file_offset = 0,
                                         .length = 65536,
                                         .physical_start = 25664,
                                         .kind = ExtentKind::kRecorded},
          MetadataPartition::PhysicalRun{.file_offset = 65536,
                                         .length = 32768,
                                         .physical_start = 0,
                                         .kind = ExtentKind::kNotAllocated}};
}

// TU-80-44
TEST(WriteOnceFreeSpaceTest, MapsMetadataBlocksAndHasNoFreeBlocks) {
  // Given
  const auto runs = two_recorded_runs();

  // When
  const FreeSpace space = write_once_free_space_of(runs, 288, 1000);

  // Then
  EXPECT_EQ(space.metadata.free_blocks(), 0U);
  EXPECT_EQ(space.metadata.block_count(), 48U);
  EXPECT_EQ(space.metadata.lba_of(0), Lba{25664});
  EXPECT_EQ(space.metadata.lba_of(32), Lba{30000});
}

// TU-80-45
TEST(WriteOnceFreeSpaceTest, MapsPhysicalBlocksAndHasNoFreeBlocks) {
  // Given
  const auto runs = two_recorded_runs();

  // When
  const FreeSpace space = write_once_free_space_of(runs, 288, 1000);

  // Then
  EXPECT_EQ(space.physical.free_blocks(), 0U);
  EXPECT_EQ(space.physical.lba_of(10), Lba{298});
}

// TU-80-46
TEST(WriteOnceFreeSpaceTest, IgnoresUnallocatedExtentsInTheBlockCount) {
  // Given
  const auto runs = recorded_then_unallocated_runs();

  // When
  const FreeSpace space = write_once_free_space_of(runs, 288, 1000);

  // Then
  EXPECT_EQ(space.metadata.block_count(), 32U);
}

// TU-80-47
TEST(MetadataLastLbaTest, ReturnsTheLastBlockOfTheLastExtent) {
  // Given
  const auto runs = two_recorded_runs();

  // When
  const std::optional<Lba> last = metadata_last_lba_of(runs);

  // Then
  EXPECT_EQ(last, Lba{30015});
}

// TU-80-48
TEST(MetadataLastLbaTest, ReturnsNothingWithoutAllocatedExtents) {
  // Given
  const std::array<MetadataPartition::PhysicalRun, 1> runs{MetadataPartition::PhysicalRun{
      .file_offset = 0, .length = 4096, .physical_start = 0, .kind = ExtentKind::kNotAllocated}};

  // When
  const std::optional<Lba> last = metadata_last_lba_of(runs);

  // Then
  EXPECT_FALSE(last.has_value());
}

// TU-80-49
TEST(MetadataLastLbaTest, SkipsTrailingUnallocatedExtents) {
  // Given
  const auto runs = recorded_then_unallocated_runs();

  // When
  const std::optional<Lba> last = metadata_last_lba_of(runs);

  // Then
  EXPECT_EQ(last, Lba{25695});
}

// TU-80-50
TEST(FreeSpaceMapTest, ReturnsTheFreeBitsOfTheBlocksFromAnyPosition) {
  // Given
  std::array<std::byte, 10> bitmap{};
  bitmap[1] = std::byte{0x80};
  bitmap[4] = std::byte{0x03};
  const FreeSpaceMap map(bitmap, 80, {});

  // Then
  EXPECT_EQ(map.free_mask(8), (std::uint32_t{1} << 7U) | (std::uint32_t{3} << 24U));
  EXPECT_EQ(map.free_mask(64), 0U);
  EXPECT_EQ(map.free_mask(96), 0U);
}

// ECC ブロックごとの空きのビット（1 が空き）から作る 1 区間
FreeSpaceMap map_of(const std::vector<std::uint32_t>& masks) {
  std::vector<std::byte> bitmap;
  for (const std::uint32_t mask : masks) {
    for (std::uint32_t shift = 0; shift < 32; shift += 8) {
      bitmap.push_back(static_cast<std::byte>((mask >> shift) & 0xFFU));
    }
  }
  return one_span(bitmap, static_cast<std::uint32_t>(masks.size() * kLogicalBlocksPerEccBlock));
}

constexpr std::uint32_t kAllFreeMask = 0xFFFFFFFF;

// TU-80-51
TEST(FreeSpaceMapTest, CountsTheFreeBlocksOfTheUsedEccBlocks) {
  const GapUsage usage = map_of({kAllFreeMask, 0x3FF}).gap_usage();

  EXPECT_EQ(usage.used_ecc_blocks, 1U);
  EXPECT_EQ(usage.free_blocks, 10U);
}

// TU-80-52
TEST(FreeSpaceMapTest, HasNoGapsWhenEveryBlockIsUsed) {
  const GapUsage usage = map_of({0, 0}).gap_usage();

  EXPECT_EQ(usage.used_ecc_blocks, 2U);
  EXPECT_EQ(usage.free_blocks, 0U);
}

// TU-80-53
TEST(FreeSpaceMapTest, HasManyGapsWhenHalfIsFree) {
  EXPECT_TRUE(map_of(std::vector<std::uint32_t>(33, 0xFFFF)).has_many_gaps());
}

// TU-80-54
TEST(FreeSpaceMapTest, DoesNotHaveManyGapsUpToOneMebibyte) {
  EXPECT_FALSE(map_of(std::vector<std::uint32_t>(32, 0xFFFF)).has_many_gaps());
}

// TU-80-55
TEST(FreeSpaceMapTest, DoesNotHaveManyGapsWhenLessThanHalfIsFree) {
  EXPECT_FALSE(map_of(std::vector<std::uint32_t>(40, 0x7FFF)).has_many_gaps());
}

// TU-80-56
TEST(FreeSpaceMapTest, ListsTheHalfFreeEccBlocksFromTheEmptiest) {
  const std::vector<PartialEccBlock> blocks =
      map_of({0xFFFF, 0xFFFFF, kAllFreeMask, 0x7FFF, 0xFFFFF000}).half_free_ecc_blocks();

  ASSERT_EQ(blocks.size(), 3U);
  EXPECT_EQ(blocks[0].first_block, 32U);
  EXPECT_EQ(blocks[0].free_mask, 0xFFFFFU);
  EXPECT_EQ(blocks[1].first_block, 128U);
  EXPECT_EQ(blocks[2].first_block, 0U);
}

// TU-80-57
TEST(FreeSpaceMapTest, MarksARangeAcrossWordsUsed) {
  // Given
  FreeSpaceMap map = one_span(all_free(96), 96);

  // When
  map.mark_used(30, 36);

  // Then
  EXPECT_EQ(map.free_mask(0), 0x3FFFFFFFU);
  EXPECT_EQ(map.free_mask(32), 0U);
  EXPECT_EQ(map.free_mask(64), 0xFFFFFFFCU);
}

constexpr std::uint32_t kScatteredMask = 0b111010;

// TU-80-58
TEST(FirstFreeRunTest, FindsTheFirstRunLongEnough) {
  EXPECT_EQ(first_free_run(kScatteredMask, 3), 3U);
}

// TU-80-59
TEST(FirstFreeRunTest, FindsNothingWhenEveryRunIsTooShort) {
  EXPECT_EQ(first_free_run(kScatteredMask, 4), std::nullopt);
}

// TU-80-60
TEST(FirstFreeRunTest, FindsNothingLongerThanAnEccBlock) {
  EXPECT_EQ(first_free_run(kAllFreeMask, 33), std::nullopt);
}

constexpr AllocationWindow kWholePartition{
    .first_block = 0, .end_block = 128, .direction = AllocationDirection::kForward};

// 4 ECC ブロックが空きで、2 つ目を後に回す
FreeSpaceMap avoiding_the_second() {
  FreeSpaceMap map = one_span(all_free(128), 128);
  map.avoid(32, 32);
  return map;
}

// TU-80-61
TEST(FreeSpaceMapTest, SkipsAnAvoidedEccBlockForContiguousBlocks) {
  FreeSpaceMap map = avoiding_the_second();

  EXPECT_EQ(map.allocate(2, 0, kWholePartition), 64U);
}

// TU-80-62
TEST(FreeSpaceMapTest, SkipsAnAvoidedEccBlockForScatteredBlocks) {
  // Given
  FreeSpaceMap map = avoiding_the_second();
  std::vector<DataRun> runs;

  // When
  const std::uint32_t taken = map.allocate_scattered(4, kWholePartition, runs);

  // Then
  EXPECT_EQ(taken, 3U);
  ASSERT_EQ(runs.size(), 2U);
  EXPECT_EQ(runs[0].first_block, 0U);
  EXPECT_EQ(runs[1].first_block, 64U);
}

// TU-80-63
TEST(FreeSpaceMapTest, AllocatesAnAvoidedEccBlockWhenAsked) {
  // Given
  FreeSpaceMap map = one_span(all_free(32), 32);
  map.avoid(0, 32);
  AllocationWindow window = kWholePartition;
  window.includes_avoided = true;

  // When
  const std::optional<std::uint32_t> first = map.allocate(1, 0, window);

  // Then
  EXPECT_EQ(first, 0U);
}

// TU-80-64
TEST(FreeSpaceMapTest, CountsAvoidedBlocksAsFree) {
  // Given
  FreeSpaceMap map = one_span(all_free(64), 64);
  const std::vector<std::byte> bitmap = map.to_bitmap();

  // When
  map.avoid(0, 32);

  // Then
  EXPECT_EQ(map.free_ecc_blocks(), 2U);
  EXPECT_EQ(map.free_blocks(), 64U);
  EXPECT_EQ(map.to_bitmap(), bitmap);
}

// TU-80-65
TEST(FreeSpaceMapTest, StillAvoidsBlocksAfterTheyAreReleased) {
  // Given
  FreeSpaceMap map = one_span(all_free(64), 64);
  map.avoid(0, 32);
  map.mark_used(0, 32);

  // When
  map.release(0, 32);

  // Then
  EXPECT_TRUE(map.is_avoided(0, 32));
  EXPECT_FALSE(map.is_avoided(32, 32));
}

}  // namespace
}  // namespace rurifs
