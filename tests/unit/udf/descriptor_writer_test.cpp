#include "rurifs/udf/descriptor_writer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/osta_compressed_unicode.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kLocation = 257;
constexpr std::byte kFill{0x5A};
constexpr std::uint16_t kAdTypeShort = 0;
constexpr std::uint16_t kAdTypeLong = 1;
constexpr std::uint16_t kAdTypeExtended = 2;
constexpr std::uint16_t kAdTypeEmbedded = 3;

DescriptorTag tag_at(std::uint32_t location = kLocation) {
  return DescriptorTag{.identifier = 0,
                       .descriptor_version = 3,
                       .serial_number = 5,
                       .descriptor_crc = 0,
                       .descriptor_crc_length = 0,
                       .tag_location = location};
}

EntityId entity(std::string_view text, std::uint8_t suffix_head = 0) {
  EntityId id;
  id.flags = 1;
  std::copy_n(text.begin(), std::min(text.size(), id.identifier.size()), id.identifier.begin());
  id.suffix[0] = suffix_head;
  return id;
}

Timestamp sample_time() {
  return Timestamp{.type_and_timezone = 0x1000,
                   .year = 2026,
                   .month = 11,
                   .day = 7,
                   .hour = 12,
                   .minute = 34,
                   .second = 56,
                   .centiseconds = 1,
                   .hundreds_of_microseconds = 2,
                   .microseconds = 3};
}

void expect_same_entity(const EntityId& actual, const EntityId& expected) {
  EXPECT_EQ(actual.flags, expected.flags);
  EXPECT_EQ(actual.identifier, expected.identifier);
  EXPECT_EQ(actual.suffix, expected.suffix);
}

void expect_same_time(const Timestamp& actual, const Timestamp& expected) {
  EXPECT_EQ(actual.type_and_timezone, expected.type_and_timezone);
  EXPECT_EQ(actual.year, expected.year);
  EXPECT_EQ(actual.month, expected.month);
  EXPECT_EQ(actual.day, expected.day);
  EXPECT_EQ(actual.hour, expected.hour);
  EXPECT_EQ(actual.minute, expected.minute);
  EXPECT_EQ(actual.second, expected.second);
  EXPECT_EQ(actual.centiseconds, expected.centiseconds);
  EXPECT_EQ(actual.hundreds_of_microseconds, expected.hundreds_of_microseconds);
  EXPECT_EQ(actual.microseconds, expected.microseconds);
}

void expect_same_extent(const ExtentAd& actual, const ExtentAd& expected) {
  EXPECT_EQ(actual.length, expected.length);
  EXPECT_EQ(actual.location, expected.location);
}

template <typename T>
std::unique_ptr<T> read_back(std::span<const std::byte> raw, std::uint32_t location = kLocation) {
  Result<std::unique_ptr<Descriptor>> parsed = DescriptorFactory::parse(raw, location);
  std::unique_ptr<Descriptor>* descriptor = parsed.value_or_null();
  if (descriptor == nullptr) {
    ADD_FAILURE() << parsed.error_if_failed()->detail;
    return nullptr;
  }
  if (dynamic_cast<T*>(descriptor->get()) == nullptr) {
    ADD_FAILURE() << "unexpected descriptor type";
    return nullptr;
  }
  return std::unique_ptr<T>{static_cast<T*>(descriptor->release())};
}

void expect_invalid_option(const Result<std::vector<std::byte>>& result) {
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

std::uint16_t le16_at(std::span<const std::byte> raw, std::size_t offset) {
  return static_cast<std::uint16_t>(std::to_integer<unsigned int>(raw[offset]) |
                                    (std::to_integer<unsigned int>(raw[offset + 1]) << 8U));
}

std::uint32_t le32_at(std::span<const std::byte> raw, std::size_t offset) {
  return le16_at(raw, offset) | (static_cast<std::uint32_t>(le16_at(raw, offset + 2)) << 16U);
}

std::string text_at(std::span<const std::byte> raw, std::size_t offset, std::size_t size) {
  std::string text;
  for (const std::byte value : raw.subspan(offset, size)) {
    text.push_back(static_cast<char>(std::to_integer<unsigned char>(value)));
  }
  return text;
}

std::vector<std::byte> volume_set_field() {
  const Result<std::vector<std::byte>> field =
      OstaCompressedUnicode::encode_dstring("0123456789ABCDEF", 128);
  return *field.value_or_null();
}

PrimaryVolumeDescriptor sample_pvd() {
  PrimaryVolumeDescriptor descriptor{tag_at()};
  descriptor.volume_descriptor_sequence_number = 1;
  descriptor.primary_volume_descriptor_number = 2;
  descriptor.volume_identifier = "BACKUP";
  descriptor.volume_sequence_number = 1;
  descriptor.maximum_volume_sequence_number = 2;
  descriptor.volume_set_identifier = volume_set_field();
  descriptor.application_id = entity("*application");
  descriptor.recording_time = sample_time();
  descriptor.implementation_id = entity("*rurifs");
  return descriptor;
}

std::vector<std::byte> written(const Result<std::vector<std::byte>>& result) {
  const std::vector<std::byte>* raw = result.value_or_null();
  if (raw == nullptr) {
    ADD_FAILURE() << result.error_if_failed()->detail;
    return {};
  }
  return *raw;
}

LogicalVolumeDescriptor sample_lvd() {
  LogicalVolumeDescriptor descriptor{tag_at()};
  descriptor.volume_descriptor_sequence_number = 3;
  descriptor.logical_volume_identifier = "BACKUP";
  descriptor.logical_block_size = 2048;
  descriptor.domain_id = entity("*OSTA UDF Compliant", 0x60);
  descriptor.file_set_location =
      LogicalBlockAddress{.logical_block_number = 4, .partition_reference_number = 1};
  descriptor.implementation_id = entity("*rurifs");
  descriptor.integrity_sequence = ExtentAd{.length = 4096, .location = 300};

  PartitionMapRecord type_one;
  type_one.type = 1;
  type_one.volume_sequence_number = 1;
  type_one.partition_number = 7;
  PartitionMapRecord metadata;
  metadata.type = 2;
  metadata.partition_type_id = entity("*UDF Metadata Partition", 0x60);
  metadata.volume_sequence_number = 1;
  metadata.partition_number = 7;
  metadata.metadata_file_location = 10;
  metadata.metadata_mirror_file_location = 20;
  metadata.metadata_bitmap_file_location = 30;
  metadata.metadata_allocation_unit_size = 32;
  metadata.metadata_alignment_unit_size = 16;
  metadata.metadata_duplicate_flag = true;
  descriptor.partition_maps = {type_one, metadata};
  return descriptor;
}

LogicalVolumeIntegrityDescriptor sample_lvid() {
  LogicalVolumeIntegrityDescriptor descriptor{tag_at()};
  descriptor.recording_time = sample_time();
  descriptor.integrity_type = LogicalVolumeIntegrityDescriptor::kIntegrityTypeClose;
  descriptor.next_integrity = ExtentAd{.length = 2048, .location = 400};
  descriptor.next_unique_id = 0x100000010;
  descriptor.free_space_table = {100, 200};
  descriptor.size_table = {300, 400};
  return descriptor;
}

// TU-71-01
TEST(DescriptorWriterTest, WritesAVolumeStructureDescriptor) {
  // When
  const std::vector<std::byte> raw =
      DescriptorWriter::write_volume_structure(VolumeStructureId::kNsr03);

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(raw[0], std::byte{0});
  EXPECT_EQ(text_at(raw, 1, 5), "NSR03");
  EXPECT_EQ(raw[6], std::byte{1});
}

// TU-71-02
TEST(DescriptorWriterTest, ReadsBackAPrimaryVolumeDescriptor) {
  // Given
  const PrimaryVolumeDescriptor descriptor = sample_pvd();

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<PrimaryVolumeDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->volume_descriptor_sequence_number, 1U);
  EXPECT_EQ(parsed->primary_volume_descriptor_number, 2U);
  EXPECT_EQ(parsed->volume_identifier, "BACKUP");
  EXPECT_EQ(parsed->volume_sequence_number, 1U);
  EXPECT_EQ(parsed->maximum_volume_sequence_number, 2U);
  EXPECT_EQ(parsed->volume_set_identifier, descriptor.volume_set_identifier);
  expect_same_entity(parsed->application_id, descriptor.application_id);
  expect_same_time(parsed->recording_time, descriptor.recording_time);
  expect_same_entity(parsed->implementation_id, descriptor.implementation_id);
}

// TU-71-03
TEST(DescriptorWriterTest, FillsTheFixedValuesOfAPrimaryVolumeDescriptor) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_pvd()));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le16_at(raw, 60), 2U);
  EXPECT_EQ(le16_at(raw, 62), 3U);
  EXPECT_EQ(le32_at(raw, 64), 1U);
  EXPECT_EQ(le32_at(raw, 68), 1U);
  EXPECT_EQ(le16_at(raw, 488), 1U);
  EXPECT_EQ(raw[200], std::byte{0});
  EXPECT_EQ(text_at(raw, 201, 23), "OSTA Compressed Unicode");
  EXPECT_EQ(text_at(raw, 265, 23), "OSTA Compressed Unicode");
}

// TU-71-04
TEST(DescriptorWriterTest, RejectsAVolumeIdentifierThatDoesNotFit) {
  // Given
  PrimaryVolumeDescriptor descriptor = sample_pvd();
  descriptor.volume_identifier = std::string(31, 'A');

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-05
TEST(DescriptorWriterTest, ReadsBackAnAnchorVolumeDescriptorPointer) {
  // Given
  AnchorVolumeDescriptorPointer descriptor{tag_at()};
  descriptor.main_vds = ExtentAd{.length = 32768, .location = 32};
  descriptor.reserve_vds = ExtentAd{.length = 32768, .location = 48};

  // When
  const std::vector<std::byte> raw = DescriptorWriter::write(descriptor);

  // Then
  const auto parsed = read_back<AnchorVolumeDescriptorPointer>(raw);
  ASSERT_NE(parsed, nullptr);
  expect_same_extent(parsed->main_vds, descriptor.main_vds);
  expect_same_extent(parsed->reserve_vds, descriptor.reserve_vds);
}

// TU-71-06
TEST(DescriptorWriterTest, ReadsBackAnImplementationUseVolumeDescriptor) {
  // Given
  ImplementationUseVolumeDescriptor descriptor{tag_at()};
  descriptor.volume_descriptor_sequence_number = 2;
  descriptor.implementation_id = entity("*UDF LV Info");
  descriptor.logical_volume_identifier = "BACKUP";
  descriptor.lv_info_implementation_id = entity("*rurifs");

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<ImplementationUseVolumeDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->volume_descriptor_sequence_number, 2U);
  expect_same_entity(parsed->implementation_id, descriptor.implementation_id);
  EXPECT_EQ(parsed->logical_volume_identifier, "BACKUP");
  expect_same_entity(parsed->lv_info_implementation_id, descriptor.lv_info_implementation_id);
}

// TU-71-07
TEST(DescriptorWriterTest, RejectsAnImplementationUseLogicalVolumeIdentifierThatDoesNotFit) {
  // Given
  ImplementationUseVolumeDescriptor descriptor{tag_at()};
  descriptor.logical_volume_identifier = std::string(127, 'A');

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-08
TEST(DescriptorWriterTest, ReadsBackAPartitionDescriptor) {
  // Given
  PartitionDescriptor descriptor{tag_at()};
  descriptor.volume_descriptor_sequence_number = 3;
  descriptor.partition_flags = 1;
  descriptor.partition_number = 7;
  descriptor.partition_contents = entity("+NSR03");
  descriptor.partition_contents_use.fill(0x5A);
  descriptor.access_type = 4;
  descriptor.starting_location = 0x12345678;
  descriptor.length = 0x23456789;
  descriptor.implementation_id = entity("*rurifs");

  // When
  const std::vector<std::byte> raw = DescriptorWriter::write(descriptor);

  // Then
  const auto parsed = read_back<PartitionDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->volume_descriptor_sequence_number, 3U);
  EXPECT_EQ(parsed->partition_flags, 1U);
  EXPECT_EQ(parsed->partition_number, 7U);
  expect_same_entity(parsed->partition_contents, descriptor.partition_contents);
  EXPECT_EQ(parsed->partition_contents_use, descriptor.partition_contents_use);
  EXPECT_EQ(parsed->access_type, 4U);
  EXPECT_EQ(parsed->starting_location, 0x12345678U);
  EXPECT_EQ(parsed->length, 0x23456789U);
  expect_same_entity(parsed->implementation_id, descriptor.implementation_id);
}

// TU-71-09
TEST(DescriptorWriterTest, ReadsBackALogicalVolumeDescriptor) {
  // Given
  const LogicalVolumeDescriptor descriptor = sample_lvd();

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<LogicalVolumeDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->volume_descriptor_sequence_number, 3U);
  EXPECT_EQ(parsed->logical_volume_identifier, "BACKUP");
  EXPECT_EQ(parsed->logical_block_size, 2048U);
  expect_same_entity(parsed->domain_id, descriptor.domain_id);
  EXPECT_EQ(parsed->file_set_location, descriptor.file_set_location);
  expect_same_entity(parsed->implementation_id, descriptor.implementation_id);
  expect_same_extent(parsed->integrity_sequence, descriptor.integrity_sequence);
  ASSERT_EQ(parsed->partition_maps.size(), 2U);
  EXPECT_EQ(parsed->partition_maps[0].type, 1U);
  EXPECT_EQ(parsed->partition_maps[0].volume_sequence_number, 1U);
  EXPECT_EQ(parsed->partition_maps[0].partition_number, 7U);
  const PartitionMapRecord& metadata = parsed->partition_maps[1];
  EXPECT_EQ(metadata.type, 2U);
  expect_same_entity(metadata.partition_type_id, descriptor.partition_maps[1].partition_type_id);
  EXPECT_EQ(metadata.volume_sequence_number, 1U);
  EXPECT_EQ(metadata.partition_number, 7U);
  EXPECT_EQ(metadata.metadata_file_location, 10U);
  EXPECT_EQ(metadata.metadata_mirror_file_location, 20U);
  EXPECT_EQ(metadata.metadata_bitmap_file_location, 30U);
  EXPECT_EQ(metadata.metadata_allocation_unit_size, 32U);
  EXPECT_EQ(metadata.metadata_alignment_unit_size, 16U);
  EXPECT_TRUE(metadata.metadata_duplicate_flag);
}

// TU-71-10
TEST(DescriptorWriterTest, DerivesThePartitionMapCountsFromTheMaps) {
  // Given
  LogicalVolumeDescriptor descriptor = sample_lvd();
  descriptor.number_of_partition_maps = 0;
  descriptor.map_table_length = 0;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<LogicalVolumeDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->number_of_partition_maps, 2U);
  EXPECT_EQ(parsed->map_table_length, 70U);
  ASSERT_EQ(parsed->partition_maps.size(), 2U);
  EXPECT_EQ(parsed->partition_maps[0].length, 6U);
  EXPECT_EQ(parsed->partition_maps[1].length, 64U);
}

// TU-71-11
TEST(DescriptorWriterTest, WritesTheLogicalBlockSizeAsTheFileSetExtentLength) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_lvd()));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 248), 2048U);
}

// TU-71-12
TEST(DescriptorWriterTest, RejectsALogicalVolumeIdentifierThatDoesNotFit) {
  // Given
  LogicalVolumeDescriptor descriptor = sample_lvd();
  descriptor.logical_volume_identifier = std::string(127, 'A');

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-13
TEST(DescriptorWriterTest, ReadsBackAnUnallocatedSpaceDescriptor) {
  // Given
  UnallocatedSpaceDescriptor descriptor{tag_at()};
  descriptor.volume_descriptor_sequence_number = 4;
  descriptor.number_of_allocation_descriptors = 0;
  descriptor.allocation_descriptors = {ExtentAd{.length = 2048, .location = 100},
                                       ExtentAd{.length = 4096, .location = 200}};

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<UnallocatedSpaceDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->volume_descriptor_sequence_number, 4U);
  EXPECT_EQ(parsed->number_of_allocation_descriptors, 2U);
  ASSERT_EQ(parsed->allocation_descriptors.size(), 2U);
  expect_same_extent(parsed->allocation_descriptors[0], descriptor.allocation_descriptors[0]);
  expect_same_extent(parsed->allocation_descriptors[1], descriptor.allocation_descriptors[1]);
}

// TU-71-14
TEST(DescriptorWriterTest, ReadsBackATerminatingDescriptor) {
  // When
  const std::vector<std::byte> raw = DescriptorWriter::write(TerminatingDescriptor{tag_at()});

  // Then
  EXPECT_NE(read_back<TerminatingDescriptor>(raw), nullptr);
}

// TU-71-15
TEST(DescriptorWriterTest, ReadsBackALogicalVolumeIntegrityDescriptorWithImplementationUse) {
  // Given
  LogicalVolumeIntegrityDescriptor descriptor = sample_lvid();
  descriptor.has_implementation_use = true;
  descriptor.implementation_id = entity("*rurifs");
  descriptor.file_count = 1;
  descriptor.directory_count = 2;
  descriptor.minimum_read_revision = 0x0250;
  descriptor.minimum_write_revision = 0x0260;
  descriptor.maximum_write_revision = 0x0261;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<LogicalVolumeIntegrityDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  expect_same_time(parsed->recording_time, descriptor.recording_time);
  EXPECT_EQ(parsed->integrity_type, descriptor.integrity_type);
  expect_same_extent(parsed->next_integrity, descriptor.next_integrity);
  EXPECT_EQ(parsed->next_unique_id, 0x100000010U);
  EXPECT_EQ(parsed->number_of_partitions, 2U);
  EXPECT_EQ(parsed->free_space_table, descriptor.free_space_table);
  EXPECT_EQ(parsed->size_table, descriptor.size_table);
  ASSERT_TRUE(parsed->has_implementation_use);
  expect_same_entity(parsed->implementation_id, descriptor.implementation_id);
  EXPECT_EQ(parsed->file_count, 1U);
  EXPECT_EQ(parsed->directory_count, 2U);
  EXPECT_EQ(parsed->minimum_read_revision, 0x0250U);
  EXPECT_EQ(parsed->minimum_write_revision, 0x0260U);
  EXPECT_EQ(parsed->maximum_write_revision, 0x0261U);
}

// TU-71-16
TEST(DescriptorWriterTest, ReadsBackALogicalVolumeIntegrityDescriptorWithoutImplementationUse) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_lvid()));

  // Then
  const auto parsed = read_back<LogicalVolumeIntegrityDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->length_of_implementation_use, 0U);
  EXPECT_FALSE(parsed->has_implementation_use);
}

// TU-71-17
TEST(DescriptorWriterTest, WritesTheTagFromTheDescriptor) {
  // Given
  DescriptorTag tag = tag_at();
  tag.descriptor_version = 0;

  // When
  const std::vector<std::byte> raw = DescriptorWriter::write(AnchorVolumeDescriptorPointer{tag});

  // Then
  const auto parsed = read_back<AnchorVolumeDescriptorPointer>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->tag().identifier, AnchorVolumeDescriptorPointer::kTagId);
  EXPECT_EQ(parsed->tag().serial_number, 5U);
  EXPECT_EQ(parsed->tag().descriptor_version, 3U);
  EXPECT_EQ(parsed->tag().tag_location, kLocation);
}

// TU-71-18
TEST(DescriptorWriterTest, FitsTheLargestUnallocatedSpaceDescriptorInOneLogicalBlock) {
  // Given
  UnallocatedSpaceDescriptor descriptor{tag_at()};
  descriptor.allocation_descriptors.assign(253, ExtentAd{.length = 2048, .location = 100});

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  const auto parsed = read_back<UnallocatedSpaceDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->allocation_descriptors.size(), 253U);
}

// TU-71-19
TEST(DescriptorWriterTest, RejectsAVolumeSetIdentifierLongerThanItsField) {
  // Given
  PrimaryVolumeDescriptor descriptor = sample_pvd();
  descriptor.volume_set_identifier.resize(200);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-20
TEST(DescriptorWriterTest, WritesAMetadataPartitionMapWithoutTheDuplicateFlag) {
  // Given
  LogicalVolumeDescriptor descriptor = sample_lvd();
  descriptor.partition_maps[1].metadata_duplicate_flag = false;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<LogicalVolumeDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  ASSERT_EQ(parsed->partition_maps.size(), 2U);
  EXPECT_FALSE(parsed->partition_maps[1].metadata_duplicate_flag);
}

// TU-71-21
TEST(DescriptorWriterTest, RejectsASizeTableSmallerThanTheFreeSpaceTable) {
  // Given
  LogicalVolumeIntegrityDescriptor descriptor = sample_lvid();
  descriptor.size_table = {300};

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-22
TEST(DescriptorWriterTest, RejectsASizeTableLargerThanTheFreeSpaceTable) {
  // Given
  LogicalVolumeIntegrityDescriptor descriptor = sample_lvid();
  descriptor.size_table = {300, 400, 500};

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-23
TEST(DescriptorWriterTest, WritesTheCrcLengthOfAFixedSizeDescriptor) {
  // When
  const std::vector<std::byte> raw =
      DescriptorWriter::write(AnchorVolumeDescriptorPointer{tag_at()});

  // Then
  EXPECT_EQ(le16_at(raw, 10), 496U);
}

// TU-71-24
TEST(DescriptorWriterTest, WritesTheCrcLengthFromThePartitionMaps) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_lvd()));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le16_at(raw, 10), 494U);
}

// TU-71-25
TEST(DescriptorWriterTest, WritesTheDescriptorCharacterSetOfALogicalVolumeDescriptor) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_lvd()));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(text_at(raw, 21, 23), "OSTA Compressed Unicode");
}

// TU-71-26
TEST(DescriptorWriterTest, WritesTheLviCharsetOfAnImplementationUseVolumeDescriptor) {
  // When
  const std::vector<std::byte> raw =
      written(DescriptorWriter::write(ImplementationUseVolumeDescriptor{tag_at()}));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(text_at(raw, 53, 23), "OSTA Compressed Unicode");
}

// TU-71-27
TEST(DescriptorWriterTest, RejectsAnUnallocatedSpaceDescriptorLargerThanOneLogicalBlock) {
  // Given
  UnallocatedSpaceDescriptor descriptor{tag_at()};
  descriptor.allocation_descriptors.assign(254, ExtentAd{.length = 2048, .location = 100});

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-28
TEST(DescriptorWriterTest, RejectsMorePartitionMapsThanTheReaderAccepts) {
  // Given
  LogicalVolumeDescriptor descriptor = sample_lvd();
  PartitionMapRecord type_one;
  type_one.type = 1;
  descriptor.partition_maps.assign(65, type_one);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

FileSetDescriptor sample_file_set() {
  FileSetDescriptor descriptor{tag_at()};
  descriptor.recording_time = sample_time();
  descriptor.file_set_number = 1;
  descriptor.file_set_descriptor_number = 2;
  descriptor.logical_volume_identifier = "BACKUP";
  descriptor.file_set_identifier = "FILES";
  descriptor.domain_id = entity("*OSTA UDF Compliant", 0x60);
  descriptor.root_directory_icb =
      LogicalBlockAddress{.logical_block_number = 3, .partition_reference_number = 1};
  return descriptor;
}

FileIdentifierDescriptor sample_fid(std::string_view name) {
  FileIdentifierDescriptor descriptor{tag_at()};
  descriptor.file_version_number = 1;
  descriptor.file_characteristics = FileIdentifierDescriptor::kCharacteristicDirectory;
  descriptor.icb = LogicalBlockAddress{.logical_block_number = 7, .partition_reference_number = 1};
  descriptor.icb_unique_id = 0x12345678;
  descriptor.file_identifier = std::string{name};
  return descriptor;
}

IcbTag sample_icb_tag(std::uint16_t flags) {
  IcbTag tag;
  tag.prior_recorded_number_of_direct_entries = 1;
  tag.strategy_type = 4;
  tag.strategy_parameter = 2;
  tag.maximum_number_of_entries = 3;
  tag.file_type = 5;
  tag.parent_icb = LogicalBlockAddress{.logical_block_number = 9, .partition_reference_number = 1};
  tag.flags = flags;
  return tag;
}

template <typename Entry>
Entry sample_entry(std::uint16_t flags) {
  Entry descriptor{tag_at()};
  descriptor.icb_tag = sample_icb_tag(flags);
  descriptor.uid = 1000;
  descriptor.gid = 1001;
  descriptor.permissions = 0x12345678;
  descriptor.file_link_count = 2;
  descriptor.record_format = 3;
  descriptor.record_display_attributes = 4;
  descriptor.record_length = 5;
  descriptor.access_time = sample_time();
  descriptor.modification_time = sample_time();
  descriptor.modification_time.day = 8;
  descriptor.attribute_time = sample_time();
  descriptor.attribute_time.day = 9;
  descriptor.checkpoint = 10;
  descriptor.implementation_id = entity("*rurifs");
  descriptor.unique_id = 0x100000011;
  return descriptor;
}

template <typename Entry>
void expect_same_entry_values(const Entry& actual, const Entry& expected) {
  EXPECT_EQ(actual.icb_tag.prior_recorded_number_of_direct_entries,
            expected.icb_tag.prior_recorded_number_of_direct_entries);
  EXPECT_EQ(actual.icb_tag.strategy_type, expected.icb_tag.strategy_type);
  EXPECT_EQ(actual.icb_tag.strategy_parameter, expected.icb_tag.strategy_parameter);
  EXPECT_EQ(actual.icb_tag.maximum_number_of_entries, expected.icb_tag.maximum_number_of_entries);
  EXPECT_EQ(actual.icb_tag.file_type, expected.icb_tag.file_type);
  EXPECT_EQ(actual.icb_tag.parent_icb, expected.icb_tag.parent_icb);
  EXPECT_EQ(actual.icb_tag.flags, expected.icb_tag.flags);
  EXPECT_EQ(actual.uid, expected.uid);
  EXPECT_EQ(actual.gid, expected.gid);
  EXPECT_EQ(actual.permissions, expected.permissions);
  EXPECT_EQ(actual.file_link_count, expected.file_link_count);
  EXPECT_EQ(actual.record_format, expected.record_format);
  EXPECT_EQ(actual.record_display_attributes, expected.record_display_attributes);
  EXPECT_EQ(actual.record_length, expected.record_length);
  EXPECT_EQ(actual.information_length, expected.information_length);
  EXPECT_EQ(actual.logical_blocks_recorded, expected.logical_blocks_recorded);
  expect_same_time(actual.access_time, expected.access_time);
  expect_same_time(actual.modification_time, expected.modification_time);
  expect_same_time(actual.attribute_time, expected.attribute_time);
  EXPECT_EQ(actual.checkpoint, expected.checkpoint);
  EXPECT_EQ(actual.extended_attribute_icb, expected.extended_attribute_icb);
  expect_same_entity(actual.implementation_id, expected.implementation_id);
  EXPECT_EQ(actual.unique_id, expected.unique_id);
  EXPECT_EQ(actual.extended_attributes, expected.extended_attributes);
  EXPECT_EQ(actual.allocation_descriptors_or_embedded_data,
            expected.allocation_descriptors_or_embedded_data);
}

template <typename Entry>
Entry embedded_entry(std::size_t byte_count) {
  auto descriptor = sample_entry<Entry>(kAdTypeEmbedded);
  descriptor.information_length = byte_count;
  descriptor.allocation_descriptors_or_embedded_data = std::vector<std::byte>(byte_count, kFill);
  return descriptor;
}

SpaceBitmapDescriptor bitmap_of(std::size_t byte_count) {
  SpaceBitmapDescriptor descriptor{tag_at()};
  descriptor.number_of_bits = static_cast<std::uint32_t>(byte_count * 8);
  descriptor.bitmap = std::vector<std::byte>(byte_count, kFill);
  return descriptor;
}

const LogicalBlockAddress kSomeIcb{.logical_block_number = 11, .partition_reference_number = 1};

// TU-71-29
TEST(DescriptorWriterTest, ReadsBackAFileSetDescriptor) {
  // Given
  FileSetDescriptor descriptor = sample_file_set();
  descriptor.system_stream_directory_icb = kSomeIcb;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<FileSetDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  expect_same_time(parsed->recording_time, descriptor.recording_time);
  EXPECT_EQ(parsed->file_set_number, 1U);
  EXPECT_EQ(parsed->file_set_descriptor_number, 2U);
  EXPECT_EQ(parsed->logical_volume_identifier, "BACKUP");
  EXPECT_EQ(parsed->file_set_identifier, "FILES");
  expect_same_entity(parsed->domain_id, descriptor.domain_id);
  EXPECT_EQ(parsed->root_directory_icb, descriptor.root_directory_icb);
  EXPECT_EQ(parsed->system_stream_directory_icb, kSomeIcb);
}

// TU-71-30
TEST(DescriptorWriterTest, FillsTheInterchangeLevelsOfAFileSetDescriptor) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_file_set()));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le16_at(raw, 28), 3U);
  EXPECT_EQ(le16_at(raw, 30), 3U);
  EXPECT_EQ(le32_at(raw, 32), 1U);
  EXPECT_EQ(le32_at(raw, 36), 1U);
}

// TU-71-31
TEST(DescriptorWriterTest, FillsTheCharacterSetsOfAFileSetDescriptor) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_file_set()));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(text_at(raw, 49, 23), "OSTA Compressed Unicode");
  EXPECT_EQ(text_at(raw, 241, 23), "OSTA Compressed Unicode");
}

// TU-71-32
TEST(DescriptorWriterTest, RejectsAFileSetLogicalVolumeIdentifierThatDoesNotFit) {
  // Given
  FileSetDescriptor descriptor = sample_file_set();
  descriptor.logical_volume_identifier = std::string(127, 'A');

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-33
TEST(DescriptorWriterTest, RejectsAFileSetIdentifierThatDoesNotFit) {
  // Given
  FileSetDescriptor descriptor = sample_file_set();
  descriptor.file_set_identifier = std::string(31, 'A');

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-34
TEST(DescriptorWriterTest, WritesTheRootDirectoryIcbExtentLength) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_file_set()));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 400), 2048U);
}

// TU-71-35
TEST(DescriptorWriterTest, WritesAZeroExtentLengthWithoutASystemStreamDirectory) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_file_set()));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 464), 0U);
}

// TU-71-36
TEST(DescriptorWriterTest, WritesTheExtentLengthOfASystemStreamDirectory) {
  // Given
  FileSetDescriptor descriptor = sample_file_set();
  descriptor.system_stream_directory_icb = kSomeIcb;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 464), 2048U);
}

// TU-71-37
TEST(DescriptorWriterTest, ReadsBackAFileIdentifierDescriptor) {
  // Given
  const FileIdentifierDescriptor descriptor = sample_fid("NAME");

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<FileIdentifierDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->file_version_number, 1U);
  EXPECT_EQ(parsed->file_characteristics, descriptor.file_characteristics);
  EXPECT_EQ(parsed->icb, descriptor.icb);
  EXPECT_EQ(parsed->icb_unique_id, 0x12345678U);
  EXPECT_EQ(parsed->file_identifier, "NAME");
}

// TU-71-38
TEST(DescriptorWriterTest, WritesAnEmptyParentFileIdentifierIn40Bytes) {
  // Given
  FileIdentifierDescriptor descriptor = sample_fid("");
  descriptor.file_characteristics = FileIdentifierDescriptor::kCharacteristicParent;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  EXPECT_EQ(raw.size(), 40U);
}

// TU-71-39
TEST(DescriptorWriterTest, RoundsAFileIdentifierDescriptorUpToFourBytes) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_fid("ABC")));

  // Then
  EXPECT_EQ(raw.size(), 44U);
}

// TU-71-40
TEST(DescriptorWriterTest, KeepsAFileIdentifierDescriptorThatIsAMultipleOfFourBytes) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_fid("A")));

  // Then
  EXPECT_EQ(raw.size(), 40U);
}

// TU-71-41
TEST(DescriptorWriterTest, ReadsBackTheLongestFileIdentifier) {
  // Given
  const std::string name(254, 'A');

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_fid(name)));

  // Then
  const auto parsed = read_back<FileIdentifierDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->file_identifier, name);
}

// TU-71-42
TEST(DescriptorWriterTest, RejectsAFileIdentifierThatIsTooLong) {
  // When / Then
  expect_invalid_option(DescriptorWriter::write(sample_fid(std::string(255, 'A'))));
}

// TU-71-43
TEST(DescriptorWriterTest, RejectsAFileIdentifierThatIsNotUtf8) {
  // When / Then
  expect_invalid_option(DescriptorWriter::write(sample_fid("\xFF")));
}

// TU-71-44
TEST(DescriptorWriterTest, WritesTheIcbExtentLengthOfAFileIdentifierDescriptor) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(sample_fid("A")));

  // Then
  ASSERT_EQ(raw.size(), 40U);
  EXPECT_EQ(le32_at(raw, 20), 2048U);
}

// TU-71-45
TEST(DescriptorWriterTest, ReadsBackAFileEntry) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeShort);
  descriptor.extended_attribute_icb = kSomeIcb;
  descriptor.extended_attributes = std::vector<std::byte>(24, kFill);
  for (int count = 0; count < 6; ++count) {
    const std::vector<std::byte> extent = DescriptorWriter::write_short_ad(0x3FFFF800, 100);
    descriptor.allocation_descriptors_or_embedded_data.insert(
        descriptor.allocation_descriptors_or_embedded_data.end(), extent.begin(), extent.end());
  }
  descriptor.information_length = 0x100000006;
  descriptor.logical_blocks_recorded = 0x100000007;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<FileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  expect_same_entry_values(*parsed, descriptor);
}

// TU-71-46
TEST(DescriptorWriterTest, DerivesTheLengthsOfAFileEntry) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeShort);
  descriptor.length_of_extended_attributes = 0;
  descriptor.length_of_allocation_descriptors = 0;
  descriptor.extended_attributes = std::vector<std::byte>(24, kFill);
  descriptor.allocation_descriptors_or_embedded_data = std::vector<std::byte>(16, kFill);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<FileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->length_of_extended_attributes, 24U);
  EXPECT_EQ(parsed->length_of_allocation_descriptors, 16U);
}

// TU-71-47
TEST(DescriptorWriterTest, WritesAZeroExtentLengthWithoutAFileEntryExtendedAttributeIcb) {
  // When
  const std::vector<std::byte> raw =
      written(DescriptorWriter::write(sample_entry<FileEntry>(kAdTypeShort)));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 112), 0U);
}

// TU-71-48
TEST(DescriptorWriterTest, WritesTheExtentLengthOfAFileEntryExtendedAttributeIcb) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeShort);
  descriptor.extended_attribute_icb = kSomeIcb;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 112), 2048U);
}

// TU-71-49
TEST(DescriptorWriterTest, ReadsBackAFileEntryThatFillsTheLogicalBlock) {
  // Given
  const auto descriptor = embedded_entry<FileEntry>(kLogicalBlockSize - 176);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  const auto parsed = read_back<FileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->allocation_descriptors_or_embedded_data,
            descriptor.allocation_descriptors_or_embedded_data);
}

// TU-71-50
TEST(DescriptorWriterTest, RejectsAFileEntryLargerThanTheLogicalBlock) {
  // When / Then
  expect_invalid_option(
      DescriptorWriter::write(embedded_entry<FileEntry>(kLogicalBlockSize - 176 + 1)));
}

// TU-71-51
TEST(DescriptorWriterTest, ReadsBackAnExtendedFileEntry) {
  // Given
  auto descriptor = sample_entry<ExtendedFileEntry>(kAdTypeShort);
  descriptor.object_size = 0x100000012;
  descriptor.creation_time = sample_time();
  descriptor.creation_time.day = 13;
  descriptor.extended_attribute_icb = kSomeIcb;
  descriptor.stream_directory_icb =
      LogicalBlockAddress{.logical_block_number = 12, .partition_reference_number = 1};
  descriptor.extended_attributes = std::vector<std::byte>(24, kFill);
  for (int count = 0; count < 6; ++count) {
    const std::vector<std::byte> extent = DescriptorWriter::write_short_ad(0x3FFFF800, 100);
    descriptor.allocation_descriptors_or_embedded_data.insert(
        descriptor.allocation_descriptors_or_embedded_data.end(), extent.begin(), extent.end());
  }
  descriptor.information_length = 0x100000006;
  descriptor.logical_blocks_recorded = 0x100000007;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<ExtendedFileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  expect_same_entry_values(*parsed, descriptor);
  EXPECT_EQ(parsed->object_size, 0x100000012U);
  expect_same_time(parsed->creation_time, descriptor.creation_time);
  EXPECT_EQ(parsed->stream_directory_icb, descriptor.stream_directory_icb);
}

// TU-71-52
TEST(DescriptorWriterTest, DerivesTheLengthsOfAnExtendedFileEntry) {
  // Given
  auto descriptor = sample_entry<ExtendedFileEntry>(kAdTypeShort);
  descriptor.length_of_extended_attributes = 0;
  descriptor.length_of_allocation_descriptors = 0;
  descriptor.extended_attributes = std::vector<std::byte>(24, kFill);
  descriptor.allocation_descriptors_or_embedded_data = std::vector<std::byte>(16, kFill);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<ExtendedFileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->length_of_extended_attributes, 24U);
  EXPECT_EQ(parsed->length_of_allocation_descriptors, 16U);
}

// TU-71-53
TEST(DescriptorWriterTest, WritesAZeroExtentLengthWithoutAStreamDirectoryIcb) {
  // When
  const std::vector<std::byte> raw =
      written(DescriptorWriter::write(sample_entry<ExtendedFileEntry>(kAdTypeShort)));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 152), 0U);
}

// TU-71-54
TEST(DescriptorWriterTest, WritesTheExtentLengthOfAStreamDirectoryIcb) {
  // Given
  auto descriptor = sample_entry<ExtendedFileEntry>(kAdTypeShort);
  descriptor.stream_directory_icb = kSomeIcb;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 152), 2048U);
}

// TU-71-55
TEST(DescriptorWriterTest, WritesTheExtentLengthOfAnExtendedFileEntryExtendedAttributeIcb) {
  // Given
  auto descriptor = sample_entry<ExtendedFileEntry>(kAdTypeShort);
  descriptor.extended_attribute_icb = kSomeIcb;

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le32_at(raw, 136), 2048U);
}

// TU-71-56
TEST(DescriptorWriterTest, ReadsBackAnExtendedFileEntryThatFillsTheLogicalBlock) {
  // Given
  const auto descriptor = embedded_entry<ExtendedFileEntry>(kLogicalBlockSize - 216);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  const auto parsed = read_back<ExtendedFileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->allocation_descriptors_or_embedded_data,
            descriptor.allocation_descriptors_or_embedded_data);
}

// TU-71-57
TEST(DescriptorWriterTest, RejectsAnExtendedFileEntryLargerThanTheLogicalBlock) {
  // When / Then
  expect_invalid_option(
      DescriptorWriter::write(embedded_entry<ExtendedFileEntry>(kLogicalBlockSize - 216 + 1)));
}

// TU-71-58
TEST(DescriptorWriterTest, RejectsShortAllocationDescriptorsThatAreNotAMultipleOfEight) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeShort);
  descriptor.allocation_descriptors_or_embedded_data = std::vector<std::byte>(9, kFill);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-59
TEST(DescriptorWriterTest, ReadsBackLongAllocationDescriptors) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeLong);
  descriptor.allocation_descriptors_or_embedded_data =
      DescriptorWriter::write_long_ad(4096, kSomeIcb);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<FileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->allocation_descriptors_or_embedded_data,
            descriptor.allocation_descriptors_or_embedded_data);
}

// TU-71-60
TEST(DescriptorWriterTest, RejectsLongAllocationDescriptorsThatAreNotAMultipleOfSixteen) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeLong);
  descriptor.allocation_descriptors_or_embedded_data = std::vector<std::byte>(8, kFill);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-61
TEST(DescriptorWriterTest, RejectsEmbeddedDataThatDiffersFromTheInformationLength) {
  // Given
  auto descriptor = embedded_entry<FileEntry>(40);
  descriptor.information_length = 41;

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-62
TEST(DescriptorWriterTest, ReadsBackEmbeddedData) {
  // Given
  const auto descriptor = embedded_entry<FileEntry>(40);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<FileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->allocation_descriptors_or_embedded_data,
            descriptor.allocation_descriptors_or_embedded_data);
}

// TU-71-63
TEST(DescriptorWriterTest, RejectsAnUnsupportedAllocationDescriptorType) {
  // When / Then
  expect_invalid_option(DescriptorWriter::write(sample_entry<FileEntry>(kAdTypeExtended)));
}

// TU-71-64
TEST(DescriptorWriterTest, ReadsBackASpaceBitmapDescriptor) {
  // Given
  SpaceBitmapDescriptor descriptor{tag_at()};
  descriptor.number_of_bits = 3;
  descriptor.number_of_bytes = 0;
  descriptor.bitmap = {kFill};

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<SpaceBitmapDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->number_of_bits, 3U);
  EXPECT_EQ(parsed->number_of_bytes, 1U);
  EXPECT_EQ(parsed->bitmap, descriptor.bitmap);
}

// TU-71-65
TEST(DescriptorWriterTest, PadsASpaceBitmapDescriptorToTheLogicalBlockSize) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(bitmap_of(3000)));

  // Then
  EXPECT_EQ(raw.size(), std::size_t{2} * kLogicalBlockSize);
}

// TU-71-66
TEST(DescriptorWriterTest, WritesTheCrcLengthOfASpaceBitmapDescriptor) {
  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(bitmap_of(3000)));

  // Then
  ASSERT_EQ(raw.size(), std::size_t{2} * kLogicalBlockSize);
  EXPECT_EQ(le16_at(raw, 10), 8U);
}

// TU-71-67
TEST(DescriptorWriterTest, ReadsBackABitmapBeyondTheCrcLengthField) {
  // Given
  const SpaceBitmapDescriptor descriptor = bitmap_of(70000);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<SpaceBitmapDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->bitmap, descriptor.bitmap);
}

// TU-71-68
TEST(DescriptorWriterTest, RejectsANumberOfBitsThatDoesNotMatchTheBitmap) {
  // Given
  SpaceBitmapDescriptor descriptor = bitmap_of(2);
  descriptor.number_of_bits = 17;

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-69
TEST(DescriptorWriterTest, RejectsABitmapBeyondTheSupportedMaximum) {
  // When / Then
  expect_invalid_option(
      DescriptorWriter::write(bitmap_of(SpaceBitmapDescriptor::kMaxBitmapBytes + 1)));
}

// TU-71-70
TEST(DescriptorWriterTest, ReadsBackABitmapOfTheSupportedMaximum) {
  // When
  const std::vector<std::byte> raw =
      written(DescriptorWriter::write(bitmap_of(SpaceBitmapDescriptor::kMaxBitmapBytes)));

  // Then
  const auto parsed = read_back<SpaceBitmapDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->number_of_bytes, SpaceBitmapDescriptor::kMaxBitmapBytes);
}

// TU-71-71
TEST(DescriptorWriterTest, WritesAShortAd) {
  // When
  const std::vector<std::byte> raw = DescriptorWriter::write_short_ad(0x40000800, 0x12345678);

  // Then
  ASSERT_EQ(raw.size(), 8U);
  EXPECT_EQ(le32_at(raw, 0), 0x40000800U);
  EXPECT_EQ(le32_at(raw, 4), 0x12345678U);
}

// TU-71-72
TEST(DescriptorWriterTest, WritesALongAd) {
  // When
  const std::vector<std::byte> raw = DescriptorWriter::write_long_ad(
      0x40000800, LogicalBlockAddress{.logical_block_number = 0x12345678,
                                      .partition_reference_number = 0x0102});

  // Then
  ASSERT_EQ(raw.size(), 16U);
  EXPECT_EQ(le32_at(raw, 0), 0x40000800U);
  EXPECT_EQ(le32_at(raw, 4), 0x12345678U);
  EXPECT_EQ(le16_at(raw, 8), 0x0102U);
  EXPECT_EQ(le32_at(raw, 10), 0U);
  EXPECT_EQ(le16_at(raw, 14), 0U);
}

// TU-71-73
TEST(DescriptorWriterTest, WritesTheCrcLengthOfAFileEntry) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeLong);
  descriptor.allocation_descriptors_or_embedded_data = std::vector<std::byte>(16, kFill);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le16_at(raw, 10), 176U);
}

// TU-71-74
TEST(DescriptorWriterTest, WritesTheCrcLengthOfAnExtendedFileEntry) {
  // Given
  auto descriptor = sample_entry<ExtendedFileEntry>(kAdTypeLong);
  descriptor.allocation_descriptors_or_embedded_data = std::vector<std::byte>(16, kFill);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(le16_at(raw, 10), 216U);
}

// TU-71-75
TEST(DescriptorWriterTest, RejectsAFileVersionNumberOtherThanOne) {
  // Given
  FileIdentifierDescriptor descriptor = sample_fid("NAME");
  descriptor.file_version_number = 0;

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-76
TEST(DescriptorWriterTest, WritesTheBeginningExtendedAreaDescriptor) {
  // When
  const std::vector<std::byte> raw =
      DescriptorWriter::write_volume_structure(VolumeStructureId::kBea01);

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(text_at(raw, 1, 5), "BEA01");
}

// TU-71-77
TEST(DescriptorWriterTest, WritesTheTerminatingExtendedAreaDescriptor) {
  // When
  const std::vector<std::byte> raw =
      DescriptorWriter::write_volume_structure(VolumeStructureId::kTea01);

  // Then
  ASSERT_EQ(raw.size(), kLogicalBlockSize);
  EXPECT_EQ(text_at(raw, 1, 5), "TEA01");
}

// TU-71-78
TEST(DescriptorWriterTest, RejectsAVolumeSetIdentifierShorterThanItsField) {
  // Given
  PrimaryVolumeDescriptor descriptor = sample_pvd();
  descriptor.volume_set_identifier.resize(127);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-79
TEST(DescriptorWriterTest, RejectsAVolumeSetIdentifierThatIsNotADstring) {
  // Given
  PrimaryVolumeDescriptor descriptor = sample_pvd();
  descriptor.volume_set_identifier.assign(128, std::byte{0x41});

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-80
TEST(DescriptorWriterTest, FixesTheDescriptorVersionOfAFileIdentifierDescriptor) {
  // Given
  DescriptorTag tag = tag_at();
  tag.descriptor_version = 0;
  FileIdentifierDescriptor descriptor{tag};
  descriptor.file_version_number = 1;
  descriptor.icb = kSomeIcb;
  descriptor.file_identifier = "A";

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<FileIdentifierDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->tag().descriptor_version, 3U);
}

// TU-71-81
TEST(DescriptorWriterTest, FixesTheDescriptorVersionOfASpaceBitmapDescriptor) {
  // Given
  DescriptorTag tag = tag_at();
  tag.descriptor_version = 0;
  SpaceBitmapDescriptor descriptor{tag};
  descriptor.number_of_bits = 8;
  descriptor.bitmap = {kFill};

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<SpaceBitmapDescriptor>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->tag().descriptor_version, 3U);
}

// TU-71-82
TEST(DescriptorWriterTest, RejectsMorePartitionsThanTheReaderAccepts) {
  // Given
  LogicalVolumeIntegrityDescriptor descriptor = sample_lvid();
  descriptor.free_space_table.assign(65, 100);
  descriptor.size_table.assign(65, 200);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-83
TEST(DescriptorWriterTest, RejectsAPartitionMapOfAnUnknownType) {
  // Given
  LogicalVolumeDescriptor descriptor = sample_lvd();
  descriptor.partition_maps[0].type = 0;

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-84
TEST(DescriptorWriterTest, RejectsATypeTwoPartitionMapThatIsNotAMetadataPartitionMap) {
  // Given
  LogicalVolumeDescriptor descriptor = sample_lvd();
  descriptor.partition_maps[1].partition_type_id = entity("*UDF Sparable Partition", 0x60);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-85
TEST(DescriptorWriterTest, RejectsAFileSetDescriptorWithoutARootDirectory) {
  // Given
  FileSetDescriptor descriptor = sample_file_set();
  descriptor.root_directory_icb = LogicalBlockAddress{};

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-86
TEST(DescriptorWriterTest, RejectsAFileIdentifierDescriptorWithoutAnIcb) {
  // Given
  FileIdentifierDescriptor descriptor = sample_fid("A");
  descriptor.icb = LogicalBlockAddress{};

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-87
TEST(DescriptorWriterTest, RejectsADeletedFileIdentifierDescriptor) {
  // Given
  FileIdentifierDescriptor descriptor = sample_fid("A");
  descriptor.file_characteristics = FileIdentifierDescriptor::kCharacteristicDeleted;

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-88
TEST(DescriptorWriterTest, RejectsShortAdsThatDoNotCoverTheInformationLength) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeShort);
  descriptor.information_length = 4097;
  descriptor.allocation_descriptors_or_embedded_data = DescriptorWriter::write_short_ad(4096, 100);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-89
TEST(DescriptorWriterTest, RejectsLongAdsThatDoNotCoverTheInformationLength) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeLong);
  descriptor.information_length = 4097;
  descriptor.allocation_descriptors_or_embedded_data =
      DescriptorWriter::write_long_ad(4096, kSomeIcb);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-90
TEST(DescriptorWriterTest, ReadsBackAllocationDescriptorsBeyondTheInformationLength) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeShort);
  descriptor.information_length = 100;
  descriptor.allocation_descriptors_or_embedded_data = DescriptorWriter::write_short_ad(4096, 100);

  // When
  const std::vector<std::byte> raw = written(DescriptorWriter::write(descriptor));

  // Then
  const auto parsed = read_back<FileEntry>(raw);
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->information_length, 100U);
}

// TU-71-91
TEST(DescriptorWriterTest, RejectsAContinuationAllocationDescriptor) {
  // Given
  auto descriptor = sample_entry<FileEntry>(kAdTypeShort);
  descriptor.allocation_descriptors_or_embedded_data =
      DescriptorWriter::write_short_ad(0xC0000800, 100);

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-92
TEST(DescriptorWriterTest, RejectsEmbeddedDataWithLogicalBlocksRecorded) {
  // Given
  auto descriptor = embedded_entry<FileEntry>(40);
  descriptor.logical_blocks_recorded = 1;

  // When / Then
  expect_invalid_option(DescriptorWriter::write(descriptor));
}

// TU-71-93
TEST(DescriptorWriterTest, RejectsAnEmptyNameOnAFileIdentifierDescriptorThatIsNotAParent) {
  // When / Then
  expect_invalid_option(DescriptorWriter::write(sample_fid("")));
}

}  // namespace
}  // namespace rurifs
