#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/overwrite_observer.hpp"
#include "rurifs/udf/xattr_space.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/command_log.hpp"
#include "support/fixture/failing_reads.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::Command;
using fixture::CommandLog;
using fixture::created_entry;
using fixture::created_record;
using fixture::metadata_block;
using fixture::MountedVolume;
using fixture::record_of;
using fixture::WritableVolume;

constexpr std::uint8_t kRead10 = 0x28;
constexpr std::uint8_t kWrite12 = 0xAA;
constexpr std::uint8_t kSynchronizeCache = 0x35;
constexpr std::uint32_t kAlways = 1000;
constexpr std::uint32_t kNoLimit = 8;
constexpr std::uint32_t kGapBlock = 32;
constexpr std::uint32_t kFreshBlock = 64;
constexpr std::uint32_t kLowerHalf = 0x0000FFFF;
// ブロック 33 と 35 だけに中身がある ECC ブロックの空き
constexpr std::uint32_t kTwoKept = ~std::uint32_t{0b1010};

// 受けた知らせを覚える OverwriteObserver
class OverwriteCalls final : public OverwriteObserver {
 public:
  explicit OverwriteCalls(bool is_recording = true) : is_recording_(is_recording) {}
  void before_overwrite(std::span<const EccImage> images) override {
    std::vector<Lba>& call = calls.emplace_back();
    for (const EccImage& image : images) {
      call.push_back(image.lba);
    }
  }
  void before_reclaimable(const BlockCandidates& /*added*/) override {}
  void after_commit(std::optional<std::uint64_t> /*recorded_blocks*/,
                    const BlockCandidates& /*remaining*/) override {}
  void after_incomplete_commit() override {}
  void after_recovery(const BlockCandidates& /*remaining*/) override {}
  [[nodiscard]] bool is_recording_overwrites() const noexcept override { return is_recording_; }

  std::vector<std::vector<Lba>> calls;

 private:
  bool is_recording_;
};

std::vector<std::byte> kept_content(char fill) {
  return std::vector<std::byte>(kLogicalBlockSize, static_cast<std::byte>(fill));
}

// ブロック 32 から後ろの ECC ブロックの空きを `masks` にした BD-RE。後ろの ECC ブロックは空き
struct GapDisc {
  explicit GapDisc(const std::vector<std::uint32_t>& masks = {kTwoKept},
                   std::uint32_t extra_files = 0)
      : volume(fixture::kRoomyDiscBlocks) {
    if (!volume.format() || !volume.populate(extra_files) ||
        !volume.write_metadata_block(33, kept_content('b')) ||
        !volume.write_metadata_block(35, kept_content('d'))) {
      return;
    }
    mounted = volume.mount();
    if (!mounted.has_value()) {
      return;
    }
    set_masks(masks);
    targets = *commit_targets_of(mounted->layout, fixture::kDataStartBlock);
    build();
  }

  void set_masks(const std::vector<std::uint32_t>& masks, std::uint32_t first_block = kGapBlock) {
    FreeSpaceMap& map = mounted->free_space->metadata;
    for (std::uint32_t index = 0; index < masks.size(); ++index) {
      for (std::uint32_t offset = 0; offset < kLogicalBlocksPerEccBlock; ++offset) {
        if ((masks[index] >> offset & 1U) == 0) {
          map.mark_used(first_block + (index * kLogicalBlocksPerEccBlock) + offset, 1);
        }
      }
    }
  }

  void build() {
    committer.emplace(targets, FreeSpace{*mounted->free_space}, volume.logger(),
                      DataWriteMode::kVerified, 0);
  }

  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(const CommitRequest& request) {
    DeviceSession session = volume.lock().begin_session("commit");
    return committer->commit(session, request);
  }

  // 出したコマンドを`log`に覚えながら記録する
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(const CommitRequest& request,
                                                                CommandLog& log) {
    Statistics statistics;
    DeviceIoLock lock(log, statistics, volume.logger());
    DeviceSession session = lock.begin_session("commit");
    return committer->commit(session, request);
  }

  // 読み直して、ブロック 0 からの ECC ブロックの空きを`masks`だけにする。File Set Descriptor が
  // 別の場所にあるものとして、どの ECC ブロックにも入れられるようにする
  [[nodiscard]] bool restart(const std::vector<std::uint32_t>& masks) {
    mounted = volume.mount();
    if (!mounted.has_value()) {
      return false;
    }
    set_masks(masks, 0);
    targets.file_set_block = std::nullopt;
    build();
    return true;
  }

  // 作った File Entry のブロック番号。失敗したら空
  [[nodiscard]] std::vector<std::uint32_t> blocks_created_by(const CommitRequest& request) {
    const Result<std::vector<LogicalBlockAddress>> committed = commit(request);
    const std::vector<LogicalBlockAddress>* locations = committed.value_or_null();
    std::vector<std::uint32_t> blocks;
    if (locations != nullptr) {
      for (const LogicalBlockAddress& location : *locations) {
        blocks.push_back(location.logical_block_number);
      }
    }
    return blocks;
  }

  [[nodiscard]] std::vector<std::byte> read(std::uint32_t block) {
    return volume.read_lba(fixture::kMetadataLba + block);
  }

  void fail(std::uint8_t opcode, Lba lba, std::uint32_t fire_count) {
    volume.device().add_injection_rule(
        InjectionRule{.opcode = opcode,
                      .lba = lba,
                      .skip_count = 0,
                      .fire_count = fire_count,
                      .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});
  }

  [[nodiscard]] bool is_free(std::uint32_t block) const {
    return (committer->free_space().metadata.free_mask(block) & 1U) != 0;
  }

  WritableVolume volume;
  std::optional<MountedVolume> mounted;
  CommitTargets targets;
  std::optional<MetadataCommitter> committer;
};

Lba lba_of(std::uint32_t block) { return fixture::kMetadataLba + block; }

std::vector<DirectoryRecord> root_records() {
  return {record_of("dir", metadata_block(fixture::kDirBlock), fixture::kDirUniqueId, true),
          record_of("file", metadata_block(fixture::kFileBlock), fixture::kFileUniqueId, false)};
}

// `count` 個のファイルを作る要求。20 個までをルートに、残りを dir に置く
CommitRequest creating(std::uint32_t count, std::uint32_t max_gap_writes = kNoLimit,
                       std::uint64_t first_id = fixture::kNextUniqueId) {
  constexpr std::uint32_t kInRoot = 20;
  CommitRequest request;
  std::vector<DirectoryRecord> root = root_records();
  std::vector<DirectoryRecord> dir{
      record_of("inner", metadata_block(fixture::kInnerBlock), fixture::kInnerUniqueId, false)};
  for (std::uint32_t index = 0; index < count; ++index) {
    const std::uint64_t id = first_id + index;
    DirectoryRecord record = created_record("n" + std::to_string(id), id, false);
    record.created = index;
    (index < kInRoot ? root : dir).push_back(std::move(record));
    request.created.push_back(created_entry(id, false));
  }
  const LogicalBlockAddress root_icb = metadata_block(fixture::kRootBlock);
  request.directories.push_back(fixture::directory_rewrite(root_icb, root_icb, std::move(root)));
  request.directories.push_back(
      fixture::directory_rewrite(metadata_block(fixture::kDirBlock), root_icb, std::move(dir)));
  request.next_unique_id = first_id + count;
  request.fills_gaps = max_gap_writes != 0;
  request.max_gap_writes = max_gap_writes;
  return request;
}

std::size_t files_read_back(WritableVolume& volume) {
  const std::optional<MountedVolume> after = volume.mount();
  if (!after.has_value() || after->failures != 0) {
    return 0;
  }
  const Node* dir = after->tree.node(fixture::kDirUniqueId + 2);
  return dir == nullptr ? 0 : after->tree.root()->children().size() + dir->children().size() - 3;
}

// TU-83-391
TEST(MetadataCommitterGapTest, PlacesANewEntryInAGap) {
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  EXPECT_EQ(disc.blocks_created_by(creating(1)), std::vector<std::uint32_t>{kGapBlock});
}

// TU-83-392
TEST(MetadataCommitterGapTest, KeepsTheBlocksThatShareTheEccBlock) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  ASSERT_EQ(disc.blocks_created_by(creating(1)), std::vector<std::uint32_t>{kGapBlock});

  // Then
  EXPECT_EQ(disc.read(33), kept_content('b'));
  EXPECT_EQ(disc.read(35), kept_content('d'));
}

// TU-83-393
TEST(MetadataCommitterGapTest, UsesAFreeEccBlockWhenNoGapIsAllowed) {
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  EXPECT_EQ(disc.blocks_created_by(creating(1, 0)), std::vector<std::uint32_t>{kFreshBlock});
}

// TU-83-394
TEST(MetadataCommitterGapTest, DoesNotUseAnEccBlockLessThanHalfFree) {
  GapDisc disc({0x00007FFF});
  ASSERT_TRUE(disc.committer.has_value());

  EXPECT_EQ(disc.blocks_created_by(creating(1)), std::vector<std::uint32_t>{kFreshBlock});
}

// TU-83-395
TEST(MetadataCommitterGapTest, DoesNotUseTheEccBlockOfTheFileSetDescriptor) {
  GapDisc disc({});
  ASSERT_TRUE(disc.committer.has_value());

  EXPECT_EQ(disc.blocks_created_by(creating(1)), std::vector<std::uint32_t>{kGapBlock});
}

// TU-83-396
TEST(MetadataCommitterGapTest, StartsFromTheEmptiestEccBlock) {
  GapDisc disc({kLowerHalf, 0x000FFFFF});
  ASSERT_TRUE(disc.committer.has_value());

  EXPECT_EQ(disc.blocks_created_by(creating(1)), std::vector<std::uint32_t>{64});
}

// TU-83-397
TEST(MetadataCommitterGapTest, PlacesTheRestInAFreeEccBlock) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_created_by(creating(40));

  // Then
  ASSERT_EQ(blocks.size(), 40U);
  EXPECT_TRUE(std::ranges::all_of(std::span{blocks}.first(30),
                                  [](std::uint32_t block) { return block < kFreshBlock; }));
  EXPECT_EQ(blocks[30], kFreshBlock);
  EXPECT_EQ(blocks[39], kFreshBlock + 9);
  EXPECT_EQ(files_read_back(disc.volume), 40U);
}

// TU-83-398
TEST(MetadataCommitterGapTest, KeepsToTheLimitOfPlaces) {
  // Given
  GapDisc disc({kLowerHalf, 0, kLowerHalf});
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_created_by(creating(20, 1));

  // Then
  ASSERT_EQ(blocks.size(), 20U);
  EXPECT_EQ(blocks[15], kGapBlock + 15);
  EXPECT_EQ(blocks[16], 128U);
  EXPECT_EQ(blocks[19], 131U);
}

// TU-83-399
TEST(MetadataCommitterGapTest, CountsAdjacentEccBlocksAsOnePlace) {
  // Given
  GapDisc disc({kLowerHalf, kLowerHalf});
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_created_by(creating(32, 1));

  // Then
  ASSERT_EQ(blocks.size(), 32U);
  EXPECT_EQ(blocks[15], 47U);
  EXPECT_EQ(blocks[31], 79U);
  EXPECT_EQ(files_read_back(disc.volume), 32U);
}

// TU-83-400
TEST(MetadataCommitterGapTest, NotifiesEveryEccBlockBeforeWritingTheFirst) {
  // Given: 隙間への最初の書き込みが失敗する
  GapDisc disc({kLowerHalf, 0, kLowerHalf});
  ASSERT_TRUE(disc.committer.has_value());
  OverwriteCalls observer;
  disc.committer->set_observer(&observer);
  disc.fail(kWrite12, lba_of(32), kAlways);

  // When
  ASSERT_TRUE(disc.blocks_created_by(creating(20)).empty());

  // Then
  ASSERT_FALSE(observer.calls.empty());
  EXPECT_EQ(observer.calls.back(), (std::vector<Lba>{lba_of(0), lba_of(32), lba_of(96)}));
}

// TU-83-401
TEST(MetadataCommitterGapTest, StopsRecordingWhenAGapCannotBeWritten) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail(kWrite12, lba_of(kGapBlock), kAlways);

  // When
  const Result<std::vector<LogicalBlockAddress>> first = disc.commit(creating(1));
  const Result<std::vector<LogicalBlockAddress>> second = disc.commit(creating(1));

  // Then
  ASSERT_NE(first.error_if_failed(), nullptr);
  EXPECT_EQ(first.error_if_failed()->code, ErrorCode::kDeviceIo);
  ASSERT_NE(second.error_if_failed(), nullptr);
  EXPECT_EQ(second.error_if_failed()->code, ErrorCode::kReadOnly);
}

// TU-83-402
TEST(MetadataCommitterGapTest, ReturnsOnlyTheTakenBlocksAfterAFailure) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Lba bitmap = disc.committer->free_space().metadata_bitmap_lba;
  disc.fail(kWrite12, bitmap - (bitmap % kLogicalBlocksPerEccBlock), 2);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(1));

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kDeviceIo);
  EXPECT_TRUE(disc.is_free(32));
  EXPECT_FALSE(disc.is_free(33));
  EXPECT_FALSE(disc.is_free(35));
}

// TU-83-403
TEST(MetadataCommitterGapTest, UsesAFreeEccBlockWhenTheGapCannotBeRead) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  disc.volume.logger().add_sink(std::move(sink));
  disc.fail(kRead10, lba_of(kGapBlock), 2);

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_created_by(creating(1));

  // Then
  EXPECT_EQ(blocks, std::vector<std::uint32_t>{kFreshBlock});
  EXPECT_EQ(records.records().size(), 1U);
}

// TU-83-404
TEST(MetadataCommitterGapTest, DoesNotTryAnUnreadableGapAgain) {
  // Given
  GapDisc disc({~std::uint32_t{0b10}, 0});
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail(kRead10, lba_of(kGapBlock), 2);
  ASSERT_EQ(disc.blocks_created_by(creating(1)), std::vector<std::uint32_t>{96});

  // When
  const std::vector<std::uint32_t> blocks =
      disc.blocks_created_by(creating(1, kNoLimit, fixture::kNextUniqueId + 1));

  // Then
  ASSERT_EQ(blocks.size(), 1U);
  EXPECT_GE(blocks.front(), 96U);
}

// ルートの内容が 3 ブロックになる要求
CommitRequest three_block_root() {
  constexpr std::uint32_t kLinks = 110;
  CommitRequest request;
  std::vector<DirectoryRecord> root = root_records();
  for (std::uint32_t index = 0; index < kLinks; ++index) {
    root.push_back(record_of("link" + std::to_string(index), metadata_block(fixture::kFileBlock),
                             fixture::kFileUniqueId, false));
  }
  const LogicalBlockAddress root_icb = metadata_block(fixture::kRootBlock);
  request.directories.push_back(fixture::directory_rewrite(root_icb, root_icb, std::move(root)));
  request.next_unique_id = fixture::kNextUniqueId;
  request.fills_gaps = true;
  request.max_gap_writes = kNoLimit;
  return request;
}

std::uint32_t le32_at(const std::vector<std::byte>& data, std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= std::to_integer<std::uint32_t>(data[offset + index]) << (8 * index);
  }
  return value;
}

constexpr std::size_t kLongAdBytes = 16;

// Extended File Entry の Allocation Descriptor（long_ad）の、長さと位置
std::vector<std::pair<std::uint32_t, std::uint32_t>> long_ads_of(
    const std::vector<std::byte>& entry) {
  const std::size_t first = std::size_t{216} + le32_at(entry, 208);
  const std::size_t bytes = le32_at(entry, 212);
  std::vector<std::pair<std::uint32_t, std::uint32_t>> ads;
  for (std::size_t offset = 0; offset < bytes; offset += kLongAdBytes) {
    ads.emplace_back(le32_at(entry, first + offset), le32_at(entry, first + offset + 4));
  }
  return ads;
}

// TU-83-405
TEST(MetadataCommitterGapTest, PlacesAListInAGapThatHoldsItWhole) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(three_block_root());
  ASSERT_EQ(committed.error_if_failed(), nullptr);

  // Then
  const auto extents = long_ads_of(disc.read(fixture::kRootBlock));
  ASSERT_EQ(extents.size(), 1U);
  EXPECT_GT(extents.front().first, 2 * kLogicalBlockSize);
  EXPECT_EQ(extents.front().second, 36U);
  const std::optional<MountedVolume> after = disc.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 112U);
}

// TU-83-406
TEST(MetadataCommitterGapTest, DoesNotSplitAListToFitInAGap) {
  // Given
  GapDisc disc({0x55555555});
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(three_block_root());
  ASSERT_EQ(committed.error_if_failed(), nullptr);

  // Then
  const auto extents = long_ads_of(disc.read(fixture::kRootBlock));
  ASSERT_EQ(extents.size(), 1U);
  EXPECT_EQ(extents.front().second, kFreshBlock);
}

FileRewrite file_rewrite(std::vector<FileExtent> extents, AttributeChange attributes = {}) {
  const std::uint64_t length = std::uint64_t{extents.size()} * kLogicalBlockSize;
  return FileRewrite{.icb = metadata_block(fixture::kFileBlock),
                     .extents = std::move(extents),
                     .information_length = length,
                     .released = {},
                     .times = Timestamps{},
                     .owner = std::nullopt,
                     .created = std::nullopt,
                     .link_count = std::nullopt,
                     .attributes = std::move(attributes)};
}

CommitRequest file_request(FileRewrite file) {
  CommitRequest request;
  request.files.push_back(std::move(file));
  request.next_unique_id = fixture::kNextUniqueId;
  request.fills_gaps = true;
  request.max_gap_writes = kNoLimit;
  return request;
}

// TU-83-407
TEST(MetadataCommitterGapTest, PlacesAnExtendedAttributeIcbInAGap) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::vector<std::byte> value(10000, std::byte{'v'});
  const Result<ExtendedAttributeSpaces> made = with_xattr({}, "user.big", std::span{value}, 0);
  ASSERT_NE(made.value_or_null(), nullptr);
  const std::vector<std::byte> icb = made.value_or_null()->icb;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(file_request(file_rewrite({}, {.embedded = std::nullopt, .icb = icb})));

  // Then
  constexpr std::size_t kIcbField = 136;
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(le32_at(disc.read(fixture::kFileBlock), kIcbField + 4), kGapBlock);
  const std::optional<MountedVolume> after = disc.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* file = after->tree.node(fixture::kFileUniqueId + 2);
  ASSERT_NE(file, nullptr);
  ASSERT_NE(file->xattr_spaces(), nullptr);
  EXPECT_EQ(file->xattr_spaces()->icb.size(), icb.size());
}

// `count` 個の、1 ブロックずつ離れたエクステント
std::vector<FileExtent> scattered_extents(std::uint32_t first, std::uint32_t count) {
  std::vector<FileExtent> extents;
  extents.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    extents.push_back(
        FileExtent{.file_offset = std::uint64_t{index} * kLogicalBlockSize,
                   .length = kLogicalBlockSize,
                   .location = {.logical_block_number = first + (2 * index),
                                .partition_reference_number = fixture::kPhysicalReference},
                   .kind = ExtentKind::kRecorded});
  }
  return extents;
}

// TU-83-408
TEST(MetadataCommitterGapTest, PlacesAnAllocationExtentDescriptorInAGap) {
  // Given
  constexpr std::uint32_t kExtents = 200;
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Result<std::vector<DataRun>> allocated = disc.committer->allocate_data(13);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::uint32_t first = allocated.value_or_null()->front().first_block;
  const std::vector<FileExtent> extents = scattered_extents(first, kExtents);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(file_request(file_rewrite(extents)));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(long_ads_of(disc.read(fixture::kFileBlock)).back().second, kGapBlock);
  const std::optional<MountedVolume> after = disc.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const auto* read = std::get_if<std::vector<FileExtent>>(
      &after->tree.node(fixture::kFileUniqueId + 2)->content());
  ASSERT_NE(read, nullptr);
  ASSERT_EQ(read->size(), kExtents);
  EXPECT_EQ(read->back().location, extents.back().location);
}

// TU-83-420
TEST(MetadataCommitterGapTest, DoesNotLeaveTheOldBytesOfAGap) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  ASSERT_TRUE(disc.volume.write_metadata_block(kGapBlock, kept_content('x')));
  const Result<std::vector<DataRun>> allocated = disc.committer->allocate_data(13);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::uint32_t first = allocated.value_or_null()->front().first_block;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(file_request(file_rewrite(scattered_extents(first, 200))));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  ASSERT_EQ(long_ads_of(disc.read(fixture::kFileBlock)).back().second, kGapBlock);
  constexpr std::size_t kTagReserved = 5;
  constexpr std::size_t kFirstImplementationUse = 24 + 10;
  const std::vector<std::byte> descriptor = disc.read(kGapBlock);
  EXPECT_EQ(descriptor[kTagReserved], std::byte{0});
  EXPECT_EQ(descriptor[kFirstImplementationUse], std::byte{0});
  EXPECT_EQ(descriptor.back(), std::byte{0});
}

// TU-83-409
TEST(MetadataCommitterGapTest, KeepsTheNewEntryWhenTheSameEccBlockIsSwitched) {
  // Given: 足したファイルの File Entry はブロック 5 から並び、最後の 1 つがブロック 32 にある
  constexpr std::uint32_t kExtraFiles = 28;
  constexpr std::uint32_t kSwitchedBlock = 32;
  GapDisc disc({~std::uint32_t{1}}, kExtraFiles);
  ASSERT_TRUE(disc.committer.has_value());
  CommitRequest request = creating(1, kNoLimit, fixture::kNextUniqueId + kExtraFiles);
  request.directories.front().entries.push_back(record_of(
      "switched", metadata_block(kSwitchedBlock), fixture::kNextUniqueId + kExtraFiles - 1, false));
  request.entries.push_back(
      EntryRewrite{.icb = metadata_block(kSwitchedBlock),
                   .owner = OwnerAttributes{.mode = 0600, .uid = 1234, .gid = 0},
                   .times = fixture::fixed_times(),
                   .link_count = 1});

  // When
  ASSERT_EQ(disc.blocks_created_by(request), std::vector<std::uint32_t>{64});

  // Then
  const std::optional<MountedVolume> after = disc.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* switched = after->tree.node(fixture::kNextUniqueId + kExtraFiles - 1 + 2);
  ASSERT_NE(switched, nullptr);
  EXPECT_EQ(switched->attr().uid, 1234U);
  EXPECT_NE(after->tree.node(fixture::kNextUniqueId + kExtraFiles + 2), nullptr);
}

// TU-83-410
TEST(MetadataCommitterGapTest, DoesNotTouchTheGapsWhenAFreeEccBlockCannotBeWritten) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::vector<std::byte> before = disc.read(kGapBlock);
  disc.fail(kWrite12, lba_of(kFreshBlock), kAlways);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(40));

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(disc.read(kGapBlock), before);
}

void make_many_gaps(GapDisc& disc) {
  fixture::leave_many_gaps(disc.mounted->free_space->metadata);
  disc.build();
}

// TU-83-411
TEST(MetadataCommitterGapTest, FillsTheGapsWhenThereAreMany) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  make_many_gaps(disc);
  OverwriteCalls observer;
  disc.committer->set_observer(&observer);

  EXPECT_TRUE(disc.committer->fills_gaps());
}

// TU-83-412
TEST(MetadataCommitterGapTest, DoesNotFillTheGapsWithoutAJournal) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  make_many_gaps(disc);

  EXPECT_FALSE(disc.committer->fills_gaps());
}

// TU-83-413
TEST(MetadataCommitterGapTest, DoesNotFillTheGapsWhenTheJournalCannotRecordTheOverwrites) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  make_many_gaps(disc);
  OverwriteCalls observer(false);
  disc.committer->set_observer(&observer);

  EXPECT_FALSE(disc.committer->fills_gaps());
}

// TU-83-414
TEST(MetadataCommitterGapTest, DoesNotFillTheGapsWhenThereAreFew) {
  // Given
  GapDisc disc({});
  ASSERT_TRUE(disc.committer.has_value());
  OverwriteCalls observer;
  disc.committer->set_observer(&observer);

  EXPECT_FALSE(disc.committer->fills_gaps());
}

// TU-83-415
TEST(MetadataCommitterGapTest, CountsTheFilledEccBlocks) {
  // Given
  GapDisc disc({kLowerHalf, 0, kLowerHalf});
  ASSERT_TRUE(disc.committer.has_value());

  // When
  ASSERT_EQ(disc.blocks_created_by(creating(20)).size(), 20U);

  // Then
  EXPECT_EQ(disc.committer->filled_ecc_blocks(), 2U);
}

// TU-83-416
TEST(MetadataCommitterGapTest, UsesTheFirstEccBlockWithoutAFileSetDescriptor) {
  // Given
  GapDisc disc({});
  ASSERT_TRUE(disc.committer.has_value());
  disc.targets.file_set_block = std::nullopt;
  disc.build();

  EXPECT_EQ(disc.blocks_created_by(creating(1)),
            std::vector<std::uint32_t>{fixture::kInnerBlock + 1});
}

// TU-83-417
TEST(MetadataCommitterGapTest, AppendsToTheTrackOfAWriteOnceDisc) {
  // Given
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  fixture::Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba writable = fixture::nwa_of(volume, 2);
  CommitRequest request = fixture::creating_in(metadata_block(fixture::kBdrRootBlock), {}, "dir",
                                               fixture::kDirUniqueId, true);
  request.fills_gaps = true;
  request.max_gap_writes = kNoLimit;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(request);

  // Then
  const std::vector<LogicalBlockAddress>* created = committed.value_or_null();
  ASSERT_NE(created, nullptr);
  EXPECT_EQ(
      recording.committer->free_space().metadata.lba_of(created->front().logical_block_number),
      writable);
}

// TU-83-418
TEST(MetadataCommitterGapTest, FindsTheFileSetDescriptorInTheMetadataPartition) {
  const GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  EXPECT_EQ(disc.targets.file_set_block, 0U);
}

// TU-83-419
TEST(MetadataCommitterGapTest, IgnoresAFileSetDescriptorOutsideTheMetadataPartition) {
  // Given
  const GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  VolumeLayout layout = disc.mounted->layout;
  layout.file_set_location.partition_reference_number = fixture::kPhysicalReference;

  // When
  const std::optional<CommitTargets> targets = commit_targets_of(layout, fixture::kDataStartBlock);

  // Then
  ASSERT_TRUE(targets.has_value());
  EXPECT_FALSE(targets->file_set_block.has_value());
}

constexpr std::uint32_t kLastFree = 0x80000000;
constexpr std::uint64_t kOtherId = fixture::kNextUniqueId;
constexpr std::uint64_t kNewId = fixture::kNextUniqueId + 1;

// ルートに空のディレクトリ "a" を作る要求
CommitRequest creating_directory() {
  CommitRequest request = fixture::creating_in(metadata_block(fixture::kRootBlock), root_records(),
                                               "a", kOtherId, true);
  request.directories.front().parent = metadata_block(fixture::kRootBlock);
  return request;
}

// "a" の中にファイルを 1 つ作り、ルートも書き直す要求
CommitRequest creating_in_other(std::uint32_t other_block) {
  const LogicalBlockAddress root = metadata_block(fixture::kRootBlock);
  std::vector<DirectoryRecord> entries = root_records();
  entries.push_back(record_of("a", metadata_block(other_block), kOtherId, true));
  CommitRequest request;
  request.directories.push_back(fixture::directory_rewrite(root, root, std::move(entries)));
  request.directories.push_back(fixture::directory_rewrite(metadata_block(other_block), root,
                                                           {created_record("new", kNewId, false)}));
  request.created.push_back(created_entry(kNewId, false));
  request.next_unique_id = kNewId + 1;
  request.fills_gaps = true;
  request.max_gap_writes = kNoLimit;
  return request;
}

// "a" の File Entry をブロック `block` に作り、ルートの ECC ブロックの最後の 1 ブロックだけを空けた
// ディスク
bool prepare_other(GapDisc& disc, std::uint32_t block) {
  if (!disc.committer.has_value() ||
      disc.blocks_created_by(creating_directory()) != std::vector<std::uint32_t>{block}) {
    return false;
  }
  std::vector<std::uint32_t> masks((block / kLogicalBlocksPerEccBlock) + 1, 0);
  masks.front() = kLastFree;
  return disc.restart(masks);
}

std::size_t position_of(const std::vector<Lba>& lbas, Lba lba) {
  return static_cast<std::size_t>(std::ranges::find(lbas, lba) - lbas.begin());
}

// TU-83-421
TEST(MetadataCommitterGapTest, WritesANewEntryTogetherWithTheEntryThatPointsToIt) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  ASSERT_TRUE(disc.restart({kLastFree, 0}));
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(1), log);

  // Then
  const std::vector<LogicalBlockAddress>* created = committed.value_or_null();
  ASSERT_NE(created, nullptr);
  EXPECT_EQ(created->front().logical_block_number, 31U);
  EXPECT_EQ(log.metadata_writes(), std::vector<Lba>{lba_of(0)});
  EXPECT_EQ(files_read_back(disc.volume), 1U);
}

// TU-83-422
TEST(MetadataCommitterGapTest, WritesANewEntryBeforeTheEntryThatPointsToIt) {
  // Given
  GapDisc disc({0, 0});
  ASSERT_TRUE(prepare_other(disc, 96));
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(creating_in_other(96), log);

  // Then
  const std::vector<LogicalBlockAddress>* created = committed.value_or_null();
  ASSERT_NE(created, nullptr);
  EXPECT_EQ(created->front().logical_block_number, 31U);
  EXPECT_EQ(log.metadata_writes(), (std::vector<Lba>{lba_of(0), lba_of(96)}));
}

// TU-83-423
TEST(MetadataCommitterGapTest, DoesNotShareAWriteWithTheEntryThatPointsToIt) {
  // Given
  GapDisc disc({});
  ASSERT_TRUE(prepare_other(disc, 32));

  // When / Then
  EXPECT_EQ(disc.blocks_created_by(creating_in_other(32)), std::vector<std::uint32_t>{64});
}

// TU-83-424
TEST(MetadataCommitterGapTest, NotifiesTheOverwritesAtOnceBetweenTheBitmaps) {
  // Given
  GapDisc disc({kLowerHalf, 0, kLowerHalf});
  ASSERT_TRUE(disc.committer.has_value());
  OverwriteCalls observer;
  disc.committer->set_observer(&observer);

  // When
  ASSERT_EQ(disc.blocks_created_by(creating(20)).size(), 20U);

  // Then: 最初の知らせは LVID のもの
  ASSERT_EQ(observer.calls.size(), 4U);
  const Lba bitmap = disc.mounted->free_space->metadata_bitmap_lba;
  const std::vector<Lba> bitmaps{bitmap - (bitmap % kLogicalBlocksPerEccBlock)};
  EXPECT_EQ(observer.calls[1], bitmaps);
  EXPECT_EQ(observer.calls[2], (std::vector<Lba>{lba_of(0), lba_of(32), lba_of(96)}));
  EXPECT_EQ(observer.calls[3], bitmaps);
}

// TU-83-425
TEST(MetadataCommitterGapTest, ReadsNothingAfterItStartsWriting) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(40), log);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const auto first = std::ranges::find_if(log.commands, [](const Command& command) {
    return command.opcode == kWrite12 && command.lba == lba_of(kFreshBlock);
  });
  ASSERT_NE(first, log.commands.end());
  EXPECT_TRUE(std::all_of(first, log.commands.end(),
                          [](const Command& command) { return command.opcode != kRead10; }));
}

// 全体が空いた ECC ブロックに 5 つ以上書く要求。`kGapBlock`から後ろがすべて空いたディスクで使う
CommitRequest filling_many_ecc_blocks() { return creating(200, 0); }

// TU-83-426
TEST(MetadataCommitterGapTest, SynchronizesTheFreeEccBlocksOnce) {
  // Given
  GapDisc disc({});
  ASSERT_TRUE(disc.committer.has_value());
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(filling_many_ecc_blocks(), log);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  auto command = std::ranges::find(log.commands, lba_of(kGapBlock), &Command::lba);
  ASSERT_GE(log.commands.end() - command, 3);
  EXPECT_EQ(command->opcode, kWrite12);
  EXPECT_EQ((++command)->opcode, kWrite12);
  EXPECT_EQ((++command)->opcode, kSynchronizeCache);
  EXPECT_EQ(files_read_back(disc.volume), 200U);
}

// `log`で、全体が空いた ECC ブロックをすべて書き直した後に File Entry を書き換えたか
void expect_rewritten_before_switching(const CommandLog& log) {
  const std::vector<Lba> writes = log.metadata_writes();
  EXPECT_EQ(std::ranges::count(writes, lba_of(kGapBlock)), 2);
  EXPECT_EQ(std::ranges::count(writes, lba_of(kGapBlock + kLogicalBlocksPerEccBlock)), 1);
  EXPECT_EQ(position_of(writes, lba_of(0)), writes.size() - 1);
}

// TU-83-427
TEST(MetadataCommitterGapTest, RewritesTheFreeEccBlocksWhenTheyWereNotConfirmed) {
  // Given: 1 回目の SYNCHRONIZE CACHE は LVID のもの
  GapDisc disc({});
  ASSERT_TRUE(disc.committer.has_value());
  disc.volume.device().add_injection_rule(
      InjectionRule{.opcode = kSynchronizeCache,
                    .lba = std::nullopt,
                    .skip_count = 1,
                    .fire_count = 1,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(filling_many_ecc_blocks(), log);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  expect_rewritten_before_switching(log);
  EXPECT_EQ(files_read_back(disc.volume), 200U);
}

// TU-83-428
TEST(MetadataCommitterGapTest, RewritesTheFreeEccBlocksWhenOneWriteFailed) {
  // Given
  GapDisc disc({});
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail(kWrite12, lba_of(kGapBlock + 128), 1);
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.commit(filling_many_ecc_blocks(), log);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  expect_rewritten_before_switching(log);
  EXPECT_EQ(files_read_back(disc.volume), 200U);
}

// TU-83-429
TEST(MetadataCommitterGapTest, RecordsAgainAfterAFreeEccBlockCouldNotBeWritten) {
  // Given: 続けて書く 1 回と、書き直しの 2 回が失敗する
  GapDisc disc({});
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail(kWrite12, lba_of(kGapBlock), 3);
  const std::uint64_t before = disc.committer->free_space().metadata.free_blocks();

  // When
  const Result<std::vector<LogicalBlockAddress>> failed = disc.commit(creating(1, 0));

  // Then
  EXPECT_NE(failed.error_if_failed(), nullptr);
  EXPECT_EQ(disc.committer->free_space().metadata.free_blocks(), before);
  EXPECT_EQ(disc.blocks_created_by(creating(1, 0)), std::vector<std::uint32_t>{kFreshBlock});
}

// TU-83-430
TEST(MetadataCommitterGapTest, WritesNothingWhenAnEccBlockToRewriteCannotBeRead) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  ASSERT_EQ(disc.blocks_created_by(creating(1)).size(), 1U);
  disc.fail(kRead10, lba_of(0), kAlways);
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> failed =
      disc.commit(creating(40, kNoLimit, kNewId), log);

  // Then
  EXPECT_NE(failed.error_if_failed(), nullptr);
  EXPECT_TRUE(log.lbas_of(kWrite12).empty());
  const Result<std::vector<LogicalBlockAddress>> next = disc.commit(creating(1));
  ASSERT_NE(next.error_if_failed(), nullptr);
  EXPECT_EQ(next.error_if_failed()->code, ErrorCode::kReadOnly);
}

// TU-83-431
TEST(MetadataCommitterGapTest, WritesTheDestinationOfAMoveBeforeTheSource) {
  // Given
  GapDisc disc({0, 0});
  ASSERT_TRUE(prepare_other(disc, 96));
  CommitRequest request = creating_in_other(96);
  std::erase_if(request.directories[0].entries,
                [](const DirectoryRecord& record) { return record.name == "dir"; });
  request.directories[1].entries.push_back(
      record_of("dir", metadata_block(fixture::kDirBlock), fixture::kDirUniqueId, true));
  request.directories[1].switches_first = true;
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(request, log);

  // Then
  const std::vector<LogicalBlockAddress>* created = committed.value_or_null();
  ASSERT_NE(created, nullptr);
  EXPECT_NE(created->front().logical_block_number, 31U);
  const std::vector<Lba> writes = log.metadata_writes();
  EXPECT_LT(position_of(writes, lba_of(96)), position_of(writes, lba_of(0)));
}

// TU-83-432
TEST(MetadataCommitterGapTest, PlacesWhatIsInsideANewDirectoryBesideTheExistingParent) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  ASSERT_TRUE(disc.restart({0xC0000000, 0}));
  CommitRequest request = creating_directory();
  DirectoryRecord inside = created_record("new", kNewId, false);
  inside.created = 1;
  request.directories[1].entries.push_back(std::move(inside));
  request.created.push_back(created_entry(kNewId, false));
  request.next_unique_id = kNewId + 1;
  request.fills_gaps = true;
  request.max_gap_writes = kNoLimit;

  // When / Then
  EXPECT_EQ(disc.blocks_created_by(request), (std::vector<std::uint32_t>{30, 31}));
}

// TU-83-433
TEST(MetadataCommitterGapTest, KeepsTheExtensionUsedWhenTheDataBitsAreWritten) {
  // Given: Metadata Partition に全体が空いた ECC ブロックが無い
  GapDisc disc({});
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t blocks = disc.mounted->free_space->metadata.block_count();
  disc.mounted->free_space->metadata.mark_used(0, blocks);
  disc.build();
  const Result<std::vector<DataRun>> allocated = disc.committer->allocate_data(1);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const DataRun data = allocated.value_or_null()->front();
  CommitRequest request = creating(1);
  request.allocated_data.push_back(
      BlockRange{.first_block = data.first_block, .block_count = kLogicalBlocksPerEccBlock});

  // When
  ASSERT_EQ(disc.blocks_created_by(request), std::vector<std::uint32_t>{blocks});

  // Then
  const std::optional<MountedVolume> after = disc.volume.mount();
  ASSERT_TRUE(after.has_value());
  const FreeSpace& space = *after->free_space;
  const FreeSpaceSpan& added = space.metadata.spans().back();
  const Lba partition_start = space.physical.spans().front().first_lba;
  const Lba last = added.first_lba + added.block_count - kLogicalBlocksPerEccBlock;
  EXPECT_EQ(space.physical.free_mask(static_cast<std::uint32_t>(last - partition_start)), 0U);
  EXPECT_EQ(space.physical.free_mask(data.first_block), 0U);
}

// TU-83-434
TEST(MetadataCommitterGapTest, RecordsAgainAfterTheBitmapCouldNotBeRead) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Lba bitmap = disc.mounted->free_space->metadata_bitmap_lba;
  disc.fail(kRead10, bitmap - (bitmap % kLogicalBlocksPerEccBlock), 2);
  const std::uint64_t before = disc.committer->free_space().metadata.free_blocks();

  // When
  const Result<std::vector<LogicalBlockAddress>> failed = disc.commit(creating(1));

  // Then
  EXPECT_NE(failed.error_if_failed(), nullptr);
  EXPECT_EQ(disc.committer->free_space().metadata.free_blocks(), before);
  EXPECT_EQ(disc.blocks_created_by(creating(1)), std::vector<std::uint32_t>{kGapBlock});
}

// ルートの "dir" を、"a"（ブロック 96）の中に作るディレクトリへ移す要求
CommitRequest moving_into_a_new_directory() {
  CommitRequest request = creating_in_other(96);
  std::erase_if(request.directories[0].entries,
                [](const DirectoryRecord& record) { return record.name == "dir"; });
  request.directories[1].entries = {created_record("new", kNewId, true)};
  request.created = {created_entry(kNewId, true)};
  const LogicalBlockAddress dir = metadata_block(fixture::kDirBlock);
  DirectoryRewrite created = fixture::directory_rewrite(
      dir, metadata_block(96), {record_of("dir", dir, fixture::kDirUniqueId, true)});
  created.created = 0;
  request.directories.push_back(std::move(created));
  DirectoryRewrite moved = fixture::directory_rewrite(
      dir, dir,
      {record_of("inner", metadata_block(fixture::kInnerBlock), fixture::kInnerUniqueId, false)});
  moved.parent_created = 0;
  request.directories.push_back(std::move(moved));
  return request;
}

// TU-83-435
TEST(MetadataCommitterGapTest, WritesTheParentOfANewDestinationBeforeTheSource) {
  // Given
  GapDisc disc({0, 0});
  ASSERT_TRUE(prepare_other(disc, 96));
  CommitRequest request = moving_into_a_new_directory();
  request.directories[2].switches_first = true;
  request.fills_gaps = false;
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(request, log);

  // Then
  ASSERT_NE(committed.value_or_null(), nullptr);
  const std::vector<Lba> writes = log.metadata_writes();
  EXPECT_LT(position_of(writes, lba_of(96)), position_of(writes, lba_of(0)));
}

// TU-83-436
TEST(MetadataCommitterGapTest, WritesANewDirectoryBeforeTheOneMovedIntoIt) {
  // Given: 空きは、移すディレクトリより後に書く、"a" の ECC ブロックにだけある
  GapDisc disc({0, 0});
  ASSERT_TRUE(prepare_other(disc, 96));
  ASSERT_TRUE(disc.restart({0, 0, 0, kLastFree}));

  // When
  const std::vector<std::uint32_t> created = disc.blocks_created_by(moving_into_a_new_directory());

  // Then
  ASSERT_EQ(created.size(), 1U);
  EXPECT_NE(created.front(), 127U);
}

// TU-83-438
TEST(MetadataCommitterGapTest, RewritesEverySeparateFreeRangeAfterAFailedWrite) {
  // Given: 全体が空いた ECC ブロックが、ブロック 32 と 96 からの 2 か所に分かれている
  GapDisc disc({kAllBlocksFree, 0});
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail(kWrite12, lba_of(kGapBlock), 1);
  CommandLog log(disc.volume.device());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(60, 0), log);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<Lba> writes = log.metadata_writes();
  EXPECT_EQ(std::ranges::count(writes, lba_of(kGapBlock)), 2);
  EXPECT_EQ(std::ranges::count(writes, lba_of(96)), 1);
  EXPECT_EQ(files_read_back(disc.volume), 60U);
}

// Metadata Partition にも、Metadata File を伸ばす所にも空きが無いディスク
void use_up(GapDisc& disc) {
  FreeSpace& space = *disc.mounted->free_space;
  space.metadata.mark_used(0, space.metadata.block_count());
  space.physical = FreeSpaceMap({}, space.physical.block_count(),
                                {space.physical.spans().begin(), space.physical.spans().end()});
  disc.build();
}

const AttributeChange kNewAttributeIcb{.embedded = std::nullopt,
                                       .icb = std::vector<std::byte>(kLogicalBlockSize)};

// TU-83-439
TEST(MetadataCommitterGapTest, FailsWithNoSpaceForTheAttributesOfADirectory) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  use_up(disc);
  const LogicalBlockAddress root = metadata_block(fixture::kRootBlock);
  CommitRequest request;
  request.directories.push_back(fixture::directory_rewrite(root, root, root_records()));
  request.directories.front().attributes = kNewAttributeIcb;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(request);

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kNoSpace);
}

// TU-83-440
TEST(MetadataCommitterGapTest, FailsWithNoSpaceForTheAttributesOfAnEntry) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  use_up(disc);
  CommitRequest request;
  request.entries.push_back(EntryRewrite{.icb = metadata_block(fixture::kFileBlock),
                                         .owner = OwnerAttributes{.mode = 0644, .uid = 0, .gid = 0},
                                         .times = Timestamps{},
                                         .link_count = 1,
                                         .attributes = kNewAttributeIcb});

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(request);

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kNoSpace);
}

// Metadata File を伸ばす記録で、`lba` を含む ECC ブロックを読めないと失敗し、以後記録しない
void expect_no_extension_without(GapDisc& disc, Lba lba) {
  disc.mounted->free_space->metadata.mark_used(0, disc.mounted->free_space->metadata.block_count());
  disc.build();
  disc.fail(kRead10, lba - (lba % kLogicalBlocksPerEccBlock), kAlways);

  const Result<std::vector<LogicalBlockAddress>> failed = disc.commit(creating(1));
  EXPECT_NE(failed.error_if_failed(), nullptr);

  const Result<std::vector<LogicalBlockAddress>> next = disc.commit(creating(1));
  ASSERT_NE(next.error_if_failed(), nullptr);
  EXPECT_EQ(next.error_if_failed()->code, ErrorCode::kReadOnly);
}

// TU-83-441
TEST(MetadataCommitterGapTest, StopsWhenTheUnallocatedSpaceBitmapCannotBeReadForAnExtension) {
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  expect_no_extension_without(
      disc, disc.targets.partition_start + disc.targets.unallocated_space_bitmap_block);
}

// TU-83-442
TEST(MetadataCommitterGapTest, StopsWhenTheMetadataBitmapCannotBeReadForAnExtension) {
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  expect_no_extension_without(disc, disc.mounted->free_space->metadata_bitmap_lba);
}

// TU-83-443
TEST(MetadataCommitterGapTest, StopsWhenTheMirrorEntryCannotBeReadForAnExtension) {
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());

  expect_no_extension_without(disc,
                              disc.targets.partition_start + disc.targets.metadata_mirror_block);
}

// TU-83-445
TEST(MetadataCommitterGapTest, AllocatesAnAvoidedEccBlockOnlyForTheRest) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  FreeSpaceMap& physical = disc.mounted->free_space->physical;
  physical.mark_used(0, physical.block_count());
  const std::uint32_t first = disc.targets.data_start_block;
  physical.release(first, 3 * kLogicalBlocksPerEccBlock);
  disc.build();
  disc.committer->avoid_data(std::array{DataRun{.first_block = first, .ecc_blocks = 1}});

  // When
  const Result<std::vector<DataRun>> allocated = disc.committer->allocate_data(3);

  // Then
  const std::vector<DataRun>* runs = allocated.value_or_null();
  ASSERT_NE(runs, nullptr);
  ASSERT_EQ(runs->size(), 2U);
  EXPECT_EQ((*runs)[0].first_block, first + kLogicalBlocksPerEccBlock);
  EXPECT_EQ((*runs)[0].ecc_blocks, 2U);
  EXPECT_EQ((*runs)[1].first_block, first);
  EXPECT_EQ((*runs)[1].ecc_blocks, 1U);
}

// TU-83-446
TEST(MetadataCommitterGapTest, WritesNewMetadataElsewhereAfterAFailure) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail(kWrite12, lba_of(kFreshBlock), kAlways);
  ASSERT_TRUE(disc.blocks_created_by(creating(1, 0)).empty());

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_created_by(creating(1, 0));

  // Then
  EXPECT_EQ(blocks, std::vector<std::uint32_t>{kFreshBlock + kLogicalBlocksPerEccBlock});
  EXPECT_EQ(files_read_back(disc.volume), 1U);
}

// 全体が空いた ECC ブロックを kFreshBlock の 1 つだけにし、Metadata File を伸ばせなくする
void leave_one_fresh(GapDisc& disc) {
  FreeSpace& space = *disc.mounted->free_space;
  space.metadata.mark_used(0, space.metadata.block_count());
  space.metadata.release(kFreshBlock, kLogicalBlocksPerEccBlock);
  space.physical = FreeSpaceMap({}, space.physical.block_count(),
                                {space.physical.spans().begin(), space.physical.spans().end()});
  disc.build();
}

// TU-83-447
TEST(MetadataCommitterGapTest, WritesNewMetadataToTheSamePlaceWithoutAnotherOne) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  leave_one_fresh(disc);
  // 続けて書く 1 回と、記録し直しの 2 回
  disc.fail(kWrite12, lba_of(kFreshBlock), 3);
  ASSERT_TRUE(disc.blocks_created_by(creating(1, 0)).empty());

  // When
  const std::vector<std::uint32_t> blocks = disc.blocks_created_by(creating(1, 0));

  // Then
  EXPECT_EQ(blocks, std::vector<std::uint32_t>{kFreshBlock});
}

// TU-83-448
TEST(MetadataCommitterGapTest, ReportsAnEntryThatCouldNotBeRead) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  fixture::fail_reads_of(disc.volume.device(), lba_of(fixture::kRootBlock), kAlways);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(1));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(disc.committer->failed_to_load());
  EXPECT_FALSE(disc.committer->has_stopped());
}

// TU-83-449
TEST(MetadataCommitterGapTest, DoesNotReportAWriteFailureAsUnreadable) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail(kWrite12, lba_of(kFreshBlock), kAlways);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(1, 0));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
  EXPECT_FALSE(disc.committer->failed_to_load());
}

// TU-83-450
TEST(MetadataCommitterGapTest, ReportsABitmapThatCouldNotBeRead) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Lba bitmap = disc.mounted->free_space->metadata_bitmap_lba;
  disc.fail(kRead10, bitmap - (bitmap % kLogicalBlocksPerEccBlock), kAlways);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(1, 0));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(disc.committer->failed_to_load());
}

// TU-83-452
TEST(MetadataCommitterGapTest, ReportsAMetadataFileEntryThatCouldNotBeRead) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.mounted->free_space->metadata.mark_used(0, disc.mounted->free_space->metadata.block_count());
  disc.build();
  disc.fail(kRead10, disc.targets.partition_start + disc.targets.metadata_file_block, kAlways);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(1));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(disc.committer->failed_to_load());
}

// TU-83-453
TEST(MetadataCommitterGapTest, ReportsThatRecordingStopped) {
  // Given
  GapDisc disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail(kWrite12, lba_of(0), kAlways);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = disc.commit(creating(1));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(disc.committer->has_stopped());
}

}  // namespace
}  // namespace rurifs
