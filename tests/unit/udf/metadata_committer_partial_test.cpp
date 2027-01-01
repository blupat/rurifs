#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/crc_ccitt.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/failing_reads.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

using fixture::MountedVolume;
using fixture::WritableVolume;

constexpr std::uint32_t kExtraFiles = 100;
// populate(100) のルートの内容の位置（ファイルの File Entry の後ろ）と長さ。
constexpr std::uint32_t kContentBlock = fixture::kInnerBlock + 1 + kExtraFiles;
constexpr std::size_t kParentFidSize = 40;
constexpr std::size_t kNamedFidSize = 44;
// 内容のために使用中にするブロックの数。
constexpr std::uint32_t kMarkedBlocks = 64;
// 名前を長くすると内容が 2 ECC ブロックになり、ECC ブロックの先頭から始まるファイルの数。
constexpr std::uint32_t kTwoEccBlocksOfFiles = 379;
constexpr std::uint8_t kDeletedBit = 0x04;

std::uint32_t le32_of(std::span<const std::byte> data, std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= std::to_integer<std::uint32_t>(data[offset + index]) << (8 * index);
  }
  return value;
}

std::uint32_t le16_of(std::span<const std::byte> data, std::size_t offset) {
  return std::to_integer<std::uint32_t>(data[offset]) |
         (std::to_integer<std::uint32_t>(data[offset + 1]) << 8U);
}

bool is_free(const FreeSpaceMap& map, std::uint32_t block) {
  const std::vector<std::byte> bitmap = map.to_bitmap();
  return (std::to_integer<unsigned>(bitmap[block / 8]) >> (block % 8) & 1U) != 0;
}

// ディレクトリの内容（Allocation Descriptor の最初の断片の位置と、内容のバイト列）
struct Content {
  std::uint32_t first_block = 0;
  std::vector<std::uint32_t> blocks;
  std::vector<std::byte> bytes;
};

// Metadata Partition のブロックを読む
class MetadataReader {
 public:
  virtual ~MetadataReader() = default;
  [[nodiscard]] virtual std::vector<std::byte> read_metadata(std::uint32_t block) = 0;
};

// 記録したディレクトリの内容を、File Entry の Allocation Descriptor を辿って読む。
Content content_of(MetadataReader& reader, std::uint32_t entry_block) {
  constexpr std::size_t kLengthOfExtendedAttributes = 208;
  constexpr std::size_t kInformationLength = 56;
  constexpr std::size_t kIcbFlags = 34;
  const std::vector<std::byte> entry = reader.read_metadata(entry_block);
  const std::size_t start = 216 + le32_of(entry, kLengthOfExtendedAttributes);
  const std::size_t length = le32_of(entry, kLengthOfExtendedAttributes + 4);
  const std::size_t ad_size = (le16_of(entry, kIcbFlags) & 7U) == 0 ? 8 : 16;
  Content content;
  for (std::size_t offset = start; offset + ad_size <= start + length; offset += ad_size) {
    const std::uint32_t extent = le32_of(entry, offset) & 0x3FFFFFFFU;
    const std::uint32_t block = le32_of(entry, offset + 4);
    if (offset == start) {
      content.first_block = block;
    }
    for (std::uint32_t index = 0; index * 2048 < extent; ++index) {
      content.blocks.push_back(block + index);
      const std::vector<std::byte> data = reader.read_metadata(block + index);
      content.bytes.insert(content.bytes.end(), data.begin(), data.end());
    }
  }
  content.bytes.resize(le32_of(entry, kInformationLength));
  return content;
}

// 内容の FID の位置と名前（名前は圧縮 ID の後ろのバイト）
struct Fid {
  std::size_t offset = 0;
  std::uint8_t characteristics = 0;
  std::uint32_t icb_block = 0;
  std::vector<std::byte> icb;
  std::uint8_t compression = 0;
  std::string name;
  std::size_t use_length = 0;
  std::string implementation;
};

std::vector<Fid> fids_of(std::span<const std::byte> content) {
  std::vector<Fid> fids;
  std::size_t offset = 0;
  while (offset + 38 <= content.size()) {
    const auto name_length = std::to_integer<std::size_t>(content[offset + 19]);
    const std::size_t use_length = le16_of(content, offset + 36);
    Fid fid{.offset = offset,
            .characteristics = std::to_integer<std::uint8_t>(content[offset + 18]),
            .icb_block = le32_of(content, offset + 24),
            .icb = {std::next(content.begin(), static_cast<std::ptrdiff_t>(offset + 20)),
                    std::next(content.begin(), static_cast<std::ptrdiff_t>(offset + 36))},
            .compression = 0,
            .name = {},
            .use_length = use_length,
            .implementation = {}};
    // Implementation Use の先頭 32 バイトは Entity Identifier（Flags 1 バイト、Identifier 23
    // バイト）。
    for (std::size_t index = 1; index < 24 && index < use_length; ++index) {
      const auto letter = std::to_integer<char>(content[offset + 38 + index]);
      if (letter != '\0') {
        fid.implementation.push_back(letter);
      }
    }
    if (name_length > 0) {
      fid.compression = std::to_integer<std::uint8_t>(content[offset + 38 + use_length]);
      for (std::size_t index = 1; index < name_length; ++index) {
        fid.name.push_back(std::to_integer<char>(content[offset + 38 + use_length + index]));
      }
    }
    fids.push_back(fid);
    offset += (38 + use_length + name_length + 3) / 4 * 4;
  }
  return fids;
}

const Fid* fid_named(const std::vector<Fid>& fids, const std::string& name) {
  for (const Fid& fid : fids) {
    if (fid.name == name) {
      return &fid;
    }
  }
  return nullptr;
}

// 親の FID と、名前 4〜5 文字の FID を named_entries 個並べ、後ろに 16 バイトに満たない隙間を
// 残す FID を 32 バイト伸ばした内容の長さ。
std::size_t whole_length(std::size_t named_entries) {
  std::size_t end = kParentFidSize;
  for (std::size_t index = 0; index < named_entries; ++index) {
    end += kNamedFidSize;
    if (end % 2048 > 2048 - 16) {
      end += 32;
    }
  }
  return end;
}

// Descriptor Tag がブロックの境目にまたがる FID があるか。
bool has_straddling_tag(std::span<const std::byte> content) {
  return std::ranges::any_of(fids_of(content),
                             [](const Fid& fid) { return fid.offset % 2048 > 2048 - 16; });
}

// 全体を書き直した内容か。長さが要求の FID を伸ばした後の合計で、Deleted ビットが立つ FID が無い。
bool is_whole_rewrite(const Content& content, std::size_t named_entries) {
  const std::vector<Fid> fids = fids_of(content.bytes);
  return content.first_block != kContentBlock &&
         content.bytes.size() == whole_length(named_entries) &&
         std::ranges::none_of(
             fids, [](const Fid& fid) { return (fid.characteristics & kDeletedBit) != 0; });
}

DirectoryRecord record_of(std::string name, std::uint32_t block, std::uint64_t unique_id,
                          bool is_directory) {
  return DirectoryRecord{.name = std::move(name),
                         .icb = fixture::metadata_block(block),
                         .unique_id = static_cast<std::uint32_t>(unique_id),
                         .is_directory = is_directory,
                         .is_hidden = false,
                         .created = std::nullopt};
}

// populate(files) のルートを、残すファイルの添字 kept と、足すファイルの数 added で書き直す要求。
CommitRequest root_request(const std::vector<std::uint32_t>& kept, std::uint32_t added = 0,
                           std::uint32_t files = kExtraFiles) {
  CommitRequest request;
  DirectoryRewrite root =
      fixture::directory_rewrite(fixture::metadata_block(fixture::kRootBlock),
                                 fixture::metadata_block(fixture::kRootBlock), {});
  root.entries.push_back(record_of("dir", fixture::kDirBlock, fixture::kDirUniqueId, true));
  // populate() の file は Existence ビット（隠しファイル）を立てている。
  DirectoryRecord file = record_of("file", fixture::kFileBlock, fixture::kFileUniqueId, false);
  file.is_hidden = true;
  root.entries.push_back(file);
  for (const std::uint32_t index : kept) {
    root.entries.push_back(record_of(WritableVolume::extra_name(index),
                                     fixture::kInnerBlock + 1 + index,
                                     fixture::kNextUniqueId + index, false));
  }
  const std::uint64_t next = fixture::kNextUniqueId + files;
  for (std::uint32_t index = 0; index < added; ++index) {
    DirectoryRecord record =
        fixture::created_record("new" + std::to_string(index), next + index, false);
    record.created = index;
    root.entries.push_back(record);
    request.created.push_back(fixture::created_entry(next + index, false));
  }
  request.directories.push_back(std::move(root));
  request.next_unique_id = next + added;
  return request;
}

std::vector<std::uint32_t> all_files(std::uint32_t files = kExtraFiles) {
  std::vector<std::uint32_t> indices;
  indices.reserve(files);
  for (std::uint32_t index = 0; index < files; ++index) {
    indices.push_back(index);
  }
  return indices;
}

std::vector<std::uint32_t> all_files_except(std::uint32_t first, std::uint32_t second) {
  std::vector<std::uint32_t> indices;
  for (std::uint32_t index = 0; index < kExtraFiles; ++index) {
    if (index != first && index != second) {
      indices.push_back(index);
    }
  }
  return indices;
}

std::vector<std::uint32_t> all_files_but(std::uint32_t first, std::uint32_t count) {
  std::vector<std::uint32_t> indices;
  for (std::uint32_t index = 0; index < kExtraFiles; ++index) {
    if (index < first || index >= first + count) {
      indices.push_back(index);
    }
  }
  return indices;
}

// ルートの内容に置く FID 1 つ
struct FidSpec {
  std::string name;
  std::uint32_t icb = 0;
  std::uint64_t unique_id = 0;
  std::uint8_t characteristics = 0;
  std::uint16_t implementation_use = 0;
};

// populate(files) のルートと同じ FID の列（親・dir・file・f000〜）
std::vector<FidSpec> standard_fids(std::uint32_t files = kExtraFiles) {
  std::vector<FidSpec> specs{
      {.name = "", .icb = fixture::kRootBlock, .unique_id = 0, .characteristics = 0x0A},
      {.name = "dir",
       .icb = fixture::kDirBlock,
       .unique_id = fixture::kDirUniqueId,
       .characteristics = 0x02},
      {.name = "file",
       .icb = fixture::kFileBlock,
       .unique_id = fixture::kFileUniqueId,
       .characteristics = 0x01}};
  for (std::uint32_t index = 0; index < files; ++index) {
    specs.push_back(FidSpec{.name = WritableVolume::extra_name(index),
                            .icb = fixture::kInnerBlock + 1 + index,
                            .unique_id = fixture::kNextUniqueId + index,
                            .characteristics = 0});
  }
  return specs;
}

std::vector<std::byte> build_fid(const FidSpec& spec, std::uint32_t tag_location,
                                 std::uint16_t implementation_use) {
  return image::build_file_identifier(
      {.tag_location = tag_location,
       .file_characteristics = spec.characteristics,
       .icb_block = spec.icb,
       .icb_partition = fixture::kMetadataReference,
       .name = spec.name,
       .length_of_implementation_use = implementation_use,
       .icb_unique_id = static_cast<std::uint32_t>(spec.unique_id)});
}

// FID を並べた内容。Tag Location は、first_block から置いたときに FID が始まるブロック。
// is_padded なら、後ろに 16 バイトに満たない隙間を残す FID を Implementation Use 32 バイトで伸ばす
// （次の FID の Descriptor Tag をブロックの境目にまたがせない形）。
std::vector<std::byte> assemble(const std::vector<FidSpec>& specs,
                                std::uint32_t first_block = kContentBlock, bool is_padded = true) {
  std::vector<std::byte> content;
  for (const FidSpec& spec : specs) {
    const auto tag_location = first_block + static_cast<std::uint32_t>(content.size() / 2048);
    std::vector<std::byte> fid = build_fid(spec, tag_location, spec.implementation_use);
    if (is_padded && (content.size() + fid.size()) % 2048 > 2048 - 16) {
      fid = build_fid(spec, tag_location, 32);
    }
    content.insert(content.end(), fid.begin(), fid.end());
  }
  return content;
}

std::vector<std::byte> short_ad(std::size_t length, std::uint8_t type, std::uint32_t block) {
  return image::encode_short_ad(static_cast<std::uint32_t>(length), type, block);
}

std::vector<std::byte> joined(std::vector<std::byte> head, const std::vector<std::byte>& tail) {
  head.insert(head.end(), tail.begin(), tail.end());
  return head;
}

// ルートの内容を File Entry の外に置き、ファイルを 100 個足した BD-RE。
// BD-RE の Metadata Partition のブロックを読む（Metadata File の最初の領域の中）。
class LargeRootReader final : public MetadataReader {
 public:
  explicit LargeRootReader(WritableVolume& volume) : volume_(volume) {}

  [[nodiscard]] std::vector<std::byte> read_metadata(std::uint32_t block) override {
    return volume_.read_lba(fixture::kMetadataLba + block);
  }

 private:
  WritableVolume& volume_;
};

// ルートの内容を File Entry の外に置き、ファイルを files 個足した BD-RE。is_padded なら、ルートの
// 内容を、Descriptor Tag がブロックの境目にまたがらない形（後ろの隙間が 16 バイトに満たない FID を
// 伸ばした形）に書き換える。
class LargeRoot final : public MetadataReader {
 public:
  explicit LargeRoot(std::uint32_t files = kExtraFiles, bool is_padded = true)
      : content_block(fixture::kInnerBlock + 1 + files),
        is_ready(volume.format() && volume.populate(files)) {
    if (is_ready) {
      mounted = volume.mount();
    }
    if (is_ready && is_padded) {
      const std::vector<std::byte> content = assemble(standard_fids(files), content_block);
      is_ready = rewrite_root(content, short_ad(content.size(), 0, content_block), content.size());
    }
  }

  [[nodiscard]] std::vector<std::byte> read_metadata(std::uint32_t block) override {
    return volume.read_lba(fixture::kMetadataLba + block);
  }

  [[nodiscard]] Content root() { return content_of(*this, fixture::kRootBlock); }

  // ルートの内容と File Entry を書き換えて読み直す。内容は content_block から置く。
  [[nodiscard]] bool rewrite_root(const std::vector<std::byte>& content,
                                  const std::vector<std::byte>& descriptors,
                                  std::uint64_t information_length, std::uint16_t icb_flags = 0) {
    for (std::size_t offset = 0; offset < content.size(); offset += kLogicalBlockSize) {
      std::vector<std::byte> block(kLogicalBlockSize);
      std::copy(std::next(content.begin(), static_cast<std::ptrdiff_t>(offset)),
                std::next(content.begin(), static_cast<std::ptrdiff_t>(std::min(
                                               offset + kLogicalBlockSize, content.size()))),
                block.begin());
      if (!volume.write_metadata_block(
              content_block + static_cast<std::uint32_t>(offset / kLogicalBlockSize), block)) {
        return false;
      }
    }
    const std::vector<std::byte> entry =
        image::build_extended_file_entry({.tag_location = fixture::kRootBlock,
                                          .file_type = 4,
                                          .icb_flags = icb_flags,
                                          .information_length = information_length,
                                          .allocation_descriptors = descriptors,
                                          .permissions = image::kAllPermissionsGranted,
                                          .unique_id = 0});
    if (!volume.write_metadata_block(fixture::kRootBlock, entry) ||
        !volume.mark_metadata_used(content_block + kMarkedBlocks)) {
      return false;
    }
    mounted = volume.mount();
    return mounted.has_value();
  }

  void remount() { mounted = volume.mount(); }

  // 1 回記録する。記録の後の Metadata Partition の空きを committer に残す。
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(const CommitRequest& request) {
    committer.emplace(*commit_targets_of(mounted->layout, fixture::kDataStartBlock),
                      std::move(*mounted->free_space), volume.logger(), DataWriteMode::kVerified,
                      0);
    DeviceSession session = volume.lock().begin_session("commit");
    return committer->commit(session, request);
  }

  std::uint32_t content_block = 0;
  WritableVolume volume;
  bool is_ready = false;
  std::optional<MountedVolume> mounted;
  std::optional<MetadataCommitter> committer;
};

// TU-83-267
TEST(MetadataCommitterPartialTest, KeepsTheFirstPieceWhenAFileIsAdded) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.is_ready);
  ASSERT_TRUE(volume.mounted.has_value());
  ASSERT_GT(volume.root().bytes.size(), 2048U);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(volume.root().first_block, kContentBlock);
}

// TU-83-268
TEST(MetadataCommitterPartialTest, ReadsEveryEntryAfterAFileIsAdded) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));
  const std::optional<MountedVolume> after = volume.volume.mount();

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.root()->children().size(), 2U + kExtraFiles + 1U);
}

// TU-83-269
TEST(MetadataCommitterPartialTest, MarksTheRemovedFileDeletedWithoutShrinkingTheContent) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  const std::size_t before = volume.root().bytes.size();

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files_but(10, 1)));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Content after = volume.root();
  EXPECT_EQ(after.bytes.size(), before);
  const std::vector<Fid> fids = fids_of(after.bytes);
  const Fid* removed = fid_named(fids, WritableVolume::extra_name(10));
  ASSERT_NE(removed, nullptr);
  EXPECT_EQ(removed->characteristics & kDeletedBit, kDeletedBit);
  EXPECT_TRUE(
      std::ranges::all_of(removed->icb, [](std::byte value) { return value == std::byte{0}; }));
  EXPECT_EQ(removed->compression, 254U);
}

// TU-83-270
TEST(MetadataCommitterPartialTest, HidesTheRemovedFileAfterRemounting) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files_but(10, 1)));
  const std::optional<MountedVolume> after = volume.volume.mount();

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(fixture::child_of(*after->tree.root(), WritableVolume::extra_name(10)), nullptr);
}

// TU-83-271
TEST(MetadataCommitterPartialTest, AppendsTheAddedFileAtTheEnd) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<Fid> fids = fids_of(volume.root().bytes);
  ASSERT_FALSE(fids.empty());
  EXPECT_EQ(fids.back().name, "new0");
}

// TU-83-272
TEST(MetadataCommitterPartialTest, RelocatesTheTagOfIdentifiersInAReplacedBlock) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  // f050 は 2 つ目のブロックで始まる（親 40 バイト、dir・file・f000〜 は 44 バイトずつ）。
  ASSERT_GE(kParentFidSize + ((2 + 50) * kNamedFidSize), 2048U);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files_but(50, 1)));
  const std::optional<MountedVolume> after = volume.volume.mount();

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

// TU-83-273
TEST(MetadataCommitterPartialTest, CompactsWhenHalfOfTheContentIsDeleted) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files_but(0, 52)));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  for (const Fid& fid : fids_of(volume.root().bytes)) {
    EXPECT_EQ(fid.characteristics & kDeletedBit, 0U) << fid.offset;
  }
}

// TU-83-274
TEST(MetadataCommitterPartialTest, ReleasesOnlyTheReplacedBlock) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files_but(10, 1)));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& metadata = volume.committer->free_space().metadata;
  EXPECT_TRUE(is_free(metadata, kContentBlock));
  EXPECT_FALSE(is_free(metadata, kContentBlock + 1));
}

// TU-83-275
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenTheContentCannotBeRead) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  fixture::fail_reads_of(volume.volume.device(), fixture::kMetadataLba + kContentBlock + 1, 100);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_whole_rewrite(volume.root(), 2 + kExtraFiles + 1));
}

// TU-83-466
TEST(MetadataCommitterPartialTest, FailsWithNoSpaceWhenAReplacedBlockCannotBePlaced) {
  // Given: Physical Partition の空きは多いが、Metadata File を伸ばせる大きさでは続いていない
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  FreeSpace& free_space = *volume.mounted->free_space;
  free_space.metadata.mark_used(0, free_space.metadata.block_count());
  free_space.metadata_alignment_blocks = 2 * kLogicalBlocksPerEccBlock;
  for (std::uint32_t first = 0; first < free_space.physical.block_count();
       first += 2 * kLogicalBlocksPerEccBlock) {
    free_space.physical.mark_used(first, kLogicalBlocksPerEccBlock);
  }

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files_but(10, 1)));

  // Then
  ASSERT_NE(committed.error_if_failed(), nullptr);
  EXPECT_EQ(committed.error_if_failed()->code, ErrorCode::kNoSpace);
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenAnIdentifierCannotBeParsed) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  // dir の FID（内容の 40 バイト目）の Tag Identifier を壊す。
  ASSERT_TRUE(volume.volume.patch(fixture::kMetadataLba + kContentBlock, kParentFidSize, 0, 2));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_whole_rewrite(volume.root(), 2 + kExtraFiles + 1));
}

// TU-83-277
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenEveryBlockChanges) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  CommitRequest request = root_request(all_files());
  for (DirectoryRecord& record : request.directories.front().entries) {
    record.name += "x";
  }

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = volume.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_whole_rewrite(volume.root(), 2 + kExtraFiles));
}

// 作ったディレクトリに、作るファイルを count 個入れる要求の部品。
DirectoryRewrite created_directory(const LogicalBlockAddress& parent, std::size_t created,
                                   std::vector<DirectoryRecord> entries) {
  DirectoryRewrite directory = fixture::directory_rewrite({}, parent, std::move(entries));
  directory.created = created;
  directory.owner = OwnerAttributes{.mode = 0755, .uid = 0, .gid = 0};
  return directory;
}

// created の添字 first から count 個のファイルのエントリ（名前は f000 から）。
std::vector<DirectoryRecord> created_files(std::size_t first, std::uint32_t count,
                                           std::uint64_t first_unique_id) {
  std::vector<DirectoryRecord> entries;
  for (std::uint32_t index = 0; index < count; ++index) {
    DirectoryRecord record =
        fixture::created_record(WritableVolume::extra_name(index), first_unique_id + index, false);
    record.created = first + index;
    entries.push_back(record);
  }
  return entries;
}

// 記録したファイルのエントリ（created の位置 locations[first + index] を指す）。
std::vector<DirectoryRecord> recorded_files(std::span<const LogicalBlockAddress> locations,
                                            std::size_t first, std::uint32_t count,
                                            std::uint64_t first_unique_id) {
  std::vector<DirectoryRecord> entries;
  entries.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    entries.push_back(
        DirectoryRecord{.name = WritableVolume::extra_name(index),
                        .icb = locations[first + index],
                        .unique_id = static_cast<std::uint32_t>(first_unique_id + index),
                        .is_directory = false,
                        .is_hidden = false,
                        .created = std::nullopt});
  }
  return entries;
}

// BD-R のルートに、ファイルを files 個入れたディレクトリ big を作る要求。
constexpr std::uint64_t kBigDirectoryId = 200;

CommitRequest big_directory_request(std::uint32_t files = kExtraFiles) {
  const LogicalBlockAddress root = fixture::metadata_block(fixture::kBdrRootBlock);
  CommitRequest first;
  DirectoryRewrite root_rewrite = fixture::directory_rewrite(root, root, {});
  DirectoryRecord big = fixture::created_record("big", kBigDirectoryId, true);
  big.created = 0;
  root_rewrite.entries.push_back(big);
  first.directories.push_back(std::move(root_rewrite));
  first.directories.push_back(
      created_directory(root, 0, created_files(1, files, kBigDirectoryId + 1)));
  first.created.push_back(fixture::created_entry(kBigDirectoryId, true));
  for (std::uint32_t index = 0; index < files; ++index) {
    first.created.push_back(fixture::created_entry(kBigDirectoryId + 1 + index, false));
  }
  first.next_unique_id = kBigDirectoryId + 1 + files;
  return first;
}

// BD-R の Metadata Partition のブロックを、マウントで求めた位置から読む。
class BdrReader final : public MetadataReader {
 public:
  explicit BdrReader(fixture::BdrVolume& volume) : volume_(volume), mounted_(volume.mount()) {}

  [[nodiscard]] bool is_mounted() const noexcept { return mounted_.has_value(); }
  [[nodiscard]] const fixture::Mounted& mounted() const { return mounted_.value(); }

  [[nodiscard]] std::vector<std::byte> read_metadata(std::uint32_t block) override {
    const std::optional<Lba> lba = mounted_->free_space.metadata.lba_of(block);
    return lba.has_value() ? fixture::read_blocks(volume_, *lba, 1)
                           : std::vector<std::byte>(kLogicalBlockSize);
  }

 private:
  fixture::BdrVolume& volume_;
  std::optional<fixture::Mounted> mounted_;
};

// TU-83-278
TEST(MetadataCommitterPartialTest, KeepsTheFirstPieceOnAWriteOnceDisc) {
  // Given
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  fixture::Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  constexpr std::uint64_t kDirectoryId = kBigDirectoryId;
  const LogicalBlockAddress root = fixture::metadata_block(fixture::kBdrRootBlock);
  const CommitRequest first = big_directory_request();
  const Result<std::vector<LogicalBlockAddress>> created = recording.commit(first);
  const std::vector<LogicalBlockAddress>* locations = created.value_or_null();
  ASSERT_NE(locations, nullptr);
  BdrReader before(volume);
  ASSERT_TRUE(before.is_mounted());
  const std::uint32_t first_block =
      content_of(before, locations->front().logical_block_number).first_block;
  CommitRequest second;
  DirectoryRewrite directory = fixture::directory_rewrite(
      locations->front(), root, recorded_files(*locations, 1, kExtraFiles, kDirectoryId + 1));
  DirectoryRecord added = fixture::created_record("added", kDirectoryId + 1 + kExtraFiles, false);
  added.created = 0;
  directory.entries.push_back(added);
  second.directories.push_back(std::move(directory));
  second.created.push_back(fixture::created_entry(kDirectoryId + 1 + kExtraFiles, false));
  second.next_unique_id = kDirectoryId + 2 + kExtraFiles;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(second);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  BdrReader after(volume);
  ASSERT_TRUE(after.is_mounted());
  EXPECT_EQ(content_of(after, locations->front().logical_block_number).first_block, first_block);
  EXPECT_EQ(after.mounted().failures, 0U);
  const DirEntry* entry = fixture::child_of(*after.mounted().tree.root(), "big");
  ASSERT_NE(entry, nullptr);
  const Node* node = after.mounted().tree.node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->children().size(), kExtraFiles + 1U);
}

// TU-83-279
TEST(MetadataCommitterPartialTest, ReplacesTheParentIdentifierOfAMovedDirectory) {
  // Given
  WritableVolume volume;
  ASSERT_TRUE(volume.format() && volume.populate());
  std::optional<MountedVolume> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  constexpr std::uint64_t kOtherId = fixture::kNextUniqueId;
  const LogicalBlockAddress root = fixture::metadata_block(fixture::kRootBlock);
  const LogicalBlockAddress dir = fixture::metadata_block(fixture::kDirBlock);
  const DirectoryRecord inner =
      record_of("inner", fixture::kInnerBlock, fixture::kInnerUniqueId, false);
  DirectoryRecord file = record_of("file", fixture::kFileBlock, fixture::kFileUniqueId, false);
  file.is_hidden = true;
  CommitRequest first;
  DirectoryRecord other = fixture::created_record("other", kOtherId, true);
  other.created = 0;
  first.directories.push_back(fixture::directory_rewrite(
      root, root,
      {record_of("dir", fixture::kDirBlock, fixture::kDirUniqueId, true), file, other}));
  first.directories.push_back(created_directory(root, 0, {}));
  std::vector<DirectoryRecord> dir_entries = created_files(1, kExtraFiles, kOtherId + 1);
  dir_entries.push_back(inner);
  first.directories.push_back(fixture::directory_rewrite(dir, root, dir_entries));
  first.created.push_back(fixture::created_entry(kOtherId, true));
  for (std::uint32_t index = 0; index < kExtraFiles; ++index) {
    first.created.push_back(fixture::created_entry(kOtherId + 1 + index, false));
  }
  first.next_unique_id = kOtherId + 1 + kExtraFiles;
  std::optional<MetadataCommitter> committer;
  committer.emplace(*commit_targets_of(mounted->layout, fixture::kDataStartBlock),
                    std::move(*mounted->free_space), volume.logger(), DataWriteMode::kVerified, 0);
  std::vector<LogicalBlockAddress> locations;
  {
    DeviceSession session = volume.lock().begin_session("commit");
    Result<std::vector<LogicalBlockAddress>> created = committer->commit(session, first);
    ASSERT_NE(created.value_or_null(), nullptr);
    locations = *created.value_or_null();
  }
  LargeRootReader reader(volume);
  const Content before = content_of(reader, fixture::kDirBlock);
  ASSERT_GE(before.blocks.size(), 2U);
  CommitRequest second;
  second.directories.push_back(fixture::directory_rewrite(
      root, root,
      {file, record_of("other", locations.front().logical_block_number, kOtherId, true)}));
  DirectoryRewrite moved_other = fixture::directory_rewrite(
      locations.front(), root, {record_of("dir", fixture::kDirBlock, fixture::kDirUniqueId, true)});
  second.directories.push_back(moved_other);
  std::vector<DirectoryRecord> kept_entries =
      recorded_files(locations, 1, kExtraFiles, kOtherId + 1);
  kept_entries.push_back(inner);
  DirectoryRewrite moved_dir = fixture::directory_rewrite(dir, locations.front(), kept_entries);
  moved_dir.parent_unique_id = static_cast<std::uint32_t>(kOtherId);
  second.directories.push_back(moved_dir);

  // When
  bool is_committed = false;
  {
    DeviceSession session = volume.lock().begin_session("commit");
    const Result<std::vector<LogicalBlockAddress>> committed = committer->commit(session, second);
    is_committed = committed.error_if_failed() == nullptr;
  }

  // Then
  ASSERT_TRUE(is_committed);
  const Content after = content_of(reader, fixture::kDirBlock);
  ASSERT_GE(after.blocks.size(), 2U);
  EXPECT_EQ(after.blocks[1], before.blocks[1]);
  const std::vector<Fid> fids = fids_of(after.bytes);
  ASSERT_FALSE(fids.empty());
  EXPECT_EQ(fids.front().icb_block, locations.front().logical_block_number);
}

// TU-83-276 の前提を作り、ルートにファイルを 1 つ足す記録が全体の書き直しになるかを返す。
bool rewrites_whole_content(const std::vector<std::byte>& content,
                            const std::vector<std::byte>& descriptors,
                            std::uint64_t information_length, std::uint16_t icb_flags = 0) {
  LargeRoot volume;
  if (!volume.mounted.has_value() ||
      !volume.rewrite_root(content, descriptors, information_length, icb_flags)) {
    return false;
  }
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));
  return committed.error_if_failed() == nullptr &&
         is_whole_rewrite(volume.root(), 2 + kExtraFiles + 1);
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenAnIdentifierIsNotAFileIdentifier) {
  // Given
  const std::vector<std::byte> content =
      image::build_allocation_extent_descriptor(kContentBlock, 0, {});

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content, short_ad(content.size(), 0, kContentBlock), content.size()));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenANonParentIdentifierHasNoName) {
  // Given
  std::vector<FidSpec> specs = standard_fids();
  specs[1].name.clear();
  const std::vector<std::byte> content = assemble(specs);

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content, short_ad(content.size(), 0, kContentBlock), content.size()));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenTheFirstIdentifierIsNotTheParent) {
  // Given
  std::vector<FidSpec> specs = standard_fids();
  specs.erase(specs.begin());
  const std::vector<std::byte> content = assemble(specs);

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content, short_ad(content.size(), 0, kContentBlock), content.size()));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenTheContentIsEmpty) {
  // When / Then
  EXPECT_TRUE(rewrites_whole_content({}, short_ad(0, 0, kContentBlock), 0));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenAPieceIsNotRecorded) {
  // Given
  const std::vector<std::byte> content = assemble(standard_fids());

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content, short_ad(content.size(), 1, kContentBlock), content.size()));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenAMiddlePieceIsNotWholeBlocks) {
  // Given
  const std::vector<std::byte> content = assemble(standard_fids());
  constexpr std::size_t kFirstPiece = 2000;

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content,
                             joined(short_ad(kFirstPiece, 0, kContentBlock),
                                    short_ad(content.size() - kFirstPiece, 0, kContentBlock + 1)),
                             content.size()));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenAPieceIsOutsideTheMetadataPartition) {
  // Given
  const std::vector<std::byte> content = assemble(standard_fids());

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content,
                             image::encode_long_ad(static_cast<std::uint32_t>(content.size()), 0,
                                                   kContentBlock, fixture::kPhysicalReference),
                             content.size(), 1));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenAParentIdentifierFollows) {
  // Given
  std::vector<FidSpec> specs = standard_fids();
  specs.insert(std::next(specs.begin(), 2), specs.front());
  const std::vector<std::byte> content = assemble(specs);

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content, short_ad(content.size(), 0, kContentBlock), content.size()));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenANameExceedsTheIdentifier) {
  // Given
  std::vector<std::byte> content = assemble(standard_fids());
  // dir の FID（40 バイト目）の Descriptor CRC Length を、名前が収まらない長さにして封をし直す。
  constexpr std::size_t kDir = kParentFidSize;
  constexpr std::uint16_t kShortCrcLength = 24;
  content[kDir + 10] = std::byte{kShortCrcLength};
  content[kDir + 11] = std::byte{0};
  const std::uint16_t crc = crc_ccitt(std::span{content}.subspan(kDir + 16, kShortCrcLength));
  content[kDir + 8] = static_cast<std::byte>(crc & 0xFFU);
  content[kDir + 9] = static_cast<std::byte>(crc >> 8U);
  unsigned checksum = 0;
  for (std::size_t index = 0; index < 16; ++index) {
    checksum += index == 4 ? 0U : std::to_integer<unsigned>(content[kDir + index]);
  }
  content[kDir + 4] = static_cast<std::byte>(checksum & 0xFFU);

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content, short_ad(content.size(), 0, kContentBlock), content.size()));
}

// TU-83-276
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenTheLastIdentifierIsNotPadded) {
  // Given
  const std::vector<std::byte> content = assemble(standard_fids());
  // 最後の FID（名前 4 文字で 43 バイト）の切り上げの 1 バイトを内容に含めない。
  const std::size_t length = content.size() - 1;

  // When / Then
  EXPECT_TRUE(rewrites_whole_content(content, short_ad(length, 0, kContentBlock), length));
}

// TU-83-280
TEST(MetadataCommitterPartialTest, RewritesTheCompressionIdOfAWideNameTo255) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  CommitRequest added = root_request(all_files(), 1);
  added.directories.front().entries.back().name = "\u65e5\u672c";
  const Result<std::vector<LogicalBlockAddress>> first = volume.commit(added);
  ASSERT_EQ(first.error_if_failed(), nullptr);
  volume.remount();
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files()));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<Fid> fids = fids_of(volume.root().bytes);
  ASSERT_FALSE(fids.empty());
  EXPECT_EQ(fids.back().compression, 255U);
}

// TU-83-281
TEST(MetadataCommitterPartialTest, KeepsAnIdentifierDeletedByAnEarlierRecord) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  const std::size_t before = volume.root().bytes.size();
  const Result<std::vector<LogicalBlockAddress>> first =
      volume.commit(root_request(all_files_but(10, 1)));
  ASSERT_EQ(first.error_if_failed(), nullptr);
  volume.remount();
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files_except(10, 20)));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Content after = volume.root();
  EXPECT_EQ(after.bytes.size(), before);
  const std::vector<Fid> fids = fids_of(after.bytes);
  const Fid* tenth = fid_named(fids, WritableVolume::extra_name(10));
  const Fid* twentieth = fid_named(fids, WritableVolume::extra_name(20));
  ASSERT_NE(tenth, nullptr);
  ASSERT_NE(twentieth, nullptr);
  EXPECT_EQ(tenth->characteristics & kDeletedBit, kDeletedBit);
  EXPECT_EQ(twentieth->characteristics & kDeletedBit, kDeletedBit);
}

// TU-83-282
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenTheParentIdentifierIsLonger) {
  // Given
  std::vector<FidSpec> specs = standard_fids();
  specs.front().implementation_use = 4;
  const std::vector<std::byte> content = assemble(specs);

  // When / Then
  EXPECT_TRUE(
      rewrites_whole_content(content, short_ad(content.size(), 0, kContentBlock), content.size()));
}

// TU-83-283
TEST(MetadataCommitterPartialTest, ReleasesTheAllocationExtentDescriptorOfThePreviousContent) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.mounted.has_value());
  const std::vector<std::byte> content = assemble(standard_fids());
  const std::uint32_t aed_block = kContentBlock + 3;
  ASSERT_TRUE(volume.volume.write_metadata_block(
      aed_block, image::build_allocation_extent_descriptor(
                     aed_block, 0, short_ad(content.size() - 2048, 0, kContentBlock + 1))));
  ASSERT_TRUE(volume.rewrite_root(
      content, joined(short_ad(2048, 0, kContentBlock), short_ad(2048, 3, aed_block)),
      content.size()));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files_but(10, 1)));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& metadata = volume.committer->free_space().metadata;
  EXPECT_TRUE(is_free(metadata, aed_block));
  EXPECT_FALSE(is_free(metadata, kContentBlock + 1));
}

// TU-83-284
TEST(MetadataCommitterPartialTest, WritesNoTagAcrossABlockBoundary) {
  // Given
  LargeRoot volume(kExtraFiles, false);
  ASSERT_TRUE(volume.mounted.has_value());
  ASSERT_TRUE(has_straddling_tag(volume.root().bytes));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_FALSE(has_straddling_tag(volume.root().bytes));
}

// TU-83-285
TEST(MetadataCommitterPartialTest, PadsTheIdentifierBeforeAShortGap) {
  // Given
  LargeRoot volume(kExtraFiles, false);
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<Fid> fids = fids_of(volume.root().bytes);
  const Fid* padded = fid_named(fids, WritableVolume::extra_name(89));
  ASSERT_NE(padded, nullptr);
  EXPECT_EQ(padded->use_length, 32U);
  EXPECT_EQ(padded->implementation, "*rurifs");
}

// TU-83-286
TEST(MetadataCommitterPartialTest, PadsAnAppendedIdentifierBeforeAShortGap) {
  // Given
  constexpr std::uint32_t kFiles = 135;
  LargeRoot volume(kFiles);
  ASSERT_TRUE(volume.is_ready);
  ASSERT_TRUE(volume.mounted.has_value());
  CommitRequest request = root_request(all_files(kFiles), 1, kFiles);
  request.directories.front().entries.back().name = "z";

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = volume.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Content after = volume.root();
  EXPECT_EQ(after.first_block, volume.content_block);
  const std::vector<Fid> fids = fids_of(after.bytes);
  ASSERT_FALSE(fids.empty());
  EXPECT_EQ(fids.back().name, "z");
  EXPECT_EQ(fids.back().use_length, 32U);
}

// TU-83-287
TEST(MetadataCommitterPartialTest, MatchesAPaddedIdentifierToTheSameEntry) {
  // Given
  LargeRoot volume;
  ASSERT_TRUE(volume.is_ready);
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Content after = volume.root();
  EXPECT_EQ(after.first_block, kContentBlock);
  const std::vector<Fid> fids = fids_of(after.bytes);
  const Fid* padded = fid_named(fids, WritableVolume::extra_name(89));
  ASSERT_NE(padded, nullptr);
  EXPECT_EQ(padded->use_length, 32U);
  EXPECT_EQ(padded->characteristics & kDeletedBit, 0U);
}

// TU-83-288
TEST(MetadataCommitterPartialTest, RewritesTheWholeContentWhenATagCrossesABlockBoundary) {
  // Given
  LargeRoot volume(kExtraFiles, false);
  ASSERT_TRUE(volume.mounted.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      volume.commit(root_request(all_files(), 1));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_whole_rewrite(volume.root(), 2 + kExtraFiles + 1));
}

// TU-83-289
TEST(MetadataCommitterPartialTest, WritesNoTagAcrossABlockBoundaryOnAWriteOnceDisc) {
  // Given
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  fixture::Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());

  // When
  const Result<std::vector<LogicalBlockAddress>> created =
      recording.commit(big_directory_request());

  // Then
  const std::vector<LogicalBlockAddress>* locations = created.value_or_null();
  ASSERT_NE(locations, nullptr);
  BdrReader reader(volume);
  ASSERT_TRUE(reader.is_mounted());
  const Content content = content_of(reader, locations->front().logical_block_number);
  ASSERT_GT(content.bytes.size(), 4096U);
  EXPECT_FALSE(has_straddling_tag(content.bytes));
}

// 名前を、4 文字の名前の後ろに同じ文字を並べた長いものにする。
std::string lengthened(const std::string& name) { return name + std::string(170, 'n'); }

// first 番目からのエントリの名前を長くする。
void lengthen_names(std::vector<DirectoryRecord>& entries, std::size_t first) {
  for (std::size_t index = first; index < entries.size(); ++index) {
    entries[index].name = lengthened(entries[index].name);
  }
}

// ルートの内容が 2 ECC ブロックの BD-RE。
struct TwoEccBlockRoot {
  TwoEccBlockRoot() : root(kTwoEccBlocksOfFiles) {
    if (!root.is_ready) {
      return;
    }
    std::vector<FidSpec> specs = standard_fids(kTwoEccBlocksOfFiles);
    for (std::size_t index = kFirstFile + 1; index < specs.size(); ++index) {
      specs[index].name = lengthened(specs[index].name);
    }
    const std::vector<std::byte> content = assemble(specs, root.content_block);
    is_ready =
        root.rewrite_root(content, short_ad(content.size(), 0, root.content_block), content.size());
    blocks = root.root().blocks;
  }

  // Physical Partition の空きを ecc_blocks 個の ECC ブロックにして、ファイル f000 を除く。
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> remove_with_free_space(
      std::uint64_t ecc_blocks) {
    fixture::leave_free(root.mounted->free_space->physical, ecc_blocks);
    std::vector<std::uint32_t> kept = all_files(kTwoEccBlocksOfFiles);
    kept.erase(kept.begin());
    CommitRequest request = root_request(kept, 0, kTwoEccBlocksOfFiles);
    lengthen_names(request.directories.front().entries, kFirstFile);
    return root.commit(request);
  }

  // ルートの要求の、ファイル f000 の位置（dir と file の後ろ）。
  static constexpr std::size_t kFirstFile = 2;

  LargeRoot root;
  bool is_ready = false;
  std::vector<std::uint32_t> blocks;
};

// blocks のうち、map で空いているものの数。
std::size_t count_free(const FreeSpaceMap& map, const std::vector<std::uint32_t>& blocks) {
  return static_cast<std::size_t>(
      std::ranges::count_if(blocks, [&map](std::uint32_t block) { return is_free(map, block); }));
}

// TU-83-343
TEST(MetadataCommitterPartialTest, ReleasesWholeEccBlocksWhenTheDiscIsAlmostFull) {
  // Given
  TwoEccBlockRoot volume;
  ASSERT_TRUE(volume.is_ready);
  ASSERT_GT(volume.blocks.size(), kLogicalBlocksPerEccBlock);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = volume.remove_with_free_space(2047);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(count_free(volume.root.committer->free_space().metadata, volume.blocks),
            volume.blocks.size());
}

// TU-83-344
TEST(MetadataCommitterPartialTest, ReplacesOnlyTheChangedBlockWhenTheDiscHasRoom) {
  // Given
  TwoEccBlockRoot volume;
  ASSERT_TRUE(volume.is_ready);
  ASSERT_GT(volume.blocks.size(), kLogicalBlocksPerEccBlock);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = volume.remove_with_free_space(2048);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_EQ(count_free(volume.root.committer->free_space().metadata, volume.blocks), 1U);
}

// TU-83-345
TEST(MetadataCommitterPartialTest, ReplacesOnlyTheChangedBlockOnAWriteOnceDisc) {
  // Given
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  fixture::Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  CommitRequest creation = big_directory_request(kTwoEccBlocksOfFiles);
  lengthen_names(creation.directories.back().entries, 0);
  const Result<std::vector<LogicalBlockAddress>> created = recording.commit(creation);
  const std::vector<LogicalBlockAddress>* locations = created.value_or_null();
  ASSERT_NE(locations, nullptr);
  const std::uint32_t directory = locations->front().logical_block_number;
  BdrReader before(volume);
  ASSERT_TRUE(before.is_mounted());
  const std::vector<std::uint32_t> old_blocks = content_of(before, directory).blocks;
  ASSERT_GT(old_blocks.size(), kLogicalBlocksPerEccBlock);
  std::vector<DirectoryRecord> kept =
      recorded_files(*locations, 1, kTwoEccBlocksOfFiles, kBigDirectoryId + 1);
  kept.erase(kept.begin());
  lengthen_names(kept, 0);
  CommitRequest request;
  request.directories.push_back(fixture::directory_rewrite(
      locations->front(), fixture::metadata_block(fixture::kBdrRootBlock), std::move(kept)));
  request.next_unique_id = kBigDirectoryId + 1 + kTwoEccBlocksOfFiles;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(request);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  BdrReader after(volume);
  ASSERT_TRUE(after.is_mounted());
  const std::vector<std::uint32_t> new_blocks = content_of(after, directory).blocks;
  ASSERT_EQ(new_blocks.size(), old_blocks.size());
  std::size_t replaced = 0;
  for (std::size_t index = 0; index < old_blocks.size(); ++index) {
    replaced += new_blocks[index] == old_blocks[index] ? 0U : 1U;
  }
  EXPECT_EQ(replaced, 1U);
}

}  // namespace
}  // namespace rurifs
