#include "rurifs/udf/directory_tree_builder.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/descriptor_writer.hpp"
#include "rurifs/udf/extended_attribute.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/udf_unicode.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kDefaultTotalBlocks = 64;
constexpr PartitionRef kPartitionRef = 0;

// 0 にすると Logical Block Number と物理 LBA が一致してしまい、
// `PartitionMapper` を経由した変換の誤りをテストが見逃す。
constexpr Lba kPartitionStart = 8;

// descriptor を置く Logical Block Number (partition 内)。
constexpr std::uint32_t kFileSetLb = 2;
constexpr std::uint32_t kRootIcbLb = 3;
constexpr std::uint32_t kRootContentLb = 4;
constexpr std::uint32_t kBetaIcbLb = 5;
constexpr std::uint32_t kAlphaIcbLb = 6;
constexpr std::uint32_t kGammaIcbLb = 7;
constexpr std::uint32_t kSecondContentLb = 9;
constexpr std::uint32_t kBetaDataLb = 20;
constexpr std::uint32_t kUnwrittenLb = 40;
constexpr std::uint32_t kEaIcbLb = 10;

constexpr std::uint8_t kFileTypeDirectory = 4;
constexpr std::uint8_t kFileTypeRegular = 5;
constexpr std::uint8_t kFileTypeSymlink = 12;

constexpr std::uint16_t kAdTypeShort = 0;
constexpr std::uint16_t kAdTypeLong = 1;
constexpr std::uint16_t kAdTypeEmbedded = 3;

// `kUnwrittenLb` (物理 48) を読む READ(10) はここから始まる。
constexpr Lba kSecondEccBlockLba = 32;

// ECC ブロック境界へ切り上げると LBA 32 未満までが記録済みになり、
// `kUnwrittenLb` (物理 48) はその外側に出る。
constexpr Lba kLastRecorded = 31;

constexpr std::uint64_t kBetaLength = 3000;

void no_sleep(std::chrono::milliseconds /*duration*/) {}

constexpr std::uint32_t physical_of(std::uint32_t logical_block_number) {
  return static_cast<std::uint32_t>(kPartitionStart) + logical_block_number;
}

LogicalBlockAddress lba_of(std::uint32_t logical_block_number,
                           PartitionRef partition = kPartitionRef) {
  return LogicalBlockAddress{.logical_block_number = logical_block_number,
                             .partition_reference_number = partition};
}

ImageOpticalDevice::Config image_config(std::optional<Lba> last_recorded) {
  if (!last_recorded.has_value()) {
    return ImageOpticalDevice::Config{};
  }
  return ImageOpticalDevice::Config{.max_transfer_blocks = 128,
                                    .media = MediaProfile{.current_profile = 0x0041,  // BD-R
                                                          .last_recorded_address = *last_recorded,
                                                          .last_recorded_valid = true,
                                                          .unrecorded_start = std::nullopt,
                                                          .tracks = {}}};
}

struct Harness {
  explicit Harness(std::vector<std::byte> image, std::uint64_t total_blocks = kDefaultTotalBlocks,
                   std::optional<Lba> last_recorded = std::nullopt)
      : device(std::move(image), image_config(last_recorded)),
        lock(device, statistics, logger),
        range(MediaInfo{.type = last_recorded.has_value() ? MediaType::kBdR : MediaType::kBdRe,
                        .status = DiscStatus::kFinalized,
                        .total_blocks = total_blocks,
                        .sequential_without_pow = last_recorded.has_value()}),
        block_reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep),
        partitions(std::vector<PartitionEntry>{
            PartitionEntry{.reference_number = kPartitionRef,
                           .kind = PartitionMapKind::kPhysical,
                           .starting_location = kPartitionStart,
                           .length_blocks = total_blocks - kPartitionStart,
                           .free_blocks = 0,
                           .metadata_payload = std::nullopt}}) {
    DeviceSession session = lock.begin_session("directory-tree-builder-test");
    refreshed = range.refresh(session);
    const ChunkSize chunk = ChunkSize::from_bytes(image::kIcbLogicalBlockSize);
    const Result<TransferUnit> transfer = TransferUnit::create(chunk, 128);
    prefetcher.emplace(lock, range, block_reader, statistics, chunk, *transfer.value_or_null());
    adr.emplace(*prefetcher, partitions, logger);
    builder.emplace(*prefetcher, partitions, *adr, logger);
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RecordedRangeMap range;
  RetryingBlockReader block_reader;
  Result<void> refreshed = Error{};
  PartitionMapper partitions;
  std::optional<MetadataPrefetcher> prefetcher;
  std::optional<AllocationDescriptorReader> adr;
  std::optional<DirectoryTreeBuilder> builder;
};

// `DirectoryTreeBuilder::build()` は他のフィールドを参照しない。
VolumeLayout layout_with_file_set(std::uint32_t logical_block_number,
                                  PartitionRef partition = kPartitionRef) {
  VolumeLayout layout;
  layout.file_set_location = lba_of(logical_block_number, partition);
  return layout;
}

std::vector<std::byte> blank_image(std::uint64_t total_blocks = kDefaultTotalBlocks) {
  return std::vector<std::byte>(total_blocks * kLogicalBlockSize, std::byte{0});
}

void place(std::vector<std::byte>& image, std::uint32_t logical_block_number,
           std::span<const std::byte> bytes) {
  const std::size_t offset =
      static_cast<std::size_t>(physical_of(logical_block_number)) * kLogicalBlockSize;
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    image[offset + index] = bytes[index];
  }
}

void append(std::vector<std::byte>& out, const std::vector<std::byte>& tail) {
  out.insert(out.end(), tail.begin(), tail.end());
}

std::vector<std::byte> parent_fid(std::uint32_t content_lb, std::uint32_t parent_icb_lb) {
  return image::build_file_identifier(
      {.tag_location = content_lb,
       .file_characteristics = FileIdentifierDescriptor::kCharacteristicParent,
       .icb_block = parent_icb_lb,
       .icb_partition = kPartitionRef,
       .name = {}});
}

std::vector<std::byte> named_fid(std::uint32_t content_lb, std::string_view name,
                                 std::uint32_t icb_lb, std::uint8_t characteristics = 0,
                                 bool corrupt_checksum = false) {
  return image::build_file_identifier({.tag_location = content_lb,
                                       .file_characteristics = characteristics,
                                       .icb_block = icb_lb,
                                       .icb_partition = kPartitionRef,
                                       .name = name,
                                       .length_of_implementation_use = 0,
                                       .corrupt_checksum = corrupt_checksum});
}

std::vector<std::byte> directory_entry(std::uint32_t icb_lb, std::uint32_t content_lb,
                                       std::uint64_t content_length) {
  const std::vector<std::byte> allocation =
      image::encode_short_ad(static_cast<std::uint32_t>(content_length), 0, content_lb);
  return image::build_file_entry({.tag_location = icb_lb,
                                  .file_type = kFileTypeDirectory,
                                  .icb_flags = kAdTypeShort,
                                  .information_length = content_length,
                                  .allocation_descriptors = allocation});
}

std::vector<std::byte> directory_entry_with_allocation(std::uint32_t icb_lb,
                                                       const std::vector<std::byte>& allocation,
                                                       std::uint16_t ad_type,
                                                       std::uint64_t information_length) {
  return image::build_file_entry({.tag_location = icb_lb,
                                  .file_type = kFileTypeDirectory,
                                  .icb_flags = ad_type,
                                  .information_length = information_length,
                                  .allocation_descriptors = allocation});
}

std::uint64_t unpadded_length_of(const std::vector<std::byte>& descriptor) {
  const auto low = static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(descriptor[10]));
  const auto high = static_cast<std::uint64_t>(std::to_integer<std::uint8_t>(descriptor[11]));
  return 16 + low + (high << 8);
}

std::vector<std::byte> embedded_directory_entry(std::uint32_t icb_lb,
                                                const std::vector<std::byte>& content) {
  return image::build_file_entry({.tag_location = icb_lb,
                                  .file_type = kFileTypeDirectory,
                                  .icb_flags = kAdTypeEmbedded,
                                  .information_length = content.size(),
                                  .allocation_descriptors = content});
}

const DirEntry* find_child(const Node& node, std::string_view name) {
  for (const DirEntry& entry : node.children()) {
    if (entry.name == name) {
      return &entry;
    }
  }
  return nullptr;
}

const DirEntry* find_in_directory(const MetadataTree& tree, std::string_view directory,
                                  std::string_view name) {
  const DirEntry* entry = find_child(*tree.root(), directory);
  if (entry == nullptr) {
    return nullptr;
  }
  const Node* node = tree.node(entry->ino);
  if (node == nullptr) {
    return nullptr;
  }
  return find_child(*node, name);
}

bool has_truncation(const ParseFailureLog& failures, ErrorCode code) {
  for (const ParseFailure& failure : failures.entries()) {
    if (failure.error == code && failure.action == FailureAction::kTruncated) {
      return true;
    }
  }
  return false;
}

bool has_failure_action(const ParseFailureLog& failures, std::string_view descriptor,
                        FailureAction action) {
  for (const ParseFailure& failure : failures.entries()) {
    if (failure.descriptor == descriptor && failure.action == action) {
      return true;
    }
  }
  return false;
}

bool has_failure(const ParseFailureLog& failures, ErrorCode code) {
  for (const ParseFailure& failure : failures.entries()) {
    if (failure.error == code) {
      return true;
    }
  }
  return false;
}

std::vector<std::byte> standard_image() {
  std::vector<std::byte> image = blank_image();

  std::vector<std::byte> gamma_content;
  gamma_content.reserve(10);
  for (std::uint8_t value = 0; value < 10; ++value) {
    gamma_content.push_back(static_cast<std::byte>(value));
  }
  place(image, kGammaIcbLb,
        image::build_extended_file_entry({.tag_location = kGammaIcbLb,
                                          .file_type = kFileTypeRegular,
                                          .icb_flags = kAdTypeEmbedded,
                                          .information_length = gamma_content.size(),
                                          .allocation_descriptors = gamma_content,
                                          .stream_directory_block = 30,
                                          .stream_directory_partition = kPartitionRef}));

  std::vector<std::byte> alpha_content;
  append(alpha_content, parent_fid(kAlphaIcbLb, kRootIcbLb));
  append(alpha_content, named_fid(kAlphaIcbLb, "gamma", kGammaIcbLb));
  place(image, kAlphaIcbLb, embedded_directory_entry(kAlphaIcbLb, alpha_content));

  const std::vector<std::byte> beta_allocation =
      image::encode_short_ad(static_cast<std::uint32_t>(kBetaLength), 0, kBetaDataLb);
  place(image, kBetaIcbLb,
        image::build_file_entry({.tag_location = kBetaIcbLb,
                                 .file_type = kFileTypeRegular,
                                 .icb_flags = kAdTypeShort,
                                 .information_length = kBetaLength,
                                 .file_link_count = 2,
                                 .uid = 501,
                                 .gid = 502,
                                 .allocation_descriptors = beta_allocation}));

  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));
  append(root_content, named_fid(kRootContentLb, "alpha", kAlphaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicDirectory));
  append(root_content, named_fid(kRootContentLb, "zeta", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicDeleted));
  place(image, kRootContentLb, root_content);
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kRootContentLb, root_content.size()));

  place(image, kFileSetLb,
        image::build_file_set_descriptor({.tag_location = kFileSetLb,
                                          .root_icb_block = kRootIcbLb,
                                          .root_icb_partition = kPartitionRef,
                                          .logical_volume_identifier = "TESTVOL",
                                          .file_set_identifier = "TESTSET"}));
  return image;
}

std::vector<std::byte> image_with_root_content(const std::vector<std::byte>& root_content) {
  std::vector<std::byte> image = standard_image();
  place(image, kRootContentLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  place(image, kRootContentLb, root_content);
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kRootContentLb, root_content.size()));
  return image;
}

// TU-36-01
TEST(DirectoryTreeBuilderTest, BuildsTheRootDirectoryAndItsChildren) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);

  const Node* root = tree->root();
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(root->attr().ino, kRootIno);
  EXPECT_EQ(root->attr().kind, FileKind::kDirectory);
  ASSERT_EQ(root->children().size(), 2U);
  EXPECT_TRUE(failures.empty());
}

// TU-36-02
TEST(DirectoryTreeBuilderTest, ExcludesParentAndDeletedFileIdentifiers) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);

  EXPECT_EQ(find_child(*root, ""), nullptr);
  EXPECT_EQ(find_child(*root, "zeta"), nullptr);
}

// TU-36-03
TEST(DirectoryTreeBuilderTest, SortsChildrenByName) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  ASSERT_EQ(root->children().size(), 2U);

  // ディスク上の並びは "beta" が先だが、`children()` は名前昇順に整列されている。
  EXPECT_EQ(root->children()[0].name, "alpha");
  EXPECT_EQ(root->children()[1].name, "beta");
}

// TU-36-04
TEST(DirectoryTreeBuilderTest, RecordsAttributesOfARegularFile) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  const DirEntry* beta = find_child(*tree->root(), "beta");
  ASSERT_NE(beta, nullptr);
  EXPECT_EQ(beta->kind, FileKind::kRegular);
  EXPECT_TRUE(beta->hidden);
  EXPECT_EQ(beta->ino, kBetaIcbLb + 18);

  const Node* node = tree->node(beta->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, kBetaLength);
  EXPECT_EQ(node->attr().link_count, 2U);
  EXPECT_EQ(node->attr().uid, 501U);
  EXPECT_EQ(node->attr().gid, 502U);
  // Permissions を持たない File Entry。種別ビットだけが立つ (F-16)。
  EXPECT_EQ(node->attr().mode, 0x8000U);
  EXPECT_EQ(node->attr().blocks, (kBetaLength + 511) / 512);
  EXPECT_EQ(node->covered_length(), kBetaLength);
  EXPECT_FALSE(node->has_named_streams());
  // File Entry は Creation Time を持たず、File Times EA も無い。
  // 生成日時は Attribute Time で代用する。
  ASSERT_TRUE(node->attr().times.create.has_value());
  EXPECT_EQ(*node->attr().times.create, node->attr().times.attribute);

  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 1U);
  EXPECT_EQ((*extents)[0].location.logical_block_number, kBetaDataLb);
  EXPECT_EQ((*extents)[0].length, kBetaLength);
}

// TU-36-05
TEST(DirectoryTreeBuilderTest, ReadsADirectoryEmbeddedInItsIcb) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  const DirEntry* alpha = find_child(*tree->root(), "alpha");
  ASSERT_NE(alpha, nullptr);
  EXPECT_EQ(alpha->kind, FileKind::kDirectory);

  const Node* node = tree->node(alpha->ino);
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(node->children().size(), 1U);
  EXPECT_EQ(node->children()[0].name, "gamma");
  // immediate allocation のディレクトリは媒体ブロックを消費しない。
  EXPECT_EQ(node->attr().blocks, 0U);
}

// TU-36-06
TEST(DirectoryTreeBuilderTest, ReadsAnExtendedFileEntryWithEmbeddedDataAndNamedStreams) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  const Node* node = tree->node(kGammaIcbLb + 18);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().kind, FileKind::kRegular);
  EXPECT_TRUE(node->has_named_streams());
  EXPECT_TRUE(node->attr().times.create.has_value());

  const auto* embedded = std::get_if<EmbeddedData>(&node->content());
  ASSERT_NE(embedded, nullptr);
  EXPECT_EQ(embedded->size(), 10U);
}

constexpr std::uint32_t kLongContentLb = 12;
constexpr std::size_t kLongContentNames = 300;

std::vector<std::byte> content_with_names(std::uint32_t first_block, std::size_t names) {
  std::vector<std::byte> content;
  append(content, parent_fid(first_block, kRootIcbLb));
  for (std::size_t index = 0; index < names; ++index) {
    const auto block = first_block + static_cast<std::uint32_t>(content.size() / kLogicalBlockSize);
    append(content, named_fid(block, std::string(200, 'n') + std::to_string(index), kBetaIcbLb));
  }
  return content;
}

std::vector<std::byte> image_with_long_root_content() {
  const std::vector<std::byte> content = content_with_names(kLongContentLb, kLongContentNames);
  std::vector<std::byte> image = standard_image();
  place(image, kLongContentLb, content);
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kLongContentLb, content.size()));
  return image;
}

// TU-36-92
TEST(DirectoryTreeBuilderTest, ReadsADirectoryExtentLongerThanAChunk) {
  // Given
  Harness harness(image_with_long_root_content());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_EQ(built.value_or_null()->root()->children().size(), kLongContentNames);
  EXPECT_TRUE(failures.entries().empty());
}

// TU-36-93
TEST(DirectoryTreeBuilderTest, StopsWhenTheRestOfALongDirectoryExtentIsNotRecorded) {
  // Given
  Harness harness(image_with_long_root_content(), kDefaultTotalBlocks, kLastRecorded);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_TRUE(built.value_or_null()->root()->children().empty());
  EXPECT_TRUE(has_truncation(failures, ErrorCode::kCorruptExtentList));
}

constexpr PartitionRef kMetadataRef = 1;
constexpr std::uint32_t kMetadataFileIcbLb = 11;
constexpr std::uint32_t kFirstRunLb = 30;
constexpr std::uint32_t kSecondRunLb = 44;
constexpr std::uint32_t kMetadataBlocks = 3;

std::vector<PartitionEntry> partitions_with_metadata() {
  const LogicalBlockAddress metadata_file_icb = lba_of(kMetadataFileIcbLb);
  return {PartitionEntry{.reference_number = kPartitionRef,
                         .kind = PartitionMapKind::kPhysical,
                         .starting_location = kPartitionStart,
                         .length_blocks = kDefaultTotalBlocks - kPartitionStart,
                         .free_blocks = 0,
                         .metadata_payload = std::nullopt},
          PartitionEntry{.reference_number = kMetadataRef,
                         .kind = PartitionMapKind::kMetadata,
                         .starting_location = 0,
                         .length_blocks = kMetadataBlocks,
                         .free_blocks = 0,
                         .metadata_payload = MetadataPartitionMapPayload{
                             .metadata_file_icb = metadata_file_icb,
                             .metadata_mirror_file_icb = metadata_file_icb,
                             .metadata_bitmap_file_icb = std::nullopt,
                             .allocation_unit_size = 1,
                             .alignment_unit_size = 1,
                             .duplicate_metadata_flag = false,
                             .read_only_partition = std::nullopt}}};
}

// TU-36-94
TEST(DirectoryTreeBuilderTest, ReadsADirectoryExtentAcrossTheRunsOfTheMetadataFile) {
  // Given
  constexpr std::size_t kNames = 20;
  const std::vector<std::byte> content = content_with_names(0, kNames);
  const std::span<const std::byte> bytes{content};
  std::vector<std::byte> image = standard_image();
  place(image, kFirstRunLb, bytes.first(kLogicalBlockSize));
  place(image, kSecondRunLb, bytes.subspan(kLogicalBlockSize));
  std::vector<std::byte> runs = image::encode_short_ad(kLogicalBlockSize, 0, kFirstRunLb);
  append(runs, image::encode_short_ad((kMetadataBlocks - 1) * kLogicalBlockSize, 0, kSecondRunLb));
  place(image, kMetadataFileIcbLb,
        image::build_file_entry(
            {.tag_location = kMetadataFileIcbLb,
             .file_type = kFileTypeRegular,
             .icb_flags = kAdTypeShort,
             .information_length = std::uint64_t{kMetadataBlocks} * kLogicalBlockSize,
             .allocation_descriptors = runs}));
  place(image, kRootIcbLb,
        directory_entry_with_allocation(
            kRootIcbLb,
            image::encode_long_ad(static_cast<std::uint32_t>(content.size()), 0, 0, kMetadataRef),
            kAdTypeLong, content.size()));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);
  harness.partitions = PartitionMapper(partitions_with_metadata());
  ASSERT_TRUE(harness.partitions.resolve_metadata(*harness.prefetcher, *harness.adr, failures,
                                                  harness.logger));

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_EQ(built.value_or_null()->root()->children().size(), kNames);
  EXPECT_TRUE(failures.entries().empty());
}

// TU-36-91
TEST(DirectoryTreeBuilderTest, CountsTheBlocksOfEmbeddedDataFromItsLength) {
  // Given
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  ASSERT_TRUE(built);
  const Node* node = built.value_or_null()->node(kGammaIcbLb + 18);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().blocks, 1U);
}

// TU-36-07
TEST(DirectoryTreeBuilderTest, ReusesTheSameInodeForTwoNamesPointingToOneIcb) {
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "one", kBetaIcbLb));
  append(root_content, named_fid(kRootContentLb, "two", kBetaIcbLb));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_EQ(root->children().size(), 2U);
  EXPECT_EQ(root->children()[0].ino, root->children()[1].ino);
  EXPECT_NE(built.value_or_null()->node(root->children()[0].ino), nullptr);
}

// TU-36-08
TEST(DirectoryTreeBuilderTest, DetectsADirectoryCycle) {
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "loop", kRootIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicDirectory));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  EXPECT_TRUE(root->children().empty());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kIcbCycleDetected));
}

// TU-36-09
TEST(DirectoryTreeBuilderTest, ExcludesAChildWhoseIcbCannotBeParsed) {
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb));
  append(root_content, named_fid(kRootContentLb, "broken", kUnwrittenLb));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_EQ(root->children().size(), 1U);
  EXPECT_EQ(root->children()[0].name, "beta");
  ASSERT_FALSE(failures.empty());
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kExcluded);
  EXPECT_EQ(failures.entries()[0].path, std::optional<std::string>{"/broken"});
}

// TU-36-10
TEST(DirectoryTreeBuilderTest, ExcludesAChildOutsideThePartition) {
  std::vector<std::byte> root_content;
  append(root_content,
         image::build_file_identifier({.tag_location = kRootContentLb,
                                       .file_characteristics = 0,
                                       .icb_block = 0,
                                       .icb_partition = 9,  // 存在しない Partition Reference Number
                                       .name = "elsewhere"}));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  EXPECT_TRUE(built.value_or_null()->root()->children().empty());
  ASSERT_FALSE(failures.empty());
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kExcluded);
}

// TU-36-11
TEST(DirectoryTreeBuilderTest, TruncatesADirectoryAtACorruptFileIdentifier) {
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb));
  append(root_content, named_fid(kRootContentLb, "alpha", kAlphaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicDirectory, true));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_EQ(root->children().size(), 1U);
  EXPECT_EQ(root->children()[0].name, "beta");
  ASSERT_FALSE(failures.empty());
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kTruncated);
  // ルートのパスは空文字列であり、`ParseFailure::path` は値を持たない。
  EXPECT_FALSE(failures.entries()[0].path.has_value());
}

// TU-36-12
TEST(DirectoryTreeBuilderTest, ReadsADirectorySpanningTwoExtents) {
  std::vector<std::byte> first;
  append(first, parent_fid(kRootContentLb, kRootIcbLb));
  append(first, named_fid(kRootContentLb, "beta", kBetaIcbLb));

  std::vector<std::byte> second;
  append(second, named_fid(kSecondContentLb, "alpha", kAlphaIcbLb,
                           FileIdentifierDescriptor::kCharacteristicDirectory));

  std::vector<std::byte> image = standard_image();
  place(image, kRootContentLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  place(image, kRootContentLb, first);
  place(image, kSecondContentLb, second);

  std::vector<std::byte> allocation =
      image::encode_short_ad(static_cast<std::uint32_t>(first.size()), 0, kRootContentLb);
  append(allocation,
         image::encode_short_ad(static_cast<std::uint32_t>(second.size()), 0, kSecondContentLb));
  place(image, kRootIcbLb,
        image::build_file_entry({.tag_location = kRootIcbLb,
                                 .file_type = kFileTypeDirectory,
                                 .icb_flags = kAdTypeShort,
                                 .information_length = first.size() + second.size(),
                                 .allocation_descriptors = allocation}));

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_EQ(root->children().size(), 2U);
  EXPECT_EQ(root->children()[0].name, "alpha");
  EXPECT_EQ(root->children()[1].name, "beta");
}

// TU-36-13
TEST(DirectoryTreeBuilderTest, ExcludesEntriesWithAnUnsupportedFileType) {
  constexpr std::uint32_t kOddIcbLb = 11;
  constexpr std::uint8_t kFileTypeUnallocatedSpace = 1;

  std::vector<std::byte> image = standard_image();
  place(image, kOddIcbLb,
        image::build_file_entry({.tag_location = kOddIcbLb,
                                 .file_type = kFileTypeUnallocatedSpace,
                                 .icb_flags = kAdTypeEmbedded,
                                 .information_length = 0,
                                 .allocation_descriptors = {}}));

  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "odd", kOddIcbLb));
  place(image, kRootContentLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  place(image, kRootContentLb, root_content);
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kRootContentLb, root_content.size()));

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  EXPECT_TRUE(built.value_or_null()->root()->children().empty());
  ASSERT_EQ(failures.entries().size(), 1U);
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kUnsupportedFileType);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kExcluded);
  EXPECT_TRUE(std::ranges::any_of(records.records(), [](const std::string& record) {
    return record.starts_with("WARN") && record.find("/odd") != std::string::npos;
  }));
}

// TU-36-14
TEST(DirectoryTreeBuilderTest, MapsEachSpecialFileTypeToItsKind) {
  struct Case {
    std::uint8_t file_type;
    std::uint32_t icb_lb;
    std::string_view name;
    FileKind expected;
  };
  constexpr std::array<Case, 5> kCases{{
      {6, 11, "blk", FileKind::kBlockDevice},
      {7, 12, "chr", FileKind::kCharDevice},
      {9, 13, "fifo", FileKind::kFifo},
      {10, 14, "sock", FileKind::kSocket},
      {12, 15, "link", FileKind::kSymlink},
  }};

  std::vector<std::byte> image = standard_image();
  std::vector<std::byte> root_content;
  for (const Case& entry : kCases) {
    place(image, entry.icb_lb,
          image::build_file_entry({.tag_location = entry.icb_lb,
                                   .file_type = entry.file_type,
                                   .icb_flags = kAdTypeEmbedded,
                                   .information_length = 0,
                                   .allocation_descriptors = {}}));
    append(root_content, named_fid(kRootContentLb, entry.name, entry.icb_lb));
  }
  place(image, kRootContentLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  place(image, kRootContentLb, root_content);
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kRootContentLb, root_content.size()));

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_EQ(root->children().size(), kCases.size());
  for (const Case& entry : kCases) {
    const DirEntry* child = find_child(*root, entry.name);
    ASSERT_NE(child, nullptr) << entry.name;
    EXPECT_EQ(child->kind, entry.expected) << entry.name;
  }
}

// TU-36-15
TEST(DirectoryTreeBuilderTest, FailsWhenTheFileSetLocationIsOutsideAnyPartition) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb, 9), failures);
  EXPECT_FALSE(built);
}

// TU-36-16
TEST(DirectoryTreeBuilderTest, FailsWhenTheFileSetDescriptorCannotBeParsed) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kUnwrittenLb), failures);
  EXPECT_FALSE(built);
}

// TU-36-17
TEST(DirectoryTreeBuilderTest, FailsWhenTheFileSetLocationHoldsAnotherDescriptor) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  // ルートディレクトリの File Entry を File Set Descriptor として読ませる。
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kRootIcbLb), failures);
  ASSERT_FALSE(built);
  EXPECT_EQ(built.error_if_failed()->code, ErrorCode::kUnknownDescriptor);
}

// TU-36-18
TEST(DirectoryTreeBuilderTest, FailsWhenTheRootDirectoryIcbCannotBeParsed) {
  std::vector<std::byte> image = standard_image();
  place(image, kFileSetLb,
        image::build_file_set_descriptor({.tag_location = kFileSetLb,
                                          .root_icb_block = kUnwrittenLb,
                                          .root_icb_partition = kPartitionRef,
                                          .logical_volume_identifier = {},
                                          .file_set_identifier = {}}));

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  EXPECT_FALSE(built);
  EXPECT_FALSE(failures.empty());
}

// TU-36-19
TEST(DirectoryTreeBuilderTest, StopsAtTheMaximumDirectoryDepth) {
  // 1 ブロックにつき 1 階層を作る。ディレクトリの内容を immediate allocation で置くため、
  // 階層ごとに必要なブロックは 1 つで済む。
  constexpr std::uint32_t kDepthLimit = 1024;
  constexpr std::uint32_t kFirstLevelLb = kRootIcbLb;
  constexpr std::uint32_t kLastLevelLb = kFirstLevelLb + kDepthLimit + 1;
  // `MetadataPrefetcher` の計画単位 (64 KiB = 32 ブロック) は媒体の終端を越えて
  // 切り詰められないため、最後に読むブロックを含むチャンクが収まる大きさにする。
  constexpr std::uint64_t kChunkBlocks = 32;
  constexpr std::uint64_t kTotalBlocks =
      ((kPartitionStart + kLastLevelLb) / kChunkBlocks + 1) * kChunkBlocks;

  std::vector<std::byte> image = blank_image(kTotalBlocks);
  place(image, kFileSetLb,
        image::build_file_set_descriptor({.tag_location = kFileSetLb,
                                          .root_icb_block = kRootIcbLb,
                                          .root_icb_partition = kPartitionRef,
                                          .logical_volume_identifier = {},
                                          .file_set_identifier = {}}));
  for (std::uint32_t level = kFirstLevelLb; level < kLastLevelLb; ++level) {
    std::vector<std::byte> content;
    append(content,
           named_fid(level, "d", level + 1, FileIdentifierDescriptor::kCharacteristicDirectory));
    place(image, level, embedded_directory_entry(level, content));
  }
  place(image, kLastLevelLb, embedded_directory_entry(kLastLevelLb, {}));

  Harness harness(std::move(image), kTotalBlocks);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();

  // 深さ制限までは辿れる。
  const Node* node = tree->root();
  for (std::uint32_t depth = 0; depth < kDepthLimit; ++depth) {
    ASSERT_EQ(node->children().size(), 1U) << "depth=" << depth;
    node = tree->node(node->children()[0].ino);
    ASSERT_NE(node, nullptr) << "depth=" << depth;
  }
  // 制限を 1 段超えた先は打ち切られる。
  EXPECT_TRUE(node->children().empty());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kIcbCycleDetected));
}

//
// `DirectoryTreeBuilder` の巡回検出集合 (訪問済みディレクトリ ICB) と
// `AllocationDescriptorReader` の巡回検出集合 (訪問済み AED ブロック) は
// 対象が重ならない。後者は `resolve()` 1 回ごとの局所的な集合であり、
// 木の走査をまたいで持ち越されない。
//
// 2 つのファイルが同じ AED ブロックを継続先に持つイメージで確認する。集合が
// 共有されていれば 2 つ目のファイルは「訪問済み」として打ち切られる。
// TU-36-20
TEST(DirectoryTreeBuilderTest, KeepsAedVisitedBlocksSeparateFromTheDirectoryWalk) {
  constexpr std::uint32_t kFileOneIcbLb = 10;
  constexpr std::uint32_t kFileTwoIcbLb = 11;
  constexpr std::uint32_t kSharedAedLb = 21;
  constexpr std::uint32_t kSharedDataLb = 22;

  // AED の中身は 2 番目のエクステント 1 件。
  const std::vector<std::byte> continued_ad =
      image::encode_short_ad(kLogicalBlockSize, 0, kSharedDataLb);

  // ICB 本体は 1 番目のエクステント + 同じ AED への継続 (type=3)。
  std::vector<std::byte> allocation = image::encode_short_ad(kLogicalBlockSize, 0, kBetaDataLb);
  append(allocation, image::encode_short_ad(kLogicalBlockSize, 3, kSharedAedLb));

  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "one", kFileOneIcbLb));
  append(root_content, named_fid(kRootContentLb, "two", kFileTwoIcbLb));
  std::vector<std::byte> image = image_with_root_content(root_content);

  place(image, kSharedAedLb,
        image::build_allocation_extent_descriptor(kSharedAedLb, 0, continued_ad));
  for (const std::uint32_t icb_lb : {kFileOneIcbLb, kFileTwoIcbLb}) {
    place(image, icb_lb,
          image::build_file_entry({.tag_location = icb_lb,
                                   .file_type = kFileTypeRegular,
                                   .icb_flags = kAdTypeShort,
                                   .information_length = std::uint64_t{2} * kLogicalBlockSize,
                                   .allocation_descriptors = allocation}));
  }

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  const Node* root = tree->root();
  ASSERT_EQ(root->children().size(), 2U);

  // 2 つのファイルはどちらも AED の先まで解決できる。
  for (const DirEntry& entry : root->children()) {
    const Node* node = tree->node(entry.ino);
    ASSERT_NE(node, nullptr) << entry.name;
    const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
    ASSERT_NE(extents, nullptr) << entry.name;
    ASSERT_EQ(extents->size(), 2U) << entry.name;
    EXPECT_EQ((*extents)[1].location.logical_block_number, kSharedDataLb) << entry.name;
    EXPECT_EQ(node->covered_length(), 2 * kLogicalBlockSize) << entry.name;
  }
  EXPECT_TRUE(failures.empty());
}

// TU-36-21
TEST(DirectoryTreeBuilderTest, RecordsFailuresWithoutLoggingWhenWarningsAreDisabled) {
  // ParseFailureLog は事後の参照用、Logger はマウント中の可視性用で目的が異なる。
  // WARNING が無効なときは、ログへ出さずに記録だけ残す。
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "broken", kBetaIcbLb, 0, true));
  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  harness.logger.set_level(LogLevel::kError);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  EXPECT_FALSE(failures.empty());
}

// TU-36-22
TEST(DirectoryTreeBuilderTest, ExcludesAChildWhoseIcbCannotBeRead) {
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "unreadable", kUnwrittenLb));
  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  // ICB を置いた論理ブロック 40 は物理 48 で、2 つ目の ECC ブロック (LBA 32 から)
  // に入る。そこへの READ(10) だけを、再試行の分も含めて失敗させる。
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = kSecondEccBlockLba,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(find_child(*root, "unreadable"), nullptr);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kDeviceIo));
}

// TU-36-23
TEST(DirectoryTreeBuilderTest, ExcludesAChildWhoseIcbIsNotRecorded) {
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "unwritten", kUnwrittenLb));
  Harness harness(image_with_root_content(root_content), kDefaultTotalBlocks, kLastRecorded);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(find_child(*root, "unwritten"), nullptr);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kCorruptExtentList));
}

// TU-36-24
TEST(DirectoryTreeBuilderTest, SkipsUnrecordedAndEmptyDirectoryExtents) {
  // 未記録のエクステントに FID は無く、長さ 0 のエクステントには読む中身が無い。
  // どちらも穴として読み飛ばし、後続のエクステントから FID を拾う。
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb));
  append(root_content, named_fid(kRootContentLb, "alpha", kAlphaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicDirectory));

  std::vector<std::byte> allocation;
  append(allocation, image::encode_short_ad(kLogicalBlockSize, 1, kUnwrittenLb));  // 未記録
  append(allocation, image::encode_short_ad(0, 0, kSecondContentLb));              // 長さ 0
  append(allocation, image::encode_short_ad(static_cast<std::uint32_t>(root_content.size()), 0,
                                            kRootContentLb));

  std::vector<std::byte> image = standard_image();
  place(image, kRootContentLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  place(image, kRootContentLb, root_content);
  place(image, kRootIcbLb,
        directory_entry_with_allocation(kRootIcbLb, allocation, kAdTypeShort, root_content.size()));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(root->children().size(), 2U);
}

// TU-36-25
TEST(DirectoryTreeBuilderTest, StopsAtADirectoryExtentInAnUnknownPartition) {
  // long_ad は Partition Reference Number を持つ。存在しない番号を指すエクステントは物理 LBA に
  // 変換できないため、そこで読み出しを打ち切る (子は 1 件も現れない)。
  constexpr PartitionRef kUnknownPartition = 7;
  const std::vector<std::byte> allocation =
      image::encode_long_ad(kLogicalBlockSize, 0, kRootContentLb, kUnknownPartition);

  std::vector<std::byte> image = standard_image();
  place(image, kRootIcbLb,
        directory_entry_with_allocation(kRootIcbLb, allocation, kAdTypeLong, kLogicalBlockSize));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_TRUE(root->children().empty());
  EXPECT_TRUE(has_failure_action(failures, "FileEntry", FailureAction::kTruncated));
}

// TU-36-26
TEST(DirectoryTreeBuilderTest, StopsWhenADirectoryExtentCannotBeRead) {
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kUnwrittenLb, kRootIcbLb));
  append(root_content, named_fid(kUnwrittenLb, "beta", kBetaIcbLb));

  std::vector<std::byte> image = standard_image();
  place(image, kUnwrittenLb, root_content);
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kUnwrittenLb, root_content.size()));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = kSecondEccBlockLba,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_TRUE(root->children().empty());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kDeviceIo));
}

// TU-36-27
TEST(DirectoryTreeBuilderTest, StopsWhenADirectoryExtentIsNotRecorded) {
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kUnwrittenLb, kRootIcbLb));
  append(root_content, named_fid(kUnwrittenLb, "beta", kBetaIcbLb));

  std::vector<std::byte> image = standard_image();
  place(image, kUnwrittenLb, root_content);
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kUnwrittenLb, root_content.size()));
  Harness harness(std::move(image), kDefaultTotalBlocks, kLastRecorded);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_TRUE(root->children().empty());
  EXPECT_TRUE(has_failure_action(failures, "FileEntry", FailureAction::kTruncated));
}

// TU-36-28
TEST(DirectoryTreeBuilderTest, StopsWhenADirectorySlotHoldsAnotherDescriptor) {
  // FID が並ぶはずの位置に別種の descriptor がある。タグは正しいので解析は通るが、
  // FID ではないため、そこで列挙を打ち切る。
  std::vector<std::byte> image = standard_image();
  place(image, kRootContentLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  place(image, kRootContentLb,
        image::build_allocation_extent_descriptor(kRootContentLb, 0, std::vector<std::byte>{}));
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kRootContentLb, kLogicalBlockSize));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_TRUE(root->children().empty());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnknownDescriptor));
}

// TU-36-29
TEST(DirectoryTreeBuilderTest, StopsWhenAFileIdentifierRunsPastTheDirectoryData) {
  // FID は 4 バイト境界へ切り上げた位置に次が続く。ディレクトリの長さが
  // 切り上げ前で尽きていると、次の FID の位置がデータの外へ出る。FID 自体は
  // 読めるので、解析の失敗ではなく長さの矛盾として扱う。
  const std::vector<std::byte> fid = named_fid(kRootContentLb, "ab", kBetaIcbLb);
  const std::uint64_t unpadded = unpadded_length_of(fid);
  ASSERT_LT(unpadded, fid.size());

  std::vector<std::byte> image = standard_image();
  place(image, kRootContentLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  place(image, kRootContentLb, fid);
  place(image, kRootIcbLb, directory_entry(kRootIcbLb, kRootContentLb, unpadded));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_TRUE(root->children().empty());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kTruncatedDescriptor));
}

// TU-36-30
TEST(DirectoryTreeBuilderTest, ExcludesAChildWhoseIcbIsNeitherFileEntryKind) {
  // Indirect Entry や Terminal Entry のように、File Entry でも
  // Extended File Entry でもない descriptor は一律に未知として扱う。
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "other", kSecondContentLb));

  std::vector<std::byte> image = image_with_root_content(root_content);
  place(image, kSecondContentLb,
        image::build_allocation_extent_descriptor(kSecondContentLb, 0, std::vector<std::byte>{}));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(find_child(*root, "other"), nullptr);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnknownDescriptor));
}

// TU-36-31
TEST(DirectoryTreeBuilderTest, ExcludesUnallocatedExtentsFromTheBlockCount) {
  // 種別 2 (Not Allocated) のエクステントは媒体を消費しない。st_blocks には
  // 種別 0 (Recorded) と種別 1 (Not Recorded) の長さだけを数える。
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "sparse", kBetaIcbLb));

  std::vector<std::byte> allocation = image::encode_short_ad(kLogicalBlockSize, 0, kBetaDataLb);
  const std::vector<std::byte> unallocated = image::encode_short_ad(kLogicalBlockSize, 2, 0);
  allocation.insert(allocation.end(), unallocated.begin(), unallocated.end());

  std::vector<std::byte> image = image_with_root_content(root_content);
  place(image, kBetaIcbLb,
        image::build_file_entry({.tag_location = kBetaIcbLb,
                                 .file_type = kFileTypeRegular,
                                 .icb_flags = kAdTypeShort,
                                 .information_length = std::uint64_t{2} * kLogicalBlockSize,
                                 .allocation_descriptors = allocation}));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  const DirEntry* child = find_child(*tree->root(), "sparse");
  ASSERT_NE(child, nullptr);
  const Node* node = tree->node(child->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, std::uint64_t{2} * kLogicalBlockSize);
  // 記録済みの 1 ブロック分 (2048 バイト) だけを数える。
  EXPECT_EQ(node->attr().blocks, kLogicalBlockSize / 512);
}

// TU-36-32
TEST(DirectoryTreeBuilderTest, DetectsNamedStreamsFromEitherHalfOfTheStreamDirectoryIcb) {
  // Extended File Entry の Stream Directory ICB は長さ 0 のとき「無し」を表す。
  // 判定は Logical Block Number と Partition Reference Number の双方を見る。どちらも 0 のときだけ
  // Named Stream を持たないと扱う。
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, "plain", kBetaIcbLb));
  append(root_content, named_fid(kRootContentLb, "streamed", kSecondContentLb));

  std::vector<std::byte> image = image_with_root_content(root_content);
  place(image, kBetaIcbLb,
        image::build_extended_file_entry({.tag_location = kBetaIcbLb,
                                          .file_type = kFileTypeRegular,
                                          .icb_flags = kAdTypeEmbedded,
                                          .information_length = 0,
                                          .allocation_descriptors = {},
                                          .stream_directory_block = 0,
                                          .stream_directory_partition = 0}));
  place(image, kSecondContentLb,
        image::build_extended_file_entry({.tag_location = kSecondContentLb,
                                          .file_type = kFileTypeRegular,
                                          .icb_flags = kAdTypeEmbedded,
                                          .information_length = 0,
                                          .allocation_descriptors = {},
                                          .stream_directory_block = 0,
                                          .stream_directory_partition = 1}));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  const DirEntry* plain = find_child(*tree->root(), "plain");
  ASSERT_NE(plain, nullptr);
  const Node* plain_node = tree->node(plain->ino);
  ASSERT_NE(plain_node, nullptr);
  EXPECT_FALSE(plain_node->has_named_streams());

  const DirEntry* streamed = find_child(*tree->root(), "streamed");
  ASSERT_NE(streamed, nullptr);
  const Node* streamed_node = tree->node(streamed->ino);
  ASSERT_NE(streamed_node, nullptr);
  EXPECT_TRUE(streamed_node->has_named_streams());
}

// EAHD の位置欄は使われないため 0 のままにする。
std::vector<std::byte> xattr_space(std::uint32_t icb_lb, const std::vector<std::byte>& attributes,
                                   bool corrupt_header_checksum = false) {
  std::vector<std::byte> space =
      image::build_extended_attribute_header(icb_lb, 0, 0, corrupt_header_checksum);
  append(space, attributes);
  return space;
}

std::vector<std::byte> entry_with_xattr(std::uint32_t icb_lb, std::uint8_t file_type,
                                        const std::vector<std::byte>& extended_attributes) {
  return image::build_file_entry({.tag_location = icb_lb,
                                  .file_type = file_type,
                                  .icb_flags = kAdTypeEmbedded,
                                  .information_length = 0,
                                  .allocation_descriptors = {},
                                  .extended_attributes = extended_attributes});
}

std::vector<std::byte> image_with_single_child(const std::string& name,
                                               const std::vector<std::byte>& child_entry) {
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, named_fid(kRootContentLb, name, kBetaIcbLb));
  std::vector<std::byte> image = image_with_root_content(root_content);
  place(image, kBetaIcbLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  place(image, kBetaIcbLb, child_entry);
  return image;
}

const Node* child_node(const MetadataTree& tree, std::string_view name) {
  const DirEntry* child = find_child(*tree.root(), name);
  if (child == nullptr) {
    return nullptr;
  }
  return tree.node(child->ino);
}

// TU-36-33
TEST(DirectoryTreeBuilderTest, LeavesThePermissionBitsClearWhenTheEntryGrantsNothing) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(root->attr().mode, static_cast<std::uint32_t>(S_IFDIR));
}

// TU-36-34
TEST(DirectoryTreeBuilderTest, BuildsTheDeviceIdOfABlockDeviceFromItsExtendedAttribute) {
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_device_specification_attribute(8, 3));
  Harness harness(image_with_single_child("disk", entry_with_xattr(kBetaIcbLb, 6, space)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "disk");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().rdev, makedev(8, 3));
  EXPECT_EQ(node->attr().mode & static_cast<std::uint32_t>(S_IFMT),
            static_cast<std::uint32_t>(S_IFBLK));
}

// TU-36-35
TEST(DirectoryTreeBuilderTest, BuildsTheDeviceIdOfACharacterDeviceFromItsExtendedAttribute) {
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_device_specification_attribute(5, 1));
  Harness harness(image_with_single_child("tty", entry_with_xattr(kBetaIcbLb, 7, space)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "tty");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().rdev, makedev(5, 1));
  EXPECT_EQ(node->attr().mode & static_cast<std::uint32_t>(S_IFMT),
            static_cast<std::uint32_t>(S_IFCHR));
}

// TU-36-36
TEST(DirectoryTreeBuilderTest, KeepsADeviceFileWithoutADeviceSpecificationAttribute) {
  Harness harness(image_with_single_child("disk", entry_with_xattr(kBetaIcbLb, 6, {})));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "disk");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().rdev, 0U);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnsupportedFormat));
}

// TU-36-37
TEST(DirectoryTreeBuilderTest, IgnoresADeviceSpecificationAttributeOnARegularFile) {
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_device_specification_attribute(8, 3));
  Harness harness(
      image_with_single_child("plain", entry_with_xattr(kBetaIcbLb, kFileTypeRegular, space)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().rdev, 0U);
}

// TU-36-38
TEST(DirectoryTreeBuilderTest, TakesTheCreationTimeFromTheFileTimesAttribute) {
  const std::vector<std::byte> stamp = image::encode_timestamp(2000, 1, 2, 3, 4, 5);
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_file_times_attribute(1, stamp));
  Harness harness(
      image_with_single_child("plain", entry_with_xattr(kBetaIcbLb, kFileTypeRegular, space)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(node->attr().times.create.has_value());
  const auto expected =
      std::chrono::sys_days{std::chrono::year{2000} / std::chrono::January / std::chrono::day{2}} +
      std::chrono::hours{3} + std::chrono::minutes{4} + std::chrono::seconds{5};
  EXPECT_EQ(*node->attr().times.create, expected);
  EXPECT_NE(*node->attr().times.create, node->attr().times.attribute);
}

// TU-36-39
TEST(DirectoryTreeBuilderTest, FallsBackToTheAttributeTimeWithoutAFileTimesAttribute) {
  Harness harness(
      image_with_single_child("plain", entry_with_xattr(kBetaIcbLb, kFileTypeRegular, {})));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(node->attr().times.create.has_value());
  EXPECT_EQ(*node->attr().times.create, node->attr().times.attribute);
}

// TU-36-47
TEST(DirectoryTreeBuilderTest, RecordsAFailureWhenTheFileTimesEndsBeforeTheCreationTime) {
  // Data Length 4 バイトだけで、File Time Existence が無い。Attribute Length は
  // 妥当なので走査は続くが、この 1 件からは生成日時を決められない。
  const std::vector<std::byte> attribute = image::encode_generic_extended_attribute(
      kFileTimesAttributeType, 1, std::vector<std::byte>(4, std::byte{0}));
  Harness harness(image_with_single_child(
      "plain", entry_with_xattr(kBetaIcbLb, kFileTypeRegular, xattr_space(kBetaIcbLb, attribute))));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(node->attr().times.create.has_value());
  EXPECT_EQ(*node->attr().times.create, node->attr().times.attribute);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kTruncatedDescriptor));
}

// TU-36-40
TEST(DirectoryTreeBuilderTest, PrefersTheCreationTimeOfAnExtendedFileEntry) {
  const std::vector<std::byte> stamp = image::encode_timestamp(2000, 1, 2, 3, 4, 5);
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_file_times_attribute(1, stamp));
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = kBetaIcbLb,
                                        .file_type = kFileTypeRegular,
                                        .icb_flags = kAdTypeEmbedded,
                                        .information_length = 0,
                                        .allocation_descriptors = {},
                                        .extended_attributes = space});
  Harness harness(image_with_single_child("plain", entry));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(node->attr().times.create.has_value());
  // Extended File Entry 自身の Creation Time は他の時刻と同じ日付で書かれている。
  // File Times EA (2000-01-02) を採っていないことがこれで分かる。
  EXPECT_EQ(*node->attr().times.create, node->attr().times.attribute);
}

// TU-36-41
TEST(DirectoryTreeBuilderTest, RecordsAnExtendedAttributeWhoseLengthIsNotAMultipleOfFour) {
  std::vector<std::byte> attribute = image::encode_device_specification_attribute(8, 3);
  // Attribute Length (BP8) を 4 の倍数でない値へ書き換える。
  attribute[8] = static_cast<std::byte>(std::to_integer<std::uint8_t>(attribute[8]) + 1);
  Harness harness(image_with_single_child(
      "disk", entry_with_xattr(kBetaIcbLb, 6, xattr_space(kBetaIcbLb, attribute))));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  EXPECT_NE(child_node(*built.value_or_null(), "disk"), nullptr);
  EXPECT_FALSE(failures.entries().empty());
}

// TU-36-42
TEST(DirectoryTreeBuilderTest, ReadsTheAttributesBehindABrokenHeaderDescriptor) {
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_device_specification_attribute(8, 3), true);
  Harness harness(image_with_single_child("disk", entry_with_xattr(kBetaIcbLb, 6, space)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "disk");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().rdev, makedev(8, 3));
}

// TU-36-43
TEST(DirectoryTreeBuilderTest, ReadsTheDeviceSpecificationAttributeFromTheExtendedAttributeIcb) {
  const std::vector<std::byte> space =
      xattr_space(kEaIcbLb, image::encode_device_specification_attribute(8, 3));
  const std::vector<std::byte> device_entry =
      image::build_file_entry({.tag_location = kBetaIcbLb,
                               .file_type = 6,
                               .icb_flags = kAdTypeEmbedded,
                               .information_length = 0,
                               .allocation_descriptors = {},
                               .extended_attributes = {},
                               .extended_attribute_icb_block = kEaIcbLb,
                               .extended_attribute_icb_partition = kPartitionRef,
                               .extended_attribute_icb_length = kLogicalBlockSize});
  std::vector<std::byte> image = image_with_single_child("disk", device_entry);
  place(image, kEaIcbLb,
        image::build_file_entry({.tag_location = kEaIcbLb,
                                 .file_type = kFileTypeRegular,
                                 .icb_flags = kAdTypeEmbedded,
                                 .information_length = space.size(),
                                 .allocation_descriptors = space}));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "disk");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().rdev, makedev(8, 3));
}

// TU-36-44
TEST(DirectoryTreeBuilderTest, SkipsAnAttributeThatIsNotADeviceSpecificationOnADeviceFile) {
  const std::vector<std::byte> stamp = image::encode_timestamp(2000, 1, 2, 3, 4, 5);
  // File Times は Device Specification ではないため、装置番号の探索では読み飛ばす。
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_file_times_attribute(1, stamp));
  Harness harness(image_with_single_child("disk", entry_with_xattr(kBetaIcbLb, 6, space)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "disk");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().rdev, 0U);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnsupportedFormat));
}

// TU-36-45
TEST(DirectoryTreeBuilderTest, KeepsADeviceFileWhoseDeviceSpecificationIsTruncated) {
  // Implementation Use Length 4 バイトだけで、Major / Minor が無い。
  const std::vector<std::byte> attribute = image::encode_generic_extended_attribute(
      kDeviceSpecificationAttributeType, 1, std::vector<std::byte>(4, std::byte{0}));
  Harness harness(image_with_single_child(
      "disk", entry_with_xattr(kBetaIcbLb, 6, xattr_space(kBetaIcbLb, attribute))));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "disk");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().rdev, 0U);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnsupportedFormat));
}

// TU-36-46
TEST(DirectoryTreeBuilderTest, FallsBackToTheAttributeTimeWhenTheFileTimesHasNoCreationTime) {
  const std::vector<std::byte> no_times;
  // File Time Existence のビット 0 が立っていないため、生成日時は記録されていない。
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_file_times_attribute(0, no_times));
  Harness harness(
      image_with_single_child("plain", entry_with_xattr(kBetaIcbLb, kFileTypeRegular, space)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(node->attr().times.create.has_value());
  EXPECT_EQ(*node->attr().times.create, node->attr().times.attribute);
}

std::vector<std::byte> path_component(std::uint8_t type, std::string_view name) {
  std::vector<std::byte> identifier;
  if (!name.empty()) {
    identifier.push_back(static_cast<std::byte>(image::kCompressionId8));
    for (const char letter : name) {
      identifier.push_back(static_cast<std::byte>(letter));
    }
  }
  std::vector<std::byte> bytes;
  bytes.push_back(static_cast<std::byte>(type));
  bytes.push_back(static_cast<std::byte>(identifier.size()));
  bytes.push_back(std::byte{0});  // Component File Version Number
  bytes.push_back(std::byte{0});
  append(bytes, identifier);
  return bytes;
}

std::vector<std::byte> embedded_symlink_entry(const std::vector<std::byte>& components) {
  return image::build_file_entry({.tag_location = kBetaIcbLb,
                                  .file_type = kFileTypeSymlink,
                                  .icb_flags = kAdTypeEmbedded,
                                  .information_length = components.size(),
                                  .allocation_descriptors = components});
}

std::vector<std::byte> extent_symlink_entry(std::uint32_t content_lb, std::uint64_t length) {
  const std::vector<std::byte> allocation =
      image::encode_short_ad(static_cast<std::uint32_t>(length), 0, content_lb);
  return image::build_file_entry({.tag_location = kBetaIcbLb,
                                  .file_type = kFileTypeSymlink,
                                  .icb_flags = kAdTypeShort,
                                  .information_length = length,
                                  .allocation_descriptors = allocation});
}

// TU-36-48
TEST(DirectoryTreeBuilderTest, RestoresASymbolicLinkEmbeddedInItsIcb) {
  std::vector<std::byte> components;
  append(components, path_component(2, {}));
  append(components, path_component(5, "target"));
  Harness harness(image_with_single_child("link", embedded_symlink_entry(components)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "link");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().kind, FileKind::kSymlink);
  const auto* target = std::get_if<SymlinkTarget>(&node->content());
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(*target, "/target");
}

// TU-36-49
TEST(DirectoryTreeBuilderTest, RestoresASymbolicLinkStoredInAnExtent) {
  std::vector<std::byte> components;
  append(components, path_component(3, {}));
  append(components, path_component(5, "target"));
  std::vector<std::byte> image =
      image_with_single_child("link", extent_symlink_entry(kSecondContentLb, components.size()));
  place(image, kSecondContentLb, components);
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "link");
  ASSERT_NE(node, nullptr);
  const auto* target = std::get_if<SymlinkTarget>(&node->content());
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(*target, "../target");
}

// TU-36-50
TEST(DirectoryTreeBuilderTest, KeepsALinkWhoseComponentTypeIsUnsupported) {
  std::vector<std::byte> components;
  append(components, path_component(1, {}));
  append(components, path_component(5, "target"));
  Harness harness(image_with_single_child("link", embedded_symlink_entry(components)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "link");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(std::get_if<SymlinkTarget>(&node->content()), nullptr);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnsupportedPathComponent));
}

// TU-36-51
TEST(DirectoryTreeBuilderTest, KeepsALinkWhoseExtentCannotBeRead) {
  std::vector<std::byte> components;
  append(components, path_component(5, "target"));
  std::vector<std::byte> image =
      image_with_single_child("link", extent_symlink_entry(kUnwrittenLb, components.size()));
  place(image, kUnwrittenLb, components);
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = kSecondEccBlockLba,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "link");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(std::get_if<SymlinkTarget>(&node->content()), nullptr);
  EXPECT_TRUE(has_failure_action(failures, "Pathname", FailureAction::kTruncated));
}

// TU-36-52
TEST(DirectoryTreeBuilderTest, RestoresAnEmptySymbolicLinkTarget) {
  Harness harness(image_with_single_child("link", embedded_symlink_entry({})));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "link");
  ASSERT_NE(node, nullptr);
  const auto* target = std::get_if<SymlinkTarget>(&node->content());
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(*target, "");
}

// TU-36-53
TEST(DirectoryTreeBuilderTest, ContinuesPastADeletedFidWithCompressionId254) {
  const std::vector<std::byte> deleted_identifier = {std::byte{0xFE}, std::byte{'x'},
                                                     std::byte{'x'}};

  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content,
         image::build_file_identifier(
             {.tag_location = kRootContentLb,
              .file_characteristics = FileIdentifierDescriptor::kCharacteristicDeleted,
              .icb_block = kBetaIcbLb,
              .icb_partition = kPartitionRef,
              .name = {},
              .raw_identifier = deleted_identifier}));
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);

  EXPECT_EQ(root->children().size(), 1U);
  EXPECT_NE(find_child(*root, "beta"), nullptr);
  EXPECT_TRUE(failures.empty());
}

// TU-36-54
TEST(DirectoryTreeBuilderTest, ExcludesAnUndecodableFidAndContinuesToTheNextOne) {
  const std::vector<std::byte> bad_identifier = {std::byte{99}, std::byte{'x'}, std::byte{'x'}};

  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, image::build_file_identifier({.tag_location = kRootContentLb,
                                                     .file_characteristics = 0,
                                                     .icb_block = kBetaIcbLb,
                                                     .icb_partition = kPartitionRef,
                                                     .name = {},
                                                     .raw_identifier = bad_identifier}));
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);

  EXPECT_EQ(root->children().size(), 1U);
  EXPECT_NE(find_child(*root, "beta"), nullptr);
  ASSERT_EQ(failures.entries().size(), 1U);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kExcluded);
}

// TU-36-55
TEST(DirectoryTreeBuilderTest, ExcludesANonDeletedFidWithCompressionId254) {
  const std::vector<std::byte> raw_name = {std::byte{0xFE}, std::byte{'x'}, std::byte{'x'}};

  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content,
         image::build_file_identifier({.tag_location = kRootContentLb,
                                       .file_characteristics = 0,  // 削除ビットを立てない
                                       .icb_block = kBetaIcbLb,
                                       .icb_partition = kPartitionRef,
                                       .name = {},
                                       .raw_identifier = raw_name}));
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);

  EXPECT_EQ(root->children().size(), 1U);
  EXPECT_NE(find_child(*root, "beta"), nullptr);
  ASSERT_EQ(failures.entries().size(), 1U);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kExcluded);
}

// TU-36-56
TEST(DirectoryTreeBuilderTest, ExcludesAFidWhoseNameContainsASlash) {
  const std::vector<std::byte> raw_name = {std::byte{8}, std::byte{'a'}, std::byte{'/'},
                                           std::byte{'b'}};

  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, image::build_file_identifier({.tag_location = kRootContentLb,
                                                     .file_characteristics = 0,
                                                     .icb_block = kBetaIcbLb,
                                                     .icb_partition = kPartitionRef,
                                                     .name = {},
                                                     .raw_identifier = raw_name}));
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);

  EXPECT_EQ(root->children().size(), 1U);
  EXPECT_NE(find_child(*root, "beta"), nullptr);
  ASSERT_EQ(failures.entries().size(), 1U);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kExcluded);
}

// TU-36-57
TEST(DirectoryTreeBuilderTest, ExcludesAFidWhoseNameContainsNul) {
  const std::vector<std::byte> raw_name = {std::byte{8}, std::byte{'a'}, std::byte{0},
                                           std::byte{'b'}};

  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootContentLb, kRootIcbLb));
  append(root_content, image::build_file_identifier({.tag_location = kRootContentLb,
                                                     .file_characteristics = 0,
                                                     .icb_block = kBetaIcbLb,
                                                     .icb_partition = kPartitionRef,
                                                     .name = {},
                                                     .raw_identifier = raw_name}));
  append(root_content, named_fid(kRootContentLb, "beta", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));

  Harness harness(image_with_root_content(root_content));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_NE(root, nullptr);

  EXPECT_EQ(root->children().size(), 1U);
  EXPECT_NE(find_child(*root, "beta"), nullptr);
  ASSERT_EQ(failures.entries().size(), 1U);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kExcluded);
}

// 生成器が File Entry の日時に書く 2026-08-29 12:00:00 を UTC とみなした時点。
FileTime generated_time_as_utc() {
  return std::chrono::sys_days{std::chrono::year{2026} / std::chrono::August /
                               std::chrono::day{29}} +
         std::chrono::hours{12};
}

// TypeAndTimezone の Type 1 に TimeZone（12 ビットの 2 の補数）を詰める。
std::uint16_t local_time_with_offset(int minutes) {
  return static_cast<std::uint16_t>(0x1000U | (static_cast<unsigned>(minutes) & 0x0FFFU));
}

// TU-36-58
TEST(DirectoryTreeBuilderTest, RecordsOutOfRangeTimeZonesOnceAndTreatsThemAsUtc) {
  const std::vector<std::byte> entry =
      image::build_file_entry({.tag_location = kBetaIcbLb,
                               .file_type = kFileTypeRegular,
                               .icb_flags = kAdTypeEmbedded,
                               .type_and_timezone = local_time_with_offset(1441),
                               .allocation_descriptors = {}});
  Harness harness(image_with_single_child("plain", entry));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().times.access, generated_time_as_utc());
  EXPECT_EQ(node->attr().times.modify, generated_time_as_utc());
  EXPECT_EQ(node->attr().times.attribute, generated_time_as_utc());
  ASSERT_EQ(failures.total(), 1U);
  const ParseFailure& failure = failures.entries()[0];
  EXPECT_EQ(failure.error, ErrorCode::kInvalidTimestamp);
  EXPECT_EQ(failure.action, FailureAction::kContinued);
  EXPECT_NE(failure.detail.find("access (time zone=1441)"), std::string::npos) << failure.detail;
  EXPECT_NE(failure.detail.find("modification (time zone=1441)"), std::string::npos)
      << failure.detail;
  EXPECT_NE(failure.detail.find("attribute (time zone=1441)"), std::string::npos) << failure.detail;
}

// TU-36-59
TEST(DirectoryTreeBuilderTest, RecordsAnOutOfRangeTimeZoneInTheFileTimesAttribute) {
  const std::vector<std::byte> stamp =
      image::encode_timestamp(2000, 1, 2, 3, 4, 5, local_time_with_offset(-1441));
  const std::vector<std::byte> space =
      xattr_space(kBetaIcbLb, image::encode_file_times_attribute(1, stamp));
  Harness harness(
      image_with_single_child("plain", entry_with_xattr(kBetaIcbLb, kFileTypeRegular, space)));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(node->attr().times.create.has_value());
  const auto expected =
      std::chrono::sys_days{std::chrono::year{2000} / std::chrono::January / std::chrono::day{2}} +
      std::chrono::hours{3} + std::chrono::minutes{4} + std::chrono::seconds{5};
  EXPECT_EQ(*node->attr().times.create, expected);
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kInvalidTimestamp);
  EXPECT_NE(failures.entries()[0].detail.find("creation (time zone=-1441)"), std::string::npos)
      << failures.entries()[0].detail;
}

// TU-36-60
TEST(DirectoryTreeBuilderTest, ConvertsLocalTimesOfAnExtendedFileEntryToUtc) {
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = kBetaIcbLb,
                                        .file_type = kFileTypeRegular,
                                        .icb_flags = kAdTypeEmbedded,
                                        .type_and_timezone = local_time_with_offset(540),
                                        .allocation_descriptors = {}});
  Harness harness(image_with_single_child("plain", entry));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  const auto expected = generated_time_as_utc() - std::chrono::hours{9};
  EXPECT_EQ(node->attr().times.access, expected);
  EXPECT_EQ(node->attr().times.modify, expected);
  EXPECT_EQ(node->attr().times.attribute, expected);
  ASSERT_TRUE(node->attr().times.create.has_value());
  EXPECT_EQ(*node->attr().times.create, expected);
  EXPECT_TRUE(failures.empty());
}

// TU-36-61
TEST(DirectoryTreeBuilderTest, RecordsOutOfRangeTimeZonesOfAnExtendedFileEntryOnce) {
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = kBetaIcbLb,
                                        .file_type = kFileTypeRegular,
                                        .icb_flags = kAdTypeEmbedded,
                                        .type_and_timezone = local_time_with_offset(1441),
                                        .allocation_descriptors = {}});
  Harness harness(image_with_single_child("plain", entry));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  ASSERT_EQ(failures.total(), 1U);
  const std::string& detail = failures.entries()[0].detail;
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kInvalidTimestamp);
  EXPECT_NE(detail.find("access (time zone=1441)"), std::string::npos) << detail;
  EXPECT_NE(detail.find("modification (time zone=1441)"), std::string::npos) << detail;
  EXPECT_NE(detail.find("attribute (time zone=1441)"), std::string::npos) << detail;
  EXPECT_NE(detail.find("creation (time zone=1441)"), std::string::npos) << detail;
}

// TU-36-62
TEST(DirectoryTreeBuilderTest, MarksAnInvalidModificationTimeAndRecordsItOnce) {
  const std::vector<std::byte> entry = image::build_file_entry({.tag_location = kBetaIcbLb,
                                                                .file_type = kFileTypeRegular,
                                                                .icb_flags = kAdTypeEmbedded,
                                                                .modification_month = 13,
                                                                .allocation_descriptors = {}});
  Harness harness(image_with_single_child("plain", entry));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  const Timestamps& times = node->attr().times;
  const FileTime next_january =
      std::chrono::sys_days{std::chrono::year{2027} / std::chrono::January / std::chrono::day{29}} +
      std::chrono::hours{12};
  EXPECT_EQ(times.modify, next_january);
  EXPECT_TRUE(times.modify_invalid);
  EXPECT_FALSE(times.access_invalid);
  EXPECT_FALSE(times.attribute_invalid);
  EXPECT_FALSE(times.create_invalid);
  ASSERT_EQ(failures.total(), 1U);
  const ParseFailure& failure = failures.entries()[0];
  EXPECT_EQ(failure.error, ErrorCode::kInvalidTimestamp);
  EXPECT_EQ(failure.action, FailureAction::kContinued);
  EXPECT_NE(failure.detail.find("modification (year=2026 month=13 day=29"), std::string::npos)
      << failure.detail;
}

// TU-36-63
TEST(DirectoryTreeBuilderTest, RecordsATimeZoneAndInvalidFieldsInOneEntry) {
  const std::vector<std::byte> entry =
      image::build_file_entry({.tag_location = kBetaIcbLb,
                               .file_type = kFileTypeRegular,
                               .icb_flags = kAdTypeEmbedded,
                               .type_and_timezone = local_time_with_offset(1441),
                               .modification_month = 13,
                               .allocation_descriptors = {}});
  Harness harness(image_with_single_child("plain", entry));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  ASSERT_EQ(failures.total(), 1U);
  const std::string& detail = failures.entries()[0].detail;
  EXPECT_NE(detail.find("access (time zone=1441)"), std::string::npos) << detail;
  EXPECT_NE(detail.find("modification (year=2026 month=13"), std::string::npos) << detail;
}

// TU-36-64
TEST(DirectoryTreeBuilderTest, CarriesTheInvalidMarkOfTheAttributeTimeIntoTheCreationTime) {
  const std::vector<std::byte> entry = image::build_file_entry({.tag_location = kBetaIcbLb,
                                                                .file_type = kFileTypeRegular,
                                                                .icb_flags = kAdTypeEmbedded,
                                                                .attribute_month = 13,
                                                                .allocation_descriptors = {}});
  Harness harness(image_with_single_child("plain", entry));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  const Timestamps& times = node->attr().times;
  ASSERT_TRUE(times.create.has_value());
  EXPECT_EQ(*times.create, times.attribute);
  EXPECT_TRUE(times.attribute_invalid);
  EXPECT_TRUE(times.create_invalid);
  EXPECT_FALSE(times.modify_invalid);
}

// TU-36-65
TEST(DirectoryTreeBuilderTest, MarksAnInvalidCreationTimeOfAnExtendedFileEntry) {
  const std::vector<std::byte> entry =
      image::build_extended_file_entry({.tag_location = kBetaIcbLb,
                                        .file_type = kFileTypeRegular,
                                        .icb_flags = kAdTypeEmbedded,
                                        .creation_month = 13,
                                        .allocation_descriptors = {}});
  Harness harness(image_with_single_child("plain", entry));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* node = child_node(*built.value_or_null(), "plain");
  ASSERT_NE(node, nullptr);
  const Timestamps& times = node->attr().times;
  EXPECT_TRUE(times.create_invalid);
  EXPECT_FALSE(times.access_invalid);
  EXPECT_FALSE(times.modify_invalid);
  EXPECT_FALSE(times.attribute_invalid);
}

// Metadata Partition の中に木を置いたイメージ。Metadata File は
// Partition Reference Number 0 の `kMetaDataLb` から `kMetaBlocks` ブロックを占め、
// ECC ブロック 4 つ（チャンク 4 つ）に当たる。
constexpr PartitionRef kMetaPartitionRef = 1;
constexpr std::uint32_t kMetaFileIcbLb = 2;
constexpr std::uint32_t kMetaDataLb = 56;  // 物理 LBA 64。ECC ブロック境界に揃える
constexpr std::uint32_t kMetaBlocks = 128;
constexpr std::uint64_t kMetaImageBlocks = 256;
constexpr std::uint32_t kManyFiles = 40;
constexpr std::uint64_t kMetaChunkBytes = std::uint64_t{64} * 1024;

// Metadata Partition の論理ブロック番号 `metadata_lb` に置く。
void place_in_metadata(std::vector<std::byte>& image, std::uint32_t metadata_lb,
                       std::span<const std::byte> bytes) {
  place(image, kMetaDataLb + metadata_lb, bytes);
}

std::vector<std::byte> metadata_tree_image() {
  std::vector<std::byte> image = blank_image(kMetaImageBlocks);
  constexpr std::uint32_t kMetaLength = kMetaBlocks * kLogicalBlockSize;
  place(image, kMetaFileIcbLb,
        image::build_file_entry(
            {.tag_location = kMetaFileIcbLb,
             .file_type = kFileTypeRegular,
             .icb_flags = kAdTypeShort,
             .information_length = kMetaLength,
             .allocation_descriptors = image::encode_short_ad(kMetaLength, 0, kMetaDataLb)}));

  constexpr std::uint32_t kFsdLb = 0;
  constexpr std::uint32_t kRootLb = 1;
  constexpr std::uint32_t kContentLb = 2;
  std::vector<std::byte> content;
  append(content, image::build_file_identifier(
                      {.tag_location = kContentLb,
                       .file_characteristics = FileIdentifierDescriptor::kCharacteristicParent,
                       .icb_block = kRootLb,
                       .icb_partition = kMetaPartitionRef,
                       .name = {}}));
  for (std::uint32_t i = 0; i < kManyFiles; ++i) {
    // File Entry を Metadata File 全体に散らし、上限より後ろのチャンクにも置く。
    const std::uint32_t file_lb = 3 + (i * 3);
    const std::string name = "f" + std::to_string(i);
    append(content, image::build_file_identifier({.tag_location = kContentLb,
                                                  .file_characteristics = 0,
                                                  .icb_block = file_lb,
                                                  .icb_partition = kMetaPartitionRef,
                                                  .name = name,
                                                  .length_of_implementation_use = 0,
                                                  .corrupt_checksum = false}));
    place_in_metadata(image, file_lb,
                      image::build_file_entry({.tag_location = file_lb,
                                               .file_type = kFileTypeRegular,
                                               .icb_flags = kAdTypeEmbedded,
                                               .information_length = 0,
                                               .allocation_descriptors = {}}));
  }
  place_in_metadata(image, kContentLb, content);
  place_in_metadata(
      image, kRootLb,
      image::build_file_entry({.tag_location = kRootLb,
                               .file_type = kFileTypeDirectory,
                               .icb_flags = kAdTypeShort,
                               .information_length = content.size(),
                               .allocation_descriptors = image::encode_short_ad(
                                   static_cast<std::uint32_t>(content.size()), 0, kContentLb)}));
  place_in_metadata(image, kFsdLb,
                    image::build_file_set_descriptor({.tag_location = kFsdLb,
                                                      .root_icb_block = kRootLb,
                                                      .root_icb_partition = kMetaPartitionRef,
                                                      .logical_volume_identifier = "TESTVOL",
                                                      .file_set_identifier = "TESTSET"}));
  return image;
}

std::vector<PartitionEntry> metadata_partitions() {
  const MetadataPartitionMapPayload payload{.metadata_file_icb = lba_of(kMetaFileIcbLb),
                                            .metadata_mirror_file_icb = lba_of(kMetaFileIcbLb),
                                            .metadata_bitmap_file_icb = std::nullopt,
                                            .allocation_unit_size = 1,
                                            .alignment_unit_size = 1,
                                            .duplicate_metadata_flag = false,
                                            .read_only_partition = std::nullopt};
  return std::vector<PartitionEntry>{
      PartitionEntry{.reference_number = kPartitionRef,
                     .kind = PartitionMapKind::kPhysical,
                     .starting_location = kPartitionStart,
                     .length_blocks = kMetaImageBlocks - kPartitionStart,
                     .free_blocks = 0,
                     .metadata_payload = std::nullopt},
      PartitionEntry{.reference_number = kMetaPartitionRef,
                     .kind = PartitionMapKind::kMetadata,
                     .starting_location = 0,
                     .length_blocks = kMetaBlocks,
                     .free_blocks = 0,
                     .metadata_payload = payload}};
}

struct MetadataHarness {
  explicit MetadataHarness(std::uint64_t cache_limit,
                           std::vector<std::byte> image = metadata_tree_image(),
                           std::vector<PartitionEntry> entries = metadata_partitions())
      : device(std::move(image), ImageOpticalDevice::Config{}),
        lock(device, statistics, logger),
        range(MediaInfo{.type = MediaType::kBdRe,
                        .status = DiscStatus::kFinalized,
                        .total_blocks = kMetaImageBlocks}),
        block_reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep),
        partitions(std::move(entries)),
        failures(16) {
    {
      DeviceSession session = lock.begin_session("metadata-tree-test");
      static_cast<void>(range.refresh(session));
    }
    const ChunkSize chunk = ChunkSize::from_bytes(kMetaChunkBytes);
    const Result<TransferUnit> transfer = TransferUnit::create(chunk, 128);
    prefetcher.emplace(lock, range, block_reader, statistics, chunk, *transfer.value_or_null());
    prefetcher->set_cache_limit(cache_limit);
    adr.emplace(*prefetcher, partitions, logger);
    resolved = partitions.resolve_metadata(*prefetcher, *adr, failures, logger);
    builder.emplace(*prefetcher, partitions, *adr, logger);
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RecordedRangeMap range;
  RetryingBlockReader block_reader;
  PartitionMapper partitions;
  ParseFailureLog failures;
  Result<void> resolved = Error{};
  std::optional<MetadataPrefetcher> prefetcher;
  std::optional<AllocationDescriptorReader> adr;
  std::optional<DirectoryTreeBuilder> builder;
};

// `build()` が発行した READ の回数を返し、木の直下の数を `children` に書く。
std::uint64_t build_counting(MetadataHarness& harness, std::size_t& children) {
  const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);
  const MetadataTree* tree = built.value_or_null();
  children = (tree == nullptr) ? 0 : tree->root()->children().size();
  return harness.statistics.snapshot().commands_issued - baseline;
}

// TU-36-66
TEST(DirectoryTreeBuilderTest, ReadsTheMetadataFileInBulkRatherThanPerFileEntry) {
  MetadataHarness harness(std::uint64_t{8} * kMetaChunkBytes);
  ASSERT_TRUE(harness.resolved.has_value());

  std::size_t children = 0;
  const std::uint64_t commands = build_counting(harness, children);

  EXPECT_EQ(children, kManyFiles);
  EXPECT_TRUE(harness.failures.empty());
  EXPECT_LE(commands, std::uint64_t{kMetaBlocks / kLogicalBlocksPerEccBlock});
}

// TU-36-67
TEST(DirectoryTreeBuilderTest, ReadsFewerTimesThanFileEntriesWhenTheLimitIsBelowTheMetadataFile) {
  MetadataHarness harness(std::uint64_t{2} * kMetaChunkBytes);
  ASSERT_TRUE(harness.resolved.has_value());

  std::size_t children = 0;
  const std::uint64_t commands = build_counting(harness, children);

  EXPECT_EQ(children, kManyFiles);
  EXPECT_TRUE(harness.failures.empty());
  EXPECT_LT(commands, std::uint64_t{kManyFiles});
}

// TU-36-79
TEST(DirectoryTreeBuilderTest, KeepsAFileWithoutContentWhenItsShortAdIsInTheMetadataPartition) {
  // f0 (Metadata Partition 内ブロック 3) の File Entry を、中身を short_ad で書くものに置き換える。
  constexpr std::uint32_t kFileLb = 3;
  constexpr std::uint64_t kFileLength = kLogicalBlockSize;
  std::vector<std::byte> image = metadata_tree_image();
  const std::vector<std::byte> allocation =
      image::encode_short_ad(static_cast<std::uint32_t>(kFileLength), 0, kMetaBlocks - 1);
  place_in_metadata(image, kFileLb,
                    image::build_file_entry({.tag_location = kFileLb,
                                             .file_type = kFileTypeRegular,
                                             .icb_flags = kAdTypeShort,
                                             .information_length = kFileLength,
                                             .allocation_descriptors = allocation}));
  MetadataHarness harness(std::uint64_t{8} * kMetaChunkBytes, std::move(image));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, kFileLength);
  EXPECT_EQ(node->covered_length(), 0U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  EXPECT_TRUE(extents->empty());
  EXPECT_TRUE(has_truncation(harness.failures, ErrorCode::kCorruptExtentList));
}

// TU-36-80
TEST(DirectoryTreeBuilderTest, KeepsASymlinkWithoutTargetWhenItsShortAdIsInTheMetadataPartition) {
  // f0 (Metadata Partition 内ブロック 3) の File Entry を、リンク先を short_ad で書く
  // シンボリックリンクに置き換える。
  constexpr std::uint32_t kFileLb = 3;
  constexpr std::uint64_t kLinkLength = 8;
  std::vector<std::byte> image = metadata_tree_image();
  const std::vector<std::byte> allocation =
      image::encode_short_ad(static_cast<std::uint32_t>(kLinkLength), 0, kMetaBlocks - 1);
  place_in_metadata(image, kFileLb,
                    image::build_file_entry({.tag_location = kFileLb,
                                             .file_type = kFileTypeSymlink,
                                             .icb_flags = kAdTypeShort,
                                             .information_length = kLinkLength,
                                             .allocation_descriptors = allocation}));
  MetadataHarness harness(std::uint64_t{8} * kMetaChunkBytes, std::move(image));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, kLinkLength);
  EXPECT_EQ(node->covered_length(), 0U);
  const auto* target = std::get_if<EmbeddedData>(&node->content());
  ASSERT_NE(target, nullptr);
  EXPECT_TRUE(target->empty());
  EXPECT_TRUE(has_truncation(harness.failures, ErrorCode::kCorruptExtentList));
}

std::vector<std::byte> metadata_image_with_f0(std::uint16_t icb_flags, std::uint64_t length,
                                              const std::vector<std::byte>& allocation) {
  constexpr std::uint32_t kFileLb = 3;
  std::vector<std::byte> image = metadata_tree_image();
  place_in_metadata(image, kFileLb,
                    image::build_file_entry({.tag_location = kFileLb,
                                             .file_type = kFileTypeRegular,
                                             .icb_flags = icb_flags,
                                             .information_length = length,
                                             .allocation_descriptors = allocation}));
  return image;
}

// TU-36-81
TEST(DirectoryTreeBuilderTest,
     KeepsAFileWithoutContentWhenItsLongAdPointsIntoTheMetadataPartition) {
  constexpr std::uint64_t kFileLength = kLogicalBlockSize;
  MetadataHarness harness(
      std::uint64_t{8} * kMetaChunkBytes,
      metadata_image_with_f0(kAdTypeLong, kFileLength,
                             image::encode_long_ad(static_cast<std::uint32_t>(kFileLength), 0,
                                                   kMetaBlocks - 1, kMetaPartitionRef)));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, kFileLength);
  EXPECT_EQ(node->covered_length(), 0U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  EXPECT_TRUE(extents->empty());
  EXPECT_TRUE(has_truncation(harness.failures, ErrorCode::kCorruptExtentList));
}

// TU-36-82
TEST(DirectoryTreeBuilderTest,
     KeepsAFileWithoutContentWhenItsUnrecordedLongAdPointsIntoTheMetadataPartition) {
  constexpr std::uint64_t kFileLength = kLogicalBlockSize;
  MetadataHarness harness(
      std::uint64_t{8} * kMetaChunkBytes,
      metadata_image_with_f0(kAdTypeLong, kFileLength,
                             image::encode_long_ad(static_cast<std::uint32_t>(kFileLength), 1,
                                                   kMetaBlocks - 1, kMetaPartitionRef)));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, kFileLength);
  EXPECT_EQ(node->covered_length(), 0U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  EXPECT_TRUE(extents->empty());
  EXPECT_TRUE(has_truncation(harness.failures, ErrorCode::kCorruptExtentList));
}

// TU-36-83
TEST(DirectoryTreeBuilderTest,
     KeepsAFileWithoutContentWhenItsUnallocatedLongAdPointsIntoTheMetadataPartition) {
  constexpr std::uint64_t kFileLength = kLogicalBlockSize;
  MetadataHarness harness(
      std::uint64_t{8} * kMetaChunkBytes,
      metadata_image_with_f0(kAdTypeLong, kFileLength,
                             image::encode_long_ad(static_cast<std::uint32_t>(kFileLength), 2,
                                                   kMetaBlocks - 1, kMetaPartitionRef)));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, kFileLength);
  EXPECT_EQ(node->covered_length(), 0U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  EXPECT_TRUE(extents->empty());
  EXPECT_TRUE(has_truncation(harness.failures, ErrorCode::kCorruptExtentList));
}

// TU-36-84
TEST(DirectoryTreeBuilderTest, RecordsAnEmptyFileWhoseIcbFlagsSelectShortAdInTheMetadataPartition) {
  MetadataHarness harness(std::uint64_t{8} * kMetaChunkBytes,
                          metadata_image_with_f0(kAdTypeShort, 0, {}));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, 0U);
  EXPECT_EQ(node->covered_length(), 0U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  EXPECT_TRUE(extents->empty());
  EXPECT_TRUE(has_truncation(harness.failures, ErrorCode::kCorruptExtentList));
}

// TU-36-85
TEST(DirectoryTreeBuilderTest,
     ReadsAFileWhoseLongAdPointsToThePartitionReferencedByTheMetadataPartition) {
  constexpr std::uint64_t kFileLength = kLogicalBlockSize;
  constexpr std::uint32_t kDataLb = kMetaDataLb + kMetaBlocks;  // Metadata File の後ろ
  MetadataHarness harness(
      std::uint64_t{8} * kMetaChunkBytes,
      metadata_image_with_f0(kAdTypeLong, kFileLength,
                             image::encode_long_ad(static_cast<std::uint32_t>(kFileLength), 0,
                                                   kDataLb, kPartitionRef)));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->covered_length(), kFileLength);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  EXPECT_EQ(extents->size(), 1U);
  EXPECT_TRUE(harness.failures.empty());
}

constexpr PartitionRef kAnotherPartitionRef = 2;
std::vector<PartitionEntry> partitions_with_another_physical(
    std::optional<PartitionRef> read_only_partition) {
  std::vector<PartitionEntry> entries = metadata_partitions();
  entries[1].metadata_payload->read_only_partition = read_only_partition;
  entries.push_back(PartitionEntry{.reference_number = kAnotherPartitionRef,
                                   .kind = PartitionMapKind::kPhysical,
                                   .starting_location = kPartitionStart + kMetaDataLb + kMetaBlocks,
                                   .length_blocks = 8,
                                   .free_blocks = 0,
                                   .metadata_payload = std::nullopt});
  return entries;
}

std::vector<std::byte> metadata_image_with_f0_in_another_partition(std::uint64_t length) {
  return metadata_image_with_f0(
      kAdTypeLong, length,
      image::encode_long_ad(static_cast<std::uint32_t>(length), 0, 0, kAnotherPartitionRef));
}

// TU-36-86
TEST(DirectoryTreeBuilderTest, ReadsAFileWhoseLongAdPointsToTheReadOnlyPartition) {
  constexpr std::uint64_t kFileLength = kLogicalBlockSize;
  MetadataHarness harness(std::uint64_t{8} * kMetaChunkBytes,
                          metadata_image_with_f0_in_another_partition(kFileLength),
                          partitions_with_another_physical(kAnotherPartitionRef));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->covered_length(), kFileLength);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  EXPECT_EQ(extents->size(), 1U);
  EXPECT_TRUE(harness.failures.empty());
}

// TU-36-87
TEST(DirectoryTreeBuilderTest,
     KeepsAFileWithoutContentWhenItsLongAdPointsToAnotherPartitionWithoutTheException) {
  constexpr std::uint64_t kFileLength = kLogicalBlockSize;
  MetadataHarness harness(std::uint64_t{8} * kMetaChunkBytes,
                          metadata_image_with_f0_in_another_partition(kFileLength),
                          partitions_with_another_physical(std::nullopt));
  ASSERT_TRUE(harness.resolved.has_value());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(0, kMetaPartitionRef), harness.failures);

  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "f0");
  ASSERT_NE(entry, nullptr);
  const Node* node = tree->node(entry->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().size, kFileLength);
  EXPECT_EQ(node->covered_length(), 0U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  EXPECT_TRUE(extents->empty());
  EXPECT_TRUE(has_truncation(harness.failures, ErrorCode::kCorruptExtentList));
}

// ルートから `levels` 段のディレクトリを作り、各段（ルートを含む）が次の段を
// `a`・`b` の 2 つの名前で指す。最後の段は空である。
std::vector<std::byte> shared_directory_image(std::uint32_t levels, std::uint64_t& total_blocks) {
  constexpr std::uint64_t kChunkBlocks = 32;
  const std::uint32_t last_lb = kRootIcbLb + levels;
  total_blocks = ((kPartitionStart + last_lb) / kChunkBlocks + 1) * kChunkBlocks;
  std::vector<std::byte> image = blank_image(total_blocks);
  place(image, kFileSetLb,
        image::build_file_set_descriptor({.tag_location = kFileSetLb,
                                          .root_icb_block = kRootIcbLb,
                                          .root_icb_partition = kPartitionRef,
                                          .logical_volume_identifier = {},
                                          .file_set_identifier = {}}));
  for (std::uint32_t lb = kRootIcbLb; lb < last_lb; ++lb) {
    std::vector<std::byte> content;
    append(content, named_fid(lb, "a", lb + 1, FileIdentifierDescriptor::kCharacteristicDirectory));
    append(content, named_fid(lb, "b", lb + 1, FileIdentifierDescriptor::kCharacteristicDirectory));
    place(image, lb, embedded_directory_entry(lb, content));
  }
  place(image, last_lb, embedded_directory_entry(last_lb, {}));
  return image;
}

// TU-36-68
TEST(DirectoryTreeBuilderTest, ExcludesTheSecondNameOfASharedDirectory) {
  std::uint64_t total_blocks = 0;
  std::vector<std::byte> image = shared_directory_image(1, total_blocks);
  Harness harness(std::move(image), total_blocks);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_EQ(root->children().size(), 1U);
  EXPECT_EQ(root->children()[0].name, "a");
  ASSERT_EQ(failures.total(), 1U);
  const ParseFailure& failure = failures.entries()[0];
  EXPECT_EQ(failure.error, ErrorCode::kIcbCycleDetected);
  EXPECT_EQ(failure.action, FailureAction::kExcluded);
  EXPECT_EQ(failure.path, std::optional<std::string>{"/b"});
}

// TU-36-69
TEST(DirectoryTreeBuilderTest, KeepsOneNameAtEveryLevelOfSharedDirectories) {
  constexpr std::uint32_t kLevels = 40;
  std::uint64_t total_blocks = 0;
  std::vector<std::byte> image = shared_directory_image(kLevels, total_blocks);
  Harness harness(std::move(image), total_blocks);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(64);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  const Node* node = tree->root();
  for (std::uint32_t level = 0; level < kLevels; ++level) {
    ASSERT_EQ(node->children().size(), 1U) << "level=" << level;
    node = tree->node(node->children()[0].ino);
    ASSERT_NE(node, nullptr);
  }
  EXPECT_TRUE(node->children().empty());
  EXPECT_EQ(failures.total(), kLevels);
}

std::vector<std::byte> image_with_root_icb(std::uint32_t root_icb_block, PartitionRef partition) {
  std::vector<std::byte> image = standard_image();
  place(image, kFileSetLb,
        image::build_file_set_descriptor({.tag_location = kFileSetLb,
                                          .root_icb_block = root_icb_block,
                                          .root_icb_partition = partition,
                                          .logical_volume_identifier = "TESTVOL",
                                          .file_set_identifier = "TESTSET"}));
  return image;
}

// TU-36-70
TEST(DirectoryTreeBuilderTest, ReadsTheTreeStart) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);

  const Result<FileSetInfo> start =
      harness.builder->read_tree_start(layout_with_file_set(kFileSetLb));

  const FileSetInfo* file_set = start.value_or_null();
  ASSERT_NE(file_set, nullptr);
  EXPECT_EQ(file_set->root_directory_icb, lba_of(kRootIcbLb));
}

// TU-36-71
TEST(DirectoryTreeBuilderTest, FailsTheTreeStartWhenTheRootEntryIsCorrupt) {
  std::vector<std::byte> image = standard_image();
  // Tag Checksum はタグの 4 バイト目にある。
  const std::size_t checksum =
      (static_cast<std::size_t>(physical_of(kRootIcbLb)) * kLogicalBlockSize) + 4;
  image[checksum] = image[checksum] ^ std::byte{0xFF};
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);

  const Result<FileSetInfo> start =
      harness.builder->read_tree_start(layout_with_file_set(kFileSetLb));

  const Error* error = start.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagChecksum);
}

// TU-36-72
TEST(DirectoryTreeBuilderTest, FailsTheTreeStartWhenTheRootIsNotAFileEntry) {
  Harness harness(image_with_root_icb(kFileSetLb, kPartitionRef));
  ASSERT_TRUE(harness.refreshed);

  const Result<FileSetInfo> start =
      harness.builder->read_tree_start(layout_with_file_set(kFileSetLb));

  const Error* error = start.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnknownDescriptor);
}

// TU-36-73
TEST(DirectoryTreeBuilderTest, FailsTheTreeStartWhenTheRootCannotBeMapped) {
  constexpr PartitionRef kMissingPartition = 5;
  Harness harness(image_with_root_icb(kRootIcbLb, kMissingPartition));
  ASSERT_TRUE(harness.refreshed);

  const Result<FileSetInfo> start =
      harness.builder->read_tree_start(layout_with_file_set(kFileSetLb));

  EXPECT_NE(start.error_if_failed(), nullptr);
}

// TU-36-74
TEST(DirectoryTreeBuilderTest, FailsTheTreeStartWithoutAFileSetDescriptor) {
  std::vector<std::byte> image = standard_image();
  place(image, kFileSetLb, std::vector<std::byte>(kLogicalBlockSize, std::byte{0}));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);

  const Result<FileSetInfo> start =
      harness.builder->read_tree_start(layout_with_file_set(kFileSetLb));

  EXPECT_NE(start.error_if_failed(), nullptr);
}

// TU-36-75
TEST(DirectoryTreeBuilderTest, MapsRealTimeFilesToRegularFiles) {
  constexpr std::uint8_t kFileTypeRealTime = 249;
  std::vector<std::byte> image = standard_image();
  place(image, kBetaIcbLb,
        image::build_file_entry({.tag_location = kBetaIcbLb,
                                 .file_type = kFileTypeRealTime,
                                 .icb_flags = kAdTypeShort,
                                 .information_length = kBetaLength,
                                 .allocation_descriptors = image::encode_short_ad(
                                     static_cast<std::uint32_t>(kBetaLength), 0, kBetaDataLb)}));

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  ASSERT_TRUE(built);
  const MetadataTree* tree = built.value_or_null();
  const DirEntry* beta = find_child(*tree->root(), "beta");
  ASSERT_NE(beta, nullptr);
  EXPECT_EQ(beta->kind, FileKind::kRegular);
  const Node* node = tree->node(beta->ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().mode & S_IFMT, S_IFREG);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 1U);
  EXPECT_EQ((*extents)[0].location.logical_block_number, kBetaDataLb);
  EXPECT_EQ((*extents)[0].length, kBetaLength);
}

std::vector<std::byte> image_with_unsupported_root() {
  constexpr std::uint8_t kFileTypeUnallocatedSpace = 1;
  std::vector<std::byte> image = standard_image();
  place(image, kRootIcbLb,
        image::build_file_entry({.tag_location = kRootIcbLb,
                                 .file_type = kFileTypeUnallocatedSpace,
                                 .icb_flags = kAdTypeEmbedded,
                                 .information_length = 0,
                                 .allocation_descriptors = {}}));
  return image;
}

// TU-36-76
TEST(DirectoryTreeBuilderTest, FailsTheBuildWhenTheRootHasAnUnsupportedFileType) {
  Harness harness(image_with_unsupported_root());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  EXPECT_NE(built.error_if_failed(), nullptr);
  ASSERT_EQ(failures.entries().size(), 1U);
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kUnsupportedFileType);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kExcluded);
}

// TU-36-77
TEST(DirectoryTreeBuilderTest, FailsTheTreeStartWhenTheRootHasAnUnsupportedFileType) {
  Harness harness(image_with_unsupported_root());
  ASSERT_TRUE(harness.refreshed);

  const Result<FileSetInfo> start =
      harness.builder->read_tree_start(layout_with_file_set(kFileSetLb));

  const Error* error = start.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFileType);
}

// TU-36-78
TEST(DirectoryTreeBuilderTest, AssignsTheSameInosWhenTheSameImageIsBuiltTwice) {
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> first =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  const Result<MetadataTree> second =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  const MetadataTree* first_tree = first.value_or_null();
  const MetadataTree* second_tree = second.value_or_null();
  ASSERT_NE(first_tree, nullptr);
  ASSERT_NE(second_tree, nullptr);

  const DirEntry* first_beta = find_child(*first_tree->root(), "beta");
  const DirEntry* second_beta = find_child(*second_tree->root(), "beta");
  const DirEntry* first_alpha = find_child(*first_tree->root(), "alpha");
  const DirEntry* second_alpha = find_child(*second_tree->root(), "alpha");
  const DirEntry* first_gamma = find_in_directory(*first_tree, "alpha", "gamma");
  const DirEntry* second_gamma = find_in_directory(*second_tree, "alpha", "gamma");
  ASSERT_NE(first_beta, nullptr);
  ASSERT_NE(second_beta, nullptr);
  ASSERT_NE(first_alpha, nullptr);
  ASSERT_NE(second_alpha, nullptr);
  ASSERT_NE(first_gamma, nullptr);
  ASSERT_NE(second_gamma, nullptr);
  EXPECT_EQ(first_beta->ino, second_beta->ino);
  EXPECT_EQ(first_alpha->ino, second_alpha->ino);
  EXPECT_EQ(first_gamma->ino, second_gamma->ino);
}

// TU-36-88
TEST(DirectoryTreeBuilderTest, ReadsAnEmptyDirectoryWrittenByDescriptorWriter) {
  // Given
  const DescriptorTag fid_tag{.identifier = 0,
                              .descriptor_version = 3,
                              .serial_number = 1,
                              .descriptor_crc = 0,
                              .descriptor_crc_length = 0,
                              .tag_location = kRootIcbLb};
  FileIdentifierDescriptor parent{fid_tag};
  parent.file_version_number = 1;
  parent.file_characteristics = FileIdentifierDescriptor::kCharacteristicParent |
                                FileIdentifierDescriptor::kCharacteristicDirectory;
  parent.icb = lba_of(kRootIcbLb);
  const Result<std::vector<std::byte>> parent_bytes = DescriptorWriter::write(parent);
  const std::vector<std::byte>* content = parent_bytes.value_or_null();
  ASSERT_NE(content, nullptr);

  ExtendedFileEntry root{fid_tag};
  root.icb_tag.strategy_type = 4;
  root.icb_tag.maximum_number_of_entries = 1;
  root.icb_tag.file_type = kFileTypeDirectory;
  root.icb_tag.flags = kAdTypeEmbedded;
  root.file_link_count = 1;
  root.information_length = content->size();
  root.object_size = content->size();
  root.unique_id = 0;
  root.allocation_descriptors_or_embedded_data = *content;
  const Timestamp recorded{.type_and_timezone = 0x1000,
                           .year = 2026,
                           .month = 11,
                           .day = 7,
                           .hour = 12,
                           .minute = 34,
                           .second = 56,
                           .centiseconds = 0,
                           .hundreds_of_microseconds = 0,
                           .microseconds = 0};
  root.access_time = recorded;
  root.modification_time = recorded;
  root.creation_time = recorded;
  root.attribute_time = recorded;
  const Result<std::vector<std::byte>> root_bytes = DescriptorWriter::write(root);
  ASSERT_NE(root_bytes.value_or_null(), nullptr);

  DescriptorTag file_set_tag = fid_tag;
  file_set_tag.tag_location = kFileSetLb;
  FileSetDescriptor file_set{file_set_tag};
  file_set.root_directory_icb = lba_of(kRootIcbLb);
  const Result<std::vector<std::byte>> file_set_bytes = DescriptorWriter::write(file_set);
  ASSERT_NE(file_set_bytes.value_or_null(), nullptr);

  std::vector<std::byte> image = blank_image();
  place(image, kFileSetLb, *file_set_bytes.value_or_null());
  place(image, kRootIcbLb, *root_bytes.value_or_null());
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  EXPECT_TRUE(tree->root()->children().empty());
  EXPECT_TRUE(failures.entries().empty());
}

// TU-36-89
TEST(DirectoryTreeBuilderTest, ReadsTheDomainIdentifierOfTheFileSet) {
  // Given
  constexpr std::uint8_t kSoftWriteProtect = 0x02;
  std::vector<std::byte> image = standard_image();
  place(image, kFileSetLb,
        image::build_file_set_descriptor({.tag_location = kFileSetLb,
                                          .root_icb_block = kRootIcbLb,
                                          .root_icb_partition = kPartitionRef,
                                          .logical_volume_identifier = "TESTVOL",
                                          .file_set_identifier = "TESTSET",
                                          .domain_flags = kSoftWriteProtect}));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);

  // When
  const Result<FileSetInfo> result =
      harness.builder->read_file_set(layout_with_file_set(kFileSetLb));

  // Then
  const FileSetInfo* file_set = result.value_or_null();
  ASSERT_NE(file_set, nullptr);
  EXPECT_EQ(file_set->domain_id.identifier_string(), "*OSTA UDF Compliant");
  EXPECT_EQ(file_set->domain_id.suffix[2], kSoftWriteProtect);
}

struct UniqueIdFile {
  std::string_view name;
  std::uint32_t icb_lb = 0;
  std::optional<std::uint64_t> unique_id{};
  std::uint32_t fid_unique_id = 0;
};

// ルートの File Entry に FID を埋め込み、`files` の File Entry を置いたイメージ。
std::vector<std::byte> unique_id_image(std::span<const UniqueIdFile> files,
                                       std::optional<std::uint64_t> root_unique_id = std::nullopt) {
  std::vector<std::byte> image = blank_image();
  std::vector<std::byte> root_content;
  append(root_content, parent_fid(kRootIcbLb, kRootIcbLb));
  for (const UniqueIdFile& file : files) {
    append(root_content, image::build_file_identifier({.tag_location = kRootIcbLb,
                                                       .icb_block = file.icb_lb,
                                                       .icb_partition = kPartitionRef,
                                                       .name = file.name,
                                                       .icb_unique_id = file.fid_unique_id}));
    place(image, file.icb_lb,
          image::build_file_entry({.tag_location = file.icb_lb,
                                   .file_type = kFileTypeRegular,
                                   .icb_flags = kAdTypeEmbedded,
                                   .allocation_descriptors = {},
                                   .unique_id = file.unique_id}));
  }
  place(image, kRootIcbLb,
        image::build_file_entry({.tag_location = kRootIcbLb,
                                 .file_type = kFileTypeDirectory,
                                 .icb_flags = kAdTypeEmbedded,
                                 .information_length = root_content.size(),
                                 .allocation_descriptors = root_content,
                                 .unique_id = root_unique_id}));
  place(image, kFileSetLb,
        image::build_file_set_descriptor({.tag_location = kFileSetLb,
                                          .root_icb_block = kRootIcbLb,
                                          .root_icb_partition = kPartitionRef,
                                          .logical_volume_identifier = "TESTVOL",
                                          .file_set_identifier = "TESTSET"}));
  return image;
}

VolumeLayout layout_with_next_unique_id(std::uint64_t next_unique_id) {
  VolumeLayout layout = layout_with_file_set(kFileSetLb);
  LvidState integrity;
  integrity.next_unique_id = next_unique_id;
  layout.integrity = integrity;
  return layout;
}

std::uint64_t count_failures(const ParseFailureLog& failures, ErrorCode code) {
  std::uint64_t count = 0;
  for (const ParseFailure& failure : failures.entries()) {
    if (failure.error == code && failure.action == FailureAction::kContinued) {
      ++count;
    }
  }
  return count;
}

// TU-82-01
TEST(DirectoryTreeBuilderTest, NumbersAFileByItsUniqueIdPlusTwo) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "a");
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->ino, 18U);
}

// TU-82-02
TEST(DirectoryTreeBuilderTest, NumbersTheRootWithoutLookingAtItsUniqueId) {
  // Given
  Harness harness(unique_id_image({}, 99));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  EXPECT_EQ(tree->root()->attr().ino, kRootIno);
  EXPECT_EQ(failures.total(), 0U);
}

// TU-82-03
TEST(DirectoryTreeBuilderTest, KeepsBothFilesWhenTheirUniqueIdsCollide) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16},
                         UniqueIdFile{.name = "b", .icb_lb = 6, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* first = find_child(*tree->root(), "a");
  const DirEntry* second = find_child(*tree->root(), "b");
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_NE(first->ino, second->ino);
  EXPECT_EQ(count_failures(failures, ErrorCode::kInvalidUniqueId), 1U);
  EXPECT_EQ(failures.total(), 1U);
}

// TU-82-04
TEST(DirectoryTreeBuilderTest, KeepsAFileWhoseUniqueIdIsZero) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 0}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "a");
  ASSERT_NE(entry, nullptr);
  EXPECT_NE(entry->ino & kSubstituteBit, 0U);
  EXPECT_EQ(count_failures(failures, ErrorCode::kInvalidUniqueId), 1U);
}

// TU-82-05
TEST(DirectoryTreeBuilderTest, KeepsAFileWhoseUniqueIdIsOutOfRange) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = kSubstituteBit}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "a");
  ASSERT_NE(entry, nullptr);
  EXPECT_NE(entry->ino & kSubstituteBit, 0U);
  EXPECT_EQ(count_failures(failures, ErrorCode::kInvalidUniqueId), 1U);
}

// TU-82-06
TEST(DirectoryTreeBuilderTest, NumbersIrregularFilesTheSameOnEveryBuild) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16},
                         UniqueIdFile{.name = "b", .icb_lb = 6, .unique_id = 16},
                         UniqueIdFile{.name = "c", .icb_lb = 7, .unique_id = 0}};
  Harness harness(unique_id_image(files));
  ParseFailureLog first_failures(16);
  ParseFailureLog second_failures(16);

  // When
  const Result<MetadataTree> first =
      harness.builder->build(layout_with_file_set(kFileSetLb), first_failures);
  const Result<MetadataTree> second =
      harness.builder->build(layout_with_file_set(kFileSetLb), second_failures);

  // Then
  const MetadataTree* first_tree = first.value_or_null();
  const MetadataTree* second_tree = second.value_or_null();
  ASSERT_NE(first_tree, nullptr);
  ASSERT_NE(second_tree, nullptr);
  for (const std::string_view name : {"a", "b", "c"}) {
    const DirEntry* before = find_child(*first_tree->root(), name);
    const DirEntry* after = find_child(*second_tree->root(), name);
    ASSERT_NE(before, nullptr);
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(before->ino, after->ino);
  }
}

VolumeLayout layout_left_open_by(std::string_view implementation) {
  VolumeLayout layout = layout_with_next_unique_id(16);
  std::ranges::copy(implementation, layout.integrity->implementation_id.identifier.begin());
  return layout;
}

// TU-82-23
TEST(DirectoryTreeBuilderTest, IgnoresAStaleNextUniqueIdLeftOpenByRurifs) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_left_open_by("*rurifs"), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_EQ(failures.total(), 0U);
}

// TU-82-24
TEST(DirectoryTreeBuilderTest, RecordsAStaleNextUniqueIdLeftOpenByAnotherImplementation) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_left_open_by("*other"), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_EQ(count_failures(failures, ErrorCode::kInvalidUniqueId), 1U);
}

// TU-82-07
TEST(DirectoryTreeBuilderTest, RecordsANextUniqueIdThatIsAlreadyInUse) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_next_unique_id(16), failures);

  // Then
  ASSERT_TRUE(built);
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].descriptor, "LogicalVolumeIntegrityDescriptor");
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kInvalidUniqueId);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kContinued);
}

// TU-82-08
TEST(DirectoryTreeBuilderTest, AcceptsANextUniqueIdAboveEveryUniqueId) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_next_unique_id(17), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_EQ(failures.total(), 0U);
}

// TU-82-09
TEST(DirectoryTreeBuilderTest, SkipsTheNextUniqueIdCheckWithoutAnIntegrityDescriptor) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_EQ(failures.total(), 0U);
}

// TU-82-10
TEST(DirectoryTreeBuilderTest, KeepsTheUdfUniqueIdOfAFileIdentifier) {
  // Given
  const std::array files{
      UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16, .fid_unique_id = 0x12345678}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  const DirEntry* entry = find_child(*tree->root(), "a");
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->unique_id, 0x12345678U);
}

// TU-82-11
TEST(DirectoryTreeBuilderTest, KeepsTheIcbLocationOfEachNode) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  const MetadataTree* tree = built.value_or_null();
  ASSERT_NE(tree, nullptr);
  EXPECT_EQ(tree->root()->icb(), lba_of(kRootIcbLb));
  const Node* node = tree->node(18);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->icb(), lba_of(5));
}

// TU-82-12
TEST(DirectoryTreeBuilderTest, DoesNotTreatAHardLinkAsADuplicateUniqueId) {
  // Given
  const std::array files{UniqueIdFile{.name = "a", .icb_lb = 5, .unique_id = 16},
                         UniqueIdFile{.name = "b", .icb_lb = 5, .unique_id = 16}};
  Harness harness(unique_id_image(files));
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_EQ(failures.total(), 0U);
}

constexpr std::uint32_t kStreamIcbLb = 11;
constexpr std::uint32_t kStreamContentLb = 12;
constexpr std::string_view kMappingStreamName = "*UDF Unique ID Mapping Data";

// System Stream Directory を持つイメージ。`stream_entry` を System Stream Directory の ICB に置く。
std::vector<std::byte> stream_directory_image(const std::vector<std::byte>& stream_entry,
                                              std::uint16_t stream_partition = kPartitionRef) {
  std::vector<std::byte> image = unique_id_image({});
  place(image, kStreamIcbLb, stream_entry);
  place(image, kFileSetLb,
        image::build_file_set_descriptor({.tag_location = kFileSetLb,
                                          .root_icb_block = kRootIcbLb,
                                          .root_icb_partition = kPartitionRef,
                                          .logical_volume_identifier = "TESTVOL",
                                          .file_set_identifier = "TESTSET",
                                          .system_stream_icb_block = kStreamIcbLb,
                                          .system_stream_icb_partition = stream_partition}));
  return image;
}

std::vector<std::byte> stream_content(std::uint32_t content_lb, std::string_view name) {
  std::vector<std::byte> content;
  append(content, parent_fid(content_lb, kStreamIcbLb));
  append(content, named_fid(content_lb, name, 13));
  return content;
}

void expect_one_stream_directory_failure(const ParseFailureLog& failures) {
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].descriptor, "SystemStreamDirectory");
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kContinued);
}

// TU-82-13
TEST(DirectoryTreeBuilderTest, FindsNoUniqueIdMappingWithoutASystemStreamDirectory) {
  // Given
  Harness harness(unique_id_image({}));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_FALSE(found);
  EXPECT_EQ(failures.total(), 0U);
}

// TU-82-14
TEST(DirectoryTreeBuilderTest, FindsTheUniqueIdMappingStream) {
  // Given
  Harness harness(stream_directory_image(
      embedded_directory_entry(kStreamIcbLb, stream_content(kStreamIcbLb, kMappingStreamName))));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_TRUE(found);
}

// TU-82-15
TEST(DirectoryTreeBuilderTest, IgnoresOtherSystemStreams) {
  // Given
  Harness harness(stream_directory_image(embedded_directory_entry(
      kStreamIcbLb, stream_content(kStreamIcbLb, "*UDF Non-Allocatable Space"))));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_FALSE(found);
  EXPECT_EQ(failures.total(), 0U);
}

// TU-82-16
TEST(DirectoryTreeBuilderTest, RecordsASystemStreamDirectoryIcbThatIsNotAFileEntry) {
  // Given
  Harness harness(stream_directory_image(
      image::build_file_set_descriptor({.tag_location = kStreamIcbLb,
                                        .root_icb_block = kRootIcbLb,
                                        .root_icb_partition = kPartitionRef,
                                        .logical_volume_identifier = "TESTVOL",
                                        .file_set_identifier = "TESTSET"})));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_FALSE(found);
  expect_one_stream_directory_failure(failures);
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kUnknownDescriptor);
}

// TU-82-17
TEST(DirectoryTreeBuilderTest, FindsTheUniqueIdMappingStreamInAnExternalExtent) {
  // Given
  const std::vector<std::byte> content = stream_content(kStreamContentLb, kMappingStreamName);
  std::vector<std::byte> image =
      stream_directory_image(directory_entry(kStreamIcbLb, kStreamContentLb, content.size()));
  place(image, kStreamContentLb, content);
  Harness harness(std::move(image));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_TRUE(found);
}

// TU-82-18
TEST(DirectoryTreeBuilderTest, RecordsAnUnrecordedSystemStreamDirectoryExtent) {
  // Given
  Harness harness(stream_directory_image(directory_entry(kStreamIcbLb, kUnwrittenLb, 64)),
                  kDefaultTotalBlocks, kLastRecorded);
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_FALSE(found);
  expect_one_stream_directory_failure(failures);
}

// TU-82-19
TEST(DirectoryTreeBuilderTest, RecordsASystemStreamDirectoryIcbInAnUnknownPartition) {
  // Given
  Harness harness(stream_directory_image(
      embedded_directory_entry(kStreamIcbLb, stream_content(kStreamIcbLb, kMappingStreamName)), 5));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_FALSE(found);
  expect_one_stream_directory_failure(failures);
}

// TU-82-20
TEST(DirectoryTreeBuilderTest, RecordsASystemStreamDirectoryIcbThatCannotBeParsed) {
  // Given
  Harness harness(stream_directory_image(image::build_file_entry({.tag_location = kStreamIcbLb,
                                                                  .file_type = kFileTypeDirectory,
                                                                  .icb_flags = kAdTypeEmbedded,
                                                                  .allocation_descriptors = {},
                                                                  .corrupt_checksum = true})));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_FALSE(found);
  expect_one_stream_directory_failure(failures);
}

// TU-82-21
TEST(DirectoryTreeBuilderTest, RecordsASystemStreamDirectoryEntryThatCannotBeParsed) {
  // Given
  std::vector<std::byte> content;
  append(content, named_fid(kStreamIcbLb, "broken", 13, 0, /*corrupt_checksum=*/true));
  append(content, named_fid(kStreamIcbLb, kMappingStreamName, 14));
  Harness harness(stream_directory_image(embedded_directory_entry(kStreamIcbLb, content)));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb), failures);

  // Then
  EXPECT_FALSE(found);
  expect_one_stream_directory_failure(failures);
}

// TU-82-22
TEST(DirectoryTreeBuilderTest, RecordsAFileSetDescriptorThatCannotBeReadForTheMappingCheck) {
  // Given
  Harness harness(unique_id_image({}));
  ParseFailureLog failures(16);

  // When
  const bool found =
      harness.builder->has_unique_id_mapping(layout_with_file_set(kFileSetLb, 5), failures);

  // Then
  EXPECT_FALSE(found);
  expect_one_stream_directory_failure(failures);
}

// TU-36-95
TEST(DirectoryTreeBuilderTest, ReportsTheSecondNameOfASharedDirectory) {
  std::uint64_t total_blocks = 0;
  std::vector<std::byte> image = shared_directory_image(1, total_blocks);
  Harness harness(std::move(image), total_blocks);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const std::span<const DirectoryName> names = harness.builder->second_names();
  ASSERT_EQ(names.size(), 1U);
  EXPECT_EQ(names.front(), (DirectoryName{.directory = kRootIno, .name = "b"}));
}

// TU-36-96
TEST(DirectoryTreeBuilderTest, ReportsANameThatPointsToAnAncestor) {
  std::uint64_t total_blocks = 0;
  std::vector<std::byte> image = shared_directory_image(1, total_blocks);
  constexpr std::uint32_t kChildLb = kRootIcbLb + 1;
  std::vector<std::byte> root_content;
  append(root_content,
         named_fid(kRootIcbLb, "a", kChildLb, FileIdentifierDescriptor::kCharacteristicDirectory));
  place(image, kRootIcbLb, embedded_directory_entry(kRootIcbLb, root_content));
  std::vector<std::byte> child_content;
  append(child_content,
         named_fid(kChildLb, "up", kRootIcbLb, FileIdentifierDescriptor::kCharacteristicDirectory));
  place(image, kChildLb, embedded_directory_entry(kChildLb, child_content));
  Harness harness(std::move(image), total_blocks);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  ASSERT_TRUE(built);
  const Node* root = built.value_or_null()->root();
  ASSERT_EQ(root->children().size(), 1U);
  const std::span<const DirectoryName> names = harness.builder->second_names();
  ASSERT_EQ(names.size(), 1U);
  EXPECT_EQ(names.front(),
            (DirectoryName{.directory = root->children().front().ino, .name = "up"}));
  EXPECT_EQ(
      std::ranges::count(failures.entries(), ErrorCode::kIcbCycleDetected, &ParseFailure::error),
      1);
}

// TU-36-97
TEST(DirectoryTreeBuilderTest, ForgetsTheSecondNamesOfThePreviousBuild) {
  std::uint64_t total_blocks = 0;
  std::vector<std::byte> image = shared_directory_image(2, total_blocks);
  constexpr std::uint32_t kOtherFileSetLb = kRootIcbLb + 3;
  place(image, kOtherFileSetLb,
        image::build_file_set_descriptor({.tag_location = kOtherFileSetLb,
                                          .root_icb_block = kRootIcbLb + 2,
                                          .root_icb_partition = kPartitionRef,
                                          .logical_volume_identifier = {},
                                          .file_set_identifier = {}}));
  Harness harness(std::move(image), total_blocks);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);
  ASSERT_TRUE(harness.builder->build(layout_with_file_set(kFileSetLb), failures));
  ASSERT_FALSE(harness.builder->second_names().empty());

  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kOtherFileSetLb), failures);

  ASSERT_TRUE(built);
  EXPECT_TRUE(harness.builder->second_names().empty());
}

// `image` を読んで作った木の、ICB が `icb_lb` にあるノードの is_hidden。作れなければ値なし
std::optional<bool> hidden_flag(std::vector<std::byte> image, std::uint32_t icb_lb) {
  Harness harness(std::move(image));
  ParseFailureLog failures(16);
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);
  const MetadataTree* const tree = built.value_or_null();
  const Node* const node = tree == nullptr ? nullptr : tree->node(icb_lb + 18);
  return node == nullptr ? std::nullopt : std::optional{node->attr().is_hidden};
}

// TU-36-98
TEST(DirectoryTreeBuilderTest, MarksAFileNamedWithTheExistenceBitHidden) {
  // Given
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "one", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));

  // When
  const std::optional<bool> is_hidden =
      hidden_flag(image_with_root_content(root_content), kBetaIcbLb);

  // Then
  EXPECT_EQ(is_hidden, std::optional{true});
}

// TU-36-99
TEST(DirectoryTreeBuilderTest, DoesNotMarkAFileNamedWithoutTheExistenceBitHidden) {
  // Given
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "one", kBetaIcbLb));

  // When
  const std::optional<bool> is_hidden =
      hidden_flag(image_with_root_content(root_content), kBetaIcbLb);

  // Then
  EXPECT_EQ(is_hidden, std::optional{false});
}

// TU-36-100
TEST(DirectoryTreeBuilderTest, MarksADirectoryNamedWithTheExistenceBitHidden) {
  // Given
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "dir", kAlphaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicDirectory |
                                     FileIdentifierDescriptor::kCharacteristicExistence));

  // When
  const std::optional<bool> is_hidden =
      hidden_flag(image_with_root_content(root_content), kAlphaIcbLb);

  // Then
  EXPECT_EQ(is_hidden, std::optional{true});
}

// TU-36-101
TEST(DirectoryTreeBuilderTest, TakesTheExistenceBitOfTheFirstName) {
  // Given
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "one", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));
  append(root_content, named_fid(kRootContentLb, "two", kBetaIcbLb));

  // When
  const std::optional<bool> is_hidden =
      hidden_flag(image_with_root_content(root_content), kBetaIcbLb);

  // Then
  EXPECT_EQ(is_hidden, std::optional{true});
}

// TU-36-102
TEST(DirectoryTreeBuilderTest, IgnoresTheExistenceBitOfALaterName) {
  // Given
  std::vector<std::byte> root_content;
  append(root_content, named_fid(kRootContentLb, "one", kBetaIcbLb));
  append(root_content, named_fid(kRootContentLb, "two", kBetaIcbLb,
                                 FileIdentifierDescriptor::kCharacteristicExistence));

  // When
  const std::optional<bool> is_hidden =
      hidden_flag(image_with_root_content(root_content), kBetaIcbLb);

  // Then
  EXPECT_EQ(is_hidden, std::optional{false});
}

// TU-36-103
TEST(DirectoryTreeBuilderTest, DoesNotMarkTheRootHidden) {
  // Given
  Harness harness(standard_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  // When
  const Result<MetadataTree> built =
      harness.builder->build(layout_with_file_set(kFileSetLb), failures);

  // Then
  ASSERT_TRUE(built);
  EXPECT_FALSE(built.value_or_null()->root()->attr().is_hidden);
}

}  // namespace
}  // namespace rurifs
