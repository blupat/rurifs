#include "support/image/icb_builder.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "support/image/udf_crc.hpp"
#include "support/image/udf_unicode.hpp"

namespace rurifs::image {

namespace {

void push_u8(std::vector<std::byte>& out, std::uint8_t value) {
  out.push_back(static_cast<std::byte>(value));
}

void push_le16(std::vector<std::byte>& out, std::uint16_t value) {
  push_u8(out, static_cast<std::uint8_t>(value & 0xFFU));
  push_u8(out, static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

void push_le32(std::vector<std::byte>& out, std::uint32_t value) {
  push_le16(out, static_cast<std::uint16_t>(value & 0xFFFFU));
  push_le16(out, static_cast<std::uint16_t>((value >> 16U) & 0xFFFFU));
}

void push_le64(std::vector<std::byte>& out, std::uint64_t value) {
  push_le32(out, static_cast<std::uint32_t>(value & 0xFFFFFFFFU));
  push_le32(out, static_cast<std::uint32_t>((value >> 32U) & 0xFFFFFFFFU));
}

// `out` の長さが `size` になるまでゼロを追加する。
// descriptor の未使用領域 (予約フィールド・文字集合・Entity Identifier) を飛ばすために使う。
void pad_to(std::vector<std::byte>& out, std::size_t size) {
  out.resize(std::max(out.size(), size), std::byte{0});
}

std::uint32_t pack_length(std::uint32_t length, std::uint8_t type) {
  return (static_cast<std::uint32_t>(type) << 30U) | (length & 0x3FFFFFFFU);
}

// Descriptor Tag を組み立て、その後ろに `body` を連結した列を返す。
//
// Descriptor CRC Length は `body` の長さそのものとする。呼び出し側は、規格が
// 定める descriptor 長 (たとえば File Entry なら 176 + L_EA + L_AD) から タグの 16 バイトを
// 引いた長さの `body` を渡す。
std::vector<std::byte> with_tag(std::uint16_t tag_id, std::uint32_t tag_location,
                                const std::vector<std::byte>& body, bool corrupt_checksum) {
  constexpr std::uint16_t kTagVersion = 3;
  constexpr std::uint16_t kSerialNumber = 1;

  std::vector<std::byte> tag;
  push_le16(tag, tag_id);
  push_le16(tag, kTagVersion);
  push_u8(tag, 0);  // Tag Checksum (仮値。後で書き換える)
  push_u8(tag, 0);  // Reserved
  push_le16(tag, kSerialNumber);
  push_le16(tag, crc_ccitt(std::span<const std::byte>(body)));
  push_le16(tag, static_cast<std::uint16_t>(body.size()));
  push_le32(tag, tag_location);

  std::uint8_t checksum = tag_checksum(std::span<const std::byte>(tag));
  if (corrupt_checksum) {
    checksum = static_cast<std::uint8_t>(checksum + 1);
  }
  tag[kTagChecksumOffset] = static_cast<std::byte>(checksum);

  tag.insert(tag.end(), body.begin(), body.end());
  return tag;
}

// descriptor を 1 論理ブロックへ配置する。余りはゼロで埋める。
std::vector<std::byte> to_block(const std::vector<std::byte>& descriptor) {
  assert(descriptor.size() <= kIcbLogicalBlockSize);
  std::vector<std::byte> block(kIcbLogicalBlockSize, std::byte{0});
  std::ranges::copy(descriptor, block.begin());
  return block;
}

// ICB Tag 20 バイトを追加する。
void push_icb_tag(std::vector<std::byte>& out, std::uint8_t file_type, std::uint16_t icb_flags) {
  push_le32(out, 0);          // Prior Recorded Number of Direct Entries
  push_le16(out, 4);          // Strategy Type
  push_le16(out, 0);          // Strategy Parameter
  push_le16(out, 1);          // Maximum Number of Entries
  push_u8(out, 0);            // Reserved
  push_u8(out, file_type);    // File Type
  push_le32(out, 0);          // Parent ICB Location: Logical Block Number
  push_le16(out, 0);          // Parent ICB Location: Partition Reference Number
  push_le16(out, icb_flags);  // Flags
}

// long_ad 16 バイトを追加する。
void push_long_ad(std::vector<std::byte>& out, std::uint32_t length, std::uint32_t block,
                  std::uint16_t partition_reference_number) {
  const std::vector<std::byte> encoded =
      encode_long_ad(length, 0, block, partition_reference_number);
  out.insert(out.end(), encoded.begin(), encoded.end());
}

void push_timestamp(std::vector<std::byte>& out, std::int16_t year, std::uint8_t month,
                    std::uint8_t day, std::uint16_t type_and_timezone = kLocalTimeUtc) {
  const std::vector<std::byte> encoded =
      encode_timestamp(year, month, day, 12, 0, 0, type_and_timezone);
  out.insert(out.end(), encoded.begin(), encoded.end());
}

// 固定長 dstring を追加する。
void push_dstring(std::vector<std::byte>& out, std::string_view text, std::size_t field_size) {
  const std::vector<std::byte> encoded = encode_dstring(text, field_size);
  out.insert(out.end(), encoded.begin(), encoded.end());
}

// File Entry と Extended File Entry で共通する末尾
// (L_EA / L_AD と Extended Attributes Space・Allocation Descriptor) を追加する。
void push_allocation_area(std::vector<std::byte>& out,
                          std::span<const std::byte> extended_attributes,
                          std::span<const std::byte> descriptors) {
  push_le32(out, static_cast<std::uint32_t>(extended_attributes.size()));
  push_le32(out, static_cast<std::uint32_t>(descriptors.size()));
  out.insert(out.end(), extended_attributes.begin(), extended_attributes.end());
  out.insert(out.end(), descriptors.begin(), descriptors.end());
}

// Extended Attribute の共通ヘッダ (Attribute Type / Subtype / Reserved / Attribute Length)
// を追加する。
void push_extended_attribute_header(std::vector<std::byte>& out, std::uint32_t type,
                                    std::uint8_t subtype, std::uint32_t attribute_length) {
  push_le32(out, type);
  push_u8(out, subtype);
  pad_to(out, 8);  // Reserved 3 バイト
  push_le32(out, attribute_length);
}

// 4 の倍数へ切り上げる。Extended Attribute の長さは 4 の倍数であることを UDF が求める。
std::size_t round_up_to_four(std::size_t value) { return (value + 3U) & ~std::size_t{3U}; }

// regid 32 バイトを追加する。識別子部だけを埋め、他はゼロにする。
void push_regid(std::vector<std::byte>& out, std::string_view identifier) {
  constexpr std::size_t kRegidSize = 32;
  constexpr std::size_t kIdentifierSize = 23;

  const std::size_t base = out.size();
  push_u8(out, 0);  // Flags
  const std::size_t length = std::min(identifier.size(), kIdentifierSize);
  for (const char character : identifier.substr(0, length)) {
    push_u8(out, static_cast<std::uint8_t>(character));
  }
  pad_to(out, base + kRegidSize);
}

// ヘッダチェックサム。先頭 48 バイトの 65536 を法とする和。
std::uint16_t attribute_header_checksum(std::span<const std::byte> attribute) {
  constexpr std::size_t kHeaderSize = 48;

  std::uint32_t sum = 0;
  for (const std::byte value : attribute.first(kHeaderSize)) {
    sum += static_cast<std::uint32_t>(value);
  }
  return static_cast<std::uint16_t>(sum & 0xFFFFU);
}

// Implementation Use / Application Use Extended Attribute
// を組み立てる。両者は識別子の意味だけが違う。
std::vector<std::byte> encode_regid_attribute(std::uint32_t type, std::string_view identifier,
                                              std::span<const std::byte> use,
                                              bool corrupt_header_checksum) {
  constexpr std::size_t kHeaderSize = 48;
  constexpr std::size_t kChecksumSize = 2;

  const std::size_t use_length = kChecksumSize + use.size();
  const std::size_t attribute_length = kHeaderSize + round_up_to_four(use_length);

  std::vector<std::byte> out;
  push_extended_attribute_header(out, type, 1, static_cast<std::uint32_t>(attribute_length));
  push_le32(out, static_cast<std::uint32_t>(use_length));
  push_regid(out, identifier);

  const std::uint16_t checksum = attribute_header_checksum(std::span<const std::byte>(out));
  push_le16(out, corrupt_header_checksum ? static_cast<std::uint16_t>(checksum + 1) : checksum);
  out.insert(out.end(), use.begin(), use.end());
  pad_to(out, attribute_length);
  return out;
}

constexpr std::uint32_t kImplementationUseAttributeType = 2048;
constexpr std::uint32_t kApplicationUseAttributeType = 65536;

constexpr std::uint16_t kFileSetTagId = 256;
constexpr std::uint16_t kFileIdentifierTagId = 257;
constexpr std::uint16_t kAedTagId = 258;
constexpr std::uint16_t kFileEntryTagId = 261;
constexpr std::uint16_t kSpaceBitmapTagId = 264;
constexpr std::uint16_t kExtendedFileEntryTagId = 266;
constexpr std::uint16_t kExtendedAttributeHeaderTagId = 262;

}  // namespace

std::vector<std::byte> encode_short_ad(std::uint32_t length, std::uint8_t type,
                                       std::uint32_t block) {
  std::vector<std::byte> out;
  push_le32(out, pack_length(length, type));
  push_le32(out, block);
  return out;
}

std::vector<std::byte> encode_long_ad(std::uint32_t length, std::uint8_t type, std::uint32_t block,
                                      std::uint16_t partition_reference_number) {
  std::vector<std::byte> out;
  push_le32(out, pack_length(length, type));
  push_le32(out, block);
  push_le16(out, partition_reference_number);
  pad_to(out, 16);  // Implementation Use 6 バイト
  return out;
}

std::vector<std::byte> encode_timestamp(std::int16_t year, std::uint8_t month, std::uint8_t day,
                                        std::uint8_t hour, std::uint8_t minute, std::uint8_t second,
                                        std::uint16_t type_and_timezone) {
  std::vector<std::byte> out;
  push_le16(out, type_and_timezone);
  push_le16(out, static_cast<std::uint16_t>(year));
  push_u8(out, month);
  push_u8(out, day);
  push_u8(out, hour);
  push_u8(out, minute);
  push_u8(out, second);
  push_u8(out, 0);  // Centiseconds
  push_u8(out, 0);  // Hundreds of Microseconds
  push_u8(out, 0);  // Microseconds
  return out;
}

std::vector<std::byte> build_allocation_extent_descriptor(
    std::uint32_t tag_location, std::uint32_t previous_location,
    std::span<const std::byte> allocation_descriptors, bool corrupt_checksum) {
  std::vector<std::byte> body;
  push_le32(body, previous_location);
  push_le32(body, static_cast<std::uint32_t>(allocation_descriptors.size()));
  body.insert(body.end(), allocation_descriptors.begin(), allocation_descriptors.end());

  return to_block(with_tag(kAedTagId, tag_location, body, corrupt_checksum));
}

std::vector<std::byte> build_space_bitmap_descriptor(std::uint32_t tag_location,
                                                     std::uint32_t number_of_bits,
                                                     std::span<const std::byte> bitmap) {
  std::vector<std::byte> body;
  push_le32(body, number_of_bits);
  push_le32(body, static_cast<std::uint32_t>(bitmap.size()));
  body.insert(body.end(), bitmap.begin(), bitmap.end());

  return to_block(with_tag(kSpaceBitmapTagId, tag_location, body, false));
}

std::vector<std::byte> build_file_entry(const FileEntryParams& params) {
  std::vector<std::byte> body;
  push_icb_tag(body, params.file_type, params.icb_flags);
  push_le32(body, params.uid);
  push_le32(body, params.gid);
  push_le32(body, params.permissions);
  push_le16(body, params.file_link_count);
  push_u8(body, 0);    // Record Format
  push_u8(body, 0);    // Record Display Attributes
  push_le32(body, 0);  // Record Length
  push_le64(body, params.information_length);
  push_le64(body, 0);  // Logical Blocks Recorded
  push_timestamp(body, params.year, params.month, params.day,
                 params.type_and_timezone);  // Access Time
  push_timestamp(body, params.year, params.modification_month.value_or(params.month), params.day,
                 params.type_and_timezone);  // Modification Time
  push_timestamp(body, params.year, params.attribute_month.value_or(params.month), params.day,
                 params.type_and_timezone);  // Attribute Time
  push_le32(body, 1);                        // Checkpoint
  push_long_ad(body, params.extended_attribute_icb_length, params.extended_attribute_icb_block,
               params.extended_attribute_icb_partition);
  pad_to(body, 144);  // Implementation Identifier
  push_le64(body, params.unique_id.value_or(std::uint64_t{16} + params.tag_location));  // Unique Id
  push_allocation_area(body, params.extended_attributes, params.allocation_descriptors);

  return to_block(with_tag(kFileEntryTagId, params.tag_location, body, params.corrupt_checksum));
}

std::vector<std::byte> build_extended_file_entry(const FileEntryParams& params) {
  std::vector<std::byte> body;
  push_icb_tag(body, params.file_type, params.icb_flags);
  push_le32(body, params.uid);
  push_le32(body, params.gid);
  push_le32(body, params.permissions);
  push_le16(body, params.file_link_count);
  push_u8(body, 0);    // Record Format
  push_u8(body, 0);    // Record Display Attributes
  push_le32(body, 0);  // Record Length
  push_le64(body, params.information_length);
  push_le64(body, params.information_length);  // Object Size
  push_le64(body, 0);                          // Logical Blocks Recorded
  push_timestamp(body, params.year, params.month, params.day,
                 params.type_and_timezone);  // Access Time
  push_timestamp(body, params.year, params.modification_month.value_or(params.month), params.day,
                 params.type_and_timezone);  // Modification Time
  push_timestamp(body, params.year, params.creation_month.value_or(params.month), params.day,
                 params.type_and_timezone);  // Creation Time
  push_timestamp(body, params.year, params.attribute_month.value_or(params.month), params.day,
                 params.type_and_timezone);  // Attribute Time
  push_le32(body, 1);                        // Checkpoint
  pad_to(body, 120);                         // Reserved
  push_long_ad(body, params.extended_attribute_icb_length, params.extended_attribute_icb_block,
               params.extended_attribute_icb_partition);
  push_long_ad(body, 0, params.stream_directory_block, params.stream_directory_partition);
  pad_to(body, 184);  // Implementation Identifier
  push_le64(body, params.unique_id.value_or(std::uint64_t{16} + params.tag_location));  // Unique Id
  push_allocation_area(body, params.extended_attributes, params.allocation_descriptors);

  return to_block(
      with_tag(kExtendedFileEntryTagId, params.tag_location, body, params.corrupt_checksum));
}

std::vector<std::byte> build_extended_attribute_header(std::uint32_t tag_location,
                                                       std::uint32_t implementation_location,
                                                       std::uint32_t application_location,
                                                       bool corrupt_checksum) {
  std::vector<std::byte> body;
  push_le32(body, implementation_location);
  push_le32(body, application_location);

  return with_tag(kExtendedAttributeHeaderTagId, tag_location, body, corrupt_checksum);
}

std::vector<std::byte> encode_generic_extended_attribute(std::uint32_t type, std::uint8_t subtype,
                                                         std::span<const std::byte> payload) {
  constexpr std::size_t kCommonHeaderSize = 12;

  const std::size_t attribute_length = kCommonHeaderSize + round_up_to_four(payload.size());

  std::vector<std::byte> out;
  push_extended_attribute_header(out, type, subtype, static_cast<std::uint32_t>(attribute_length));
  out.insert(out.end(), payload.begin(), payload.end());
  pad_to(out, attribute_length);
  return out;
}

std::vector<std::byte> encode_implementation_use_attribute(std::string_view identifier,
                                                           std::span<const std::byte> use,
                                                           bool corrupt_header_checksum) {
  return encode_regid_attribute(kImplementationUseAttributeType, identifier, use,
                                corrupt_header_checksum);
}

std::vector<std::byte> encode_application_use_attribute(std::string_view identifier,
                                                        std::span<const std::byte> use,
                                                        bool corrupt_header_checksum) {
  return encode_regid_attribute(kApplicationUseAttributeType, identifier, use,
                                corrupt_header_checksum);
}

std::vector<std::byte> encode_device_specification_attribute(std::uint32_t major,
                                                             std::uint32_t minor) {
  constexpr std::uint32_t kDeviceSpecificationType = 12;
  constexpr std::size_t kAttributeLength = 24;

  std::vector<std::byte> out;
  push_extended_attribute_header(out, kDeviceSpecificationType, 1, kAttributeLength);
  push_le32(out, 0);  // Implementation Use Length
  push_le32(out, major);
  push_le32(out, minor);
  return out;
}

std::vector<std::byte> encode_file_times_attribute(std::uint32_t existence,
                                                   std::span<const std::byte> times) {
  constexpr std::uint32_t kFileTimesType = 5;
  constexpr std::size_t kFixedSize = 20;
  constexpr std::size_t kExistenceSize = 4;

  const std::size_t attribute_length = kFixedSize + round_up_to_four(times.size());

  std::vector<std::byte> out;
  push_extended_attribute_header(out, kFileTimesType, 1,
                                 static_cast<std::uint32_t>(attribute_length));
  push_le32(out, static_cast<std::uint32_t>(kExistenceSize + times.size()));  // Data Length
  push_le32(out, existence);
  out.insert(out.end(), times.begin(), times.end());
  pad_to(out, attribute_length);
  return out;
}

std::vector<std::byte> encode_rurifs_xattr_attribute(std::string_view name,
                                                     std::span<const std::byte> value) {
  std::vector<std::byte> use;
  push_le32(use, static_cast<std::uint32_t>(name.size()));
  push_le32(use, static_cast<std::uint32_t>(value.size()));
  for (const char character : name) {
    push_u8(use, static_cast<std::uint8_t>(character));
  }
  use.insert(use.end(), value.begin(), value.end());

  return encode_implementation_use_attribute(kRurifsXattrIdentifier,
                                             std::span<const std::byte>(use));
}

std::vector<std::byte> build_file_identifier(const FileIdentifierParams& params) {
  const std::vector<std::byte> identifier =
      params.raw_identifier.has_value() ? *params.raw_identifier : encode_cs0(params.name);

  std::vector<std::byte> body;
  push_le16(body, 1);  // File Version Number
  push_u8(body, params.file_characteristics);
  push_u8(body, static_cast<std::uint8_t>(identifier.size()));  // L_FI
  push_long_ad(body, static_cast<std::uint32_t>(kIcbLogicalBlockSize), params.icb_block,
               params.icb_partition);
  // long_ad の Implementation Use の後ろ 4 バイトが UDF Unique ID である。
  for (std::size_t index = 0; index < 4; ++index) {
    body[body.size() - 4 + index] =
        static_cast<std::byte>((params.icb_unique_id >> (8 * index)) & 0xFFU);
  }
  push_le16(body, params.length_of_implementation_use);  // L_IU
  pad_to(body, body.size() + params.length_of_implementation_use);
  body.insert(body.end(), identifier.begin(), identifier.end());

  std::vector<std::byte> record =
      with_tag(kFileIdentifierTagId, params.tag_location, body, params.corrupt_checksum);
  pad_to(record, (record.size() + 3U) & ~std::size_t{3U});
  return record;
}

std::vector<std::byte> build_file_set_descriptor(const FileSetParams& params) {
  constexpr std::size_t kLogicalVolumeIdentifierSize = 128;
  constexpr std::size_t kFileSetIdentifierSize = 32;

  std::vector<std::byte> body;
  push_timestamp(body, 2026, 8, 29);  // Recording Date and Time
  pad_to(body, 16);                   // Interchange Level / Maximum Interchange Level
  pad_to(body, 24);                   // Character Set List / Maximum Character Set List
  push_le32(body, 0);                 // File Set Number
  push_le32(body, 0);                 // File Set Descriptor Number
  pad_to(body, 96);                   // Logical Volume Identifier Character Set
  push_dstring(body, params.logical_volume_identifier, kLogicalVolumeIdentifierSize);
  pad_to(body, 288);  // File Set Character Set
  push_dstring(body, params.file_set_identifier, kFileSetIdentifierSize);
  pad_to(body, 384);  // Copyright / Abstract File Identifier
  push_long_ad(body, static_cast<std::uint32_t>(kIcbLogicalBlockSize), params.root_icb_block,
               params.root_icb_partition);  // Root Directory ICB
  if (params.domain_flags.has_value()) {
    constexpr std::size_t kEntityIdentifierSize = 23;
    constexpr std::string_view kDomainIdentifier = "*OSTA UDF Compliant";
    push_u8(body, 0);  // Flags
    for (const char letter : kDomainIdentifier) {
      push_u8(body, static_cast<std::uint8_t>(letter));
    }
    pad_to(body, 401 + kEntityIdentifierSize);
    push_le16(body, 0x0260);  // Identifier Suffix: UDF Revision
    push_u8(body, *params.domain_flags);
  }
  pad_to(body, 432);  // Domain Identifier
  pad_to(body, 448);  // Next Extent
  if (params.system_stream_icb_block != 0 || params.system_stream_icb_partition != 0) {
    push_long_ad(body, static_cast<std::uint32_t>(kIcbLogicalBlockSize),
                 params.system_stream_icb_block, params.system_stream_icb_partition);
  }
  pad_to(body, 464);  // System Stream Directory ICB

  return to_block(with_tag(kFileSetTagId, params.tag_location, body, params.corrupt_checksum));
}

}  // namespace rurifs::image
