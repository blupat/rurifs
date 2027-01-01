#include "rurifs/udf/descriptor.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/udf/byte_reader.hpp"
#include "rurifs/udf/crc_ccitt.hpp"
#include "rurifs/udf/osta_compressed_unicode.hpp"

namespace rurifs {
namespace {

using DescriptorPtr = std::unique_ptr<Descriptor>;
using ParseResult = Result<DescriptorPtr>;

// --- Descriptor Tag -----------------------------------------------------------

constexpr std::size_t kTagSize = kDescriptorTagSize;
constexpr std::size_t kTagChecksumOffset = 4;
constexpr std::uint16_t kMinDescriptorVersion = 2;
constexpr std::uint16_t kMaxDescriptorVersion = 3;

// --- 各 descriptor のフィールド位置 -------------------------------------------------

constexpr std::size_t kPvdVolumeIdentifierSize = 32;
constexpr std::size_t kPvdVolumeSetIdentifierSize = 128;
constexpr std::size_t kLogicalVolumeIdentifierSize = 128;

constexpr std::size_t kLvdBaseSize = 440;
constexpr std::size_t kPartitionHeaderOffset = 56;
constexpr std::size_t kUnallocatedSpaceBitmapOffset = 8;
constexpr std::size_t kLvdPartitionMapTypeTwoIdOffset = 4;
constexpr std::uint8_t kPartitionMapTypeOne = 1;
constexpr std::uint8_t kPartitionMapTypeTwo = 2;
// Type / Length の 2 バイトを読める最小長。これを下回ると次のマップへ進めない。
constexpr std::uint8_t kMinPartitionMapLength = 2;

constexpr std::size_t kMetadataFileLocationOffset = 40;
constexpr std::size_t kMetadataMirrorFileLocationOffset = 44;
constexpr std::size_t kMetadataBitmapFileLocationOffset = 48;
constexpr std::size_t kMetadataAllocationUnitSizeOffset = 52;
constexpr std::size_t kMetadataAlignmentUnitSizeOffset = 56;
constexpr std::size_t kMetadataFlagsOffset = 58;
// Duplicate Metadata Flag は Flags 欄のビット 0。
constexpr std::uint8_t kMetadataDuplicateFlagBit = 0x01;
// Metadata 固有欄をすべて読める最小マップ長 (Flags の 1 バイトまで)。
constexpr std::size_t kMetadataFieldsNeededLength = kMetadataFlagsOffset + 1;

constexpr std::size_t kUsdBaseSize = 24;

constexpr std::size_t kLvidBaseSize = 80;
// Implementation Use の最小長。
constexpr std::uint32_t kLvidImplementationUseSize = 46;

// --- File Set Descriptor (Tag 256) ---------------------------------------------
constexpr std::size_t kFsdFileSetIdentifierSize = 32;

// --- File Identifier Descriptor (Tag 257) --------------------------------------
constexpr std::size_t kFidIcbUniqueIdOffset = 32;
// Implementation Use が始まる位置（固定ヘッダの直後）。
constexpr std::size_t kFidImplementationUseOffset = 38;

// --- Unallocated Space Entry (Tag 263) ------------------------------------------
constexpr std::size_t kUseBaseSize = 40;

// --- Space Bitmap Descriptor (Tag 264) ------------------------------------------
constexpr std::size_t kSbdBaseSize = SpaceBitmapDescriptor::kHeaderSize;

// --- Partition Integrity Entry (Tag 265) ----------------------------------------
constexpr std::size_t kPieImplementationIdOffset = 224;

Error unsupported(std::string detail) {
  return Error{.code = ErrorCode::kUnsupportedFormat,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

class FieldReader {
 public:
  explicit FieldReader(ByteReader& reader) noexcept : reader_(reader) {}

  std::uint8_t u8() { return take(reader_.u8(), std::uint8_t{0}); }
  std::uint16_t le16() { return take(reader_.le16(), std::uint16_t{0}); }
  std::uint32_t le32() { return take(reader_.le32(), std::uint32_t{0}); }
  std::uint64_t le64() { return take(reader_.le64(), std::uint64_t{0}); }

  std::vector<std::byte> bytes(std::size_t count) {
    const std::span<const std::byte> slice = take(reader_.bytes(count), {});
    return {slice.begin(), slice.end()};
  }

  void seek(std::size_t offset) {
    const Result<void> moved = reader_.seek(offset);
    const Error* failure = moved.error_if_failed();
    if (failure == nullptr) {
      return;
    }
    remember(*failure);
  }

  std::string dstring(std::size_t field_size) {
    const std::vector<std::byte> field = bytes(field_size);
    Result<std::string> text = OstaCompressedUnicode::decode_dstring(field);
    std::string* decoded = text.value_or_null();
    if (decoded == nullptr) {
      remember(*text.error_if_failed());
      return {};
    }
    return std::move(*decoded);
  }

  EntityId entity_id() {
    EntityId identifier;
    identifier.flags = u8();
    copy_into(identifier.identifier, bytes(EntityId::kIdentifierSize));
    copy_into(identifier.suffix, bytes(EntityId::kSuffixSize));
    return identifier;
  }

  ExtentAd extent_ad() {
    ExtentAd extent;
    extent.length = le32();
    extent.location = le32();
    return extent;
  }

  LogicalBlockAddress lb_addr() {
    LogicalBlockAddress address;
    address.logical_block_number = le32();
    address.partition_reference_number = le16();
    return address;
  }

  LogicalBlockAddress long_ad_location() {
    static_cast<void>(le32());  // Extent Length。位置の解釈には使わない
    const LogicalBlockAddress address = lb_addr();
    static_cast<void>(bytes(6));  // Implementation Use
    return address;
  }

  IcbTag icb_tag() {
    IcbTag tag;
    tag.prior_recorded_number_of_direct_entries = le32();
    tag.strategy_type = le16();
    tag.strategy_parameter = le16();
    tag.maximum_number_of_entries = le16();
    static_cast<void>(u8());  // Reserved
    tag.file_type = u8();
    tag.parent_icb = lb_addr();
    tag.flags = le16();
    return tag;
  }

  std::string cs0(std::size_t byte_count) {
    const std::vector<std::byte> field = bytes(byte_count);
    Result<std::string> text = OstaCompressedUnicode::decode_cs0(field);
    std::string* decoded = text.value_or_null();
    if (decoded == nullptr) {
      remember(*text.error_if_failed());
      return {};
    }
    return std::move(*decoded);
  }

  Timestamp timestamp() {
    Timestamp stamp;
    stamp.type_and_timezone = le16();
    stamp.year = static_cast<std::int16_t>(le16());
    stamp.month = u8();
    stamp.day = u8();
    stamp.hour = u8();
    stamp.minute = u8();
    stamp.second = u8();
    stamp.centiseconds = u8();
    stamp.hundreds_of_microseconds = u8();
    stamp.microseconds = u8();
    return stamp;
  }

  template <std::size_t N>
  void fill(std::array<std::uint8_t, N>& out) {
    copy_into(out, bytes(N));
  }

  [[nodiscard]] const Error* error_if_failed() const noexcept { return status_.error_if_failed(); }

 private:
  template <typename T>
  T take(const Result<T>& result, T fallback) {
    const T* value = result.value_or_null();
    if (value == nullptr) {
      remember(*result.error_if_failed());
      return fallback;
    }
    return *value;
  }

  void remember(const Error& error) {
    if (!status_.has_value()) {
      return;
    }
    status_ = error;
  }

  template <std::size_t N>
  static void copy_into(std::array<std::uint8_t, N>& out, std::span<const std::byte> source) {
    const std::size_t count = std::min(N, source.size());
    auto destination = out.begin();
    for (const std::byte value : source.first(count)) {
      *destination = std::to_integer<std::uint8_t>(value);
      ++destination;
    }
  }

  ByteReader& reader_;
  Result<void> status_;
};

// --- 各 descriptor のパーサ ---------------------------------------------------------

ParseResult parse_primary_volume(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<PrimaryVolumeDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->volume_descriptor_sequence_number = fields.le32();
  descriptor->primary_volume_descriptor_number = fields.le32();
  descriptor->volume_identifier = fields.dstring(kPvdVolumeIdentifierSize);
  descriptor->volume_sequence_number = fields.le16();
  descriptor->maximum_volume_sequence_number = fields.le16();
  fields.seek(72);
  descriptor->volume_set_identifier = fields.bytes(kPvdVolumeSetIdentifierSize);
  fields.seek(344);
  descriptor->application_id = fields.entity_id();
  descriptor->recording_time = fields.timestamp();
  descriptor->implementation_id = fields.entity_id();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_anchor_volume_pointer(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<AnchorVolumeDescriptorPointer>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->main_vds = fields.extent_ad();
  descriptor->reserve_vds = fields.extent_ad();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_volume_descriptor_pointer(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<VolumeDescriptorPointer>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->volume_descriptor_sequence_number = fields.le32();
  descriptor->next_vds = fields.extent_ad();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_implementation_use_volume(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<ImplementationUseVolumeDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->volume_descriptor_sequence_number = fields.le32();
  descriptor->implementation_id = fields.entity_id();
  // 52..115 は LVI Charset (charspec 64)。M1 では CS0 固定として扱い読み飛ばす。
  fields.seek(116);
  descriptor->logical_volume_identifier = fields.dstring(kLogicalVolumeIdentifierSize);
  // 244..351 は LV Info1〜3。
  fields.seek(352);
  descriptor->lv_info_implementation_id = fields.entity_id();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_partition(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<PartitionDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->volume_descriptor_sequence_number = fields.le32();
  descriptor->partition_flags = fields.le16();
  descriptor->partition_number = fields.le16();
  descriptor->partition_contents = fields.entity_id();
  fields.fill(descriptor->partition_contents_use);
  descriptor->access_type = fields.le32();
  descriptor->starting_location = fields.le32();
  descriptor->length = fields.le32();
  descriptor->implementation_id = fields.entity_id();
  fields.seek(kPartitionHeaderOffset);
  descriptor->unallocated_space_table_length = fields.le32();
  fields.seek(kPartitionHeaderOffset + kUnallocatedSpaceBitmapOffset);
  descriptor->unallocated_space_bitmap_length = fields.le32();
  descriptor->unallocated_space_bitmap_position = fields.le32();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

Result<PartitionMapRecord> read_metadata_fields(FieldReader& fields, std::size_t start,
                                                PartitionMapRecord& record) {
  if (record.length < kMetadataFieldsNeededLength) {
    return record;
  }

  fields.seek(start + kMetadataFileLocationOffset);
  record.metadata_file_location = fields.le32();
  fields.seek(start + kMetadataMirrorFileLocationOffset);
  record.metadata_mirror_file_location = fields.le32();
  fields.seek(start + kMetadataBitmapFileLocationOffset);
  record.metadata_bitmap_file_location = fields.le32();
  fields.seek(start + kMetadataAllocationUnitSizeOffset);
  record.metadata_allocation_unit_size = fields.le32();
  fields.seek(start + kMetadataAlignmentUnitSizeOffset);
  record.metadata_alignment_unit_size = fields.le16();
  fields.seek(start + kMetadataFlagsOffset);
  const std::uint8_t flags = fields.u8();
  record.metadata_duplicate_flag = (flags & kMetadataDuplicateFlagBit) != 0;

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return record;
}

Result<PartitionMapRecord> read_partition_map(FieldReader& fields, std::size_t start) {
  fields.seek(start);

  PartitionMapRecord record;
  record.type = fields.u8();
  record.length = fields.u8();
  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  // 長さ 0 を許すと次のマップへ進めず、走査が止まらなくなる。
  if (record.length < kMinPartitionMapLength) {
    return unsupported("partition map length " + std::to_string(record.length) + " is too small");
  }

  if (record.type == kPartitionMapTypeOne) {
    record.volume_sequence_number = fields.le16();
    record.partition_number = fields.le16();
    return record;
  }
  if (record.type == kPartitionMapTypeTwo) {
    fields.seek(start + kLvdPartitionMapTypeTwoIdOffset);
    record.partition_type_id = fields.entity_id();
    record.volume_sequence_number = fields.le16();
    record.partition_number = fields.le16();
    const std::string identifier = record.partition_type_id.identifier_string();
    if (identifier == kMetadataPartitionIdentifier) {
      return read_metadata_fields(fields, start, record);
    }
    return record;
  }
  // 未知の Type。長さだけを信じて読み飛ばす。判定は VolumeProbe が行う。
  return record;
}

Result<void> read_partition_maps(FieldReader& fields, LogicalVolumeDescriptor& descriptor) {
  const std::uint32_t count = descriptor.number_of_partition_maps;
  if (count > LogicalVolumeDescriptor::kMaxPartitionMaps) {
    return unsupported("logical volume declares " + std::to_string(count) +
                       " partition maps, more than the supported maximum");
  }

  descriptor.partition_maps.reserve(count);
  std::size_t offset = kLvdBaseSize;
  for (std::uint32_t index = 0; index < count; ++index) {
    Result<PartitionMapRecord> record = read_partition_map(fields, offset);
    const PartitionMapRecord* parsed = record.value_or_null();
    if (parsed == nullptr) {
      return *record.error_if_failed();
    }
    offset += parsed->length;
    descriptor.partition_maps.push_back(*parsed);
  }
  return {};
}

ParseResult parse_logical_volume(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<LogicalVolumeDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->volume_descriptor_sequence_number = fields.le32();
  // 20..83 は Descriptor Character Set (charspec 64)。UDF は CS0 固定。
  fields.seek(84);
  descriptor->logical_volume_identifier = fields.dstring(kLogicalVolumeIdentifierSize);
  descriptor->logical_block_size = fields.le32();
  descriptor->domain_id = fields.entity_id();
  descriptor->file_set_location = fields.long_ad_location();
  descriptor->map_table_length = fields.le32();
  descriptor->number_of_partition_maps = fields.le32();
  descriptor->implementation_id = fields.entity_id();
  fields.seek(432);
  descriptor->integrity_sequence = fields.extent_ad();

  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  const Result<void> maps = read_partition_maps(fields, *descriptor);
  const Error* rejected = maps.error_if_failed();
  if (rejected != nullptr) {
    return *rejected;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_unallocated_space(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<UnallocatedSpaceDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->volume_descriptor_sequence_number = fields.le32();
  descriptor->number_of_allocation_descriptors = fields.le32();
  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  const std::uint32_t count = descriptor->number_of_allocation_descriptors;
  if (count > UnallocatedSpaceDescriptor::kMaxAllocationDescriptors) {
    return unsupported("unallocated space descriptor declares " + std::to_string(count) +
                       " extents, more than the supported maximum");
  }

  fields.seek(kUsdBaseSize);
  descriptor->allocation_descriptors.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    descriptor->allocation_descriptors.push_back(fields.extent_ad());
  }

  const Error* extents = fields.error_if_failed();
  if (extents != nullptr) {
    return *extents;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_terminating(const DescriptorTag& tag, ByteReader& reader) {
  static_cast<void>(reader);  // Terminating Descriptor は本体に値を持たない
  return DescriptorPtr{std::make_unique<TerminatingDescriptor>(tag)};
}

void read_lvid_implementation_use(FieldReader& fields,
                                  LogicalVolumeIntegrityDescriptor& descriptor) {
  if (descriptor.length_of_implementation_use < kLvidImplementationUseSize) {
    return;
  }
  descriptor.implementation_id = fields.entity_id();
  descriptor.file_count = fields.le32();
  descriptor.directory_count = fields.le32();
  descriptor.minimum_read_revision = fields.le16();
  descriptor.minimum_write_revision = fields.le16();
  descriptor.maximum_write_revision = fields.le16();
  descriptor.has_implementation_use = true;
}

void read_uint32_table(FieldReader& fields, std::vector<std::uint32_t>& table,
                       std::uint32_t count) {
  table.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    table.push_back(fields.le32());
  }
}

ParseResult parse_logical_volume_integrity(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<LogicalVolumeIntegrityDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->recording_time = fields.timestamp();
  descriptor->integrity_type = fields.le32();
  descriptor->next_integrity = fields.extent_ad();
  // 40..71 は Logical Volume Contents Use。先頭 8 バイトが Next Unique Id。
  descriptor->next_unique_id = fields.le64();
  fields.seek(72);
  descriptor->number_of_partitions = fields.le32();
  descriptor->length_of_implementation_use = fields.le32();
  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  const std::uint32_t partitions = descriptor->number_of_partitions;
  if (partitions > LogicalVolumeIntegrityDescriptor::kMaxPartitions) {
    return unsupported("logical volume integrity descriptor declares " +
                       std::to_string(partitions) + " partitions, more than the supported maximum");
  }

  fields.seek(kLvidBaseSize);
  read_uint32_table(fields, descriptor->free_space_table, partitions);
  read_uint32_table(fields, descriptor->size_table, partitions);
  read_lvid_implementation_use(fields, *descriptor);

  const Error* tables = fields.error_if_failed();
  if (tables != nullptr) {
    return *tables;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_file_set(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<FileSetDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->recording_time = fields.timestamp();
  // 28..39 は Interchange Level 系。M2-b は解釈しない。
  fields.seek(40);
  descriptor->file_set_number = fields.le32();
  descriptor->file_set_descriptor_number = fields.le32();
  // 48..111 は LVID Character Set (charspec 64)。UDF は CS0 固定。
  fields.seek(112);
  descriptor->logical_volume_identifier = fields.dstring(kLogicalVolumeIdentifierSize);
  // 240..303 は File Set Character Set (charspec 64)。UDF は CS0 固定。
  fields.seek(304);
  descriptor->file_set_identifier = fields.dstring(kFsdFileSetIdentifierSize);
  // 336..399 は Copyright/Abstract File Identifier。M2-b は解釈しない。
  fields.seek(400);
  descriptor->root_directory_icb = fields.long_ad_location();
  descriptor->domain_id = fields.entity_id();
  // 448..463 は Next Extent。File Set の連結には未対応。
  fields.seek(464);
  descriptor->system_stream_directory_icb = fields.long_ad_location();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_file_identifier(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<FileIdentifierDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->file_version_number = fields.le16();
  descriptor->file_characteristics = fields.u8();
  const std::uint8_t length_of_file_identifier = fields.u8();
  descriptor->icb = fields.long_ad_location();
  fields.seek(kFidIcbUniqueIdOffset);
  descriptor->icb_unique_id = fields.le32();
  const std::uint16_t length_of_implementation_use = fields.le16();

  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  // Implementation Use の中身は M2-b では解釈しないため読み飛ばす。
  fields.seek(kFidImplementationUseOffset + length_of_implementation_use);
  descriptor->file_identifier = fields.cs0(length_of_file_identifier);

  const Error* body = fields.error_if_failed();
  if (body != nullptr) {
    return *body;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_allocation_extent(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<AllocationExtentDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->previous_allocation_extent_location = fields.le32();
  descriptor->length_of_allocation_descriptors = fields.le32();
  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  descriptor->allocation_descriptors = fields.bytes(descriptor->length_of_allocation_descriptors);

  const Error* body = fields.error_if_failed();
  if (body != nullptr) {
    return *body;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_indirect_entry(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<IndirectEntry>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->icb_tag = fields.icb_tag();
  descriptor->indirect_icb = fields.long_ad_location();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_terminal_entry(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<TerminalEntry>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->icb_tag = fields.icb_tag();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_file_entry(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<FileEntry>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->icb_tag = fields.icb_tag();
  descriptor->uid = fields.le32();
  descriptor->gid = fields.le32();
  descriptor->permissions = fields.le32();
  descriptor->file_link_count = fields.le16();
  descriptor->record_format = fields.u8();
  descriptor->record_display_attributes = fields.u8();
  descriptor->record_length = fields.le32();
  descriptor->information_length = fields.le64();
  descriptor->logical_blocks_recorded = fields.le64();
  descriptor->access_time = fields.timestamp();
  descriptor->modification_time = fields.timestamp();
  descriptor->attribute_time = fields.timestamp();
  descriptor->checkpoint = fields.le32();
  descriptor->extended_attribute_icb = fields.long_ad_location();
  descriptor->implementation_id = fields.entity_id();
  descriptor->unique_id = fields.le64();
  descriptor->length_of_extended_attributes = fields.le32();
  descriptor->length_of_allocation_descriptors = fields.le32();
  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  descriptor->extended_attributes = fields.bytes(descriptor->length_of_extended_attributes);
  descriptor->allocation_descriptors_or_embedded_data =
      fields.bytes(descriptor->length_of_allocation_descriptors);

  const Error* body = fields.error_if_failed();
  if (body != nullptr) {
    return *body;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_extended_attribute_header(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<ExtendedAttributeHeaderDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->implementation_attributes_location = fields.le32();
  descriptor->application_attributes_location = fields.le32();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_unallocated_space_entry(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<UnallocatedSpaceEntry>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->icb_tag = fields.icb_tag();
  descriptor->length_of_allocation_descriptors = fields.le32();
  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  const std::uint32_t length = descriptor->length_of_allocation_descriptors;
  if (length > UnallocatedSpaceEntry::kMaxAllocationDescriptorsBytes) {
    return unsupported("unallocated space entry declares " + std::to_string(length) +
                       " bytes of allocation descriptors, more than the supported maximum");
  }

  fields.seek(kUseBaseSize);
  descriptor->allocation_descriptors = fields.bytes(length);

  const Error* body = fields.error_if_failed();
  if (body != nullptr) {
    return *body;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_space_bitmap(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<SpaceBitmapDescriptor>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->number_of_bits = fields.le32();
  descriptor->number_of_bytes = fields.le32();
  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  if (descriptor->number_of_bytes > SpaceBitmapDescriptor::kMaxBitmapBytes) {
    return unsupported("space bitmap descriptor declares " +
                       std::to_string(descriptor->number_of_bytes) +
                       " bitmap bytes, more than the supported maximum");
  }

  fields.seek(kSbdBaseSize);
  descriptor->bitmap = fields.bytes(descriptor->number_of_bytes);

  const Error* body = fields.error_if_failed();
  if (body != nullptr) {
    return *body;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_partition_integrity_entry(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<PartitionIntegrityEntry>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->icb_tag = fields.icb_tag();
  descriptor->recording_time = fields.timestamp();
  descriptor->integrity_type = fields.u8();
  // 49..223 は Reserved。Implementation Use (224..479) は解釈しない。
  fields.seek(kPieImplementationIdOffset);
  descriptor->implementation_id = fields.entity_id();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return DescriptorPtr{std::move(descriptor)};
}

ParseResult parse_extended_file_entry(const DescriptorTag& tag, ByteReader& reader) {
  auto descriptor = std::make_unique<ExtendedFileEntry>(tag);
  FieldReader fields{reader};

  fields.seek(16);
  descriptor->icb_tag = fields.icb_tag();
  descriptor->uid = fields.le32();
  descriptor->gid = fields.le32();
  descriptor->permissions = fields.le32();
  descriptor->file_link_count = fields.le16();
  descriptor->record_format = fields.u8();
  descriptor->record_display_attributes = fields.u8();
  descriptor->record_length = fields.le32();
  descriptor->information_length = fields.le64();
  descriptor->object_size = fields.le64();
  descriptor->logical_blocks_recorded = fields.le64();
  descriptor->access_time = fields.timestamp();
  descriptor->modification_time = fields.timestamp();
  descriptor->creation_time = fields.timestamp();
  descriptor->attribute_time = fields.timestamp();
  descriptor->checkpoint = fields.le32();
  // 132..135 は Reserved。
  fields.seek(136);
  descriptor->extended_attribute_icb = fields.long_ad_location();
  descriptor->stream_directory_icb = fields.long_ad_location();
  descriptor->implementation_id = fields.entity_id();
  descriptor->unique_id = fields.le64();
  descriptor->length_of_extended_attributes = fields.le32();
  descriptor->length_of_allocation_descriptors = fields.le32();
  const Error* header = fields.error_if_failed();
  if (header != nullptr) {
    return *header;
  }

  descriptor->extended_attributes = fields.bytes(descriptor->length_of_extended_attributes);
  descriptor->allocation_descriptors_or_embedded_data =
      fields.bytes(descriptor->length_of_allocation_descriptors);

  const Error* body = fields.error_if_failed();
  if (body != nullptr) {
    return *body;
  }
  return DescriptorPtr{std::move(descriptor)};
}

struct DescriptorParserEntry {
  TagId tag_identifier;
  ParseResult (*parse)(const DescriptorTag&, ByteReader&);
};

constexpr std::array<DescriptorParserEntry, 20> kParsers{{
    {.tag_identifier = PrimaryVolumeDescriptor::kTagId, .parse = parse_primary_volume},
    {.tag_identifier = AnchorVolumeDescriptorPointer::kTagId, .parse = parse_anchor_volume_pointer},
    {.tag_identifier = VolumeDescriptorPointer::kTagId, .parse = parse_volume_descriptor_pointer},
    {.tag_identifier = ImplementationUseVolumeDescriptor::kTagId,
     .parse = parse_implementation_use_volume},
    {.tag_identifier = PartitionDescriptor::kTagId, .parse = parse_partition},
    {.tag_identifier = LogicalVolumeDescriptor::kTagId, .parse = parse_logical_volume},
    {.tag_identifier = UnallocatedSpaceDescriptor::kTagId, .parse = parse_unallocated_space},
    {.tag_identifier = TerminatingDescriptor::kTagId, .parse = parse_terminating},
    {.tag_identifier = LogicalVolumeIntegrityDescriptor::kTagId,
     .parse = parse_logical_volume_integrity},
    {.tag_identifier = FileSetDescriptor::kTagId, .parse = parse_file_set},
    {.tag_identifier = FileIdentifierDescriptor::kTagId, .parse = parse_file_identifier},
    {.tag_identifier = AllocationExtentDescriptor::kTagId, .parse = parse_allocation_extent},
    {.tag_identifier = IndirectEntry::kTagId, .parse = parse_indirect_entry},
    {.tag_identifier = TerminalEntry::kTagId, .parse = parse_terminal_entry},
    {.tag_identifier = FileEntry::kTagId, .parse = parse_file_entry},
    {.tag_identifier = ExtendedAttributeHeaderDescriptor::kTagId,
     .parse = parse_extended_attribute_header},
    {.tag_identifier = UnallocatedSpaceEntry::kTagId, .parse = parse_unallocated_space_entry},
    {.tag_identifier = SpaceBitmapDescriptor::kTagId, .parse = parse_space_bitmap},
    {.tag_identifier = PartitionIntegrityEntry::kTagId, .parse = parse_partition_integrity_entry},
    {.tag_identifier = ExtendedFileEntry::kTagId, .parse = parse_extended_file_entry},
}};

Result<void> verify_descriptor_crc(std::span<const std::byte> raw, const DescriptorTag& tag) {
  // 長さ 0 は「CRC を記録していない」を意味する。検証しない。
  if (tag.descriptor_crc_length == 0) {
    return {};
  }
  const std::size_t needed = kTagSize + tag.descriptor_crc_length;
  if (raw.size() < needed) {
    return Error{.code = ErrorCode::kTruncatedDescriptor,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "descriptor CRC covers " + std::to_string(needed) + " bytes but only " +
                           std::to_string(raw.size()) + " are available"};
  }
  const std::uint16_t crc = crc_ccitt(raw.subspan(kTagSize, tag.descriptor_crc_length));
  if (crc != tag.descriptor_crc) {
    return Error{.code = ErrorCode::kBadTagCrc,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "descriptor CRC mismatch"};
  }
  return {};
}

}  // namespace

std::uint8_t compute_tag_checksum(std::span<const std::byte, kDescriptorTagSize> tag) noexcept {
  unsigned int sum = 0;
  for (std::size_t index = 0; index < kTagSize; ++index) {
    if (index == kTagChecksumOffset) {
      continue;
    }
    sum += std::to_integer<unsigned int>(tag[index]);
  }
  return static_cast<std::uint8_t>(sum & 0xFFU);
}

Result<DescriptorTag> DescriptorFactory::verify_tag(std::span<const std::byte> raw,
                                                    Lba expected_lba) {
  ByteReader reader{raw};
  FieldReader fields{reader};
  DescriptorTag tag;
  tag.identifier = fields.le16();
  tag.descriptor_version = fields.le16();
  const std::uint8_t checksum = fields.u8();
  fields.seek(6);  // 5 バイト目は Reserved
  tag.serial_number = fields.le16();
  tag.descriptor_crc = fields.le16();
  tag.descriptor_crc_length = fields.le16();
  tag.tag_location = fields.le32();

  const Error* failure = fields.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }

  if (compute_tag_checksum(raw.first<kDescriptorTagSize>()) != checksum) {
    return Error{.code = ErrorCode::kBadTagChecksum,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "descriptor tag checksum mismatch"};
  }

  const Result<void> crc = verify_descriptor_crc(raw, tag);
  const Error* mismatch = crc.error_if_failed();
  if (mismatch != nullptr) {
    return *mismatch;
  }

  if (tag.tag_location != expected_lba) {
    return Error{.code = ErrorCode::kTagLocationMismatch,
                 .sense = std::nullopt,
                 .lba = expected_lba,
                 .detail = "descriptor records location " + std::to_string(tag.tag_location)};
  }

  if (tag.descriptor_version < kMinDescriptorVersion) {
    return unsupported("descriptor version " + std::to_string(tag.descriptor_version) +
                       " is older than ECMA-167 2nd edition");
  }
  if (tag.descriptor_version > kMaxDescriptorVersion) {
    return unsupported("descriptor version " + std::to_string(tag.descriptor_version) +
                       " is newer than ECMA-167 3rd edition");
  }

  return tag;
}

Result<std::unique_ptr<Descriptor>> DescriptorFactory::parse(std::span<const std::byte> raw,
                                                             Lba expected_lba) {
  const Result<DescriptorTag> tag = verify_tag(raw, expected_lba);
  const DescriptorTag* verified = tag.value_or_null();
  if (verified == nullptr) {
    return *tag.error_if_failed();
  }

  ByteReader reader{raw};
  for (const DescriptorParserEntry& entry : kParsers) {
    if (entry.tag_identifier != verified->identifier) {
      continue;
    }
    return entry.parse(*verified, reader);
  }
  return DescriptorPtr{std::make_unique<UnknownDescriptor>(*verified)};
}

std::optional<std::uint64_t> DescriptorFactory::recover_record_length(
    std::span<const std::byte> raw, Lba expected_lba) {
  const Result<DescriptorTag> tag = verify_tag(raw, expected_lba);
  const DescriptorTag* verified = tag.value_or_null();
  if (verified == nullptr) {
    return std::nullopt;
  }
  const std::uint64_t record_length = std::uint64_t{16} + verified->descriptor_crc_length;
  return (record_length + 3) & ~std::uint64_t{3};
}

}  // namespace rurifs
