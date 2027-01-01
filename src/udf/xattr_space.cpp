#include "rurifs/udf/xattr_space.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/udf/crc_ccitt.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/descriptor_writer.hpp"
#include "rurifs/udf/extended_attribute.hpp"

namespace rurifs {
namespace {

constexpr std::size_t kCommonHeaderSize = 12;
constexpr std::size_t kUseLengthOffset = 12;
constexpr std::size_t kIdentifierOffset = 16;
constexpr std::size_t kIdentifierSize = 23;
constexpr std::size_t kUseAreaOffset = 48;
constexpr std::size_t kUseChecksumSize = 2;
constexpr std::size_t kNameLengthOffset = kUseAreaOffset + kUseChecksumSize;
constexpr std::size_t kNameOffset = kNameLengthOffset + 8;
constexpr std::uint8_t kSubtype = 1;
constexpr std::size_t kTagSize = 16;
constexpr std::size_t kHeaderSize = 24;
constexpr std::uint16_t kHeaderTagId = 262;
constexpr std::uint16_t kDescriptorVersion = 3;
constexpr std::size_t kTagChecksumOffset = 4;
constexpr std::size_t kTagCrcOffset = 8;
constexpr std::size_t kTagCrcLengthOffset = 10;
constexpr std::size_t kTagLocationOffset = 12;
constexpr std::uint8_t kFileTypeExtendedAttributes = 8;
constexpr std::uint16_t kStrategyType4 = 4;
constexpr std::uint16_t kLongAllocation = 1;
constexpr std::size_t kLongAdSize = 16;
constexpr std::string_view kRurifsIdentifier = "*rurifs Linux XATTR";
constexpr std::string_view kRurifsImplementation = "*rurifs";
constexpr std::string_view kFreeSpaceIdentifier = "*UDF FreeEASpace";
constexpr std::uint16_t kUdfRevision = 0x0250;
constexpr std::size_t kSuffixOffset = kIdentifierOffset + 24;
constexpr std::size_t kMinFreeSpaceBytes = 52;
constexpr std::uint32_t kAbsentLocation = 0xFFFFFFFFU;
constexpr std::uint8_t kOsClassUnix = 4;
constexpr std::uint8_t kOsIdentifierLinux = 5;

void put_le(std::span<std::byte> data, std::size_t offset, std::uint64_t value,
            std::size_t width) noexcept {
  for (std::size_t index = 0; index < width; ++index) {
    data[offset + index] = static_cast<std::byte>((value >> (8 * index)) & 0xFFU);
  }
}

std::uint32_t le32_at(std::span<const std::byte> data, std::size_t offset) noexcept {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= std::to_integer<std::uint32_t>(data[offset + index]) << (8 * index);
  }
  return value;
}

std::uint16_t le16_at(std::span<const std::byte> data, std::size_t offset) noexcept {
  return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(data[offset]) |
                                    (std::to_integer<std::uint16_t>(data[offset + 1]) << 8U));
}

std::uint16_t use_area_checksum(std::span<const std::byte> attribute) noexcept {
  std::uint32_t sum = 0;
  for (const std::byte value : attribute.first(kUseAreaOffset)) {
    sum += std::to_integer<std::uint32_t>(value);
  }
  return static_cast<std::uint16_t>(sum & 0xFFFFU);
}

// Extended Attributes Space の属性 1 つ
struct Slice {
  std::uint32_t type = 0;
  std::vector<std::byte> bytes;
};

// Implementation Use の属性で、識別子が `identifier` か
bool has_identifier(const Slice& slice, std::string_view identifier) {
  if (slice.type != kImplementationUseAttributeType || slice.bytes.size() < kUseAreaOffset) {
    return false;
  }
  std::array<std::byte, kIdentifierSize> expected{};
  std::ranges::transform(identifier, expected.begin(),
                         [](char character) { return static_cast<std::byte>(character); });
  return std::ranges::equal(std::span{slice.bytes}.subspan(kIdentifierOffset + 1, kIdentifierSize),
                            expected);
}

bool is_rurifs_named(const Slice& slice, std::string_view name) {
  if (slice.bytes.size() < kNameOffset || !has_identifier(slice, kRurifsIdentifier)) {
    return false;
  }
  const std::uint32_t length = le32_at(slice.bytes, kNameLengthOffset);
  if (length != name.size() || kNameOffset + length > slice.bytes.size()) {
    return false;
  }
  return std::ranges::equal(std::span{slice.bytes}.subspan(kNameOffset, length), name,
                            [](std::byte left, char right) { return left == std::byte(right); });
}

// 空間を属性の列に分ける。先頭の Extended Attribute Header Descriptor は除く
Result<std::vector<Slice>> slices_of(std::span<const std::byte> space) {
  std::vector<Slice> slices;
  std::size_t offset = 0;
  if (space.size() >= kHeaderSize && le16_at(space, 0) == kHeaderTagId) {
    offset = kHeaderSize;
  }
  while (offset < space.size()) {
    const std::size_t remaining = space.size() - offset;
    if (remaining < kCommonHeaderSize) {
      return Error{.code = ErrorCode::kUnsupportedFormat,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "extended attribute shorter than its common part"};
    }
    const std::uint32_t length = le32_at(space, offset + 8);
    if (length < kCommonHeaderSize || length % 4 != 0 || length > remaining) {
      return Error{.code = ErrorCode::kUnsupportedFormat,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "extended attribute length does not fit the space"};
    }
    const std::span<const std::byte> bytes = space.subspan(offset, length);
    slices.push_back(Slice{.type = le32_at(space, offset), .bytes = {bytes.begin(), bytes.end()}});
    offset += length;
  }
  return slices;
}

// 属性の群の順番。Attribute Type が 2048 より小さいもの・論理ブロックより短い Implementation Use・
// 論理ブロック以上の Implementation Use・Application Use
int group_of(const Slice& slice) noexcept {
  if (slice.type < kImplementationUseAttributeType) {
    return 0;
  }
  if (slice.type >= kApplicationUseAttributeType) {
    return 3;
  }
  return slice.bytes.size() < kLogicalBlockSize ? 1 : 2;
}

// `*UDF FreeEASpace` の属性。`length` は 4 の倍数で kMinFreeSpaceBytes 以上
std::vector<std::byte> free_space_attribute(std::size_t length) {
  std::vector<std::byte> attribute(length);
  put_le(attribute, 0, kImplementationUseAttributeType, 4);
  attribute[4] = std::byte{kSubtype};
  put_le(attribute, 8, length, 4);
  put_le(attribute, kUseLengthOffset, length - kUseAreaOffset, 4);
  std::ranges::transform(
      kFreeSpaceIdentifier,
      std::span{attribute}.subspan(kIdentifierOffset + 1, kIdentifierSize).begin(),
      [](char character) { return static_cast<std::byte>(character); });
  put_le(attribute, kSuffixOffset, kUdfRevision, 2);
  put_le(attribute, kUseAreaOffset, use_area_checksum(attribute), 2);
  return attribute;
}

// 論理ブロック以上の `*rurifs Linux XATTR` の長さを、論理ブロックの倍数に伸ばす
void extend_to_block(Slice& slice) {
  if (!has_identifier(slice, kRurifsIdentifier)) {
    return;
  }
  const std::size_t length =
      (slice.bytes.size() + kLogicalBlockSize - 1) / kLogicalBlockSize * kLogicalBlockSize;
  slice.bytes.resize(length);
  put_le(slice.bytes, 8, length, 4);
  put_le(slice.bytes, kUseAreaOffset, use_area_checksum(slice.bytes), 2);
}

// 論理ブロック以上の属性の前に、ブロック境界まで `*UDF FreeEASpace` を入れる
void pad_to_block(std::vector<Slice>& placed, std::size_t& offset) {
  std::size_t gap = (kLogicalBlockSize - offset % kLogicalBlockSize) % kLogicalBlockSize;
  if (gap == 0) {
    return;
  }
  // 1 つの `*UDF FreeEASpace` に足りない隙間は、1 ブロック足して論理ブロックより短い 2 つに分ける。
  // 論理ブロック以上の属性はブロック境界から始めなければならないため
  if (gap < kMinFreeSpaceBytes) {
    placed.push_back(Slice{.type = kImplementationUseAttributeType,
                           .bytes = free_space_attribute(kLogicalBlockSize / 2)});
    offset += kLogicalBlockSize / 2;
    gap += kLogicalBlockSize / 2;
  }
  placed.push_back(
      Slice{.type = kImplementationUseAttributeType, .bytes = free_space_attribute(gap)});
  offset += gap;
}

std::vector<std::byte> header_of(std::uint32_t implementation_location,
                                 std::uint32_t application_location) {
  std::vector<std::byte> header(kHeaderSize);
  put_le(header, 0, kHeaderTagId, 2);
  put_le(header, 2, kDescriptorVersion, 2);
  put_le(header, kTagSize, implementation_location, 4);
  put_le(header, kTagSize + 4, application_location, 4);
  stamp_attribute_header(header, 0);
  return header;
}

// 属性の列を並べる。論理ブロック以上の属性はブロック境界から始めて境界で終わらせる
std::vector<Slice> arranged(std::vector<Slice> slices) {
  std::erase_if(slices,
                [](const Slice& slice) { return has_identifier(slice, kFreeSpaceIdentifier); });
  std::ranges::stable_sort(slices, {}, [](const Slice& slice) { return group_of(slice); });
  std::vector<Slice> placed;
  std::size_t offset = kHeaderSize;
  for (Slice& slice : slices) {
    if (group_of(slice) == 2) {
      extend_to_block(slice);
      pad_to_block(placed, offset);
    }
    offset += slice.bytes.size();
    placed.push_back(std::move(slice));
  }
  return placed;
}

// 並べた属性の列から空間を組み立てる。属性が無ければ空
std::vector<std::byte> assemble(std::span<const Slice> slices) {
  if (slices.empty()) {
    return {};
  }
  std::uint32_t implementation = kAbsentLocation;
  std::uint32_t application = kAbsentLocation;
  std::vector<std::byte> space(kHeaderSize);
  for (const Slice& slice : slices) {
    const int group = group_of(slice);
    if (group == 1 || group == 2) {
      implementation = std::min(implementation, static_cast<std::uint32_t>(space.size()));
    }
    if (group == 3) {
      application = std::min(application, static_cast<std::uint32_t>(space.size()));
    }
    space.insert(space.end(), slice.bytes.begin(), slice.bytes.end());
  }
  const std::vector<std::byte> header = header_of(implementation, application);
  std::ranges::copy(header, space.begin());
  return space;
}

std::size_t assembled_size(std::span<const Slice> slices) noexcept {
  if (slices.empty()) {
    return 0;
  }
  std::size_t size = kHeaderSize;
  for (const Slice& slice : slices) {
    size += slice.bytes.size();
  }
  return size;
}

// 属性を、embedded 側に足して `embedded_room` 以下ならそこに、超えれば icb 側に足す
void place_added(std::vector<Slice>& in_embedded, std::vector<Slice>& in_icb,
                 std::vector<std::byte> attribute, std::size_t embedded_room) {
  const Slice added{.type = kImplementationUseAttributeType, .bytes = std::move(attribute)};
  std::vector<Slice> grown = in_embedded;
  grown.push_back(added);
  grown = arranged(std::move(grown));
  if (assembled_size(grown) <= embedded_room) {
    in_embedded = std::move(grown);
    return;
  }
  in_icb.push_back(added);
  in_icb = arranged(std::move(in_icb));
}

bool exceeds_attribute_count(std::span<const Slice> in_embedded,
                             std::span<const Slice> in_icb) noexcept {
  const std::size_t limit = ExtendedAttributeParser::Limits{}.max_attributes;
  return in_embedded.size() > limit || in_icb.size() > limit;
}

Error too_big() {
  return Error{.code = ErrorCode::kTooBig,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "extended attributes exceed the per-file limit"};
}

void append_long_ad(std::vector<std::byte>& out, const AttributePiece& piece) {
  std::array<std::byte, kLongAdSize> descriptor{};
  put_le(descriptor, 0, piece.length, 4);
  put_le(descriptor, 4, piece.location.logical_block_number, 4);
  put_le(descriptor, 8, piece.location.partition_reference_number, 2);
  out.insert(out.end(), descriptor.begin(), descriptor.end());
}

EntityId implementation_identifier() {
  EntityId id;
  std::ranges::copy(kRurifsImplementation, id.identifier.begin());
  id.suffix[0] = kOsClassUnix;
  id.suffix[1] = kOsIdentifierLinux;
  return id;
}

}  // namespace

std::vector<std::byte> encode_xattr_attribute(std::string_view name,
                                              std::span<const std::byte> value) {
  const std::size_t use_length = kUseChecksumSize + 8 + name.size() + value.size();
  const std::size_t length = (kUseAreaOffset + use_length + 3U) & ~std::size_t{3U};
  std::vector<std::byte> attribute(length);
  put_le(attribute, 0, kImplementationUseAttributeType, 4);
  attribute[4] = std::byte{kSubtype};
  put_le(attribute, 8, length, 4);
  put_le(attribute, kUseLengthOffset, use_length, 4);
  std::ranges::transform(
      kRurifsIdentifier,
      std::span{attribute}.subspan(kIdentifierOffset + 1, kIdentifierSize).begin(),
      [](char character) { return static_cast<std::byte>(character); });
  put_le(attribute, kUseAreaOffset, use_area_checksum(attribute), 2);
  put_le(attribute, kNameLengthOffset, name.size(), 4);
  put_le(attribute, kNameLengthOffset + 4, value.size(), 4);
  std::ranges::transform(name, std::span{attribute}.subspan(kNameOffset).begin(),
                         [](char character) { return static_cast<std::byte>(character); });
  std::ranges::copy(value, std::span{attribute}.subspan(kNameOffset + name.size()).begin());
  return attribute;
}

Result<ExtendedAttributeSpaces> with_xattr(const ExtendedAttributeSpaces& spaces,
                                           std::string_view name,
                                           std::optional<std::span<const std::byte>> value,
                                           std::size_t embedded_room) {
  Result<std::vector<Slice>> embedded_read = slices_of(spaces.embedded);
  std::vector<Slice>* embedded = embedded_read.value_or_null();
  if (embedded == nullptr) {
    return *embedded_read.error_if_failed();
  }
  Result<std::vector<Slice>> icb_read = slices_of(spaces.icb);
  std::vector<Slice>* icb = icb_read.value_or_null();
  if (icb == nullptr) {
    return *icb_read.error_if_failed();
  }
  std::erase_if(*embedded, [name](const Slice& slice) { return is_rurifs_named(slice, name); });
  std::erase_if(*icb, [name](const Slice& slice) { return is_rurifs_named(slice, name); });
  std::vector<Slice> in_embedded = arranged(std::move(*embedded));
  std::vector<Slice> in_icb = arranged(std::move(*icb));
  if (value.has_value()) {
    place_added(in_embedded, in_icb, encode_xattr_attribute(name, *value), embedded_room);
    if (exceeds_attribute_count(in_embedded, in_icb)) {
      return too_big();
    }
  }
  if (assembled_size(in_embedded) + assembled_size(in_icb) > kMaxExtendedAttributeBytes) {
    return too_big();
  }
  return ExtendedAttributeSpaces{.embedded = assemble(in_embedded), .icb = assemble(in_icb)};
}

Result<std::optional<std::vector<std::byte>>> find_xattr_value(std::span<const std::byte> space,
                                                               std::string_view name) {
  Result<std::vector<Slice>> read = slices_of(space);
  std::vector<Slice>* slices = read.value_or_null();
  if (slices == nullptr) {
    return *read.error_if_failed();
  }
  for (const Slice& slice : *slices) {
    if (!is_rurifs_named(slice, name)) {
      continue;
    }
    const std::uint32_t length = le32_at(slice.bytes, kNameLengthOffset + 4);
    const std::size_t start = kNameOffset + name.size();
    if (start + length > slice.bytes.size()) {
      return Error{.code = ErrorCode::kUnsupportedFormat,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "extended attribute value does not fit the attribute"};
    }
    const std::span<const std::byte> value = std::span{slice.bytes}.subspan(start, length);
    return std::optional<std::vector<std::byte>>{
        std::vector<std::byte>(value.begin(), value.end())};
  }
  return std::optional<std::vector<std::byte>>{};
}

ExtendedAttributeSpaces new_xattr_spaces(std::span<const XattrEntry> entries,
                                         std::size_t embedded_room) {
  std::vector<Slice> in_embedded;
  std::vector<Slice> in_icb;
  for (const XattrEntry& entry : entries) {
    place_added(in_embedded, in_icb, encode_xattr_attribute(entry.name, entry.value),
                embedded_room);
  }
  return ExtendedAttributeSpaces{.embedded = assemble(in_embedded), .icb = assemble(in_icb)};
}

void stamp_attribute_header(std::span<std::byte> space, std::uint32_t location) noexcept {
  if (space.size() < kHeaderSize || le16_at(space, 0) != kHeaderTagId) {
    return;
  }
  put_le(space, kTagLocationOffset, location, 4);
  put_le(space, kTagCrcLengthOffset, kHeaderSize - kTagSize, 2);
  put_le(space, kTagCrcOffset, crc_ccitt(space.subspan(kTagSize, kHeaderSize - kTagSize)), 2);
  space[kTagChecksumOffset] = std::byte{0};
  space[kTagChecksumOffset] = static_cast<std::byte>(compute_tag_checksum(space.first<kTagSize>()));
}

std::vector<std::byte> attribute_icb_entry(std::uint32_t entry_block,
                                           std::span<const AttributePiece> pieces,
                                           const Timestamp& recorded) {
  std::uint64_t length = 0;
  std::vector<std::byte> descriptors;
  for (const AttributePiece& piece : pieces) {
    length += piece.length;
    append_long_ad(descriptors, piece);
  }
  DescriptorTag tag;
  tag.tag_location = entry_block;
  ExtendedFileEntry descriptor{tag};
  descriptor.icb_tag.strategy_type = kStrategyType4;
  descriptor.icb_tag.maximum_number_of_entries = 1;
  descriptor.icb_tag.file_type = kFileTypeExtendedAttributes;
  descriptor.icb_tag.flags = kLongAllocation;
  descriptor.file_link_count = 1;
  descriptor.information_length = length;
  descriptor.object_size = length;
  descriptor.logical_blocks_recorded = (length + kLogicalBlockSize - 1) / kLogicalBlockSize;
  descriptor.access_time = recorded;
  descriptor.modification_time = recorded;
  descriptor.creation_time = recorded;
  descriptor.attribute_time = recorded;
  descriptor.checkpoint = 1;
  descriptor.implementation_id = implementation_identifier();
  descriptor.allocation_descriptors_or_embedded_data = std::move(descriptors);
  return DescriptorWriter::write_attribute_icb(descriptor);
}

}  // namespace rurifs
