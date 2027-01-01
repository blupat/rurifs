#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "support/fixture/command_log.hpp"
#include "support/fixture/scattered_volume.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::CommandLog;
using fixture::creating_in_dir;

constexpr std::uint32_t kEcc = kLogicalBlocksPerEccBlock;
constexpr std::uint32_t kExtensionBlocks = 512;
constexpr std::uint32_t kFreeMetadataBlock = 64;
constexpr std::uint32_t kAfterMetadata = fixture::kMetadataExtentBlock + kExtensionBlocks;
// Metadata File を 3 回分伸ばす数
constexpr std::uint32_t kManyFiles = 1200;

// Metadata Partition の空きが、使っていない ECC ブロック 1 つだけの BD-RE
struct FullDisc {
  FullDisc() : volume(fixture::kRoomyDiscBlocks) {
    if (!volume.format() || !volume.populate()) {
      return;
    }
    mounted = volume.mount();
    if (!mounted.has_value()) {
      return;
    }
    FreeSpaceMap& metadata = mounted->free_space->metadata;
    metadata.mark_used(0, metadata.block_count());
    metadata.release(kFreeMetadataBlock, kEcc);
    targets = *commit_targets_of(mounted->layout, fixture::kDataStartBlock);
    build();
  }

  void build() {
    committer.emplace(targets, FreeSpace{*mounted->free_space}, volume.logger(),
                      DataWriteMode::kVerified, 0);
  }

  // Physical Partition の空きを、`first` から 1 つおきの ECC ブロック`count`個だけにする
  void leave_every_other(std::uint32_t first, std::uint32_t count) {
    FreeSpaceMap& physical = mounted->free_space->physical;
    physical.mark_used(0, physical.block_count());
    for (std::uint32_t index = 0; index < count; ++index) {
      physical.release(first + (index * 2 * kEcc), kEcc);
    }
    build();
  }

  void leave_one_extension() {
    FreeSpaceMap& physical = mounted->free_space->physical;
    physical.mark_used(0, physical.block_count());
    physical.release(kAfterMetadata, kExtensionBlocks);
    build();
  }

  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(const CommitRequest& request) {
    CommandLog log(volume.device());
    Statistics statistics;
    DeviceIoLock lock(log, statistics, volume.logger());
    DeviceSession session = lock.begin_session("commit");
    Result<std::vector<LogicalBlockAddress>> committed = committer->commit(session, request);
    writes = log.lbas_of(fixture::kWrite12Opcode);
    return committed;
  }

  // 最後の記録が、Metadata File の File Entry を含む ECC ブロックを書いた回数
  [[nodiscard]] std::ptrdiff_t entry_writes() const {
    const Lba entry = targets.partition_start + targets.metadata_file_block;
    return std::ranges::count(writes, entry - (entry % kEcc));
  }

  [[nodiscard]] std::vector<std::byte> metadata_file_entry() {
    return volume.read_lba(targets.partition_start + targets.metadata_file_block);
  }

  fixture::WritableVolume volume;
  std::optional<fixture::MountedVolume> mounted;
  CommitTargets targets;
  std::optional<MetadataCommitter> committer;
  std::vector<Lba> writes;
};

// 読み直した dir の、読めるファイルの数。解析の失敗があれば 0
std::size_t files_in(const std::optional<fixture::MountedVolume>& after) {
  if (!after.has_value() || after->failures != 0) {
    return 0;
  }
  const Node* dir = after->tree.node(fixture::kDirUniqueId + 2);
  if (dir == nullptr) {
    return 0;
  }
  std::size_t count = 0;
  for (const DirEntry& entry : dir->children()) {
    count += after->tree.node(entry.ino) != nullptr ? 1 : 0;
  }
  return count;
}

// TU-83-457
TEST(MetadataCommitterExtensionTest, ExtendsTheMetadataFileOnceForARecord) {
  // Given: 512 ブロックだけ伸ばす記録
  FullDisc small;
  ASSERT_TRUE(small.committer.has_value());
  const Result<std::vector<LogicalBlockAddress>> once = small.commit(creating_in_dir(kEcc * 2));
  ASSERT_EQ(once.error_if_failed(), nullptr);
  ASSERT_EQ(small.committer->free_space().metadata.block_count(), 2 * kExtensionBlocks);
  FullDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(creating_in_dir(kManyFiles));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(disc.entry_writes(), small.entry_writes());
  const std::optional<fixture::MountedVolume> after = disc.volume.mount();
  EXPECT_EQ(files_in(after), kManyFiles);
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(after->free_space->metadata.block_count(), 4 * kExtensionBlocks);
  EXPECT_EQ(after->free_space->metadata.to_bitmap(),
            disc.committer->free_space().metadata.to_bitmap());
}

// TU-83-458
TEST(MetadataCommitterExtensionTest, ReturnsTheAddedSpaceWhenTheRestIsNotAvailable) {
  // Given
  FullDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.leave_one_extension();
  const FreeSpace before = disc.committer->free_space();
  const std::vector<std::byte> entry = disc.metadata_file_entry();

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(creating_in_dir(kManyFiles));

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kNoSpace);
  const FreeSpace& after = disc.committer->free_space();
  EXPECT_EQ(after.metadata.block_count(), before.metadata.block_count());
  EXPECT_EQ(after.metadata.to_bitmap(), before.metadata.to_bitmap());
  EXPECT_EQ(after.physical.to_bitmap(), before.physical.to_bitmap());
  EXPECT_EQ(disc.entry_writes(), 0);
  EXPECT_EQ(disc.metadata_file_entry(), entry);
}

// TU-83-459
TEST(MetadataCommitterExtensionTest, RecordsAgainAfterTheAddedSpaceWasReturned) {
  // Given
  FullDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.leave_one_extension();
  const Result<std::vector<LogicalBlockAddress>> failed = disc.commit(creating_in_dir(kManyFiles));
  ASSERT_NE(failed.error_if_failed(), nullptr);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating_in_dir(1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(files_in(disc.volume.mount()), 1U);
}

// TU-83-460
TEST(MetadataCommitterExtensionTest, AddsTwoAllocationExtentDescriptorsInOneRecord) {
  // Given: 1 つの ECC ブロックが 1 つの Allocation Descriptor になる
  constexpr std::uint32_t kScatteredFiles = 16500;
  FullDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.leave_every_other(kAfterMetadata + kEcc, 700);
  const std::uint64_t free_before = disc.committer->free_space().physical.free_blocks();

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(creating_in_dir(kScatteredFiles));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<fixture::MountedVolume> after = disc.volume.mount();
  EXPECT_EQ(files_in(after), kScatteredFiles);
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  const std::uint32_t added = after->free_space->metadata.block_count() - kExtensionBlocks;
  const std::uint64_t used = free_before - disc.committer->free_space().physical.free_blocks();
  EXPECT_GE(used - added, 2 * kEcc);
}

// TU-83-465
TEST(MetadataCommitterExtensionTest, ReleasesEveryRemovedFileOfALargeRequest) {
  // Given
  constexpr std::uint32_t kMoreThanReadAtOnce = 8193;
  FullDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Result<std::vector<LogicalBlockAddress>> created =
      disc.commit(creating_in_dir(kMoreThanReadAtOnce));
  ASSERT_NE(created.value_or_null(), nullptr);
  CommitRequest request = creating_in_dir(0);
  for (const LogicalBlockAddress& icb : *created.value_or_null()) {
    request.removed.push_back(RemovedEntry{.icb = icb, .is_directory = false, .released = {}});
  }

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& metadata = disc.committer->free_space().metadata;
  EXPECT_TRUE(
      std::ranges::all_of(*created.value_or_null(), [&metadata](const LogicalBlockAddress& icb) {
        return (metadata.free_mask(icb.logical_block_number) & 1U) != 0;
      }));
}

}  // namespace
}  // namespace rurifs
