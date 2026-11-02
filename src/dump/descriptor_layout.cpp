#include "blurayfs/dump/descriptor_layout.hpp"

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

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/dump/reporter.hpp"
#include "blurayfs/udf/byte_reader.hpp"
#include "blurayfs/udf/crc_ccitt.hpp"
#include "blurayfs/udf/descriptor.hpp"
#include "blurayfs/udf/icb_reader.hpp"
#include "blurayfs/udf/osta_compressed_unicode.hpp"

namespace blurayfs {

namespace {

constexpr std::size_t kTagSize = 16;
constexpr std::size_t kTagChecksumOffset = 4;
constexpr std::size_t kCrcLengthOffset = 10;
constexpr std::size_t kTagLocationOffset = 12;
constexpr TagId kFirstFileStructureTag = 256;

[[nodiscard]] std::optional<std::uint64_t> read_little_endian(ByteReader& reader,
                                                              std::size_t length) {
  std::uint64_t value = 0;
  for (std::size_t index = 0; index < length; ++index) {
    const Result<std::uint8_t> byte = reader.u8();
    const std::uint8_t* read = byte.value_or_null();
    if (read == nullptr) {
      return std::nullopt;
    }
    value |= std::uint64_t{*read} << (8U * index);
  }
  return value;
}

[[nodiscard]] std::uint64_t field_integer(std::span<const std::byte> field) {
  ByteReader reader{field};
  return read_little_endian(reader, field.size()).value_or(0);
}

[[nodiscard]] bool is_all_zero(std::span<const std::byte> bytes) noexcept {
  return std::ranges::all_of(bytes, [](std::byte value) { return value == std::byte{0}; });
}

[[nodiscard]] std::string ok_or_mismatch(bool matches) { return matches ? " (ok)" : " (mismatch)"; }

[[nodiscard]] std::optional<std::string> unsigned_field(std::span<const std::byte> /*block*/,
                                                        std::span<const std::byte> field) {
  return std::to_string(field_integer(field));
}

[[nodiscard]] std::optional<std::string> checksum_field(std::span<const std::byte> block,
                                                        std::span<const std::byte> field) {
  ByteReader reader{block};
  unsigned int sum = 0;
  for (std::size_t index = 0; index < kTagSize; ++index) {
    const std::uint64_t byte = read_little_endian(reader, 1).value_or(0);
    sum += index == kTagChecksumOffset ? 0U : static_cast<unsigned int>(byte);
  }
  const std::uint64_t recorded = field_integer(field);
  return std::to_string(recorded) + ok_or_mismatch((sum & 0xFFU) == recorded);
}

[[nodiscard]] std::optional<std::string> crc_field(std::span<const std::byte> block,
                                                   std::span<const std::byte> field) {
  ByteReader reader{block};
  static_cast<void>(reader.seek(kCrcLengthOffset));
  const auto length = static_cast<std::size_t>(read_little_endian(reader, 2).value_or(0));
  static_cast<void>(reader.seek(kTagSize));
  const Result<std::span<const std::byte>> covered = reader.bytes(length);
  const std::span<const std::byte>* bytes = covered.value_or_null();
  const std::uint64_t recorded = field_integer(field);
  if (bytes == nullptr) {
    return std::to_string(recorded) + " (crc length exceeds the block)";
  }
  return std::to_string(recorded) + ok_or_mismatch(crc_ccitt(*bytes) == recorded);
}

[[nodiscard]] std::optional<std::string> extent_field(std::span<const std::byte> /*block*/,
                                                      std::span<const std::byte> field) {
  ByteReader reader{field};
  const std::uint64_t length = read_little_endian(reader, 4).value_or(0);
  const std::uint64_t location = read_little_endian(reader, 4).value_or(0);
  return "length=" + std::to_string(length) + " location=" + std::to_string(location);
}

[[nodiscard]] std::string lb_addr_text(ByteReader& reader) {
  const std::uint64_t block_number = read_little_endian(reader, 4).value_or(0);
  const std::uint64_t partition = read_little_endian(reader, 2).value_or(0);
  return "lbn=" + std::to_string(block_number) + " partition=" + std::to_string(partition);
}

[[nodiscard]] std::optional<std::string> lb_addr_field(std::span<const std::byte> /*block*/,
                                                       std::span<const std::byte> field) {
  ByteReader reader{field};
  return lb_addr_text(reader);
}

[[nodiscard]] std::optional<std::string> long_ad_field(std::span<const std::byte> /*block*/,
                                                       std::span<const std::byte> field) {
  ByteReader reader{field};
  const std::uint64_t length = read_little_endian(reader, 4).value_or(0);
  return "length=" + std::to_string(length) + ' ' + lb_addr_text(reader);
}

[[nodiscard]] std::optional<std::string> timestamp_field(std::span<const std::byte> /*block*/,
                                                         std::span<const std::byte> field) {
  ByteReader reader{field};
  Timestamp stamp;
  stamp.type_and_timezone = static_cast<std::uint16_t>(read_little_endian(reader, 2).value_or(0));
  stamp.year = static_cast<std::int16_t>(read_little_endian(reader, 2).value_or(0));
  for (std::uint8_t* part :
       {&stamp.month, &stamp.day, &stamp.hour, &stamp.minute, &stamp.second, &stamp.centiseconds,
        &stamp.hundreds_of_microseconds, &stamp.microseconds}) {
    *part = static_cast<std::uint8_t>(read_little_endian(reader, 1).value_or(0));
  }
  if (has_out_of_range_fields(stamp)) {
    return std::nullopt;
  }
  return format_iso8601(to_time_point(stamp));
}

[[nodiscard]] std::optional<std::string> regid_field(std::span<const std::byte> /*block*/,
                                                     std::span<const std::byte> field) {
  ByteReader reader{field};
  EntityId id;
  id.flags = static_cast<std::uint8_t>(read_little_endian(reader, 1).value_or(0));
  for (std::uint8_t& letter : id.identifier) {
    letter = static_cast<std::uint8_t>(read_little_endian(reader, 1).value_or(0));
  }
  return '"' + id.identifier_string() + '"';
}

[[nodiscard]] std::optional<std::string> dstring_field(std::span<const std::byte> /*block*/,
                                                       std::span<const std::byte> field) {
  const Result<std::string> decoded = OstaCompressedUnicode::decode_dstring(field);
  const std::string* text = decoded.value_or_null();
  if (text == nullptr) {
    return "(not a valid dstring)";
  }
  return '"' + *text + '"';
}

[[nodiscard]] std::optional<std::string> charspec_field(std::span<const std::byte> /*block*/,
                                                        std::span<const std::byte> field) {
  ByteReader reader{field};
  return "type=" + std::to_string(read_little_endian(reader, 1).value_or(0));
}

[[nodiscard]] std::optional<std::string> file_identifier_field(std::span<const std::byte> /*block*/,
                                                               std::span<const std::byte> field) {
  const Result<std::string> decoded = OstaCompressedUnicode::decode_cs0(field);
  const std::string* text = decoded.value_or_null();
  if (text == nullptr) {
    return "(not a valid file identifier)";
  }
  return '"' + *text + '"';
}

[[nodiscard]] std::optional<std::string> bytes_field(std::span<const std::byte> /*block*/,
                                                     std::span<const std::byte> field) {
  return is_all_zero(field) ? "(all zero)" : "-";
}

using FieldDecoder = std::optional<std::string> (*)(std::span<const std::byte> block,
                                                    std::span<const std::byte> field);

struct FieldSpec {
  std::size_t offset;
  std::size_t length;
  std::string_view name;
  FieldDecoder decode;
};

constexpr std::array<FieldSpec, 8> kTagFields{{
    {.offset = 0, .length = 2, .name = "Tag Identifier", .decode = unsigned_field},
    {.offset = 2, .length = 2, .name = "Descriptor Version", .decode = unsigned_field},
    {.offset = 4, .length = 1, .name = "Tag Checksum", .decode = checksum_field},
    {.offset = 5, .length = 1, .name = "Reserved", .decode = bytes_field},
    {.offset = 6, .length = 2, .name = "Tag Serial Number", .decode = unsigned_field},
    {.offset = 8, .length = 2, .name = "Descriptor CRC", .decode = crc_field},
    {.offset = 10, .length = 2, .name = "Descriptor CRC Length", .decode = unsigned_field},
    {.offset = 12, .length = 4, .name = "Tag Location", .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 8> kIcbTagFields{{
    {.offset = 16,
     .length = 4,
     .name = "ICB Tag: Prior Recorded Number of Direct Entries",
     .decode = unsigned_field},
    {.offset = 20, .length = 2, .name = "ICB Tag: Strategy Type", .decode = unsigned_field},
    {.offset = 22, .length = 2, .name = "ICB Tag: Strategy Parameter", .decode = bytes_field},
    {.offset = 24,
     .length = 2,
     .name = "ICB Tag: Maximum Number of Entries",
     .decode = unsigned_field},
    {.offset = 26, .length = 1, .name = "ICB Tag: Reserved", .decode = bytes_field},
    {.offset = 27, .length = 1, .name = "ICB Tag: File Type", .decode = unsigned_field},
    {.offset = 28, .length = 6, .name = "ICB Tag: Parent ICB Location", .decode = lb_addr_field},
    {.offset = 34, .length = 2, .name = "ICB Tag: Flags", .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 21> kPrimaryVolume{{
    {.offset = 16,
     .length = 4,
     .name = "Volume Descriptor Sequence Number",
     .decode = unsigned_field},
    {.offset = 20,
     .length = 4,
     .name = "Primary Volume Descriptor Number",
     .decode = unsigned_field},
    {.offset = 24, .length = 32, .name = "Volume Identifier", .decode = dstring_field},
    {.offset = 56, .length = 2, .name = "Volume Sequence Number", .decode = unsigned_field},
    {.offset = 58, .length = 2, .name = "Maximum Volume Sequence Number", .decode = unsigned_field},
    {.offset = 60, .length = 2, .name = "Interchange Level", .decode = unsigned_field},
    {.offset = 62, .length = 2, .name = "Maximum Interchange Level", .decode = unsigned_field},
    {.offset = 64, .length = 4, .name = "Character Set List", .decode = unsigned_field},
    {.offset = 68, .length = 4, .name = "Maximum Character Set List", .decode = unsigned_field},
    {.offset = 72, .length = 128, .name = "Volume Set Identifier", .decode = dstring_field},
    {.offset = 200, .length = 64, .name = "Descriptor Character Set", .decode = charspec_field},
    {.offset = 264, .length = 64, .name = "Explanatory Character Set", .decode = charspec_field},
    {.offset = 328, .length = 8, .name = "Volume Abstract", .decode = extent_field},
    {.offset = 336, .length = 8, .name = "Volume Copyright Notice", .decode = extent_field},
    {.offset = 344, .length = 32, .name = "Application Identifier", .decode = regid_field},
    {.offset = 376, .length = 12, .name = "Recording Date and Time", .decode = timestamp_field},
    {.offset = 388, .length = 32, .name = "Implementation Identifier", .decode = regid_field},
    {.offset = 420, .length = 64, .name = "Implementation Use", .decode = bytes_field},
    {.offset = 484,
     .length = 4,
     .name = "Predecessor Volume Descriptor Sequence Location",
     .decode = unsigned_field},
    {.offset = 488, .length = 2, .name = "Flags", .decode = unsigned_field},
    {.offset = 490, .length = 22, .name = "Reserved", .decode = bytes_field},
}};

constexpr std::array<FieldSpec, 3> kAnchorVolumePointer{{
    {.offset = 16,
     .length = 8,
     .name = "Main Volume Descriptor Sequence Extent",
     .decode = extent_field},
    {.offset = 24,
     .length = 8,
     .name = "Reserve Volume Descriptor Sequence Extent",
     .decode = extent_field},
    {.offset = 32, .length = 480, .name = "Reserved", .decode = bytes_field},
}};

constexpr std::array<FieldSpec, 3> kVolumeDescriptorPointer{{
    {.offset = 16,
     .length = 4,
     .name = "Volume Descriptor Sequence Number",
     .decode = unsigned_field},
    {.offset = 20,
     .length = 8,
     .name = "Next Volume Descriptor Sequence Extent",
     .decode = extent_field},
    {.offset = 28, .length = 484, .name = "Reserved", .decode = bytes_field},
}};

constexpr std::array<FieldSpec, 3> kImplementationUseVolume{{
    {.offset = 16,
     .length = 4,
     .name = "Volume Descriptor Sequence Number",
     .decode = unsigned_field},
    {.offset = 20, .length = 32, .name = "Implementation Identifier", .decode = regid_field},
    {.offset = 52, .length = 460, .name = "Implementation Use", .decode = bytes_field},
}};

constexpr std::array<FieldSpec, 10> kPartition{{
    {.offset = 16,
     .length = 4,
     .name = "Volume Descriptor Sequence Number",
     .decode = unsigned_field},
    {.offset = 20, .length = 2, .name = "Partition Flags", .decode = unsigned_field},
    {.offset = 22, .length = 2, .name = "Partition Number", .decode = unsigned_field},
    {.offset = 24, .length = 32, .name = "Partition Contents", .decode = regid_field},
    {.offset = 56, .length = 128, .name = "Partition Contents Use", .decode = bytes_field},
    {.offset = 184, .length = 4, .name = "Access Type", .decode = unsigned_field},
    {.offset = 188, .length = 4, .name = "Partition Starting Location", .decode = unsigned_field},
    {.offset = 192, .length = 4, .name = "Partition Length", .decode = unsigned_field},
    {.offset = 196, .length = 32, .name = "Implementation Identifier", .decode = regid_field},
    {.offset = 228, .length = 128, .name = "Implementation Use", .decode = bytes_field},
}};

constexpr std::array<FieldSpec, 11> kLogicalVolume{{
    {.offset = 16,
     .length = 4,
     .name = "Volume Descriptor Sequence Number",
     .decode = unsigned_field},
    {.offset = 20, .length = 64, .name = "Descriptor Character Set", .decode = charspec_field},
    {.offset = 84, .length = 128, .name = "Logical Volume Identifier", .decode = dstring_field},
    {.offset = 212, .length = 4, .name = "Logical Block Size", .decode = unsigned_field},
    {.offset = 216, .length = 32, .name = "Domain Identifier", .decode = regid_field},
    {.offset = 248, .length = 16, .name = "File Set Descriptor Location", .decode = long_ad_field},
    {.offset = 264, .length = 4, .name = "Map Table Length", .decode = unsigned_field},
    {.offset = 268, .length = 4, .name = "Number of Partition Maps", .decode = unsigned_field},
    {.offset = 272, .length = 32, .name = "Implementation Identifier", .decode = regid_field},
    {.offset = 304, .length = 128, .name = "Implementation Use", .decode = bytes_field},
    {.offset = 432, .length = 8, .name = "Integrity Sequence Extent", .decode = extent_field},
}};

constexpr std::array<FieldSpec, 2> kUnallocatedSpace{{
    {.offset = 16,
     .length = 4,
     .name = "Volume Descriptor Sequence Number",
     .decode = unsigned_field},
    {.offset = 20,
     .length = 4,
     .name = "Number of Allocation Descriptors",
     .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 1> kTerminating{{
    {.offset = 16, .length = 496, .name = "Reserved", .decode = bytes_field},
}};

constexpr std::array<FieldSpec, 6> kLogicalVolumeIntegrity{{
    {.offset = 16, .length = 12, .name = "Recording Date and Time", .decode = timestamp_field},
    {.offset = 28, .length = 4, .name = "Integrity Type", .decode = unsigned_field},
    {.offset = 32, .length = 8, .name = "Next Integrity Extent", .decode = extent_field},
    {.offset = 40, .length = 32, .name = "Logical Volume Contents Use", .decode = bytes_field},
    {.offset = 72, .length = 4, .name = "Number of Partitions", .decode = unsigned_field},
    {.offset = 76, .length = 4, .name = "Length of Implementation Use", .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 18> kFileSet{{
    {.offset = 16, .length = 12, .name = "Recording Date and Time", .decode = timestamp_field},
    {.offset = 28, .length = 2, .name = "Interchange Level", .decode = unsigned_field},
    {.offset = 30, .length = 2, .name = "Maximum Interchange Level", .decode = unsigned_field},
    {.offset = 32, .length = 4, .name = "Character Set List", .decode = unsigned_field},
    {.offset = 36, .length = 4, .name = "Maximum Character Set List", .decode = unsigned_field},
    {.offset = 40, .length = 4, .name = "File Set Number", .decode = unsigned_field},
    {.offset = 44, .length = 4, .name = "File Set Descriptor Number", .decode = unsigned_field},
    {.offset = 48,
     .length = 64,
     .name = "Logical Volume Identifier Character Set",
     .decode = charspec_field},
    {.offset = 112, .length = 128, .name = "Logical Volume Identifier", .decode = dstring_field},
    {.offset = 240, .length = 64, .name = "File Set Character Set", .decode = charspec_field},
    {.offset = 304, .length = 32, .name = "File Set Identifier", .decode = dstring_field},
    {.offset = 336, .length = 32, .name = "Copyright File Identifier", .decode = dstring_field},
    {.offset = 368, .length = 32, .name = "Abstract File Identifier", .decode = dstring_field},
    {.offset = 400, .length = 16, .name = "Root Directory ICB", .decode = long_ad_field},
    {.offset = 416, .length = 32, .name = "Domain Identifier", .decode = regid_field},
    {.offset = 448, .length = 16, .name = "Next Extent", .decode = long_ad_field},
    {.offset = 464, .length = 16, .name = "System Stream Directory ICB", .decode = long_ad_field},
    {.offset = 480, .length = 32, .name = "Reserved", .decode = bytes_field},
}};

constexpr std::array<FieldSpec, 5> kFileIdentifier{{
    {.offset = 16, .length = 2, .name = "File Version Number", .decode = unsigned_field},
    {.offset = 18, .length = 1, .name = "File Characteristics", .decode = unsigned_field},
    {.offset = 19, .length = 1, .name = "Length of File Identifier", .decode = unsigned_field},
    {.offset = 20, .length = 16, .name = "ICB", .decode = long_ad_field},
    {.offset = 36, .length = 2, .name = "Length of Implementation Use", .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 2> kAllocationExtent{{
    {.offset = 16,
     .length = 4,
     .name = "Previous Allocation Extent Location",
     .decode = unsigned_field},
    {.offset = 20,
     .length = 4,
     .name = "Length of Allocation Descriptors",
     .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 1> kIndirectEntry{{
    {.offset = 36, .length = 16, .name = "Indirect ICB", .decode = long_ad_field},
}};

constexpr std::array<FieldSpec, 18> kFileEntry{{
    {.offset = 36, .length = 4, .name = "Uid", .decode = unsigned_field},
    {.offset = 40, .length = 4, .name = "Gid", .decode = unsigned_field},
    {.offset = 44, .length = 4, .name = "Permissions", .decode = unsigned_field},
    {.offset = 48, .length = 2, .name = "File Link Count", .decode = unsigned_field},
    {.offset = 50, .length = 1, .name = "Record Format", .decode = unsigned_field},
    {.offset = 51, .length = 1, .name = "Record Display Attributes", .decode = unsigned_field},
    {.offset = 52, .length = 4, .name = "Record Length", .decode = unsigned_field},
    {.offset = 56, .length = 8, .name = "Information Length", .decode = unsigned_field},
    {.offset = 64, .length = 8, .name = "Logical Blocks Recorded", .decode = unsigned_field},
    {.offset = 72, .length = 12, .name = "Access Date and Time", .decode = timestamp_field},
    {.offset = 84, .length = 12, .name = "Modification Date and Time", .decode = timestamp_field},
    {.offset = 96, .length = 12, .name = "Attribute Date and Time", .decode = timestamp_field},
    {.offset = 108, .length = 4, .name = "Checkpoint", .decode = unsigned_field},
    {.offset = 112, .length = 16, .name = "Extended Attribute ICB", .decode = long_ad_field},
    {.offset = 128, .length = 32, .name = "Implementation Identifier", .decode = regid_field},
    {.offset = 160, .length = 8, .name = "Unique ID", .decode = unsigned_field},
    {.offset = 168, .length = 4, .name = "Length of Extended Attributes", .decode = unsigned_field},
    {.offset = 172,
     .length = 4,
     .name = "Length of Allocation Descriptors",
     .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 2> kExtendedAttributeHeader{{
    {.offset = 16,
     .length = 4,
     .name = "Implementation Attributes Location",
     .decode = unsigned_field},
    {.offset = 20,
     .length = 4,
     .name = "Application Attributes Location",
     .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 1> kUnallocatedSpaceEntry{{
    {.offset = 36,
     .length = 4,
     .name = "Length of Allocation Descriptors",
     .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 2> kSpaceBitmap{{
    {.offset = 16, .length = 4, .name = "Number of Bits", .decode = unsigned_field},
    {.offset = 20, .length = 4, .name = "Number of Bytes", .decode = unsigned_field},
}};

constexpr std::array<FieldSpec, 5> kPartitionIntegrity{{
    {.offset = 36, .length = 12, .name = "Recording Date and Time", .decode = timestamp_field},
    {.offset = 48, .length = 1, .name = "Integrity Type", .decode = unsigned_field},
    {.offset = 49, .length = 175, .name = "Reserved", .decode = bytes_field},
    {.offset = 224, .length = 32, .name = "Implementation Identifier", .decode = regid_field},
    {.offset = 256, .length = 256, .name = "Implementation Use", .decode = bytes_field},
}};

constexpr std::array<FieldSpec, 22> kExtendedFileEntry{{
    {.offset = 36, .length = 4, .name = "Uid", .decode = unsigned_field},
    {.offset = 40, .length = 4, .name = "Gid", .decode = unsigned_field},
    {.offset = 44, .length = 4, .name = "Permissions", .decode = unsigned_field},
    {.offset = 48, .length = 2, .name = "File Link Count", .decode = unsigned_field},
    {.offset = 50, .length = 1, .name = "Record Format", .decode = unsigned_field},
    {.offset = 51, .length = 1, .name = "Record Display Attributes", .decode = unsigned_field},
    {.offset = 52, .length = 4, .name = "Record Length", .decode = unsigned_field},
    {.offset = 56, .length = 8, .name = "Information Length", .decode = unsigned_field},
    {.offset = 64, .length = 8, .name = "Object Size", .decode = unsigned_field},
    {.offset = 72, .length = 8, .name = "Logical Blocks Recorded", .decode = unsigned_field},
    {.offset = 80, .length = 12, .name = "Access Date and Time", .decode = timestamp_field},
    {.offset = 92, .length = 12, .name = "Modification Date and Time", .decode = timestamp_field},
    {.offset = 104, .length = 12, .name = "Creation Date and Time", .decode = timestamp_field},
    {.offset = 116, .length = 12, .name = "Attribute Date and Time", .decode = timestamp_field},
    {.offset = 128, .length = 4, .name = "Checkpoint", .decode = unsigned_field},
    {.offset = 132, .length = 4, .name = "Reserved", .decode = bytes_field},
    {.offset = 136, .length = 16, .name = "Extended Attribute ICB", .decode = long_ad_field},
    {.offset = 152, .length = 16, .name = "Stream Directory ICB", .decode = long_ad_field},
    {.offset = 168, .length = 32, .name = "Implementation Identifier", .decode = regid_field},
    {.offset = 200, .length = 8, .name = "Unique ID", .decode = unsigned_field},
    {.offset = 208, .length = 4, .name = "Length of Extended Attributes", .decode = unsigned_field},
    {.offset = 212,
     .length = 4,
     .name = "Length of Allocation Descriptors",
     .decode = unsigned_field},
}};

constexpr std::string_view kFileIdentifierName = "FileIdentifierDescriptor";

struct DescriptorLayout {
  TagId tag_identifier;
  std::string_view name;
  bool has_icb_tag;
  std::span<const FieldSpec> fields;
};

constexpr std::array<DescriptorLayout, 20> kLayouts{{
    {.tag_identifier = 1,
     .name = "PrimaryVolumeDescriptor",
     .has_icb_tag = false,
     .fields = kPrimaryVolume},
    {.tag_identifier = 2,
     .name = "AnchorVolumeDescriptorPointer",
     .has_icb_tag = false,
     .fields = kAnchorVolumePointer},
    {.tag_identifier = 3,
     .name = "VolumeDescriptorPointer",
     .has_icb_tag = false,
     .fields = kVolumeDescriptorPointer},
    {.tag_identifier = 4,
     .name = "ImplementationUseVolumeDescriptor",
     .has_icb_tag = false,
     .fields = kImplementationUseVolume},
    {.tag_identifier = 5,
     .name = "PartitionDescriptor",
     .has_icb_tag = false,
     .fields = kPartition},
    {.tag_identifier = 6,
     .name = "LogicalVolumeDescriptor",
     .has_icb_tag = false,
     .fields = kLogicalVolume},
    {.tag_identifier = 7,
     .name = "UnallocatedSpaceDescriptor",
     .has_icb_tag = false,
     .fields = kUnallocatedSpace},
    {.tag_identifier = 8,
     .name = "TerminatingDescriptor",
     .has_icb_tag = false,
     .fields = kTerminating},
    {.tag_identifier = 9,
     .name = "LogicalVolumeIntegrityDescriptor",
     .has_icb_tag = false,
     .fields = kLogicalVolumeIntegrity},
    {.tag_identifier = 256, .name = "FileSetDescriptor", .has_icb_tag = false, .fields = kFileSet},
    {.tag_identifier = 257,
     .name = kFileIdentifierName,
     .has_icb_tag = false,
     .fields = kFileIdentifier},
    {.tag_identifier = 258,
     .name = "AllocationExtentDescriptor",
     .has_icb_tag = false,
     .fields = kAllocationExtent},
    {.tag_identifier = 259, .name = "IndirectEntry", .has_icb_tag = true, .fields = kIndirectEntry},
    {.tag_identifier = 260, .name = "TerminalEntry", .has_icb_tag = true, .fields = {}},
    {.tag_identifier = 261, .name = "FileEntry", .has_icb_tag = true, .fields = kFileEntry},
    {.tag_identifier = 262,
     .name = "ExtendedAttributeHeaderDescriptor",
     .has_icb_tag = false,
     .fields = kExtendedAttributeHeader},
    {.tag_identifier = 263,
     .name = "UnallocatedSpaceEntry",
     .has_icb_tag = true,
     .fields = kUnallocatedSpaceEntry},
    {.tag_identifier = 264,
     .name = "SpaceBitmapDescriptor",
     .has_icb_tag = false,
     .fields = kSpaceBitmap},
    {.tag_identifier = 265,
     .name = "PartitionIntegrityEntry",
     .has_icb_tag = true,
     .fields = kPartitionIntegrity},
    {.tag_identifier = 266,
     .name = "ExtendedFileEntry",
     .has_icb_tag = true,
     .fields = kExtendedFileEntry},
}};

[[nodiscard]] const DescriptorLayout* find_layout(TagId tag_identifier) noexcept {
  for (const DescriptorLayout& layout : kLayouts) {
    if (layout.tag_identifier == tag_identifier) {
      return &layout;
    }
  }
  return nullptr;
}

[[nodiscard]] bool append_field(std::span<const std::byte> block, const FieldSpec& spec,
                                std::vector<AnnotatedField>& fields) {
  if (spec.length == 0) {
    return true;
  }
  ByteReader reader{block};
  if (!reader.seek(spec.offset).has_value()) {
    return false;
  }
  const Result<std::span<const std::byte>> read = reader.bytes(spec.length);
  const std::span<const std::byte>* field = read.value_or_null();
  if (field == nullptr) {
    return false;
  }
  fields.push_back(AnnotatedField{.offset = spec.offset,
                                  .length = spec.length,
                                  .name = std::string{spec.name},
                                  .value = spec.decode(block, *field)});
  return true;
}

[[nodiscard]] bool append_fields(std::span<const std::byte> block, std::span<const FieldSpec> specs,
                                 std::vector<AnnotatedField>& fields) {
  return std::ranges::all_of(
      specs, [&](const FieldSpec& spec) { return append_field(block, spec, fields); });
}

constexpr std::size_t kLvidTablesOffset = 80;
constexpr std::size_t kLvidPartitionCountOffset = 72;

void append_integrity_tables(std::span<const std::byte> block,
                             std::vector<AnnotatedField>& fields) {
  ByteReader reader{block};
  if (!reader.seek(kLvidPartitionCountOffset).has_value()) {
    return;
  }
  const std::optional<std::uint64_t> partitions = read_little_endian(reader, 4);
  if (!partitions.has_value()) {
    return;
  }
  const std::size_t table_bytes = std::min(static_cast<std::size_t>(*partitions) * 4, block.size());
  const std::size_t use = kLvidTablesOffset + (2 * table_bytes);
  const std::array<FieldSpec, 8> specs{{
      {.offset = kLvidTablesOffset,
       .length = table_bytes,
       .name = "Free Space Table",
       .decode = bytes_field},
      {.offset = kLvidTablesOffset + table_bytes,
       .length = table_bytes,
       .name = "Size Table",
       .decode = bytes_field},
      {.offset = use,
       .length = 32,
       .name = "Implementation Use: Implementation ID",
       .decode = regid_field},
      {.offset = use + 32,
       .length = 4,
       .name = "Implementation Use: Number of Files",
       .decode = unsigned_field},
      {.offset = use + 36,
       .length = 4,
       .name = "Implementation Use: Number of Directories",
       .decode = unsigned_field},
      {.offset = use + 40,
       .length = 2,
       .name = "Implementation Use: Minimum UDF Read Revision",
       .decode = unsigned_field},
      {.offset = use + 42,
       .length = 2,
       .name = "Implementation Use: Minimum UDF Write Revision",
       .decode = unsigned_field},
      {.offset = use + 44,
       .length = 2,
       .name = "Implementation Use: Maximum UDF Write Revision",
       .decode = unsigned_field},
  }};
  static_cast<void>(append_fields(block, specs, fields));
}

void append_rest(std::span<const std::byte> block, std::vector<AnnotatedField>& fields) {
  const std::size_t end = fields.back().offset + fields.back().length;
  if (end >= block.size()) {
    return;
  }
  const FieldSpec rest{
      .offset = end, .length = block.size() - end, .name = "(rest)", .decode = bytes_field};
  static_cast<void>(append_field(block, rest, fields));
}

[[nodiscard]] Error block_problem(Lba lba, ErrorCode code, std::string detail) {
  return Error{.code = code, .sense = std::nullopt, .lba = lba, .detail = std::move(detail)};
}

[[nodiscard]] std::uint64_t integer_at(std::span<const std::byte> block, std::size_t offset,
                                       std::size_t length) {
  ByteReader reader{block};
  static_cast<void>(reader.seek(offset));
  return read_little_endian(reader, length).value_or(0);
}

constexpr std::size_t kFileIdentifierFixedSize = 38;
constexpr std::size_t kFileIdentifierLengthOffset = 19;
constexpr std::size_t kImplementationUseLengthOffset = 36;

void append_file_identifier_parts(std::span<const std::byte> block,
                                  std::vector<AnnotatedField>& fields) {
  const auto use_length =
      static_cast<std::size_t>(integer_at(block, kImplementationUseLengthOffset, 2));
  const auto identifier_length =
      static_cast<std::size_t>(integer_at(block, kFileIdentifierLengthOffset, 1));
  const std::size_t identifier_offset = kFileIdentifierFixedSize + use_length;
  const std::size_t end = identifier_offset + identifier_length;
  const std::array<FieldSpec, 3> specs{{
      {.offset = kFileIdentifierFixedSize,
       .length = use_length,
       .name = "Implementation Use",
       .decode = bytes_field},
      {.offset = identifier_offset,
       .length = identifier_length,
       .name = "File Identifier",
       .decode = file_identifier_field},
      {.offset = end,
       .length = ((end + 3) & ~std::size_t{3}) - end,
       .name = "Padding",
       .decode = bytes_field},
  }};
  static_cast<void>(append_fields(block, specs, fields));
}

[[nodiscard]] AnnotatedBlock annotate_at(std::span<const std::byte> whole, std::size_t offset,
                                         Lba lba) {
  const std::span<const std::byte> block = whole.subspan(offset);
  AnnotatedBlock annotated{.lba = lba,
                           .offset = offset,
                           .descriptor = {},
                           .all_zero = false,
                           .problem = std::nullopt,
                           .fields = {}};
  if (is_all_zero(block)) {
    annotated.all_zero = true;
    return annotated;
  }
  if (block.size() < kTagSize) {
    annotated.problem = block_problem(lba, ErrorCode::kTruncatedDescriptor,
                                      "block is shorter than a descriptor tag");
    return annotated;
  }
  const auto tag_identifier = static_cast<TagId>(integer_at(block, 0, 2));
  const Lba expected =
      tag_identifier >= kFirstFileStructureTag ? integer_at(block, kTagLocationOffset, 4) : lba;
  const Result<std::unique_ptr<Descriptor>> parsed = DescriptorFactory::parse(block, expected);
  const Error* failure = parsed.error_if_failed();
  if (failure != nullptr && failure->code == ErrorCode::kBadTagChecksum) {
    annotated.problem = block_problem(lba, failure->code, failure->detail);
    return annotated;
  }
  const DescriptorLayout* layout = find_layout(tag_identifier);
  if (layout == nullptr) {
    annotated.problem = block_problem(lba, ErrorCode::kUnknownDescriptor, "unknown tag identifier");
    return annotated;
  }
  annotated.descriptor = layout->name;
  if (failure != nullptr) {
    annotated.problem = block_problem(lba, failure->code, failure->detail);
  }
  static_cast<void>(append_fields(block, kTagFields, annotated.fields));
  if (layout->has_icb_tag) {
    static_cast<void>(append_fields(block, kIcbTagFields, annotated.fields));
  }
  static_cast<void>(append_fields(block, layout->fields, annotated.fields));
  if (layout->tag_identifier == LogicalVolumeIntegrityDescriptor::kTagId) {
    append_integrity_tables(block, annotated.fields);
  }
  if (layout->tag_identifier == FileIdentifierDescriptor::kTagId) {
    append_file_identifier_parts(block, annotated.fields);
  }
  for (AnnotatedField& field : annotated.fields) {
    field.offset += offset;
  }
  return annotated;
}

[[nodiscard]] std::optional<std::size_t> record_length_at(std::span<const std::byte> block,
                                                          std::size_t offset) {
  const std::span<const std::byte> record = block.subspan(offset);
  const std::optional<std::uint64_t> length =
      DescriptorFactory::recover_record_length(record, integer_at(record, kTagLocationOffset, 4));
  if (!length.has_value() || *length > record.size()) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(*length);
}

[[nodiscard]] std::optional<AnnotatedBlock> next_file_identifier(std::span<const std::byte> block,
                                                                 const AnnotatedBlock& current) {
  if (current.descriptor != kFileIdentifierName) {
    return std::nullopt;
  }
  const std::optional<std::size_t> length = record_length_at(block, current.offset);
  if (!length.has_value()) {
    return std::nullopt;
  }
  const std::size_t next = current.offset + *length;
  if (!record_length_at(block, next).has_value()) {
    return std::nullopt;
  }
  AnnotatedBlock following = annotate_at(block, next, current.lba);
  if (following.descriptor != kFileIdentifierName) {
    return std::nullopt;
  }
  return following;
}

}  // namespace

std::vector<AnnotatedBlock> annotate_block(std::span<const std::byte> block, Lba lba) {
  std::vector<AnnotatedBlock> annotated{annotate_at(block, 0, lba)};
  for (std::optional<AnnotatedBlock> next = next_file_identifier(block, annotated.back());
       next.has_value(); next = next_file_identifier(block, annotated.back())) {
    annotated.push_back(std::move(*next));
  }
  if (!annotated.back().fields.empty()) {
    append_rest(block, annotated.back().fields);
  }
  return annotated;
}

}  // namespace blurayfs
