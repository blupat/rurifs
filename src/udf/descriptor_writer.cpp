#include "rurifs/udf/descriptor_writer.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/crc_ccitt.hpp"
#include "rurifs/udf/osta_compressed_unicode.hpp"

namespace rurifs {
namespace {

constexpr std::size_t kMaxCrcCoveredSize = kDescriptorTagSize + 0xFFFF;
constexpr std::size_t kFixedDescriptorSize = 512;
constexpr std::size_t kLvdBaseSize = 440;
constexpr std::size_t kUsdBaseSize = 24;
constexpr std::size_t kLvidBaseSize = 80;
constexpr std::size_t kExtentAdSize = 8;
constexpr std::size_t kTableEntrySize = 4;
constexpr std::size_t kLvidImplementationUseSize = 46;
constexpr std::size_t kVolumeSetIdentifierSize = 128;
constexpr std::size_t kVolumeIdentifierSize = 32;
constexpr std::size_t kLogicalVolumeIdentifierSize = 128;
constexpr std::size_t kCharspecIdentifierSize = 63;
constexpr std::uint16_t kDescriptorVersion = 3;
constexpr std::uint32_t kExtentLengthMask = 0x3FFFFFFF;
constexpr std::uint32_t kExtentTypeShift = 30;
constexpr std::uint32_t kExtentTypeContinuation = 3;

constexpr std::uint8_t kTypeOneMapLength = 6;
constexpr std::uint8_t kMetadataMapLength = 64;
constexpr std::uint8_t kPartitionMapTypeOne = 1;
constexpr std::uint8_t kPartitionMapTypeTwo = 2;
constexpr std::uint8_t kMetadataDuplicateFlagBit = 0x01;

constexpr std::uint16_t kInterchangeLevel = 2;
constexpr std::uint16_t kMaximumInterchangeLevel = 3;
constexpr std::uint32_t kCharacterSetListCs0 = 1;
constexpr std::uint16_t kVolumeSetIdentificationCommon = 1;

constexpr std::string_view kCharsetName = "OSTA Compressed Unicode";

constexpr std::size_t kFileSetIdentifierSize = 32;
constexpr std::uint16_t kFileSetInterchangeLevel = 3;

constexpr std::size_t kFidBaseSize = 38;
constexpr std::uint16_t kFileVersionNumber = 1;
constexpr std::size_t kFidIcbUniqueIdOffset = 32;
constexpr std::size_t kFidAlignment = 4;
constexpr std::size_t kMaxFileIdentifierBytes = 255;

constexpr std::size_t kFeBaseSize = 176;
constexpr std::size_t kEfeBaseSize = 216;
constexpr std::size_t kFeImplementationIdOffset = 128;
constexpr std::size_t kEfeImplementationIdOffset = 168;
constexpr std::size_t kEntityIdSize = 32;

constexpr std::size_t kSbdBaseSize = SpaceBitmapDescriptor::kHeaderSize;
constexpr std::uint16_t kSbdCrcLength = 8;
constexpr std::uint64_t kBitsPerByte = 8;

constexpr std::size_t kShortAdSize = 8;
constexpr std::size_t kLongAdSize = 16;
constexpr std::uint16_t kAllocationTypeMask = 0x7;
constexpr std::uint16_t kAllocationTypeShort = 0;
constexpr std::uint16_t kAllocationTypeLong = 1;
constexpr std::uint16_t kAllocationTypeEmbedded = 3;

class FieldWriter {
 public:
  explicit FieldWriter(std::size_t descriptor_size, std::size_t max_size = kMaxCrcCoveredSize)
      : data_(descriptor_size, std::byte{0}) {
    if (descriptor_size > max_size) {
      fail("descriptor is too large");
    }
  }

  void u8(std::size_t offset, std::uint8_t value) { data_[offset] = static_cast<std::byte>(value); }

  void le16(std::size_t offset, std::uint16_t value) {
    u8(offset, static_cast<std::uint8_t>(value & 0xFFU));
    u8(offset + 1, static_cast<std::uint8_t>(value >> 8U));
  }

  void le32(std::size_t offset, std::uint32_t value) {
    le16(offset, static_cast<std::uint16_t>(value & 0xFFFFU));
    le16(offset + 2, static_cast<std::uint16_t>(value >> 16U));
  }

  void le64(std::size_t offset, std::uint64_t value) {
    le32(offset, static_cast<std::uint32_t>(value & 0xFFFFFFFFU));
    le32(offset + 4, static_cast<std::uint32_t>(value >> 32U));
  }

  void bytes(std::size_t offset, std::span<const std::byte> value, std::size_t field_size) {
    const std::span<const std::byte> kept = value.first(std::min(value.size(), field_size));
    std::ranges::copy(kept, std::span<std::byte>{data_}.subspan(offset).begin());
  }

  void dstring(std::size_t offset, std::string_view text, std::size_t field_size) {
    const Result<std::vector<std::byte>> encoded =
        OstaCompressedUnicode::encode_dstring(text, field_size);
    const std::vector<std::byte>* field = encoded.value_or_null();
    if (field == nullptr) {
      status_ = *encoded.error_if_failed();
      return;
    }
    bytes(offset, *field, field_size);
  }

  void charspec(std::size_t offset) {
    bytes(offset + 1, std::as_bytes(std::span{kCharsetName}), kCharspecIdentifierSize);
  }

  void entity_id(std::size_t offset, const EntityId& value) {
    u8(offset, value.flags);
    bytes(offset + 1, std::as_bytes(std::span{value.identifier}), EntityId::kIdentifierSize);
    bytes(offset + 1 + EntityId::kIdentifierSize, std::as_bytes(std::span{value.suffix}),
          EntityId::kSuffixSize);
  }

  void extent_ad(std::size_t offset, const ExtentAd& value) {
    le32(offset, value.length);
    le32(offset + 4, value.location);
  }

  void lb_addr(std::size_t offset, const LogicalBlockAddress& value) {
    le32(offset, value.logical_block_number);
    le16(offset + 4, value.partition_reference_number);
  }

  void timestamp(std::size_t offset, const Timestamp& value) {
    le16(offset, value.type_and_timezone);
    le16(offset + 2, static_cast<std::uint16_t>(value.year));
    u8(offset + 4, value.month);
    u8(offset + 5, value.day);
    u8(offset + 6, value.hour);
    u8(offset + 7, value.minute);
    u8(offset + 8, value.second);
    u8(offset + 9, value.centiseconds);
    u8(offset + 10, value.hundreds_of_microseconds);
    u8(offset + 11, value.microseconds);
  }

  void icb_tag(std::size_t offset, const IcbTag& value) {
    le32(offset, value.prior_recorded_number_of_direct_entries);
    le16(offset + 4, value.strategy_type);
    le16(offset + 6, value.strategy_parameter);
    le16(offset + 8, value.maximum_number_of_entries);
    u8(offset + 11, value.file_type);
    lb_addr(offset + 12, value.parent_icb);
    le16(offset + 18, value.flags);
  }

  void long_ad(std::size_t offset, std::uint32_t extent_length,
               const LogicalBlockAddress& location) {
    le32(offset, extent_length);
    lb_addr(offset + 4, location);
  }

  void fail(std::string detail) {
    status_ = Error{.code = ErrorCode::kInvalidOption,
                    .sense = std::nullopt,
                    .lba = std::nullopt,
                    .detail = std::move(detail)};
  }

  [[nodiscard]] const Error* error_if_failed() const noexcept { return status_.error_if_failed(); }

  [[nodiscard]] std::vector<std::byte> finish(TagId identifier, const DescriptorTag& tag) {
    fill_tag(identifier, tag, static_cast<std::uint16_t>(data_.size() - kDescriptorTagSize));
    return padded();
  }

  [[nodiscard]] std::vector<std::byte> finish_unpadded(TagId identifier, const DescriptorTag& tag) {
    fill_tag(identifier, tag, static_cast<std::uint16_t>(data_.size() - kDescriptorTagSize));
    return std::move(data_);
  }

  [[nodiscard]] std::vector<std::byte> finish_with_crc_length(TagId identifier,
                                                              const DescriptorTag& tag,
                                                              std::uint16_t crc_length) {
    fill_tag(identifier, tag, crc_length);
    return padded();
  }

  [[nodiscard]] std::vector<std::byte> take() { return std::move(data_); }

 private:
  void fill_tag(TagId identifier, const DescriptorTag& tag, std::uint16_t crc_length) {
    const std::span<const std::byte> covered =
        std::span<const std::byte>{data_}.subspan(kDescriptorTagSize, crc_length);
    le16(0, identifier);
    le16(2, kDescriptorVersion);
    le16(6, tag.serial_number);
    le16(8, crc_ccitt(covered));
    le16(10, crc_length);
    le32(12, tag.tag_location);
    u8(4, compute_tag_checksum(std::span<const std::byte>{data_}.first<kDescriptorTagSize>()));
  }

  [[nodiscard]] std::vector<std::byte> padded() {
    const std::size_t blocks = (data_.size() + kLogicalBlockSize - 1) / kLogicalBlockSize;
    data_.resize(blocks * kLogicalBlockSize, std::byte{0});
    return std::move(data_);
  }

  std::vector<std::byte> data_;
  Result<void> status_;
};

Result<std::vector<std::byte>> finished(FieldWriter& fields, TagId identifier,
                                        const DescriptorTag& tag) {
  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return fields.finish(identifier, tag);
}

std::size_t partition_map_length(const PartitionMapRecord& record) noexcept {
  return record.type == kPartitionMapTypeOne ? kTypeOneMapLength : kMetadataMapLength;
}

std::size_t partition_map_table_length(const std::vector<PartitionMapRecord>& maps) noexcept {
  std::size_t total = 0;
  for (const PartitionMapRecord& record : maps) {
    total += partition_map_length(record);
  }
  return total;
}

std::size_t write_partition_map(FieldWriter& fields, std::size_t offset,
                                const PartitionMapRecord& record) {
  const std::size_t length = partition_map_length(record);
  fields.u8(offset + 1, static_cast<std::uint8_t>(length));
  if (record.type == kPartitionMapTypeOne) {
    fields.u8(offset, kPartitionMapTypeOne);
    fields.le16(offset + 2, record.volume_sequence_number);
    fields.le16(offset + 4, record.partition_number);
    return length;
  }
  fields.u8(offset, kPartitionMapTypeTwo);
  fields.entity_id(offset + 4, record.partition_type_id);
  fields.le16(offset + 36, record.volume_sequence_number);
  fields.le16(offset + 38, record.partition_number);
  fields.le32(offset + 40, record.metadata_file_location);
  fields.le32(offset + 44, record.metadata_mirror_file_location);
  fields.le32(offset + 48, record.metadata_bitmap_file_location);
  fields.le32(offset + 52, record.metadata_allocation_unit_size);
  fields.le16(offset + 56, record.metadata_alignment_unit_size);
  fields.u8(offset + 58, record.metadata_duplicate_flag ? kMetadataDuplicateFlagBit : 0);
  return length;
}

std::string_view standard_identifier(VolumeStructureId identifier) noexcept {
  if (identifier == VolumeStructureId::kBea01) {
    return "BEA01";
  }
  if (identifier == VolumeStructureId::kTea01) {
    return "TEA01";
  }
  return "NSR03";
}

bool is_valid_volume_set_identifier(std::span<const std::byte> field) {
  if (field.size() != kVolumeSetIdentifierSize) {
    return false;
  }
  const Result<std::string> decoded = OstaCompressedUnicode::decode_dstring(field);
  return decoded.value_or_null() != nullptr;
}

bool is_writable_partition_map(const PartitionMapRecord& record) {
  if (record.type == kPartitionMapTypeOne) {
    return true;
  }
  return record.type == kPartitionMapTypeTwo &&
         record.partition_type_id.identifier_string() == kMetadataPartitionIdentifier;
}

std::uint32_t icb_extent_length(const LogicalBlockAddress& location) noexcept {
  return location == LogicalBlockAddress{} ? 0U : static_cast<std::uint32_t>(kLogicalBlockSize);
}

std::uint32_t le32_at(std::span<const std::byte> data, std::size_t offset) noexcept {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < sizeof(value); ++index) {
    value |= std::to_integer<std::uint32_t>(data[offset + index]) << (index * 8U);
  }
  return value;
}

bool covers_information_length(std::span<const std::byte> descriptors, std::size_t entry_size,
                               std::uint64_t information_length) noexcept {
  if (descriptors.size() % entry_size != 0) {
    return false;
  }
  std::uint64_t covered = 0;
  for (std::size_t offset = 0; offset < descriptors.size(); offset += entry_size) {
    const std::uint32_t raw = le32_at(descriptors, offset);
    if ((raw >> kExtentTypeShift) == kExtentTypeContinuation) {
      return false;
    }
    covered += raw & kExtentLengthMask;
  }
  return covered >= information_length;
}

bool is_valid_allocation(std::uint16_t flags, std::uint64_t information_length,
                         std::uint64_t logical_blocks_recorded,
                         std::span<const std::byte> allocation) noexcept {
  const std::uint16_t type = flags & kAllocationTypeMask;
  if (type == kAllocationTypeShort) {
    return covers_information_length(allocation, kShortAdSize, information_length);
  }
  if (type == kAllocationTypeLong) {
    return covers_information_length(allocation, kLongAdSize, information_length);
  }
  if (type == kAllocationTypeEmbedded) {
    return logical_blocks_recorded == 0 && allocation.size() == information_length;
  }
  return false;
}

void check_allocation(FieldWriter& fields, std::uint16_t flags, std::uint64_t information_length,
                      std::uint64_t logical_blocks_recorded,
                      std::span<const std::byte> allocation) {
  if (!is_valid_allocation(flags, information_length, logical_blocks_recorded, allocation)) {
    fields.fail("allocation descriptors do not match the ICB flags");
  }
}

template <typename Entry>
void write_entry_head(FieldWriter& fields, const Entry& entry) {
  fields.icb_tag(16, entry.icb_tag);
  fields.le32(36, entry.uid);
  fields.le32(40, entry.gid);
  fields.le32(44, entry.permissions);
  fields.le16(48, entry.file_link_count);
  fields.u8(50, entry.record_format);
  fields.u8(51, entry.record_display_attributes);
  fields.le32(52, entry.record_length);
  fields.le64(56, entry.information_length);
}

template <typename Entry>
void write_entry_tail(FieldWriter& fields, const Entry& entry, std::size_t offset) {
  const std::size_t attribute_bytes = entry.extended_attributes.size();
  const std::size_t allocation_bytes = entry.allocation_descriptors_or_embedded_data.size();
  fields.entity_id(offset, entry.implementation_id);
  const std::size_t after_id = offset + kEntityIdSize;
  fields.le64(after_id, entry.unique_id);
  fields.le32(after_id + 8, static_cast<std::uint32_t>(attribute_bytes));
  fields.le32(after_id + 12, static_cast<std::uint32_t>(allocation_bytes));
  fields.bytes(after_id + 16, entry.extended_attributes, attribute_bytes);
  fields.bytes(after_id + 16 + attribute_bytes, entry.allocation_descriptors_or_embedded_data,
               allocation_bytes);
}

}  // namespace

std::vector<std::byte> DescriptorWriter::write_volume_structure(VolumeStructureId identifier) {
  std::vector<std::byte> block(kLogicalBlockSize, std::byte{0});
  const std::span<const std::byte> text = std::as_bytes(std::span{standard_identifier(identifier)});
  std::ranges::copy(text, block.begin() + 1);
  block[6] = std::byte{1};
  return block;
}

Result<std::vector<std::byte>> DescriptorWriter::write(const PrimaryVolumeDescriptor& descriptor) {
  FieldWriter fields{kFixedDescriptorSize};
  fields.le32(16, descriptor.volume_descriptor_sequence_number);
  fields.le32(20, descriptor.primary_volume_descriptor_number);
  fields.dstring(24, descriptor.volume_identifier, kVolumeIdentifierSize);
  fields.le16(56, descriptor.volume_sequence_number);
  fields.le16(58, descriptor.maximum_volume_sequence_number);
  fields.le16(60, kInterchangeLevel);
  fields.le16(62, kMaximumInterchangeLevel);
  fields.le32(64, kCharacterSetListCs0);
  fields.le32(68, kCharacterSetListCs0);
  if (!is_valid_volume_set_identifier(descriptor.volume_set_identifier)) {
    fields.fail("volume set identifier is not a dstring");
  }
  fields.bytes(72, descriptor.volume_set_identifier, kVolumeSetIdentifierSize);
  fields.charspec(200);
  fields.charspec(264);
  fields.entity_id(344, descriptor.application_id);
  fields.timestamp(376, descriptor.recording_time);
  fields.entity_id(388, descriptor.implementation_id);
  fields.le16(488, kVolumeSetIdentificationCommon);
  return finished(fields, PrimaryVolumeDescriptor::kTagId, descriptor.tag());
}

std::vector<std::byte> DescriptorWriter::write(const AnchorVolumeDescriptorPointer& descriptor) {
  FieldWriter fields{kFixedDescriptorSize};
  fields.extent_ad(16, descriptor.main_vds);
  fields.extent_ad(24, descriptor.reserve_vds);
  return fields.finish(AnchorVolumeDescriptorPointer::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(
    const ImplementationUseVolumeDescriptor& descriptor) {
  FieldWriter fields{kFixedDescriptorSize};
  fields.le32(16, descriptor.volume_descriptor_sequence_number);
  fields.entity_id(20, descriptor.implementation_id);
  fields.charspec(52);
  fields.dstring(116, descriptor.logical_volume_identifier, kLogicalVolumeIdentifierSize);
  fields.entity_id(352, descriptor.lv_info_implementation_id);
  return finished(fields, ImplementationUseVolumeDescriptor::kTagId, descriptor.tag());
}

std::vector<std::byte> DescriptorWriter::write(const PartitionDescriptor& descriptor) {
  FieldWriter fields{kFixedDescriptorSize};
  fields.le32(16, descriptor.volume_descriptor_sequence_number);
  fields.le16(20, descriptor.partition_flags);
  fields.le16(22, descriptor.partition_number);
  fields.entity_id(24, descriptor.partition_contents);
  fields.bytes(56, std::as_bytes(std::span{descriptor.partition_contents_use}),
               PartitionDescriptor::kPartitionContentsUseSize);
  fields.le32(184, descriptor.access_type);
  fields.le32(188, descriptor.starting_location);
  fields.le32(192, descriptor.length);
  fields.entity_id(196, descriptor.implementation_id);
  return fields.finish(PartitionDescriptor::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(const LogicalVolumeDescriptor& descriptor) {
  const std::size_t map_table_length = partition_map_table_length(descriptor.partition_maps);
  FieldWriter fields{kLvdBaseSize + map_table_length, kLogicalBlockSize};
  if (descriptor.partition_maps.size() > LogicalVolumeDescriptor::kMaxPartitionMaps) {
    fields.fail("too many partition maps");
  }
  if (!std::ranges::all_of(descriptor.partition_maps, is_writable_partition_map)) {
    fields.fail("partition map is neither type 1 nor a metadata partition map");
  }
  fields.le32(16, descriptor.volume_descriptor_sequence_number);
  fields.charspec(20);
  fields.dstring(84, descriptor.logical_volume_identifier, kLogicalVolumeIdentifierSize);
  fields.le32(212, descriptor.logical_block_size);
  fields.entity_id(216, descriptor.domain_id);
  const std::uint32_t file_set_extent_length = descriptor.logical_block_size;
  fields.le32(248, file_set_extent_length);
  fields.lb_addr(252, descriptor.file_set_location);
  fields.le32(264, static_cast<std::uint32_t>(map_table_length));
  fields.le32(268, static_cast<std::uint32_t>(descriptor.partition_maps.size()));
  fields.entity_id(272, descriptor.implementation_id);
  fields.extent_ad(432, descriptor.integrity_sequence);
  std::size_t offset = kLvdBaseSize;
  for (const PartitionMapRecord& record : descriptor.partition_maps) {
    offset += write_partition_map(fields, offset, record);
  }
  return finished(fields, LogicalVolumeDescriptor::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(
    const UnallocatedSpaceDescriptor& descriptor) {
  const std::vector<ExtentAd>& extents = descriptor.allocation_descriptors;
  FieldWriter fields{kUsdBaseSize + (extents.size() * kExtentAdSize), kLogicalBlockSize};
  fields.le32(16, descriptor.volume_descriptor_sequence_number);
  fields.le32(20, static_cast<std::uint32_t>(extents.size()));
  std::size_t offset = kUsdBaseSize;
  for (const ExtentAd& extent : extents) {
    fields.extent_ad(offset, extent);
    offset += kExtentAdSize;
  }
  return finished(fields, UnallocatedSpaceDescriptor::kTagId, descriptor.tag());
}

std::vector<std::byte> DescriptorWriter::write(const TerminatingDescriptor& descriptor) {
  FieldWriter fields{kFixedDescriptorSize};
  return fields.finish(TerminatingDescriptor::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(
    const LogicalVolumeIntegrityDescriptor& descriptor) {
  const std::size_t partitions = descriptor.free_space_table.size();
  const std::size_t tables = (partitions + descriptor.size_table.size()) * kTableEntrySize;
  const std::size_t implementation_use =
      descriptor.has_implementation_use ? kLvidImplementationUseSize : 0;
  FieldWriter fields{kLvidBaseSize + tables + implementation_use, kLogicalBlockSize};
  if (descriptor.size_table.size() != partitions) {
    fields.fail("size table does not match the free space table");
  }
  if (partitions > LogicalVolumeIntegrityDescriptor::kMaxPartitions) {
    fields.fail("too many partitions");
  }
  fields.timestamp(16, descriptor.recording_time);
  fields.le32(28, descriptor.integrity_type);
  fields.extent_ad(32, descriptor.next_integrity);
  fields.le64(40, descriptor.next_unique_id);
  fields.le32(72, static_cast<std::uint32_t>(partitions));
  fields.le32(76, static_cast<std::uint32_t>(implementation_use));
  std::size_t offset = kLvidBaseSize;
  for (const std::uint32_t value : descriptor.free_space_table) {
    fields.le32(offset, value);
    offset += kTableEntrySize;
  }
  for (const std::uint32_t value : descriptor.size_table) {
    fields.le32(offset, value);
    offset += kTableEntrySize;
  }
  if (descriptor.has_implementation_use) {
    const std::size_t use = kLvidBaseSize + tables;
    fields.entity_id(use, descriptor.implementation_id);
    fields.le32(use + 32, descriptor.file_count);
    fields.le32(use + 36, descriptor.directory_count);
    fields.le16(use + 40, descriptor.minimum_read_revision);
    fields.le16(use + 42, descriptor.minimum_write_revision);
    fields.le16(use + 44, descriptor.maximum_write_revision);
  }
  return finished(fields, LogicalVolumeIntegrityDescriptor::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(const FileSetDescriptor& descriptor) {
  FieldWriter fields{kFixedDescriptorSize};
  fields.timestamp(16, descriptor.recording_time);
  fields.le16(28, kFileSetInterchangeLevel);
  fields.le16(30, kFileSetInterchangeLevel);
  fields.le32(32, kCharacterSetListCs0);
  fields.le32(36, kCharacterSetListCs0);
  fields.le32(40, descriptor.file_set_number);
  fields.le32(44, descriptor.file_set_descriptor_number);
  fields.charspec(48);
  if (descriptor.root_directory_icb == LogicalBlockAddress{}) {
    fields.fail("file set descriptor has no root directory");
  }
  fields.dstring(112, descriptor.logical_volume_identifier, kLogicalVolumeIdentifierSize);
  fields.charspec(240);
  fields.dstring(304, descriptor.file_set_identifier, kFileSetIdentifierSize);
  fields.long_ad(400, static_cast<std::uint32_t>(kLogicalBlockSize), descriptor.root_directory_icb);
  fields.entity_id(416, descriptor.domain_id);
  fields.long_ad(464, icb_extent_length(descriptor.system_stream_directory_icb),
                 descriptor.system_stream_directory_icb);
  return finished(fields, FileSetDescriptor::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(const FileIdentifierDescriptor& descriptor) {
  const Result<std::vector<std::byte>> encoded =
      OstaCompressedUnicode::encode_cs0(descriptor.file_identifier);
  const std::vector<std::byte>* name = encoded.value_or_null();
  if (name == nullptr) {
    return *encoded.error_if_failed();
  }

  const std::size_t unaligned_bytes = kFidBaseSize + name->size();
  const std::size_t descriptor_bytes =
      (unaligned_bytes + kFidAlignment - 1) / kFidAlignment * kFidAlignment;
  FieldWriter fields{descriptor_bytes};
  if (name->size() > kMaxFileIdentifierBytes) {
    fields.fail("file identifier is too long");
  }
  if (descriptor.file_version_number != kFileVersionNumber) {
    fields.fail("file version number is not 1");
  }
  if (descriptor.icb == LogicalBlockAddress{}) {
    fields.fail("file identifier descriptor has no ICB");
  }
  if (descriptor.is_deleted()) {
    fields.fail("deleted file identifier descriptors are not written");
  }
  if (name->empty() && !descriptor.is_parent()) {
    fields.fail("only a parent file identifier descriptor has an empty name");
  }
  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }

  fields.le16(16, descriptor.file_version_number);
  fields.u8(18, descriptor.file_characteristics);
  fields.u8(19, static_cast<std::uint8_t>(name->size()));
  fields.long_ad(20, static_cast<std::uint32_t>(kLogicalBlockSize), descriptor.icb);
  fields.le32(kFidIcbUniqueIdOffset, descriptor.icb_unique_id);
  fields.bytes(kFidBaseSize, *name, name->size());
  return fields.finish_unpadded(FileIdentifierDescriptor::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(const FileEntry& descriptor) {
  FieldWriter fields{kFeBaseSize + descriptor.extended_attributes.size() +
                         descriptor.allocation_descriptors_or_embedded_data.size(),
                     kLogicalBlockSize};
  check_allocation(fields, descriptor.icb_tag.flags, descriptor.information_length,
                   descriptor.logical_blocks_recorded,
                   descriptor.allocation_descriptors_or_embedded_data);
  write_entry_head(fields, descriptor);
  fields.le64(64, descriptor.logical_blocks_recorded);
  fields.timestamp(72, descriptor.access_time);
  fields.timestamp(84, descriptor.modification_time);
  fields.timestamp(96, descriptor.attribute_time);
  fields.le32(108, descriptor.checkpoint);
  fields.long_ad(112, icb_extent_length(descriptor.extended_attribute_icb),
                 descriptor.extended_attribute_icb);
  write_entry_tail(fields, descriptor, kFeImplementationIdOffset);
  return finished(fields, FileEntry::kTagId, descriptor.tag());
}

namespace {

void write_extended_entry_fields(FieldWriter& fields, const ExtendedFileEntry& descriptor) {
  write_entry_head(fields, descriptor);
  fields.le64(64, descriptor.object_size);
  fields.le64(72, descriptor.logical_blocks_recorded);
  fields.timestamp(80, descriptor.access_time);
  fields.timestamp(92, descriptor.modification_time);
  fields.timestamp(104, descriptor.creation_time);
  fields.timestamp(116, descriptor.attribute_time);
  fields.le32(128, descriptor.checkpoint);
  fields.long_ad(136, icb_extent_length(descriptor.extended_attribute_icb),
                 descriptor.extended_attribute_icb);
  fields.long_ad(152, icb_extent_length(descriptor.stream_directory_icb),
                 descriptor.stream_directory_icb);
  write_entry_tail(fields, descriptor, kEfeImplementationIdOffset);
}

}  // namespace

std::vector<std::byte> DescriptorWriter::write_attribute_icb(const ExtendedFileEntry& descriptor) {
  FieldWriter fields{kEfeBaseSize + descriptor.extended_attributes.size() +
                         descriptor.allocation_descriptors_or_embedded_data.size(),
                     kLogicalBlockSize};
  write_extended_entry_fields(fields, descriptor);
  return fields.finish(ExtendedFileEntry::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(const ExtendedFileEntry& descriptor) {
  FieldWriter fields{kEfeBaseSize + descriptor.extended_attributes.size() +
                         descriptor.allocation_descriptors_or_embedded_data.size(),
                     kLogicalBlockSize};
  check_allocation(fields, descriptor.icb_tag.flags, descriptor.information_length,
                   descriptor.logical_blocks_recorded,
                   descriptor.allocation_descriptors_or_embedded_data);
  write_extended_entry_fields(fields, descriptor);
  return finished(fields, ExtendedFileEntry::kTagId, descriptor.tag());
}

Result<std::vector<std::byte>> DescriptorWriter::write(const SpaceBitmapDescriptor& descriptor) {
  const std::size_t bitmap_bytes = descriptor.bitmap.size();
  FieldWriter fields{kSbdBaseSize + bitmap_bytes,
                     kSbdBaseSize + SpaceBitmapDescriptor::kMaxBitmapBytes};
  const std::uint64_t bits = descriptor.number_of_bits;
  if ((bits + kBitsPerByte - 1) / kBitsPerByte != bitmap_bytes) {
    fields.fail("number of bits does not match the bitmap");
  }
  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  fields.le32(16, descriptor.number_of_bits);
  fields.le32(20, static_cast<std::uint32_t>(bitmap_bytes));
  fields.bytes(kSbdBaseSize, descriptor.bitmap, bitmap_bytes);
  return fields.finish_with_crc_length(SpaceBitmapDescriptor::kTagId, descriptor.tag(),
                                       kSbdCrcLength);
}

std::vector<std::byte> DescriptorWriter::write_short_ad(std::uint32_t extent_length,
                                                        std::uint32_t extent_position) {
  FieldWriter fields{kShortAdSize};
  fields.le32(0, extent_length);
  fields.le32(4, extent_position);
  return fields.take();
}

std::vector<std::byte> DescriptorWriter::write_long_ad(std::uint32_t extent_length,
                                                       const LogicalBlockAddress& location) {
  FieldWriter fields{kLongAdSize};
  fields.long_ad(0, extent_length, location);
  return fields.take();
}

}  // namespace rurifs
