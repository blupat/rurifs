#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/xattr_space.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/writable_volume.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

using fixture::MountedVolume;
using fixture::WritableVolume;

constexpr Ino kFileIno = fixture::kFileUniqueId + 2;
constexpr Ino kDirIno = fixture::kDirUniqueId + 2;

LogicalBlockAddress metadata_block(std::uint32_t block) {
  return LogicalBlockAddress{.logical_block_number = block,
                             .partition_reference_number = fixture::kMetadataReference};
}

std::vector<std::byte> bytes_of(std::size_t size, char fill) {
  return std::vector<std::byte>(size, static_cast<std::byte>(fill));
}

// `name` に `size` バイトの値を持つ空間。`room` が小さければ icb 側に入る
ExtendedAttributeSpaces spaces_with(std::string_view name, std::size_t size, std::size_t room) {
  const std::vector<std::byte> value = bytes_of(size, 'v');
  Result<ExtendedAttributeSpaces> made =
      with_xattr({}, name, std::span<const std::byte>{value}, room);
  const ExtendedAttributeSpaces* spaces = made.value_or_null();
  return spaces == nullptr ? ExtendedAttributeSpaces{} : *spaces;
}

std::vector<std::string> names_of(const Node* node) {
  Logger logger;
  std::vector<std::string> names;
  if (node == nullptr) {
    return names;
  }
  for (const XattrEntry& entry : collect_xattrs(node->xattr_spaces(), logger)) {
    names.push_back(entry.name);
  }
  return names;
}

struct Prepared {
  Prepared() : is_ready(volume.format() && volume.populate()) {
    if (is_ready) {
      mounted = volume.mount();
    }
  }

  WritableVolume volume;
  bool is_ready = false;
  std::optional<MountedVolume> mounted;
};

struct Session {
  Session(WritableVolume& target, MountedVolume& mounted)
      : volume(target),
        committer(*commit_targets_of(mounted.layout, fixture::kDataStartBlock),
                  std::move(*mounted.free_space), target.logger(), DataWriteMode::kVerified, 0) {}

  [[nodiscard]] Result<void> commit(const CommitRequest& request) {
    DeviceSession session = volume.lock().begin_session("commit");
    const Result<std::vector<LogicalBlockAddress>> committed = committer.commit(session, request);
    const Error* error = committed.error_if_failed();
    if (error != nullptr) {
      return *error;
    }
    return {};
  }

  WritableVolume& volume;
  MetadataCommitter committer;
};

FileRewrite file_rewrite(AttributeChange attributes) {
  return FileRewrite{.icb = metadata_block(fixture::kFileBlock),
                     .extents = {},
                     .information_length = 0,
                     .released = {},
                     .times = Timestamps{},
                     .owner = std::nullopt,
                     .created = std::nullopt,
                     .link_count = std::nullopt,
                     .attributes = std::move(attributes)};
}

CommitRequest file_request(AttributeChange attributes) {
  CommitRequest request;
  request.files.push_back(file_rewrite(std::move(attributes)));
  request.next_unique_id = fixture::kNextUniqueId;
  request.file_count = 2;
  request.directory_count = 2;
  return request;
}

constexpr std::size_t kIcbField = 136;
constexpr std::size_t kFileTypeOffset = 27;

std::uint32_t le32(const std::vector<std::byte>& data, std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= std::to_integer<std::uint32_t>(data[offset + index]) << (8 * index);
  }
  return value;
}

// file の File Entry の Extended Attribute ICB の欄（長さと位置）
std::pair<std::uint32_t, std::uint32_t> icb_field(WritableVolume& volume) {
  const std::vector<std::byte> entry = volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  return {le32(entry, kIcbField), le32(entry, kIcbField + 4)};
}

std::uint64_t metadata_free(const MountedVolume& mounted) {
  return mounted.free_space->metadata.free_blocks();
}

// file の File Entry を、Extended Attribute ICB が `block` を指すものに書き換え、マウントし直す
bool point_file_icb(Prepared& prepared, std::uint32_t block, std::uint16_t partition) {
  const bool written = prepared.volume.write_metadata_block(
      fixture::kFileBlock,
      image::build_extended_file_entry({.tag_location = fixture::kFileBlock,
                                        .file_type = 5,
                                        .icb_flags = 3,
                                        .allocation_descriptors = {},
                                        .permissions = image::kAllPermissionsGranted,
                                        .extended_attribute_icb_block = block,
                                        .extended_attribute_icb_partition = partition,
                                        .extended_attribute_icb_length = kLogicalBlockSize,
                                        .unique_id = fixture::kFileUniqueId}));
  prepared.mounted = prepared.volume.mount();
  return written && prepared.mounted.has_value();
}

// Metadata Partition の空きを、`kept_ecc_blocks` 個の ECC ブロックを残して埋める
void fill_metadata(MountedVolume& mounted, std::uint32_t kept_ecc_blocks) {
  constexpr AllocationWindow kAll{
      .first_block = 0, .end_block = 0xFFFFFFFF, .direction = AllocationDirection::kForward};
  std::vector<std::uint32_t> taken;
  while (true) {
    const std::optional<std::uint32_t> block = mounted.free_space->metadata.allocate(1, 1, kAll);
    if (!block.has_value()) {
      break;
    }
    taken.push_back(*block);
  }
  for (std::uint32_t index = 0; index < kept_ecc_blocks && index < taken.size(); ++index) {
    mounted.free_space->metadata.release(taken[taken.size() - 1 - index],
                                         kLogicalBlocksPerEccBlock);
  }
}

// Physical Partition の空きを埋める
void fill_physical(MetadataCommitter& committer) {
  while (true) {
    Result<std::vector<DataRun>> runs = committer.allocate_data(1);
    if (runs.value_or_null() == nullptr) {
      break;
    }
  }
}

std::optional<ErrorCode> code_of(const Result<void>& result) {
  const Error* error = result.error_if_failed();
  return error == nullptr ? std::nullopt : std::make_optional(error->code);
}

// TU-83-290
TEST(MetadataCommitterXattrTest, RecordsTheEmbeddedSpaceOfAFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(
      file_request({.embedded = spaces_with("user.a", 3, 2048).embedded, .icb = std::nullopt}));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(names_of(after->tree.node(kFileIno)), std::vector<std::string>{"user.a"});
}

// TU-83-291
TEST(MetadataCommitterXattrTest, RecordsTheEmbeddedSpaceOfADirectory) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request;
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
      .switches_first = false,
      .attributes = {.embedded = spaces_with("user.d", 3, 2048).embedded, .icb = std::nullopt}});
  request.next_unique_id = fixture::kNextUniqueId;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(names_of(after->tree.node(kDirIno)), std::vector<std::string>{"user.d"});
}

// TU-83-292
TEST(MetadataCommitterXattrTest, RecordsTheEmbeddedSpaceOfAnEmbeddedFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request;
  request.entries.push_back(EntryRewrite{
      .icb = metadata_block(fixture::kFileBlock),
      .owner = OwnerAttributes{.mode = 0644, .uid = 0, .gid = 0},
      .times = Timestamps{},
      .link_count = 1,
      .attributes = {.embedded = spaces_with("user.e", 3, 2048).embedded, .icb = std::nullopt}});
  request.next_unique_id = fixture::kNextUniqueId;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(names_of(after->tree.node(kFileIno)), std::vector<std::string>{"user.e"});
}

// TU-83-293
TEST(MetadataCommitterXattrTest, RecordsAnExtendedAttributeIcb) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(
      file_request({.embedded = std::nullopt, .icb = spaces_with("user.big", 4096, 0).icb}));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* node = after->tree.node(kFileIno);
  ASSERT_NE(node, nullptr);
  ASSERT_NE(node->xattr_spaces(), nullptr);
  EXPECT_FALSE(node->xattr_spaces()->icb.empty());
  EXPECT_EQ(names_of(node), std::vector<std::string>{"user.big"});
  const auto [length, block] = icb_field(prepared.volume);
  ASSERT_NE(length, 0U);
  const std::vector<std::byte> icb = prepared.volume.read_lba(fixture::kMetadataLba + block);
  EXPECT_EQ(std::to_integer<int>(icb[kFileTypeOffset]), 8);
}

// TU-83-294
TEST(MetadataCommitterXattrTest, ReleasesTheReplacedExtendedAttributeIcb) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::uint64_t initial = metadata_free(*prepared.mounted);
  {
    Session first(prepared.volume, *prepared.mounted);
    const Result<void> recorded = first.commit(
        file_request({.embedded = std::nullopt, .icb = spaces_with("user.big", 4096, 0).icb}));
    ASSERT_EQ(recorded.error_if_failed(), nullptr);
  }
  std::optional<MountedVolume> middle = prepared.volume.mount();
  ASSERT_TRUE(middle.has_value());
  ASSERT_LT(metadata_free(*middle), initial);
  Session second(prepared.volume, *middle);

  // When
  const Result<void> committed =
      second.commit(file_request({.embedded = std::nullopt, .icb = std::vector<std::byte>{}}));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_TRUE(names_of(after->tree.node(kFileIno)).empty());
  EXPECT_EQ(icb_field(prepared.volume).first, 0U);
  EXPECT_EQ(metadata_free(*after), initial);
}

// TU-83-295
TEST(MetadataCommitterXattrTest, RecordsTheSpaceOfACreatedFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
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
                                  .is_hidden = false,
                                  .created = std::nullopt},
                  DirectoryRecord{.name = "new",
                                  .icb = {},
                                  .unique_id = static_cast<std::uint32_t>(fixture::kNextUniqueId),
                                  .is_directory = false,
                                  .is_hidden = false,
                                  .created = 0}},
      .owner = std::nullopt,
      .times = std::nullopt,
      .created = std::nullopt,
      .parent_created = std::nullopt,
      .link_count = std::nullopt,
      .switches_first = false});
  request.created.push_back(
      CreatedEntry{.kind = FileKind::kRegular,
                   .unique_id = fixture::kNextUniqueId,
                   .owner = OwnerAttributes{.mode = 0644, .uid = 0, .gid = 0},
                   .times = Timestamps{},
                   .link_count = 1,
                   .symlink_target = {},
                   .attributes = {.embedded = spaces_with("user.n", 3, 2048).embedded,
                                  .icb = spaces_with("user.m", 4096, 0).icb}});
  request.next_unique_id = fixture::kNextUniqueId + 1;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(names_of(after->tree.node(fixture::kNextUniqueId + 2)),
            (std::vector<std::string>{"user.n", "user.m"}));
}

// TU-83-296
TEST(MetadataCommitterXattrTest, RefusesAnEmbeddedSpaceThatDoesNotFit) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(
      file_request({.embedded = spaces_with("user.a", 1840, 4096).embedded, .icb = std::nullopt}));

  // Then
  const Error* error = committed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoSpace);
}

// TU-83-298
TEST(MetadataCommitterXattrTest, ReleasesTheExtendedAttributeIcbOfARemovedFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  const std::uint64_t initial = metadata_free(*prepared.mounted);
  {
    Session first(prepared.volume, *prepared.mounted);
    const Result<void> recorded = first.commit(
        file_request({.embedded = std::nullopt, .icb = spaces_with("user.big", 4096, 0).icb}));
    ASSERT_EQ(recorded.error_if_failed(), nullptr);
  }
  std::optional<MountedVolume> middle = prepared.volume.mount();
  ASSERT_TRUE(middle.has_value());
  Session second(prepared.volume, *middle);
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
                                  .created = std::nullopt}},
      .owner = std::nullopt,
      .times = std::nullopt,
      .created = std::nullopt,
      .parent_created = std::nullopt,
      .link_count = std::nullopt,
      .switches_first = false});
  request.removed.push_back(RemovedEntry{
      .icb = metadata_block(fixture::kFileBlock), .is_directory = false, .released = {}});
  request.next_unique_id = fixture::kNextUniqueId;

  // When
  const Result<void> committed = second.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(metadata_free(*after), initial + 1);
}

// TU-83-297
TEST(MetadataCommitterXattrTest, RecordsAnExtendedAttributeIcbOnAWriteOnceDisc) {
  // Given
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  fixture::Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  constexpr std::uint64_t kFileId = 201;
  const Result<std::vector<LogicalBlockAddress>> created = recording.commit(fixture::creating_in(
      fixture::metadata_block(fixture::kBdrRootBlock), {}, "file", kFileId, false));
  const std::vector<LogicalBlockAddress>* location = created.value_or_null();
  ASSERT_NE(location, nullptr);
  CommitRequest request;
  request.files.push_back(FileRewrite{
      .icb = location->front(),
      .extents = {},
      .information_length = 0,
      .released = {},
      .times = Timestamps{},
      .owner = std::nullopt,
      .created = std::nullopt,
      .link_count = std::nullopt,
      .attributes = {.embedded = std::nullopt, .icb = spaces_with("user.big", 4096, 0).icb}});
  request.next_unique_id = kFileId + 1;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<fixture::Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(names_of(after->tree.node(kFileId + 2)), std::vector<std::string>{"user.big"});
}

// TU-83-299
TEST(MetadataCommitterXattrTest, RecordsALargeEmbeddedSpaceOfADirectoryWithEmbeddedContent) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  const ExtendedAttributeSpaces spaces = spaces_with("user.d", 1700, 1800);
  ASSERT_FALSE(spaces.embedded.empty());
  CommitRequest request;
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
      .switches_first = false,
      .attributes = {.embedded = spaces.embedded, .icb = std::nullopt}});
  request.next_unique_id = fixture::kNextUniqueId;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(names_of(after->tree.node(kDirIno)), std::vector<std::string>{"user.d"});
}

// TU-83-300
TEST(MetadataCommitterXattrTest, RecordsALargeEmbeddedSpaceOfAFileWithSeveralExtents) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  std::vector<FileExtent> extents;
  extents.reserve(3);
  for (std::uint64_t index = 0; index < 3; ++index) {
    extents.push_back(FileExtent{.file_offset = index * kLogicalBlockSize,
                                 .length = kLogicalBlockSize,
                                 .location = {},
                                 .kind = ExtentKind::kNotAllocated});
  }
  {
    Session first(prepared.volume, *prepared.mounted);
    CommitRequest request = file_request({});
    request.files[0].extents = extents;
    request.files[0].information_length = std::uint64_t{3} * kLogicalBlockSize;
    const Result<void> recorded = first.commit(request);
    ASSERT_EQ(recorded.error_if_failed(), nullptr);
  }
  std::optional<MountedVolume> middle = prepared.volume.mount();
  ASSERT_TRUE(middle.has_value());
  Session second(prepared.volume, *middle);
  CommitRequest request =
      file_request({.embedded = spaces_with("user.f", 1700, 1800).embedded, .icb = std::nullopt});
  request.files[0].extents = extents;
  request.files[0].information_length = std::uint64_t{3} * kLogicalBlockSize;

  // When
  const Result<void> committed = second.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(names_of(after->tree.node(kFileIno)), std::vector<std::string>{"user.f"});
}

// TU-83-301
TEST(MetadataCommitterXattrTest, RecordsAnExtendedAttributeIcbOfAFileEntry) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.volume.rewrite_as_file_entries());
  prepared.mounted = prepared.volume.mount();
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(
      file_request({.embedded = std::nullopt, .icb = spaces_with("user.big", 4096, 0).icb}));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(names_of(after->tree.node(kFileIno)), std::vector<std::string>{"user.big"});
}

// TU-83-302
TEST(MetadataCommitterXattrTest, KeepsTheExternalContentOfADirectory) {
  // Given
  WritableVolume volume;
  ASSERT_TRUE(volume.format());
  ASSERT_TRUE(volume.populate(64));
  std::optional<MountedVolume> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  std::vector<DirectoryRecord> entries;
  for (const DirEntry& child : mounted->tree.root()->children()) {
    const Node* node = mounted->tree.node(child.ino);
    entries.push_back(DirectoryRecord{.name = child.name,
                                      .icb = node->icb(),
                                      .unique_id = child.unique_id,
                                      .is_directory = child.kind == FileKind::kDirectory,
                                      .is_hidden = child.hidden,
                                      .created = std::nullopt});
  }
  Session session(volume, *mounted);
  CommitRequest request;
  request.directories.push_back(DirectoryRewrite{
      .icb = metadata_block(fixture::kRootBlock),
      .parent = metadata_block(fixture::kRootBlock),
      .parent_unique_id = 0,
      .entries = std::move(entries),
      .owner = std::nullopt,
      .times = std::nullopt,
      .created = std::nullopt,
      .parent_created = std::nullopt,
      .link_count = std::nullopt,
      .switches_first = false,
      .attributes = {.embedded = spaces_with("user.r", 3, 2048).embedded, .icb = std::nullopt}});
  request.next_unique_id = fixture::kNextUniqueId;

  // When
  const Result<void> committed = session.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(names_of(after->tree.root()), std::vector<std::string>{"user.r"});
  EXPECT_EQ(after->tree.root()->children().size(), mounted->tree.root()->children().size());
}

// TU-83-303
TEST(MetadataCommitterXattrTest, FailsWhenTheIcbOfARemovedFileCannotBeRead) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(point_file_icb(prepared, 20, fixture::kMetadataReference));
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request;
  request.removed.push_back(RemovedEntry{
      .icb = metadata_block(fixture::kFileBlock), .is_directory = false, .released = {}});

  // When
  const Result<void> committed = session.commit(request);

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-83-304
TEST(MetadataCommitterXattrTest, RefusesAnEmbeddedSpaceThatDoesNotFitAnEntry) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request;
  request.entries.push_back(EntryRewrite{
      .icb = metadata_block(fixture::kFileBlock),
      .owner = OwnerAttributes{.mode = 0644, .uid = 0, .gid = 0},
      .times = Timestamps{},
      .link_count = 1,
      .attributes = {.embedded = spaces_with("user.e", 1900, 4096).embedded, .icb = std::nullopt}});

  // When / Then
  EXPECT_EQ(code_of(session.commit(request)), ErrorCode::kNoSpace);
}

// TU-83-305
TEST(MetadataCommitterXattrTest, RefusesAnEmbeddedSpaceThatDoesNotFitACreatedEntry) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request;
  request.created.push_back(CreatedEntry{
      .kind = FileKind::kRegular,
      .unique_id = fixture::kNextUniqueId,
      .owner = OwnerAttributes{.mode = 0644, .uid = 0, .gid = 0},
      .times = Timestamps{},
      .link_count = 1,
      .symlink_target = {},
      .attributes = {.embedded = spaces_with("user.n", 1900, 4096).embedded, .icb = std::nullopt}});
  request.next_unique_id = fixture::kNextUniqueId + 1;

  // When / Then
  EXPECT_EQ(code_of(session.commit(request)), ErrorCode::kNoSpace);
}

// TU-83-306
TEST(MetadataCommitterXattrTest, RefusesAnEmbeddedSpaceThatDoesNotFitADirectory) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  Session session(prepared.volume, *prepared.mounted);
  CommitRequest request;
  request.directories.push_back(DirectoryRewrite{
      .icb = metadata_block(fixture::kDirBlock),
      .parent = metadata_block(fixture::kRootBlock),
      .parent_unique_id = 0,
      .entries = {},
      .owner = std::nullopt,
      .times = std::nullopt,
      .created = std::nullopt,
      .parent_created = std::nullopt,
      .link_count = std::nullopt,
      .switches_first = false,
      .attributes = {.embedded = spaces_with("user.d", 1900, 4096).embedded, .icb = std::nullopt}});

  // When / Then
  EXPECT_EQ(code_of(session.commit(request)), ErrorCode::kNoSpace);
}

// TU-83-307
TEST(MetadataCommitterXattrTest, ReplacesAnIcbOutsideTheMetadataPartitionWithoutReleasingIt) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(point_file_icb(prepared, 20, fixture::kPhysicalReference));
  const std::uint64_t before = metadata_free(*prepared.mounted);
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed = session.commit(
      file_request({.embedded = std::nullopt, .icb = spaces_with("user.big", 4096, 0).icb}));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = prepared.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(names_of(after->tree.node(kFileIno)), std::vector<std::string>{"user.big"});
  EXPECT_LT(metadata_free(*after), before);
}

// TU-83-308
TEST(MetadataCommitterXattrTest, FailsWhenTheIcbIsOutsideTheMetadataFile) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(point_file_icb(prepared, 0x00FFFFFF, fixture::kMetadataReference));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed =
      session.commit(file_request({.embedded = std::nullopt, .icb = std::vector<std::byte>{}}));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kCorruptExtentList);
}

// TU-83-309
TEST(MetadataCommitterXattrTest, FailsWhenTheIcbIsNotAFileEntry) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(point_file_icb(prepared, 20, fixture::kMetadataReference));
  Session session(prepared.volume, *prepared.mounted);

  // When
  const Result<void> committed =
      session.commit(file_request({.embedded = std::nullopt, .icb = std::vector<std::byte>{}}));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-83-310
TEST(MetadataCommitterXattrTest, RefusesAnIcbWithoutSpaceForItsEntry) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fill_metadata(*prepared.mounted, 0);
  Session session(prepared.volume, *prepared.mounted);
  fill_physical(session.committer);

  // When
  const Result<void> committed = session.commit(
      file_request({.embedded = std::nullopt, .icb = spaces_with("user.big", 4096, 0).icb}));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-311
TEST(MetadataCommitterXattrTest, RefusesAnIcbWithoutSpaceForItsContent) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fill_metadata(*prepared.mounted, 1);
  Session session(prepared.volume, *prepared.mounted);
  fill_physical(session.committer);

  // When
  const Result<void> committed = session.commit(
      file_request({.embedded = std::nullopt, .icb = spaces_with("user.big", 65536, 0).icb}));

  // Then
  EXPECT_EQ(code_of(committed), ErrorCode::kNoSpace);
}

// TU-83-312
TEST(MetadataCommitterXattrTest, RefusesAnIcbOfACreatedEntryWithoutSpace) {
  // Given
  Prepared prepared;
  ASSERT_TRUE(prepared.mounted.has_value());
  fill_metadata(*prepared.mounted, 1);
  Session session(prepared.volume, *prepared.mounted);
  fill_physical(session.committer);
  CommitRequest request;
  request.created.push_back(CreatedEntry{
      .kind = FileKind::kRegular,
      .unique_id = fixture::kNextUniqueId,
      .owner = OwnerAttributes{.mode = 0644, .uid = 0, .gid = 0},
      .times = Timestamps{},
      .link_count = 1,
      .symlink_target = {},
      .attributes = {.embedded = std::nullopt, .icb = spaces_with("user.big", 65536, 0).icb}});
  request.next_unique_id = fixture::kNextUniqueId + 1;

  // When / Then
  EXPECT_EQ(code_of(session.commit(request)), ErrorCode::kNoSpace);
}

}  // namespace
}  // namespace rurifs
