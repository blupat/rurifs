#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/media_probe.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/ready_waiter.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/format/disc_formatter.hpp"
#include "rurifs/format/format_progress.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/directory_tree_builder.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/track_space.hpp"
#include "rurifs/udf/tree_build_pipeline.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/failing_reads.hpp"

namespace rurifs {
namespace {

using fixture::BdrVolume;
using fixture::child_of;
using fixture::created_entry;
using fixture::created_record;
using fixture::creating_in;
using fixture::directory_rewrite;
using fixture::fixed_times;
using fixture::kBdrRootBlock;
using fixture::kDiscBlocks;
using fixture::kProfileBdR;
using fixture::metadata_block;
using fixture::Mounted;
using fixture::NullClock;
using fixture::nwa_of;
using fixture::read_blocks;
using fixture::record_of;
using fixture::Recording;
using fixture::RecordingDevice;

constexpr Lba kLvidLba = 64;
constexpr Lba kRootEntryLba = 25665;
constexpr std::uint64_t kDirId = 200;
constexpr std::uint64_t kFileId = 201;
constexpr std::uint64_t kInnerId = 202;
const SenseData kMediumFailure{kSenseKeyMediumError, 0x0C, 0x00};
// 論理フォーマットの後のトラックの数。commit() が追記の前に全トラックを読み直すときに出す
// READ TRACK INFORMATION の数でもある。
constexpr std::uint32_t kFormattedTracks = 4;

// dir・file・inner を `commit()` で作った BD-R。
struct Standard {
  Standard() : recording(volume) {
    if (!volume.is_formatted() || !recording.committer.has_value()) {
      return;
    }
    const Result<std::vector<LogicalBlockAddress>> dir =
        recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));
    const std::vector<LogicalBlockAddress>* dir_icb = dir.value_or_null();
    if (dir_icb == nullptr) {
      return;
    }
    dir_location = dir_icb->front();
    const Result<std::vector<LogicalBlockAddress>> file = recording.commit(
        creating_in(metadata_block(kBdrRootBlock), {record_of("dir", dir_location, kDirId, true)},
                    "file", kFileId, false));
    const std::vector<LogicalBlockAddress>* file_icb = file.value_or_null();
    if (file_icb == nullptr) {
      return;
    }
    file_location = file_icb->front();
    const Result<std::vector<LogicalBlockAddress>> inner =
        recording.commit(creating_in(dir_location, {}, "inner", kInnerId, false));
    const std::vector<LogicalBlockAddress>* inner_icb = inner.value_or_null();
    if (inner_icb == nullptr) {
      return;
    }
    inner_location = inner_icb->front();
    is_ready = true;
  }

  [[nodiscard]] std::vector<DirectoryRecord> root_entries() const {
    return {record_of("dir", dir_location, kDirId, true),
            record_of("file", file_location, kFileId, false)};
  }

  BdrVolume volume;
  Recording recording;
  LogicalBlockAddress dir_location;
  LogicalBlockAddress file_location;
  LogicalBlockAddress inner_location;
  bool is_ready = false;
};

Lba ecc_block_of(Lba lba) { return lba - (lba % kLogicalBlocksPerEccBlock); }

std::uint32_t le32_at(const std::vector<std::byte>& data, std::size_t offset) {
  return std::to_integer<std::uint32_t>(data[offset]) |
         (std::to_integer<std::uint32_t>(data[offset + 1]) << 8U) |
         (std::to_integer<std::uint32_t>(data[offset + 2]) << 16U) |
         (std::to_integer<std::uint32_t>(data[offset + 3]) << 24U);
}

// `from` 番目以降の書き込みのうち、`nwa` 以降への追記の最後の位置。
Lba last_append_from(const std::vector<Lba>& writes, std::size_t from, Lba nwa) {
  Lba last = 0;
  for (std::size_t index = from; index < writes.size(); ++index) {
    if (writes[index] >= nwa) {
      last = std::max(last, writes[index]);
    }
  }
  return last;
}

// 記録済みの位置への WRITE(12)（上書き）の ECC ブロックの先頭。
std::set<Lba> overwritten_ecc_blocks(const std::vector<Lba>& writes, std::size_t from, Lba nwa2) {
  std::set<Lba> blocks;
  for (std::size_t index = from; index < writes.size(); ++index) {
    if (writes[index] < nwa2) {
      blocks.insert(writes[index] - (writes[index] % kLogicalBlocksPerEccBlock));
    }
  }
  return blocks;
}

// TU-83-192
TEST(MetadataCommitterWriteOnceTest, CreatesADirectoryAndExtendsTheMetadataFile) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba last_before = recording.mounted->metadata_last;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_NE(child_of(*after->tree.root(), "dir"), nullptr);
  EXPECT_GT(after->metadata_last, last_before);
}

// TU-83-193
TEST(MetadataCommitterWriteOnceTest, OverwritesOnlyTheLogicalVolumeAndTheFileEntries) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba nwa = nwa_of(volume, 2);
  const std::size_t mark = volume.device().writes.size();
  const PartitionEntry& physical = recording.mounted->layout.partitions.front();
  const std::uint32_t metadata_file_block =
      recording.mounted->layout.partitions.back()
          .metadata_payload->metadata_file_icb.logical_block_number;
  const std::uint32_t mirror_block =
      recording.mounted->layout.partitions.back()
          .metadata_payload->metadata_mirror_file_icb.logical_block_number;
  const Lba start = physical.starting_location;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::set<Lba> expected{ecc_block_of(kLvidLba), ecc_block_of(start + metadata_file_block),
                               ecc_block_of(start + mirror_block), ecc_block_of(kRootEntryLba)};
  EXPECT_EQ(overwritten_ecc_blocks(volume.device().writes, mark, nwa), expected);
}

// TU-83-194
TEST(MetadataCommitterWriteOnceTest, ClosesTheLogicalVolumeWithoutChangingTheFreeSpaceTable) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Result<void> closed = recording.close();
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  const std::optional<Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const std::vector<std::byte> block = read_blocks(volume, kLvidLba, 1);
  ASSERT_FALSE(block.empty());
  constexpr std::size_t kIntegrityTypeOffset = 28;
  constexpr std::size_t kTablesOffset = 80;
  EXPECT_EQ(le32_at(block, kIntegrityTypeOffset), 1U);
  EXPECT_EQ(le32_at(block, kTablesOffset), 0xFFFFFFFFU);
  EXPECT_EQ(le32_at(block, kTablesOffset + 4), 0xFFFFFFFFU);
  const std::size_t partitions = le32_at(block, 72);
  EXPECT_EQ(le32_at(block, kTablesOffset + (partitions * 4) + 4),
            after->free_space.metadata.block_count());
}

// TU-83-195
TEST(MetadataCommitterWriteOnceTest, AppendsBeforeOverwritingInTheSameTrack) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba nwa = nwa_of(volume, 2);
  const std::size_t mark = volume.device().writes.size();
  constexpr Lba kTrack2Start = 25600;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<Lba>& writes = volume.device().writes;
  std::size_t last_append = 0;
  std::size_t first_overwrite = writes.size();
  for (std::size_t index = mark; index < writes.size(); ++index) {
    if (writes[index] >= nwa) {
      last_append = index;
    } else if (writes[index] >= kTrack2Start && first_overwrite == writes.size()) {
      first_overwrite = index;
    }
  }
  EXPECT_GT(last_append, 0U);
  EXPECT_LT(last_append, first_overwrite);
}

// TU-83-196
TEST(MetadataCommitterWriteOnceTest, OverwritesOneEccBlockToRenameAChild) {
  // Given
  Standard standard;
  ASSERT_TRUE(standard.is_ready);
  const Lba nwa = nwa_of(standard.volume, 2);
  const std::size_t mark = standard.volume.device().writes.size();
  CommitRequest request;
  request.directories.push_back(
      directory_rewrite(standard.dir_location, metadata_block(kBdrRootBlock),
                        {record_of("renamed", standard.inner_location, kInnerId, false)}));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = standard.recording.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<Lba>& writes = standard.volume.device().writes;
  EXPECT_EQ(writes.size() - mark, 1U);
  EXPECT_TRUE(std::ranges::all_of(writes.begin() + static_cast<std::ptrdiff_t>(mark), writes.end(),
                                  [nwa](Lba lba) { return lba < nwa; }));
}

// TU-83-197
TEST(MetadataCommitterWriteOnceTest, RemovesAChildWithoutLeavingADeletedIdentifier) {
  // Given
  Standard standard;
  ASSERT_TRUE(standard.is_ready);
  CommitRequest request;
  request.directories.push_back(
      directory_rewrite(standard.dir_location, metadata_block(kBdrRootBlock), {}));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = standard.recording.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<Mounted> after = standard.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const DirEntry* dir = child_of(*after->tree.root(), "dir");
  ASSERT_NE(dir, nullptr);
  EXPECT_TRUE(after->tree.node(dir->ino)->children().empty());
  constexpr std::uint64_t kParentIdentifierOnlyBytes = 40;
  EXPECT_EQ(after->tree.node(dir->ino)->covered_length(), kParentIdentifierOnlyBytes);
}

// TU-83-198
TEST(MetadataCommitterWriteOnceTest, AppendsEachCommitAfterThePreviousOne) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba first_nwa = nwa_of(volume, 2);
  const std::size_t first_mark = volume.device().writes.size();
  const Result<std::vector<LogicalBlockAddress>> first =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "a", kDirId, true));
  ASSERT_EQ(first.error_if_failed(), nullptr);
  const Lba first_last = last_append_from(volume.device().writes, first_mark, first_nwa);
  const Lba second_nwa = nwa_of(volume, 2);
  const std::size_t second_mark = volume.device().writes.size();

  // When
  const Result<std::vector<LogicalBlockAddress>> second = recording.commit(creating_in(
      metadata_block(kBdrRootBlock), {record_of("a", first.value_or_null()->front(), kDirId, true)},
      "b", kDirId + 1, true));

  // Then
  ASSERT_EQ(second.error_if_failed(), nullptr);
  Lba second_first = 0xFFFFFFFF;
  for (std::size_t index = second_mark; index < volume.device().writes.size(); ++index) {
    if (volume.device().writes[index] >= second_nwa) {
      second_first = std::min(second_first, volume.device().writes[index]);
    }
  }
  EXPECT_GT(second_first, first_last);
}

// TU-83-199
TEST(MetadataCommitterWriteOnceTest, AppendsAtTheDriveNextWritableAddressAfterOverwriting) {
  // Given
  Standard standard;
  ASSERT_TRUE(standard.is_ready);
  const Lba nwa = nwa_of(standard.volume, 2);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = standard.recording.commit(creating_in(
      metadata_block(kBdrRootBlock), standard.root_entries(), "extra", kDirId + 10, true));

  // Then
  const std::vector<LogicalBlockAddress>* locations = committed.value_or_null();
  ASSERT_NE(locations, nullptr);
  const std::optional<Mounted> after = standard.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_GE(after->free_space.metadata.lba_of(locations->front().logical_block_number).value_or(0),
            nwa);
  EXPECT_NE(child_of(*after->tree.root(), "extra"), nullptr);
}

// TU-83-200
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheFirstAppendCannotBeWritten) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = nwa_of(volume, 2),
                                                         .skip_count = 0,
                                                         .fire_count = 2,
                                                         .sense = kMediumFailure});

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-83-201
TEST(MetadataCommitterWriteOnceTest, RecordsAgainAfterAFailedAppend) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = nwa_of(volume, 2),
                                                         .skip_count = 0,
                                                         .fire_count = 2,
                                                         .sense = kMediumFailure});
  const CommitRequest request = creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true);
  const Result<std::vector<LogicalBlockAddress>> failed = recording.commit(request);
  ASSERT_NE(failed.error_if_failed(), nullptr);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_NE(child_of(*after->tree.root(), "dir"), nullptr);
}

// TU-83-202
TEST(MetadataCommitterWriteOnceTest, StopsRecordingWhenAnEntryCannotBeOverwritten) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  constexpr Lba kRootEccLba = 25664;
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = kRootEccLba,
                                                         .skip_count = 0,
                                                         .fire_count = 2,
                                                         .sense = kMediumFailure});
  const CommitRequest request = creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true);

  // When
  const Result<std::vector<LogicalBlockAddress>> first = recording.commit(request);
  const Result<std::vector<LogicalBlockAddress>> second = recording.commit(request);

  // Then
  ASSERT_NE(first.error_if_failed(), nullptr);
  EXPECT_EQ(first.error_if_failed()->code, ErrorCode::kDeviceIo);
  ASSERT_NE(second.error_if_failed(), nullptr);
  EXPECT_EQ(second.error_if_failed()->code, ErrorCode::kReadOnly);
}

// TU-83-203
TEST(MetadataCommitterWriteOnceTest, KeepsOneMetadataExtentWhenAppendingRightAfterIt) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->extents, 1U);
}

// TU-83-204
TEST(MetadataCommitterWriteOnceTest, DoesNotRewriteTheBlocksOfAnEarlierCommit) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Result<std::vector<LogicalBlockAddress>> first =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));
  ASSERT_EQ(first.error_if_failed(), nullptr);
  const std::optional<Mounted> middle = volume.mount();
  ASSERT_TRUE(middle.has_value());
  const Lba dir_lba =
      middle->free_space.metadata.lba_of(first.value_or_null()->front().logical_block_number)
          .value_or(0);
  const Lba dir_ecc = dir_lba - (dir_lba % kLogicalBlocksPerEccBlock);
  const std::vector<std::byte> before = read_blocks(volume, dir_ecc, kLogicalBlocksPerEccBlock);
  ASSERT_FALSE(before.empty());
  const std::size_t mark = volume.device().writes.size();

  // When
  const Result<std::vector<LogicalBlockAddress>> second = recording.commit(creating_in(
      metadata_block(kBdrRootBlock),
      {record_of("dir", first.value_or_null()->front(), kDirId, true)}, "file", kFileId, false));

  // Then
  ASSERT_EQ(second.error_if_failed(), nullptr);
  const std::vector<Lba>& writes = volume.device().writes;
  EXPECT_EQ(std::count(writes.begin() + static_cast<std::ptrdiff_t>(mark), writes.end(), dir_ecc),
            0);
  EXPECT_EQ(before, read_blocks(volume, dir_ecc, kLogicalBlocksPerEccBlock));
}

// TU-83-205
TEST(MetadataCommitterWriteOnceTest, ReportsTheTrackSpaceFreeBlocks) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("track-space");
  Result<TrackSpace> tracks = TrackSpace::load(session, recording.mounted->metadata_last);
  ASSERT_NE(tracks.value_or_null(), nullptr);

  // When
  const std::uint64_t reported = recording.committer->free_blocks();

  // Then
  EXPECT_EQ(reported, tracks.value_or_null()->free_blocks());
}

// TU-83-207
TEST(MetadataCommitterWriteOnceTest, ReducesTheFreeBlocksByWhatWasAppended) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const std::uint64_t before = recording.committer->free_blocks();
  const Lba nwa_before = nwa_of(volume, 2);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Lba advanced = nwa_of(volume, 2) - nwa_before;
  EXPECT_EQ(before - recording.committer->free_blocks(), advanced);
}

// TU-83-208
TEST(MetadataCommitterWriteOnceTest, DoesNotReturnReleasedBlocksToTheFreeSpace) {
  // Given
  Standard standard;
  ASSERT_TRUE(standard.is_ready);
  CommitRequest request;
  request.directories.push_back(
      directory_rewrite(metadata_block(kBdrRootBlock), metadata_block(kBdrRootBlock),
                        {record_of("dir", standard.dir_location, kDirId, true)}));
  request.removed.push_back(
      RemovedEntry{.icb = standard.file_location, .is_directory = false, .released = {}});

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = standard.recording.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(standard.recording.committer->free_space().metadata.free_blocks(), 0U);
}

// TU-83-209
TEST(MetadataCommitterWriteOnceTest, FindsTheTargetsOfAVolumeWithoutAMetadataBitmap) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const std::optional<Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());

  // When
  const std::optional<CommitTargets> targets = write_once_targets_of(mounted->layout, 0);

  // Then
  ASSERT_TRUE(targets.has_value());
  EXPECT_EQ(targets->metadata_bitmap_file_block, 0U);
}

// TU-83-210
TEST(MetadataCommitterWriteOnceTest, RejectsAVolumeWithoutAnIntegrityDescriptor) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  std::optional<Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  mounted->layout.integrity.reset();

  // When
  const std::optional<CommitTargets> targets = write_once_targets_of(mounted->layout, 0);

  // Then
  EXPECT_FALSE(targets.has_value());
}

// TU-83-211
TEST(MetadataCommitterWriteOnceTest, RejectsAVolumeWithoutAMetadataBitmapInTheBitmapBasedTargets) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const std::optional<Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());

  // When
  const std::optional<CommitTargets> targets = commit_targets_of(mounted->layout, 0);

  // Then
  EXPECT_FALSE(targets.has_value());
}

InjectionRule failing(std::uint8_t opcode, std::optional<Lba> lba, std::uint32_t skip,
                      std::uint32_t fire) {
  return InjectionRule{.opcode = opcode,
                       .lba = lba,
                       .skip_count = skip,
                       .fire_count = fire,
                       .sense = kMediumFailure};
}

constexpr Lba kMetadataFileEntryLba = 25600;

CommitRequest creating_dir() {
  return creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true);
}

// 論理フォーマットの後の Track 2 の開始位置（Track 1 の終わり）。
constexpr Lba kSecondTrackStart = 25600;

// Track 1 を NWA からトラックの終わりまでゼロで記録して使い切る。
bool fill_first_track(BdrVolume& volume) {
  const Lba start = nwa_of(volume, 1);
  DeviceSession session = volume.lock().begin_session("fill-first-track");
  const std::uint32_t chunk = session.max_transfer_blocks();
  const std::vector<std::byte> zeros(std::size_t{chunk} * kLogicalBlockSize);
  for (Lba lba = start; lba < kSecondTrackStart; lba += chunk) {
    const auto count = static_cast<std::uint32_t>(std::min<Lba>(chunk, kSecondTrackStart - lba));
    const Result<void> written =
        session.write12(lba, std::span{zeros}.first(std::size_t{count} * kLogicalBlockSize));
    if (written.error_if_failed() != nullptr) {
      return false;
    }
  }
  const Result<void> synchronized = session.synchronize_cache();
  return synchronized.error_if_failed() == nullptr;
}

// Track 2 を NWA で分割し、記録済みの前側を閉じる。
bool close_second_track(BdrVolume& volume) {
  const Lba nwa = nwa_of(volume, 2);
  DeviceSession session = volume.lock().begin_session("close-second-track");
  const Result<void> reserved = session.reserve_track(nwa);
  return reserved.error_if_failed() == nullptr;
}

// TU-83-212
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheDirectoryEntryCannotBeRead) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  fixture::fail_reads_of(volume.device().inner, kRootEntryLba, 4);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-83-213
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheVolumeCannotBeMarkedOpen) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(failing(kOpcodeWrite12, kLvidLba, 0, 2));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-83-214
TEST(MetadataCommitterWriteOnceTest, StopsRecordingWhenTheMetadataFileEntryCannotBeOverwritten) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(failing(kOpcodeWrite12, kMetadataFileEntryLba, 0, 2));

  // When
  const Result<std::vector<LogicalBlockAddress>> first = recording.commit(creating_dir());
  const Result<std::vector<LogicalBlockAddress>> second = recording.commit(creating_dir());

  // Then
  ASSERT_NE(first.error_if_failed(), nullptr);
  EXPECT_EQ(first.error_if_failed()->code, ErrorCode::kDeviceIo);
  ASSERT_NE(second.error_if_failed(), nullptr);
  EXPECT_EQ(second.error_if_failed()->code, ErrorCode::kReadOnly);
}

// TU-83-215
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheMetadataFileEntryCannotBeRead) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(failing(kOpcodeRead10, kMetadataFileEntryLba, 0, 4));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kDeviceIo);
}

std::optional<std::size_t> warnings_after_failed_close(LogLevel level) {
  BdrVolume volume;
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  volume.logger().add_sink(std::move(sink));
  volume.logger().set_level(level);
  Recording recording(volume);
  if (!volume.is_formatted() || !recording.committer.has_value()) {
    return std::nullopt;
  }
  volume.device().inner.add_injection_rule(failing(kOpcodeWrite12, kLvidLba, 1, 2));
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());
  if (committed.error_if_failed() != nullptr) {
    return std::nullopt;
  }
  return records.records().size();
}

// TU-83-217
TEST(MetadataCommitterWriteOnceTest, StaysQuietAboutAFailedCloseBelowTheWarningLevel) {
  // When
  const std::optional<std::size_t> logged = warnings_after_failed_close(LogLevel::kError);

  // Then
  ASSERT_TRUE(logged.has_value());
  EXPECT_EQ(*logged, 0U);
}

// TU-83-218
TEST(MetadataCommitterWriteOnceTest, RecordsAgainAfterTheNextWritableAddressCouldNotBeRead) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(failing(kOpcodeReadDiscInformation, std::nullopt, 1, 1));
  const Result<std::vector<LogicalBlockAddress>> first = recording.commit(creating_dir());
  ASSERT_EQ(first.error_if_failed(), nullptr);

  // When
  const Result<std::vector<LogicalBlockAddress>> second = recording.commit(creating_in(
      metadata_block(kBdrRootBlock),
      {record_of("dir", first.value_or_null()->front(), kDirId, true)}, "other", kDirId + 1, true));

  // Then
  ASSERT_EQ(second.error_if_failed(), nullptr);
  const std::optional<Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_NE(child_of(*after->tree.root(), "other"), nullptr);
}

// TU-83-219
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheNextWritableAddressStillCannotBeRead) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(
      failing(kOpcodeReadDiscInformation, std::nullopt, 1, 100));
  const Result<std::vector<LogicalBlockAddress>> first = recording.commit(creating_dir());
  ASSERT_EQ(first.error_if_failed(), nullptr);

  // When
  const Result<std::vector<LogicalBlockAddress>> second = recording.commit(creating_dir());

  // Then
  ASSERT_NE(second.error_if_failed(), nullptr);
  EXPECT_EQ(second.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-83-220
TEST(MetadataCommitterWriteOnceTest, AllocatesASecondRunWhenOneEccBlockIsNotEnough) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  CommitRequest request;
  std::vector<DirectoryRecord> entries;
  for (std::uint32_t index = 0; index < 40; ++index) {
    DirectoryRecord record = record_of("f" + std::to_string(index), {}, kFileId + index, false);
    record.created = index;
    entries.push_back(std::move(record));
    request.created.push_back(created_entry(kFileId + index, false));
  }
  request.directories.push_back(directory_rewrite(
      metadata_block(kBdrRootBlock), metadata_block(kBdrRootBlock), std::move(entries)));
  request.next_unique_id = kFileId + 40;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 40U);
}

// TU-83-221
TEST(MetadataCommitterWriteOnceTest, FailsWhenNoTrackIsLeftToHoldTheMetadata) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Lba last_track_start = 0;
  {
    DeviceSession session = volume.lock().begin_session("tracks");
    const Result<TrackInformation> info = session.read_track_information(4);
    const TrackInformation* track = info.value_or_null();
    ASSERT_NE(track, nullptr);
    last_track_start = track->track_start;
  }
  Recording recording(volume, last_track_start);
  ASSERT_TRUE(recording.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kNoSpace);
}

// TU-83-222
TEST(MetadataCommitterWriteOnceTest, KeepsRecordingAfterTheFileEntryOfTheMetadataFileIsFull) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  constexpr std::uint32_t kCommits = 300;
  std::vector<DirectoryRecord> existing;

  // When
  for (std::uint32_t index = 0; index < kCommits; ++index) {
    const std::string name = "f" + std::to_string(index);
    const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(
        creating_in(metadata_block(kBdrRootBlock), existing, name, kFileId + index, false));
    ASSERT_EQ(committed.error_if_failed(), nullptr) << "commit " << index;
    existing.push_back(record_of(name, committed.value_or_null()->front(), kFileId + index, false));
  }

  // Then
  const std::optional<Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), kCommits);
}

constexpr std::uint16_t kDataTrack = 3;
constexpr std::uint16_t kMetadataTrack = 2;

Lba lba_of_run(const MetadataCommitter& committer, const DataRun& run) {
  return committer.free_space().physical.lba_of(run.first_block).value_or(0);
}

std::uint32_t ecc_blocks_of(const std::vector<DataRun>& runs) {
  std::uint32_t total = 0;
  for (const DataRun& run : runs) {
    total += run.ecc_blocks;
  }
  return total;
}

std::vector<std::byte> patterned(std::size_t bytes, std::uint8_t seed) {
  std::vector<std::byte> data(bytes);
  for (std::size_t index = 0; index < bytes; ++index) {
    data[index] = static_cast<std::byte>((index + seed) & 0xFFU);
  }
  return data;
}

// TU-83-223
TEST(MetadataCommitterWriteOnceTest, ReportsThatItIsWriteOnce) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  // When
  const bool is_write_once = recording.committer->is_write_once();

  // Then
  EXPECT_TRUE(is_write_once);
}

// TU-83-224
TEST(MetadataCommitterWriteOnceTest, AllocatesFileDataAtTheDataTrackNwa) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba nwa = nwa_of(volume, kDataTrack);
  const std::size_t mark = volume.device().opcodes.size();

  // When
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 2);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun>& runs = *allocated.value_or_null();
  EXPECT_EQ(ecc_blocks_of(runs), 2U);
  EXPECT_EQ(lba_of_run(*recording.committer, runs.front()), nwa);
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  EXPECT_EQ(std::count(opcodes.begin() + static_cast<std::ptrdiff_t>(mark), opcodes.end(),
                       kOpcodeReadTrackInformation),
            static_cast<std::ptrdiff_t>(opcodes.size() - mark));
}

// TU-83-225
TEST(MetadataCommitterWriteOnceTest, ContinuesAfterThePreviousAllocation) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> first = recording.committer->allocate_data(session, 1);
  ASSERT_NE(first.value_or_null(), nullptr);
  const DataRun& last = first.value_or_null()->back();

  // When
  const Result<std::vector<DataRun>> second = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(second.value_or_null(), nullptr);
  EXPECT_EQ(lba_of_run(*recording.committer, second.value_or_null()->front()),
            lba_of_run(*recording.committer, last) +
                (std::uint64_t{last.ecc_blocks} * kLogicalBlocksPerEccBlock));
}

// TU-83-226
TEST(MetadataCommitterWriteOnceTest, ReducesTheFreeBlocksByTheAllocation) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const std::uint64_t before = recording.committer->free_blocks();

  // When
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 2);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  EXPECT_EQ(recording.committer->free_blocks(),
            before - (std::uint64_t{2} * kLogicalBlocksPerEccBlock));
}

// TU-83-227
TEST(MetadataCommitterWriteOnceTest, WritesFileDataToTheAllocationAndReadsItBack) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const std::vector<std::byte> image = patterned(std::size_t{2} * kEccBlockSize, 7);
  std::vector<DataRun> runs;
  Result<void> written;
  {
    DeviceSession session = volume.lock().begin_session("data");
    const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 2);
    ASSERT_NE(allocated.value_or_null(), nullptr);
    runs = *allocated.value_or_null();
    written = recording.committer->write_data(session, runs, image);
  }
  const Lba lba = lba_of_run(*recording.committer, runs.front());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(CommitRequest{});

  // Then
  ASSERT_EQ(written.error_if_failed(), nullptr);
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(read_blocks(volume, lba, 2 * kLogicalBlocksPerEccBlock), image);
}

// TU-83-228
TEST(MetadataCommitterWriteOnceTest, TakesTheBackOfTheMetadataTrackWhenTheDataTrackRunsOut) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<TrackInformation> data = session.read_track_information(kDataTrack);
  const Result<TrackInformation> metadata = session.read_track_information(kMetadataTrack);
  ASSERT_NE(data.value_or_null(), nullptr);
  ASSERT_NE(metadata.value_or_null(), nullptr);
  const std::uint64_t data_free = data.value_or_null()->free_blocks / kLogicalBlocksPerEccBlock;
  const std::uint64_t metadata_free =
      metadata.value_or_null()->free_blocks / kLogicalBlocksPerEccBlock;
  const auto wanted = static_cast<std::uint32_t>(data_free + (metadata_free / 2));
  const Lba data_nwa = data.value_or_null()->next_writable_address;
  const Lba metadata_nwa = metadata.value_or_null()->next_writable_address;
  const Lba back_start =
      metadata_nwa + ((metadata_free - (metadata_free / 2)) * kLogicalBlocksPerEccBlock);

  // When
  const Result<std::vector<DataRun>> allocated =
      recording.committer->allocate_data(session, wanted);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun>& runs = *allocated.value_or_null();
  EXPECT_EQ(ecc_blocks_of(runs), wanted);
  ASSERT_EQ(runs.size(), 2U);
  EXPECT_EQ(lba_of_run(*recording.committer, runs[0]), data_nwa);
  EXPECT_EQ(runs[0].ecc_blocks, data_free);
  EXPECT_EQ(lba_of_run(*recording.committer, runs[1]), back_start);
  const Result<TrackInformation> after = session.read_track_information(kMetadataTrack);
  ASSERT_NE(after.value_or_null(), nullptr);
  EXPECT_EQ(after.value_or_null()->next_writable_address, metadata_nwa);
}

// TU-83-229
TEST(MetadataCommitterWriteOnceTest, RefusesMoreThanTheFreeSpace) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const std::uint64_t before = recording.committer->free_blocks();
  DeviceSession session = volume.lock().begin_session("allocate");

  // When
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(
      session, static_cast<std::uint32_t>((before / kLogicalBlocksPerEccBlock) + 1));

  // Then
  ASSERT_NE(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(allocated.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(recording.committer->free_blocks(), before);
}

// TU-83-230
TEST(MetadataCommitterWriteOnceTest, ReadsTheNwaAgainAfterDiscardingAnUnwrittenAllocation) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> first = recording.committer->allocate_data(session, 1);
  ASSERT_NE(first.value_or_null(), nullptr);
  const std::uint64_t physical_before = recording.committer->free_space().physical.free_blocks();

  // When
  const std::size_t mark = volume.device().opcodes.size();
  recording.committer->discard_data(*first.value_or_null());
  const Result<std::vector<DataRun>> second = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(second.value_or_null(), nullptr);
  EXPECT_EQ(recording.committer->free_space().physical.free_blocks(), physical_before);
  EXPECT_EQ(lba_of_run(*recording.committer, second.value_or_null()->front()),
            lba_of_run(*recording.committer, first.value_or_null()->front()));
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  EXPECT_NE(std::find(opcodes.begin() + static_cast<std::ptrdiff_t>(mark), opcodes.end(),
                      kOpcodeReadDiscInformation),
            opcodes.end());
}

// TU-83-231
TEST(MetadataCommitterWriteOnceTest, ReadsTheNwaAgainAfterAFailedWrite) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba nwa = nwa_of(volume, kDataTrack);
  const std::vector<std::byte> image = patterned(std::size_t{2} * kEccBlockSize, 3);
  DeviceSession session = volume.lock().begin_session("data");
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 2);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = nwa,
                                                         .skip_count = 0,
                                                         .fire_count = 4,
                                                         .sense = kMediumFailure});
  const Result<void> written =
      recording.committer->write_data(session, *allocated.value_or_null(), image);
  ASSERT_NE(written.error_if_failed(), nullptr);

  // When
  const Result<std::vector<DataRun>> again = recording.committer->allocate_data(session, 2);

  // Then
  ASSERT_NE(again.value_or_null(), nullptr);
  EXPECT_EQ(lba_of_run(*recording.committer, again.value_or_null()->front()), nwa);
}

// TU-83-232
TEST(MetadataCommitterWriteOnceTest, RefusesAnAllocationWithoutADeviceSession) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  // When
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(1);

  // Then
  ASSERT_NE(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(allocated.error_if_failed()->code, ErrorCode::kNotSupported);
}

// TU-83-233
TEST(MetadataCommitterWriteOnceTest, RefusesAnAllocationAfterRecordingStopped) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  constexpr Lba kRootEccLba = 25664;
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = kRootEccLba,
                                                         .skip_count = 0,
                                                         .fire_count = 2,
                                                         .sense = kMediumFailure});
  const Result<std::vector<LogicalBlockAddress>> failed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));
  ASSERT_NE(failed.error_if_failed(), nullptr);
  const std::size_t commands = volume.device().commands;
  DeviceSession session = volume.lock().begin_session("allocate");

  // When
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(allocated.error_if_failed()->code, ErrorCode::kReadOnly);
  EXPECT_EQ(volume.device().commands, commands);
}

// TU-83-236
TEST(MetadataCommitterWriteOnceTest, ReadsTheNwaBeforeAllocatingAfterARewrite) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba nwa = nwa_of(volume, kDataTrack);
  const std::vector<std::byte> image = patterned(kEccBlockSize, 5);
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = nwa,
                                                         .skip_count = 0,
                                                         .fire_count = 1,
                                                         .sense = kMediumFailure});
  Result<void> written;
  {
    DeviceSession session = volume.lock().begin_session("data");
    const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);
    ASSERT_NE(allocated.value_or_null(), nullptr);
    written = recording.committer->write_data(session, *allocated.value_or_null(), image);
  }
  ASSERT_EQ(written.error_if_failed(), nullptr);
  const Lba drive_nwa = nwa_of(volume, kDataTrack);

  // When
  DeviceSession session = volume.lock().begin_session("allocate");
  const std::size_t mark = volume.device().opcodes.size();
  const Result<std::vector<DataRun>> again = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(again.value_or_null(), nullptr);
  EXPECT_EQ(lba_of_run(*recording.committer, again.value_or_null()->front()), drive_nwa);
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  EXPECT_NE(std::find(opcodes.begin() + static_cast<std::ptrdiff_t>(mark), opcodes.end(),
                      kOpcodeReadDiscInformation),
            opcodes.end());
}

// TU-83-237
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheNwaCannotBeReadBeforeAllocating) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba nwa = nwa_of(volume, kDataTrack);
  const std::vector<std::byte> image = patterned(kEccBlockSize, 9);
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = nwa,
                                                         .skip_count = 0,
                                                         .fire_count = 1,
                                                         .sense = kMediumFailure});
  {
    DeviceSession session = volume.lock().begin_session("data");
    const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);
    ASSERT_NE(allocated.value_or_null(), nullptr);
    const Result<void> written =
        recording.committer->write_data(session, *allocated.value_or_null(), image);
    ASSERT_EQ(written.error_if_failed(), nullptr);
  }
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeReadTrackInformation,
                                                         .lba = std::nullopt,
                                                         .skip_count = 0,
                                                         .fire_count = 1,
                                                         .sense = kMediumFailure});
  DeviceSession session = volume.lock().begin_session("allocate");

  // When
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(allocated.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-83-238
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheDataTrackCannotBeSplit) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<TrackInformation> data = session.read_track_information(kDataTrack);
  ASSERT_NE(data.value_or_null(), nullptr);
  const auto wanted = static_cast<std::uint32_t>(
      (data.value_or_null()->free_blocks / kLogicalBlocksPerEccBlock) + 1);
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeReserveTrack,
                                                         .lba = std::nullopt,
                                                         .skip_count = 0,
                                                         .fire_count = 1,
                                                         .sense = kMediumFailure});

  // When
  const Result<std::vector<DataRun>> allocated =
      recording.committer->allocate_data(session, wanted);

  // Then
  ASSERT_NE(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(allocated.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-83-327
TEST(MetadataCommitterWriteOnceTest, SynchronizesTheCacheBeforeSplittingTheDataTrack) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<TrackInformation> data = session.read_track_information(kDataTrack);
  ASSERT_NE(data.value_or_null(), nullptr);
  const auto wanted = static_cast<std::uint32_t>(
      (data.value_or_null()->free_blocks / kLogicalBlocksPerEccBlock) + 1);
  volume.device().inner.add_injection_rule(failing(kOpcodeSynchronizeCache, std::nullopt, 0, 100));
  const std::size_t mark = volume.device().opcodes.size();

  // When
  const Result<std::vector<DataRun>> allocated =
      recording.committer->allocate_data(session, wanted);

  // Then
  ASSERT_NE(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(allocated.error_if_failed()->code, ErrorCode::kDeviceIo);
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  EXPECT_EQ(std::find(opcodes.begin() + static_cast<std::ptrdiff_t>(mark), opcodes.end(),
                      kOpcodeReserveTrack),
            opcodes.end());
}

// TU-83-328
TEST(MetadataCommitterWriteOnceTest, AllocatesWithinTheDataTrackWithoutSynchronizing) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("allocate");
  volume.device().inner.add_injection_rule(failing(kOpcodeSynchronizeCache, std::nullopt, 0, 100));

  // When
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);

  // Then
  EXPECT_NE(allocated.value_or_null(), nullptr);
}

// TU-83-329
TEST(MetadataCommitterWriteOnceTest, SynchronizesTheCacheBeforeReadingTheNwaAgain) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> first = recording.committer->allocate_data(session, 1);
  ASSERT_NE(first.value_or_null(), nullptr);
  recording.committer->discard_data(*first.value_or_null());
  volume.device().inner.add_injection_rule(failing(kOpcodeSynchronizeCache, std::nullopt, 0, 100));
  const std::size_t mark = volume.device().opcodes.size();

  // When
  const Result<std::vector<DataRun>> second = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(second.error_if_failed(), nullptr);
  EXPECT_EQ(second.error_if_failed()->code, ErrorCode::kDeviceIo);
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  EXPECT_EQ(std::find(opcodes.begin() + static_cast<std::ptrdiff_t>(mark), opcodes.end(),
                      kOpcodeReadTrackInformation),
            opcodes.end());
}

// TU-83-330
TEST(MetadataCommitterWriteOnceTest, SynchronizesTheCacheBeforeReadingTheNwaInACommit) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  {
    DeviceSession session = volume.lock().begin_session("allocate");
    const Result<std::vector<DataRun>> first = recording.committer->allocate_data(session, 1);
    ASSERT_NE(first.value_or_null(), nullptr);
    recording.committer->discard_data(*first.value_or_null());
  }
  volume.device().inner.add_injection_rule(failing(kOpcodeSynchronizeCache, std::nullopt, 0, 100));
  const std::size_t mark = volume.device().opcodes.size();

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kDeviceIo);
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  EXPECT_EQ(std::find(opcodes.begin() + static_cast<std::ptrdiff_t>(mark), opcodes.end(),
                      kOpcodeReadTrackInformation),
            opcodes.end());
}

// TU-83-331
TEST(MetadataCommitterWriteOnceTest, AllocatesFromTheNwaThatTheDriveMoved) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink* captured = sink.get();
  volume.logger().add_sink(std::move(sink));
  const Lba nwa = nwa_of(volume, kDataTrack);
  {
    DeviceSession session = volume.lock().begin_session("drive");
    const std::vector<std::byte> block(kEccBlockSize);
    const Result<void> written = session.write12(nwa, block);
    ASSERT_EQ(written.error_if_failed(), nullptr);
    const Result<void> synchronized = session.synchronize_cache();
    ASSERT_EQ(synchronized.error_if_failed(), nullptr);
  }

  // When
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  EXPECT_EQ(lba_of_run(*recording.committer, allocated.value_or_null()->front()),
            nwa + kLogicalBlocksPerEccBlock);
  EXPECT_EQ(std::ranges::count_if(captured->records(),
                                  [](const std::string& record) {
                                    return record.find("next writable address") !=
                                           std::string::npos;
                                  }),
            1);
}

// TU-83-332
TEST(MetadataCommitterWriteOnceTest, FailsTheCommitWhenTheNwaBeforeAppendingCannotBeRead) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(
      failing(kOpcodeReadTrackInformation, std::nullopt, kFormattedTracks, 1));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// ファイルデータ用トラックを NWA から終わりまで、ドライブへ直接書いて埋める（TrackSpace
// は知らない）
bool fill_data_track(BdrVolume& volume) {
  DeviceSession session = volume.lock().begin_session("fill-data-track");
  const Result<TrackInformation> read = session.read_track_information(kDataTrack);
  const TrackInformation* track = read.value_or_null();
  if (track == nullptr) {
    return false;
  }
  const std::uint32_t chunk = session.max_transfer_blocks();
  const std::vector<std::byte> zeros(std::size_t{chunk} * kLogicalBlockSize);
  const Lba end = track->next_writable_address + track->free_blocks;
  for (Lba lba = track->next_writable_address; lba < end; lba += chunk) {
    const auto count = static_cast<std::uint32_t>(std::min<Lba>(chunk, end - lba));
    const Result<void> written =
        session.write12(lba, std::span{zeros}.first(std::size_t{count} * kLogicalBlockSize));
    if (written.error_if_failed() != nullptr) {
      return false;
    }
  }
  const Result<void> synchronized = session.synchronize_cache();
  return synchronized.error_if_failed() == nullptr;
}

// TU-83-333
TEST(MetadataCommitterWriteOnceTest, SynchronizesBeforeSplittingWhenTheDriveFilledTheDataTrack) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  ASSERT_TRUE(fill_data_track(volume));
  const std::size_t mark = volume.device().opcodes.size();

  // When
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);

  // Then
  static_cast<void>(allocated);
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  const auto first = opcodes.begin() + static_cast<std::ptrdiff_t>(mark);
  const auto queried = std::find(first, opcodes.end(), kOpcodeReadTrackInformation);
  const auto synchronized = std::find(queried, opcodes.end(), kOpcodeSynchronizeCache);
  const auto reserved = std::find(synchronized, opcodes.end(), kOpcodeReserveTrack);
  ASSERT_NE(queried, opcodes.end());
  ASSERT_NE(synchronized, opcodes.end());
  EXPECT_NE(reserved, opcodes.end());
}

// TU-83-334
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheNwaBeforeAllocatingDataCannotBeRead) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(
      failing(kOpcodeReadTrackInformation, std::nullopt, 0, 1));

  // When
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(allocated.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-83-335
TEST(MetadataCommitterWriteOnceTest, AllocatesFromTheMovedNwaWithoutWarningBelowTheWarningLevel) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink* captured = sink.get();
  volume.logger().add_sink(std::move(sink));
  volume.logger().set_level(LogLevel::kError);
  const Lba nwa = nwa_of(volume, kDataTrack);
  {
    DeviceSession session = volume.lock().begin_session("drive");
    const std::vector<std::byte> block(kEccBlockSize);
    const Result<void> written = session.write12(nwa, block);
    ASSERT_EQ(written.error_if_failed(), nullptr);
    const Result<void> synchronized = session.synchronize_cache();
    ASSERT_EQ(synchronized.error_if_failed(), nullptr);
  }

  // When
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  EXPECT_EQ(lba_of_run(*recording.committer, allocated.value_or_null()->front()),
            nwa + kLogicalBlocksPerEccBlock);
  EXPECT_TRUE(captured->records().empty());
}

std::vector<Lba> run_lbas_of(const MetadataCommitter& committer, const std::vector<DataRun>& runs) {
  std::vector<Lba> lbas;
  lbas.reserve(runs.size());
  for (const DataRun& run : runs) {
    lbas.push_back(lba_of_run(committer, run));
  }
  return lbas;
}

std::vector<Lba> vnr_writes_of(BdrVolume& volume) {
  const std::span<const Lba> writes = volume.device().inner.vnr_writes();
  return {writes.begin(), writes.end()};
}

// TU-83-239
TEST(MetadataCommitterWriteOnceTest, WritesFileDataWithTheVnrBitInVnrMode) {
  // Given
  BdrVolume volume(true);
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume, std::nullopt, DataWriteMode::kVnr);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("data");
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 2);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<std::byte> image = patterned(std::size_t{2} * kEccBlockSize, 7);

  // When
  const Result<void> written =
      recording.committer->write_data(session, *allocated.value_or_null(), image);

  // Then
  ASSERT_EQ(written.error_if_failed(), nullptr);
  EXPECT_EQ(vnr_writes_of(volume), run_lbas_of(*recording.committer, *allocated.value_or_null()));
  EXPECT_TRUE(volume.device().inner.streamed_writes().empty());
}

// TU-83-240
TEST(MetadataCommitterWriteOnceTest, RecordsAFailedVnrRunAgainWithoutTheVnrBit) {
  // Given
  BdrVolume volume(true);
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume, std::nullopt, DataWriteMode::kVnr);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba nwa = nwa_of(volume, kDataTrack);
  const std::vector<std::byte> image = patterned(std::size_t{2} * kEccBlockSize, 9);
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = nwa,
                                                         .skip_count = 0,
                                                         .fire_count = 1,
                                                         .sense = kMediumFailure});
  Result<void> written;
  {
    DeviceSession session = volume.lock().begin_session("data");
    const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 2);
    ASSERT_NE(allocated.value_or_null(), nullptr);

    // When
    written = recording.committer->write_data(session, *allocated.value_or_null(), image);
  }

  // Then
  ASSERT_EQ(written.error_if_failed(), nullptr);
  EXPECT_TRUE(vnr_writes_of(volume).empty());
  const std::vector<std::byte> read = read_blocks(volume, nwa, 2 * kLogicalBlocksPerEccBlock);
  EXPECT_EQ(read, image);
}

// TU-83-241
TEST(MetadataCommitterWriteOnceTest, DoesNotReadTheNwaAfterDiscardingNothing) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  DeviceSession session = volume.lock().begin_session("allocate");
  const Result<std::vector<DataRun>> first = recording.committer->allocate_data(session, 1);
  ASSERT_NE(first.value_or_null(), nullptr);
  const DataRun& last = first.value_or_null()->back();
  const std::size_t mark = volume.device().opcodes.size();

  // When
  recording.committer->discard_data({});
  const Result<std::vector<DataRun>> second = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(second.value_or_null(), nullptr);
  EXPECT_EQ(lba_of_run(*recording.committer, second.value_or_null()->front()),
            lba_of_run(*recording.committer, last) +
                (std::uint64_t{last.ecc_blocks} * kLogicalBlocksPerEccBlock));
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  EXPECT_EQ(std::find(opcodes.begin() + static_cast<std::ptrdiff_t>(mark), opcodes.end(),
                      kOpcodeReadDiscInformation),
            opcodes.end());
}

// TU-83-242
TEST(MetadataCommitterWriteOnceTest, CommitsTheMetadataWithoutTheVnrBit) {
  // Given
  BdrVolume volume(true);
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume, std::nullopt, DataWriteMode::kVnr);
  ASSERT_TRUE(recording.committer.has_value());
  Result<std::vector<DataRun>> allocated{std::vector<DataRun>{}};
  {
    DeviceSession session = volume.lock().begin_session("data");
    allocated = recording.committer->allocate_data(session, 1);
    ASSERT_NE(allocated.value_or_null(), nullptr);
    const std::vector<std::byte> image = patterned(kEccBlockSize, 11);
    const Result<void> written =
        recording.committer->write_data(session, *allocated.value_or_null(), image);
    ASSERT_EQ(written.error_if_failed(), nullptr);
  }

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(vnr_writes_of(volume), run_lbas_of(*recording.committer, *allocated.value_or_null()));
}

// Mirror を正とする側にして、控えを作り直す指示を付けた記録の部品を作る。
std::optional<MetadataCommitter> mirror_sourced_committer(BdrVolume& volume, Mounted& mounted) {
  DeviceSession session = volume.lock().begin_session("track-space");
  Result<TrackSpace> tracks = TrackSpace::load(session, mounted.metadata_last);
  TrackSpace* loaded = tracks.value_or_null();
  if (loaded == nullptr) {
    return std::nullopt;
  }
  FreeSpace space = std::move(mounted.free_space);
  space.metadata_source = MetadataEntry::kMirror;
  space.should_rebuild_metadata_copy = true;
  return std::optional<MetadataCommitter>(std::in_place, *write_once_targets_of(mounted.layout, 0),
                                          std::move(space), std::move(*loaded), volume.logger(),
                                          DataWriteMode::kVerified, 0);
}

// TU-83-243
TEST(MetadataCommitterWriteOnceTest, RewritesTheMetadataFileEntryFromTheMirrorBeforeRecording) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  std::optional<Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  std::vector<std::byte> broken = read_blocks(volume, kMetadataFileEntryLba, 32);
  ASSERT_FALSE(broken.empty());
  constexpr std::size_t kTagChecksum = 4;
  broken[kTagChecksum] ^= std::byte{1};
  {
    DeviceSession session = volume.lock().begin_session("break");
    const Result<void> written = session.write12(kMetadataFileEntryLba, broken);
    ASSERT_EQ(written.error_if_failed(), nullptr);
  }
  std::optional<MetadataCommitter> committer = mirror_sourced_committer(volume, *mounted);
  ASSERT_TRUE(committer.has_value());
  const Lba nwa = nwa_of(volume, 2);

  // When
  Result<std::vector<LogicalBlockAddress>> committed{std::vector<LogicalBlockAddress>{}};
  {
    DeviceSession session = volume.lock().begin_session("commit");
    committed = committer->commit(
        session, creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));
  }

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const std::vector<LogicalBlockAddress>& locations = *committed.value_or_null();
  EXPECT_GE(after->free_space.metadata.lba_of(locations.front().logical_block_number).value_or(0),
            nwa + kLogicalBlocksPerEccBlock);
}

// TU-83-244
TEST(MetadataCommitterWriteOnceTest, FailsWhenTheMirrorCannotBeReadToRewriteTheMetadataFile) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  std::optional<Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  const Lba mirror_lba = mounted->layout.partitions.front().starting_location +
                         mounted->layout.partitions.back()
                             .metadata_payload->metadata_mirror_file_icb.logical_block_number;
  std::optional<MetadataCommitter> committer = mirror_sourced_committer(volume, *mounted);
  ASSERT_TRUE(committer.has_value());
  volume.device().inner.add_injection_rule(failing(kOpcodeRead10, mirror_lba, 0, 4));

  // When
  DeviceSession session = volume.lock().begin_session("commit");
  const Result<std::vector<LogicalBlockAddress>> committed = committer->commit(
      session, creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-83-253
TEST(MetadataCommitterWriteOnceTest, ConsumesTwoEccBlocksOfTheFirstTrackForAMount) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba before = nwa_of(volume, 1);
  const Result<std::vector<LogicalBlockAddress>> first =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));
  ASSERT_NE(first.value_or_null(), nullptr);
  const LogicalBlockAddress dir = first.value_or_null()->front();

  // When
  const Result<std::vector<LogicalBlockAddress>> second =
      recording.commit(creating_in(metadata_block(kBdrRootBlock),
                                   {record_of("dir", dir, kDirId, true)}, "file", kFileId, false));
  const Result<void> closed = recording.close();

  // Then
  ASSERT_EQ(second.error_if_failed(), nullptr);
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  EXPECT_EQ(nwa_of(volume, 1) - before, 2 * kLogicalBlocksPerEccBlock);
}

// TU-83-264
TEST(MetadataCommitterWriteOnceTest, AppendsAfterTheLvidCopyWhenTheFirstTrackIsFull) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  ASSERT_TRUE(fill_first_track(volume));
  const Lba nwa = nwa_of(volume, 2);
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const std::size_t before = volume.device().writes.size();

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<Lba>& writes = volume.device().writes;
  const auto lvid = std::find(std::next(writes.begin(), static_cast<std::ptrdiff_t>(before)),
                              writes.end(), kLvidLba);
  ASSERT_NE(lvid, writes.end());
  ASSERT_NE(std::next(lvid), writes.end());
  EXPECT_EQ(*std::next(lvid), nwa + kLogicalBlocksPerEccBlock);
}

// TU-83-265
TEST(MetadataCommitterWriteOnceTest, ReadsTheRecordAfterRemountingWhenTheFirstTrackIsFull) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  ASSERT_TRUE(fill_first_track(volume));
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());
  const std::optional<Mounted> after = volume.mount();

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(child_of(*after->tree.root(), "dir"), nullptr);
}

// TU-83-266
TEST(MetadataCommitterWriteOnceTest, UpdatesADirectoryInAClosedMetadataTrack) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  ASSERT_TRUE(close_second_track(volume));
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(creating_dir());
  const std::optional<Mounted> after = volume.mount();

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(child_of(*after->tree.root(), "dir"), nullptr);
}

// TU-83-347
TEST(MetadataCommitterWriteOnceTest, HasNoBitmapAreas) {
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  EXPECT_TRUE(recording.committer->bitmap_areas().empty());
}

// TU-83-451
TEST(MetadataCommitterWriteOnceTest, AvoidsNoBlocks) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const DataRun run{.first_block = 64, .ecc_blocks = 1};

  // When
  recording.committer->avoid_data(std::span{&run, 1});

  // Then
  EXPECT_FALSE(recording.committer->is_avoided(run));
}

// TU-83-476
TEST(MetadataCommitterWriteOnceTest, NeverExtendsForScatteredSpace) {
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  EXPECT_EQ(recording.committer->placement_space(false, 4096).extendable_ecc_blocks, 0U);
}

}  // namespace
}  // namespace rurifs
