#include "rurifs/udf/metadata_committer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/file_mode.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/crc_ccitt.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/icb_reader.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/failing_reads.hpp"
#include "support/fixture/writable_volume.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

template <typename T>
bool succeeded(const Result<T>& result) {
  return result.error_if_failed() == nullptr;
}

using fixture::MountedVolume;
using fixture::WritableVolume;

LogicalBlockAddress metadata_block(std::uint32_t block) {
  return LogicalBlockAddress{.logical_block_number = block,
                             .partition_reference_number = fixture::kMetadataReference};
}

// populate() が置いた木のディレクトリ（ルートと dir）を書き直す要求。
CommitRequest full_request() {
  CommitRequest request;
  request.directories.push_back(DirectoryRewrite{
      .icb = metadata_block(fixture::kRootBlock),
      .parent = metadata_block(fixture::kRootBlock),
      .parent_unique_id = 0,
      .entries = {DirectoryRecord{.name = "dir",
                                  .icb = metadata_block(fixture::kDirBlock),
                                  .unique_id = static_cast<std::uint32_t>(fixture::kDirUniqueId),
                                  .is_directory = true,
                                  .is_hidden = false,
                                  .created = std::nullopt},
                  DirectoryRecord{.name = "file",
                                  .icb = metadata_block(fixture::kFileBlock),
                                  .unique_id = static_cast<std::uint32_t>(fixture::kFileUniqueId),
                                  .is_directory = false,
                                  .is_hidden = true,
                                  .created = std::nullopt}},
      .owner = std::nullopt,
      .times = std::nullopt,
      .created = std::nullopt,
      .parent_created = std::nullopt,
      .link_count = std::nullopt,
      .switches_first = false});
  request.directories.push_back(DirectoryRewrite{
      .icb = metadata_block(fixture::kDirBlock),
      .parent = metadata_block(fixture::kRootBlock),
      .parent_unique_id = 0,
      .entries = {DirectoryRecord{.name = "inner",
                                  .icb = metadata_block(fixture::kInnerBlock),
                                  .unique_id = static_cast<std::uint32_t>(fixture::kInnerUniqueId),
                                  .is_directory = false,
                                  .is_hidden = false,
                                  .created = std::nullopt}},
      .owner = std::nullopt,
      .times = std::nullopt,
      .created = std::nullopt,
      .parent_created = std::nullopt,
      .link_count = std::nullopt,
      .switches_first = false});
  request.next_unique_id = fixture::kNextUniqueId;
  request.file_count = 2;
  request.directory_count = 2;
  return request;
}

// ルートのエントリを 60 個足し、ルートの内容を File Entry の外に置く要求。
CommitRequest external_request(std::uint32_t links = 60) {
  CommitRequest request = full_request();
  DirectoryRecord link = request.directories.front().entries.back();
  for (std::uint32_t index = 0; index < links; ++index) {
    link.name = "link" + std::to_string(index);
    request.directories.front().entries.push_back(link);
  }
  return request;
}

// dir だけを書き直す要求。
CommitRequest dir_request() {
  CommitRequest request = full_request();
  request.directories.erase(request.directories.begin());
  return request;
}

struct Session {
  explicit Session(WritableVolume& target, MountedVolume& mounted,
                   DataWriteMode mode = DataWriteMode::kVerified,
                   std::int16_t utc_offset_minutes = 0)
      : volume(target),
        committer(*commit_targets_of(mounted.layout, fixture::kDataStartBlock),
                  std::move(*mounted.free_space), target.logger(), mode, utc_offset_minutes) {}

  [[nodiscard]] Result<void> commit(const CommitRequest& request) {
    const Result<std::vector<LogicalBlockAddress>> committed = commit_placing(request);
    const Error* error = committed.error_if_failed();
    if (error != nullptr) {
      return *error;
    }
    return {};
  }

  [[nodiscard]] Result<void> close() {
    DeviceSession session = volume.lock().begin_session("close-integrity");
    return committer.close_integrity(session);
  }

  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit_placing(
      const CommitRequest& request) {
    DeviceSession session = volume.lock().begin_session("commit");
    return committer.commit(session, request);
  }

  WritableVolume& volume;
  MetadataCommitter committer;
};

const DirEntry* child_of(const Node& node, std::string_view name) {
  for (const DirEntry& entry : node.children()) {
    if (entry.name == name) {
      return &entry;
    }
  }
  return nullptr;
}

// TU-83-01
TEST(MetadataCommitterTest, RecordsATreeThatReadsBackWithTheSameNamesAndInodes) {
  // Given
  WritableVolume volume;
  ASSERT_TRUE(volume.format());
  ASSERT_TRUE(volume.populate());
  std::optional<MountedVolume> before = volume.mount();
  ASSERT_TRUE(before.has_value());
  ASSERT_EQ(before->failures, 0U);
  ASSERT_TRUE(before->free_space.has_value());
  Session session(volume, *before);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const DirEntry* dir = child_of(*after->tree.root(), "dir");
  const DirEntry* file = child_of(*after->tree.root(), "file");
  ASSERT_NE(dir, nullptr);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(dir->ino, fixture::kDirUniqueId + 2);
  EXPECT_EQ(file->ino, fixture::kFileUniqueId + 2);
  EXPECT_TRUE(file->hidden);
  const Node* dir_node = after->tree.node(dir->ino);
  ASSERT_NE(dir_node, nullptr);
  const DirEntry* inner = child_of(*dir_node, "inner");
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(inner->ino, fixture::kInnerUniqueId + 2);
}

constexpr std::uint8_t kRead10 = 0x28;
constexpr std::uint8_t kWrite12 = 0xAA;
constexpr std::uint8_t kSynchronizeCache = 0x35;
constexpr Lba kFirstNewLba = fixture::kMetadataLba + 32;
constexpr Lba kFileSetLba = fixture::kMetadataLba;
// Metadata Partition のブロック 0〜31（FSD・ルート・dir・file・inner）を持つ ECC ブロック
constexpr Lba kEntryEccLba = fixture::kMetadataLba;

// lba を含む ECC ブロックの先頭
Lba ecc_of(Lba lba) { return lba - (lba % kLogicalBlocksPerEccBlock); }
constexpr AllocationWindow kEverywhere{
    .first_block = 0, .end_block = 0xFFFFFFFF, .direction = AllocationDirection::kForward};

InjectionRule fail_times(std::uint8_t opcode, std::optional<Lba> lba, std::uint32_t skip_count,
                         std::uint32_t fire_count) {
  return InjectionRule{.opcode = opcode,
                       .lba = lba,
                       .skip_count = skip_count,
                       .fire_count = fire_count,
                       .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}};
}

InjectionRule fail_once(std::uint8_t opcode, std::optional<Lba> lba = std::nullopt,
                        std::uint32_t skip_count = 0) {
  return InjectionRule{.opcode = opcode,
                       .lba = lba,
                       .skip_count = skip_count,
                       .fire_count = 1,
                       .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}};
}

std::uint32_t le32_of(const std::vector<std::byte>& block, std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= std::to_integer<std::uint32_t>(block[offset + index]) << (8 * index);
  }
  return value;
}

bool is_free(const FreeSpaceMap& map, std::uint32_t block) {
  const std::vector<std::byte> bitmap = map.to_bitmap();
  return (std::to_integer<unsigned>(bitmap[block / 8]) >> (block % 8) & 1U) != 0;
}

// フォーマットして木を置き、読み直したボリューム。
struct Prepared {
  explicit Prepared(std::uint64_t total_blocks = fixture::kSmallDiscBlocks,
                    std::uint32_t extra_files = 0,
                    std::optional<RealTimeStreaming> streaming = std::nullopt)
      : volume(total_blocks, streaming), is_ready(volume.format() && volume.populate(extra_files)) {
    if (is_ready) {
      mounted = volume.mount();
    }
  }

  // Metadata Partition の空きの ECC ブロックをすべて割り当てる。
  void fill_metadata() {
    while (mounted->free_space->metadata.allocate(1, 1, kEverywhere).has_value()) {
    }
  }

  WritableVolume volume;
  bool is_ready;
  std::optional<MountedVolume> mounted;
};

// ranges だけが空いている状態にする。
void leave_only(FreeSpaceMap& map, std::initializer_list<BlockRange> ranges) {
  std::vector<DataRun> runs;
  static_cast<void>(
      map.allocate_scattered(static_cast<std::uint32_t>(map.free_ecc_blocks()), kEverywhere, runs));
  for (const BlockRange& range : ranges) {
    map.release(range.first_block, range.block_count);
  }
}

// first から、1 つおきの ECC ブロック count 個だけが空いている状態にする。
void leave_every_other(FreeSpaceMap& map, std::uint32_t first, std::uint32_t count) {
  leave_only(map, {});
  for (std::uint32_t index = 0; index < count; ++index) {
    map.release(first + (index * 2 * kLogicalBlocksPerEccBlock), kLogicalBlocksPerEccBlock);
  }
}

ErrorCode code_of(const Result<void>& committed) {
  const Error* error = committed.error_if_failed();
  return error == nullptr ? ErrorCode::kInvalidOption : error->code;
}

// TU-83-02
TEST(MetadataCommitterTest, KeepsTheDirectoryEntriesInPlace) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->icb(), metadata_block(fixture::kRootBlock));
  const Node* directory = after->tree.node(fixture::kDirUniqueId + 2);
  ASSERT_NE(directory, nullptr);
  EXPECT_EQ(directory->icb(), metadata_block(fixture::kDirBlock));
}

// TU-83-03
TEST(MetadataCommitterTest, DoesNotWriteTheFileSetDescriptor) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> before = prepared.volume.read_lba(kFileSetLba);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(prepared.volume.read_lba(kFileSetLba), before);
}

// TU-83-04
TEST(MetadataCommitterTest, WritesATagSerialNumberOfZero) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  constexpr std::size_t kSerialOffset = 6;
  const Lba dir_lba = fixture::kMetadataLba + fixture::kDirBlock;
  std::vector<std::byte> entry = prepared.volume.read_lba(dir_lba);
  entry[kSerialOffset] = std::byte{5};
  entry[4] = static_cast<std::byte>(compute_tag_checksum(std::span{entry}.first<16>()));
  ASSERT_TRUE(prepared.volume.write_lba(dir_lba, entry));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> written = prepared.volume.read_lba(dir_lba);
  EXPECT_EQ(written[kSerialOffset], std::byte{0});
  EXPECT_EQ(le32_of(written, 12), fixture::kDirBlock);
}

// TU-83-05
TEST(MetadataCommitterTest, RecordsTheSpaceBitmapThatMatchesItsFreeSpace) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(after->free_space->metadata.to_bitmap(),
            session.committer.free_space().metadata.to_bitmap());
}

// TU-83-06
TEST(MetadataCommitterTest, ClosesTheIntegrityDescriptorWithTheNewCounts) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.next_unique_id = 40;
  request.file_count = 7;
  request.directory_count = 3;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Result<void> closed = session.close();
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  const LvidState& integrity = *after->layout.integrity;
  EXPECT_EQ(integrity.integrity_type, 1U);
  EXPECT_EQ(integrity.next_unique_id, 40U);
  EXPECT_EQ(integrity.file_count, 7U);
  EXPECT_EQ(integrity.directory_count, 3U);
  EXPECT_EQ(integrity.implementation_id.identifier_string(), "*rurifs");
  const FreeSpace& free_space = session.committer.free_space();
  EXPECT_EQ(after->layout.partitions[fixture::kPhysicalReference].free_blocks,
            free_space.physical.free_blocks());
  EXPECT_EQ(after->layout.partitions[fixture::kMetadataReference].free_blocks,
            free_space.metadata.free_blocks());
}

// TU-83-07
TEST(MetadataCommitterTest, KeepsTheBlocksOfTheRewrittenEntriesInUse) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& metadata = session.committer.free_space().metadata;
  EXPECT_FALSE(is_free(metadata, fixture::kRootBlock));
  EXPECT_FALSE(is_free(metadata, fixture::kDirBlock));
}

// TU-83-08
TEST(MetadataCommitterTest, PointsTheParentIdentifierOfASubdirectoryAtItsParent) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  constexpr std::size_t kContentOffset = 216;
  constexpr std::size_t kIcbBlockOffset = 24;
  const std::vector<std::byte> directory =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock);
  EXPECT_EQ(le32_of(directory, kContentOffset + 12), fixture::kDirBlock);
  EXPECT_EQ(le32_of(directory, kContentOffset + kIcbBlockOffset), fixture::kRootBlock);
}

// TU-83-09
TEST(MetadataCommitterTest, LeavesAFileOutsideTheRequestInPlace) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* inner = after->tree.node(fixture::kInnerUniqueId + 2);
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(inner->icb(), metadata_block(fixture::kInnerBlock));
}

// TU-83-10
TEST(MetadataCommitterTest, RecordsFileEntriesAsWellAsExtendedFileEntries) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(prepared.volume.rewrite_as_file_entries());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* directory = after->tree.node(fixture::kDirUniqueId + 2);
  ASSERT_NE(directory, nullptr);
  EXPECT_NE(child_of(*directory, "inner"), nullptr);
}

// TU-83-11
TEST(MetadataCommitterTest, RecordsTheNewContentAgainInTheSamePlace) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_once(kWrite12, kFirstNewLba));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  constexpr std::size_t kLongAdPositionOffset = 216 + 4;
  const std::vector<std::byte> root =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kRootBlock);
  EXPECT_EQ(le32_of(root, kLongAdPositionOffset), 32U);
  EXPECT_TRUE(is_free(session.committer.free_space().metadata, 64));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
}

// TU-83-12
TEST(MetadataCommitterTest, KeepsThePreviousContentWhenTheNewContentCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kFirstNewLba, 0, 3));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_TRUE(is_free(session.committer.free_space().metadata, 32));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 2U);
  EXPECT_EQ(after->tree.node_count(), 4U);
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->integrity_type, 0U);
  EXPECT_EQ(after->layout.integrity->implementation_id.identifier_string(), "*rurifs");
}

// TU-83-13
TEST(MetadataCommitterTest, RecordsTheNewContentAgainWhenItCannotBeSynchronized) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_once(kSynchronizeCache, std::nullopt, 1));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
}

// TU-83-388
TEST(MetadataCommitterTest, RecordsTheNewContentAgainWhenItsWriteIsLost) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = std::nullopt,
                    .skip_count = 1,
                    .fire_count = 1,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError,
                                       .asc = kAscWriteError,
                                       .ascq = 0,
                                       .is_deferred = true},
                    .loses_write = true,
                    .reported_by = kSynchronizeCache});
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
}

// TU-83-14
TEST(MetadataCommitterTest, FailsWhenTheIntegrityDescriptorCannotBeOpened) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, fixture::kIntegrityLba, 0, 2));
  Session session(prepared.volume, *prepared.mounted);
  const std::uint64_t free_before = session.committer.free_space().metadata.free_blocks();

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(session.committer.free_space().metadata.free_blocks(), free_before);
}

// TU-83-15
TEST(MetadataCommitterTest, FailsWhenTheIntegrityDescriptorCannotBeRead) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_once(kRead10, fixture::kIntegrityLba));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-16
TEST(MetadataCommitterTest, FailsWhenTheIntegrityLocationHoldsAnotherDescriptor) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  constexpr Lba kAnchorLba = 256;
  prepared.mounted->layout.integrity->location = kAnchorLba;
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnknownDescriptor);
}

// TU-83-17
TEST(MetadataCommitterTest, FailsWhenTheIntegrityDescriptorHasTooFewPartitions) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  constexpr std::size_t kPartitionCountOffset = 72;
  ASSERT_TRUE(prepared.volume.patch(fixture::kIntegrityLba, kPartitionCountOffset, 1, 4));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnsupportedFormat);
}

// TU-83-18
TEST(MetadataCommitterTest, FailsWhenTheIntegrityDescriptorHasNoImplementationUse) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  constexpr std::size_t kImplementationUseLengthOffset = 76;
  ASSERT_TRUE(prepared.volume.patch(fixture::kIntegrityLba, kImplementationUseLengthOffset, 0, 4));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnsupportedFormat);
}

// TU-83-19
TEST(MetadataCommitterTest, ReturnsTheNewBlocksWhenTheBitmapCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, ecc_of(prepared.mounted->free_space->metadata_bitmap_lba), 0, 2));
  Session session(prepared.volume, *prepared.mounted);
  const std::uint64_t free_before = session.committer.free_space().metadata.free_blocks();

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(session.committer.free_space().metadata.free_blocks(), free_before);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 2U);
}

// TU-83-20
TEST(MetadataCommitterTest, ReturnsTheNewBlocksWhenTheBitmapCannotBeSynchronized) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_times(kSynchronizeCache, std::nullopt, 2, 3));
  prepared.volume.device().add_injection_rule(
      fail_times(kRead10, ecc_of(prepared.mounted->free_space->metadata_bitmap_lba), 1, 1));
  Session session(prepared.volume, *prepared.mounted);
  const std::uint64_t free_before = session.committer.free_space().metadata.free_blocks();

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(session.committer.free_space().metadata.free_blocks(), free_before);
}

// TU-83-21
TEST(MetadataCommitterTest, FailsWhenTheBitmapDoesNotFitInItsExtent) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.mounted->free_space->metadata_bitmap_blocks = 0;
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-22
TEST(MetadataCommitterTest, ReadsTheEccBlockOfTheEntriesAgain) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_times(kRead10, kEntryEccLba, 0, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
}

// TU-83-23
TEST(MetadataCommitterTest, WritesTheEccBlockAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_once(kWrite12, kEntryEccLba));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->icb(), metadata_block(fixture::kRootBlock));
}

// TU-83-24
TEST(MetadataCommitterTest, FailsWhenTheEntriesCannotBeWrittenInPlace) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> root_before =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kRootBlock);
  const std::vector<std::byte> dir_before =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kEntryEccLba, 0, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kRootBlock), root_before);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock), dir_before);
}

// TU-83-25
TEST(MetadataCommitterTest, FailsWhenTheEccBlockOfTheEntriesCannotBeReadTwice) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_times(kRead10, kEntryEccLba, 0, 3));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-26
TEST(MetadataCommitterTest, SucceedsWhenTheEccBlockWasWrittenDespiteFailedSynchronizations) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_times(kSynchronizeCache, std::nullopt, 2, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->icb(), metadata_block(fixture::kRootBlock));
}

// TU-83-28
TEST(MetadataCommitterTest, SucceedsWithoutAWarningWhenWarningsAreDisabled) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.logger().set_level(LogLevel::kError);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, fixture::kIntegrityLba, 1, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
}

// TU-83-29
TEST(MetadataCommitterTest, SucceedsWhenTheFinalBitmapCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, ecc_of(prepared.mounted->free_space->metadata_bitmap_lba), 1, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->layout.integrity->integrity_type, 0U);
}

// TU-83-30
TEST(MetadataCommitterTest, SucceedsWhenTheFinalBitmapCannotBeSynchronized) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_times(kSynchronizeCache, std::nullopt, 4, 3));
  prepared.volume.device().add_injection_rule(
      fail_times(kRead10, ecc_of(prepared.mounted->free_space->metadata_bitmap_lba), 2, 1));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->integrity_type, 0U);
}

// TU-83-31
TEST(MetadataCommitterTest, FailsWhenAnIcbIsOutsideTheMetadataPartition) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.directories[1].icb.partition_reference_number = fixture::kPhysicalReference;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kCorruptExtentList);
}

// TU-83-32
TEST(MetadataCommitterTest, FailsWhenAnIcbIsBeyondTheMetadataFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.directories[1].icb.logical_block_number = 100000;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kCorruptExtentList);
}

// TU-83-33
TEST(MetadataCommitterTest, FailsWhenTheRootEntryCannotBeRead) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fixture::fail_reads_of(prepared.volume.device(), fixture::kMetadataLba + fixture::kRootBlock, 1);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-34
TEST(MetadataCommitterTest, FailsWhenADirectoryEntryCannotBeRead) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fixture::fail_reads_of(prepared.volume.device(), fixture::kMetadataLba + fixture::kDirBlock, 1);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-35
TEST(MetadataCommitterTest, FailsWhenAnIcbCannotBeParsed) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.directories[1].icb = metadata_block(20);

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-83-36
TEST(MetadataCommitterTest, FailsWhenAnIcbIsNotAFileEntry) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.directories[1].icb = metadata_block(fixture::kFileSetBlock);

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnknownDescriptor);
}

// TU-83-37
TEST(MetadataCommitterTest, FailsWhenANameCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.directories.front().entries.front().name = std::string(300, 'a');

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-83-38
TEST(MetadataCommitterTest, FailsWhenTheParentLocationIsMissing) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.directories.front().parent = LogicalBlockAddress{};

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-83-39
TEST(MetadataCommitterTest, RecordsOnlyTheIntegrityDescriptorForAnEmptyRequest) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request;
  request.next_unique_id = 40;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Result<void> closed = session.close();
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->integrity_type, 1U);
  EXPECT_EQ(after->layout.integrity->next_unique_id, 40U);
}

// TU-83-40
TEST(MetadataCommitterTest, DoesNotReadADirectoryOutsideTheRequest) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fixture::fail_reads_of(prepared.volume.device(), fixture::kMetadataLba + fixture::kRootBlock, 1);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(dir_request());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
}

std::vector<std::byte> metadata_file_entry(Prepared& prepared, std::uint32_t entry_block) {
  return prepared.volume.read_lba(fixture::kPartitionStartLba + entry_block);
}

constexpr std::size_t kEntryExtendedAttributesLengthOffset = 208;
constexpr std::size_t kEntryAllocationLengthOffset = 212;
constexpr std::size_t kEntryAllocationOffset = 216;

// Extended File Entry の Allocation Descriptor の位置（Extended Attributes 欄の後ろ）
std::size_t ad_offset(const std::vector<std::byte>& entry) {
  return kEntryAllocationOffset + le32_of(entry, kEntryExtendedAttributesLengthOffset);
}

// Metadata File の Extended File Entry の Allocation Descriptor の位置
std::size_t metadata_ad_offset(Prepared& prepared) {
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  return ad_offset(metadata_file_entry(prepared, targets.metadata_file_block));
}
constexpr std::uint32_t kExtendedBytes = 1024U * 2048U;

// TU-83-41
TEST(MetadataCommitterTest, ExtendsTheMetadataFileRightAfterItsLastExtent) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  for (const std::uint32_t entry_block :
       {targets.metadata_file_block, targets.metadata_mirror_block}) {
    const std::vector<std::byte> entry = metadata_file_entry(prepared, entry_block);
    EXPECT_EQ(le32_of(entry, kEntryAllocationLengthOffset), 8U);
    EXPECT_EQ(le32_of(entry, ad_offset(entry)), kExtendedBytes);
    EXPECT_EQ(le32_of(entry, ad_offset(entry) + 4), fixture::kMetadataExtentBlock);
  }
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(after->free_space->metadata.block_count(), 1024U);
  EXPECT_FALSE(is_free(after->free_space->physical, fixture::kMetadataExtentBlock + 512));
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
}

// TU-83-42
TEST(MetadataCommitterTest, ExtendsTheMetadataFileFromTheDataRangeWhenTheNextBlocksAreUsed) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  constexpr std::uint32_t kNext = fixture::kMetadataExtentBlock + 512;
  ASSERT_TRUE(prepared.mounted->free_space->physical
                  .allocate(16, 32,
                            AllocationWindow{.first_block = kNext,
                                             .end_block = kNext + 512,
                                             .direction = AllocationDirection::kForward})
                  .has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  for (const std::uint32_t entry_block :
       {targets.metadata_file_block, targets.metadata_mirror_block}) {
    const std::vector<std::byte> entry = metadata_file_entry(prepared, entry_block);
    EXPECT_EQ(le32_of(entry, kEntryAllocationLengthOffset), 16U);
    EXPECT_EQ(le32_of(entry, ad_offset(entry) + 8), 512U * 2048U);
    EXPECT_EQ(le32_of(entry, ad_offset(entry) + 12), fixture::kDataStartBlock);
  }
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
}

// TU-83-43
TEST(MetadataCommitterTest, FailsWithNoSpaceWhenTheMetadataFileCannotBeExtended) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  FreeSpaceMap& physical = prepared.mounted->free_space->physical;
  physical =
      FreeSpaceMap({}, physical.block_count(), {physical.spans().begin(), physical.spans().end()});
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// Allocation Descriptor の列（Extended File Entry の long_ad）の長さの欄と位置
std::vector<std::pair<std::uint32_t, std::uint32_t>> long_ads_of(
    const std::vector<std::byte>& entry) {
  constexpr std::size_t kEaLengthOffset = 208;
  constexpr std::size_t kAdLengthOffset = 212;
  constexpr std::size_t kAllocationOffset = 216;
  const std::size_t start = kAllocationOffset + le32_of(entry, kEaLengthOffset);
  std::vector<std::pair<std::uint32_t, std::uint32_t>> ads;
  for (std::size_t offset = 0; offset < le32_of(entry, kAdLengthOffset); offset += 16) {
    ads.emplace_back(le32_of(entry, start + offset), le32_of(entry, start + offset + 4));
  }
  return ads;
}

// TU-83-44
TEST(MetadataCommitterTest, RecordsADirectoryLargerThanOneExtensionInPieces) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  DirectoryRecord link = request.directories.front().entries.back();
  for (std::uint32_t index = 0; index < 25000; ++index) {
    link.name = "l" + std::to_string(index);
    request.directories.front().entries.push_back(link);
  }

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 25002U);
  const auto ads =
      long_ads_of(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kRootBlock));
  ASSERT_GE(ads.size(), 2U);
  for (const auto& [length, block] : ads) {
    EXPECT_LE(length & 0x3FFFFFFFU, 512U * kLogicalBlockSize);
  }
}

// Metadata File を伸ばす途中の失敗。`rule` を入れ、Metadata Partition を使い切って記録する。
ErrorCode extend_with(Prepared& prepared, const InjectionRule& rule) {
  prepared.fill_metadata();
  prepared.volume.device().add_injection_rule(rule);
  Session session(prepared.volume, *prepared.mounted);
  return code_of(session.commit(external_request()));
}

// TU-83-45
TEST(MetadataCommitterTest, FailsWhenTheUnallocatedSpaceBitmapCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  constexpr Lba kBitmapBlockOfTheExtension =
      fixture::kPartitionStartLba + ((24 + ((fixture::kMetadataExtentBlock + 512) / 8)) / 2048);

  // When / Then
  EXPECT_EQ(extend_with(prepared, fail_times(kWrite12, ecc_of(kBitmapBlockOfTheExtension), 0, 2)),
            ErrorCode::kDeviceIo);
}

// TU-83-46
TEST(MetadataCommitterTest, FailsWhenTheGrownMetadataBitmapCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const Lba bitmap_lba = prepared.mounted->free_space->metadata_bitmap_lba;

  // When / Then
  EXPECT_EQ(extend_with(prepared, fail_times(kWrite12, ecc_of(bitmap_lba), 0, 2)),
            ErrorCode::kDeviceIo);
}

// TU-83-47
TEST(MetadataCommitterTest, FailsWhenTheMetadataBitmapFileEntryCannotBeRead) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When / Then
  EXPECT_EQ(extend_with(prepared, fail_once(kRead10, fixture::kPartitionStartLba +
                                                         targets.metadata_bitmap_file_block)),
            ErrorCode::kDeviceIo);
}

// TU-83-48
TEST(MetadataCommitterTest, FailsWhenTheMetadataBitmapFileHasNoExtent) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  ASSERT_TRUE(
      prepared.volume.patch(fixture::kPartitionStartLba + targets.metadata_bitmap_file_block,
                            kEntryAllocationLengthOffset, 0, 4));
  prepared.fill_metadata();
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kCorruptExtentList);
}

// TU-83-49
TEST(MetadataCommitterTest, FailsWhenTheMetadataBitmapFileEntryCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When / Then
  EXPECT_EQ(extend_with(prepared, fail_times(kWrite12,
                                             ecc_of(fixture::kPartitionStartLba +
                                                    targets.metadata_bitmap_file_block),
                                             0, 2)),
            ErrorCode::kDeviceIo);
}

// TU-83-50
TEST(MetadataCommitterTest, FailsWhenTheMetadataFileEntryCannotBeRead) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When / Then
  EXPECT_EQ(extend_with(prepared, fail_once(kRead10, fixture::kPartitionStartLba +
                                                         targets.metadata_file_block)),
            ErrorCode::kDeviceIo);
}

// TU-83-51
TEST(MetadataCommitterTest, FailsWhenTheMetadataMirrorFileEntryCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When / Then
  EXPECT_EQ(
      extend_with(
          prepared,
          fail_times(kWrite12, ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block),
                     0, 2)),
      ErrorCode::kDeviceIo);
}

// TU-83-52
TEST(MetadataCommitterTest, FailsWhenTheExtensionCannotBeSynchronized) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());

  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.volume.device().add_injection_rule(fail_times(
      kRead10, ecc_of(fixture::kPartitionStartLba + targets.unallocated_space_bitmap_block), 1, 1));

  // When / Then
  EXPECT_EQ(extend_with(prepared, fail_times(kSynchronizeCache, std::nullopt, 1, 3)),
            ErrorCode::kDeviceIo);
}

// Metadata File の Extended File Entry の欄を書き換えてから、Metadata Partition
// を使い切って記録する。
Result<void> extend_after_patch(Prepared& prepared, std::size_t offset, std::uint64_t value,
                                std::size_t width) {
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const bool is_patched = prepared.volume.patch(
      fixture::kPartitionStartLba + targets.metadata_file_block, offset, value, width);
  EXPECT_TRUE(is_patched);
  prepared.fill_metadata();
  Session session(prepared.volume, *prepared.mounted);
  return session.commit(external_request());
}

constexpr std::size_t kIcbFlagsOffset = 34;

// TU-83-53
TEST(MetadataCommitterTest, FailsWhenTheMetadataFileUsesEmbeddedData) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());

  // When
  const Result<void> committed = extend_after_patch(prepared, kIcbFlagsOffset, 3, 2);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnsupportedFormat);
}

// Metadata File の Extended File Entry を、Allocation Descriptor が 1 つしか入らない形にする
// （Extended Attribute を伸ばし、今の Allocation Descriptor を領域の終わりへ移す）。
bool crowd_metadata_file_entry(Prepared& prepared) {
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const Lba lba = fixture::kPartitionStartLba + targets.metadata_file_block;
  const std::vector<std::byte> entry = prepared.volume.read_lba(lba);
  constexpr std::size_t kAttributes = 2048 - kEntryAllocationOffset - 8;
  return prepared.volume.patch(lba, kEntryAllocationOffset + kAttributes,
                               le32_of(entry, ad_offset(entry)), 4) &&
         prepared.volume.patch(lba, kEntryAllocationOffset + kAttributes + 4,
                               le32_of(entry, ad_offset(entry) + 4), 4) &&
         prepared.volume.patch(lba, kEntryExtendedAttributesLengthOffset, kAttributes, 4);
}

// Metadata File の領域のすぐ後ろの 512 ブロックを使用中にする（伸ばすとデータの範囲から取る）。
bool use_the_next_blocks(MountedVolume& mounted) {
  constexpr std::uint32_t kNext = fixture::kMetadataExtentBlock + 512;
  return mounted.free_space->physical
      .allocate(16, 32,
                AllocationWindow{.first_block = kNext,
                                 .end_block = kNext + 512,
                                 .direction = AllocationDirection::kForward})
      .has_value();
}

// Allocation Descriptor が入らない Metadata File を、データの範囲へ伸ばす前提
bool prepare_crowded_extension(Prepared& prepared) {
  if (!prepared.mounted.has_value() || !crowd_metadata_file_entry(prepared)) {
    return false;
  }
  prepared.fill_metadata();
  return use_the_next_blocks(*prepared.mounted);
}

// Extended File Entry の最後の short_ad の、長さの欄と位置
std::pair<std::uint32_t, std::uint32_t> last_short_ad(const std::vector<std::byte>& entry) {
  const std::size_t end = kEntryAllocationOffset +
                          le32_of(entry, kEntryExtendedAttributesLengthOffset) +
                          le32_of(entry, kEntryAllocationLengthOffset);
  return {le32_of(entry, end - 8), le32_of(entry, end - 4)};
}

constexpr std::uint32_t kAedBlock = fixture::kDataStartBlock + 512;

// TU-83-54
TEST(MetadataCommitterTest, ContinuesTheMetadataFileInAnAllocationExtentDescriptor) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  for (const std::uint32_t entry_block :
       {targets.metadata_file_block, targets.metadata_mirror_block}) {
    const auto [length, block] = last_short_ad(metadata_file_entry(prepared, entry_block));
    EXPECT_EQ(length >> 30U, 3U);
    EXPECT_EQ(block, kAedBlock);
  }
  const std::vector<std::byte> aed = metadata_file_entry(prepared, kAedBlock);
  EXPECT_EQ(le32_of(aed, 20), 16U);
  EXPECT_EQ(le32_of(aed, 24 + 8), 512U * 2048U);
  EXPECT_EQ(le32_of(aed, 24 + 12), fixture::kDataStartBlock);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
}

// TU-83-55
TEST(MetadataCommitterTest, AddsAnExtentWhenTheLastOneCannotGrowFurther) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When
  const Result<void> committed =
      extend_after_patch(prepared, metadata_ad_offset(prepared), 0x3FFFF800, 4);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> entry = metadata_file_entry(prepared, targets.metadata_file_block);
  EXPECT_EQ(le32_of(entry, kEntryAllocationLengthOffset), 16U);
  EXPECT_EQ(le32_of(entry, ad_offset(entry)), 0x3FFFF800U);
  EXPECT_EQ(le32_of(entry, ad_offset(entry) + 8), 512U * 2048U);
}

// TU-83-56
TEST(MetadataCommitterTest, AddsALongAllocationDescriptorWhenTheMetadataFileUsesThem) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const Lba lba = fixture::kPartitionStartLba + targets.metadata_file_block;
  ASSERT_TRUE(prepared.volume.patch(lba, metadata_ad_offset(prepared) + 8, 0, 8));
  ASSERT_TRUE(prepared.volume.patch(lba, kEntryAllocationLengthOffset, 16, 4));
  ASSERT_TRUE(prepared.volume.patch(lba, kIcbFlagsOffset, 1, 2));
  prepared.fill_metadata();
  ASSERT_TRUE(use_the_next_blocks(*prepared.mounted));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> entry = metadata_file_entry(prepared, targets.metadata_file_block);
  EXPECT_EQ(le32_of(entry, kEntryAllocationLengthOffset), 32U);
  EXPECT_EQ(le32_of(entry, ad_offset(entry)), 512U * 2048U);
  EXPECT_EQ(le32_of(entry, ad_offset(entry) + 4), fixture::kMetadataExtentBlock);
  EXPECT_EQ(le32_of(entry, ad_offset(entry) + 16), 512U * 2048U);
  EXPECT_EQ(le32_of(entry, ad_offset(entry) + 20), fixture::kDataStartBlock);
}

// dir の File Entry を、`allocation` を持つ形に書き直す。
bool rewrite_directory(Prepared& prepared, std::uint16_t icb_flags,
                       const std::vector<std::byte>& allocation,
                       const std::vector<std::byte>& attributes = {}) {
  return prepared.volume.write_metadata_block(
      fixture::kDirBlock, image::build_extended_file_entry({.tag_location = fixture::kDirBlock,
                                                            .file_type = 4,
                                                            .icb_flags = icb_flags,
                                                            .allocation_descriptors = allocation,
                                                            .extended_attributes = attributes,
                                                            .unique_id = fixture::kDirUniqueId}));
}

void append(std::vector<std::byte>& out, const std::vector<std::byte>& tail) {
  out.insert(out.end(), tail.begin(), tail.end());
}

// TU-83-57
TEST(MetadataCommitterTest, FreesThePreviousContentOfADirectoryThatLongDescriptorsPointAt) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  std::vector<std::byte> allocation;
  append(allocation, image::encode_long_ad(2048, 0, 10, fixture::kMetadataReference));
  append(allocation, image::encode_long_ad(2048, 2, 11, fixture::kMetadataReference));
  append(allocation, image::encode_long_ad(2048, 0, 12, fixture::kPhysicalReference));
  append(allocation, image::encode_long_ad(2048, 1, 13, fixture::kMetadataReference));
  ASSERT_TRUE(rewrite_directory(prepared, 1, allocation));
  ASSERT_TRUE(prepared.volume.mark_metadata_used(14));
  prepared.mounted = prepared.volume.mount();
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& metadata = session.committer.free_space().metadata;
  EXPECT_TRUE(is_free(metadata, 10));
  EXPECT_FALSE(is_free(metadata, 11));
  EXPECT_FALSE(is_free(metadata, 12));
  EXPECT_TRUE(is_free(metadata, 13));
}

// TU-83-58
TEST(MetadataCommitterTest, FreesThePreviousContentOfADirectoryThatShortDescriptorsPointAt) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(rewrite_directory(prepared, 0, image::encode_short_ad(4096, 0, 10)));
  ASSERT_TRUE(prepared.volume.mark_metadata_used(12));
  prepared.mounted = prepared.volume.mount();
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& metadata = session.committer.free_space().metadata;
  EXPECT_TRUE(is_free(metadata, 10));
  EXPECT_TRUE(is_free(metadata, 11));
}

// TU-83-59
TEST(MetadataCommitterTest, FailsWhenADirectoryFileEntryHasNoRoomForItsExtent) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(rewrite_directory(prepared, 3, {}, std::vector<std::byte>(1820)));
  Session session(prepared.volume, *prepared.mounted);
  const std::uint64_t free_before = session.committer.free_space().metadata.free_blocks();

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
  EXPECT_EQ(session.committer.free_space().metadata.free_blocks(), free_before);
}

// 60 件のファイルを足して、ルートの内容が File Entry に収まらないボリュームの、ファイルの名前を
// すべて変える要求。
CommitRequest large_root_request(const MountedVolume& mounted) {
  CommitRequest request = full_request();
  DirectoryRewrite& root = request.directories.front();
  root.icb = mounted.tree.root()->icb();
  root.parent = root.icb;
  request.directories[1].parent = root.icb;
  request.next_unique_id = fixture::kNextUniqueId + 60;
  for (std::uint32_t index = 0; index < 60; ++index) {
    // 名前をすべて変えるので、どのブロックも変わり、内容の全体を書き直す。
    std::string name = WritableVolume::extra_name(index);
    name.front() = 'g';
    root.entries.push_back(
        DirectoryRecord{.name = name,
                        .icb = metadata_block(fixture::kInnerBlock + 1 + index),
                        .unique_id = static_cast<std::uint32_t>(fixture::kNextUniqueId + index),
                        .is_directory = false,
                        .is_hidden = false,
                        .created = std::nullopt});
  }
  return request;
}

// TU-83-60
TEST(MetadataCommitterTest, RecordsADirectoryWhoseContentDoesNotFitInItsFileEntry) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, 60);
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_EQ(prepared.mounted->failures, 0U);
  const CommitRequest request = large_root_request(*prepared.mounted);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
  EXPECT_EQ(after->tree.root()->icb(), metadata_block(fixture::kRootBlock));
  // 置き換えた内容 (ブロック 65・66) は空きに戻る。
  EXPECT_TRUE(is_free(session.committer.free_space().metadata, 65));
  EXPECT_TRUE(is_free(session.committer.free_space().metadata, 66));
}

VolumeLayout layout_with_partitions(bool has_integrity, bool has_bitmap_file,
                                    PartitionRef physical_reference) {
  VolumeLayout layout;
  if (has_integrity) {
    layout.integrity = LvidState{};
    layout.integrity->location = 64;
  }
  PartitionEntry physical;
  physical.reference_number = physical_reference;
  physical.starting_location = 288;
  physical.unallocated_space_bitmap_block = 5;
  PartitionEntry metadata;
  metadata.reference_number = 1;
  metadata.kind = PartitionMapKind::kMetadata;
  MetadataPartitionMapPayload payload;
  payload.metadata_file_icb =
      LogicalBlockAddress{.logical_block_number = 96, .partition_reference_number = 0};
  payload.metadata_mirror_file_icb =
      LogicalBlockAddress{.logical_block_number = 97, .partition_reference_number = 0};
  if (has_bitmap_file) {
    payload.metadata_bitmap_file_icb =
        LogicalBlockAddress{.logical_block_number = 98, .partition_reference_number = 0};
  }
  metadata.metadata_payload = payload;
  layout.partitions = {physical, metadata};
  layout.file_set_location =
      LogicalBlockAddress{.logical_block_number = 0, .partition_reference_number = 1};
  return layout;
}

// TU-83-61
TEST(CommitTargetsTest, CollectsTheLocationsOfAWritableVolume) {
  // When
  const std::optional<CommitTargets> targets =
      commit_targets_of(layout_with_partitions(true, true, 0), 1000);

  // Then
  ASSERT_TRUE(targets.has_value());
  EXPECT_EQ(targets->integrity_lba, 64U);
  EXPECT_EQ(targets->partition_start, 288U);
  EXPECT_EQ(targets->physical_reference, 0U);
  EXPECT_EQ(targets->metadata_reference, 1U);
  EXPECT_EQ(targets->unallocated_space_bitmap_block, 5U);
  EXPECT_EQ(targets->metadata_file_block, 96U);
  EXPECT_EQ(targets->metadata_mirror_block, 97U);
  EXPECT_EQ(targets->metadata_bitmap_file_block, 98U);
  EXPECT_EQ(targets->data_start_block, 1000U);
}

// TU-83-62
TEST(CommitTargetsTest, ReturnsNothingWithoutAnIntegrityDescriptor) {
  EXPECT_FALSE(commit_targets_of(layout_with_partitions(false, true, 0), 0).has_value());
}

// TU-83-63
TEST(CommitTargetsTest, ReturnsNothingWithoutAMetadataBitmapFile) {
  EXPECT_FALSE(commit_targets_of(layout_with_partitions(true, false, 0), 0).has_value());
}

// TU-83-64
TEST(CommitTargetsTest, ReturnsNothingWithoutThePhysicalPartitionOfTheMetadataFile) {
  EXPECT_FALSE(commit_targets_of(layout_with_partitions(true, true, 7), 0).has_value());
}

// TU-83-65
TEST(CommitTargetsTest, ReturnsNothingWithoutAMetadataPartition) {
  VolumeLayout layout = layout_with_partitions(true, true, 0);
  layout.partitions.pop_back();

  EXPECT_FALSE(commit_targets_of(layout, 0).has_value());
}

// TU-83-66
TEST(MetadataCommitterTest, RecordsADirectoryThatNeedsASecondRunOfEccBlocks) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  DirectoryRecord link = request.directories.front().entries.back();
  for (std::uint32_t index = 0; index < 1500; ++index) {
    link.name = "link" + std::to_string(index);
    request.directories.front().entries.push_back(link);
  }

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 1502U);
}

// TU-83-67
TEST(MetadataCommitterTest, ReusesTheEccBlocksOfEarlierGenerations) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<void> first = session.commit(full_request());
  ASSERT_EQ(first.error_if_failed(), nullptr);
  const std::uint64_t free_after_first = session.committer.free_space().metadata.free_ecc_blocks();

  // When
  const Result<void> second = session.commit(full_request());
  ASSERT_EQ(second.error_if_failed(), nullptr);
  const Result<void> third = session.commit(full_request());

  // Then
  ASSERT_EQ(third.error_if_failed(), nullptr);
  EXPECT_EQ(session.committer.free_space().metadata.free_ecc_blocks(), free_after_first);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(after->free_space->metadata.free_ecc_blocks(), free_after_first);
}

// Metadata File と Mirror の Extended File Entry の、Allocation Descriptor の領域。
std::vector<std::byte> allocation_area(Prepared& prepared, std::uint32_t entry_block) {
  const std::vector<std::byte> entry = metadata_file_entry(prepared, entry_block);
  const std::uint32_t length = le32_of(entry, kEntryAllocationLengthOffset);
  const auto first =
      entry.begin() + kEntryAllocationOffset +
      static_cast<std::ptrdiff_t>(le32_of(entry, kEntryExtendedAttributesLengthOffset));
  return {first, first + length};
}

// 1 回目の記録が伸ばす途中で失敗した後、同じ `MetadataCommitter` でもう一度記録する。
ErrorCode commit_again_after(Prepared& prepared, const InjectionRule& rule) {
  prepared.fill_metadata();
  prepared.volume.device().add_injection_rule(rule);
  Session session(prepared.volume, *prepared.mounted);
  const ErrorCode first = code_of(session.commit(external_request()));
  EXPECT_EQ(first, ErrorCode::kDeviceIo);
  return code_of(session.commit(external_request()));
}

// TU-83-68
TEST(MetadataCommitterTest, RefusesToRecordAfterTheMirrorEntryOfAnExtensionWasNotWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When
  const ErrorCode second = commit_again_after(
      prepared,
      fail_times(kWrite12, ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block), 0,
                 2));

  // Then
  EXPECT_EQ(second, ErrorCode::kReadOnly);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->icb(), metadata_block(fixture::kRootBlock));
}

// TU-83-69
TEST(MetadataCommitterTest,
     RefusesToRecordAfterTheUnallocatedSpaceBitmapOfAnExtensionWasNotWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());

  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When
  const ErrorCode second = commit_again_after(
      prepared,
      fail_times(kWrite12,
                 ecc_of(fixture::kPartitionStartLba + targets.unallocated_space_bitmap_block), 0,
                 2));

  // Then
  EXPECT_EQ(second, ErrorCode::kReadOnly);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->icb(), metadata_block(fixture::kRootBlock));
}

// Mirror の Extended File Entry の Allocation Descriptor を消し、空き領域を Mirror を作り直す
// としたボリューム。
bool drop_mirror_extents(Prepared& prepared) {
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.mounted->free_space->should_rebuild_metadata_copy = true;
  return prepared.volume.patch(fixture::kPartitionStartLba + targets.metadata_mirror_block,
                               kEntryAllocationLengthOffset, 0, 4);
}

// TU-83-70
TEST(MetadataCommitterTest, AlignsTheMirrorWithTheMetadataFileBeforeAllocating) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(allocation_area(prepared, targets.metadata_mirror_block),
            allocation_area(prepared, targets.metadata_file_block));
}

// TU-83-71
TEST(MetadataCommitterTest, CopiesTheMetadataFileExtentsToTheMirrorAfterARemount) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  ASSERT_EQ(
      extend_with(
          prepared,
          fail_times(kWrite12, ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block),
                     0, 2)),
      ErrorCode::kDeviceIo);
  prepared.mounted = prepared.volume.mount();
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(prepared.mounted->free_space.has_value());
  prepared.fill_metadata();
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(allocation_area(prepared, targets.metadata_mirror_block),
            allocation_area(prepared, targets.metadata_file_block));
}

// TU-83-72
TEST(MetadataCommitterTest, ReturnsTheSenseOfTheWriteThatFailed) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.volume.device().add_injection_rule(fail_times(
      kWrite12, ecc_of(fixture::kPartitionStartLba + targets.metadata_file_block), 1, 2));
  prepared.fill_metadata();
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  const Error* error = committed.error_if_failed();
  ASSERT_NE(error, nullptr);
  ASSERT_TRUE(error->sense.has_value());
  EXPECT_EQ(error->sense->asc, 0x0C);
}

// TU-83-73
TEST(MetadataCommitterTest, FailsWhenTheSourceEntryCannotBeReadForTheRebuild) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.volume.device().add_injection_rule(
      fail_once(kRead10, fixture::kPartitionStartLba + targets.metadata_file_block));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-74
TEST(MetadataCommitterTest, DoesNotReadTheMirrorOnEveryCommit) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);
  const Result<void> first = session.commit(full_request());
  ASSERT_EQ(first.error_if_failed(), nullptr);
  prepared.volume.device().add_injection_rule(
      fail_once(kRead10, fixture::kPartitionStartLba + targets.metadata_mirror_block));

  // When
  const Result<void> second = session.commit(full_request());

  // Then
  EXPECT_EQ(second.error_if_failed(), nullptr);
}

// TU-83-75
TEST(MetadataCommitterTest, FailsWhenTheRebuiltEntryCannotBeSynchronized) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.volume.device().add_injection_rule(fail_times(kSynchronizeCache, std::nullopt, 1, 3));
  prepared.volume.device().add_injection_rule(fail_times(
      kRead10, ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block), 1, 1));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-76
TEST(MetadataCommitterTest, FailsWhenTheMirrorEntryOfAnExtensionIsNotSynchronized) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());

  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.volume.device().add_injection_rule(fail_times(
      kRead10, ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block), 1, 1));

  // When / Then
  EXPECT_EQ(extend_with(prepared, fail_times(kSynchronizeCache, std::nullopt, 5, 3)),
            ErrorCode::kDeviceIo);
}

// TU-83-77
TEST(MetadataCommitterTest, FailsWhenTheRebuiltEntryCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.volume.device().add_injection_rule(fail_times(
      kWrite12, ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block), 0, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-78
TEST(MetadataCommitterTest, KeepsRecordingAfterTheExtensionCouldNotBeAllocated) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  FreeSpaceMap& physical = prepared.mounted->free_space->physical;
  physical =
      FreeSpaceMap({}, physical.block_count(), {physical.spans().begin(), physical.spans().end()});
  Session session(prepared.volume, *prepared.mounted);
  ASSERT_EQ(code_of(session.commit(external_request())), ErrorCode::kNoSpace);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-79
TEST(MetadataCommitterTest, FailsWhenTheMetadataFileEntryCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When / Then
  EXPECT_EQ(
      extend_with(
          prepared,
          fail_times(kWrite12, ecc_of(fixture::kPartitionStartLba + targets.metadata_file_block), 1,
                     2)),
      ErrorCode::kDeviceIo);
}

// TU-83-80
TEST(MetadataCommitterTest, RebuildsTheCopyAgainAfterAFailedRebuild) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.volume.device().add_injection_rule(fail_times(
      kWrite12, ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block), 0, 2));
  Session session(prepared.volume, *prepared.mounted);
  ASSERT_EQ(code_of(session.commit(full_request())), ErrorCode::kDeviceIo);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(allocation_area(prepared, targets.metadata_mirror_block),
            allocation_area(prepared, targets.metadata_file_block));
}

// TU-83-81
TEST(MetadataCommitterTest, RebuildsTheMetadataFileEntryFromTheMirror) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const Lba file_lba = fixture::kPartitionStartLba + targets.metadata_file_block;
  std::vector<std::byte> broken = prepared.volume.read_lba(file_lba);
  constexpr std::size_t kTagChecksumOffset = 4;
  broken[kTagChecksumOffset] ^= std::byte{0xFF};
  ASSERT_TRUE(prepared.volume.write_lba(file_lba, broken));
  prepared.mounted->free_space->metadata_source = MetadataEntry::kMirror;
  prepared.mounted->free_space->should_rebuild_metadata_copy = true;
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> entry = prepared.volume.read_lba(file_lba);
  const Result<std::unique_ptr<Descriptor>> parsed =
      DescriptorFactory::parse(entry, targets.metadata_file_block);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  constexpr std::size_t kFileTypeOffset = 27;
  EXPECT_EQ(std::to_integer<unsigned>(entry[kFileTypeOffset]), 250U);
  EXPECT_EQ(allocation_area(prepared, targets.metadata_file_block),
            allocation_area(prepared, targets.metadata_mirror_block));
}

// TU-83-82
TEST(MetadataCommitterTest, RebuildsTheMirrorEntryWithItsOwnFileTypeAndLocation) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kPartitionStartLba + targets.metadata_mirror_block);
  const Result<std::unique_ptr<Descriptor>> parsed =
      DescriptorFactory::parse(entry, targets.metadata_mirror_block);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  constexpr std::size_t kFileTypeOffset = 27;
  EXPECT_EQ(std::to_integer<unsigned>(entry[kFileTypeOffset]), 251U);
}

// File Entry を含む ECC ブロックへの書き込みを 2 回失敗させる。
void fail_in_place_writes(Prepared& prepared) {
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kEntryEccLba, 0, 2));
}

// TU-83-83
TEST(MetadataCommitterTest, RefusesToRecordAfterTheEntriesCouldNotBeSwitched) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fail_in_place_writes(prepared);
  Session session(prepared.volume, *prepared.mounted);
  ASSERT_EQ(code_of(session.commit(full_request())), ErrorCode::kDeviceIo);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kReadOnly);
}

// TU-83-85
TEST(MetadataCommitterTest, LogsTheEccBlockThatCouldNotBeSwitched) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  prepared.volume.logger().add_sink(std::move(sink));
  fail_in_place_writes(prepared);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  bool is_logged = false;
  for (const std::string& record : records.records()) {
    is_logged = is_logged || record.find(std::to_string(kEntryEccLba)) != std::string::npos;
  }
  EXPECT_TRUE(is_logged);
}

// TU-83-93
TEST(MetadataCommitterTest, FailsWhenTheEccBlockCannotBeReadBack) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fail_in_place_writes(prepared);
  prepared.volume.device().add_injection_rule(fail_times(kRead10, kEntryEccLba, 1, 1));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-84
TEST(MetadataCommitterTest, WritesTheIntegrityDescriptorAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_once(kWrite12, fixture::kIntegrityLba));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Result<void> closed = session.close();
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->integrity_type, 1U);
}

// TU-83-86
TEST(MetadataCommitterTest, WritesTheBitmapAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(
      fail_once(kWrite12, ecc_of(prepared.mounted->free_space->metadata_bitmap_lba)));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(after->free_space->metadata.to_bitmap(),
            session.committer.free_space().metadata.to_bitmap());
}

// Metadata File を伸ばす記録で、`lba` を含む ECC ブロックへの `skip_count` 回目の後の
// 書き込みを 1 回失敗させ、読み直す。
std::optional<MountedVolume> extend_after_one_failed_write(Prepared& prepared, Lba lba,
                                                           std::uint32_t skip_count) {
  prepared.fill_metadata();
  prepared.volume.device().add_injection_rule(fail_once(kWrite12, ecc_of(lba), skip_count));
  Session session(prepared.volume, *prepared.mounted);
  const Result<void> committed = session.commit(external_request());
  EXPECT_EQ(committed.error_if_failed(), nullptr);
  return prepared.volume.mount();
}

// TU-83-87
TEST(MetadataCommitterTest, WritesTheUnallocatedSpaceBitmapAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When
  const std::optional<MountedVolume> after = extend_after_one_failed_write(
      prepared, fixture::kPartitionStartLba + targets.unallocated_space_bitmap_block, 0);

  // Then
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

// TU-83-88
TEST(MetadataCommitterTest, WritesTheBitmapFileEntryAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When
  const std::optional<MountedVolume> after = extend_after_one_failed_write(
      prepared, fixture::kPartitionStartLba + targets.metadata_bitmap_file_block, 0);

  // Then
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

// TU-83-89
TEST(MetadataCommitterTest, WritesTheMetadataFileEntryAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When
  const std::optional<MountedVolume> after = extend_after_one_failed_write(
      prepared, fixture::kPartitionStartLba + targets.metadata_file_block, 1);

  // Then
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

// TU-83-90
TEST(MetadataCommitterTest, WritesTheMirrorEntryAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  // When
  const std::optional<MountedVolume> after = extend_after_one_failed_write(
      prepared, fixture::kPartitionStartLba + targets.metadata_mirror_block, 0);

  // Then
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

// TU-83-91
TEST(MetadataCommitterTest, WritesTheRebuiltEntryAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  prepared.volume.device().add_injection_rule(
      fail_once(kWrite12, ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block)));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(allocation_area(prepared, targets.metadata_mirror_block),
            allocation_area(prepared, targets.metadata_file_block));
}

// TU-83-92
TEST(MetadataCommitterTest,
     SucceedsWhenTheIntegrityDescriptorWasWrittenDespiteFailedSynchronizations) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.device().add_injection_rule(fail_times(kSynchronizeCache, std::nullopt, 0, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Result<void> closed = session.close();
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->integrity_type, 1U);
}

// TU-83-94
TEST(MetadataCommitterTest, PlacesTwoOutsideContentsInOneEccBlock) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  CommitRequest request = external_request();
  DirectoryRecord link = request.directories[1].entries.back();
  for (std::uint32_t index = 0; index < 60; ++index) {
    link.name = "link" + std::to_string(index);
    request.directories[1].entries.push_back(link);
  }
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
  const Node* directory = after->tree.node(fixture::kDirUniqueId + 2);
  ASSERT_NE(directory, nullptr);
  EXPECT_EQ(directory->children().size(), 61U);
  EXPECT_FALSE(is_free(session.committer.free_space().metadata, 32));
  EXPECT_TRUE(is_free(session.committer.free_space().metadata, 64));
}

constexpr AllocationWindow kDataRange{.first_block = fixture::kDataStartBlock,
                                      .end_block = 0xFFFFFFFF,
                                      .direction = AllocationDirection::kForward};

std::vector<std::byte> pattern_of(std::size_t length, std::uint8_t seed) {
  std::vector<std::byte> data(length);
  for (std::size_t index = 0; index < length; ++index) {
    data[index] = static_cast<std::byte>((index * 7 + seed) & 0xFFU);
  }
  return data;
}

// データの範囲の空きの ECC ブロックを 1 つずつ割り当て、その先頭のブロックを返す。
std::vector<std::uint32_t> take_data_range(FreeSpaceMap& map) {
  std::vector<std::uint32_t> taken;
  for (std::optional<std::uint32_t> block = map.allocate(1, 0, kDataRange); block.has_value();
       block = map.allocate(1, 0, kDataRange)) {
    taken.push_back(*block);
  }
  return taken;
}

FileExtent recorded_extent(std::uint64_t file_offset, std::uint64_t length, std::uint32_t block) {
  return FileExtent{
      .file_offset = file_offset,
      .length = length,
      .location = LogicalBlockAddress{.logical_block_number = block,
                                      .partition_reference_number = fixture::kPhysicalReference},
      .kind = ExtentKind::kRecorded};
}

// file だけを書き直す要求。
// 記録済みのエクステントのブロックを、割り当てたデータとして入れる。
CommitRequest file_request(std::vector<FileExtent> extents, std::uint64_t length,
                           std::vector<BlockRange> released = {}) {
  CommitRequest request;
  for (const FileExtent& extent : extents) {
    if (extent.kind == ExtentKind::kRecorded) {
      request.allocated_data.push_back(BlockRange{
          .first_block = extent.location.logical_block_number,
          .block_count = static_cast<std::uint32_t>((extent.length + kLogicalBlockSize - 1) /
                                                    kLogicalBlockSize)});
    }
  }
  request.files.push_back(FileRewrite{.icb = metadata_block(fixture::kFileBlock),
                                      .extents = std::move(extents),
                                      .information_length = length,
                                      .released = std::move(released),
                                      .times = Timestamps{},
                                      .owner = std::nullopt,
                                      .created = std::nullopt,
                                      .link_count = std::nullopt});
  request.next_unique_id = fixture::kNextUniqueId;
  request.file_count = 2;
  request.directory_count = 2;
  return request;
}

// 割り当てて書いた run の列。
std::vector<DataRun> written_runs(Session& session, std::uint32_t ecc_blocks, std::uint8_t seed) {
  Result<std::vector<DataRun>> allocated = session.committer.allocate_data(ecc_blocks);
  std::vector<DataRun>* runs = allocated.value_or_null();
  if (runs == nullptr) {
    return {};
  }
  DeviceSession device = session.volume.lock().begin_session("write-data");
  const Result<void> written = session.committer.write_data(
      device, *runs, pattern_of(std::size_t{ecc_blocks} * kEccBlockSize, seed));
  if (written.error_if_failed() != nullptr) {
    return {};
  }
  return *runs;
}

// 自分の DeviceSession
// でデータを書く。返る前にセッションを閉じる（読み直すときにロックを取るため）。
Result<void> write_through(Session& session, const std::vector<DataRun>& runs,
                           const std::vector<std::byte>& image) {
  DeviceSession device = session.volume.lock().begin_session("write-data");
  return session.committer.write_data(device, runs, image);
}

Lba physical_lba(const Session& session, std::uint32_t block) {
  return session.committer.free_space().physical.lba_of(block).value_or(0);
}

// TU-83-95
TEST(MetadataCommitterTest, AllocatesContiguousDataBlocksInTheDataRange) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(5);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun>& runs = *allocated.value_or_null();
  ASSERT_EQ(runs.size(), 1U);
  EXPECT_EQ(runs[0].ecc_blocks, 5U);
  EXPECT_GE(runs[0].first_block, fixture::kDataStartBlock);
  EXPECT_FALSE(is_free(session.committer.free_space().physical, runs[0].first_block));
}

// TU-83-96
TEST(MetadataCommitterTest, AllocatesSingleEccBlocksWhenTheDataRangeIsFragmented) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  FreeSpaceMap& physical = prepared.mounted->free_space->physical;
  const std::vector<std::uint32_t> taken = take_data_range(physical);
  ASSERT_GE(taken.size(), 4U);
  for (std::size_t index = 0; index < taken.size(); index += 2) {
    physical.release(taken[index], kLogicalBlocksPerEccBlock);
  }
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(2);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun>& runs = *allocated.value_or_null();
  ASSERT_EQ(runs.size(), 2U);
  EXPECT_EQ(runs[0].ecc_blocks, 1U);
  EXPECT_EQ(runs[1].ecc_blocks, 1U);
  EXPECT_GE(runs[0].first_block, fixture::kDataStartBlock);
  EXPECT_GE(runs[1].first_block, fixture::kDataStartBlock);
}

// TU-83-97
TEST(MetadataCommitterTest, AllocatesFromTheTailOfTheMetadataRangeWhenTheDataRangeIsFull) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_FALSE(take_data_range(prepared.mounted->free_space->physical).empty());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(1);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  ASSERT_EQ(allocated.value_or_null()->size(), 1U);
  EXPECT_LT(allocated.value_or_null()->front().first_block, fixture::kDataStartBlock);
}

// TU-83-98
TEST(MetadataCommitterTest, FailsWhenThereIsNoSpaceForData) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::uint64_t free_before = session.committer.free_space().physical.free_ecc_blocks();

  // When
  const Result<std::vector<DataRun>> allocated =
      session.committer.allocate_data(static_cast<std::uint32_t>(free_before + 1));

  // Then
  const Error* error = allocated.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoSpace);
  EXPECT_EQ(session.committer.free_space().physical.free_ecc_blocks(), free_before);
}

// TU-83-99
TEST(MetadataCommitterTest, RefusesDataAfterRecordingStopped) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x11);
  ASSERT_EQ(runs.size(), 1U);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kEntryEccLba, 0, 2));
  ASSERT_EQ(code_of(session.commit(full_request())), ErrorCode::kDeviceIo);
  const std::uint64_t free_before = session.committer.free_space().physical.free_ecc_blocks();

  // When
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(1);
  const Result<void> written = write_through(session, runs, pattern_of(kEccBlockSize, 0x22));
  session.committer.discard_data(runs);

  // Then
  ASSERT_NE(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(allocated.error_if_failed()->code, ErrorCode::kReadOnly);
  EXPECT_EQ(code_of(written), ErrorCode::kReadOnly);
  EXPECT_EQ(session.committer.free_space().physical.free_ecc_blocks(), free_before);
}

// TU-83-100
TEST(MetadataCommitterTest, WritesDataLongerThanTheTransferLimit) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(5);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun> runs = *allocated.value_or_null();
  const std::vector<std::byte> image = pattern_of(std::size_t{5} * kEccBlockSize, 0x33);

  // When
  const Result<void> written = write_through(session, runs, image);

  // Then
  ASSERT_EQ(written.error_if_failed(), nullptr);
  const Lba first = physical_lba(session, runs[0].first_block);
  EXPECT_EQ(prepared.volume.read_lba(first),
            std::vector<std::byte>(image.begin(), image.begin() + kLogicalBlockSize));
  EXPECT_EQ(prepared.volume.read_lba(first + (Lba{5} * kLogicalBlocksPerEccBlock) - 1),
            std::vector<std::byte>(image.end() - kLogicalBlockSize, image.end()));
}

// TU-83-326
TEST(MetadataCommitterTest, WritesDataWithoutSynchronizingTheCache) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(5);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun> runs = *allocated.value_or_null();
  const std::vector<std::byte> image = pattern_of(std::size_t{5} * kEccBlockSize, 0x35);
  prepared.volume.device().add_injection_rule(fail_times(kSynchronizeCache, std::nullopt, 0, 100));
  prepared.volume.device().add_injection_rule(fail_times(kRead10, std::nullopt, 0, 100));

  // When
  const Result<void> written = write_through(session, runs, image);

  // Then
  EXPECT_EQ(written.error_if_failed(), nullptr);
}

// TU-83-101
TEST(MetadataCommitterTest, RecordsDataAgainWhenTheFirstWriteFails) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(5);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun> runs = *allocated.value_or_null();
  const Lba first = physical_lba(session, runs[0].first_block);
  prepared.volume.device().add_injection_rule(fail_once(kWrite12, first));
  const std::vector<std::byte> image = pattern_of(std::size_t{5} * kEccBlockSize, 0x44);

  // When
  const Result<void> written = write_through(session, runs, image);

  // Then
  ASSERT_EQ(written.error_if_failed(), nullptr);
  EXPECT_EQ(prepared.volume.read_lba(first),
            std::vector<std::byte>(image.begin(), image.begin() + kLogicalBlockSize));
}

// TU-83-102
TEST(MetadataCommitterTest, FailsWhenDataCannotBeRecorded) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(5);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun> runs = *allocated.value_or_null();
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, physical_lba(session, runs[0].first_block), 0, 3));

  // When
  const Result<void> written =
      write_through(session, runs, pattern_of(std::size_t{5} * kEccBlockSize, 0x55));

  // Then
  EXPECT_EQ(code_of(written), ErrorCode::kDeviceIo);
}

// TU-83-103
TEST(MetadataCommitterTest, ReturnsDiscardedDataBlocksToFreeSpace) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(1);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun> runs = *allocated.value_or_null();

  // When
  session.committer.discard_data(runs);

  // Then
  EXPECT_TRUE(is_free(session.committer.free_space().physical, runs[0].first_block));
}

// TU-83-104
TEST(MetadataCommitterTest, RewritesTheAllocationDescriptorsOfAFile) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 2, 0x66);
  ASSERT_EQ(runs.size(), 1U);

  // When
  const Result<void> committed =
      session.commit(file_request({recorded_extent(0, 70000, runs[0].first_block)}, 70000));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* file = after->tree.node(fixture::kFileUniqueId + 2);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file->attr().size, 70000U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&file->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 1U);
  EXPECT_EQ(extents->front().location.logical_block_number, runs[0].first_block);
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_FALSE(is_free(after->free_space->physical, runs[0].first_block));
}

// TU-83-105
TEST(MetadataCommitterTest, ReleasesTheReplacedDataBlocks) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> before = written_runs(session, 2, 0x77);
  ASSERT_EQ(before.size(), 1U);
  const Result<void> first_commit =
      session.commit(file_request({recorded_extent(0, 70000, before[0].first_block)}, 70000));
  ASSERT_EQ(first_commit.error_if_failed(), nullptr);
  const std::vector<DataRun> after_runs = written_runs(session, 1, 0x78);
  ASSERT_EQ(after_runs.size(), 1U);

  // When
  const Result<void> committed =
      session.commit(file_request({recorded_extent(0, 1000, after_runs[0].first_block)}, 1000,
                                  {BlockRange{.first_block = before[0].first_block,
                                              .block_count = 2 * kLogicalBlocksPerEccBlock}}));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(session.committer.free_space().physical, before[0].first_block));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free(after->free_space->physical, before[0].first_block));
  EXPECT_FALSE(is_free(after->free_space->physical, after_runs[0].first_block));
}

// TU-83-106
TEST(MetadataCommitterTest, KeepsTheNextUniqueIdWhenTheRequestHasNone) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::uint32_t before = le32_of(prepared.volume.read_lba(fixture::kIntegrityLba), 40);
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = dir_request();
  request.next_unique_id = std::nullopt;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(le32_of(prepared.volume.read_lba(fixture::kIntegrityLba), 40), before);
}

// TU-83-107
TEST(MetadataCommitterTest, FailsWhenNoAllocationExtentDescriptorCanBePlaced) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  FreeSpaceMap& physical = prepared.mounted->free_space->physical;
  physical =
      FreeSpaceMap({}, physical.block_count(), {physical.spans().begin(), physical.spans().end()});
  const std::vector<std::byte> entry_before =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  Session session(prepared.volume, *prepared.mounted);
  std::vector<FileExtent> extents;
  extents.reserve(200);
  for (std::uint32_t index = 0; index < 200; ++index) {
    extents.push_back(recorded_extent(std::uint64_t{index} * kLogicalBlockSize, kLogicalBlockSize,
                                      fixture::kDataStartBlock + (2 * index)));
  }

  // When
  const Result<void> committed =
      session.commit(file_request(std::move(extents), std::uint64_t{200} * kLogicalBlockSize));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock), entry_before);
}

// Unallocated Space Bitmap の先頭の LBA。
Lba unallocated_bitmap_lba(const MountedVolume& mounted) {
  const std::optional<CommitTargets> targets =
      commit_targets_of(mounted.layout, fixture::kDataStartBlock);
  return targets->partition_start + targets->unallocated_space_bitmap_block;
}

// Unallocated Space Bitmap の中で、ブロック `block` のビットを持つ論理ブロックの番号。
Lba bitmap_block_of(std::uint32_t block) {
  return (SpaceBitmapDescriptor::kHeaderSize + (block / 8)) / kLogicalBlockSize;
}

// Unallocated Space Bitmap の `index` 番目の論理ブロックの、最初のビットのブロック。
std::uint32_t first_bit_block_of(std::uint32_t index) {
  return static_cast<std::uint32_t>(
      ((std::size_t{index} * kLogicalBlockSize) - SpaceBitmapDescriptor::kHeaderSize) * 8);
}

// TU-83-108
TEST(MetadataCommitterTest, FailsWhenTheFileIcbIsOutsideTheMetadataPartition) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> integrity_before = prepared.volume.read_lba(fixture::kIntegrityLba);
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = file_request({}, 0);
  request.files[0].icb.partition_reference_number = fixture::kPhysicalReference;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kCorruptExtentList);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-83-109
TEST(MetadataCommitterTest, FailsWhenTheFileEntryCannotBeRead) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> integrity_before = prepared.volume.read_lba(fixture::kIntegrityLba);
  Session session(prepared.volume, *prepared.mounted);
  fixture::fail_reads_of(prepared.volume.device(), fixture::kMetadataLba + fixture::kFileBlock, 1);

  // When
  const Result<void> committed = session.commit(file_request({}, 0));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-83-110
TEST(MetadataCommitterTest, RecordsAFileWithAHole) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x88);
  ASSERT_EQ(runs.size(), 1U);
  const FileExtent hole{.file_offset = kEccBlockSize,
                        .length = kEccBlockSize,
                        .location = {},
                        .kind = ExtentKind::kNotAllocated};

  // When
  const Result<void> committed =
      session.commit(file_request({recorded_extent(0, kEccBlockSize, runs[0].first_block), hole},
                                  std::uint64_t{2} * kEccBlockSize));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* file = after->tree.node(fixture::kFileUniqueId + 2);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file->attr().size, std::uint64_t{2} * kEccBlockSize);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&file->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 2U);
  EXPECT_EQ(extents->at(0).kind, ExtentKind::kRecorded);
  EXPECT_EQ(extents->at(1).kind, ExtentKind::kNotAllocated);
}

// TU-83-111
TEST(MetadataCommitterTest, WritesTheReleasedBitsOfSeveralBitmapBlocks) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const Lba bitmap = unallocated_bitmap_lba(*prepared.mounted);
  const std::vector<std::byte> used(kLogicalBlockSize);
  for (const Lba index : {Lba{5}, Lba{6}, Lba{9}}) {
    ASSERT_TRUE(prepared.volume.write_lba(bitmap + index, used));
  }
  prepared.mounted = prepared.volume.mount();
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::uint32_t first = first_bit_block_of(5);
  const std::uint32_t last_of_pair = first_bit_block_of(7) - 1;
  const std::uint32_t separate = first_bit_block_of(9);
  ASSERT_FALSE(is_free(prepared.mounted->free_space->physical, first));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(file_request(
      {}, 0,
      {BlockRange{.first_block = first, .block_count = last_of_pair - first + 1},
       BlockRange{.first_block = separate, .block_count = first_bit_block_of(10) - separate}}));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free(after->free_space->physical, first));
  EXPECT_TRUE(is_free(after->free_space->physical, last_of_pair));
  EXPECT_TRUE(is_free(after->free_space->physical, separate));
}

// TU-83-112
TEST(MetadataCommitterTest, FailsWhenTheAllocatedBitsCannotBeWritten) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const Lba bitmap = unallocated_bitmap_lba(*prepared.mounted);
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x99);
  ASSERT_EQ(runs.size(), 1U);
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, ecc_of(bitmap + bitmap_block_of(runs[0].first_block)), 0, 10));

  // When
  const Result<void> committed =
      session.commit(file_request({recorded_extent(0, 1000, runs[0].first_block)}, 1000));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-113
TEST(MetadataCommitterTest, LeavesTheReleasedBitsUsedWhenTheyCannotBeWritten) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const Lba bitmap = unallocated_bitmap_lba(*prepared.mounted);
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0xAA);
  ASSERT_EQ(runs.size(), 1U);
  const Result<void> first_commit =
      session.commit(file_request({recorded_extent(0, 1000, runs[0].first_block)}, 1000));
  ASSERT_EQ(first_commit.error_if_failed(), nullptr);
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, ecc_of(bitmap + bitmap_block_of(runs[0].first_block)), 0, 10));

  // When
  const Result<void> committed = session.commit(file_request(
      {}, 0,
      {BlockRange{.first_block = runs[0].first_block, .block_count = kLogicalBlocksPerEccBlock}}));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(session.committer.free_space().physical, runs[0].first_block));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_FALSE(is_free(after->free_space->physical, runs[0].first_block));
}

std::uint32_t u32_at(std::span<const std::byte> data, std::size_t offset) {
  return std::to_integer<std::uint32_t>(data[offset]) |
         (std::to_integer<std::uint32_t>(data[offset + 1]) << 8U) |
         (std::to_integer<std::uint32_t>(data[offset + 2]) << 16U) |
         (std::to_integer<std::uint32_t>(data[offset + 3]) << 24U);
}

std::uint32_t last_long_ad_block(std::span<const std::byte> entry) {
  constexpr std::size_t kExtendedAttributesLengthOffset = 208;
  constexpr std::size_t kAllocationLengthOffset = 212;
  constexpr std::size_t kHead = 216;
  constexpr std::size_t kLongAd = 16;
  const std::size_t start = kHead + u32_at(entry, kExtendedAttributesLengthOffset);
  return u32_at(entry, start + u32_at(entry, kAllocationLengthOffset) - kLongAd + 4);
}

// TU-83-114
TEST(MetadataCommitterTest, RewritesAFileEntryWithAllocationExtentDescriptors) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::optional<std::uint32_t> taken =
      prepared.mounted->free_space->metadata.allocate(1, 1, kEverywhere);
  ASSERT_TRUE(taken.has_value());
  const std::uint32_t aed_block = *taken;
  const std::vector<std::byte> in_aed = image::encode_short_ad(kLogicalBlockSize, 1, 0);
  ASSERT_TRUE(prepared.volume.write_lba(
      fixture::kMetadataLba + aed_block,
      image::build_allocation_extent_descriptor(aed_block, fixture::kFileBlock, in_aed, false)));
  const std::vector<std::byte> descriptors =
      image::encode_short_ad(kLogicalBlockSize, 3, aed_block);
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = fixture::kFileBlock,
                                        .file_type = 5,
                                        .icb_flags = 0,
                                        .information_length = kLogicalBlockSize,
                                        .allocation_descriptors = descriptors,
                                        .permissions = image::kAllPermissionsGranted,
                                        .unique_id = fixture::kFileUniqueId});
  ASSERT_TRUE(prepared.volume.write_lba(fixture::kMetadataLba + fixture::kFileBlock, entry));
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0xAB);
  ASSERT_EQ(runs.size(), 1U);

  // When
  const Result<void> committed =
      session.commit(file_request({recorded_extent(0, 1000, runs[0].first_block)}, 1000));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(session.committer.free_space().metadata, aed_block));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(
      &after->tree.node(fixture::kFileUniqueId + 2)->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 1U);
  EXPECT_EQ(extents->front().location.logical_block_number, runs[0].first_block);
}

// TU-83-115
TEST(MetadataCommitterTest, ContinuesManyExtentsInAllocationExtentDescriptors) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  constexpr std::uint32_t kExtents = 400;
  const std::vector<DataRun> runs = written_runs(session, 25, 0xAC);
  ASSERT_EQ(runs.size(), 1U);
  std::vector<FileExtent> extents;
  extents.reserve(kExtents);
  for (std::uint32_t index = 0; index < kExtents; ++index) {
    extents.push_back(recorded_extent(std::uint64_t{index} * kLogicalBlockSize, kLogicalBlockSize,
                                      runs[0].first_block + (2 * index)));
  }

  // When
  const Result<void> committed =
      session.commit(file_request(extents, std::uint64_t{kExtents} * kLogicalBlockSize));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const auto* read_back = std::get_if<std::vector<FileExtent>>(
      &after->tree.node(fixture::kFileUniqueId + 2)->content());
  ASSERT_NE(read_back, nullptr);
  ASSERT_EQ(read_back->size(), kExtents);
  EXPECT_EQ(read_back->back().location.logical_block_number,
            runs[0].first_block + (2 * (kExtents - 1)));
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  const std::uint32_t continuation = last_long_ad_block(entry);
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_FALSE(is_free(after->free_space->metadata, continuation));
}

// TU-83-116
TEST(MetadataCommitterTest, RefusesAContinuationOutsideTheMetadataPartition) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> descriptors = image::encode_long_ad(
      kLogicalBlockSize, 3, fixture::kDataStartBlock, fixture::kPhysicalReference);
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = fixture::kFileBlock,
                                        .file_type = 5,
                                        .icb_flags = 1,
                                        .information_length = kLogicalBlockSize,
                                        .allocation_descriptors = descriptors,
                                        .permissions = image::kAllPermissionsGranted,
                                        .unique_id = fixture::kFileUniqueId});
  ASSERT_TRUE(prepared.volume.write_lba(fixture::kMetadataLba + fixture::kFileBlock, entry));
  const std::vector<std::byte> integrity_before = prepared.volume.read_lba(fixture::kIntegrityLba);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(file_request({}, 0));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-83-117
TEST(MetadataCommitterTest, FailsWhenNoAllocationDescriptorFitsInTheFileEntry) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> attributes(1824);
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = fixture::kFileBlock,
                                        .file_type = 5,
                                        .icb_flags = 1,
                                        .information_length = 0,
                                        .allocation_descriptors = {},
                                        .permissions = image::kAllPermissionsGranted,
                                        .extended_attributes = attributes,
                                        .unique_id = fixture::kFileUniqueId});
  ASSERT_TRUE(prepared.volume.write_lba(fixture::kMetadataLba + fixture::kFileBlock, entry));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(file_request(
      {recorded_extent(0, kLogicalBlockSize, fixture::kDataStartBlock),
       recorded_extent(kLogicalBlockSize, kLogicalBlockSize, fixture::kDataStartBlock + 64)},
      std::uint64_t{2} * kLogicalBlockSize));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock), entry);
}

Result<void> committed_with_a_continuation_to(Prepared& prepared, std::uint32_t block,
                                              std::uint16_t reference) {
  const std::vector<std::byte> descriptors =
      image::encode_long_ad(kLogicalBlockSize, 3, block, reference);
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = fixture::kFileBlock,
                                        .file_type = 5,
                                        .icb_flags = 1,
                                        .information_length = kLogicalBlockSize,
                                        .allocation_descriptors = descriptors,
                                        .permissions = image::kAllPermissionsGranted,
                                        .unique_id = fixture::kFileUniqueId});
  if (!prepared.volume.write_lba(fixture::kMetadataLba + fixture::kFileBlock, entry)) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the file entry could not be written"};
  }
  Session session(prepared.volume, *prepared.mounted);
  return session.commit(file_request({}, 0));
}

// TU-83-118
TEST(MetadataCommitterTest, RefusesAChainOfAllocationExtentDescriptorsThatDoesNotEnd) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::optional<std::uint32_t> taken =
      prepared.mounted->free_space->metadata.allocate(1, 1, kEverywhere);
  ASSERT_TRUE(taken.has_value());
  const std::vector<std::byte> to_itself =
      image::encode_long_ad(kLogicalBlockSize, 3, *taken, fixture::kMetadataReference);
  ASSERT_TRUE(prepared.volume.write_lba(
      fixture::kMetadataLba + *taken,
      image::build_allocation_extent_descriptor(*taken, fixture::kFileBlock, to_itself)));
  const std::vector<std::byte> integrity_before = prepared.volume.read_lba(fixture::kIntegrityLba);

  // When
  const Result<void> committed =
      committed_with_a_continuation_to(prepared, *taken, fixture::kMetadataReference);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-83-119
TEST(MetadataCommitterTest, FailsWhenTheContinuationIsOutsideTheMetadataFile) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> integrity_before = prepared.volume.read_lba(fixture::kIntegrityLba);

  // When
  const Result<void> committed =
      committed_with_a_continuation_to(prepared, 0x00FFFFFFU, fixture::kMetadataReference);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kCorruptExtentList);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-83-120
TEST(MetadataCommitterTest, RefusesAContinuationToAFileEntry) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> integrity_before = prepared.volume.read_lba(fixture::kIntegrityLba);

  // When
  const Result<void> committed =
      committed_with_a_continuation_to(prepared, fixture::kDirBlock, fixture::kMetadataReference);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-83-121
TEST(MetadataCommitterTest, FailsWhenTheContinuationIsNotRecorded) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::optional<std::uint32_t> taken =
      prepared.mounted->free_space->metadata.allocate(1, 1, kEverywhere);
  ASSERT_TRUE(taken.has_value());
  const std::vector<std::byte> integrity_before = prepared.volume.read_lba(fixture::kIntegrityLba);

  // When
  const Result<void> committed =
      committed_with_a_continuation_to(prepared, *taken, fixture::kMetadataReference);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kTagLocationMismatch);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-83-122
TEST(MetadataCommitterTest, ReleasesTheDataBlocksNoExtentOccupies) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0xAD);
  ASSERT_EQ(runs.size(), 1U);
  constexpr std::uint32_t kHalf = kLogicalBlocksPerEccBlock / 2;
  CommitRequest request = file_request(
      {recorded_extent(0, std::uint64_t{kHalf} * kLogicalBlockSize, runs[0].first_block)},
      std::uint64_t{kHalf} * kLogicalBlockSize);
  request.unused_data.push_back(
      BlockRange{.first_block = runs[0].first_block + kHalf, .block_count = kHalf});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& live = session.committer.free_space().physical;
  EXPECT_FALSE(is_free(live, runs[0].first_block + kHalf - 1));
  EXPECT_TRUE(is_free(live, runs[0].first_block + kHalf));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_FALSE(is_free(after->free_space->physical, runs[0].first_block + kHalf - 1));
  EXPECT_TRUE(is_free(after->free_space->physical, runs[0].first_block + kHalf));
  EXPECT_TRUE(
      is_free(after->free_space->physical, runs[0].first_block + kLogicalBlocksPerEccBlock - 1));
}

std::size_t chain_length_from(WritableVolume& volume, std::uint32_t first) {
  constexpr std::size_t kHeader = 24;
  constexpr std::size_t kLongAd = 16;
  constexpr std::uint32_t kContinuation = 3;
  std::size_t chain = 0;
  std::uint32_t next = first;
  for (bool continues = true; continues && chain <= 1024; ++chain) {
    const std::vector<std::byte> block = volume.read_lba(fixture::kMetadataLba + next);
    const std::size_t last = kHeader + u32_at(block, 20) - kLongAd;
    continues = (u32_at(block, last) >> 30U) == kContinuation;
    next = u32_at(block, last + 4);
  }
  return chain;
}

// TU-83-123
TEST(MetadataCommitterTest, KeepsTheChainWithinTheLimitForTheExtentsItAllows) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  constexpr std::uint32_t kCount = 250;
  const std::vector<DataRun> runs = written_runs(session, 16, 0xAE);
  ASSERT_EQ(runs.size(), 1U);
  std::vector<FileExtent> extents;
  extents.reserve(kCount);
  for (std::uint32_t index = 0; index < kCount; ++index) {
    extents.push_back(recorded_extent(std::uint64_t{index} * kLogicalBlockSize, kLogicalBlockSize,
                                      runs[0].first_block + (2 * index)));
  }

  // When
  const Result<void> committed =
      session.commit(file_request(extents, std::uint64_t{kCount} * kLogicalBlockSize));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  EXPECT_LE(chain_length_from(prepared.volume, last_long_ad_block(entry)), 2U);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  const auto* read_back = std::get_if<std::vector<FileExtent>>(
      &after->tree.node(fixture::kFileUniqueId + 2)->content());
  ASSERT_NE(read_back, nullptr);
  EXPECT_EQ(read_back->size(), kCount);
}

std::vector<Lba> run_lbas(const Session& session, const std::vector<DataRun>& runs) {
  std::vector<Lba> lbas;
  lbas.reserve(runs.size());
  for (const DataRun& run : runs) {
    lbas.push_back(physical_lba(session, run.first_block));
  }
  return lbas;
}

std::vector<Lba> streamed_writes_of(WritableVolume& volume) {
  const std::span<const Lba> streamed = volume.device().streamed_writes();
  return {streamed.begin(), streamed.end()};
}

// TU-83-125
TEST(MetadataCommitterTest, WritesFileDataWithTheStreamingBitInStreamingMode) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks, 0, RealTimeStreaming{});
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kStreaming);

  // When
  const std::vector<DataRun> runs = written_runs(session, 2, 0x31);

  // Then
  ASSERT_FALSE(runs.empty());
  EXPECT_EQ(streamed_writes_of(prepared.volume), run_lbas(session, runs));
}

// TU-83-126
TEST(MetadataCommitterTest, WritesFileDataWithoutTheStreamingBitInVerifiedMode) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks, 0, RealTimeStreaming{});
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified);

  // When
  const std::vector<DataRun> runs = written_runs(session, 2, 0x32);

  // Then
  ASSERT_FALSE(runs.empty());
  EXPECT_TRUE(streamed_writes_of(prepared.volume).empty());
}

// TU-83-127
TEST(MetadataCommitterTest, RecordsAFailedStreamingRunAgainWithoutTheStreamingBit) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks, 0, RealTimeStreaming{});
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kStreaming);
  Result<std::vector<DataRun>> allocated = session.committer.allocate_data(1);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun> runs = *allocated.value_or_null();
  const Lba lba = physical_lba(session, runs[0].first_block);
  prepared.volume.device().add_injection_rule(fail_once(kOpcodeWrite12, lba));
  const std::vector<std::byte> image = pattern_of(kEccBlockSize, 0x33);

  // When
  const Result<void> written = write_through(session, runs, image);

  // Then
  ASSERT_EQ(written.error_if_failed(), nullptr);
  EXPECT_TRUE(streamed_writes_of(prepared.volume).empty());
  EXPECT_EQ(prepared.volume.read_lba(lba),
            std::vector<std::byte>(image.begin(), image.begin() + kLogicalBlockSize));
}

// TU-83-128
TEST(MetadataCommitterTest, CommitsTheMetadataWithoutTheStreamingBit) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks, 0, RealTimeStreaming{});
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kStreaming);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x34);
  ASSERT_EQ(runs.size(), 1U);
  const CommitRequest request =
      file_request({recorded_extent(0, kEccBlockSize, runs[0].first_block)}, kEccBlockSize);

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(streamed_writes_of(prepared.volume), run_lbas(session, runs));
}

bool is_extended_entry(const std::vector<std::byte>& entry) {
  constexpr std::uint32_t kExtendedFileEntry = 266;
  return (le32_of(entry, 0) & 0xFFFFU) == kExtendedFileEntry;
}

std::size_t modify_offset_of(const std::vector<std::byte>& entry) {
  return is_extended_entry(entry) ? 92 : 84;
}

std::vector<std::size_t> time_offsets_in(const std::vector<std::byte>& entry) {
  if (is_extended_entry(entry)) {
    return {80, 92, 104, 116};
  }
  return {72, 84, 96};
}

Timestamp stamp_in(const std::vector<std::byte>& block, std::size_t offset) {
  return Timestamp{
      .type_and_timezone = static_cast<std::uint16_t>(le32_of(block, offset) & 0xFFFFU),
      .year = static_cast<std::int16_t>(le32_of(block, offset) >> 16U),
      .month = std::to_integer<std::uint8_t>(block[offset + 4]),
      .day = std::to_integer<std::uint8_t>(block[offset + 5]),
      .hour = std::to_integer<std::uint8_t>(block[offset + 6]),
      .minute = std::to_integer<std::uint8_t>(block[offset + 7]),
      .second = std::to_integer<std::uint8_t>(block[offset + 8]),
      .centiseconds = std::to_integer<std::uint8_t>(block[offset + 9]),
      .hundreds_of_microseconds = std::to_integer<std::uint8_t>(block[offset + 10]),
      .microseconds = std::to_integer<std::uint8_t>(block[offset + 11])};
}

void patch_stamp(std::vector<std::byte>& block, std::size_t offset, std::uint16_t type_and_zone,
                 std::uint8_t month) {
  block[offset] = static_cast<std::byte>(type_and_zone & 0xFFU);
  block[offset + 1] = static_cast<std::byte>(type_and_zone >> 8U);
  block[offset + 4] = std::byte{month};
  const std::size_t crc_length = le32_of(block, 8) >> 16U;
  const std::uint16_t crc = crc_ccitt(std::span{block}.subspan(16, crc_length));
  block[8] = static_cast<std::byte>(crc & 0xFFU);
  block[9] = static_cast<std::byte>(crc >> 8U);
  block[4] = static_cast<std::byte>(compute_tag_checksum(std::span{block}.first<16>()));
}

constexpr std::int16_t kJst = 540;
constexpr std::uint16_t kJstStamp = 0x1000U | 540U;

// TU-83-129
TEST(MetadataCommitterTest, WritesTheFileTimesInLocalTime) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x41);
  ASSERT_EQ(runs.size(), 1U);
  CommitRequest request =
      file_request({recorded_extent(0, kEccBlockSize, runs[0].first_block)}, kEccBlockSize);
  const FileTime point =
      FileTime{std::chrono::sys_days{std::chrono::year{2026} / 11 / 23}} + std::chrono::hours{8};
  request.files[0].times.access = point;
  request.files[0].times.modify = point;
  request.files[0].times.attribute = point;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  std::vector<std::size_t> offsets = time_offsets_in(entry);
  if (is_extended_entry(entry)) {
    offsets.erase(offsets.begin() + 2);
  }
  for (const std::size_t offset : offsets) {
    const Timestamp stamp = stamp_in(entry, offset);
    EXPECT_EQ(stamp.type_and_timezone, kJstStamp);
    EXPECT_EQ(stamp.hour, 17U);
    EXPECT_EQ(to_time_point(stamp), point);
  }
}

// TU-83-130
TEST(MetadataCommitterTest, RewritesTheDirectoryTimesInLocalTimeKeepingThePoint) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const Lba dir_lba = fixture::kMetadataLba + fixture::kDirBlock;
  std::vector<std::byte> entry = prepared.volume.read_lba(dir_lba);
  const std::size_t offset = modify_offset_of(entry);
  patch_stamp(entry, offset, 0x1000U, 6);
  ASSERT_TRUE(prepared.volume.write_lba(dir_lba, entry));
  std::vector<FileTime> before;
  for (const std::size_t field : time_offsets_in(entry)) {
    before.push_back(to_time_point(stamp_in(entry, field)));
  }
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);

  // When
  const Result<void> committed = session.commit(dir_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> written = prepared.volume.read_lba(dir_lba);
  const std::vector<std::size_t> fields = time_offsets_in(written);
  ASSERT_EQ(fields.size(), before.size());
  for (std::size_t index = 0; index < fields.size(); ++index) {
    const Timestamp stamp = stamp_in(written, fields[index]);
    EXPECT_EQ(stamp.type_and_timezone, kJstStamp);
    EXPECT_EQ(to_time_point(stamp), before[index]);
  }
}

// TU-83-131
TEST(MetadataCommitterTest, KeepsAnOutOfRangeTimeAsItWasRecorded) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const Lba dir_lba = fixture::kMetadataLba + fixture::kDirBlock;
  std::vector<std::byte> entry = prepared.volume.read_lba(dir_lba);
  const std::size_t offset = modify_offset_of(entry);
  patch_stamp(entry, offset, 0x1000U, 13);
  ASSERT_TRUE(prepared.volume.write_lba(dir_lba, entry));
  const std::vector<std::byte> recorded(entry.begin() + static_cast<std::ptrdiff_t>(offset),
                                        entry.begin() + static_cast<std::ptrdiff_t>(offset + 12));
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);

  // When
  const Result<void> committed = session.commit(dir_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> written = prepared.volume.read_lba(dir_lba);
  EXPECT_EQ(std::vector<std::byte>(written.begin() + static_cast<std::ptrdiff_t>(offset),
                                   written.begin() + static_cast<std::ptrdiff_t>(offset + 12)),
            recorded);
}

// TU-83-132
TEST(MetadataCommitterTest, RecordsTheRecordingTimeOfTheIntegrityDescriptor) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);
  const FileTime before =
      std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());

  // When
  const Result<void> committed = session.commit(dir_request());

  // Then
  const FileTime after =
      std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Timestamp recorded = stamp_in(prepared.volume.read_lba(fixture::kIntegrityLba), 16);
  EXPECT_EQ(recorded.type_and_timezone, kJstStamp);
  EXPECT_GE(to_time_point(recorded), before);
  EXPECT_LE(to_time_point(recorded), after);
}

// TU-83-133
TEST(MetadataCommitterTest, KeepsTheFileTimesMarkedInvalid) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x42);
  ASSERT_EQ(runs.size(), 1U);
  CommitRequest request =
      file_request({recorded_extent(0, kEccBlockSize, runs[0].first_block)}, kEccBlockSize);
  request.files[0].times.access_invalid = true;
  request.files[0].times.modify_invalid = true;
  request.files[0].times.attribute_invalid = true;
  const Lba file_lba = fixture::kMetadataLba + fixture::kFileBlock;
  std::vector<std::byte> entry = prepared.volume.read_lba(file_lba);
  std::vector<std::size_t> offsets = time_offsets_in(entry);
  if (is_extended_entry(entry)) {
    offsets.erase(offsets.begin() + 2);
  }
  for (const std::size_t offset : offsets) {
    patch_stamp(entry, offset, 0x1000U, 13);
  }
  ASSERT_TRUE(prepared.volume.write_lba(file_lba, entry));

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> written = prepared.volume.read_lba(file_lba);
  for (const std::size_t offset : offsets) {
    EXPECT_EQ(stamp_in(written, offset).month, 13U);
  }
}

// TU-83-134
TEST(MetadataCommitterTest, KeepsATimeWithAnOutOfRangeTimeZone) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const Lba dir_lba = fixture::kMetadataLba + fixture::kDirBlock;
  std::vector<std::byte> entry = prepared.volume.read_lba(dir_lba);
  const std::size_t offset = modify_offset_of(entry);
  constexpr std::uint16_t kOutOfRangeZone = 0x1000U | 1500U;
  patch_stamp(entry, offset, kOutOfRangeZone, 6);
  ASSERT_TRUE(prepared.volume.write_lba(dir_lba, entry));
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);

  // When
  const Result<void> committed = session.commit(dir_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(stamp_in(prepared.volume.read_lba(dir_lba), offset).type_and_timezone, kOutOfRangeZone);
}

// TU-83-135
TEST(MetadataCommitterTest, RecordsTheRebuiltEntriesInLocalTime) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  for (const std::uint32_t block : {targets.metadata_file_block, targets.metadata_mirror_block}) {
    const std::vector<std::byte> entry =
        prepared.volume.read_lba(fixture::kPartitionStartLba + block);
    for (const std::size_t offset : time_offsets_in(entry)) {
      EXPECT_EQ(stamp_in(entry, offset).type_and_timezone, kJstStamp);
    }
  }
}

// TU-83-136
TEST(MetadataCommitterTest, KeepsAnUnchangedFileTimeWithAnOutOfRangeTimeZone) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x43);
  ASSERT_EQ(runs.size(), 1U);
  const Lba file_lba = fixture::kMetadataLba + fixture::kFileBlock;
  std::vector<std::byte> entry = prepared.volume.read_lba(file_lba);
  const std::size_t offset = modify_offset_of(entry);
  constexpr std::uint16_t kOutOfRangeZone = 0x1000U | 1500U;
  patch_stamp(entry, offset, kOutOfRangeZone, 6);
  ASSERT_TRUE(prepared.volume.write_lba(file_lba, entry));
  CommitRequest request =
      file_request({recorded_extent(0, kEccBlockSize, runs[0].first_block)}, kEccBlockSize);
  request.files[0].times.modify = to_time_point(stamp_in(entry, offset));
  const FileTime other =
      FileTime{std::chrono::sys_days{std::chrono::year{2026} / 11 / 23}} + std::chrono::hours{8};
  request.files[0].times.access = other;
  request.files[0].times.attribute = other;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(stamp_in(prepared.volume.read_lba(file_lba), offset).type_and_timezone,
            kOutOfRangeZone);
}

// TU-83-137
TEST(MetadataCommitterTest, FailsWhenTheRestampedSourceCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(drop_mirror_extents(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const Lba source = ecc_of(fixture::kPartitionStartLba + targets.metadata_file_block);
  const Lba copy = ecc_of(fixture::kPartitionStartLba + targets.metadata_mirror_block);
  ASSERT_NE(source, copy);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, source, 0, 2));
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-138
TEST(MetadataCommitterTest, WritesTheOwnerAndPermissionsOfAFile) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x44);
  ASSERT_EQ(runs.size(), 1U);
  CommitRequest request =
      file_request({recorded_extent(0, kEccBlockSize, runs[0].first_block)}, kEccBlockSize);
  request.files[0].owner = OwnerAttributes{.mode = 0100640U, .uid = 1000, .gid = 100};

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  EXPECT_EQ(le32_of(entry, 36), 1000U);
  EXPECT_EQ(le32_of(entry, 40), 100U);
  EXPECT_EQ(inode_mode_of(FileKind::kRegular, le32_of(entry, 44)), 0100640U);
}

// TU-83-139
TEST(MetadataCommitterTest, WritesTheOwnerAndTimesOfADirectory) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);
  CommitRequest request = dir_request();
  const FileTime point =
      FileTime{std::chrono::sys_days{std::chrono::year{2026} / 11 / 23}} + std::chrono::hours{8};
  Timestamps times;
  times.access = point;
  times.modify = point;
  times.attribute = point;
  request.directories[0].owner = OwnerAttributes{.mode = 040700U, .uid = 7, .gid = 8};
  request.directories[0].times = times;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock);
  EXPECT_EQ(le32_of(entry, 36), 7U);
  EXPECT_EQ(le32_of(entry, 40), 8U);
  EXPECT_EQ(inode_mode_of(FileKind::kDirectory, le32_of(entry, 44)), 040700U);
  EXPECT_EQ(to_time_point(stamp_in(entry, modify_offset_of(entry))), point);
}

// TU-83-140
TEST(MetadataCommitterTest, RecordsTheMirrorAgainInLocalTimeWhenItIsTheSource) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const Lba file_lba = fixture::kPartitionStartLba + targets.metadata_file_block;
  std::vector<std::byte> broken = prepared.volume.read_lba(file_lba);
  constexpr std::size_t kTagChecksumOffset = 4;
  broken[kTagChecksumOffset] ^= std::byte{0xFF};
  ASSERT_TRUE(prepared.volume.write_lba(file_lba, broken));
  prepared.mounted->free_space->metadata_source = MetadataEntry::kMirror;
  prepared.mounted->free_space->should_rebuild_metadata_copy = true;
  Session session(prepared.volume, *prepared.mounted, DataWriteMode::kVerified, kJst);

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> mirror =
      prepared.volume.read_lba(fixture::kPartitionStartLba + targets.metadata_mirror_block);
  for (const std::size_t offset : time_offsets_in(mirror)) {
    EXPECT_EQ(stamp_in(mirror, offset).type_and_timezone, kJstStamp);
  }
}

// TU-83-141
TEST(MetadataCommitterTest, RecordsTheAllocatedBlocksOfTheRequestAsUsed) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x41);
  ASSERT_EQ(runs.size(), 1U);
  CommitRequest request =
      file_request({recorded_extent(0, kEccBlockSize, runs[0].first_block)}, kEccBlockSize);
  request.allocated_data = {
      BlockRange{.first_block = runs[0].first_block, .block_count = kLogicalBlocksPerEccBlock}};

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value() && after->free_space.has_value());
  EXPECT_FALSE(is_free(after->free_space->physical, runs[0].first_block));
}

// TU-83-142
TEST(MetadataCommitterTest, ReportsTheAreaOfThePhysicalPartition) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const DataArea area = session.committer.data_area();

  // Then
  EXPECT_EQ(area.physical, fixture::kPhysicalReference);
  EXPECT_EQ(area.first_ecc_block, 0U);
  EXPECT_EQ(area.block_count, session.committer.free_space().physical.block_count());
}

constexpr std::uint64_t kCreatedUniqueId = 200;
constexpr Ino kCreatedIno = kCreatedUniqueId + 2;

Timestamps fixed_times() {
  const FileTime time{std::chrono::microseconds{1'700'000'000'123'456}};
  return Timestamps{.access = time,
                    .modify = time,
                    .attribute = time,
                    .create = time,
                    .access_invalid = false,
                    .modify_invalid = false,
                    .attribute_invalid = false,
                    .create_invalid = false};
}

CreatedEntry created_of(FileKind kind, std::string target = {}) {
  return CreatedEntry{.kind = kind,
                      .unique_id = kCreatedUniqueId,
                      .owner = OwnerAttributes{.mode = 0644, .uid = 1000, .gid = 100},
                      .times = fixed_times(),
                      .link_count = 1,
                      .symlink_target = std::move(target)};
}

// ルートに `new` を足し、そのエントリが作る File Entry を指す要求。
CommitRequest creating(const CreatedEntry& entry) {
  CommitRequest request = full_request();
  request.created.push_back(entry);
  request.directories.front().entries.push_back(
      DirectoryRecord{.name = "new",
                      .icb = {},
                      .unique_id = static_cast<std::uint32_t>(entry.unique_id),
                      .is_directory = entry.kind == FileKind::kDirectory,
                      .is_hidden = false,
                      .created = 0});
  request.next_unique_id = kCreatedUniqueId + 1;
  request.file_count += entry.kind == FileKind::kDirectory ? 0 : 1;
  request.directory_count += entry.kind == FileKind::kDirectory ? 1 : 0;
  return request;
}

// 作るディレクトリの内容を書き直す要求（親はルート）。
void add_created_directory(CommitRequest& request) {
  request.directories.push_back(
      DirectoryRewrite{.icb = {},
                       .parent = metadata_block(fixture::kRootBlock),
                       .parent_unique_id = 0,
                       .entries = {},
                       .owner = OwnerAttributes{.mode = 0755, .uid = 1000, .gid = 100},
                       .times = fixed_times(),
                       .created = 0,
                       .parent_created = std::nullopt,
                       .link_count = 1,
                       .switches_first = false});
}

// ルートから `name` を除く。
void drop_root_entry(CommitRequest& request, std::string_view name) {
  std::erase_if(request.directories.front().entries,
                [name](const DirectoryRecord& record) { return record.name == name; });
}

// TU-83-143
TEST(MetadataCommitterTest, CreatesAFileEntryThatTheParentPointsAt) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      session.commit_placing(creating(created_of(FileKind::kRegular)));

  // Then
  const std::vector<LogicalBlockAddress>* locations = committed.value_or_null();
  ASSERT_NE(locations, nullptr);
  ASSERT_EQ(locations->size(), 1U);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const DirEntry* created = child_of(*after->tree.root(), "new");
  ASSERT_NE(created, nullptr);
  EXPECT_EQ(created->ino, kCreatedIno);
  EXPECT_EQ(after->tree.node(kCreatedIno)->icb(), locations->front());
}

// TU-83-144
TEST(MetadataCommitterTest, MarksTheCreatedFileEntryInUse) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      session.commit_placing(creating(created_of(FileKind::kRegular)));

  // Then
  const std::vector<LogicalBlockAddress>* locations = committed.value_or_null();
  ASSERT_NE(locations, nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_FALSE(is_free(after->free_space->metadata, locations->front().logical_block_number));
}

// TU-83-145
TEST(MetadataCommitterTest, CreatesADirectoryWithAParentIdentifier) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = creating(created_of(FileKind::kDirectory));
  add_created_directory(request);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = session.commit_placing(request);

  // Then
  const std::vector<LogicalBlockAddress>* locations = committed.value_or_null();
  ASSERT_NE(locations, nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* node = after->tree.node(kCreatedIno);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().kind, FileKind::kDirectory);
  EXPECT_TRUE(node->children().empty());
  constexpr std::size_t kInformationLengthOffset = 56;
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kMetadataLba + locations->front().logical_block_number);
  EXPECT_EQ(le32_of(entry, kInformationLengthOffset), 40U);
}

// TU-83-146
TEST(MetadataCommitterTest, CreatesASymbolicLinkWithItsTarget) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(creating(created_of(FileKind::kSymlink, "../a")));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* node = after->tree.node(kCreatedIno);
  ASSERT_NE(node, nullptr);
  const auto* target = std::get_if<SymlinkTarget>(&node->content());
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(*target, "../a");
}

// TU-83-147
TEST(MetadataCommitterTest, RecordsTheTimesOfACreatedFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(creating(created_of(FileKind::kRegular)));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* node = after->tree.node(kCreatedIno);
  ASSERT_NE(node, nullptr);
  const Timestamps expected = fixed_times();
  EXPECT_EQ(node->attr().times.access, expected.access);
  EXPECT_EQ(node->attr().times.modify, expected.modify);
  EXPECT_EQ(node->attr().times.attribute, expected.attribute);
  EXPECT_EQ(node->attr().times.create, expected.create);
}

// TU-83-148
TEST(MetadataCommitterTest, ReleasesTheBlocksOfARemovedFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(1);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const DataRun run = allocated.value_or_null()->front();
  CommitRequest request = full_request();
  drop_root_entry(request, "file");
  request.removed.push_back(
      RemovedEntry{.icb = metadata_block(fixture::kFileBlock),
                   .is_directory = false,
                   .released = {BlockRange{.first_block = run.first_block,
                                           .block_count = kLogicalBlocksPerEccBlock}}});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free(after->free_space->metadata, fixture::kFileBlock));
  EXPECT_TRUE(is_free(after->free_space->physical, run.first_block));
}

// TU-83-149
TEST(MetadataCommitterTest, ReleasesTheContentOfARemovedDirectory) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest external = full_request();
  DirectoryRecord link = external.directories.back().entries.back();
  for (std::uint32_t index = 0; index < 60; ++index) {
    link.name = "link" + std::to_string(index);
    external.directories.back().entries.push_back(link);
  }
  ASSERT_TRUE(succeeded(session.commit(external)));
  const std::vector<std::byte> dir_entry =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock);
  constexpr std::size_t kEaLengthOffset = 208;
  constexpr std::size_t kAllocationOffset = 216;
  const std::uint32_t content_block =
      le32_of(dir_entry, kAllocationOffset + le32_of(dir_entry, kEaLengthOffset) + 4);
  CommitRequest request = full_request();
  request.directories.pop_back();
  drop_root_entry(request, "dir");
  request.removed.push_back(RemovedEntry{
      .icb = metadata_block(fixture::kDirBlock), .is_directory = true, .released = {}});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free(after->free_space->metadata, content_block));
  EXPECT_TRUE(is_free(after->free_space->metadata, fixture::kDirBlock));
}

// TU-83-150
TEST(MetadataCommitterTest, FailsBeforeOpeningWhenARemovedEntryCannotBeRead) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::vector<std::byte> integrity_before = prepared.volume.read_lba(fixture::kIntegrityLba);
  fixture::fail_reads_of(prepared.volume.device(), fixture::kMetadataLba + fixture::kFileBlock, 8);
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = dir_request();
  request.removed.push_back(RemovedEntry{
      .icb = metadata_block(fixture::kFileBlock), .is_directory = false, .released = {}});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-83-151
TEST(MetadataCommitterTest, RewritesTheLinkCountOfAnEmbeddedFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const EmbeddedData content_before =
      std::get<EmbeddedData>(prepared.mounted->tree.node(fixture::kFileUniqueId + 2)->content());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.entries.push_back(EntryRewrite{.icb = metadata_block(fixture::kFileBlock),
                                         .owner = OwnerAttributes{.mode = 0644, .uid = 0, .gid = 0},
                                         .times = fixed_times(),
                                         .link_count = 3});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* node = after->tree.node(fixture::kFileUniqueId + 2);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().link_count, 3U);
  const auto* content = std::get_if<EmbeddedData>(&node->content());
  ASSERT_NE(content, nullptr);
  EXPECT_EQ(*content, content_before);
}

// TU-83-152
TEST(MetadataCommitterTest, RewritesTheLinkCountOfADirectory) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.directories.back().link_count = 5;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(fixture::kDirUniqueId + 2)->attr().link_count, 5U);
}

// TU-83-153
TEST(MetadataCommitterTest, SwitchesTheFirstDirectoryBeforeTheOthers) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, 40);
  ASSERT_TRUE(prepared.mounted.has_value());
  constexpr std::uint32_t kLaterBlock = 40;
  const std::vector<std::byte> later_before =
      prepared.volume.read_lba(fixture::kMetadataLba + kLaterBlock);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kEntryEccLba, 0, 2));
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = dir_request();
  request.directories.push_back(DirectoryRewrite{.icb = metadata_block(kLaterBlock),
                                                 .parent = metadata_block(fixture::kRootBlock),
                                                 .parent_unique_id = 0,
                                                 .entries = {},
                                                 .owner = std::nullopt,
                                                 .times = std::nullopt,
                                                 .created = std::nullopt,
                                                 .parent_created = std::nullopt,
                                                 .link_count = std::nullopt,
                                                 .switches_first = true});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_NE(prepared.volume.read_lba(fixture::kMetadataLba + kLaterBlock), later_before);
}

// TU-83-154
TEST(MetadataCommitterTest, FailsWithNoSpaceForACreatedFileEntry) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  FreeSpaceMap& physical = prepared.mounted->free_space->physical;
  physical =
      FreeSpaceMap({}, physical.block_count(), {physical.spans().begin(), physical.spans().end()});
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(creating(created_of(FileKind::kRegular)));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-155
TEST(MetadataCommitterTest, FailsForAnEmptySymbolicLinkTarget) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(creating(created_of(FileKind::kSymlink)));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kInvalidOption);
}

// Metadata Partition の外を指す位置。
LogicalBlockAddress outside_the_metadata_partition() {
  return LogicalBlockAddress{.logical_block_number = 5,
                             .partition_reference_number = fixture::kPhysicalReference};
}

// TU-83-156
TEST(MetadataCommitterTest, FailsWhenARemovedEntryIsOutsideTheMetadataPartition) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = dir_request();
  request.removed.push_back(
      RemovedEntry{.icb = outside_the_metadata_partition(), .is_directory = false, .released = {}});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// file に 400 個のエクステントを記録して Allocation Extent Descriptor
// を持たせ、その最初のブロックを返す。
std::optional<std::uint32_t> recorded_with_extensions(Prepared& prepared, Session& session) {
  constexpr std::uint32_t kExtents = 400;
  const std::vector<DataRun> runs = written_runs(session, 25, 0xAD);
  std::vector<FileExtent> extents;
  extents.reserve(kExtents);
  for (std::uint32_t index = 0; index < kExtents; ++index) {
    extents.push_back(recorded_extent(std::uint64_t{index} * kLogicalBlockSize, kLogicalBlockSize,
                                      runs[0].first_block + (2 * index)));
  }
  if (!succeeded(
          session.commit(file_request(extents, std::uint64_t{kExtents} * kLogicalBlockSize)))) {
    return std::nullopt;
  }
  constexpr std::size_t kEaLengthOffset = 208;
  constexpr std::size_t kAdLengthOffset = 212;
  constexpr std::size_t kAllocationOffset = 216;
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  const std::size_t last =
      kAllocationOffset + le32_of(entry, kEaLengthOffset) + le32_of(entry, kAdLengthOffset) - 16;
  return le32_of(entry, last + 4);
}

// file を除く要求。
CommitRequest removing_the_file() {
  CommitRequest request = full_request();
  drop_root_entry(request, "file");
  request.removed.push_back(RemovedEntry{
      .icb = metadata_block(fixture::kFileBlock), .is_directory = false, .released = {}});
  return request;
}

// TU-83-157
TEST(MetadataCommitterTest, ReleasesTheExtensionsOfARemovedFile) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::optional<std::uint32_t> extension = recorded_with_extensions(prepared, session);
  ASSERT_TRUE(extension.has_value());

  // When
  const Result<void> committed = session.commit(removing_the_file());

  // Then
  ASSERT_TRUE(succeeded(committed));
  EXPECT_TRUE(is_free(session.committer.free_space().metadata, *extension));
}

// TU-83-158
TEST(MetadataCommitterTest, FailsWhenTheExtensionOfARemovedFileCannotBeRead) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::optional<std::uint32_t> extension = recorded_with_extensions(prepared, session);
  ASSERT_TRUE(extension.has_value());
  prepared.volume.device().add_injection_rule(
      fail_times(kRead10, fixture::kMetadataLba + *extension, 0, 8));

  // When
  const Result<void> committed = session.commit(removing_the_file());

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-83-159
TEST(MetadataCommitterTest, FailsWhenARewrittenEntryIsOutsideTheMetadataPartition) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = dir_request();
  request.entries.push_back(EntryRewrite{.icb = outside_the_metadata_partition(),
                                         .owner = OwnerAttributes{},
                                         .times = fixed_times(),
                                         .link_count = 1});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// dir の File Entry に long_ad が 1 つだけ入る Extended Attribute を置き、dir に 25,000 個の
// エントリを記録する。dir の Allocation Extent Descriptor のブロックを返す。
bool crowd_dir_entry(Prepared& prepared) {
  constexpr std::size_t kAttributesBytes = 2048 - 216 - 16;
  constexpr std::size_t kHeaderBytes = 24;
  constexpr std::size_t kImplementationHead = 50;
  std::vector<std::byte> attributes =
      image::build_extended_attribute_header(fixture::kDirBlock, kHeaderBytes, kAttributesBytes);
  append(attributes, image::encode_implementation_use_attribute(
                         "*test", std::vector<std::byte>(kAttributesBytes - kHeaderBytes -
                                                         kImplementationHead)));
  return attributes.size() == kAttributesBytes && rewrite_directory(prepared, 3, {}, attributes);
}

std::optional<std::uint32_t> recorded_large_dir(Prepared& prepared, Session& session) {
  if (!crowd_dir_entry(prepared)) {
    return std::nullopt;
  }
  CommitRequest request = dir_request();
  DirectoryRecord link = request.directories.front().entries.back();
  for (std::uint32_t index = 0; index < 25000; ++index) {
    link.name = "l" + std::to_string(index);
    request.directories.front().entries.push_back(link);
  }
  if (!succeeded(session.commit(request))) {
    return std::nullopt;
  }
  const auto ads =
      long_ads_of(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock));
  if (ads.size() != 1 || (ads.front().first >> 30U) != 3) {
    return std::nullopt;
  }
  return ads.front().second;
}

// AED の最初の Allocation Descriptor が指すブロック
std::uint32_t first_block_in_aed(const std::vector<std::byte>& aed) {
  constexpr std::size_t kFirstAd = 24;
  return le32_of(aed, kFirstAd + 4);
}

// dir を木から除く要求
CommitRequest removing_the_dir() {
  CommitRequest request = full_request();
  drop_root_entry(request, "dir");
  request.directories.pop_back();
  request.removed.push_back(RemovedEntry{
      .icb = metadata_block(fixture::kDirBlock), .is_directory = true, .released = {}});
  return request;
}

// TU-83-160
TEST(MetadataCommitterTest, ContinuesADirectoryInAnAllocationExtentDescriptor) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const std::optional<std::uint32_t> aed = recorded_large_dir(prepared, session);

  // Then
  ASSERT_TRUE(aed.has_value());
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* dir = after->tree.node(fixture::kDirUniqueId + 2);
  ASSERT_NE(dir, nullptr);
  EXPECT_EQ(dir->children().size(), 25001U);
}

// TU-83-161
TEST(MetadataCommitterTest, ReleasesTheExtensionAndItsContentOfARewrittenDirectory) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::optional<std::uint32_t> aed = recorded_large_dir(prepared, session);
  ASSERT_TRUE(aed.has_value());
  const std::uint32_t content =
      first_block_in_aed(prepared.volume.read_lba(fixture::kMetadataLba + *aed));

  // When
  const Result<void> committed = session.commit(dir_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free(after->free_space->metadata, *aed));
  EXPECT_TRUE(is_free(after->free_space->metadata, content));
}

// TU-83-162
TEST(MetadataCommitterTest, ReleasesTheExtensionAndItsContentOfARemovedDirectory) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::optional<std::uint32_t> aed = recorded_large_dir(prepared, session);
  ASSERT_TRUE(aed.has_value());
  const std::uint32_t content =
      first_block_in_aed(prepared.volume.read_lba(fixture::kMetadataLba + *aed));

  // When
  const Result<void> committed = session.commit(removing_the_dir());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free(after->free_space->metadata, *aed));
  EXPECT_TRUE(is_free(after->free_space->metadata, content));
}

// TU-83-163
TEST(MetadataCommitterTest, FailsWhenTheExtensionOfARewrittenDirectoryCannotBeRead) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::optional<std::uint32_t> aed = recorded_large_dir(prepared, session);
  ASSERT_TRUE(aed.has_value());
  fixture::fail_reads_of(prepared.volume.device(), fixture::kMetadataLba + *aed, 8);

  // When
  const Result<void> committed = session.commit(dir_request());

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-83-164
TEST(MetadataCommitterTest, WritesZeroAsThePreviousAllocationExtentLocation) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const std::optional<std::uint32_t> extension = recorded_with_extensions(prepared, session);

  // Then
  ASSERT_TRUE(extension.has_value());
  constexpr std::size_t kPreviousOffset = 16;
  EXPECT_EQ(le32_of(prepared.volume.read_lba(fixture::kMetadataLba + *extension), kPreviousOffset),
            0U);
}

// TU-83-165
TEST(MetadataCommitterTest, AddsAnotherExtentToTheMetadataFileAllocationExtentDescriptor) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  {
    Session first(prepared.volume, *prepared.mounted);
    ASSERT_TRUE(succeeded(first.commit(external_request())));
  }
  std::optional<MountedVolume> mounted = prepared.volume.mount();
  ASSERT_TRUE(mounted.has_value());
  while (mounted->free_space->metadata.allocate(1, 1, kEverywhere).has_value()) {
  }
  Session session(prepared.volume, *mounted);

  // When
  const Result<void> committed = session.commit(external_request(61));

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> aed = metadata_file_entry(prepared, kAedBlock);
  EXPECT_EQ(le32_of(aed, 20), 24U);
  EXPECT_EQ(le32_of(aed, 24 + 16), 512U * 2048U);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

// TU-83-166
TEST(MetadataCommitterTest, FailsWithNoSpaceWhenTheAllocationExtentDescriptorCannotBePlaced) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  leave_only(prepared.mounted->free_space->physical, {{fixture::kDataStartBlock, 512}});
  Session session(prepared.volume, *prepared.mounted);
  const std::uint64_t free_before = session.committer.free_space().physical.free_blocks();

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
  EXPECT_EQ(session.committer.free_space().physical.free_blocks(), free_before);
}

// TU-83-464
TEST(MetadataCommitterTest, ReturnsTheAddedMetadataSpaceWhenTheExtensionCannotBePlanned) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  leave_only(prepared.mounted->free_space->physical, {{fixture::kDataStartBlock, 512}});
  Session session(prepared.volume, *prepared.mounted);
  const FreeSpaceMap before = session.committer.free_space().metadata;

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_EQ(code_of(committed), ErrorCode::kNoSpace);
  const FreeSpaceMap& after = session.committer.free_space().metadata;
  EXPECT_EQ(after.block_count(), before.block_count());
  EXPECT_EQ(after.to_bitmap(), before.to_bitmap());
}

// TU-83-167
TEST(MetadataCommitterTest, FailsWhenTheMetadataFileAllocationExtentDescriptorCannotBeWritten) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, fixture::kPartitionStartLba + kAedBlock, 0, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// Metadata Bitmap を移す前提: 今の領域を 0 ブロックとし、Metadata Partition を使い切る
bool prepare_bitmap_move(Prepared& prepared) {
  if (!prepared.mounted.has_value()) {
    return false;
  }
  prepared.mounted->free_space->metadata_bitmap_blocks = 0;
  prepared.fill_metadata();
  return true;
}

// TU-83-168
TEST(MetadataCommitterTest, MovesTheMetadataBitmapWhenItNoLongerFits) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepare_bitmap_move(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> entry =
      metadata_file_entry(prepared, targets.metadata_bitmap_file_block);
  EXPECT_EQ(le32_of(entry, ad_offset(entry) + 4), fixture::kDataStartBlock);
  const std::vector<std::byte> bitmap = metadata_file_entry(prepared, fixture::kDataStartBlock);
  EXPECT_EQ(le32_of(bitmap, 12), fixture::kDataStartBlock);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(after->free_space->metadata.to_bitmap(),
            session.committer.free_space().metadata.to_bitmap());
}

// TU-83-169
TEST(MetadataCommitterTest, FailsWithNoSpaceWhenTheMetadataBitmapCannotBeMoved) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepare_bitmap_move(prepared));
  leave_only(prepared.mounted->free_space->physical, {{fixture::kMetadataExtentBlock + 512, 512}});
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-170
TEST(MetadataCommitterTest, FailsWhenTheMovedMetadataBitmapCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepare_bitmap_move(prepared));
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, fixture::kPartitionStartLba + fixture::kDataStartBlock, 0, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-171
TEST(MetadataCommitterTest, FailsWhenTheMetadataFileAllocationExtentDescriptorCannotBeRead) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  {
    Session first(prepared.volume, *prepared.mounted);
    ASSERT_TRUE(succeeded(first.commit(external_request())));
  }
  std::optional<MountedVolume> mounted = prepared.volume.mount();
  ASSERT_TRUE(mounted.has_value());
  while (mounted->free_space->metadata.allocate(1, 1, kEverywhere).has_value()) {
  }
  prepared.volume.device().add_injection_rule(
      fail_times(kRead10, fixture::kPartitionStartLba + kAedBlock, 0, 8));
  Session session(prepared.volume, *mounted);

  // When
  const Result<void> committed = session.commit(external_request(61));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
}

// TU-83-172
TEST(MetadataCommitterTest, ContinuesALongDescriptorMetadataFileInAnAllocationExtentDescriptor) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const Lba lba = fixture::kPartitionStartLba + targets.metadata_file_block;
  const std::vector<std::byte> entry = prepared.volume.read_lba(lba);
  constexpr std::size_t kAttributes = 2048 - kEntryAllocationOffset - 16;
  constexpr std::size_t kAd = kEntryAllocationOffset + kAttributes;
  ASSERT_TRUE(prepared.volume.patch(lba, kAd, le32_of(entry, ad_offset(entry)), 4));
  ASSERT_TRUE(prepared.volume.patch(lba, kAd + 4, le32_of(entry, ad_offset(entry) + 4), 4));
  ASSERT_TRUE(prepared.volume.patch(lba, kAd + 8, 0, 8));
  ASSERT_TRUE(prepared.volume.patch(lba, kEntryAllocationLengthOffset, 16, 4));
  ASSERT_TRUE(prepared.volume.patch(lba, kEntryExtendedAttributesLengthOffset, kAttributes, 4));
  ASSERT_TRUE(prepared.volume.patch(lba, kIcbFlagsOffset, 1, 2));
  prepared.fill_metadata();
  ASSERT_TRUE(use_the_next_blocks(*prepared.mounted));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> written = prepared.volume.read_lba(lba);
  EXPECT_EQ(le32_of(written, kEntryAllocationLengthOffset), 16U);
  EXPECT_EQ(le32_of(written, kAd) >> 30U, 3U);
  EXPECT_EQ(le32_of(written, kAd + 4), kAedBlock);
}

// TU-83-173
TEST(MetadataCommitterTest, EndsTheMetadataFileDescriptorsAtAZeroLength) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);

  const std::uint32_t attributes =
      le32_of(metadata_file_entry(prepared, targets.metadata_file_block),
              kEntryExtendedAttributesLengthOffset);

  // When
  const Result<void> committed = extend_after_patch(prepared, kEntryAllocationLengthOffset,
                                                    2048 - kEntryAllocationOffset - attributes, 4);

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> entry = metadata_file_entry(prepared, targets.metadata_file_block);
  EXPECT_EQ(le32_of(entry, kEntryAllocationLengthOffset), 8U);
  EXPECT_EQ(le32_of(entry, ad_offset(entry)), kExtendedBytes);
}

std::optional<std::uint32_t> chain_metadata_aed(Prepared& prepared, std::uint32_t items) {
  if (!prepared.mounted.has_value()) {
    return std::nullopt;
  }
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const std::optional<std::uint32_t> aed = prepared.mounted->free_space->physical.allocate(
      1, 0,
      AllocationWindow{.first_block = fixture::kDataStartBlock,
                       .end_block = prepared.mounted->free_space->physical.block_count(),
                       .direction = AllocationDirection::kForward});
  if (!aed.has_value()) {
    return std::nullopt;
  }
  std::vector<std::byte> descriptors =
      image::encode_short_ad(512 * 2048, 0, fixture::kMetadataExtentBlock);
  for (std::uint32_t index = 1; index < items; ++index) {
    append(descriptors, image::encode_short_ad(32 * 2048, 0, 100000 + (32 * index)));
  }
  const Lba lba = fixture::kPartitionStartLba + targets.metadata_file_block;
  constexpr std::size_t kAttributes = 2048 - kEntryAllocationOffset - 8;
  const bool written =
      prepared.volume.write_lba(fixture::kPartitionStartLba + *aed,
                                image::build_allocation_extent_descriptor(*aed, 0, descriptors)) &&
      prepared.volume.patch(lba, kEntryAllocationOffset + kAttributes, 2048U | (3U << 30U), 4) &&
      prepared.volume.patch(lba, kEntryAllocationOffset + kAttributes + 4, *aed, 4) &&
      prepared.volume.patch(lba, kEntryExtendedAttributesLengthOffset, kAttributes, 4);
  prepared.fill_metadata();
  if (!written || !use_the_next_blocks(*prepared.mounted)) {
    return std::nullopt;
  }
  return aed;
}

// TU-83-174
TEST(MetadataCommitterTest, ChainsAnotherAllocationExtentDescriptorWhenTheLastOneIsFull) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  const std::optional<std::uint32_t> aed = chain_metadata_aed(prepared, 253);
  ASSERT_TRUE(aed.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> first = metadata_file_entry(prepared, *aed);
  ASSERT_EQ(le32_of(first, 20), 2024U);
  EXPECT_EQ(le32_of(first, 24 + 2016) >> 30U, 3U);
  const std::vector<std::byte> second = metadata_file_entry(prepared, le32_of(first, 24 + 2020));
  EXPECT_EQ(le32_of(second, 20), 16U);
  EXPECT_EQ(le32_of(second, 24 + 8), 512U * 2048U);
}

// TU-83-175
TEST(MetadataCommitterTest, FailsWithNoSpaceWhenTheMetadataFileEntryHoldsNoDescriptor) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  ASSERT_TRUE(prepared.volume.patch(fixture::kPartitionStartLba + targets.metadata_file_block,
                                    kEntryAllocationLengthOffset, 0, 4));

  // When
  const Result<void> committed = extend_after_patch(prepared, kEntryExtendedAttributesLengthOffset,
                                                    2048 - kEntryAllocationOffset, 4);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-176
TEST(MetadataCommitterTest, ReleasesThePlannedAllocationsWhenTheBitmapCannotBeMoved) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  prepared.mounted->free_space->metadata_bitmap_blocks = 0;
  leave_only(prepared.mounted->free_space->physical, {{fixture::kDataStartBlock, 544}});
  Session session(prepared.volume, *prepared.mounted);
  const std::uint64_t free_before = session.committer.free_space().physical.free_blocks();

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
  EXPECT_EQ(session.committer.free_space().physical.free_blocks(), free_before);
}

// TU-83-177
TEST(MetadataCommitterTest, FailsWithNoSpaceWhenTheDirectoryExtensionCannotBePlaced) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_TRUE(crowd_dir_entry(prepared));
  CommitRequest request = dir_request();
  DirectoryRecord link = request.directories.front().entries.back();
  // 親 40 バイト・inner 44 バイトの後に 8 文字の名前の FID（48 バイト）を並べ、後ろに 16 バイトに
  // 満たない隙間を残す FID を 32 バイト伸ばしたとき、1,024 ブロックに収まる最大の数。
  std::uint32_t entries = 0;
  for (std::size_t end = 84;;) {
    std::size_t next = end + 48;
    if (next % 2048 > 2048 - 16) {
      next += 32;
    }
    if (next > std::size_t{1024} * 2048) {
      break;
    }
    end = next;
    ++entries;
  }
  for (std::uint32_t index = 0; index < entries; ++index) {
    const std::string number = std::to_string(index);
    link.name = "n" + std::string(7 - number.size(), '0') + number;
    request.directories.front().entries.push_back(link);
  }
  prepared.fill_metadata();
  FreeSpaceMap& physical = prepared.mounted->free_space->physical;
  while (physical.allocate(1, 0, kEverywhere).has_value()) {
  }
  physical.release(fixture::kMetadataExtentBlock + 512, 1024);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-185
TEST(MetadataCommitterTest, CutsTheLastBodyExtentAtTheInformationLength) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 3, 0x5a);
  ASSERT_EQ(runs.size(), 1U);
  FileExtent tail = recorded_extent(kLogicalBlockSize, kEccBlockSize,
                                    runs[0].first_block + kLogicalBlocksPerEccBlock);
  tail.kind = ExtentKind::kNotRecorded;

  // When
  const Result<void> committed = session.commit(
      file_request({recorded_extent(0, kLogicalBlockSize, runs[0].first_block), tail}, 5));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::pair<std::uint32_t, std::uint32_t>> ads =
      long_ads_of(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock));
  ASSERT_EQ(ads.size(), 2U);
  EXPECT_EQ(ads[0].first, 5U);
  EXPECT_EQ(ads[1].first, kEccBlockSize | (1U << 30U));
}

// TU-83-186
TEST(MetadataCommitterTest, SplitsAReservationThatCrossesTheInformationLength) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x5b);
  ASSERT_EQ(runs.size(), 1U);
  FileExtent reserved =
      recorded_extent(0, std::uint64_t{2} * kLogicalBlockSize, runs[0].first_block);
  reserved.kind = ExtentKind::kNotRecorded;

  // When
  const Result<void> committed = session.commit(file_request({reserved}, 100));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::pair<std::uint32_t, std::uint32_t>> ads =
      long_ads_of(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock));
  ASSERT_EQ(ads.size(), 2U);
  EXPECT_EQ(ads[0], std::make_pair(100U | (1U << 30U), runs[0].first_block));
  EXPECT_EQ(ads[1], std::make_pair(static_cast<std::uint32_t>(kLogicalBlockSize) | (1U << 30U),
                                   runs[0].first_block + 1));
}

// TU-83-178
TEST(MetadataCommitterTest, KeepsTheCurrentAedWhenTheNewOneCannotBeWritten) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  const std::optional<std::uint32_t> aed = chain_metadata_aed(prepared, 253);
  ASSERT_TRUE(aed.has_value());
  const std::vector<std::byte> before = metadata_file_entry(prepared, *aed);
  // 新しい AED は、今の AED の ECC ブロックと足す 512 ブロックの次に置かれる。
  const std::uint32_t added_aed = *aed + kLogicalBlocksPerEccBlock + 512;
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, fixture::kPartitionStartLba + added_aed, 0, 2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(metadata_file_entry(prepared, *aed), before);
}

// TU-83-179
TEST(MetadataCommitterTest, KeepsTheDescriptorsOfTheAedInPlace) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  const std::optional<std::uint32_t> aed = chain_metadata_aed(prepared, 252);
  ASSERT_TRUE(aed.has_value());
  const std::vector<std::byte> before = metadata_file_entry(prepared, *aed);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> after = metadata_file_entry(prepared, *aed);
  constexpr std::size_t kItems = 24 + (252 * 8);
  EXPECT_TRUE(std::equal(after.begin() + 24, after.begin() + kItems, before.begin() + 24));
  ASSERT_EQ(le32_of(after, 20), 2024U);
  EXPECT_EQ(le32_of(after, kItems) >> 30U, 3U);
  const std::vector<std::byte> added = metadata_file_entry(prepared, le32_of(after, kItems + 4));
  EXPECT_EQ(le32_of(added, 20), 8U);
  EXPECT_EQ(le32_of(added, 24), 512U * 2048U);
}

// TU-83-180
TEST(MetadataCommitterTest, KeepsTheDescriptorsOfTheMetadataFileEntryInPlace) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const Lba lba = fixture::kPartitionStartLba + targets.metadata_file_block;
  const std::vector<std::byte> original = prepared.volume.read_lba(lba);
  constexpr std::size_t kAttributes = 2048 - kEntryAllocationOffset - 16;
  ASSERT_TRUE(prepared.volume.patch(lba, kEntryAllocationOffset + kAttributes,
                                    le32_of(original, ad_offset(original)), 4));
  ASSERT_TRUE(prepared.volume.patch(lba, kEntryAllocationOffset + kAttributes + 4,
                                    le32_of(original, ad_offset(original) + 4), 4));
  ASSERT_TRUE(prepared.volume.patch(lba, kEntryExtendedAttributesLengthOffset, kAttributes, 4));
  prepared.fill_metadata();
  ASSERT_TRUE(use_the_next_blocks(*prepared.mounted));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> entry = metadata_file_entry(prepared, targets.metadata_file_block);
  constexpr std::size_t kFirst = kEntryAllocationOffset + kAttributes;
  EXPECT_EQ(le32_of(entry, kFirst), le32_of(original, ad_offset(original)));
  EXPECT_EQ(le32_of(entry, kFirst + 4), le32_of(original, ad_offset(original) + 4));
  EXPECT_EQ(le32_of(entry, kFirst + 8) >> 30U, 3U);
  const std::vector<std::byte> aed = metadata_file_entry(prepared, le32_of(entry, kFirst + 12));
  EXPECT_EQ(le32_of(aed, 20), 8U);
  EXPECT_EQ(le32_of(aed, 24), 512U * 2048U);
}

// TU-83-187
TEST(MetadataCommitterTest, RefusesDescriptorsAfterAZeroLengthItemInTheChain) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  const std::optional<std::uint32_t> aed = chain_metadata_aed(prepared, 1);
  ASSERT_TRUE(aed.has_value());
  const std::optional<std::uint32_t> second = prepared.mounted->free_space->physical.allocate(
      1, 0,
      AllocationWindow{.first_block = fixture::kDataStartBlock,
                       .end_block = prepared.mounted->free_space->physical.block_count(),
                       .direction = AllocationDirection::kForward});
  ASSERT_TRUE(second.has_value());
  std::vector<std::byte> first_items =
      image::encode_short_ad(512 * 2048, 0, fixture::kMetadataExtentBlock);
  append(first_items, std::vector<std::byte>(8));
  append(first_items, image::encode_short_ad(2048, 3, *second));
  ASSERT_TRUE(
      prepared.volume.write_lba(fixture::kPartitionStartLba + *aed,
                                image::build_allocation_extent_descriptor(*aed, 0, first_items)));
  ASSERT_TRUE(
      prepared.volume.write_lba(fixture::kPartitionStartLba + *second,
                                image::build_allocation_extent_descriptor(
                                    *second, 0, image::encode_short_ad(32 * 2048, 0, 100000))));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kUnsupportedFormat);
}

// TU-83-181
TEST(MetadataCommitterTest, ReleasesTheOldMetadataBitmapAfterMovingIt) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepare_bitmap_move(prepared));
  const auto old_block = static_cast<std::uint32_t>(
      prepared.mounted->free_space->metadata_bitmap_lba - fixture::kPartitionStartLba);
  ASSERT_FALSE(is_free(prepared.mounted->free_space->physical, old_block));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free(after->free_space->physical, old_block));
}

// TU-83-182
TEST(MetadataCommitterTest, UsesOnlyTheTableBlocksOfTheMovedMetadataBitmap) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepare_bitmap_move(prepared));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  const std::uint32_t table = after->free_space->metadata_bitmap_blocks;
  ASSERT_GT(table, 0U);
  for (std::uint32_t block = 0; block < kLogicalBlocksPerEccBlock; ++block) {
    EXPECT_EQ(is_free(after->free_space->physical, fixture::kDataStartBlock + block),
              block >= table)
        << block;
  }
}

// TU-83-183
TEST(MetadataCommitterTest, KeepsTheMovedMetadataBitmapSizeAcrossMounts) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepare_bitmap_move(prepared));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(after->free_space->metadata_bitmap_blocks,
            session.committer.free_space().metadata_bitmap_blocks);
}

// TU-83-184
TEST(MetadataCommitterTest, FailsWhenTheOldMetadataBitmapCannotBeReleased) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepare_bitmap_move(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  // Unallocated Space Bitmap の ECC ブロックは、1 段目で 1 回書いた後、古い表を戻すときに書く。
  prepared.volume.device().add_injection_rule(fail_times(
      kWrite12, ecc_of(fixture::kPartitionStartLba + targets.unallocated_space_bitmap_block), 1,
      2));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  const std::vector<std::byte> entry =
      metadata_file_entry(prepared, targets.metadata_bitmap_file_block);
  EXPECT_EQ(le32_of(entry, ad_offset(entry) + 4), fixture::kDataStartBlock);
}

// TU-83-188
TEST(MetadataCommitterTest, KeepsAnAedThatHoldsOnlyAContinuation) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  const std::optional<std::uint32_t> aed = chain_metadata_aed(prepared, 1);
  ASSERT_TRUE(aed.has_value());
  const std::optional<std::uint32_t> second = prepared.mounted->free_space->physical.allocate(
      1, 0,
      AllocationWindow{.first_block = fixture::kDataStartBlock,
                       .end_block = prepared.mounted->free_space->physical.block_count(),
                       .direction = AllocationDirection::kForward});
  ASSERT_TRUE(second.has_value());
  ASSERT_TRUE(prepared.volume.write_lba(fixture::kPartitionStartLba + *aed,
                                        image::build_allocation_extent_descriptor(
                                            *aed, 0, image::encode_short_ad(2048, 3, *second))));
  ASSERT_TRUE(prepared.volume.write_lba(
      fixture::kPartitionStartLba + *second,
      image::build_allocation_extent_descriptor(
          *second, 0, image::encode_short_ad(512 * 2048, 0, fixture::kMetadataExtentBlock))));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> first = metadata_file_entry(prepared, *aed);
  EXPECT_EQ(le32_of(first, 20), 8U);
  EXPECT_EQ(le32_of(first, 24) >> 30U, 3U);
  EXPECT_EQ(le32_of(first, 28), *second);
}

// TU-83-189
TEST(MetadataCommitterTest, CutsAReservationThatEndsInTheLastBlock) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const std::vector<DataRun> runs = written_runs(session, 1, 0x5c);
  ASSERT_EQ(runs.size(), 1U);
  FileExtent reserved = recorded_extent(0, kLogicalBlockSize, runs[0].first_block);
  reserved.kind = ExtentKind::kNotRecorded;

  // When
  const Result<void> committed = session.commit(file_request({reserved}, 100));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::pair<std::uint32_t, std::uint32_t>> ads =
      long_ads_of(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock));
  ASSERT_EQ(ads.size(), 1U);
  EXPECT_EQ(ads[0], std::make_pair(100U | (1U << 30U), runs[0].first_block));
}

// TU-83-190
TEST(MetadataCommitterTest, MergesFollowingEccBlocksWhenTheDataRangeIsFragmented) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  FreeSpaceMap& physical = prepared.mounted->free_space->physical;
  const std::vector<std::uint32_t> taken = take_data_range(physical);
  ASSERT_GE(taken.size(), 6U);
  physical.release(taken[0], 2 * kLogicalBlocksPerEccBlock);
  for (std::size_t index = 3; index < taken.size(); index += 2) {
    physical.release(taken[index], kLogicalBlocksPerEccBlock);
  }
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(3);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::vector<DataRun>& runs = *allocated.value_or_null();
  ASSERT_EQ(runs.size(), 2U);
  EXPECT_EQ(runs[0].first_block, taken[0]);
  EXPECT_EQ(runs[0].ecc_blocks, 2U);
  EXPECT_EQ(runs[1].first_block, taken[3]);
  EXPECT_EQ(runs[1].ecc_blocks, 1U);
}

// TU-83-191
TEST(MetadataCommitterTest, MergesFollowingEccBlocksFromTheTailOfTheMetadataRange) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  ASSERT_FALSE(take_data_range(prepared.mounted->free_space->physical).empty());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<std::vector<DataRun>> allocated = session.committer.allocate_data(2);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  ASSERT_EQ(allocated.value_or_null()->size(), 1U);
  EXPECT_EQ(allocated.value_or_null()->front().ecc_blocks, 2U);
  EXPECT_LT(allocated.value_or_null()->front().first_block, fixture::kDataStartBlock);
}

// TU-83-206
TEST(MetadataCommitterTest, ReportsThePhysicalPartitionFreeBlocksOfABdRe) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const std::uint64_t reported = session.committer.free_blocks();

  // Then
  EXPECT_EQ(reported, session.committer.free_space().physical.free_blocks());
}

// TU-83-234
TEST(MetadataCommitterTest, AllocatesTheSameWithOrWithoutADeviceSessionOnABdRe) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  DeviceSession device = session.volume.lock().begin_session("allocate");

  // When
  const Result<std::vector<DataRun>> with_session = session.committer.allocate_data(device, 1);
  const Result<std::vector<DataRun>> without_session = session.committer.allocate_data(1);

  // Then
  ASSERT_NE(with_session.value_or_null(), nullptr);
  ASSERT_NE(without_session.value_or_null(), nullptr);
  EXPECT_NE(with_session.value_or_null()->front().first_block,
            without_session.value_or_null()->front().first_block);
  EXPECT_GE(with_session.value_or_null()->front().first_block, fixture::kDataStartBlock);
  EXPECT_GE(without_session.value_or_null()->front().first_block, fixture::kDataStartBlock);
}

// TU-83-235
TEST(MetadataCommitterTest, ReportsThatABdReIsNotWriteOnce) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const bool is_write_once = session.committer.is_write_once();

  // Then
  EXPECT_FALSE(is_write_once);
}

// LVID の type が Close か。
bool is_closed_on_disc(Prepared& prepared) {
  const std::optional<MountedVolume> after = prepared.volume.mount();
  return after.has_value() && after->layout.integrity.has_value() &&
         after->layout.integrity->integrity_type == 1U;
}

InjectionRule fail_integrity_writes() {
  return fail_times(kWrite12, fixture::kIntegrityLba, 0, 1000);
}

// TU-83-245
TEST(MetadataCommitterTest, OpensTheIntegrityDescriptorOnlyForTheFirstRecord) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<void> first = session.commit(full_request());
  ASSERT_EQ(first.error_if_failed(), nullptr);
  prepared.volume.device().add_injection_rule(fail_integrity_writes());

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
}

// TU-83-246
TEST(MetadataCommitterTest, ClosesWithTheValuesOfTheLastRecord) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  request.next_unique_id = 40;
  request.file_count = 7;
  request.directory_count = 3;
  const Result<void> committed = session.commit(request);
  ASSERT_EQ(committed.error_if_failed(), nullptr);

  // When
  const Result<void> closed = session.close();

  // Then
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->integrity_type, 1U);
  EXPECT_EQ(after->layout.integrity->next_unique_id, 40U);
  EXPECT_EQ(after->layout.integrity->file_count, 7U);
  EXPECT_EQ(after->layout.integrity->directory_count, 3U);
}

// TU-83-247
TEST(MetadataCommitterTest, WritesNothingOnCloseWithoutARecord) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  prepared.volume.device().add_injection_rule(fail_integrity_writes());

  // When
  const Result<void> closed = session.close();

  // Then
  EXPECT_EQ(closed.error_if_failed(), nullptr);
}

// TU-83-248
TEST(MetadataCommitterTest, LeavesTheDescriptorOpenWhenTheLastRecordFailed) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<void> first = session.commit(full_request());
  ASSERT_EQ(first.error_if_failed(), nullptr);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kFirstNewLba, 0, 3));
  ASSERT_EQ(code_of(session.commit(external_request())), ErrorCode::kDeviceIo);

  // When
  const Result<void> closed = session.close();

  // Then
  EXPECT_EQ(closed.error_if_failed(), nullptr);
  EXPECT_FALSE(is_closed_on_disc(prepared));
}

// TU-83-249
TEST(MetadataCommitterTest, ClosesAfterARecordThatSucceededFollowingAFailure) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kFirstNewLba, 0, 3));
  ASSERT_EQ(code_of(session.commit(external_request())), ErrorCode::kDeviceIo);
  const Result<void> second = session.commit(external_request());
  ASSERT_EQ(second.error_if_failed(), nullptr);

  // When
  const Result<void> closed = session.close();

  // Then
  EXPECT_EQ(closed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_closed_on_disc(prepared));
}

// TU-83-250
TEST(MetadataCommitterTest, WritesNothingOnCloseAfterRecordingStopped) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fail_in_place_writes(prepared);
  Session session(prepared.volume, *prepared.mounted);
  ASSERT_EQ(code_of(session.commit(full_request())), ErrorCode::kDeviceIo);

  // When
  const Result<void> closed = session.close();

  // Then
  EXPECT_EQ(closed.error_if_failed(), nullptr);
  EXPECT_FALSE(is_closed_on_disc(prepared));
}

// TU-83-251
TEST(MetadataCommitterTest, ReportsACloseThatCannotBeWritten) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const Result<void> committed = session.commit(full_request());
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  prepared.volume.device().add_injection_rule(fail_integrity_writes());

  // When
  const Result<void> closed = session.close();

  // Then
  EXPECT_EQ(code_of(closed), ErrorCode::kDeviceIo);
}

// TU-83-252
TEST(MetadataCommitterTest, OpensTheDescriptorAgainAfterItCouldNotBeOpened) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, fixture::kIntegrityLba, 0, 2));
  ASSERT_EQ(code_of(session.commit(full_request())), ErrorCode::kDeviceIo);
  ASSERT_TRUE(is_closed_on_disc(prepared));

  // When
  const Result<void> committed = session.commit(full_request());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_FALSE(is_closed_on_disc(prepared));
}

// File Entry を metadata_block(4) から 60 個置き、そのうち 2 つを書き直す要求。2 つは隣り合う ECC
// ブロックにある。
constexpr std::uint32_t kEntryFiles = 60;
constexpr Lba kSecondEntryEccLba = kEntryEccLba + kLogicalBlocksPerEccBlock;

CommitRequest entries_in_two_blocks() {
  CommitRequest request;
  for (const std::uint32_t block : {10U, 40U}) {
    request.entries.push_back(
        EntryRewrite{.icb = metadata_block(block),
                     .owner = OwnerAttributes{.mode = 0600, .uid = 0, .gid = 0},
                     .times = fixed_times(),
                     .link_count = 1});
  }
  return request;
}

// TU-83-254
TEST(MetadataCommitterTest, OverwritesAdjacentEccBlocksWithOneCommand) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, kEntryFiles);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kSecondEntryEccLba, 0, 1000));

  // When
  const Result<void> committed = session.commit(entries_in_two_blocks());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
}

// TU-83-255
TEST(MetadataCommitterTest, RecordsEachEccBlockAgainWhenTheMergedWriteFails) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, kEntryFiles);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  prepared.volume.device().add_injection_rule(fail_once(kWrite12, kEntryEccLba));

  // When
  const Result<void> committed = session.commit(entries_in_two_blocks());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
}

// TU-83-256
TEST(MetadataCommitterTest, StopsWhenOneOfTheMergedBlocksCannotBeWritten) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, kEntryFiles);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  prepared.volume.device().add_injection_rule(fail_once(kWrite12, kEntryEccLba));
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kSecondEntryEccLba, 0, 1000));

  // When
  const Result<void> committed = session.commit(entries_in_two_blocks());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(code_of(session.commit(entries_in_two_blocks())), ErrorCode::kReadOnly);
}

// TU-83-257
TEST(MetadataCommitterTest, WritesNewFileEntriesOverTwoEccBlocksWithOneCommand) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = full_request();
  constexpr std::uint32_t kCreatedCount = 40;
  for (std::uint32_t index = 0; index < kCreatedCount; ++index) {
    CreatedEntry entry = created_of(FileKind::kRegular);
    entry.unique_id += index;
    request.created.push_back(entry);
    request.directories.front().entries.push_back(
        DirectoryRecord{.name = "new" + std::to_string(index),
                        .icb = {},
                        .unique_id = static_cast<std::uint32_t>(entry.unique_id),
                        .is_directory = false,
                        .is_hidden = false,
                        .created = index});
  }
  prepared.volume.device().add_injection_rule(
      fail_times(kWrite12, kFirstNewLba + kLogicalBlocksPerEccBlock, 0, 1000));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = session.commit_placing(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const auto [first, last] = std::ranges::minmax(*committed.value_or_null(), {},
                                                 &LogicalBlockAddress::logical_block_number);
  ASSERT_EQ(fixture::kMetadataLba + first.logical_block_number, kFirstNewLba);
  EXPECT_GE(last.logical_block_number - first.logical_block_number, kLogicalBlocksPerEccBlock);
}

// TU-83-258
TEST(MetadataCommitterTest, WritesTheEntriesToSwitchFirstBeforeTheRest) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, kEntryFiles);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = entries_in_two_blocks();
  request.entries.erase(request.entries.begin());
  request.directories.push_back(full_request().directories.back());
  request.directories.back().switches_first = true;
  const std::vector<std::byte> dir_before =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kSecondEntryEccLba, 0, 1000));

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_NE(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock), dir_before);
}

// TU-83-259
TEST(MetadataCommitterTest, HasNoEccBlockOutsideTheMetadataPartition) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const std::optional<std::uint64_t> block = session.committer.ecc_block_of(1U << 30U);

  // Then
  EXPECT_EQ(block, std::nullopt);
}

// TU-83-260
TEST(MetadataCommitterTest, WritesNothingMoreWhenTheEntriesToSwitchFirstFail) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, kEntryFiles);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = entries_in_two_blocks();
  request.entries.erase(request.entries.begin());
  request.directories.push_back(full_request().directories.back());
  request.directories.back().switches_first = true;
  const std::vector<std::byte> later_before = prepared.volume.read_lba(fixture::kMetadataLba + 40);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kEntryEccLba, 0, 1000));

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kMetadataLba + 40), later_before);
}

// TU-83-261
TEST(MetadataCommitterTest, StopsWhenTheFirstOfTheMergedBlocksCannotBeRead) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, kEntryFiles);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  prepared.volume.device().add_injection_rule(fail_times(kRead10, kEntryEccLba, 0, 3));

  // When
  const Result<void> committed = session.commit(entries_in_two_blocks());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(code_of(session.commit(entries_in_two_blocks())), ErrorCode::kReadOnly);
}

// 切り替えの後に書く Metadata Bitmap の ECC ブロックを書けなくする。
void fail_last_bitmap_writes(Prepared& prepared) {
  const Lba bitmap = prepared.mounted->free_space->metadata_bitmap_lba;
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, ecc_of(bitmap), 1, 2));
}

// TU-83-262
TEST(MetadataCommitterTest, WarnsWhenTheBitmapsCannotBeUpdatedAfterSwitching) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  prepared.volume.logger().add_sink(std::move(sink));
  fail_last_bitmap_writes(prepared);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(std::ranges::any_of(records.records(), [](const std::string& record) {
    return record.find("space bitmaps were not updated") != std::string::npos;
  }));
}

// TU-83-263
TEST(MetadataCommitterTest, SucceedsWithoutWarningsAtTheErrorLevel) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.volume.logger().set_level(LogLevel::kError);
  fail_last_bitmap_writes(prepared);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
}

constexpr std::uint32_t kAfterMetadata = fixture::kMetadataExtentBlock + 512;
constexpr std::uint32_t kLargeDirectoryLinks = 3000;

// TU-83-336
TEST(MetadataCommitterTest, ExtendsTheMetadataFileInFrontOfTheDataRange) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  leave_only(prepared.mounted->free_space->physical, {{kAfterMetadata + 64, 512}});
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> entry = metadata_file_entry(prepared, targets.metadata_file_block);
  EXPECT_EQ(le32_of(entry, kEntryAllocationLengthOffset), 16U);
  EXPECT_EQ(le32_of(entry, ad_offset(entry) + 8), 512U * 2048U);
  EXPECT_EQ(le32_of(entry, ad_offset(entry) + 12), kAfterMetadata + 64);
}

// TU-83-337
TEST(MetadataCommitterTest, ExtendsTheMetadataFileWithScatteredEccBlocks) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  leave_every_other(prepared.mounted->free_space->physical, kAfterMetadata + 32, 20);
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const std::vector<std::byte> entry = metadata_file_entry(prepared, targets.metadata_file_block);
  EXPECT_EQ(le32_of(entry, kEntryAllocationLengthOffset), 17U * 8U);
  for (std::uint32_t index = 0; index < 16; ++index) {
    EXPECT_EQ(le32_of(entry, ad_offset(entry) + 8 + (std::size_t{index} * 8)), 32U * 2048U);
    EXPECT_EQ(le32_of(entry, ad_offset(entry) + 12 + (std::size_t{index} * 8)),
              kAfterMetadata + 32 + (index * 64));
  }
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 62U);
}

// TU-83-338
TEST(MetadataCommitterTest, SplitsADirectoryOverScatteredMetadataBlocks) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  leave_every_other(prepared.mounted->free_space->metadata, 64, 7);
  leave_only(prepared.mounted->free_space->physical, {});
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request(kLargeDirectoryLinks));

  // Then
  ASSERT_TRUE(succeeded(committed));
  EXPECT_GE(
      long_ads_of(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kRootBlock)).size(),
      2U);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(after->free_space->metadata.block_count(), 512U);
  EXPECT_EQ(after->tree.root()->children().size(), kLargeDirectoryLinks + 2U);
}

// TU-83-339
TEST(MetadataCommitterTest, ReleasesTheScatteredBlocksWhenTheExtensionCannotBePlanned) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  leave_every_other(prepared.mounted->free_space->physical, kAfterMetadata + 32, 2);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
  EXPECT_EQ(session.committer.free_space().physical.free_blocks(), 64U);
}

// TU-83-340
TEST(MetadataCommitterTest, DoesNotGatherEccBlocksSmallerThanTheAlignmentUnit) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.fill_metadata();
  prepared.mounted->free_space->metadata_alignment_blocks = 64;
  leave_every_other(prepared.mounted->free_space->physical, kAfterMetadata + 32, 20);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-341
TEST(MetadataCommitterTest, PlacesTheAllocationExtentDescriptorInFrontOfTheDataRange) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepare_crowded_extension(prepared));
  leave_only(prepared.mounted->free_space->physical,
             {{fixture::kDataStartBlock, 512}, {kAfterMetadata + 64, 32}});
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request());

  // Then
  ASSERT_TRUE(succeeded(committed));
  const auto [length, block] =
      last_short_ad(metadata_file_entry(prepared, targets.metadata_file_block));
  EXPECT_EQ(length >> 30U, 3U);
  EXPECT_EQ(block, kAfterMetadata + 64);
}

// TU-83-342
TEST(MetadataCommitterTest, UsesScatteredMetadataBlocksBeforeExtending) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  leave_every_other(prepared.mounted->free_space->metadata, 64, 7);
  leave_every_other(prepared.mounted->free_space->physical, kAfterMetadata + 32, 8);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(external_request(kLargeDirectoryLinks));

  // Then
  ASSERT_TRUE(succeeded(committed));
  EXPECT_EQ(session.committer.free_space().metadata.block_count(), 512U);
}

// TU-83-346
TEST(MetadataCommitterTest, ReturnsTheErrorWhenOpeningTheIntegrityFailsForAJournalKey) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  const std::vector<std::byte> before = metadata_file_entry(prepared, targets.metadata_file_block);
  Session session(prepared.volume, *prepared.mounted);
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, std::nullopt, 0, 100));

  // When
  Result<void> recorded;
  {
    DeviceSession device = prepared.volume.lock().begin_session("record-journal-key");
    recorded = session.committer.record_journal_key(device, JournalKey{}, IntegrityValues{});
  }

  // Then
  EXPECT_FALSE(succeeded(recorded));
  EXPECT_EQ(metadata_file_entry(prepared, targets.metadata_file_block), before);
}

// Physical Partition の空きを `free` だけにした、Metadata File を伸ばすときに別に要る数。
std::optional<std::uint64_t> overhead_with(Prepared& prepared,
                                           std::initializer_list<BlockRange> free) {
  leave_only(prepared.mounted->free_space->physical, free);
  const Session session(prepared.volume, *prepared.mounted);
  return session.committer.extension_overhead();
}

// TU-83-348
TEST(MetadataCommitterTest, NeedsNothingElseToExtendASmallMetadataFile) {
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());

  EXPECT_EQ(overhead_with(prepared, {{kAfterMetadata + 32, 32}}), 0U);
}

// TU-83-349
TEST(MetadataCommitterTest, NeedsSpaceToMoveTheMetadataBitmap) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  FreeSpaceMap& metadata = prepared.mounted->free_space->metadata;
  // 1 ブロックの Space Bitmap Descriptor に入るのは、2,048 − 24 バイト分のビットまでである。
  constexpr std::uint32_t kBlocksInOneBlock = (2048 - 24) * 8;
  metadata.append_span(FreeSpaceSpan{.first_block = metadata.block_count(),
                                     .block_count = kBlocksInOneBlock - metadata.block_count(),
                                     .first_lba = 0});

  EXPECT_EQ(overhead_with(prepared, {{kAfterMetadata + 32, 32}}), 1U);
}

// TU-83-350
TEST(MetadataCommitterTest, NeedsSpaceForAnotherAllocationExtentDescriptor) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  FreeSpaceMap& metadata = prepared.mounted->free_space->metadata;
  while (metadata.spans().size() < 99) {
    metadata.append_span(
        FreeSpaceSpan{.first_block = metadata.block_count(), .block_count = 32, .first_lba = 0});
  }

  EXPECT_EQ(overhead_with(prepared, {{kAfterMetadata + 32, 32}}), 1U);
}

// TU-83-351
TEST(MetadataCommitterTest, CannotExtendWithBlocksSmallerThanTheAlignmentUnit) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.mounted->free_space->metadata_alignment_blocks = 64;

  EXPECT_FALSE(
      overhead_with(prepared, {{kAfterMetadata + 64, 32}, {kAfterMetadata + 192, 32}}).has_value());
}

// TU-83-352
TEST(MetadataCommitterTest, KeepsTheFreeSpaceWhenLookingForAnAlignedExtension) {
  // Given
  Prepared prepared(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(prepared.mounted.has_value());
  prepared.mounted->free_space->metadata_alignment_blocks = 64;
  leave_only(prepared.mounted->free_space->physical, {{fixture::kDataStartBlock, 1024}});
  const Session session(prepared.volume, *prepared.mounted);

  // When
  const std::optional<std::uint64_t> overhead = session.committer.extension_overhead();

  // Then
  EXPECT_TRUE(overhead.has_value());
  EXPECT_EQ(session.committer.free_space().physical.free_blocks(), 1024U);
}

// 知らせた候補と、その前に上書きした ECC ブロックを覚える
class CandidateNotices final : public OverwriteObserver {
 public:
  void before_overwrite(std::span<const EccImage> images) override {
    for (const EccImage& image : images) {
      overwritten.push_back(image.lba);
    }
  }
  void before_reclaimable(const BlockCandidates& added) override {
    for (const BlockRange& range : added.physical) {
      physical.emplace_back(range, overwritten.size());
    }
    for (const BlockRange& range : added.metadata) {
      metadata.emplace_back(range, overwritten.size());
    }
  }
  void after_commit(std::optional<std::uint64_t> /*recorded_blocks*/,
                    const BlockCandidates& /*remaining*/) override {}
  void after_incomplete_commit() override {}
  void after_recovery(const BlockCandidates& /*remaining*/) override {}
  [[nodiscard]] bool is_recording_overwrites() const noexcept override { return true; }

  std::vector<Lba> overwritten;
  // 範囲と、それまでの上書きの数
  std::vector<std::pair<BlockRange, std::size_t>> physical;
  std::vector<std::pair<BlockRange, std::size_t>> metadata;
};

// TU-83-361
TEST(MetadataCommitterTest, NotifiesTheOldMetadataBitmapBeforeMovingIt) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepare_bitmap_move(prepared));
  const CommitTargets targets =
      *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
  Session session(prepared.volume, *prepared.mounted);
  const auto old_block = static_cast<std::uint32_t>(
      session.committer.free_space().metadata_bitmap_lba - targets.partition_start);
  CandidateNotices notices;
  session.committer.set_observer(&notices);

  // When
  ASSERT_TRUE(succeeded(session.commit(external_request())));

  // Then
  const auto noticed = std::ranges::find_if(notices.physical, [old_block](const auto& notice) {
    return notice.first.first_block == old_block;
  });
  ASSERT_NE(noticed, notices.physical.end());
  const Lba entry_ecc = ecc_of(targets.partition_start + targets.metadata_bitmap_file_block);
  const auto moved = std::ranges::find(notices.overwritten, entry_ecc);
  ASSERT_NE(moved, notices.overwritten.end());
  EXPECT_LE(noticed->second,
            static_cast<std::size_t>(std::distance(notices.overwritten.begin(), moved)));
}

constexpr BlockRange kLastFree{.first_block = 480, .block_count = 32};

// 作る File Entry が kLastFree に入り、内容が入らずに Metadata File を伸ばす要求
CommitRequest creating_past_the_end() {
  constexpr std::uint32_t kLinks = 400;
  std::vector<DirectoryRecord> links;
  links.reserve(kLinks);
  for (std::uint32_t index = 0; index < kLinks; ++index) {
    links.push_back(DirectoryRecord{.name = std::to_string(index) + std::string(200, 'n'),
                                    .icb = metadata_block(fixture::kFileBlock),
                                    .unique_id = static_cast<std::uint32_t>(fixture::kFileUniqueId),
                                    .is_directory = false,
                                    .is_hidden = false,
                                    .created = std::nullopt});
  }
  return fixture::creating_in(metadata_block(fixture::kDirBlock), std::move(links), "new", 200,
                              true);
}

// Metadata Bitmap を移す記録で知らせた候補
struct MovedBitmap {
  MovedBitmap() {
    if (!prepare_bitmap_move(prepared)) {
      return;
    }
    prepared.mounted->free_space->metadata.release(kLastFree.first_block, kLastFree.block_count);
    const CommitTargets targets =
        *commit_targets_of(prepared.mounted->layout, fixture::kDataStartBlock);
    Session session(prepared.volume, *prepared.mounted);
    session.committer.set_observer(&notices);
    const Lba lba = targets.partition_start + targets.metadata_bitmap_file_block;
    is_recorded = succeeded(session.commit(creating_past_the_end()));
    const auto moved = std::ranges::find(notices.overwritten, ecc_of(lba));
    overwrites_before = static_cast<std::size_t>(std::distance(notices.overwritten.begin(), moved));
  }

  // kLastFree の先頭のブロックを含む知らせの、それまでの上書きの数
  [[nodiscard]] std::vector<std::size_t> noticed_at() const {
    std::vector<std::size_t> found;
    for (const auto& [range, overwrites] : notices.metadata) {
      if (range.first_block <= kLastFree.first_block &&
          kLastFree.first_block - range.first_block < range.block_count) {
        found.push_back(overwrites);
      }
    }
    return found;
  }

  Prepared prepared;
  CandidateNotices notices;
  bool is_recorded = false;
  std::size_t overwrites_before = 0;  // Metadata Bitmap を移す前の上書きの数
};

// TU-83-372
TEST(MetadataCommitterTest, NotifiesTheNewMetadataBlocksBeforeMovingTheMetadataBitmap) {
  const MovedBitmap moved;

  ASSERT_TRUE(moved.is_recorded);
  ASSERT_LT(moved.overwrites_before, moved.notices.overwritten.size());
  ASSERT_FALSE(moved.noticed_at().empty());
  EXPECT_LE(moved.noticed_at().front(), moved.overwrites_before);
}

// TU-83-373
TEST(MetadataCommitterTest, NotifiesANewMetadataBlockOnceWhenTheMetadataBitmapMoves) {
  const MovedBitmap moved;

  ASSERT_TRUE(moved.is_recorded);
  EXPECT_EQ(moved.noticed_at().size(), 1U);
}

// 1 回の知らせごとに、受け取った ECC ブロックの位置を覚える
class OverwriteCalls final : public OverwriteObserver {
 public:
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
  [[nodiscard]] bool is_recording_overwrites() const noexcept override { return true; }

  std::vector<std::vector<Lba>> calls;
};

// TU-83-382
TEST(MetadataCommitterTest, NotifiesEveryBlockToSwitchBeforeWritingTheFirst) {
  // Given: 切り替える最初の ECC ブロックを書けない
  Prepared prepared(fixture::kSmallDiscBlocks, kEntryFiles);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  OverwriteCalls observer;
  session.committer.set_observer(&observer);
  CommitRequest request = entries_in_two_blocks();
  request.entries.erase(request.entries.begin());
  request.directories.push_back(full_request().directories.back());
  request.directories.back().switches_first = true;
  prepared.volume.device().add_injection_rule(fail_times(kWrite12, kEntryEccLba, 0, 1000));

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  ASSERT_FALSE(observer.calls.empty());
  EXPECT_EQ(observer.calls.back(), (std::vector<Lba>{kEntryEccLba, kSecondEntryEccLba}));
}

// TU-83-385
TEST(MetadataCommitterTest, SwitchesNothingWhenOneOfTheBlocksCannotBeRead) {
  // Given
  Prepared prepared(fixture::kSmallDiscBlocks, kEntryFiles);
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = entries_in_two_blocks();
  request.entries.erase(request.entries.begin());
  request.directories.push_back(full_request().directories.back());
  request.directories.back().switches_first = true;
  const std::vector<std::byte> dir_before =
      prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock);
  prepared.volume.device().add_injection_rule(fail_times(kRead10, kSecondEntryEccLba, 0, 2));

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kDeviceIo);
  EXPECT_EQ(prepared.volume.read_lba(fixture::kMetadataLba + fixture::kDirBlock), dir_before);
}

// TU-83-389
TEST(MetadataCommitterTest, WritesThePermissionsOfACreatedFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      session.commit_placing(creating(created_of(FileKind::kRegular)));

  // Then
  const std::vector<LogicalBlockAddress>* locations = committed.value_or_null();
  ASSERT_NE(locations, nullptr);
  ASSERT_EQ(locations->size(), 1U);
  const std::vector<std::byte> entry =
      prepared.volume.read_lba(fixture::kMetadataLba + locations->front().logical_block_number);
  EXPECT_EQ(le32_of(entry, 44), 0x7884U);
}

// TU-83-390
TEST(MetadataCommitterTest, ReplacesThePermissionsThatAnotherImplementationRecorded) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const Lba file_lba = fixture::kMetadataLba + fixture::kFileBlock;
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = fixture::kFileBlock,
                                        .file_type = 5,
                                        .icb_flags = 1,
                                        .allocation_descriptors = {},
                                        .permissions = 0x7FFF,
                                        .unique_id = fixture::kFileUniqueId});
  ASSERT_TRUE(prepared.volume.write_lba(file_lba, entry));
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request = file_request({}, 0);
  request.files[0].owner = OwnerAttributes{.mode = 0100640U, .uid = 1000, .gid = 100};

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(le32_of(prepared.volume.read_lba(file_lba), 44), 0x7880U);
}

}  // namespace
}  // namespace rurifs
