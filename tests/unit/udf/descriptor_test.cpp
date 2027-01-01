#include "rurifs/udf/descriptor.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/types.hpp"
#include "support/image/image_builder.hpp"
#include "support/image/udf_crc.hpp"
#include "support/image/udf_unicode.hpp"

namespace rurifs {
namespace {

constexpr std::size_t kTagSize = 16;

constexpr std::uint32_t kTestLba = 288;

constexpr std::uint16_t kCrcCorruption = 0x5A5A;

// CRC と Checksum は `tests/support/image/` の実装を使う。`src/udf/` の実装を
// 使うと、同じ誤りで書いて同じ誤りで読むため、テストが常に通ってしまう。
class DescriptorBuilder {
 public:
  DescriptorBuilder(std::uint16_t tag_id, std::uint32_t location, std::size_t total_size)
      : bytes_(total_size, std::byte{0}), tag_id_(tag_id), location_(location) {}

  DescriptorBuilder& u8(std::size_t offset, std::uint8_t value) {
    bytes_.at(offset) = static_cast<std::byte>(value);
    return *this;
  }

  DescriptorBuilder& le16(std::size_t offset, std::uint16_t value) {
    u8(offset, static_cast<std::uint8_t>(value & 0xFFU));
    return u8(offset + 1, static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
  }

  DescriptorBuilder& le32(std::size_t offset, std::uint32_t value) {
    le16(offset, static_cast<std::uint16_t>(value & 0xFFFFU));
    return le16(offset + 2, static_cast<std::uint16_t>((value >> 16U) & 0xFFFFU));
  }

  DescriptorBuilder& le64(std::size_t offset, std::uint64_t value) {
    le32(offset, static_cast<std::uint32_t>(value & 0xFFFFFFFFU));
    return le32(offset + 4, static_cast<std::uint32_t>((value >> 32U) & 0xFFFFFFFFU));
  }

  DescriptorBuilder& raw(std::size_t offset, std::span<const std::byte> data) {
    for (std::size_t index = 0; index < data.size(); ++index) {
      u8(offset + index, std::to_integer<std::uint8_t>(data[index]));
    }
    return *this;
  }

  DescriptorBuilder& ascii(std::size_t offset, std::string_view text) {
    for (std::size_t index = 0; index < text.size(); ++index) {
      u8(offset + index, static_cast<std::uint8_t>(text[index]));
    }
    return *this;
  }

  DescriptorBuilder& entity_id(std::size_t offset, std::string_view identifier) {
    u8(offset, 0);
    return ascii(offset + 1, identifier);
  }

  DescriptorBuilder& version(std::uint16_t value) {
    version_ = value;
    return *this;
  }

  DescriptorBuilder& crc_length(std::uint16_t value) {
    crc_length_ = value;
    return *this;
  }

  DescriptorBuilder& corrupt_crc() {
    corrupt_crc_ = true;
    return *this;
  }

  DescriptorBuilder& corrupt_checksum() {
    corrupt_checksum_ = true;
    return *this;
  }

  // Checksum は最後に計算する。CRC を崩しても Checksum は一致するので、
  // 「CRC だけが落ちる」入力を作れる。
  [[nodiscard]] std::vector<std::byte> build() const {
    DescriptorBuilder finished = *this;
    const auto body_size = static_cast<std::uint16_t>(bytes_.size() - kTagSize);
    const std::uint16_t length = crc_length_.value_or(body_size);

    finished.le16(0, tag_id_);
    finished.le16(2, version_);
    finished.le16(6, 1);  // Tag Serial Number
    finished.le16(10, length);
    finished.le32(12, location_);
    finished.le16(8, finished.crc_of(length, body_size));

    const std::span<const std::byte> tag{finished.bytes_.data(), kTagSize};
    auto checksum = image::tag_checksum(tag);
    if (corrupt_checksum_) {
      ++checksum;
    }
    finished.u8(4, checksum);
    return finished.bytes_;
  }

 private:
  [[nodiscard]] std::uint16_t crc_of(std::uint16_t length, std::uint16_t body_size) const {
    std::uint16_t crc = 0;
    if (length > 0) {
      if (length <= body_size) {
        const std::span<const std::byte> whole{bytes_};
        crc = image::crc_ccitt(whole.subspan(kTagSize, length));
      }
    }
    if (corrupt_crc_) {
      crc = static_cast<std::uint16_t>(crc ^ kCrcCorruption);
    }
    return crc;
  }

  std::vector<std::byte> bytes_;
  std::uint16_t tag_id_;
  std::uint32_t location_;
  std::uint16_t version_ = 3;
  std::optional<std::uint16_t> crc_length_;
  bool corrupt_crc_ = false;
  bool corrupt_checksum_ = false;
};

DescriptorBuilder primary_volume(std::size_t total_size = 512) {
  return DescriptorBuilder{PrimaryVolumeDescriptor::kTagId, kTestLba, total_size};
}

DescriptorBuilder logical_volume(std::size_t total_size, std::uint32_t declared_maps) {
  DescriptorBuilder builder{LogicalVolumeDescriptor::kTagId, kTestLba, total_size};
  builder.le32(16, 4);                   // Volume Descriptor Sequence Number
  builder.le32(212, kLogicalBlockSize);  // Logical Block Size
  builder.entity_id(216, "*OSTA UDF Compliant");
  builder.le32(268, declared_maps);  // Number of Partition Maps
  builder.le32(436, 64);             // Integrity Sequence Extent の位置
  return builder;
}

DescriptorBuilder& write_long_ad(DescriptorBuilder& builder, std::size_t offset, std::uint32_t lbn,
                                 std::uint16_t partition_ref) {
  builder.le32(offset, 0);  // Extent Length。位置の解釈には使わないので 0 のままでよい
  builder.le32(offset + 4, lbn);
  builder.le16(offset + 8, partition_ref);
  return builder;
}

DescriptorBuilder& write_icb_tag(DescriptorBuilder& builder, std::size_t offset,
                                 std::uint8_t file_type, std::uint16_t flags) {
  builder.le32(offset, 1);      // Prior Recorded Number of Direct Entries
  builder.le16(offset + 4, 4);  // Strategy Type
  builder.le16(offset + 6, 0);  // Strategy Parameter
  builder.le16(offset + 8, 1);  // Maximum Number of Entries
  builder.u8(offset + 11, file_type);
  builder.le32(offset + 12, 0);  // Parent ICB Location: Logical Block Number
  builder.le16(offset + 16, 0);  // Parent ICB Location: Partition Reference Number
  builder.le16(offset + 18, flags);
  return builder;
}

DescriptorBuilder& write_timestamp(DescriptorBuilder& builder, std::size_t offset,
                                   std::int16_t year) {
  builder.le16(offset, 0x0000);
  builder.le16(offset + 2, static_cast<std::uint16_t>(year));
  builder.u8(offset + 4, 1);   // Month
  builder.u8(offset + 5, 1);   // Day
  builder.u8(offset + 6, 0);   // Hour
  builder.u8(offset + 7, 0);   // Minute
  builder.u8(offset + 8, 0);   // Second
  builder.u8(offset + 9, 0);   // Centiseconds
  builder.u8(offset + 10, 0);  // Hundreds of Microseconds
  builder.u8(offset + 11, 0);  // Microseconds
  return builder;
}

std::span<const std::byte> block_of(std::span<const std::byte> image, std::uint32_t lba) {
  return image.subspan(static_cast<std::size_t>(lba) * image::kLogicalBlockSize,
                       image::kLogicalBlockSize);
}

std::vector<std::byte> standard_image() {
  return image::ImageBuilder{}.with_unknown_descriptor().build();
}

Result<std::unique_ptr<Descriptor>> parse_block(std::span<const std::byte> image,
                                                std::uint32_t lba) {
  return DescriptorFactory::parse(block_of(image, lba), lba);
}

template <typename T>
const T* as(const std::unique_ptr<Descriptor>* parsed) {
  if (parsed == nullptr) {
    return nullptr;
  }
  return dynamic_cast<const T*>(parsed->get());
}

class CountingVisitor final : public DescriptorVisitor {
 public:
  void visit(const PrimaryVolumeDescriptor& /*descriptor*/) override { ++primary; }
  void visit(const AnchorVolumeDescriptorPointer& /*descriptor*/) override { ++anchor; }
  void visit(const VolumeDescriptorPointer& /*descriptor*/) override { ++pointer; }
  void visit(const ImplementationUseVolumeDescriptor& /*descriptor*/) override {
    ++implementation_use;
  }
  void visit(const PartitionDescriptor& /*descriptor*/) override { ++partition; }
  void visit(const LogicalVolumeDescriptor& /*descriptor*/) override { ++logical_volume; }
  void visit(const UnallocatedSpaceDescriptor& /*descriptor*/) override { ++unallocated; }
  void visit(const TerminatingDescriptor& /*descriptor*/) override { ++terminating; }
  void visit(const LogicalVolumeIntegrityDescriptor& /*descriptor*/) override { ++integrity; }
  void visit(const UnknownDescriptor& /*descriptor*/) override { ++unknown; }
  void visit(const FileSetDescriptor& /*descriptor*/) override { ++file_set; }
  void visit(const FileIdentifierDescriptor& /*descriptor*/) override { ++file_identifier; }
  void visit(const AllocationExtentDescriptor& /*descriptor*/) override { ++allocation_extent; }
  void visit(const IndirectEntry& /*descriptor*/) override { ++indirect_entry; }
  void visit(const TerminalEntry& /*descriptor*/) override { ++terminal_entry; }
  void visit(const FileEntry& /*descriptor*/) override { ++file_entry; }
  void visit(const ExtendedAttributeHeaderDescriptor& /*descriptor*/) override {
    ++extended_attribute_header;
  }
  void visit(const UnallocatedSpaceEntry& /*descriptor*/) override { ++unallocated_space_entry; }
  void visit(const SpaceBitmapDescriptor& /*descriptor*/) override { ++space_bitmap; }
  void visit(const PartitionIntegrityEntry& /*descriptor*/) override { ++partition_integrity; }
  void visit(const ExtendedFileEntry& /*descriptor*/) override { ++extended_file_entry; }

  int primary = 0;
  int anchor = 0;
  int pointer = 0;
  int implementation_use = 0;
  int partition = 0;
  int logical_volume = 0;
  int unallocated = 0;
  int terminating = 0;
  int integrity = 0;
  int unknown = 0;
  int file_set = 0;
  int file_identifier = 0;
  int allocation_extent = 0;
  int indirect_entry = 0;
  int terminal_entry = 0;
  int file_entry = 0;
  int extended_attribute_header = 0;
  int unallocated_space_entry = 0;
  int space_bitmap = 0;
  int partition_integrity = 0;
  int extended_file_entry = 0;
};

// TU-16-01
TEST(DescriptorFactoryTest, ParsesValidPrimaryVolumeTag) {
  const std::vector<std::byte> raw = primary_volume().build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_NE(as<PrimaryVolumeDescriptor>(parsed), nullptr);
  EXPECT_EQ((*parsed)->tag_identifier(), PrimaryVolumeDescriptor::kTagId);
  EXPECT_EQ((*parsed)->tag().tag_location, kTestLba);
  EXPECT_EQ((*parsed)->tag().serial_number, 1);
}

// TU-16-02
TEST(DescriptorFactoryTest, RejectsBufferShorterThanTheTag) {
  const std::vector<std::byte> raw(kTagSize - 1, std::byte{0});

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-03
TEST(DescriptorFactoryTest, RejectsBadTagChecksum) {
  const std::vector<std::byte> raw = primary_volume().corrupt_checksum().build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagChecksum);
}

// TU-16-04
TEST(DescriptorFactoryTest, RejectsBadDescriptorCrc) {
  const std::vector<std::byte> raw = primary_volume().corrupt_crc().build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagCrc);
}

// TU-16-05
TEST(DescriptorFactoryTest, RejectsCrcLengthBeyondTheBuffer) {
  const std::vector<std::byte> raw = primary_volume().crc_length(600).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-06
TEST(DescriptorFactoryTest, SkipsCrcVerificationWhenCrcLengthIsZero) {
  // CRC を崩したうえで長さ 0 にする。検証されていれば落ちる。
  const std::vector<std::byte> raw = primary_volume().crc_length(0).corrupt_crc().build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ((*parsed)->tag().descriptor_crc_length, 0);
}

// TU-16-07
TEST(DescriptorFactoryTest, RejectsTagLocationMismatch) {
  const std::vector<std::byte> raw = primary_volume().build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, 999);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTagLocationMismatch);
  ASSERT_TRUE(error->lba.has_value());
  EXPECT_EQ(*error->lba, 999U);
}

// TU-16-08
TEST(DescriptorFactoryTest, AcceptsDescriptorVersionTwo) {
  const std::vector<std::byte> raw = primary_volume().version(2).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ((*parsed)->tag().descriptor_version, 2U);
}

// TU-16-09
TEST(DescriptorFactoryTest, AcceptsDescriptorVersionThree) {
  const std::vector<std::byte> raw = primary_volume().version(3).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ((*parsed)->tag().descriptor_version, 3U);
}

// TU-16-10
TEST(DescriptorFactoryTest, RejectsDescriptorVersionOne) {
  const std::vector<std::byte> raw = primary_volume().version(1).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-26
TEST(DescriptorFactoryTest, RejectsDescriptorVersionFour) {
  const std::vector<std::byte> raw = primary_volume().version(4).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-11
TEST(DescriptorFactoryTest, ParsesPrimaryVolumeDescriptorFields) {
  const std::vector<std::byte> image = standard_image();

  const Result<std::unique_ptr<Descriptor>> result =
      parse_block(image, image::ImageBuilder::main_vds_lba_of(0));

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<PrimaryVolumeDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->volume_descriptor_sequence_number, 1U);
  EXPECT_EQ(descriptor->primary_volume_descriptor_number, 0U);
  EXPECT_EQ(descriptor->volume_identifier, "RURIFS TEST");
  EXPECT_EQ(descriptor->volume_sequence_number, 1);
  EXPECT_EQ(descriptor->maximum_volume_sequence_number, 1);
  EXPECT_EQ(descriptor->volume_set_identifier.size(), 128U);
  EXPECT_EQ(descriptor->application_id.identifier_string(), "*rurifs test");
  EXPECT_EQ(descriptor->implementation_id.identifier_string(), "*rurifs test");
  EXPECT_EQ(descriptor->recording_time.year, 2026);
  EXPECT_EQ(descriptor->recording_time.month, 8);
  EXPECT_EQ(descriptor->recording_time.day, 15);
}

// TU-16-12
TEST(DescriptorFactoryTest, ParsesAnchorVolumeDescriptorPointerFields) {
  const std::vector<std::byte> image = standard_image();

  const Result<std::unique_ptr<Descriptor>> result = parse_block(image, image::kDefaultAnchorLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<AnchorVolumeDescriptorPointer>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->tag_identifier(), AnchorVolumeDescriptorPointer::kTagId);
  EXPECT_EQ(descriptor->main_vds.location, image::kMainVdsLba);
  EXPECT_EQ(descriptor->reserve_vds.location, image::kReserveVdsLba);
  EXPECT_EQ(descriptor->main_vds.length, image::kVdsBlocks * image::kLogicalBlockSize);
}

// TU-16-13
TEST(DescriptorFactoryTest, ParsesVolumeDescriptorPointerFields) {
  // `ImageBuilder` は VDP を置かない（健全なイメージには現れない）ため手で組む。
  DescriptorBuilder builder{VolumeDescriptorPointer::kTagId, kTestLba, 512};
  builder.le32(16, 7);      // Volume Descriptor Sequence Number
  builder.le32(20, 32768);  // Next VDS: 長さ (バイト)
  builder.le32(24, 96);     // Next VDS: 位置 (LBA)
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<VolumeDescriptorPointer>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->tag_identifier(), VolumeDescriptorPointer::kTagId);
  EXPECT_EQ(descriptor->volume_descriptor_sequence_number, 7U);
  EXPECT_EQ(descriptor->next_vds.length, 32768U);
  EXPECT_EQ(descriptor->next_vds.location, 96U);
}

// TU-16-14
TEST(DescriptorFactoryTest, ParsesImplementationUseVolumeDescriptorFields) {
  const std::vector<std::byte> image = standard_image();

  const Result<std::unique_ptr<Descriptor>> result =
      parse_block(image, image::ImageBuilder::main_vds_lba_of(1));

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<ImplementationUseVolumeDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->volume_descriptor_sequence_number, 2U);
  EXPECT_EQ(descriptor->implementation_id.identifier_string(), "*UDF LV Info");
  EXPECT_EQ(descriptor->logical_volume_identifier, "RURIFS LOGICAL VOLUME");
}

// TU-16-15
TEST(DescriptorFactoryTest, ParsesPartitionDescriptorFields) {
  const std::vector<std::byte> image = standard_image();

  const Result<std::unique_ptr<Descriptor>> result =
      parse_block(image, image::ImageBuilder::main_vds_lba_of(2));

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<PartitionDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->volume_descriptor_sequence_number, 3U);
  EXPECT_EQ(descriptor->partition_flags, 1);
  EXPECT_EQ(descriptor->partition_number, 0);
  EXPECT_EQ(descriptor->partition_contents.identifier_string(), "+NSR03");
  EXPECT_EQ(descriptor->access_type, 1U);
  EXPECT_EQ(descriptor->starting_location, image::kPartitionStartLba);
  EXPECT_EQ(descriptor->length, image::kDefaultTotalBlocks - image::kPartitionStartLba);
  EXPECT_EQ(descriptor->implementation_id.identifier_string(), "*rurifs test");
}

// TU-16-16
TEST(DescriptorFactoryTest, ParsesLogicalVolumeDescriptorFields) {
  const std::vector<std::byte> image = standard_image();

  const Result<std::unique_ptr<Descriptor>> result =
      parse_block(image, image::ImageBuilder::main_vds_lba_of(3));

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<LogicalVolumeDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->volume_descriptor_sequence_number, 4U);
  EXPECT_EQ(descriptor->logical_volume_identifier, "RURIFS LOGICAL VOLUME");
  EXPECT_EQ(descriptor->logical_block_size, image::kLogicalBlockSize);
  EXPECT_EQ(descriptor->domain_id.identifier_string(), "*OSTA UDF Compliant");
  EXPECT_EQ(descriptor->file_set_location.logical_block_number, 0U);
  EXPECT_EQ(descriptor->file_set_location.partition_reference_number, 1);
  EXPECT_EQ(descriptor->map_table_length, 70U);
  EXPECT_EQ(descriptor->number_of_partition_maps, 2U);
  EXPECT_EQ(descriptor->integrity_sequence.location, image::kLvidLba);

  ASSERT_EQ(descriptor->partition_maps.size(), 2U);
  EXPECT_EQ(descriptor->partition_maps[0].type, 1);
  EXPECT_EQ(descriptor->partition_maps[0].length, 6);
  EXPECT_EQ(descriptor->partition_maps[0].volume_sequence_number, 1);
  EXPECT_EQ(descriptor->partition_maps[0].partition_number, 0);
}

// TU-16-17
TEST(DescriptorFactoryTest, ParsesUnallocatedSpaceDescriptorFields) {
  const std::vector<std::byte> image = standard_image();

  const Result<std::unique_ptr<Descriptor>> result =
      parse_block(image, image::ImageBuilder::main_vds_lba_of(4));

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<UnallocatedSpaceDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->volume_descriptor_sequence_number, 5U);
  EXPECT_EQ(descriptor->number_of_allocation_descriptors, 1U);
  ASSERT_EQ(descriptor->allocation_descriptors.size(), 1U);
  EXPECT_EQ(descriptor->allocation_descriptors[0].location, image::kDefaultTotalBlocks - 1);
}

// TU-16-18
TEST(DescriptorFactoryTest, ParsesTerminatingDescriptor) {
  const std::vector<std::byte> image = standard_image();

  // 未知 descriptor を挟むので TD は 6 番目に置かれる。
  const Result<std::unique_ptr<Descriptor>> result =
      parse_block(image, image::ImageBuilder::main_vds_lba_of(6));

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_NE(as<TerminatingDescriptor>(parsed), nullptr);
  EXPECT_EQ((*parsed)->tag_identifier(), TerminatingDescriptor::kTagId);
}

// TU-16-19
TEST(DescriptorFactoryTest, ParsesLogicalVolumeIntegrityDescriptorFields) {
  const std::vector<std::byte> image = standard_image();

  const Result<std::unique_ptr<Descriptor>> result = parse_block(image, image::kLvidLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<LogicalVolumeIntegrityDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->tag_identifier(), LogicalVolumeIntegrityDescriptor::kTagId);
  EXPECT_EQ(descriptor->integrity_type, LogicalVolumeIntegrityDescriptor::kIntegrityTypeClose);
  EXPECT_EQ(descriptor->next_unique_id, image::kDefaultNextUniqueId);
  EXPECT_EQ(descriptor->number_of_partitions, 2U);
  EXPECT_EQ(descriptor->length_of_implementation_use, 46U);
  ASSERT_EQ(descriptor->free_space_table.size(), 2U);
  EXPECT_EQ(descriptor->free_space_table[0], 0U);
  EXPECT_EQ(descriptor->free_space_table[1], 0U);
  ASSERT_EQ(descriptor->size_table.size(), 2U);
  EXPECT_EQ(descriptor->size_table[0], image::kDefaultTotalBlocks - image::kPartitionStartLba);
  EXPECT_EQ(descriptor->size_table[1], 0U);
  EXPECT_TRUE(descriptor->has_implementation_use);
  EXPECT_EQ(descriptor->implementation_id.identifier_string(), "*rurifs test");
  EXPECT_EQ(descriptor->file_count, 0U);
  EXPECT_EQ(descriptor->directory_count, 1U);
  EXPECT_EQ(descriptor->minimum_read_revision, 0x250);
  EXPECT_EQ(descriptor->maximum_write_revision, 0x260);
  EXPECT_EQ(descriptor->recording_time.year, 2026);
}

// TU-16-75
TEST(DescriptorFactoryTest, ReturnsUnknownDescriptorForUnassignedTagId) {
  // Tag 300 は ECMA-167/UDF のどの descriptor にも割り当てられていない
  // （M2-b で Tag 256〜266 まで対応済みになったため、261 は使えない）。
  DescriptorBuilder builder{300, kTestLba, 512};
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(as<UnknownDescriptor>(parsed), nullptr);
  EXPECT_EQ((*parsed)->tag_identifier(), 300);
}

// TU-16-21
TEST(DescriptorFactoryTest, ReturnsUnknownDescriptorForTagIdZero) {
  DescriptorBuilder builder{0, kTestLba, 512};
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(as<UnknownDescriptor>(parsed), nullptr);
  EXPECT_EQ((*parsed)->tag_identifier(), 0);
}

// TU-16-22
TEST(DescriptorFactoryTest, RejectsPrimaryVolumeDescriptorTruncatedInTheBody) {
  // CRC 長 0 で CRC 検証を飛ばし、本体が切れていることだけを見る。
  const std::vector<std::byte> raw = primary_volume(56).crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-23
TEST(DescriptorFactoryTest, RejectsLogicalVolumeWhosePartitionMapsRunPastTheEnd) {
  // 2 件を宣言しながら 1 件分 (6 バイト) しか置かない。
  DescriptorBuilder builder = logical_volume(446, 2);
  builder.le32(264, 12);  // Map Table Length
  builder.u8(440, 1).u8(441, 6);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-24
TEST(DescriptorFactoryTest, RejectsLogicalVolumeWithTooManyPartitionMaps) {
  const std::uint32_t declared = LogicalVolumeDescriptor::kMaxPartitionMaps + 1;
  const std::vector<std::byte> raw = logical_volume(446, declared).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-27
TEST(DescriptorFactoryTest, RejectsPartitionMapShorterThanItsHeader) {
  DescriptorBuilder builder = logical_volume(446, 1);
  builder.u8(440, 1).u8(441, 1);  // Length 1 では次のマップへ進めない
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-28
TEST(DescriptorFactoryTest, ParsesTypeTwoPartitionMap) {
  DescriptorBuilder builder = logical_volume(504, 1);
  builder.le32(264, 64);
  builder.u8(440, 2).u8(441, 64);
  builder.entity_id(444, "*UDF Sparable Partition");
  builder.le16(476, 1);  // Volume Sequence Number
  builder.le16(478, 3);  // Partition Number
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<LogicalVolumeDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  ASSERT_EQ(descriptor->partition_maps.size(), 1U);
  EXPECT_EQ(descriptor->partition_maps[0].type, 2);
  EXPECT_EQ(descriptor->partition_maps[0].partition_type_id.identifier_string(),
            "*UDF Sparable Partition");
  EXPECT_EQ(descriptor->partition_maps[0].volume_sequence_number, 1);
  EXPECT_EQ(descriptor->partition_maps[0].partition_number, 3);
}

DescriptorBuilder sparable_volume(std::size_t total_size, std::uint8_t map_length,
                                  std::uint8_t table_count) {
  DescriptorBuilder builder = logical_volume(total_size, 1);
  builder.le32(264, map_length);  // Map Table Length
  builder.u8(440, 2).u8(441, map_length);
  builder.entity_id(444, "*UDF Sparable Partition");
  builder.le16(476, 1);  // Volume Sequence Number
  builder.le16(478, 3);  // Partition Number
  builder.le16(480, 32);
  builder.u8(482, table_count);
  builder.le32(484, 2048);
  return builder;
}

// TU-16-45
TEST(DescriptorFactoryTest, RecordsASparableMapWithoutReadingItsFields) {
  // 長さ 64 と N_ST 4 を宣言し、位置の配列 (488〜503) が 490 バイトの descriptor を越える。
  DescriptorBuilder builder = sparable_volume(490, 64, 4);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<LogicalVolumeDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  ASSERT_EQ(descriptor->partition_maps.size(), 1U);
  EXPECT_EQ(descriptor->partition_maps[0].partition_type_id.identifier_string(),
            "*UDF Sparable Partition");
  EXPECT_EQ(descriptor->partition_maps[0].partition_number, 3);
}

// TU-16-29
TEST(DescriptorFactoryTest, KeepsPartitionMapWithUnknownType) {
  DescriptorBuilder builder = logical_volume(446, 1);
  builder.u8(440, 9).u8(441, 6);  // Type 9 は規格に存在しない
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<LogicalVolumeDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  ASSERT_EQ(descriptor->partition_maps.size(), 1U);
  EXPECT_EQ(descriptor->partition_maps[0].type, 9);
  EXPECT_EQ(descriptor->partition_maps[0].length, 6);
}

// TU-16-30
TEST(DescriptorFactoryTest, RejectsUnallocatedSpaceWithTooManyExtents) {
  DescriptorBuilder builder{UnallocatedSpaceDescriptor::kTagId, kTestLba, 32};
  builder.le32(20, UnallocatedSpaceDescriptor::kMaxAllocationDescriptors + 1);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-31
TEST(DescriptorFactoryTest, RejectsUnallocatedSpaceTruncatedInTheExtents) {
  // 2 件を宣言しながら 1 件分 (8 バイト) しか置かない。
  DescriptorBuilder builder{UnallocatedSpaceDescriptor::kTagId, kTestLba, 32};
  builder.le32(20, 2);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-32
TEST(DescriptorFactoryTest, RejectsLogicalVolumeIntegrityWithTooManyPartitions) {
  DescriptorBuilder builder{LogicalVolumeIntegrityDescriptor::kTagId, kTestLba, 134};
  builder.le32(72, LogicalVolumeIntegrityDescriptor::kMaxPartitions + 1);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-33
TEST(DescriptorFactoryTest, LeavesImplementationUseUnsetWhenItIsTooShort) {
  DescriptorBuilder builder{LogicalVolumeIntegrityDescriptor::kTagId, kTestLba, 134};
  builder.le32(72, 1);   // Number of Partitions
  builder.le32(76, 45);  // 46 に 1 足りない
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<LogicalVolumeIntegrityDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_FALSE(descriptor->has_implementation_use);
  EXPECT_EQ(descriptor->file_count, 0U);
}

// TU-16-34
TEST(DescriptorFactoryTest, RejectsLogicalVolumeIntegrityTruncatedInTheTables) {
  // partition 2 件分の表 (4 バイト × 2 × 2 = 16 バイト) を置く場所がない。
  DescriptorBuilder builder{LogicalVolumeIntegrityDescriptor::kTagId, kTestLba, 92};
  builder.le32(72, 2);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-35
TEST(DescriptorFactoryTest, PropagatesDstringDecodeFailure) {
  DescriptorBuilder builder = primary_volume();
  builder.u8(24, 7);       // 圧縮 ID 7 は規格外
  builder.u8(24 + 31, 5);  // dstring の長さバイト
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

//
// どの descriptor も、必須フィールドを読み切る前に本体が尽きたら
// `kTruncatedDescriptor` を返す。切り口は descriptor ごとに異なるため、
// 型ごとに 1 件ずつ確認する。CRC 長 0 で CRC 検証は飛ばす。

// TU-16-36
TEST(DescriptorFactoryTest, RejectsAnchorVolumeDescriptorPointerTruncatedInTheBody) {
  // Main VDS の extent_ad (8 バイト) までしか置かない。Reserve VDS で尽きる。
  const std::vector<std::byte> raw =
      DescriptorBuilder{AnchorVolumeDescriptorPointer::kTagId, kTestLba, 24}.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-37
TEST(DescriptorFactoryTest, RejectsVolumeDescriptorPointerTruncatedInTheBody) {
  // Volume Descriptor Sequence Number の後、Next VDS の途中で尽きる。
  const std::vector<std::byte> raw =
      DescriptorBuilder{VolumeDescriptorPointer::kTagId, kTestLba, 24}.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-38
TEST(DescriptorFactoryTest, RejectsImplementationUseVolumeTruncatedInTheBody) {
  // Logical Volume Identifier (オフセット 116 から 128 バイト) が入らない。
  const std::vector<std::byte> raw =
      DescriptorBuilder{ImplementationUseVolumeDescriptor::kTagId, kTestLba, 200}
          .crc_length(0)
          .build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-39
TEST(DescriptorFactoryTest, RejectsPartitionDescriptorTruncatedInTheBody) {
  // Implementation Identifier (オフセット 196 から 32 バイト) が入らない。
  const std::vector<std::byte> raw =
      DescriptorBuilder{PartitionDescriptor::kTagId, kTestLba, 200}.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-40
TEST(DescriptorFactoryTest, RejectsLogicalVolumeTruncatedBeforeTheIntegritySequence) {
  // Integrity Sequence Extent (オフセット 432 から 8 バイト) が入らない。
  // Partition Map の手前で尽きるため、マップの読み出しには進まない。
  const std::vector<std::byte> raw =
      DescriptorBuilder{LogicalVolumeDescriptor::kTagId, kTestLba, 400}.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-41
TEST(DescriptorFactoryTest, RejectsUnallocatedSpaceTruncatedInItsHeader) {
  // Number of Allocation Descriptors (オフセット 20 から 4 バイト) が入らない。
  const std::vector<std::byte> raw =
      DescriptorBuilder{UnallocatedSpaceDescriptor::kTagId, kTestLba, 20}.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-42
TEST(DescriptorFactoryTest, RejectsLogicalVolumeIntegrityTruncatedInItsHeader) {
  // Length of Implementation Use (オフセット 76 から 4 バイト) が入らない。
  const std::vector<std::byte> raw =
      DescriptorBuilder{LogicalVolumeIntegrityDescriptor::kTagId, kTestLba, 76}
          .crc_length(0)
          .build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-44
TEST(DescriptorFactoryTest, RejectsLogicalVolumeIntegrityTruncatedAtItsNextUniqueId) {
  // Next Unique Id (オフセット 40 から 8 バイト) が入らない。
  // 8 バイト読みが失敗する唯一の経路であり、他の descriptor では通らない。
  const std::vector<std::byte> raw =
      DescriptorBuilder{LogicalVolumeIntegrityDescriptor::kTagId, kTestLba, 44}
          .crc_length(0)
          .build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-25
TEST(DescriptorTest, AcceptDispatchesToTheMatchingVisitOverload) {
  const std::vector<std::byte> image = standard_image();
  CountingVisitor visitor;

  const auto accept_block = [&image, &visitor](std::uint32_t lba) {
    const Result<std::unique_ptr<Descriptor>> result = parse_block(image, lba);
    const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
    ASSERT_NE(parsed, nullptr) << "lba " << lba;
    (*parsed)->accept(visitor);
  };

  accept_block(image::ImageBuilder::main_vds_lba_of(0));  // PVD
  accept_block(image::ImageBuilder::main_vds_lba_of(1));  // IUVD
  accept_block(image::ImageBuilder::main_vds_lba_of(2));  // PD
  accept_block(image::ImageBuilder::main_vds_lba_of(3));  // LVD
  accept_block(image::ImageBuilder::main_vds_lba_of(4));  // USD
  accept_block(image::ImageBuilder::main_vds_lba_of(5));  // 未知 Tag Id
  accept_block(image::ImageBuilder::main_vds_lba_of(6));  // TD
  accept_block(image::kDefaultAnchorLba);                 // AVDP
  accept_block(image::kLvidLba);                          // LVID

  // VDP だけは健全なイメージに現れないので手で組む。
  const std::vector<std::byte> pointer =
      DescriptorBuilder{VolumeDescriptorPointer::kTagId, kTestLba, 512}.build();
  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(pointer, kTestLba);
  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  (*parsed)->accept(visitor);

  EXPECT_EQ(visitor.primary, 1);
  EXPECT_EQ(visitor.anchor, 1);
  EXPECT_EQ(visitor.pointer, 1);
  EXPECT_EQ(visitor.implementation_use, 1);
  EXPECT_EQ(visitor.partition, 1);
  EXPECT_EQ(visitor.logical_volume, 1);
  EXPECT_EQ(visitor.unallocated, 1);
  EXPECT_EQ(visitor.terminating, 1);
  EXPECT_EQ(visitor.integrity, 1);
  EXPECT_EQ(visitor.unknown, 1);
}

// TU-16-43
TEST(DescriptorTest, DestroysAVisitorThroughTheBasePointer) {
  // 訪問者は基底の参照で受け渡す。基底ポインタで破棄しても派生の解体子が
  // 走ることを確かめる（`DescriptorVisitor` の解体子が仮想であることの確認）。
  std::unique_ptr<DescriptorVisitor> visitor = std::make_unique<CountingVisitor>();

  const std::vector<std::byte> image = standard_image();
  const Result<std::unique_ptr<Descriptor>> result =
      parse_block(image, image::ImageBuilder::main_vds_lba_of(0));
  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  (*parsed)->accept(*visitor);

  const auto* counting = dynamic_cast<const CountingVisitor*>(visitor.get());
  ASSERT_NE(counting, nullptr);
  EXPECT_EQ(counting->primary, 1);

  visitor.reset();
  EXPECT_EQ(visitor.get(), nullptr);
}

// TU-16-50
TEST(DescriptorFactoryTest, ParsesFileSetDescriptorFields) {
  DescriptorBuilder builder{FileSetDescriptor::kTagId, kTestLba, 512};
  write_timestamp(builder, 16, 2026);
  builder.le32(40, 7);  // File Set Number
  builder.le32(44, 1);  // File Set Descriptor Number
  builder.raw(112, image::encode_dstring("RURIFS LOGICAL VOLUME", 128));
  builder.raw(304, image::encode_dstring("RURIFS FILE SET", 32));
  write_long_ad(builder, 400, 32, 0);  // Root Directory ICB
  builder.entity_id(416, "*OSTA UDF Compliant");
  write_long_ad(builder, 464, 0, 1);  // System Stream Directory ICB
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<FileSetDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->recording_time.year, 2026);
  EXPECT_EQ(descriptor->file_set_number, 7U);
  EXPECT_EQ(descriptor->file_set_descriptor_number, 1U);
  EXPECT_EQ(descriptor->logical_volume_identifier, "RURIFS LOGICAL VOLUME");
  EXPECT_EQ(descriptor->file_set_identifier, "RURIFS FILE SET");
  EXPECT_EQ(descriptor->root_directory_icb.logical_block_number, 32U);
  EXPECT_EQ(descriptor->domain_id.identifier_string(), "*OSTA UDF Compliant");
  EXPECT_EQ(descriptor->system_stream_directory_icb.partition_reference_number, 1U);
}

// TU-16-51
TEST(DescriptorFactoryTest, RejectsFileSetDescriptorTruncatedInTheBody) {
  DescriptorBuilder builder{FileSetDescriptor::kTagId, kTestLba, 405};
  write_timestamp(builder, 16, 2026);
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-52
TEST(DescriptorFactoryTest, ParsesFileIdentifierDescriptorFields) {
  const std::vector<std::byte> name = image::encode_cs0("child.txt");
  DescriptorBuilder builder{FileIdentifierDescriptor::kTagId, kTestLba, 48};
  builder.le16(16, 1);  // File Version Number
  builder.u8(18, FileIdentifierDescriptor::kCharacteristicDirectory);
  builder.u8(19, static_cast<std::uint8_t>(name.size()));  // L_FI
  write_long_ad(builder, 20, 99, 0);                       // ICB
  builder.le16(36, 0);                                     // L_IU
  builder.raw(38, name);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<FileIdentifierDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->file_version_number, 1U);
  EXPECT_EQ(descriptor->icb.logical_block_number, 99U);
  EXPECT_EQ(descriptor->file_identifier, "child.txt");
  EXPECT_TRUE(descriptor->is_directory());
  EXPECT_FALSE(descriptor->is_deleted());
  EXPECT_FALSE(descriptor->is_parent());
}

// TU-16-53
TEST(DescriptorFactoryTest, RejectsFileIdentifierDescriptorTruncatedInTheBody) {
  const std::vector<std::byte> name = image::encode_cs0("child.txt");
  DescriptorBuilder builder{FileIdentifierDescriptor::kTagId, kTestLba, 40};
  builder.u8(19, static_cast<std::uint8_t>(name.size()));  // L_FI = 10 だが本体は 2 バイトしかない
  write_long_ad(builder, 20, 99, 0);
  builder.le16(36, 0);
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-54
TEST(DescriptorFactoryTest, ParsesAllocationExtentDescriptorFields) {
  DescriptorBuilder builder{AllocationExtentDescriptor::kTagId, kTestLba, 32};
  builder.le32(16, 10);  // Previous Allocation Extent Location
  builder.le32(20, 8);   // Length of Allocation Descriptors
  for (std::size_t index = 0; index < 8; ++index) {
    builder.u8(24 + index, static_cast<std::uint8_t>(index + 1));
  }
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<AllocationExtentDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->previous_allocation_extent_location, 10U);
  ASSERT_EQ(descriptor->allocation_descriptors.size(), 8U);
  EXPECT_EQ(descriptor->allocation_descriptors[0], std::byte{1});
  EXPECT_EQ(descriptor->allocation_descriptors[7], std::byte{8});
}

// TU-16-55
TEST(DescriptorFactoryTest, RejectsAllocationExtentDescriptorTruncatedInTheBody) {
  DescriptorBuilder builder{AllocationExtentDescriptor::kTagId, kTestLba, 28};
  builder.le32(20, 8);  // 8 バイトを宣言するが本体は 4 バイトしかない
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-56
TEST(DescriptorFactoryTest, ParsesIndirectEntryFields) {
  DescriptorBuilder builder{IndirectEntry::kTagId, kTestLba, 52};
  write_icb_tag(builder, 16, 0, 1);  // File Type 0 (unspecified), Flags=1 (long_ad)
  write_long_ad(builder, 36, 77, 0);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<IndirectEntry>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->icb_tag.flags, 1U);
  EXPECT_EQ(descriptor->indirect_icb.logical_block_number, 77U);
}

// TU-16-57
TEST(DescriptorFactoryTest, RejectsIndirectEntryTruncatedInTheBody) {
  DescriptorBuilder builder{IndirectEntry::kTagId, kTestLba, 40};
  write_icb_tag(builder, 16, 0, 1);
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-58
TEST(DescriptorFactoryTest, ParsesTerminalEntryFields) {
  DescriptorBuilder builder{TerminalEntry::kTagId, kTestLba, 36};
  write_icb_tag(builder, 16, 4, 0);  // File Type 4 (directory)
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<TerminalEntry>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->icb_tag.file_type, 4U);
}

// TU-16-59
TEST(DescriptorFactoryTest, RejectsTerminalEntryTruncatedInTheBody) {
  // ICB Tag は 20 バイト (16..36) だが、本体は 30 バイトしかない。
  // `write_icb_tag()` を使うと書き込み自体がバッファ長を超えるため使わない。
  DescriptorBuilder builder{TerminalEntry::kTagId, kTestLba, 30};
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-60
TEST(DescriptorFactoryTest, ParsesFileEntryFields) {
  DescriptorBuilder builder{FileEntry::kTagId, kTestLba, 184};
  write_icb_tag(builder, 16, 5, 3);  // File Type 5 (directory), Flags=3 (immediate allocation)
  builder.le64(56, 1000000000ULL);   // Information Length
  builder.le64(64, 42);              // Logical Blocks Recorded
  builder.le64(160, 9001);           // Unique Id
  builder.le32(168, 0);              // L_EA
  builder.le32(172, 8);              // L_AD
  for (std::size_t index = 0; index < 8; ++index) {
    builder.u8(176 + index, static_cast<std::uint8_t>(index + 1));
  }
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<FileEntry>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->icb_tag.file_type, 5U);
  EXPECT_EQ(descriptor->information_length, 1000000000ULL);
  EXPECT_EQ(descriptor->logical_blocks_recorded, 42U);
  EXPECT_EQ(descriptor->unique_id, 9001U);
  ASSERT_EQ(descriptor->allocation_descriptors_or_embedded_data.size(), 8U);
  EXPECT_EQ(descriptor->allocation_descriptors_or_embedded_data[0], std::byte{1});
}

// TU-16-61
TEST(DescriptorFactoryTest, RejectsFileEntryTruncatedInTheBody) {
  DescriptorBuilder builder{FileEntry::kTagId, kTestLba, 180};
  builder.le32(168, 0);  // L_EA
  builder.le32(172, 8);  // L_AD だが本体は 4 バイトしかない
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-62
TEST(DescriptorFactoryTest, ParsesExtendedAttributeHeaderDescriptorFields) {
  DescriptorBuilder builder{ExtendedAttributeHeaderDescriptor::kTagId, kTestLba, 24};
  builder.le32(16, 10);
  builder.le32(20, 20);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<ExtendedAttributeHeaderDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->implementation_attributes_location, 10U);
  EXPECT_EQ(descriptor->application_attributes_location, 20U);
}

// TU-16-63
TEST(DescriptorFactoryTest, RejectsExtendedAttributeHeaderDescriptorTruncatedInTheBody) {
  DescriptorBuilder builder{ExtendedAttributeHeaderDescriptor::kTagId, kTestLba, 22};
  builder.le32(16, 10);
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-64
TEST(DescriptorFactoryTest, ParsesUnallocatedSpaceEntryFields) {
  DescriptorBuilder builder{UnallocatedSpaceEntry::kTagId, kTestLba, 48};
  write_icb_tag(builder, 16, 0, 1);
  builder.le32(36, 8);  // Length of Allocation Descriptors
  for (std::size_t index = 0; index < 8; ++index) {
    builder.u8(40 + index, static_cast<std::uint8_t>(index + 1));
  }
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<UnallocatedSpaceEntry>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->icb_tag.flags, 1U);
  ASSERT_EQ(descriptor->allocation_descriptors.size(), 8U);
  EXPECT_EQ(descriptor->allocation_descriptors[7], std::byte{8});
}

// TU-16-65
TEST(DescriptorFactoryTest, RejectsUnallocatedSpaceEntryTruncatedInTheBody) {
  DescriptorBuilder builder{UnallocatedSpaceEntry::kTagId, kTestLba, 44};
  builder.le32(36, 8);  // 8 バイトを宣言するが本体は 4 バイトしかない
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-66
TEST(DescriptorFactoryTest, RejectsUnallocatedSpaceEntryWithTooManyAllocationDescriptorBytes) {
  DescriptorBuilder builder{UnallocatedSpaceEntry::kTagId, kTestLba, 40};
  builder.le32(36, UnallocatedSpaceEntry::kMaxAllocationDescriptorsBytes + 1);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-67
TEST(DescriptorFactoryTest, ParsesSpaceBitmapDescriptorFields) {
  DescriptorBuilder builder{SpaceBitmapDescriptor::kTagId, kTestLba, 32};
  builder.le32(16, 64);  // Number of Bits
  builder.le32(20, 8);   // Number of Bytes
  for (std::size_t index = 0; index < 8; ++index) {
    builder.u8(24 + index, static_cast<std::uint8_t>(0xF0 + index));
  }
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<SpaceBitmapDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->number_of_bits, 64U);
  EXPECT_EQ(descriptor->number_of_bytes, 8U);
  ASSERT_EQ(descriptor->bitmap.size(), 8U);
  EXPECT_EQ(descriptor->bitmap[0], std::byte{0xF0});
}

// TU-16-68
TEST(DescriptorFactoryTest, RejectsSpaceBitmapDescriptorTruncatedInTheBody) {
  DescriptorBuilder builder{SpaceBitmapDescriptor::kTagId, kTestLba, 28};
  builder.le32(20, 8);  // 8 バイトを宣言するが本体は 4 バイトしかない
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-69
TEST(DescriptorFactoryTest, RejectsSpaceBitmapDescriptorWithTooManyBitmapBytes) {
  DescriptorBuilder builder{SpaceBitmapDescriptor::kTagId, kTestLba, 24};
  builder.le32(20, SpaceBitmapDescriptor::kMaxBitmapBytes + 1);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-70
TEST(DescriptorFactoryTest, ParsesPartitionIntegrityEntryFields) {
  DescriptorBuilder builder{PartitionIntegrityEntry::kTagId, kTestLba, 256};
  write_icb_tag(builder, 16, 0, 0);
  write_timestamp(builder, 36, 2026);
  builder.u8(48, PartitionIntegrityEntry::kIntegrityTypeClean);
  builder.entity_id(224, "*rurifs test");
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<PartitionIntegrityEntry>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->integrity_type, PartitionIntegrityEntry::kIntegrityTypeClean);
  EXPECT_EQ(descriptor->implementation_id.identifier_string(), "*rurifs test");
  EXPECT_EQ(descriptor->recording_time.year, 2026);
}

// TU-16-71
TEST(DescriptorFactoryTest, RejectsPartitionIntegrityEntryTruncatedInTheBody) {
  DescriptorBuilder builder{PartitionIntegrityEntry::kTagId, kTestLba, 230};
  write_icb_tag(builder, 16, 0, 0);
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-72
TEST(DescriptorFactoryTest, ParsesExtendedFileEntryFields) {
  DescriptorBuilder builder{ExtendedFileEntry::kTagId, kTestLba, 224};
  write_icb_tag(builder, 16, 5, 3);
  builder.le64(64, 123456789);          // Object Size
  write_timestamp(builder, 104, 2020);  // Creation Date and Time
  write_long_ad(builder, 152, 55, 0);   // Stream Directory ICB
  builder.le32(208, 0);                 // L_EA
  builder.le32(212, 8);                 // L_AD
  for (std::size_t index = 0; index < 8; ++index) {
    builder.u8(216 + index, static_cast<std::uint8_t>(index + 1));
  }
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<ExtendedFileEntry>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->object_size, 123456789U);
  EXPECT_EQ(descriptor->creation_time.year, 2020);
  EXPECT_EQ(descriptor->stream_directory_icb.logical_block_number, 55U);
  ASSERT_EQ(descriptor->allocation_descriptors_or_embedded_data.size(), 8U);
  EXPECT_EQ(descriptor->allocation_descriptors_or_embedded_data[0], std::byte{1});
}

// TU-16-73
TEST(DescriptorFactoryTest, RejectsExtendedFileEntryTruncatedInTheBody) {
  DescriptorBuilder builder{ExtendedFileEntry::kTagId, kTestLba, 220};
  builder.le32(208, 0);  // L_EA
  builder.le32(212, 8);  // L_AD だが本体は 4 バイトしかない
  const std::vector<std::byte> raw = builder.crc_length(0).build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-74
TEST(DescriptorFactoryTest, NewDescriptorTypesGoThroughTagVerification) {
  // Tag 256〜266 も既存の verify_tag() 経路を通ることを、代表として File Set
  // Descriptor (256) で確認する。検証項目自体 (TU-16-02..10) は Tag Id に依存
  // しないため、11 種すべてを重複して確かめる必要はない。
  DescriptorBuilder builder{FileSetDescriptor::kTagId, kTestLba, 512};
  write_timestamp(builder, 16, 2026);
  const std::vector<std::byte> raw = builder.corrupt_checksum().build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagChecksum);
}

// `crc_length(0)` で CRC 検証を素通りさせ、長さの不足だけを効かせる。
// 本体側で尽きる経路 (TU-16-54 など) とは分岐が別であるため、両方を通す。
std::vector<std::byte> header_truncated(std::uint16_t tag_id, std::size_t total_size) {
  DescriptorBuilder builder{tag_id, kTestLba, total_size};
  return builder.crc_length(0).build();
}

// TU-16-76
TEST(DescriptorFactoryTest, RejectsFileIdentifierDescriptorTruncatedInTheHeader) {
  // 固定長ヘッダは 38 バイト目まで届く。
  const std::vector<std::byte> raw = header_truncated(FileIdentifierDescriptor::kTagId, 30);

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-77
TEST(DescriptorFactoryTest, ParsesFileIdentifierDescriptorWithCompressionId254AsEmptyName) {
  DescriptorBuilder builder{FileIdentifierDescriptor::kTagId, kTestLba, 48};
  builder.u8(18, FileIdentifierDescriptor::kCharacteristicDeleted);
  builder.u8(19, 3);                  // L_FI = 3
  write_long_ad(builder, 20, 99, 0);  // ICB
  builder.le16(36, 0);                // L_IU
  builder.u8(38, 0xFE);               // 圧縮 ID 254
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<FileIdentifierDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  EXPECT_TRUE(descriptor->file_identifier.empty());
  EXPECT_TRUE(descriptor->is_deleted());
}

// TU-16-86
TEST(DescriptorFactoryTest, RejectsFileIdentifierDescriptorWithAnUnsupportedCs0CompressionId) {
  DescriptorBuilder builder{FileIdentifierDescriptor::kTagId, kTestLba, 48};
  builder.u8(19, 3);                  // L_FI = 3
  write_long_ad(builder, 20, 99, 0);  // ICB
  builder.le16(36, 0);                // L_IU
  builder.u8(38, 99);                 // 圧縮 ID 99。8/16/254/255 のいずれでもない
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-16-87
TEST(DescriptorFactoryTest, RecoverRecordLengthReturnsThePaddedLengthWhenTheTagIsValid) {
  DescriptorBuilder builder{FileIdentifierDescriptor::kTagId, kTestLba, 48};
  builder.u8(19, 3);                  // L_FI = 3
  write_long_ad(builder, 20, 99, 0);  // ICB
  builder.le16(36, 0);                // L_IU
  builder.u8(38, 99);                 // 圧縮 ID 99。本体解析は失敗する
  const std::vector<std::byte> raw = builder.build();

  const std::optional<std::uint64_t> length =
      DescriptorFactory::recover_record_length(raw, kTestLba);

  // descriptor 本体は 48 - 16 = 32 バイト。4 バイト境界へ切り上げても変わらない。
  ASSERT_TRUE(length.has_value());
  EXPECT_EQ(*length, 48U);
}

// TU-16-88
TEST(DescriptorFactoryTest, RecoverRecordLengthReturnsNulloptWhenTheTagItselfIsInvalid) {
  DescriptorBuilder builder{FileIdentifierDescriptor::kTagId, kTestLba, 48};
  const std::vector<std::byte> raw = builder.corrupt_checksum().build();

  const std::optional<std::uint64_t> length =
      DescriptorFactory::recover_record_length(raw, kTestLba);

  EXPECT_FALSE(length.has_value());
}

// TU-16-89
TEST(DescriptorFactoryTest, RecoverRecordLengthIgnoresTheTagIdentifier) {
  DescriptorBuilder builder{TerminatingDescriptor::kTagId, kTestLba, 16};
  const std::vector<std::byte> raw = builder.build();

  const std::optional<std::uint64_t> length =
      DescriptorFactory::recover_record_length(raw, kTestLba);

  ASSERT_TRUE(length.has_value());
  EXPECT_EQ(*length, 16U);
}

// TU-16-78
TEST(DescriptorFactoryTest, RejectsAllocationExtentDescriptorTruncatedInTheHeader) {
  // 固定長ヘッダは 24 バイト目まで届く。
  const std::vector<std::byte> raw = header_truncated(AllocationExtentDescriptor::kTagId, 20);

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-79
TEST(DescriptorFactoryTest, RejectsFileEntryTruncatedInTheHeader) {
  // 固定長ヘッダは 176 バイト目まで届く。
  const std::vector<std::byte> raw = header_truncated(FileEntry::kTagId, 100);

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-80
TEST(DescriptorFactoryTest, RejectsUnallocatedSpaceEntryTruncatedInTheHeader) {
  // 固定長ヘッダは 40 バイト目まで届く。
  const std::vector<std::byte> raw = header_truncated(UnallocatedSpaceEntry::kTagId, 30);

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-81
TEST(DescriptorFactoryTest, RejectsSpaceBitmapDescriptorTruncatedInTheHeader) {
  // 固定長ヘッダは 24 バイト目まで届く。
  const std::vector<std::byte> raw = header_truncated(SpaceBitmapDescriptor::kTagId, 20);

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-82
TEST(DescriptorFactoryTest, RejectsExtendedFileEntryTruncatedInTheHeader) {
  // 固定長ヘッダは 216 バイト目まで届く。
  const std::vector<std::byte> raw = header_truncated(ExtendedFileEntry::kTagId, 100);

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

DescriptorBuilder metadata_volume(std::size_t total_size, std::uint8_t map_length) {
  DescriptorBuilder builder = logical_volume(total_size, 1);
  builder.le32(264, map_length);  // Map Table Length
  builder.u8(440, 2).u8(441, map_length);
  builder.entity_id(444, "*UDF Metadata Partition");
  builder.le16(476, 1);  // Volume Sequence Number
  builder.le16(478, 3);  // Partition Number
  return builder;
}

// TU-16-83
TEST(DescriptorFactoryTest, LeavesTheMetadataFieldsDefaultWhenTheMapIsTooShort) {
  // Flags は先頭から 58 バイト目にあり、長さ 58 のマップには収まらない。
  DescriptorBuilder builder = metadata_volume(498, 58);
  builder.le32(480, 100);  // Metadata File Location。読まれてはならない
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
  const auto* descriptor = as<LogicalVolumeDescriptor>(parsed);
  ASSERT_NE(descriptor, nullptr);
  ASSERT_EQ(descriptor->partition_maps.size(), 1U);
  const PartitionMapRecord& map = descriptor->partition_maps[0];
  EXPECT_EQ(map.metadata_file_location, 0U);
  EXPECT_EQ(map.metadata_allocation_unit_size, 0U);
  EXPECT_FALSE(map.metadata_duplicate_flag);
}

// TU-16-84
TEST(DescriptorFactoryTest, RejectsMetadataMapWhoseFieldsRunPastTheDescriptor) {
  // 長さ 64 を宣言するので Flags は絶対オフセット 498 にあるが、descriptor は
  // 498 バイトしかない。宣言された長さの検査は通り、読み出しで尽きる。
  DescriptorBuilder builder = metadata_volume(498, 64);
  const std::vector<std::byte> raw = builder.build();

  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-16-25 は M1 までの descriptor だけを訪問しており、ここで追加分を補う。
// TU-16-85
TEST(DescriptorFactoryTest, NewDescriptorTypesDispatchToTheVisitor) {
  CountingVisitor visitor;
  const auto accept_raw = [&visitor](const std::vector<std::byte>& raw, std::uint16_t tag_id) {
    const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);
    const std::unique_ptr<Descriptor>* parsed = result.value_or_null();
    ASSERT_NE(parsed, nullptr) << "tag " << tag_id;
    EXPECT_EQ((*parsed)->tag_identifier(), tag_id);
    (*parsed)->accept(visitor);
  };
  const auto minimal = [](std::uint16_t tag_id, std::size_t total_size) {
    return DescriptorBuilder{tag_id, kTestLba, total_size}.build();
  };

  accept_raw(minimal(FileSetDescriptor::kTagId, 512), FileSetDescriptor::kTagId);
  accept_raw(minimal(FileIdentifierDescriptor::kTagId, 48), FileIdentifierDescriptor::kTagId);
  accept_raw(minimal(AllocationExtentDescriptor::kTagId, 32), AllocationExtentDescriptor::kTagId);
  accept_raw(minimal(IndirectEntry::kTagId, 52), IndirectEntry::kTagId);
  accept_raw(minimal(TerminalEntry::kTagId, 36), TerminalEntry::kTagId);
  accept_raw(minimal(FileEntry::kTagId, 184), FileEntry::kTagId);
  accept_raw(minimal(ExtendedAttributeHeaderDescriptor::kTagId, 24),
             ExtendedAttributeHeaderDescriptor::kTagId);
  accept_raw(minimal(UnallocatedSpaceEntry::kTagId, 48), UnallocatedSpaceEntry::kTagId);
  accept_raw(minimal(SpaceBitmapDescriptor::kTagId, 32), SpaceBitmapDescriptor::kTagId);
  accept_raw(minimal(PartitionIntegrityEntry::kTagId, 256), PartitionIntegrityEntry::kTagId);
  accept_raw(minimal(ExtendedFileEntry::kTagId, 224), ExtendedFileEntry::kTagId);

  EXPECT_EQ(visitor.file_set, 1);
  EXPECT_EQ(visitor.file_identifier, 1);
  EXPECT_EQ(visitor.allocation_extent, 1);
  EXPECT_EQ(visitor.indirect_entry, 1);
  EXPECT_EQ(visitor.terminal_entry, 1);
  EXPECT_EQ(visitor.file_entry, 1);
  EXPECT_EQ(visitor.extended_attribute_header, 1);
  EXPECT_EQ(visitor.unallocated_space_entry, 1);
  EXPECT_EQ(visitor.space_bitmap, 1);
  EXPECT_EQ(visitor.partition_integrity, 1);
  EXPECT_EQ(visitor.extended_file_entry, 1);
}

// TU-16-90
TEST(DescriptorFactoryTest, ReadsThePartitionContentsUse) {
  // Given
  const std::vector<std::byte> contents_use(128, std::byte{0x5A});
  const std::vector<std::byte> raw =
      DescriptorBuilder{PartitionDescriptor::kTagId, kTestLba, 512}.raw(56, contents_use).build();

  // When
  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  // Then
  const auto* descriptor = as<PartitionDescriptor>(result.value_or_null());
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->partition_contents_use[0], 0x5AU);
  EXPECT_EQ(descriptor->partition_contents_use[127], 0x5AU);
}

// TU-16-93
TEST(DescriptorFactoryTest, ReadsTheUnallocatedSpaceLengthsOfThePartitionHeader) {
  // Given
  const std::vector<std::byte> raw = DescriptorBuilder{PartitionDescriptor::kTagId, kTestLba, 512}
                                         .le32(56, 2048)
                                         .le32(64, 4096)
                                         .build();

  // When
  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  // Then
  const auto* descriptor = as<PartitionDescriptor>(result.value_or_null());
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->unallocated_space_table_length, 2048U);
  EXPECT_EQ(descriptor->unallocated_space_bitmap_length, 4096U);
}

// TU-16-94
TEST(DescriptorFactoryTest, ReadsTheUnallocatedSpaceBitmapPositionOfThePartitionHeader) {
  // Given
  constexpr std::uint32_t kPosition = 7;
  const std::vector<std::byte> raw = DescriptorBuilder{PartitionDescriptor::kTagId, kTestLba, 512}
                                         .le32(64, 4096)
                                         .le32(68, kPosition)
                                         .build();

  // When
  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  // Then
  const auto* descriptor = as<PartitionDescriptor>(result.value_or_null());
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->unallocated_space_bitmap_position, kPosition);
}

// TU-16-91
TEST(DescriptorFactoryTest, ReadsTheLvInfoImplementationIdentifier) {
  // Given
  const std::vector<std::byte> identifier(23, std::byte{0x41});
  const std::vector<std::byte> raw =
      DescriptorBuilder{ImplementationUseVolumeDescriptor::kTagId, kTestLba, 512}
          .raw(353, identifier)
          .build();

  // When
  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  // Then
  const auto* descriptor = as<ImplementationUseVolumeDescriptor>(result.value_or_null());
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->lv_info_implementation_id.identifier[0], 'A');
  EXPECT_EQ(descriptor->lv_info_implementation_id.identifier[22], 'A');
}

// TU-16-92
TEST(DescriptorFactoryTest, ReadsTheUniqueIdOfAFileIdentifierDescriptorIcb) {
  // Given
  const std::vector<std::byte> raw =
      DescriptorBuilder{FileIdentifierDescriptor::kTagId, kTestLba, 40}
          .le32(32, 0x12345678)
          .build();

  // When
  const Result<std::unique_ptr<Descriptor>> result = DescriptorFactory::parse(raw, kTestLba);

  // Then
  const auto* descriptor = as<FileIdentifierDescriptor>(result.value_or_null());
  ASSERT_NE(descriptor, nullptr);
  EXPECT_EQ(descriptor->icb_unique_id, 0x12345678U);
}

}  // namespace
}  // namespace rurifs
