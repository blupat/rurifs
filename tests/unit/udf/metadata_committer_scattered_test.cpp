#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/block_placer.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/scattered_volume.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kEcc = kLogicalBlocksPerEccBlock;
constexpr std::uint32_t kAllFree = 0xFFFFFFFF;
constexpr std::uint32_t kScattered = 120;
constexpr std::uint64_t kSpare = 4096;
constexpr std::uint8_t kWrite12 = 0xAA;
constexpr std::uint32_t kAlways = 100000;

std::vector<std::uint32_t> whole_starts_of(const FreeSpaceMap& metadata) {
  std::vector<std::uint32_t> starts;
  for (const PartialEccBlock& block : metadata.ecc_blocks()) {
    if (block.free_mask == kAllFree) {
      starts.push_back(block.first_block);
    }
  }
  return starts;
}

// 全体が空いた ECC ブロックが、1 つおきに 120 個と、その後ろに続く`tail`個だけの BD-RE
struct ScatteredDisc {
  explicit ScatteredDisc(std::uint32_t tail = 0)
      : volume(fixture::kRoomyDiscBlocks),
        mounted(fixture::mount_scattered(volume, kScattered, tail)) {
    if (!mounted.has_value() || !mounted->free_space.has_value()) {
      return;
    }
    targets = *commit_targets_of(mounted->layout, fixture::kDataStartBlock);
    build();
  }

  void build() {
    committer.emplace(targets, FreeSpace{*mounted->free_space}, volume.logger(),
                      DataWriteMode::kVerified, 0);
    whole = whole_starts_of(metadata());
  }

  [[nodiscard]] const FreeSpaceMap& metadata() const { return committer->free_space().metadata; }

  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(const CommitRequest& request) {
    DeviceSession session = volume.lock().begin_session("commit");
    return committer->commit(session, request);
  }

  // `count`個のファイルを作り、その File Entry のブロック番号を返す。失敗したら空
  [[nodiscard]] std::vector<std::uint32_t> blocks_of(std::uint32_t count, std::uint64_t spare) {
    CommitRequest request = fixture::creating_in_dir(count);
    request.fresh_blocks = count;
    request.spare_ecc_blocks = spare;
    std::vector<std::uint32_t> blocks;
    const Result<std::vector<LogicalBlockAddress>> committed = commit(request);
    if (committed.value_or_null() != nullptr) {
      for (const LogicalBlockAddress& icb : *committed.value_or_null()) {
        blocks.push_back(icb.logical_block_number);
      }
    }
    return blocks;
  }

  // `before`か、その後に足した範囲にあって、今は空いていない ECC ブロックの、続く範囲の数
  [[nodiscard]] std::size_t written_ranges(const std::vector<std::uint32_t>& before,
                                           std::uint32_t old_blocks) const {
    std::size_t ranges = 0;
    std::optional<std::uint32_t> previous;
    for (const PartialEccBlock& block : metadata().ecc_blocks()) {
      const bool was_whole =
          block.first_block >= old_blocks || std::ranges::binary_search(before, block.first_block);
      if (!was_whole || block.free_mask == kAllFree) {
        continue;
      }
      ranges += previous == block.first_block - kEcc ? 0 : 1;
      previous = block.first_block;
    }
    return ranges;
  }

  fixture::WritableVolume volume;
  std::optional<fixture::MountedVolume> mounted;
  CommitTargets targets;
  std::optional<MetadataCommitter> committer;
  std::vector<std::uint32_t> whole;  // 記録する前の、全体が空いた ECC ブロックの先頭
};

// 読み直した dir の、読めるファイルの数。解析の失敗があれば 0
std::size_t files_in(const std::optional<fixture::MountedVolume>& after) {
  if (!after.has_value() || after->failures != 0) {
    return 0;
  }
  const Node* dir = after->tree.node(fixture::kDirUniqueId + 2);
  return dir == nullptr ? 0 : dir->children().size();
}

// TU-83-467
TEST(MetadataCommitterScatteredTest, WritesManyEntriesInFewRanges) {
  // Given
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  ASSERT_EQ(disc.whole.size(), kScattered);
  const std::uint32_t old_blocks = disc.metadata().block_count();

  // When
  ASSERT_FALSE(disc.blocks_of(4000, kSpare).empty());

  // Then
  EXPECT_LE(disc.written_ranges(disc.whole, old_blocks), kMaxFreshRanges);
}

// TU-83-468
TEST(MetadataCommitterScatteredTest, ReadsBackTheEntriesInTheAddedSpace) {
  // Given
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  ASSERT_FALSE(disc.blocks_of(4000, kSpare).empty());

  // Then
  EXPECT_EQ(files_in(disc.volume.mount()), 4000U);
}

// TU-83-469
TEST(MetadataCommitterScatteredTest, DoesNotGrowWithoutSpareSpace) {
  // Given
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t old_blocks = disc.metadata().block_count();

  // When
  ASSERT_FALSE(disc.blocks_of(640, 0).empty());

  // Then
  EXPECT_EQ(disc.metadata().block_count(), old_blocks);
}

// TU-83-470
TEST(MetadataCommitterScatteredTest, UsesTheLongestRangeFirst) {
  // Given
  constexpr std::uint32_t kTail = 24;
  ScatteredDisc disc(kTail);
  ASSERT_TRUE(disc.committer.has_value());
  ASSERT_EQ(disc.whole.size(), kScattered + kTail);
  const std::uint32_t old_blocks = disc.metadata().block_count();
  const std::uint32_t tail_start = disc.whole[kScattered];

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_of(640, 0);

  // Then
  ASSERT_EQ(blocks.size(), 640U);
  EXPECT_GE(*std::ranges::min_element(blocks), tail_start);
  EXPECT_EQ(disc.metadata().block_count(), old_blocks);
}

// TU-83-471
TEST(MetadataCommitterScatteredTest, UsesTheFrontForAFewEntries) {
  // Given
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t old_blocks = disc.metadata().block_count();
  const std::uint32_t front = disc.whole.front();

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_of(4, kSpare);

  // Then
  EXPECT_EQ(blocks, (std::vector<std::uint32_t>{front, front + 1, front + 2, front + 3}));
  EXPECT_EQ(disc.metadata().block_count(), old_blocks);
}

// TU-83-472
TEST(MetadataCommitterScatteredTest, DoesNotExtendAMostlyFreePartition) {
  // Given
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(volume.format() && volume.populate());
  std::optional<fixture::MountedVolume> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  ASSERT_TRUE(mounted->free_space.has_value());
  const MetadataCommitter committer(*commit_targets_of(mounted->layout, fixture::kDataStartBlock),
                                    std::move(*mounted->free_space), volume.logger(),
                                    DataWriteMode::kVerified, 0);

  // When / Then
  EXPECT_EQ(committer.placement_space(false, kSpare).extendable_ecc_blocks, 0U);
}

// TU-83-473
TEST(MetadataCommitterScatteredTest, DoesNotExtendWithoutAdjacentSpace) {
  // Given
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  FreeSpaceMap& physical = disc.mounted->free_space->physical;
  for (std::uint32_t first = 0; first < physical.block_count(); first += 2 * kEcc) {
    physical.mark_used(first, kEcc);
  }
  disc.build();

  // When / Then
  EXPECT_EQ(disc.committer->placement_space(false, kSpare).extendable_ecc_blocks, 0U);
}

// TU-83-474
TEST(MetadataCommitterScatteredTest, ExtendsWithinTheSpareSpace) {
  const ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  EXPECT_EQ(disc.committer->placement_space(false, 100).extendable_ecc_blocks, 64U);
}

// TU-83-475
TEST(MetadataCommitterScatteredTest, ExtendsAgainAfterTheAddedSpaceFailed) {
  // Given: 同じ状態の別のディスクで、足す場所を調べる
  ScatteredDisc twin;
  ASSERT_TRUE(twin.committer.has_value());
  const std::vector<std::uint32_t> twin_blocks = twin.blocks_of(640, kSpare);
  ASSERT_FALSE(twin_blocks.empty());
  const std::optional<Lba> added = twin.metadata().lba_of(twin_blocks.front());
  ASSERT_TRUE(added.has_value());
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = added,
                    .skip_count = 0,
                    .fire_count = kAlways,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});
  ASSERT_TRUE(disc.blocks_of(640, kSpare).empty());
  const std::vector<std::uint32_t> before = whole_starts_of(disc.metadata());
  const std::uint32_t old_blocks = disc.metadata().block_count();

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_of(640, kSpare);

  // Then
  EXPECT_EQ(blocks.size(), 640U);
  EXPECT_LE(disc.written_ranges(before, old_blocks), kMaxFreshRanges);
}

// TU-83-477
TEST(MetadataCommitterScatteredTest, DoesNotGrowBeyondTheLimitOfOneRecord) {
  // Given
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t old_blocks = disc.metadata().block_count();
  CommitRequest request = fixture::creating_in_dir(640);
  request.fresh_blocks = (kSpare * kEcc) + 1;
  request.spare_ecc_blocks = kSpare;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(disc.metadata().block_count(), old_blocks);
}

// Metadata Partition を、`spans` の順の領域だけにして求めた PlacementSpace。ブロック`used`から
// 1 ECC ブロックを使用中にする
PlacementSpace space_of(ScatteredDisc& disc, const std::vector<FreeSpaceSpan>& spans,
                        std::optional<std::uint32_t> used) {
  FreeSpaceMap& metadata = disc.mounted->free_space->metadata;
  metadata = FreeSpaceMap({}, 0, {});
  for (const FreeSpaceSpan& span : spans) {
    metadata.append_span(span);
  }
  if (used.has_value()) {
    metadata.mark_used(*used, kEcc);
  }
  disc.build();
  return disc.committer->placement_space(false, 0);
}

// TU-83-478
TEST(MetadataCommitterScatteredTest, SplitsARangeWhereTheBlockNumbersAreApart) {
  // Given
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const PlacementSpace space =
      space_of(disc,
               {FreeSpaceSpan{.first_block = 0, .block_count = kEcc, .first_lba = 320},
                FreeSpaceSpan{.first_block = kEcc, .block_count = kEcc, .first_lba = 1600},
                FreeSpaceSpan{.first_block = 2 * kEcc, .block_count = kEcc, .first_lba = 352}},
               kEcc);

  // Then
  EXPECT_EQ(space.whole_ranges, (std::vector<std::uint64_t>{1, 1}));
  EXPECT_EQ(space.whole_starts, (std::vector<std::uint32_t>{0, 2 * kEcc}));
}

// TU-83-479
TEST(MetadataCommitterScatteredTest, SplitsARangeWhereTheAddressesAreApart) {
  // Given
  ScatteredDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const PlacementSpace space =
      space_of(disc,
               {FreeSpaceSpan{.first_block = 0, .block_count = kEcc, .first_lba = 320},
                FreeSpaceSpan{.first_block = kEcc, .block_count = kEcc, .first_lba = 1600}},
               std::nullopt);

  // Then
  EXPECT_EQ(space.whole_ranges, (std::vector<std::uint64_t>{1, 1}));
  EXPECT_EQ(space.whole_starts, (std::vector<std::uint32_t>{0, kEcc}));
}

}  // namespace
}  // namespace rurifs
