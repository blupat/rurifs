#include "rurifs/udf/metadata_committer.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <source_location>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/file_mode.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/crc_ccitt.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/descriptor_writer.hpp"
#include "rurifs/udf/format_support.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/icb_reader.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "rurifs/udf/pathname.hpp"
#include "rurifs/udf/xattr_space.hpp"

namespace rurifs {

namespace {

constexpr std::uint32_t kExtensionBlocks = 512;
constexpr std::uint64_t kPartialSpaceEccBlocks = 2048;
constexpr std::uint32_t kExtensionEccBlocks = kExtensionBlocks / kLogicalBlocksPerEccBlock;
// 空きを残したまま Metadata File を 1 回に伸ばす ECC ブロックの数の上限
constexpr std::uint32_t kMaxPreferredEccBlocks = 4096;
// Metadata File の Extended File Entry に入る Allocation Descriptor の数の下限
constexpr std::size_t kInlineDescriptors = 100;
constexpr std::uint32_t kExtentLengthMask = 0x3FFFFFFF;
constexpr std::uint32_t kExtentContinuation =
    3;  // 長さの欄の上位 2 ビット。Allocation Extent Descriptor を指す
constexpr std::uint16_t kAllocationKindMask = 0x7;
constexpr std::uint16_t kShortAllocation = 0;
constexpr std::uint16_t kLongAllocation = 1;
constexpr std::uint16_t kEmbeddedAllocation = 3;
constexpr std::size_t kShortAdSize = 8;
constexpr std::size_t kLongAdSize = 16;

constexpr std::size_t kTagSerialOffset = 6;
constexpr std::size_t kTagCrcOffset = 8;
constexpr std::size_t kTagCrcLengthOffset = 10;
constexpr std::size_t kTagLocationOffset = 12;
constexpr std::size_t kTagChecksumOffset = 4;
constexpr std::size_t kFileTypeOffset = 27;
constexpr std::uint32_t kFileTypeMetadata = 250;
constexpr std::uint32_t kFileTypeMetadataMirror = 251;
constexpr std::size_t kIcbFlagsOffset = 34;
constexpr std::size_t kInformationLengthOffset = 56;

constexpr std::size_t kRecordingTimeOffset = 16;
constexpr std::size_t kIntegrityTypeOffset = 28;
constexpr std::size_t kNextUniqueIdOffset = 40;
constexpr std::size_t kPartitionCountOffset = 72;
constexpr std::size_t kImplementationUseLengthOffset = 76;
constexpr std::size_t kIntegrityTablesOffset = 80;
constexpr std::size_t kImplementationUseMinimum = 46;
constexpr std::size_t kFileCountOffset = 32;
constexpr std::size_t kDirectoryCountOffset = 36;
constexpr std::uint8_t kOsClassUnix = 4;
constexpr std::uint8_t kOsIdentifierLinux = 5;

std::uint32_t le16_at(std::span<const std::byte> data, std::size_t offset) noexcept {
  return std::to_integer<std::uint32_t>(data[offset]) |
         (std::to_integer<std::uint32_t>(data[offset + 1]) << 8U);
}

std::uint32_t le32_at(std::span<const std::byte> data, std::size_t offset) noexcept {
  return le16_at(data, offset) | (le16_at(data, offset + 2) << 16U);
}

std::uint64_t le64_at(std::span<const std::byte> data, std::size_t offset) noexcept {
  return std::uint64_t{le32_at(data, offset)} | (std::uint64_t{le32_at(data, offset + 4)} << 32U);
}

void put_le(std::span<std::byte> data, std::size_t offset, std::uint64_t value,
            std::size_t width) noexcept {
  for (std::size_t index = 0; index < width; ++index) {
    data[offset + index] = static_cast<std::byte>((value >> (8 * index)) & 0xFFU);
  }
}

// Tag Serial Number を 0 にし、Descriptor CRC Length・Descriptor CRC・Tag Checksum を入れ直す。
void seal(std::span<std::byte> descriptor, std::size_t size) noexcept {
  put_le(descriptor, kTagSerialOffset, 0, 2);
  put_le(descriptor, kTagCrcLengthOffset, size - kDescriptorTagSize, 2);
  put_le(descriptor, kTagCrcOffset,
         crc_ccitt(descriptor.subspan(kDescriptorTagSize, size - kDescriptorTagSize)), 2);
  descriptor[kTagChecksumOffset] =
      static_cast<std::byte>(compute_tag_checksum(descriptor.first<kDescriptorTagSize>()));
}

// 大きさを変えずに入れ直す。
void reseal(std::span<std::byte> descriptor) noexcept {
  seal(descriptor, kDescriptorTagSize + le16_at(descriptor, kTagCrcLengthOffset));
}

// File Entry と Extended File Entry で位置が違う欄
struct EntryLayout {
  std::size_t object_size = 0;
  std::size_t blocks_recorded = 0;
  std::size_t length_of_extended_attributes = 0;
  std::size_t head = 0;
};

constexpr EntryLayout kFileEntryLayout{
    .object_size = 0, .blocks_recorded = 64, .length_of_extended_attributes = 168, .head = 176};
constexpr EntryLayout kExtendedFileEntryLayout{
    .object_size = 64, .blocks_recorded = 72, .length_of_extended_attributes = 208, .head = 216};

EntryLayout layout_of(std::span<const std::byte> block) noexcept {
  return le16_at(block, 0) == FileEntry::kTagId ? kFileEntryLayout : kExtendedFileEntryLayout;
}

std::size_t allocation_offset(std::span<const std::byte> block,
                              const EntryLayout& layout) noexcept {
  return layout.head + le32_at(block, layout.length_of_extended_attributes);
}

std::size_t allocation_length(std::span<const std::byte> block,
                              const EntryLayout& layout) noexcept {
  return le32_at(block, layout.length_of_extended_attributes + 4);
}

Timestamp timestamp_at(std::span<const std::byte> block, std::size_t offset) noexcept {
  return Timestamp{
      .type_and_timezone = static_cast<std::uint16_t>(le16_at(block, offset)),
      .year = static_cast<std::int16_t>(static_cast<std::uint16_t>(le16_at(block, offset + 2))),
      .month = std::to_integer<std::uint8_t>(block[offset + 4]),
      .day = std::to_integer<std::uint8_t>(block[offset + 5]),
      .hour = std::to_integer<std::uint8_t>(block[offset + 6]),
      .minute = std::to_integer<std::uint8_t>(block[offset + 7]),
      .second = std::to_integer<std::uint8_t>(block[offset + 8]),
      .centiseconds = std::to_integer<std::uint8_t>(block[offset + 9]),
      .hundreds_of_microseconds = std::to_integer<std::uint8_t>(block[offset + 10]),
      .microseconds = std::to_integer<std::uint8_t>(block[offset + 11])};
}

void put_timestamp(std::span<std::byte> block, std::size_t offset,
                   const Timestamp& stamp) noexcept {
  put_le(block, offset, stamp.type_and_timezone, 2);
  put_le(block, offset + 2, static_cast<std::uint16_t>(stamp.year), 2);
  block[offset + 4] = std::byte{stamp.month};
  block[offset + 5] = std::byte{stamp.day};
  block[offset + 6] = std::byte{stamp.hour};
  block[offset + 7] = std::byte{stamp.minute};
  block[offset + 8] = std::byte{stamp.second};
  block[offset + 9] = std::byte{stamp.centiseconds};
  block[offset + 10] = std::byte{stamp.hundreds_of_microseconds};
  block[offset + 11] = std::byte{stamp.microseconds};
}

struct TimeOffsets {
  std::size_t access = 0;
  std::size_t modify = 0;
  std::size_t attribute = 0;
  std::optional<std::size_t> create;
};

TimeOffsets time_offsets_of(std::span<const std::byte> block) noexcept {
  if (le16_at(block, 0) == ExtendedFileEntry::kTagId) {
    return TimeOffsets{.access = 80, .modify = 92, .attribute = 116, .create = 104};
  }
  return TimeOffsets{.access = 72, .modify = 84, .attribute = 96, .create = std::nullopt};
}

void restamp_at(std::span<std::byte> block, std::size_t offset,
                std::int16_t utc_offset_minutes) noexcept {
  const Timestamp stamp = timestamp_at(block, offset);
  if (has_out_of_range_fields(stamp) || has_out_of_range_timezone(stamp)) {
    return;
  }
  put_timestamp(block, offset, to_timestamp(to_time_point(stamp), utc_offset_minutes));
}

void restamp(std::span<std::byte> block, std::int16_t utc_offset_minutes) noexcept {
  const TimeOffsets offsets = time_offsets_of(block);
  restamp_at(block, offsets.access, utc_offset_minutes);
  restamp_at(block, offsets.modify, utc_offset_minutes);
  restamp_at(block, offsets.attribute, utc_offset_minutes);
  if (offsets.create.has_value()) {
    restamp_at(block, *offsets.create, utc_offset_minutes);
  }
}

void put_time(std::span<std::byte> block, std::size_t offset, FileTime time, bool is_invalid,
              std::int16_t utc_offset_minutes) noexcept {
  if (is_invalid || to_time_point(timestamp_at(block, offset)) == time) {
    return;
  }
  put_timestamp(block, offset, to_timestamp(time, utc_offset_minutes));
}

void put_owner(std::span<std::byte> block, const OwnerAttributes& owner) noexcept {
  constexpr std::size_t kUidOffset = 36;
  constexpr std::size_t kGidOffset = 40;
  constexpr std::size_t kPermissionsOffset = 44;
  put_le(block, kUidOffset, owner.uid, 4);
  put_le(block, kGidOffset, owner.gid, 4);
  put_le(block, kPermissionsOffset, udf_permissions_of(owner.mode), 4);
}

void put_times(std::span<std::byte> block, const Timestamps& times,
               std::int16_t utc_offset_minutes) noexcept {
  const TimeOffsets offsets = time_offsets_of(block);
  put_time(block, offsets.access, times.access, times.access_invalid, utc_offset_minutes);
  put_time(block, offsets.modify, times.modify, times.modify_invalid, utc_offset_minutes);
  put_time(block, offsets.attribute, times.attribute, times.attribute_invalid, utc_offset_minutes);
}

// Information Length (と Extended File Entry の Object Size)・Logical Blocks Recorded・
// Length of Allocation Descriptors を入れ、Tag を入れ直す。
void finish_entry(std::span<std::byte> block, const EntryLayout& layout,
                  std::uint64_t information_length, std::uint64_t blocks_recorded,
                  std::size_t length_of_allocation, std::int16_t utc_offset_minutes) noexcept {
  put_le(block, kInformationLengthOffset, information_length, 8);
  if (layout.object_size != 0) {
    put_le(block, layout.object_size, information_length, 8);
  }
  put_le(block, layout.blocks_recorded, blocks_recorded, 8);
  put_le(block, layout.length_of_extended_attributes + 4, length_of_allocation, 4);
  restamp(block, utc_offset_minutes);
  seal(block, allocation_offset(block, layout) + length_of_allocation);
}

std::uint32_t blocks_of(std::uint64_t bytes) noexcept {
  return static_cast<std::uint32_t>((bytes + kLogicalBlockSize - 1) / kLogicalBlockSize);
}

// 継続（種別 3、長さ 2048）を 1 項目書く。out の長さで short_ad か long_ad かを決める。
void put_continuation(std::span<std::byte> out, std::uint32_t block,
                      PartitionRef reference) noexcept {
  put_le(out, 0, kLogicalBlockSize | (kExtentContinuation << 30U), 4);
  put_le(out, 4, block, 4);
  if (out.size() == kLongAdSize) {
    put_le(out, 8, reference, 2);
  }
}

// Metadata File の Allocation Descriptor の列に、first_block から始めて足した block_count
// ブロックを入れる。
// 最後の項目が直前で終わり、長さの上限を超えなければ長さを増やし、そうでなければ同じ種類で足す。
void add_extension(std::vector<std::vector<std::byte>>& descriptors, std::uint32_t first_block,
                   std::uint32_t block_count, std::size_t entry_size,
                   PartitionRef physical_reference) {
  const std::uint64_t bytes = std::uint64_t{block_count} * kLogicalBlockSize;
  if (!descriptors.empty()) {
    std::vector<std::byte>& last = descriptors.back();
    const std::uint32_t length = le32_at(last, 0);
    if (length <= kExtentLengthMask - bytes &&
        le32_at(last, 4) + blocks_of(length) == first_block) {
      put_le(last, 0, length + bytes, 4);
      return;
    }
  }
  std::vector<std::byte> added(entry_size);
  put_le(added, 0, bytes, 4);
  put_le(added, 4, first_block, 4);
  if (entry_size == kLongAdSize) {
    put_le(added, 8, physical_reference, 2);
  }
  descriptors.push_back(std::move(added));
}

Error failure(ErrorCode code, std::string detail) {
  return Error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
}

DescriptorTag tag_at(std::uint32_t location) noexcept {
  DescriptorTag tag;
  tag.tag_location = location;
  return tag;
}

Result<std::vector<std::byte>> encode_identifier(const LogicalBlockAddress& icb,
                                                 std::uint32_t unique_id,
                                                 std::uint8_t characteristics,
                                                 const std::string& name,
                                                 std::uint32_t tag_location) {
  FileIdentifierDescriptor fid{tag_at(tag_location)};
  fid.file_version_number = 1;
  fid.file_characteristics = characteristics;
  fid.icb = icb;
  fid.icb_unique_id = unique_id;
  fid.file_identifier = name;
  return DescriptorWriter::write(fid);
}

std::uint8_t characteristics_of(const DirectoryRecord& record) noexcept {
  std::uint8_t characteristics = 0;
  if (record.is_directory) {
    characteristics |= FileIdentifierDescriptor::kCharacteristicDirectory;
  }
  if (record.is_hidden) {
    characteristics |= FileIdentifierDescriptor::kCharacteristicExistence;
  }
  return characteristics;
}

// ディレクトリの FID を、親を指すものを先頭にして書き出す。Tag Location は make_entry()
// が入れ直す。
// 作る File Entry を指す添字があればその位置、無ければ要求の位置。
LogicalBlockAddress resolved(const LogicalBlockAddress& icb,
                             const std::optional<std::size_t>& created,
                             std::span<const LogicalBlockAddress> locations) noexcept {
  return created.has_value() ? locations[*created] : icb;
}

Result<std::vector<std::vector<std::byte>>> encode_identifiers(
    const DirectoryRewrite& directory, std::span<const LogicalBlockAddress> locations) {
  std::vector<std::vector<std::byte>> identifiers;
  identifiers.reserve(directory.entries.size() + 1);
  Result<std::vector<std::byte>> parent = encode_identifier(
      resolved(directory.parent, directory.parent_created, locations), directory.parent_unique_id,
      FileIdentifierDescriptor::kCharacteristicDirectory |
          FileIdentifierDescriptor::kCharacteristicParent,
      {}, directory.icb.logical_block_number);
  std::vector<std::byte>* parent_bytes = parent.value_or_null();
  if (parent_bytes == nullptr) {
    return *parent.error_if_failed();
  }
  identifiers.push_back(std::move(*parent_bytes));
  for (const DirectoryRecord& record : directory.entries) {
    Result<std::vector<std::byte>> encoded = encode_identifier(
        resolved(record.icb, record.created, locations), record.unique_id,
        characteristics_of(record), record.name, directory.icb.logical_block_number);
    std::vector<std::byte>* bytes = encoded.value_or_null();
    if (bytes == nullptr) {
      return *encoded.error_if_failed();
    }
    identifiers.push_back(std::move(*bytes));
  }
  return identifiers;
}

constexpr std::size_t kAedHeaderSize = 24;
constexpr std::size_t kAedLengthOffset = 20;
constexpr std::size_t kAedPreviousOffset = 16;
// load() が 1 度に読む File Entry の数
constexpr std::size_t kNodesPerWindow = 8192;
constexpr std::size_t kMaxChain = AllocationDescriptorReader::Limits{}.max_chain_length;
constexpr std::size_t kExtentsPerAed = (kLogicalBlockSize - kAedHeaderSize) / kLongAdSize;
static_assert(kMaxExtentsPerFile <= kMaxChain * (kExtentsPerAed - 1),
              "the chain of a file at the extent limit must stay within what a reader follows");
constexpr std::uint16_t kAedDescriptorVersion = 3;

std::optional<LogicalBlockAddress> continuation_in(std::span<const std::byte> descriptors,
                                                   std::size_t entry_size,
                                                   std::uint16_t default_reference) noexcept {
  for (std::size_t entry = 0; entry + entry_size <= descriptors.size(); entry += entry_size) {
    if ((le32_at(descriptors, entry) >> 30U) != kExtentContinuation) {
      continue;
    }
    return LogicalBlockAddress{.logical_block_number = le32_at(descriptors, entry + 4),
                               .partition_reference_number =
                                   entry_size == kShortAdSize ? default_reference
                                                              : static_cast<std::uint16_t>(le16_at(
                                                                    descriptors, entry + 8))};
  }
  return std::nullopt;
}

// File Entry の Allocation Descriptor 1 項目の長さ。short_ad・long_ad でなければ 0
std::size_t descriptor_size_of(std::span<const std::byte> block) noexcept {
  const std::uint32_t kind = le16_at(block, kIcbFlagsOffset) & kAllocationKindMask;
  if (kind == kShortAllocation) {
    return kShortAdSize;
  }
  if (kind == kLongAllocation) {
    return kLongAdSize;
  }
  return 0;
}

std::span<const std::byte> entry_descriptors(std::span<const std::byte> block) noexcept {
  const EntryLayout layout = layout_of(block);
  return block.subspan(allocation_offset(block, layout), allocation_length(block, layout));
}

// Allocation Descriptor の列を 1 項目ずつに分ける。継続は除き、長さ 0 の項目で終える。
std::vector<std::vector<std::byte>> descriptors_in(std::span<const std::byte> descriptors,
                                                   std::size_t entry_size) {
  std::vector<std::vector<std::byte>> items;
  for (std::size_t entry = 0; entry + entry_size <= descriptors.size(); entry += entry_size) {
    const std::uint32_t length = le32_at(descriptors, entry);
    if ((length & kExtentLengthMask) == 0) {
      break;
    }
    if ((length >> 30U) == kExtentContinuation) {
      continue;
    }
    const std::span<const std::byte> item = descriptors.subspan(entry, entry_size);
    items.emplace_back(item.begin(), item.end());
  }
  return items;
}

std::vector<std::byte> metadata_aed(std::span<const std::vector<std::byte>> items,
                                    std::size_t entry_size, std::uint32_t block,
                                    std::optional<std::uint32_t> following,
                                    PartitionRef reference) {
  std::vector<std::byte> aed(kLogicalBlockSize);
  std::size_t length = 0;
  for (const std::vector<std::byte>& item : items) {
    std::ranges::copy(item, aed.begin() + static_cast<std::ptrdiff_t>(kAedHeaderSize + length));
    length += item.size();
  }
  if (following.has_value()) {
    put_continuation(std::span{aed}.subspan(kAedHeaderSize + length, entry_size), *following,
                     reference);
    length += entry_size;
  }
  put_le(aed, 0, AllocationExtentDescriptor::kTagId, 2);
  put_le(aed, 2, kAedDescriptorVersion, 2);
  put_le(aed, kTagLocationOffset, block, 4);
  put_le(aed, kAedLengthOffset, length, 4);
  seal(aed, kAedHeaderSize + length);
  return aed;
}

std::size_t items_for_new_aed(std::vector<std::size_t>& counts, std::size_t added,
                              std::size_t entry_capacity, std::size_t per_aed) {
  const std::size_t limit = (counts.size() == 1 ? entry_capacity : per_aed) - 1;
  std::size_t& last = counts.back();
  if (added == 0 || last + added <= limit) {
    last += added;
    return 0;
  }
  const std::size_t moved = last > limit ? last - limit : 0;
  last -= moved;
  return moved + added;
}

void put_long_ad(std::span<std::byte> out, std::size_t entry, std::uint32_t length_and_kind,
                 std::uint32_t block, PartitionRef reference) noexcept {
  put_le(out, entry, length_and_kind, 4);
  put_le(out, entry + 4, block, 4);
  put_le(out, entry + 8, reference, 2);
}

std::uint32_t length_and_kind(const FileExtent& extent) noexcept {
  return static_cast<std::uint32_t>(extent.length) |
         (std::uint32_t{static_cast<std::uint8_t>(extent.kind)} << 30U);
}

std::vector<FileExtent> on_disc_extents(std::span<const FileExtent> extents,
                                        std::uint64_t information_length) {
  std::vector<FileExtent> placed;
  placed.reserve(extents.size() + 1);
  for (const FileExtent& extent : extents) {
    const std::uint64_t end = extent.file_offset + extent.length;
    if (extent.file_offset >= information_length || end <= information_length) {
      placed.push_back(extent);
      continue;
    }
    FileExtent body = extent;
    body.length = information_length - extent.file_offset;
    placed.push_back(body);
    const std::uint64_t tail_offset =
        (information_length + kLogicalBlockSize - 1) / kLogicalBlockSize * kLogicalBlockSize;
    if (extent.kind == ExtentKind::kNotRecorded && end > tail_offset) {
      FileExtent tail = extent;
      tail.file_offset = tail_offset;
      tail.length = end - tail_offset;
      tail.location.logical_block_number +=
          static_cast<std::uint32_t>((tail_offset - extent.file_offset) / kLogicalBlockSize);
      placed.push_back(tail);
    }
  }
  return placed;
}

// Space Bitmap Descriptor。Descriptor CRC Length は 8 で、ビット列は CRC の範囲に入らない。
std::vector<std::byte> space_bitmap_descriptor(std::uint32_t tag_location,
                                               const FreeSpaceMap& map) {
  constexpr std::size_t kCrcLength = 8;
  constexpr std::uint16_t kDescriptorVersion = 3;
  const std::vector<std::byte> bitmap = map.to_bitmap();
  const std::size_t size = SpaceBitmapDescriptor::kHeaderSize + bitmap.size();
  std::vector<std::byte> descriptor(std::size_t{blocks_of(size)} * kLogicalBlockSize);
  put_le(descriptor, 0, SpaceBitmapDescriptor::kTagId, 2);
  put_le(descriptor, 2, kDescriptorVersion, 2);
  put_le(descriptor, kTagLocationOffset, tag_location, 4);
  put_le(descriptor, kDescriptorTagSize, map.block_count(), 4);
  put_le(descriptor, kDescriptorTagSize + 4, bitmap.size(), 4);
  std::ranges::copy(bitmap, descriptor.begin() + SpaceBitmapDescriptor::kHeaderSize);
  seal(descriptor, kDescriptorTagSize + kCrcLength);
  return descriptor;
}

// `lba` を含む ECC ブロックの先頭
Lba ecc_start_of(Lba lba) noexcept { return lba - (lba % kLogicalBlocksPerEccBlock); }

// `created` の番号から、作るディレクトリの `request.directories` の番号への表
std::vector<std::optional<std::size_t>> created_directories_of(const CommitRequest& request) {
  std::vector<std::optional<std::size_t>> directories(request.created.size());
  for (std::size_t index = 0; index < request.directories.size(); ++index) {
    const std::optional<std::size_t>& created = request.directories[index].created;
    if (created.has_value()) {
      directories[*created] = index;
    }
  }
  return directories;
}

// `directory` のエントリのうち、作るものの番号
std::vector<std::size_t> created_in(const DirectoryRewrite& directory) {
  std::vector<std::size_t> created;
  for (const DirectoryRecord& entry : directory.entries) {
    if (entry.created.has_value()) {
      created.push_back(*entry.created);
    }
  }
  return created;
}

std::span<const std::byte> bitmap_in(std::span<const std::byte> descriptor) {
  return descriptor.subspan(SpaceBitmapDescriptor::kHeaderSize);
}

// ブロックのビットを持つブロックの、Space Bitmap Descriptor の中の番号
std::size_t descriptor_block_of(std::uint32_t block) {
  constexpr std::uint32_t kBitsPerByte = 8;
  return (SpaceBitmapDescriptor::kHeaderSize + (block / kBitsPerByte)) / kLogicalBlockSize;
}

// Space Bitmap Descriptor の `first` から `last` のブロックが持つビットに当たるブロック
BlockRange bits_in(std::size_t first, std::size_t last, std::uint32_t block_count) {
  constexpr std::size_t kBitsPerByte = 8;
  constexpr std::size_t kHeader = SpaceBitmapDescriptor::kHeaderSize;
  const std::size_t begin = std::max(first * kLogicalBlockSize, kHeader) - kHeader;
  const std::size_t end = ((last + 1) * kLogicalBlockSize) - kHeader;
  const auto first_block = static_cast<std::uint32_t>(begin * kBitsPerByte);
  const auto end_block =
      static_cast<std::uint32_t>(std::min<std::size_t>(end * kBitsPerByte, block_count));
  return BlockRange{.first_block = first_block, .block_count = end_block - first_block};
}

void append_extents(std::vector<BlockRange>& ranges, std::span<const PhysicalExtent> extents) {
  for (const PhysicalExtent& extent : extents) {
    ranges.push_back(BlockRange{.first_block = static_cast<std::uint32_t>(extent.start_lba),
                                .block_count = static_cast<std::uint32_t>(extent.block_count)});
  }
}

std::vector<BlockRange> used_in(const FreeSpaceMap& map, std::span<const BlockRange> ranges) {
  BlockSet used;
  for (const BlockRange& range : ranges) {
    const std::uint64_t end = std::min<std::uint64_t>(
        std::uint64_t{range.first_block} + range.block_count, map.block_count());
    for (std::uint64_t block = range.first_block; block < end; ++block) {
      const auto number = static_cast<std::uint32_t>(block);
      if ((map.free_mask(number) & 1U) == 0) {
        used.add(BlockRange{.first_block = number, .block_count = 1});
      }
    }
  }
  return used.ranges();
}

bool is_embeddable(std::span<const std::byte> block, std::uint32_t content_bytes) noexcept {
  const EntryLayout layout = layout_of(block);
  return allocation_offset(block, layout) + content_bytes <= kLogicalBlockSize;
}

EntityId rurifs_implementation() {
  EntityId id;
  std::ranges::copy(kRurifsImplementationIdentifier, id.identifier.begin());
  id.suffix[0] = kOsClassUnix;
  id.suffix[1] = kOsIdentifierLinux;
  return id;
}

void put_entity(std::span<std::byte> data, std::size_t offset, const EntityId& id) noexcept {
  data[offset] = static_cast<std::byte>(id.flags);
  const std::span<std::byte> identifier = data.subspan(offset + 1, id.identifier.size());
  std::ranges::transform(id.identifier, identifier.begin(),
                         [](std::uint8_t value) { return static_cast<std::byte>(value); });
  const std::span<std::byte> suffix =
      data.subspan(offset + 1 + id.identifier.size(), id.suffix.size());
  std::ranges::transform(id.suffix, suffix.begin(),
                         [](std::uint8_t value) { return static_cast<std::byte>(value); });
}

constexpr std::size_t kFileLinkCountOffset = 48;
constexpr std::uint16_t kStrategyType4 = 4;
constexpr std::uint8_t kFileTypeDirectory = 4;
constexpr std::uint8_t kFileTypeRegular = 5;
constexpr std::uint8_t kFileTypeSymlink = 12;

void put_link_count(std::span<std::byte> block, std::uint16_t link_count) noexcept {
  put_le(block, kFileLinkCountOffset, link_count, 2);
}

std::uint8_t file_type_of(FileKind kind) noexcept {
  if (kind == FileKind::kDirectory) {
    return kFileTypeDirectory;
  }
  if (kind == FileKind::kSymlink) {
    return kFileTypeSymlink;
  }
  return kFileTypeRegular;
}

constexpr std::size_t kFileEntryAttributeIcbOffset = 112;
constexpr std::size_t kExtendedFileEntryAttributeIcbOffset = 136;

// File Entry の Extended Attribute ICB の欄の位置
std::size_t attribute_icb_offset(std::span<const std::byte> block) noexcept {
  return le16_at(block, 0) == FileEntry::kTagId ? kFileEntryAttributeIcbOffset
                                                : kExtendedFileEntryAttributeIcbOffset;
}

// File Entry が指す Extended Attribute ICB。無ければ値なし
std::optional<LogicalBlockAddress> attribute_icb_of(std::span<const std::byte> block) noexcept {
  const std::size_t offset = attribute_icb_offset(block);
  if ((le32_at(block, offset) & kExtentLengthMask) == 0) {
    return std::nullopt;
  }
  return LogicalBlockAddress{
      .logical_block_number = le32_at(block, offset + 4),
      .partition_reference_number = static_cast<PartitionRef>(le16_at(block, offset + 8))};
}

// File Entry の Extended Attributes 欄を `space` にする。Allocation Descriptor
// の領域を後ろへずらし、 Extended Attribute Header Descriptor の Tag Location を File Entry
// の位置にして封をする
// 差し替えのときに今の Allocation Descriptor の領域を捨てるか。後の手順が作り直す領域は数えない
enum class RebuiltArea : std::uint8_t { kNone, kEmbeddedOnly, kAll };

bool drops_area(std::span<const std::byte> block, RebuiltArea rebuilt) noexcept {
  if (rebuilt == RebuiltArea::kAll) {
    return true;
  }
  return rebuilt == RebuiltArea::kEmbeddedOnly &&
         (le16_at(block, kIcbFlagsOffset) & kAllocationKindMask) == kEmbeddedAllocation;
}

Result<void> replace_embedded(std::vector<std::byte>& block, std::span<const std::byte> space,
                              std::uint32_t entry_block, RebuiltArea area) {
  const EntryLayout layout = layout_of(block);
  const std::size_t descriptors_offset = allocation_offset(block, layout);
  const std::size_t descriptors_length =
      drops_area(block, area) ? 0 : allocation_length(block, layout);
  const std::size_t size = layout.head + space.size() + descriptors_length;
  if (size > kLogicalBlockSize) {
    return failure(ErrorCode::kNoSpace, "the extended attributes do not fit in the file entry");
  }
  std::vector<std::byte> rebuilt(block.begin(),
                                 block.begin() + static_cast<std::ptrdiff_t>(layout.head));
  rebuilt.insert(rebuilt.end(), space.begin(), space.end());
  stamp_attribute_header(std::span{rebuilt}.subspan(layout.head), entry_block);
  const auto descriptors = block.begin() + static_cast<std::ptrdiff_t>(descriptors_offset);
  rebuilt.insert(rebuilt.end(), descriptors,
                 descriptors + static_cast<std::ptrdiff_t>(descriptors_length));
  rebuilt.resize(std::max<std::size_t>(block.size(), kLogicalBlockSize));
  put_le(rebuilt, layout.length_of_extended_attributes, space.size(), 4);
  put_le(rebuilt, layout.length_of_extended_attributes + 4, descriptors_length, 4);
  seal(rebuilt, size);
  block = std::move(rebuilt);
  return {};
}

// 要求が Extended Attributes 欄を変えるなら差し替える
Result<void> apply_embedded(std::vector<std::byte>& block, const AttributeChange& change,
                            std::uint32_t entry_block, RebuiltArea rebuilt) {
  if (!change.embedded.has_value()) {
    return {};
  }
  return replace_embedded(block, *change.embedded, entry_block, rebuilt);
}

// 作るものの Extended File Entry。ディレクトリとファイルは、この後に内容と Allocation Descriptor を
// 今の File Entry と同じ手順で入れる。シンボリックリンクはリンク先を embedded data にする。
Result<std::vector<std::byte>> template_entry(const CreatedEntry& entry, std::uint32_t block,
                                              std::int16_t utc_offset_minutes) {
  ExtendedFileEntry descriptor{tag_at(block)};
  descriptor.icb_tag.strategy_type = kStrategyType4;
  descriptor.icb_tag.maximum_number_of_entries = 1;
  descriptor.icb_tag.file_type = file_type_of(entry.kind);
  descriptor.icb_tag.flags = kLongAllocation;
  descriptor.uid = entry.owner.uid;
  descriptor.gid = entry.owner.gid;
  descriptor.permissions = udf_permissions_of(entry.owner.mode);
  descriptor.file_link_count = entry.link_count;
  descriptor.access_time = to_timestamp(entry.times.access, utc_offset_minutes);
  descriptor.modification_time = to_timestamp(entry.times.modify, utc_offset_minutes);
  descriptor.creation_time =
      to_timestamp(entry.times.create.value_or(entry.times.attribute), utc_offset_minutes);
  descriptor.attribute_time = to_timestamp(entry.times.attribute, utc_offset_minutes);
  descriptor.checkpoint = 1;
  descriptor.implementation_id = rurifs_implementation();
  descriptor.unique_id = entry.unique_id;
  if (entry.kind == FileKind::kSymlink) {
    Result<std::vector<std::byte>> encoded = encode_pathname(entry.symlink_target);
    std::vector<std::byte>* components = encoded.value_or_null();
    if (components == nullptr) {
      return *encoded.error_if_failed();
    }
    descriptor.icb_tag.flags = kEmbeddedAllocation;
    descriptor.information_length = components->size();
    descriptor.object_size = components->size();
    descriptor.allocation_descriptors_or_embedded_data = std::move(*components);
  }
  return DescriptorWriter::write(descriptor);
}

// 内容の中の FID 1 つ
struct FidSlot {
  std::size_t offset = 0;
  std::size_t size = 0;
  bool is_deleted = false;
};

constexpr std::size_t kFidCharacteristicsOffset = 18;
constexpr std::size_t kFidIdentifierLengthOffset = 19;
constexpr std::size_t kFidIcbOffset = 20;
constexpr std::size_t kFidImplementationUseLengthOffset = 36;
constexpr std::size_t kFidIdentifierOffset = 38;
constexpr std::uint8_t kCompressionId16 = 16;
constexpr std::byte kDeletedCompressionId8{254};
constexpr std::byte kDeletedCompressionId16{255};

// 内容を FID の列に解く。Tag Location は、FID が始まるブロックの位置（blocks）と照らす。
std::optional<std::vector<FidSlot>> fid_slots(std::span<const std::byte> content,
                                              std::span<const std::uint32_t> blocks) {
  std::vector<FidSlot> slots;
  for (std::size_t offset = 0; offset < content.size();) {
    const Result<std::unique_ptr<Descriptor>> parsed =
        DescriptorFactory::parse(content.subspan(offset), blocks[offset / kLogicalBlockSize]);
    const std::unique_ptr<Descriptor>* descriptor = parsed.value_or_null();
    if (descriptor == nullptr) {
      return std::nullopt;
    }
    const auto* fid = dynamic_cast<const FileIdentifierDescriptor*>(descriptor->get());
    if (fid == nullptr) {
      return std::nullopt;
    }
    // 親の FID は先頭に 1 つだけ置く。
    if (fid->is_parent() != (offset == 0)) {
      return std::nullopt;
    }
    const auto name_length =
        std::to_integer<std::size_t>(content[offset + kFidIdentifierLengthOffset]);
    if (name_length == 0 && !fid->is_parent()) {
      return std::nullopt;
    }
    // 名前が Descriptor CRC Length の範囲に収まり、4 バイトに切り上げた FID が内容に収まる。
    const std::size_t record = kDescriptorTagSize + fid->tag().descriptor_crc_length;
    if (kFidIdentifierOffset + le16_at(content, offset + kFidImplementationUseLengthOffset) +
            name_length >
        record) {
      return std::nullopt;
    }
    const std::size_t size = (record + 3) / 4 * 4;
    if (size > content.size() - offset) {
      return std::nullopt;
    }
    slots.push_back(FidSlot{.offset = offset, .size = size, .is_deleted = fid->is_deleted()});
    offset += size;
  }
  if (slots.empty()) {
    return std::nullopt;
  }
  return slots;
}

// FID に Deleted ビットを立て、ICB を 0 にし、名前の圧縮 ID を 8 は 254、16 は 255 にする。
void mark_deleted(std::span<std::byte> fid) noexcept {
  fid[kFidCharacteristicsOffset] |= std::byte{FileIdentifierDescriptor::kCharacteristicDeleted};
  std::ranges::fill(fid.subspan(kFidIcbOffset, kLongAdSize), std::byte{0});
  std::byte& compression =
      fid[kFidIdentifierOffset + le16_at(fid, kFidImplementationUseLengthOffset)];
  compression =
      compression == std::byte{kCompressionId16} ? kDeletedCompressionId16 : kDeletedCompressionId8;
  reseal(fid);
}

std::vector<bool> moved_blocks(std::span<const std::byte> old, std::span<const std::byte> bytes) {
  const std::size_t count = blocks_of(bytes.size());
  std::vector<bool> moved(count);
  for (std::size_t block = 0; block < count; ++block) {
    const std::size_t begin = block * kLogicalBlockSize;
    const std::size_t end = std::min(begin + kLogicalBlockSize, bytes.size());
    moved[block] = end > old.size() || !std::ranges::equal(bytes.subspan(begin, end - begin),
                                                           old.subspan(begin, end - begin));
  }
  return moved;
}

// Tag の後ろのバイト列
std::vector<std::byte> body_of(std::span<const std::byte> fid) {
  return {std::next(fid.begin(), kDescriptorTagSize), fid.end()};
}

std::vector<std::byte> identity_of(std::span<const std::byte> fid) {
  const std::span<const std::byte> head =
      fid.subspan(kDescriptorTagSize, kFidImplementationUseLengthOffset - kDescriptorTagSize);
  const std::span<const std::byte> name =
      fid.subspan(kFidIdentifierOffset + le16_at(fid, kFidImplementationUseLengthOffset),
                  std::to_integer<std::size_t>(fid[kFidIdentifierLengthOffset]));
  std::vector<std::byte> identity(head.begin(), head.end());
  identity.insert(identity.end(), name.begin(), name.end());
  return identity;
}

constexpr std::size_t kPaddedImplementationUse = 32;

bool has_short_gap_after(std::size_t end) noexcept {
  return end % kLogicalBlockSize > kLogicalBlockSize - kDescriptorTagSize;
}

void pad_identifier(std::vector<std::byte>& fid) {
  const std::size_t crc_length = le16_at(fid, kTagCrcLengthOffset);
  fid.insert(std::next(fid.begin(), kFidIdentifierOffset), kPaddedImplementationUse, std::byte{0});
  put_le(fid, kFidImplementationUseLengthOffset,
         le16_at(fid, kFidImplementationUseLengthOffset) + kPaddedImplementationUse, 2);
  put_entity(fid, kFidIdentifierOffset, rurifs_implementation());
  seal(fid, kDescriptorTagSize + crc_length + kPaddedImplementationUse);
}

void pad_identifiers(std::span<std::vector<std::byte>> identifiers, std::size_t first_offset) {
  std::size_t end = first_offset;
  for (std::vector<std::byte>& identifier : identifiers) {
    end += identifier.size();
    if (has_short_gap_after(end)) {
      pad_identifier(identifier);
      end += kPaddedImplementationUse;
    }
  }
}

// File Entry と連鎖の Allocation Descriptor（継続は飛ばす）が指す内容のブロックの位置。
// 記録済みでない断片・途中の断片の長さがブロックの倍数でない・長さの和が情報長と違う内容は、
// ブロック単位で表せないので値なし。
std::optional<std::vector<LogicalBlockAddress>> content_addresses(
    std::span<const std::byte> descriptors, std::size_t entry_size, PartitionRef metadata_reference,
    std::uint64_t information_length) {
  std::vector<LogicalBlockAddress> addresses;
  std::uint64_t covered = 0;
  for (std::size_t entry = 0; entry + entry_size <= descriptors.size(); entry += entry_size) {
    const std::uint32_t extent = le32_at(descriptors, entry);
    if ((extent >> 30U) == kExtentContinuation) {
      continue;
    }
    if ((extent >> 30U) != 0 || covered % kLogicalBlockSize != 0) {
      return std::nullopt;
    }
    const auto reference = static_cast<PartitionRef>(
        entry_size == kShortAdSize ? metadata_reference : le16_at(descriptors, entry + 8));
    const std::uint32_t first = le32_at(descriptors, entry + 4);
    for (std::uint32_t index = 0; index < blocks_of(extent & kExtentLengthMask); ++index) {
      addresses.push_back(LogicalBlockAddress{.logical_block_number = first + index,
                                              .partition_reference_number = reference});
    }
    covered += extent & kExtentLengthMask;
  }
  if (covered != information_length) {
    return std::nullopt;
  }
  return addresses;
}

// 親の FID の Tag の後ろが新しい親の FID と違えば書き換えて封をし直す。同じなら変えない
// （Tag Serial Number などを保ち、ブロックを置き換えないため）。
void replace_parent(std::span<std::byte> parent, std::span<const std::byte> identifier) {
  if (body_of(parent) == body_of(identifier)) {
    return;
  }
  std::ranges::copy(identifier.subspan(kDescriptorTagSize),
                    std::next(parent.begin(), kDescriptorTagSize));
  reseal(parent);
}

// merge_identifiers() の結果
struct MergedIdentifiers {
  std::vector<FidSlot> placed;
  std::size_t deleted_bytes = 0;
};

MergedIdentifiers merge_identifiers(std::vector<std::byte>& bytes, std::span<const FidSlot> slots,
                                    std::span<const std::vector<std::byte>> identifiers) {
  MergedIdentifiers merged{.placed = {slots.begin(), slots.end()}, .deleted_bytes = 0};
  std::multimap<std::vector<std::byte>, FidSlot> live;
  for (const FidSlot& slot : slots.subspan(1)) {
    if (slot.is_deleted) {
      merged.deleted_bytes += slot.size;
    } else {
      live.emplace(identity_of(std::span{bytes}.subspan(slot.offset, slot.size)), slot);
    }
  }
  std::vector<std::byte> appended;
  for (const std::vector<std::byte>& identifier : identifiers) {
    const auto match = live.find(identity_of(identifier));
    if (match == live.end()) {
      std::vector<std::byte> fid = identifier;
      const std::size_t offset = bytes.size() + appended.size();
      if (has_short_gap_after(offset + fid.size())) {
        pad_identifier(fid);
      }
      merged.placed.push_back(FidSlot{.offset = offset, .size = fid.size()});
      appended.insert(appended.end(), fid.begin(), fid.end());
    } else {
      live.erase(match);
    }
  }
  for (const auto& [identity, slot] : live) {
    mark_deleted(std::span{bytes}.subspan(slot.offset, slot.size));
    merged.deleted_bytes += slot.size;
  }
  bytes.insert(bytes.end(), appended.begin(), appended.end());
  return merged;
}

// 置き換えるブロックで始まる FID の位置
std::vector<std::size_t> resealed_of(const std::vector<bool>& moved,
                                     std::span<const FidSlot> slots) {
  std::vector<std::size_t> resealed;
  for (const FidSlot& slot : slots) {
    if (moved[slot.offset / kLogicalBlockSize]) {
      resealed.push_back(slot.offset);
    }
  }
  return resealed;
}

// kept の block から続く、置き換えるブロックの終わり
std::size_t moved_run_end(std::span<const std::optional<std::uint32_t>> kept,
                          std::size_t block) noexcept {
  std::size_t end = block;
  while (end < kept.size() && !kept[end].has_value()) {
    ++end;
  }
  return end;
}

}  // namespace

namespace {

std::optional<CommitTargets> targets_of(const VolumeLayout& layout, std::uint32_t data_start_block,
                                        bool is_bitmap_required) {
  const auto metadata = std::ranges::find_if(layout.partitions, [is_bitmap_required](
                                                                    const PartitionEntry& entry) {
    return entry.metadata_payload.has_value() &&
           (!is_bitmap_required || entry.metadata_payload->metadata_bitmap_file_icb.has_value());
  });
  if (metadata == layout.partitions.end() || !layout.integrity.has_value()) {
    return std::nullopt;
  }
  const MetadataPartitionMapPayload payload =
      metadata->metadata_payload.value_or(MetadataPartitionMapPayload{});
  const auto physical =
      std::ranges::find(layout.partitions, payload.metadata_file_icb.partition_reference_number,
                        &PartitionEntry::reference_number);
  if (physical == layout.partitions.end()) {
    return std::nullopt;
  }
  std::optional<std::uint32_t> file_set_block;
  if (layout.file_set_location.partition_reference_number == metadata->reference_number) {
    file_set_block = layout.file_set_location.logical_block_number;
  }
  return CommitTargets{
      .integrity_lba = layout.integrity->location,
      .partition_start = physical->starting_location,
      .physical_reference = physical->reference_number,
      .metadata_reference = metadata->reference_number,
      .unallocated_space_bitmap_block = physical->unallocated_space_bitmap_block,
      .metadata_file_block = payload.metadata_file_icb.logical_block_number,
      .metadata_mirror_block = payload.metadata_mirror_file_icb.logical_block_number,
      .metadata_bitmap_file_block =
          payload.metadata_bitmap_file_icb.value_or(LogicalBlockAddress{}).logical_block_number,
      .data_start_block = data_start_block,
      .file_set_block = file_set_block};
}

}  // namespace

std::optional<CommitTargets> commit_targets_of(const VolumeLayout& layout,
                                               std::uint32_t data_start_block) {
  return targets_of(layout, data_start_block, true);
}

std::optional<CommitTargets> write_once_targets_of(const VolumeLayout& layout,
                                                   std::uint32_t data_start_block) {
  return targets_of(layout, data_start_block, false);
}

std::vector<std::pair<Lba, std::uint32_t>> bitmap_areas_of(const CommitTargets& targets,
                                                           const FreeSpace& free_space) {
  constexpr std::uint64_t kBitsPerByte = 8;
  const std::uint64_t bytes =
      SpaceBitmapDescriptor::kHeaderSize +
      ((free_space.physical.block_count() + kBitsPerByte - 1) / kBitsPerByte);
  return {{targets.partition_start + targets.unallocated_space_bitmap_block, blocks_of(bytes)},
          {free_space.metadata_bitmap_lba, free_space.metadata_bitmap_blocks}};
}

MetadataCommitter::MetadataCommitter(const CommitTargets& targets, FreeSpace free_space,
                                     Logger& logger, DataWriteMode data_write_mode,
                                     std::int16_t utc_offset_minutes)
    : targets_(targets),
      free_space_(std::move(free_space)),
      logger_(logger),
      recorded_physical_(free_space_.physical),
      recorded_metadata_(free_space_.metadata),
      data_write_mode_(data_write_mode),
      utc_offset_minutes_(utc_offset_minutes) {}

MetadataCommitter::MetadataCommitter(const CommitTargets& targets, FreeSpace free_space,
                                     TrackSpace tracks, Logger& logger,
                                     DataWriteMode data_write_mode, std::int16_t utc_offset_minutes)
    : MetadataCommitter(targets, std::move(free_space), logger, data_write_mode,
                        utc_offset_minutes) {
  free_blocks_ = tracks.free_blocks();
  tracks_.emplace(std::move(tracks));
}

const FreeSpace& MetadataCommitter::free_space() const noexcept { return free_space_; }

std::uint64_t MetadataCommitter::free_blocks() const noexcept {
  if (tracks_.has_value()) {
    return free_blocks_;
  }
  return free_space_.physical.free_blocks();
}

PartitionRef MetadataCommitter::physical_reference() const noexcept {
  return targets_.physical_reference;
}

void MetadataCommitter::set_observer(OverwriteObserver* observer) noexcept { observer_ = observer; }

void MetadataCommitter::expect_close(const IntegrityValues& values) noexcept {
  closing_ = values;
  is_integrity_open_ = true;
}

void MetadataCommitter::reclaim(const BlockCandidates& unreferenced) {
  unwritten_release_ = {.physical = used_in(free_space_.physical, unreferenced.physical),
                        .metadata = used_in(free_space_.metadata, unreferenced.metadata)};
  candidates_.add(unwritten_release_);
  release(unwritten_release_);
}

Result<void> MetadataCommitter::write_recovery(DeviceSession& session) {
  if (session.recovered().empty() && unwritten_release_.empty()) {
    return {};
  }
  is_track_stale_ = tracks_.has_value();
  const Result<void> recovered = write_recovered_blocks(session);
  const Error* unrecovered = recovered.error_if_failed();
  if (unrecovered != nullptr) {
    return *unrecovered;
  }
  if (!unwritten_release_.metadata.empty()) {
    const Result<void> bitmap = write_metadata_bitmap(session, free_space_.metadata);
    const Error* unwritten = bitmap.error_if_failed();
    if (unwritten != nullptr) {
      return *unwritten;
    }
  }
  const Result<void> unallocated = write_unallocated_bits(session, unwritten_release_.physical);
  const Error* refused = unallocated.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  unwritten_release_ = {};
  if (observer_ != nullptr) {
    observer_->after_recovery(candidates_.blocks());
  }
  return {};
}

Result<void> MetadataCommitter::write_recovered_blocks(DeviceSession& session) {
  while (!session.recovered().empty()) {
    // 書いている間に表が変わっても、書く中身が残るように写す
    const RecoveredBlock block = session.recovered().in_order().front();
    const Result<void> recorded = record_ecc_block(session, block.lba, block.image);
    const Error* refused = recorded.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
    session.recovered().forget(block.lba, kLogicalBlocksPerEccBlock);
  }
  return {};
}

void MetadataCommitter::add_candidates(const BlockCandidates& added) {
  // 長さ 0 の範囲を除き、隣り合う範囲をまとめる
  CandidateSet joined;
  joined.add(added);
  const BlockCandidates blocks = joined.blocks();
  if (blocks.empty()) {
    return;
  }
  candidates_.add(blocks);
  if (observer_ != nullptr) {
    observer_->before_reclaimable(blocks);
  }
}

std::optional<std::uint64_t> MetadataCommitter::recorded_blocks() const {
  if (!tracks_.has_value()) {
    return std::nullopt;
  }
  return tracks_->recorded_blocks();
}

void MetadataCommitter::notify_overwrite(std::span<const EccImage> images) const {
  if (observer_ != nullptr) {
    observer_->before_overwrite(images);
  }
}

void MetadataCommitter::notify_switch(const SwitchImages& images) const {
  std::vector<EccImage> overwritten;
  overwritten.reserve(images.size());
  for (const auto& [ecc_lba, image] : images) {
    overwritten.push_back(EccImage{.lba = ecc_lba, .bytes = image});
  }
  notify_overwrite(overwritten);
}

void MetadataCommitter::notify_commit() {
  if (observer_ != nullptr) {
    observer_->after_commit(recorded_blocks(), candidates_.blocks());
  }
}

Result<void> MetadataCommitter::record_key_in(DeviceSession& session, std::uint32_t entry_block,
                                              const JournalKey& key) {
  const Lba lba = targets_.partition_start + entry_block;
  MetadataReads reads(session);
  Result<std::vector<std::byte>> read = read_entry(reads, lba, entry_block);
  std::vector<std::byte>* entry = read.value_or_null();
  if (entry == nullptr) {
    return *read.error_if_failed();
  }
  const EntryLayout layout = layout_of(*entry);
  const std::span<const std::byte> space =
      std::span{*entry}.subspan(layout.head, le32_at(*entry, layout.length_of_extended_attributes));
  Result<std::vector<std::byte>> keyed = with_journal_key(space, key);
  const std::vector<std::byte>* replaced = keyed.value_or_null();
  if (replaced == nullptr) {
    return *keyed.error_if_failed();
  }
  const Result<void> rebuilt = replace_embedded(*entry, *replaced, entry_block, RebuiltArea::kNone);
  const Error* unrebuilt = rebuilt.error_if_failed();
  if (unrebuilt != nullptr) {
    return *unrebuilt;
  }
  return write_in_place(session, lba, *entry);
}

Result<void> MetadataCommitter::record_journal_key(DeviceSession& session, const JournalKey& key,
                                                   const IntegrityValues& closing) {
  const Result<void> opened = open_integrity(session, CommitRequest{});
  const Error* unopened = opened.error_if_failed();
  if (unopened != nullptr) {
    return *unopened;
  }
  for (const std::uint32_t block : {targets_.metadata_file_block, targets_.metadata_mirror_block}) {
    const Result<void> recorded = record_key_in(session, block, key);
    const Error* unrecorded = recorded.error_if_failed();
    if (unrecorded != nullptr) {
      return *unrecorded;
    }
  }
  if (tracks_.has_value()) {
    const Result<void> refreshed = tracks_->refresh(session);
    is_track_stale_ = refreshed.error_if_failed() != nullptr;
    free_blocks_ = tracks_->free_blocks();
  }
  closing_ = closing;
  notify_commit();
  return {};
}

DataArea MetadataCommitter::data_area() const noexcept {
  const auto misalignment =
      static_cast<std::uint32_t>(targets_.partition_start % kLogicalBlocksPerEccBlock);
  return DataArea{
      .physical = targets_.physical_reference,
      .first_ecc_block = (kLogicalBlocksPerEccBlock - misalignment) % kLogicalBlocksPerEccBlock,
      .block_count = free_space_.physical.block_count()};
}

Result<Lba> MetadataCommitter::lba_of(const LogicalBlockAddress& address) const {
  const std::optional<Lba> lba = address.partition_reference_number == targets_.metadata_reference
                                     ? free_space_.metadata.lba_of(address.logical_block_number)
                                     : std::nullopt;
  if (!lba.has_value()) {
    return failure(ErrorCode::kCorruptExtentList,
                   "a metadata location is outside the metadata partition");
  }
  return *lba;
}

Result<std::vector<std::byte>> MetadataCommitter::read_verified(MetadataReads& reads, Lba lba,
                                                                std::uint32_t tag_location) {
  Result<std::vector<std::byte>> read = reads.take(lba);
  const std::vector<std::byte>* block = read.value_or_null();
  if (block == nullptr) {
    return read;
  }
  const Result<std::unique_ptr<Descriptor>> parsed = DescriptorFactory::parse(*block, tag_location);
  if (parsed.value_or_null() == nullptr) {
    return *parsed.error_if_failed();
  }
  return read;
}

Result<std::vector<std::byte>> MetadataCommitter::read_entry(MetadataReads& reads, Lba lba,
                                                             std::uint32_t tag_location) {
  Result<std::vector<std::byte>> read = read_verified(reads, lba, tag_location);
  const std::vector<std::byte>* block = read.value_or_null();
  if (block == nullptr) {
    return read;
  }
  const std::uint32_t identifier = le16_at(*block, 0);
  if (identifier != FileEntry::kTagId && identifier != ExtendedFileEntry::kTagId) {
    return failure(ErrorCode::kUnknownDescriptor, "expected a File Entry or Extended File Entry");
  }
  return read;
}

// 内容を File Entry の外に置いたディレクトリの、内容のブロックの位置
std::optional<std::vector<LogicalBlockAddress>> MetadataCommitter::content_locations(
    const NodeRead& node) const {
  if (node.walk.entry_size == 0) {
    return std::nullopt;
  }
  const std::span<const std::byte> inline_descriptors = entry_descriptors(node.block);
  std::vector<std::byte> descriptors(inline_descriptors.begin(), inline_descriptors.end());
  descriptors.insert(descriptors.end(), node.walk.chain.descriptors.begin(),
                     node.walk.chain.descriptors.end());
  return content_addresses(descriptors, node.walk.entry_size, targets_.metadata_reference,
                           le64_at(node.block, kInformationLengthOffset));
}

std::optional<MetadataCommitter::OldContent> MetadataCommitter::read_old_content(
    MetadataReads& reads, std::span<const LogicalBlockAddress> locations,
    std::uint64_t information_length) const {
  OldContent old;
  for (const LogicalBlockAddress& address : locations) {
    const Result<Lba> location = lba_of(address);
    const Lba* lba = location.value_or_null();
    if (lba == nullptr) {
      return std::nullopt;
    }
    const Result<std::vector<std::byte>> read = reads.take(*lba);
    const std::vector<std::byte>* data = read.value_or_null();
    if (data == nullptr) {
      return std::nullopt;
    }
    old.bytes.insert(old.bytes.end(), data->begin(), data->end());
    old.blocks.push_back(address.logical_block_number);
  }
  old.bytes.resize(information_length);
  return old;
}

std::optional<MetadataCommitter::PartialContent> MetadataCommitter::plan_partial(
    const OldContent& old, std::span<const std::vector<std::byte>> identifiers) {
  const std::optional<std::vector<FidSlot>> slots = fid_slots(old.bytes, old.blocks);
  if (!slots.has_value() || slots->front().size != identifiers.front().size()) {
    return std::nullopt;
  }
  if (std::ranges::any_of(*slots, [](const FidSlot& slot) {
        return has_short_gap_after(slot.offset + slot.size);
      })) {
    return std::nullopt;
  }
  PartialContent partial;
  partial.bytes = old.bytes;
  replace_parent(std::span{partial.bytes}.first(slots->front().size), identifiers.front());
  const MergedIdentifiers merged = merge_identifiers(partial.bytes, *slots, identifiers.subspan(1));
  if (merged.deleted_bytes * 2 >= partial.bytes.size()) {
    return std::nullopt;
  }
  const std::vector<bool> moved = moved_blocks(old.bytes, partial.bytes);
  if (std::ranges::all_of(moved, [](bool is_moved) { return is_moved; })) {
    return std::nullopt;
  }
  for (std::size_t block = 0; block < moved.size(); ++block) {
    partial.kept.push_back(moved[block] ? std::nullopt : std::optional{old.blocks[block]});
  }
  for (std::size_t block = 0; block < old.blocks.size(); ++block) {
    if (moved[block]) {
      partial.replaced.push_back(old.blocks[block]);
    }
  }
  partial.resealed = resealed_of(moved, merged.placed);
  return partial;
}

void MetadataCommitter::plan_source(Source& source) const {
  if (is_embeddable(source.block, source.content_bytes)) {
    return;
  }
  if (source.old_content.has_value() && !rewrites_whole_lists()) {
    source.partial = plan_partial(*source.old_content, source.identifiers);
  }
  if (source.partial.has_value()) {
    source.content_bytes = static_cast<std::uint32_t>(source.partial->bytes.size());
    return;
  }
  pad_identifiers(source.identifiers, 0);
  source.content_bytes = 0;
  for (const std::vector<std::byte>& identifier : source.identifiers) {
    source.content_bytes += static_cast<std::uint32_t>(identifier.size());
  }
}

Result<MetadataCommitter::ContentPlacement> MetadataCommitter::place_partial(
    DeviceSession& session, Placement& placement, const PartialContent& partial) {
  ContentPlacement content;
  std::vector<std::uint32_t> locations(partial.kept.size());
  std::size_t block = 0;
  while (block < partial.kept.size()) {
    const std::optional<std::uint32_t>& kept = partial.kept[block];
    if (kept.has_value()) {
      locations[block] = *kept;
      ++block;
      continue;
    }
    const std::size_t end = moved_run_end(partial.kept, block);
    while (block < end) {
      const Result<Taken> taken =
          take(session, placement,
               static_cast<std::uint32_t>(std::min<std::size_t>(end - block, kExtensionBlocks)));
      const Taken* piece = taken.value_or_null();
      if (piece == nullptr) {
        return *taken.error_if_failed();
      }
      content.moved.push_back(MovedPiece{.first_content_block = static_cast<std::uint32_t>(block),
                                         .blocks = piece->blocks,
                                         .run = piece->run,
                                         .first_block = piece->first_block});
      for (std::uint32_t index = 0; index < piece->blocks; ++index) {
        locations[block + index] = piece->first_block + index;
      }
      block += piece->blocks;
    }
  }
  content.extents = extents_of(locations, static_cast<std::uint32_t>(partial.bytes.size()));
  return content;
}

std::vector<FileExtent> MetadataCommitter::extents_of(std::span<const std::uint32_t> locations,
                                                      std::uint32_t content_bytes) const {
  std::vector<FileExtent> extents;
  std::uint32_t offset = 0;
  std::size_t first = 0;
  while (first < locations.size()) {
    std::size_t end = first + 1;
    while (end < locations.size() && locations[end] == locations[end - 1] + 1) {
      ++end;
    }
    const std::uint32_t length = std::min<std::uint32_t>(
        content_bytes - offset, static_cast<std::uint32_t>(end - first) * kLogicalBlockSize);
    extents.push_back(content_extent(offset, length, locations[first]));
    offset += length;
    first = end;
  }
  return extents;
}

void MetadataCommitter::fill_partial(Placement& placement, const PartialContent& partial,
                                     const ContentPlacement& content) {
  std::vector<std::byte> bytes = partial.bytes;
  for (const std::size_t offset : partial.resealed) {
    const std::span<std::byte> fid = std::span{bytes}.subspan(offset);
    put_le(fid, kTagLocationOffset, block_of(content, offset), 4);
    reseal(fid);
  }
  for (const MovedPiece& piece : content.moved) {
    const std::size_t begin = std::size_t{piece.first_content_block} * kLogicalBlockSize;
    const std::size_t length =
        std::min(std::size_t{piece.blocks} * kLogicalBlockSize, bytes.size() - begin);
    std::ranges::copy(std::span{bytes}.subspan(begin, length),
                      slot(placement, piece.run, piece.first_block, length).begin());
  }
}

MetadataCommitter::ChainWalk MetadataCommitter::begin_chain(std::span<const std::byte> block,
                                                            PartitionRef partition) {
  ChainWalk walk;
  walk.entry_size = descriptor_size_of(block);
  if (walk.entry_size != 0) {
    walk.next = continuation_in(entry_descriptors(block), walk.entry_size, partition);
  }
  return walk;
}

// `walk.next` の Allocation Extent Descriptor を読み、連鎖を 1 つ進める。
Result<void> MetadataCommitter::advance_chain(MetadataReads& reads, ChainWalk& walk,
                                              PartitionRef partition) const {
  const LogicalBlockAddress address = walk.next.value_or(LogicalBlockAddress{});
  const Result<std::vector<std::byte>> extension =
      read_extension(reads, address, partition, walk.chain.blocks);
  const std::vector<std::byte>* aed = extension.value_or_null();
  if (aed == nullptr) {
    return *extension.error_if_failed();
  }
  walk.chain.blocks.push_back(address.logical_block_number);
  const std::span<const std::byte> descriptors = std::span{*aed}.subspan(
      kAedHeaderSize,
      std::min<std::size_t>(le32_at(*aed, kAedLengthOffset), aed->size() - kAedHeaderSize));
  walk.chain.descriptors.insert(walk.chain.descriptors.end(), descriptors.begin(),
                                descriptors.end());
  walk.chain.item_counts.push_back(descriptors_in(descriptors, walk.entry_size).size());
  walk.next = continuation_in(descriptors, walk.entry_size, partition);
  return {};
}

Result<MetadataCommitter::ExtensionChain> MetadataCommitter::extension_chain(
    MetadataReads& reads, std::span<const std::byte> block, PartitionRef partition) const {
  ChainWalk walk = begin_chain(block, partition);
  while (walk.next.has_value()) {
    const Result<void> advanced = advance_chain(reads, walk, partition);
    const Error* stopped = advanced.error_if_failed();
    if (stopped != nullptr) {
      return *stopped;
    }
  }
  return std::move(walk.chain);
}

Result<MetadataCommitter::Loaded> MetadataCommitter::load(DeviceSession& session,
                                                          const CommitRequest& request) const {
  Loaded loaded;
  for (const DirectoryRewrite& directory : request.directories) {
    Source source;
    source.owner = directory.owner;
    source.times = directory.times;
    source.link_count = directory.link_count;
    source.created = directory.created;
    source.switches_first = directory.switches_first;
    loaded.directories.push_back(std::move(source));
  }
  for (const FileRewrite& file : request.files) {
    FileSource source;
    source.created = file.created;
    loaded.files.push_back(std::move(source));
  }
  loaded.entries.resize(request.entries.size());
  loaded.removed.resize(request.removed.size());
  loaded.orphaned.resize(request.orphaned.size());

  std::vector<NodeRead> nodes = nodes_to_read(request);
  for (NodeRead& node : nodes) {
    const Result<Lba> location = lba_of(node.icb);
    const Lba* lba = location.value_or_null();
    if (lba == nullptr) {
      return *location.error_if_failed();
    }
    node.lba = *lba;
  }
  std::ranges::sort(nodes, {}, &NodeRead::lba);
  for (std::size_t begin = 0; begin < nodes.size(); begin += kNodesPerWindow) {
    const std::span<NodeRead> window =
        std::span{nodes}.subspan(begin, std::min(kNodesPerWindow, nodes.size() - begin));
    const Result<void> read = load_window(session, window, request, loaded);
    const Error* unread = read.error_if_failed();
    if (unread != nullptr) {
      return *unread;
    }
  }
  return loaded;
}

std::vector<MetadataCommitter::NodeRead> MetadataCommitter::nodes_to_read(
    const CommitRequest& request) const {
  std::vector<NodeRead> nodes;
  for (std::size_t index = 0; index < request.directories.size(); ++index) {
    const DirectoryRewrite& directory = request.directories[index];
    if (!directory.created.has_value()) {
      nodes.push_back(node_at(NodeKind::kDirectory, index, directory.icb,
                              directory.attributes.icb.has_value()));
    }
  }
  for (std::size_t index = 0; index < request.files.size(); ++index) {
    const FileRewrite& file = request.files[index];
    if (!file.created.has_value()) {
      nodes.push_back(node_at(NodeKind::kFile, index, file.icb, file.attributes.icb.has_value()));
    }
  }
  for (std::size_t index = 0; index < request.entries.size(); ++index) {
    const EntryRewrite& entry = request.entries[index];
    nodes.push_back(node_at(NodeKind::kEntry, index, entry.icb, entry.attributes.icb.has_value()));
  }
  add_removed(nodes, NodeKind::kRemoved, request.removed);
  // 追記型は空きに戻さないので、名前を除いただけのノードは読まない。
  if (!tracks_.has_value()) {
    add_removed(nodes, NodeKind::kOrphaned, request.orphaned);
  }
  return nodes;
}

void MetadataCommitter::add_removed(std::vector<NodeRead>& nodes, NodeKind kind,
                                    std::span<const RemovedEntry> removed) {
  for (std::size_t index = 0; index < removed.size(); ++index) {
    const std::optional<LogicalBlockAddress>& icb = removed[index].icb;
    if (icb.has_value()) {
      nodes.push_back(node_at(kind, index, *icb, true));
    }
  }
}

MetadataCommitter::NodeRead MetadataCommitter::node_at(NodeKind kind, std::size_t index,
                                                       const LogicalBlockAddress& icb,
                                                       bool frees_attributes) {
  NodeRead node;
  node.kind = kind;
  node.index = index;
  node.icb = icb;
  node.frees_attributes = frees_attributes;
  return node;
}

// 後の段の位置は、前の段を読むまで分からない。段ごとに、位置をすべて集めてから読む。
Result<void> MetadataCommitter::load_window(DeviceSession& session, std::span<NodeRead> nodes,
                                            const CommitRequest& request, Loaded& loaded) const {
  MetadataReads reads(session);
  Result<void> step = read_entries(reads, nodes);
  if (step.error_if_failed() == nullptr) {
    step = read_attribute_icbs(reads, nodes);
  }
  if (step.error_if_failed() == nullptr) {
    step = read_chains(reads, nodes);
  }
  if (step.error_if_failed() != nullptr) {
    return step;
  }
  read_contents(reads, nodes);
  for (NodeRead& node : nodes) {
    step = store_node(node, request, loaded);
    if (step.error_if_failed() != nullptr) {
      return step;
    }
    // 除いたノードの File Entry は、ここで要らなくなる。
    node = NodeRead{};
  }
  return {};
}

Result<void> MetadataCommitter::read_entries(MetadataReads& reads, std::span<NodeRead> nodes) {
  std::vector<Lba> lbas;
  lbas.reserve(nodes.size());
  for (const NodeRead& node : nodes) {
    lbas.push_back(node.lba);
  }
  reads.prepare(std::move(lbas));
  for (NodeRead& node : nodes) {
    Result<std::vector<std::byte>> read =
        read_entry(reads, node.lba, node.icb.logical_block_number);
    std::vector<std::byte>* block = read.value_or_null();
    if (block == nullptr) {
      return *read.error_if_failed();
    }
    node.block = std::move(*block);
  }
  return {};
}

Result<void> MetadataCommitter::read_attribute_icbs(MetadataReads& reads,
                                                    std::span<NodeRead> nodes) const {
  std::vector<std::pair<NodeRead*, LogicalBlockAddress>> replaced;
  std::vector<Lba> lbas;
  for (NodeRead& node : nodes) {
    const std::optional<LogicalBlockAddress> address =
        node.frees_attributes ? attribute_icb_of(node.block) : std::nullopt;
    if (!address.has_value()) {
      continue;
    }
    replaced.emplace_back(&node, *address);
    const Result<Lba> location = lba_of(*address);
    const Lba* lba = location.value_or_null();
    if (lba != nullptr) {
      lbas.push_back(*lba);
    }
  }
  reads.prepare(std::move(lbas));
  for (const auto& [node, address] : replaced) {
    Result<std::vector<PhysicalExtent>> loaded = load_attribute_icb(reads, address);
    std::vector<PhysicalExtent>* blocks = loaded.value_or_null();
    if (blocks == nullptr) {
      return *loaded.error_if_failed();
    }
    node->attribute_blocks = std::move(*blocks);
  }
  return {};
}

Result<void> MetadataCommitter::read_chains(MetadataReads& reads, std::span<NodeRead> nodes) const {
  std::vector<ChainWalk*> walks;
  for (NodeRead& node : nodes) {
    if (node.kind != NodeKind::kEntry) {
      node.walk = begin_chain(node.block, targets_.metadata_reference);
      walks.push_back(&node.walk);
    }
  }
  std::erase_if(walks, [](const ChainWalk* walk) { return !walk->next.has_value(); });
  while (!walks.empty()) {
    std::vector<Lba> lbas;
    for (const ChainWalk* walk : walks) {
      const Result<Lba> location =
          extension_lba(walk->next.value_or(LogicalBlockAddress{}), targets_.metadata_reference);
      const Lba* lba = location.value_or_null();
      if (lba != nullptr) {
        lbas.push_back(*lba);
      }
    }
    reads.prepare(std::move(lbas));
    for (ChainWalk* walk : walks) {
      Result<void> advanced = advance_chain(reads, *walk, targets_.metadata_reference);
      if (advanced.error_if_failed() != nullptr) {
        return advanced;
      }
    }
    std::erase_if(walks, [](const ChainWalk* walk) { return !walk->next.has_value(); });
  }
  return {};
}

void MetadataCommitter::read_contents(MetadataReads& reads, std::span<NodeRead> nodes) const {
  std::vector<std::pair<NodeRead*, std::vector<LogicalBlockAddress>>> contents;
  std::vector<Lba> lbas;
  for (NodeRead& node : nodes) {
    std::optional<std::vector<LogicalBlockAddress>> locations =
        node.kind == NodeKind::kDirectory ? content_locations(node) : std::nullopt;
    if (!locations.has_value()) {
      continue;
    }
    for (const LogicalBlockAddress& address : *locations) {
      const Result<Lba> location = lba_of(address);
      const Lba* lba = location.value_or_null();
      if (lba != nullptr) {
        lbas.push_back(*lba);
      }
    }
    contents.emplace_back(&node, std::move(*locations));
  }
  reads.prepare(std::move(lbas));
  for (const auto& [node, locations] : contents) {
    node->old_content =
        read_old_content(reads, locations, le64_at(node->block, kInformationLengthOffset));
  }
}

Result<void> MetadataCommitter::store_node(NodeRead& node, const CommitRequest& request,
                                           Loaded& loaded) const {
  if (node.kind == NodeKind::kDirectory) {
    Source& source = loaded.directories[node.index];
    source.from = node.icb;
    source.lba = node.lba;
    source.chained_extents = content_extents(node.walk.chain.descriptors, node.walk.entry_size,
                                             targets_.metadata_reference);
    source.block = std::move(node.block);
    source.extension_blocks = std::move(node.walk.chain.blocks);
    source.attribute_blocks = std::move(node.attribute_blocks);
    source.old_content = std::move(node.old_content);
    return {};
  }
  if (node.kind == NodeKind::kFile) {
    FileSource& source = loaded.files[node.index];
    source.from = node.icb;
    source.lba = node.lba;
    source.block = std::move(node.block);
    source.extension_blocks = std::move(node.walk.chain.blocks);
    source.attribute_blocks = std::move(node.attribute_blocks);
    return {};
  }
  if (node.kind == NodeKind::kEntry) {
    EntrySource& source = loaded.entries[node.index];
    source.lba = node.lba;
    source.block = std::move(node.block);
    source.attribute_blocks = std::move(node.attribute_blocks);
    return apply_embedded(source.block, request.entries[node.index].attributes,
                          node.icb.logical_block_number, RebuiltArea::kNone);
  }
  const bool is_orphaned = node.kind == NodeKind::kOrphaned;
  const RemovedEntry& entry =
      is_orphaned ? request.orphaned[node.index] : request.removed[node.index];
  RemovedSource& source = is_orphaned ? loaded.orphaned[node.index] : loaded.removed[node.index];
  source = removed_source_of(node, entry.is_directory);
  return {};
}

// 除いたノードの、空きに戻す Metadata Partition のブロック
MetadataCommitter::RemovedSource MetadataCommitter::removed_source_of(const NodeRead& node,
                                                                      bool is_directory) const {
  RemovedSource source;
  source.blocks.push_back(
      PhysicalExtent{.start_lba = node.icb.logical_block_number, .block_count = 1});
  source.blocks.insert(source.blocks.end(), node.attribute_blocks.begin(),
                       node.attribute_blocks.end());
  for (const std::uint32_t extension : node.walk.chain.blocks) {
    source.blocks.push_back(PhysicalExtent{.start_lba = extension, .block_count = 1});
  }
  if (is_directory) {
    for (const std::span<const std::byte> descriptors :
         {entry_descriptors(node.block), std::span<const std::byte>{node.walk.chain.descriptors}}) {
      const std::vector<PhysicalExtent> content =
          content_extents(descriptors, node.walk.entry_size, targets_.metadata_reference);
      source.blocks.insert(source.blocks.end(), content.begin(), content.end());
    }
  }
  return source;
}

Result<Lba> MetadataCommitter::extension_lba(const LogicalBlockAddress& address,
                                             PartitionRef partition) const {
  if (partition == targets_.physical_reference) {
    return targets_.partition_start + address.logical_block_number;
  }
  return lba_of(address);
}

Result<std::vector<std::byte>> MetadataCommitter::read_extension(
    MetadataReads& reads, const LogicalBlockAddress& address, PartitionRef partition,
    std::span<const std::uint32_t> walked) const {
  if (address.partition_reference_number != partition || walked.size() >= kMaxChain) {
    return failure(ErrorCode::kUnsupportedFormat,
                   "the allocation extent descriptors are not in the expected partition");
  }
  const Result<Lba> location = extension_lba(address, partition);
  const Lba* lba = location.value_or_null();
  if (lba == nullptr) {
    return *location.error_if_failed();
  }
  Result<std::vector<std::byte>> read = read_verified(reads, *lba, address.logical_block_number);
  const std::vector<std::byte>* block = read.value_or_null();
  if (block != nullptr && le16_at(*block, 0) != AllocationExtentDescriptor::kTagId) {
    return failure(ErrorCode::kUnsupportedFormat, "the continuation is not an allocation extent");
  }
  return read;
}

Result<std::vector<std::byte>> MetadataCommitter::make_file_entry(DeviceSession& session,
                                                                  std::vector<std::byte> block,
                                                                  const FileRewrite& file,
                                                                  Placement& placement) {
  const EntryLayout layout = layout_of(block);
  const std::size_t offset = allocation_offset(block, layout);
  const std::size_t capacity = (block.size() - offset) / kLongAdSize;
  const std::vector<FileExtent> placed = on_disc_extents(file.extents, file.information_length);
  const std::span<const FileExtent> extents{placed};
  std::size_t in_entry = extents.size();
  if (in_entry > capacity) {
    if (capacity == 0) {
      return failure(ErrorCode::kNoSpace,
                     "the file entry has no room for an allocation descriptor");
    }
    in_entry = capacity - 1;
  }
  std::ranges::fill(std::span{block}.subspan(offset), std::byte{0});
  const std::uint32_t flags = le16_at(block, kIcbFlagsOffset) & ~std::uint32_t{kAllocationKindMask};
  put_le(block, kIcbFlagsOffset, flags | kLongAllocation, 2);
  std::uint64_t blocks_recorded = 0;
  for (const FileExtent& extent : file.extents) {
    if (extent.kind == ExtentKind::kRecorded) {
      blocks_recorded += blocks_of(extent.length);
    }
  }
  const std::span<std::byte> descriptors = std::span{block}.subspan(offset);
  for (std::size_t index = 0; index < in_entry; ++index) {
    put_long_ad(descriptors, index * kLongAdSize, length_and_kind(extents[index]),
                extents[index].location.logical_block_number,
                extents[index].location.partition_reference_number);
  }
  std::size_t used = in_entry * kLongAdSize;
  if (in_entry < extents.size()) {
    const Result<std::uint32_t> chained =
        write_extensions(session, placement, extents.subspan(in_entry));
    const std::uint32_t* first = chained.value_or_null();
    if (first == nullptr) {
      return *chained.error_if_failed();
    }
    put_long_ad(descriptors, used, kLogicalBlockSize | (kExtentContinuation << 30U), *first,
                targets_.metadata_reference);
    used += kLongAdSize;
  }
  put_times(block, file.times, utc_offset_minutes_);
  if (file.owner.has_value()) {
    put_owner(block, *file.owner);
  }
  if (file.link_count.has_value()) {
    put_link_count(block, *file.link_count);
  }
  finish_entry(block, layout, file.information_length, blocks_recorded, used, utc_offset_minutes_);
  return block;
}

Result<std::uint32_t> MetadataCommitter::write_extensions(DeviceSession& session,
                                                          Placement& placement,
                                                          std::span<const FileExtent> extents) {
  std::vector<std::pair<std::size_t, std::uint32_t>> aeds;
  for (std::size_t left = extents.size(); left > 0;
       left -= std::min(left, left <= kExtentsPerAed ? kExtentsPerAed : kExtentsPerAed - 1)) {
    const Result<Taken> taken = take(session, placement, 1);
    const Taken* aed = taken.value_or_null();
    if (aed == nullptr) {
      return *taken.error_if_failed();
    }
    aeds.emplace_back(aed->run, aed->first_block);
  }
  std::size_t next = 0;
  for (std::size_t index = 0; index < aeds.size(); ++index) {
    const auto [run_index, aed_block] = aeds[index];
    const std::span<std::byte> aed = slot(placement, run_index, aed_block, kLogicalBlockSize);
    const bool is_last = index + 1 == aeds.size();
    const std::size_t count = is_last ? extents.size() - next : kExtentsPerAed - 1;
    for (std::size_t entry = 0; entry < count; ++entry) {
      const FileExtent& extent = extents[next + entry];
      put_long_ad(aed, kAedHeaderSize + (entry * kLongAdSize), length_and_kind(extent),
                  extent.location.logical_block_number, extent.location.partition_reference_number);
    }
    std::size_t length = count * kLongAdSize;
    if (!is_last) {
      put_long_ad(aed, kAedHeaderSize + length, kLogicalBlockSize | (kExtentContinuation << 30U),
                  aeds[index + 1].second, targets_.metadata_reference);
      length += kLongAdSize;
    }
    next += count;
    put_le(aed, 0, AllocationExtentDescriptor::kTagId, 2);
    put_le(aed, 2, kAedDescriptorVersion, 2);
    put_le(aed, kTagLocationOffset, aed_block, 4);
    put_le(aed, kAedPreviousOffset, 0, 4);
    put_le(aed, kAedLengthOffset, length, 4);
    seal(aed, kAedHeaderSize + length);
  }
  return aeds.front().second;
}

bool MetadataCommitter::is_write_once() const noexcept { return tracks_.has_value(); }

Result<std::vector<DataRun>> MetadataCommitter::allocate_data(DeviceSession& session,
                                                              std::uint32_t ecc_blocks) {
  if (!tracks_.has_value()) {
    return allocate_data(ecc_blocks);
  }
  if (is_stopped_) {
    return failure(ErrorCode::kReadOnly, "recording was stopped for this mount");
  }
  TrackSpace& tracks = *tracks_;
  const Result<void> refreshed = refresh_before_data(session, tracks);
  const Error* unrefreshed = refreshed.error_if_failed();
  if (unrefreshed != nullptr) {
    return *unrefreshed;
  }
  if (std::uint64_t{ecc_blocks} * kLogicalBlocksPerEccBlock > tracks.free_blocks()) {
    return failure(ErrorCode::kNoSpace, "no space for file data");
  }
  std::vector<DataRun> runs;
  std::uint32_t remaining = ecc_blocks;
  while (remaining > 0) {
    const Result<TrackRun> allocated = allocate_data_run(session, tracks, remaining);
    const TrackRun* taken = allocated.value_or_null();
    if (taken == nullptr) {
      is_track_stale_ = true;
      free_blocks_ = tracks.free_blocks();
      return *allocated.error_if_failed();
    }
    runs.push_back(
        DataRun{.first_block = static_cast<std::uint32_t>(taken->lba - targets_.partition_start),
                .ecc_blocks = taken->ecc_blocks});
    remaining -= taken->ecc_blocks;
  }
  free_blocks_ = tracks.free_blocks();
  return runs;
}

Result<std::vector<DataRun>> MetadataCommitter::allocate_data(std::uint32_t ecc_blocks) {
  if (is_stopped_) {
    return failure(ErrorCode::kReadOnly, "recording was stopped for this mount");
  }
  if (tracks_.has_value()) {
    return failure(ErrorCode::kNotSupported,
                   "a write-once disc needs a device session to allocate");
  }
  const AllocationWindow data{.first_block = targets_.data_start_block,
                              .end_block = free_space_.physical.block_count(),
                              .direction = AllocationDirection::kForward};
  const AllocationWindow metadata_tail{.first_block = 0,
                                       .end_block = targets_.data_start_block,
                                       .direction = AllocationDirection::kBackward};
  const std::optional<std::uint32_t> contiguous =
      free_space_.physical.allocate(ecc_blocks, 0, data);
  if (contiguous.has_value()) {
    return std::vector<DataRun>{DataRun{.first_block = *contiguous, .ecc_blocks = ecc_blocks}};
  }
  std::vector<DataRun> runs;
  std::uint32_t taken = 0;
  for (const bool includes_avoided : {false, true}) {
    for (AllocationWindow window : {data, metadata_tail}) {
      window.includes_avoided = includes_avoided;
      taken += free_space_.physical.allocate_scattered(ecc_blocks - taken, window, runs);
    }
  }
  if (taken < ecc_blocks) {
    for (const DataRun& run : runs) {
      free_space_.physical.release(run.first_block, run.ecc_blocks * kLogicalBlocksPerEccBlock);
    }
    return failure(ErrorCode::kNoSpace, "no space for file data");
  }
  return runs;
}

Result<TrackRun> MetadataCommitter::allocate_data_run(DeviceSession& session, TrackSpace& tracks,
                                                      std::uint32_t ecc_blocks) {
  if (tracks.has_role(TrackRole::kData)) {
    const Result<void> confirmed = confirm_nwa(session, tracks, TrackRole::kData);
    const Error* unconfirmed = confirmed.error_if_failed();
    if (unconfirmed != nullptr) {
      return *unconfirmed;
    }
  }
  if (!tracks.has_role(TrackRole::kData)) {
    const Result<void> checked = confirm_data(session);
    const Error* unconfirmed = checked.error_if_failed();
    if (unconfirmed != nullptr) {
      return *unconfirmed;
    }
  }
  return tracks.allocate(session, TrackRole::kData, ecc_blocks);
}

Result<void> MetadataCommitter::refresh_stale_tracks(DeviceSession& session, TrackSpace& tracks) {
  if (!is_track_stale_) {
    return {};
  }
  Result<void> refreshed = session.synchronize_cache();
  if (refreshed.error_if_failed() == nullptr) {
    refreshed = tracks.refresh(session);
  }
  const Error* unrefreshed = refreshed.error_if_failed();
  if (unrefreshed != nullptr) {
    return *unrefreshed;
  }
  is_track_stale_ = false;
  return {};
}

Result<void> MetadataCommitter::refresh_before_data(DeviceSession& session, TrackSpace& tracks) {
  if (!is_track_stale_) {
    return {};
  }
  const Result<void> checked = confirm_data(session);
  const Error* unconfirmed = checked.error_if_failed();
  if (unconfirmed != nullptr) {
    return *unconfirmed;
  }
  if (has_lost_data_) {
    return {};
  }
  return refresh_stale_tracks(session, tracks);
}

Result<void> MetadataCommitter::confirm_data(DeviceSession& session) {
  const bool has_written = std::exchange(has_unconfirmed_data_, false);
  const Result<void> synchronized = session.synchronize_cache();
  const Error* unsynchronized = synchronized.error_if_failed();
  if (unsynchronized == nullptr) {
    return {};
  }
  if (!has_written) {
    return *unsynchronized;
  }
  has_lost_data_ = true;
  return {};
}

bool MetadataCommitter::synchronize_data(DeviceSession& session) {
  const Result<void> checked = confirm_data(session);
  const bool has_lost = std::exchange(has_lost_data_, false);
  return checked.error_if_failed() == nullptr && !has_lost;
}

Result<void> MetadataCommitter::rewrite_data(DeviceSession& session, const DataRun& run,
                                             std::span<const std::byte> image) {
  is_track_stale_ = tracks_.has_value();
  const Lba first_lba = free_space_.physical.lba_of(run.first_block).value_or(0);
  const std::optional<EccWriteFailure> failed = record_ecc_blocks(session, first_lba, image);
  if (failed.has_value()) {
    return failed->error;
  }
  return {};
}

void MetadataCommitter::abandon_data(DeviceSession& session) {
  static_cast<void>(session.synchronize_cache());
  has_unconfirmed_data_ = false;
  has_lost_data_ = false;
}

Result<void> MetadataCommitter::confirm_nwa(DeviceSession& session, TrackSpace& tracks,
                                            TrackRole role) {
  const Result<bool> confirmed = tracks.confirm(session, role);
  const bool* moved = confirmed.value_or_null();
  if (moved == nullptr) {
    return *confirmed.error_if_failed();
  }
  if (*moved && logger_.enabled(LogLevel::kWarn)) {
    logger_.log(LogLevel::kWarn, std::source_location::current(),
                "the drive moved the next writable address of a track; appending from the "
                "address it reported");
  }
  return {};
}

Result<void> MetadataCommitter::write_data(DeviceSession& session, std::span<const DataRun> runs,
                                           std::span<const std::byte> image) {
  if (is_stopped_) {
    return failure(ErrorCode::kReadOnly, "recording was stopped for this mount");
  }
  std::size_t offset = 0;
  for (const DataRun& run : runs) {
    const std::size_t bytes = std::size_t{run.ecc_blocks} * kEccBlockSize;
    session.recovered().forget(targets_.partition_start + run.first_block,
                               std::uint64_t{run.ecc_blocks} * kLogicalBlocksPerEccBlock);
    const Result<void> recorded = has_lost_data_
                                      ? Result<void>{}
                                      : record_data_run(session, run, image.subspan(offset, bytes));
    const Error* refused = recorded.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
    offset += bytes;
  }
  return {};
}

Result<void> MetadataCommitter::write_data_chunk(DeviceSession& session, Lba lba,
                                                 std::span<const std::byte> chunk) const {
  if (data_write_mode_ == DataWriteMode::kStreaming) {
    return session.write12_streaming(lba, chunk);
  }
  if (data_write_mode_ == DataWriteMode::kVnr) {
    return session.write12_vnr(lba, chunk);
  }
  return session.write12(lba, chunk);
}

Result<void> MetadataCommitter::record_data_run(DeviceSession& session, const DataRun& run,
                                                std::span<const std::byte> image) {
  const Lba first_lba = free_space_.physical.lba_of(run.first_block).value_or(0);
  const std::size_t transfer_ecc_blocks =
      std::max<std::size_t>(1, session.max_transfer_blocks() / kLogicalBlocksPerEccBlock);
  has_unconfirmed_data_ = true;
  Result<void> written;
  for (std::size_t ecc = 0; written.error_if_failed() == nullptr && ecc < run.ecc_blocks;
       ecc += transfer_ecc_blocks) {
    const std::size_t count = std::min<std::size_t>(transfer_ecc_blocks, run.ecc_blocks - ecc);
    const Lba lba = first_lba + (ecc * kLogicalBlocksPerEccBlock);
    const std::span<const std::byte> chunk =
        image.subspan(ecc * kEccBlockSize, count * kEccBlockSize);
    written = write_data_chunk(session, lba, chunk);
  }
  if (written.error_if_failed() == nullptr) {
    return {};
  }
  is_track_stale_ = tracks_.has_value();
  static_cast<void>(confirm_data(session));
  if (has_lost_data_) {
    return {};
  }
  for (std::size_t ecc = 0; ecc < run.ecc_blocks; ++ecc) {
    const Result<void> recorded =
        record_ecc_block(session, first_lba + (ecc * kLogicalBlocksPerEccBlock),
                         image.subspan(ecc * kEccBlockSize, kEccBlockSize));
    const Error* refused = recorded.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
  }
  return {};
}

void MetadataCommitter::avoid_data(std::span<const DataRun> runs) noexcept {
  if (tracks_.has_value()) {
    return;
  }
  for (const DataRun& run : runs) {
    free_space_.physical.avoid(run.first_block, run.ecc_blocks * kLogicalBlocksPerEccBlock);
  }
}

bool MetadataCommitter::is_avoided(const DataRun& run) const noexcept {
  return free_space_.physical.is_avoided(run.first_block,
                                         run.ecc_blocks * kLogicalBlocksPerEccBlock);
}

bool MetadataCommitter::has_stopped() const noexcept { return is_stopped_; }

bool MetadataCommitter::failed_to_load() const noexcept { return failed_to_load_; }

void MetadataCommitter::discard_data(std::span<const DataRun> runs) {
  if (is_stopped_) {
    return;
  }
  if (tracks_.has_value()) {
    if (!runs.empty()) {
      is_track_stale_ = true;
    }
    return;
  }
  for (const DataRun& run : runs) {
    free_space_.physical.release(run.first_block, run.ecc_blocks * kLogicalBlocksPerEccBlock);
  }
}

Result<MetadataCommitter::Allocated> MetadataCommitter::allocate_ecc_blocks(
    DeviceSession& session, Placement& placement, std::uint32_t ecc_blocks) {
  if (tracks_.has_value()) {
    return allocate_in_track(session, *tracks_, ecc_blocks, AreaUse::kMetadataFile);
  }
  const std::optional<Allocated> preferred = allocate_preferred(placement, ecc_blocks);
  if (preferred.has_value()) {
    return *preferred;
  }
  AllocationStep step = allocate_step(ecc_blocks, false);
  if (!step.allocated.has_value() && step.added.empty()) {
    step = allocate_step(ecc_blocks, true);
  }
  if (step.allocated.has_value()) {
    return *step.allocated;
  }
  if (step.added.empty()) {
    return failure(ErrorCode::kNoSpace, "no space to extend the metadata file");
  }
  grow_metadata(placement, step.added);
  return allocate_ecc_blocks(session, placement, ecc_blocks);
}

// `added` を Metadata File に足したものとして割り当てを続ける。ディスクには置き終えた後に記録する。
void MetadataCommitter::grow_metadata(Placement& placement, std::span<const BlockRange> added) {
  if (!placement.unextended.has_value()) {
    placement.unextended.emplace(free_space_.metadata);
  }
  for (const BlockRange& range : added) {
    free_space_.metadata.append_span(
        FreeSpaceSpan{.first_block = free_space_.metadata.block_count(),
                      .block_count = range.block_count,
                      .first_lba = targets_.partition_start + range.first_block});
  }
  placement.added.insert(placement.added.end(), added.begin(), added.end());
}

// 置いたものを使わないので、足した範囲も空きに戻す。
void MetadataCommitter::withdraw(Placement& placement) {
  std::optional<FreeSpaceMap> unextended = std::exchange(placement.unextended, std::nullopt);
  if (unextended.has_value()) {
    free_space_.metadata = std::move(*unextended);
  }
  for (const BlockRange& range : placement.added) {
    free_space_.physical.release(range.first_block, range.block_count);
  }
  placement.added.clear();
  discard(placement);
}

MetadataCommitter::AllocationStep MetadataCommitter::allocate_step(std::uint32_t ecc_blocks,
                                                                   bool includes_avoided) {
  AllocationStep step{.allocated = allocate_whole(ecc_blocks, includes_avoided), .added = {}};
  if (step.allocated.has_value()) {
    return step;
  }
  step.added = allocate_extension(kExtensionEccBlocks, includes_avoided);
  if (!step.added.empty()) {
    return step;
  }
  step.allocated = allocate_up_to(ecc_blocks, includes_avoided);
  if (!step.allocated.has_value()) {
    step.added = gather_extension(includes_avoided);
  }
  return step;
}

std::optional<MetadataCommitter::Allocated> MetadataCommitter::allocate_whole(
    std::uint32_t ecc_blocks, bool includes_avoided) {
  return allocate_in(AllocationWindow{.first_block = 0,
                                      .end_block = 0xFFFFFFFF,
                                      .direction = AllocationDirection::kForward,
                                      .includes_avoided = includes_avoided},
                     ecc_blocks);
}

std::optional<MetadataCommitter::Allocated> MetadataCommitter::allocate_preferred(
    const Placement& placement, std::uint32_t ecc_blocks) {
  for (const BlockRange& range : placement.preferred) {
    const std::optional<Allocated> found =
        allocate_in(AllocationWindow{.first_block = range.first_block,
                                     .end_block = range.first_block + range.block_count,
                                     .direction = AllocationDirection::kForward},
                    ecc_blocks);
    if (found.has_value()) {
      return found;
    }
  }
  return std::nullopt;
}

std::optional<MetadataCommitter::Allocated> MetadataCommitter::allocate_in(
    const AllocationWindow& window, std::uint32_t ecc_blocks) {
  const std::optional<std::uint32_t> first = free_space_.metadata.allocate(ecc_blocks, 1, window);
  if (!first.has_value()) {
    return std::nullopt;
  }
  return Allocated{.first_block = *first,
                   .first_lba = free_space_.metadata.lba_of(*first).value_or(0),
                   .ecc_blocks = ecc_blocks};
}

std::optional<MetadataCommitter::Allocated> MetadataCommitter::allocate_up_to(
    std::uint32_t ecc_blocks, bool includes_avoided) {
  for (std::uint32_t wanted = ecc_blocks; wanted > 0; --wanted) {
    const std::optional<Allocated> found = allocate_whole(wanted, includes_avoided);
    if (found.has_value()) {
      return found;
    }
  }
  return std::nullopt;
}

Result<MetadataCommitter::Allocated> MetadataCommitter::allocate_in_track(DeviceSession& session,
                                                                          TrackSpace& tracks,
                                                                          std::uint32_t ecc_blocks,
                                                                          AreaUse use) {
  const Result<void> confirmed = confirm_nwa(session, tracks, TrackRole::kMetadata);
  const Error* unconfirmed = confirmed.error_if_failed();
  if (unconfirmed != nullptr) {
    return *unconfirmed;
  }
  const Result<TrackRun> allocated = tracks.allocate(session, TrackRole::kMetadata, ecc_blocks);
  const TrackRun* run = allocated.value_or_null();
  if (run == nullptr) {
    return *allocated.error_if_failed();
  }
  if (use == AreaUse::kDescriptor) {
    return Allocated{.first_block = static_cast<std::uint32_t>(run->lba - targets_.partition_start),
                     .first_lba = run->lba,
                     .ecc_blocks = run->ecc_blocks};
  }
  std::uint32_t first_block = free_space_.metadata.block_count();
  if (!pending_.empty()) {
    first_block = pending_.back().first_block + pending_.back().block_count;
  }
  const std::uint32_t blocks = run->ecc_blocks * kLogicalBlocksPerEccBlock;
  pending_.push_back(
      FreeSpaceSpan{.first_block = first_block, .block_count = blocks, .first_lba = run->lba});
  return Allocated{
      .first_block = first_block, .first_lba = run->lba, .ecc_blocks = run->ecc_blocks};
}

Result<MetadataCommitter::Taken> MetadataCommitter::take(DeviceSession& session,
                                                         Placement& placement,
                                                         std::uint32_t blocks) {
  const std::optional<Taken> shared = take_shared(session, placement, blocks);
  if (shared.has_value()) {
    return *shared;
  }
  if (placement.run_end - placement.cursor >= blocks) {
    const std::uint32_t taken = placement.cursor;
    placement.cursor += blocks;
    return Taken{.first_block = taken, .blocks = blocks, .run = placement.current_run};
  }
  const std::uint32_t ecc_blocks =
      (blocks + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock;
  const Result<Allocated> allocated = allocate_ecc_blocks(session, placement, ecc_blocks);
  const Allocated* run = allocated.value_or_null();
  if (run == nullptr) {
    return *allocated.error_if_failed();
  }
  // 今の run の残りは使わず、新しい run から取る。
  placement.unused.push_back(PhysicalExtent{.start_lba = placement.cursor,
                                            .block_count = placement.run_end - placement.cursor});
  const std::uint32_t run_blocks = run->ecc_blocks * kLogicalBlocksPerEccBlock;
  const std::uint32_t granted = std::min(blocks, run_blocks);
  placement.runs.push_back(
      Run{.first_block = run->first_block,
          .first_lba = run->first_lba,
          .data = std::vector<std::byte>(std::size_t{run_blocks} * kLogicalBlockSize)});
  placement.current_run = placement.runs.size() - 1;
  placement.cursor = run->first_block + granted;
  placement.run_end = run->first_block + run_blocks;
  return Taken{.first_block = run->first_block, .blocks = granted, .run = placement.current_run};
}

bool MetadataCommitter::fills_gaps() const {
  return observer_ != nullptr && observer_->is_recording_overwrites() &&
         free_space_.metadata.has_many_gaps();
}

std::uint64_t MetadataCommitter::filled_ecc_blocks() const noexcept { return filled_ecc_blocks_; }

bool MetadataCommitter::rewrites_whole_lists() const noexcept {
  return !is_write_once() && free_space_.physical.free_ecc_blocks() < kPartialSpaceEccBlocks;
}

PlacementSpace MetadataCommitter::placement_space(bool fills_gaps,
                                                  std::uint64_t spare_ecc_blocks) const {
  PlacementSpace space;
  space.extendable_ecc_blocks = extendable_ecc_blocks(spare_ecc_blocks);
  const std::vector<PartialEccBlock> blocks = free_space_.metadata.ecc_blocks();
  add_whole_ranges(space, blocks);
  if (!fills_gaps) {
    return space;
  }
  for (const PartialEccBlock& block : blocks) {
    if (block.free_mask != 0 && block.free_mask != kAllBlocksFree && !holds_file_set(block)) {
      space.rewritable.emplace(ecc_block_of(block.first_block).value_or(0), block);
    }
  }
  for (const PartialEccBlock& block : free_space_.metadata.half_free_ecc_blocks()) {
    if (!holds_file_set(block) && !unreadable_gaps_.contains(block.first_block)) {
      space.add_gap(ecc_block_of(block.first_block).value_or(0), block);
    }
  }
  return space;
}

void MetadataCommitter::add_whole_ranges(PlacementSpace& space,
                                         std::span<const PartialEccBlock> blocks) const {
  std::optional<std::uint64_t> next_ecc;
  std::uint32_t next_block = 0;
  for (const PartialEccBlock& block : blocks) {
    if (block.free_mask != kAllBlocksFree ||
        free_space_.metadata.is_avoided(block.first_block, kLogicalBlocksPerEccBlock)) {
      continue;
    }
    const std::uint64_t ecc = ecc_block_of(block.first_block).value_or(0);
    if (next_ecc != ecc || next_block != block.first_block) {
      space.whole_ranges.push_back(0);
      space.whole_starts.push_back(block.first_block);
    }
    ++space.whole_ranges.back();
    next_ecc = ecc + 1;
    next_block = block.first_block + kLogicalBlocksPerEccBlock;
  }
}

bool MetadataCommitter::holds_file_set(const PartialEccBlock& block) const noexcept {
  return targets_.file_set_block.has_value() &&
         *targets_.file_set_block - block.first_block < kLogicalBlocksPerEccBlock;
}

void MetadataCommitter::prepare_placer(DeviceSession& session, Placement& placement,
                                       const Loaded& loaded, const CommitRequest& request) {
  std::set<std::uint64_t> rewritten;
  add_owners(placement, loaded, request);
  for (const Source& source : loaded.directories) {
    if (!source.created.has_value()) {
      rewritten.insert(source.lba / kLogicalBlocksPerEccBlock);
    }
  }
  for (const FileSource& file : loaded.files) {
    if (!file.created.has_value()) {
      rewritten.insert(file.lba / kLogicalBlocksPerEccBlock);
    }
  }
  for (const EntrySource& entry : loaded.entries) {
    rewritten.insert(entry.lba / kLogicalBlocksPerEccBlock);
  }
  const std::uint32_t run_ecc_blocks =
      std::max<std::uint32_t>(1, session.max_transfer_blocks() / kLogicalBlocksPerEccBlock);
  placement.order = write_order(rewritten, placement.first, run_ecc_blocks);
  const auto space = std::make_shared<const PlacementSpace>(
      placement_space(request.fills_gaps, request.spare_ecc_blocks));
  placement.placer = BlockPlacer(placement.order, space, run_ecc_blocks,
                                 request.fills_gaps ? request.max_gap_writes : 0);
  prefer_ranges(placement, request, *space);
}

void MetadataCommitter::prefer_ranges(Placement& placement, const CommitRequest& request,
                                      const PlacementSpace& space) {
  if (tracks_.has_value()) {
    return;
  }
  const std::uint64_t needed =
      (request.fresh_blocks + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock;
  const FreshRanges ranges(space.whole_ranges, space.extendable_ecc_blocks);
  const FreshSource source = ranges.source_for(needed);
  if (source == FreshSource::kFront) {
    return;
  }
  std::vector<BlockRange> added;
  if (source == FreshSource::kExtension) {
    // `extendable_ecc_blocks` は 16 の倍数なので、切り上げてもそれを超えない。
    added =
        allocate_extension(static_cast<std::uint32_t>((needed + kExtensionEccBlocks - 1) /
                                                      kExtensionEccBlocks * kExtensionEccBlocks),
                           false);
  }
  for (const BlockRange& range : added) {
    placement.preferred.push_back(BlockRange{.first_block = free_space_.metadata.block_count(),
                                             .block_count = range.block_count});
    grow_metadata(placement, std::span{&range, 1});
  }
  for (const std::size_t position : ranges.longest_first()) {
    placement.preferred.push_back(BlockRange{
        .first_block = space.whole_starts[position],
        .block_count =
            static_cast<std::uint32_t>(space.whole_ranges[position] * kLogicalBlocksPerEccBlock)});
  }
}

std::uint64_t MetadataCommitter::extendable_ecc_blocks(std::uint64_t spare_ecc_blocks) const {
  const FreeSpaceMap& metadata = free_space_.metadata;
  if (tracks_.has_value() || spare_ecc_blocks < kExtensionEccBlocks ||
      metadata.free_blocks() * 2 > metadata.block_count()) {
    return 0;
  }
  FreeSpaceMap physical = free_space_.physical;
  for (std::uint32_t wanted = kMaxPreferredEccBlocks; wanted >= kExtensionEccBlocks; wanted /= 2) {
    if (wanted <= spare_ecc_blocks && allocate_adjacent(physical, wanted, false).has_value()) {
      return wanted;
    }
  }
  return 0;
}

// 作るもののそれぞれについて、それを指す File Entry がある、書き換える ECC ブロックを求める。
// 先に書く ECC ブロックも求める。
void MetadataCommitter::add_owners(Placement& placement, const Loaded& loaded,
                                   const CommitRequest& request) {
  placement.created_owners.resize(request.created.size());
  const std::vector<std::optional<std::size_t>> created_directories =
      created_directories_of(request);
  for (std::size_t index = 0; index < loaded.directories.size(); ++index) {
    const Source& source = loaded.directories[index];
    if (!source.created.has_value()) {
      for (const std::size_t created : created_in(request.directories[index])) {
        add_created_owners(placement, request, created_directories, created,
                           source.lba / kLogicalBlocksPerEccBlock);
      }
    }
  }
  // 移動先が作るディレクトリなら、それを木に入れる File Entry を先に書く。
  for (const Source& source : loaded.directories) {
    if (source.switches_first) {
      const std::vector<std::uint64_t> owners = owners_of(placement, source.created, source.lba);
      placement.first.insert(owners.begin(), owners.end());
    }
  }
  // 作るディレクトリへ移したディレクトリは、内容の親を指す所でも、作るディレクトリを指す。
  for (std::size_t index = 0; index < loaded.directories.size(); ++index) {
    const Source& source = loaded.directories[index];
    const std::optional<std::size_t>& parent = request.directories[index].parent_created;
    if (!source.created.has_value() && parent.has_value()) {
      add_created_owners(placement, request, created_directories, *parent,
                         source.lba / kLogicalBlocksPerEccBlock);
    }
  }
}

// 作るもの`created`と、それがディレクトリなら中に作るものを指すのは、`owner`にある File Entry
// である
void MetadataCommitter::add_created_owners(
    Placement& placement, const CommitRequest& request,
    std::span<const std::optional<std::size_t>> created_directories, std::size_t created,
    std::uint64_t owner) {
  std::vector<std::size_t> pending{created};
  while (!pending.empty()) {
    const std::size_t current = pending.back();
    pending.pop_back();
    placement.created_owners[current].push_back(owner);
    const std::optional<std::size_t> directory = created_directories[current];
    if (directory.has_value()) {
      const std::vector<std::size_t> inside = created_in(request.directories[*directory]);
      pending.insert(pending.end(), inside.begin(), inside.end());
    }
  }
}

std::optional<MetadataCommitter::Taken> MetadataCommitter::take_shared(DeviceSession& session,
                                                                       Placement& placement,
                                                                       std::uint32_t blocks) {
  for (;;) {
    const std::optional<PlacedSpot> spot = placement.placer.take(blocks, placement.owners);
    if (!spot.has_value()) {
      return std::nullopt;
    }
    const std::optional<std::size_t> index = open_shared(session, placement, *spot);
    if (!index.has_value()) {
      continue;
    }
    Run& run = placement.runs[*index];
    run.taken_mask |= static_cast<std::uint32_t>(((std::uint64_t{1} << blocks) - 1)
                                                 << (spot->first_block - run.first_block));
    free_space_.metadata.mark_used(spot->first_block, blocks);
    std::ranges::fill(
        slot(placement, *index, spot->first_block, std::size_t{blocks} * kLogicalBlockSize),
        std::byte{0});
    return Taken{.first_block = spot->first_block, .blocks = blocks, .run = *index};
  }
}

// 使っている ECC ブロックの run。書き換える File Entry がある ECC ブロックは、置き終えてから読む
std::optional<std::size_t> MetadataCommitter::open_shared(DeviceSession& session,
                                                          Placement& placement,
                                                          const PlacedSpot& spot) {
  const auto found = placement.shared.find(spot.ecc);
  if (found != placement.shared.end()) {
    return found->second;
  }
  const Lba lba = spot.ecc * kLogicalBlocksPerEccBlock;
  std::vector<std::byte> image(kEccBlockSize);
  if (!placement.placer.is_rewritten(spot.ecc)) {
    const Result<void> read = read_patched(session, lba, {}, image);
    if (read.error_if_failed() != nullptr) {
      unreadable_gaps_.insert(spot.ecc_first_block);
      placement.placer.reject(spot.ecc);
      logger_.log(LogLevel::kWarn, std::source_location::current(),
                  "the metadata in the ECC block at LBA " + std::to_string(lba) +
                      " could not be read; new metadata is not written into it");
      return std::nullopt;
    }
  }
  placement.runs.push_back(Run{.first_block = spot.ecc_first_block,
                               .first_lba = lba,
                               .data = std::move(image),
                               .is_shared = true,
                               .taken_mask = 0});
  placement.shared.emplace(spot.ecc, placement.runs.size() - 1);
  return placement.runs.size() - 1;
}

Result<MetadataCommitter::ContentPlacement> MetadataCommitter::place_content(
    DeviceSession& session, Placement& placement, std::uint32_t content_bytes) {
  ContentPlacement content;
  for (std::uint32_t placed = 0; placed < content_bytes;) {
    const std::uint32_t blocks = std::min(blocks_of(content_bytes - placed), kExtensionBlocks);
    const Result<Taken> taken = take(session, placement, blocks);
    const Taken* piece = taken.value_or_null();
    if (piece == nullptr) {
      return *taken.error_if_failed();
    }
    const std::uint32_t length =
        std::min(content_bytes - placed, piece->blocks * kLogicalBlockSize);
    content.extents.push_back(content_extent(placed, length, piece->first_block));
    content.runs.push_back(piece->run);
    placed += length;
  }
  return content;
}

FileExtent MetadataCommitter::content_extent(std::uint32_t file_offset, std::uint32_t length,
                                             std::uint32_t block) const noexcept {
  return FileExtent{
      .file_offset = file_offset,
      .length = length,
      .location = LogicalBlockAddress{.logical_block_number = block,
                                      .partition_reference_number = targets_.metadata_reference},
      .kind = ExtentKind::kRecorded};
}

Result<void> MetadataCommitter::place(DeviceSession& session, Placement& placement,
                                      std::span<const Source> sources) {
  for (const Source& source : sources) {
    placement.owners = owners_of(placement, source.created, source.lba);
    ContentPlacement content;
    if (is_embeddable(source.block, source.content_bytes)) {
      placement.contents.push_back(std::move(content));
      continue;
    }
    if (!is_embeddable(source.block, kLongAdSize)) {
      return failure(ErrorCode::kNoSpace, "a directory file entry has no room for its extent");
    }
    Result<ContentPlacement> placed = source.partial.has_value()
                                          ? place_partial(session, placement, *source.partial)
                                          : place_content(session, placement, source.content_bytes);
    ContentPlacement* pieces = placed.value_or_null();
    if (pieces == nullptr) {
      return *placed.error_if_failed();
    }
    content = std::move(*pieces);
    const std::size_t capacity =
        (source.block.size() - allocation_offset(source.block, layout_of(source.block))) /
        kLongAdSize;
    content.in_entry = content.extents.size();
    if (content.extents.size() > capacity) {
      content.in_entry = capacity - 1;
      const Result<std::uint32_t> chained = write_extensions(
          session, placement, std::span{content.extents}.subspan(content.in_entry));
      const std::uint32_t* first = chained.value_or_null();
      if (first == nullptr) {
        return *chained.error_if_failed();
      }
      content.first_aed = *first;
    }
    placement.contents.push_back(std::move(content));
  }
  return {};
}

std::span<std::byte> MetadataCommitter::slot(Placement& placement, std::size_t run_index,
                                             std::uint32_t block, std::size_t bytes) noexcept {
  Run& run = placement.runs[run_index];
  return std::span{run.data}.subspan(std::size_t{block - run.first_block} * kLogicalBlockSize,
                                     bytes);
}

void MetadataCommitter::fill(Placement& placement, std::span<const Source> sources) const {
  for (std::size_t index = 0; index < sources.size(); ++index) {
    const Source& source = sources[index];
    const ContentPlacement& content = placement.contents[index];
    if (source.partial.has_value()) {
      fill_partial(placement, *source.partial, content);
    } else if (!content.extents.empty()) {
      std::vector<std::byte> bytes(source.content_bytes);
      write_identifiers(source, source.from.logical_block_number, content, bytes);
      for (std::size_t piece = 0; piece < content.extents.size(); ++piece) {
        const FileExtent& extent = content.extents[piece];
        const std::span<std::byte> target =
            slot(placement, content.runs[piece], extent.location.logical_block_number,
                 static_cast<std::size_t>(extent.length));
        std::ranges::copy(std::span{bytes}.subspan(static_cast<std::size_t>(extent.file_offset),
                                                   static_cast<std::size_t>(extent.length)),
                          target.begin());
      }
    }
    std::vector<std::byte> entry = make_entry(source, source.from.logical_block_number, content);
    if (source.created.has_value()) {
      placement.created_entries[*source.created] = std::move(entry);
      placement.entries.emplace_back();
      continue;
    }
    placement.entries.push_back(std::move(entry));
  }
}

std::vector<std::byte> MetadataCommitter::make_entry(const Source& source,
                                                     std::uint32_t entry_block,
                                                     const ContentPlacement& content) const {
  std::vector<std::byte> block = source.block;
  put_le(block, kTagLocationOffset, entry_block, 4);
  if (source.owner.has_value()) {
    put_owner(block, *source.owner);
  }
  if (source.times.has_value()) {
    put_times(block, *source.times, utc_offset_minutes_);
  }
  if (source.link_count.has_value()) {
    put_link_count(block, *source.link_count);
  }
  const EntryLayout layout = layout_of(block);
  const std::size_t offset = allocation_offset(block, layout);
  std::ranges::fill(std::span{block}.subspan(offset), std::byte{0});
  const std::uint32_t flags = le16_at(block, kIcbFlagsOffset) & ~std::uint32_t{kAllocationKindMask};
  if (content.extents.empty()) {
    put_le(block, kIcbFlagsOffset, flags | kEmbeddedAllocation, 2);
    write_identifiers(source, entry_block, content, std::span{block}.subspan(offset));
    finish_entry(block, layout, source.content_bytes, 0, source.content_bytes, utc_offset_minutes_);
    return block;
  }
  put_le(block, kIcbFlagsOffset, flags | kLongAllocation, 2);
  const std::span<std::byte> descriptors = std::span{block}.subspan(offset);
  std::uint64_t blocks_recorded = 0;
  for (std::size_t index = 0; index < content.extents.size(); ++index) {
    const FileExtent& extent = content.extents[index];
    blocks_recorded += blocks_of(extent.length);
    if (index < content.in_entry) {
      put_long_ad(descriptors, index * kLongAdSize, length_and_kind(extent),
                  extent.location.logical_block_number, extent.location.partition_reference_number);
    }
  }
  std::size_t used = content.in_entry * kLongAdSize;
  if (content.first_aed.has_value()) {
    put_long_ad(descriptors, used, kLogicalBlockSize | (kExtentContinuation << 30U),
                *content.first_aed, targets_.metadata_reference);
    used += kLongAdSize;
  }
  finish_entry(block, layout, source.content_bytes, blocks_recorded, used, utc_offset_minutes_);
  return block;
}

void MetadataCommitter::write_identifiers(const Source& source, std::uint32_t entry_block,
                                          const ContentPlacement& content,
                                          std::span<std::byte> out) {
  std::size_t offset = 0;
  for (const std::vector<std::byte>& identifier : source.identifiers) {
    const std::span<std::byte> fid = out.subspan(offset, identifier.size());
    std::ranges::copy(identifier, fid.begin());
    const std::uint32_t tag_location =
        content.extents.empty() ? entry_block : block_of(content, offset);
    put_le(fid, kTagLocationOffset, tag_location, 4);
    reseal(fid);
    offset += identifier.size();
  }
}

std::uint32_t MetadataCommitter::block_of(const ContentPlacement& content,
                                          std::size_t offset) noexcept {
  std::size_t piece = 0;
  while (piece + 1 < content.extents.size() &&
         offset >= content.extents[piece].file_offset + content.extents[piece].length) {
    ++piece;
  }
  const FileExtent& extent = content.extents[piece];
  return extent.location.logical_block_number +
         static_cast<std::uint32_t>((offset - extent.file_offset) / kLogicalBlockSize);
}

void MetadataCommitter::avoid_fresh(const Placement& placement) noexcept {
  for (const Run& run : placement.runs) {
    if (!run.is_shared) {
      free_space_.metadata.avoid(run.first_block,
                                 static_cast<std::uint32_t>(run.data.size() / kLogicalBlockSize));
    }
  }
}

void MetadataCommitter::discard(const Placement& placement) {
  if (tracks_.has_value()) {
    return;
  }
  for (const Run& run : placement.runs) {
    if (run.is_shared) {
      for (const std::uint32_t block : taken_blocks(run)) {
        free_space_.metadata.release(block, 1);
      }
      continue;
    }
    free_space_.metadata.release(run.first_block,
                                 static_cast<std::uint32_t>(run.data.size() / kLogicalBlockSize));
  }
}

std::vector<std::uint32_t> MetadataCommitter::taken_blocks(const Run& run) {
  std::vector<std::uint32_t> blocks;
  for (std::uint32_t left = run.taken_mask; left != 0; left &= left - 1) {
    blocks.push_back(run.first_block + static_cast<std::uint32_t>(std::countr_zero(left)));
  }
  return blocks;
}

Result<void> MetadataCommitter::write_runs(DeviceSession& session, const Placement& placement) {
  for (const FreshExtent& extent : fresh_extents(placement)) {
    const std::optional<EccWriteFailure> failed =
        record_ecc_blocks(session, extent.lba, extent.bytes);
    if (failed.has_value()) {
      discard(placement);
      return failed->error;
    }
  }
  return {};
}

// 全体が空いた ECC ブロックに置いたもの。LBA が続くものを 1 つにまとめる。
std::vector<MetadataCommitter::FreshExtent> MetadataCommitter::fresh_extents(
    const Placement& placement) {
  std::vector<FreshExtent> extents;
  for (const Run& run : placement.runs) {
    if (run.is_shared) {
      continue;
    }
    if (extents.empty() ||
        extents.back().lba + (extents.back().bytes.size() / kLogicalBlockSize) != run.first_lba) {
      extents.push_back(FreshExtent{.lba = run.first_lba, .bytes = {}});
    }
    std::vector<std::byte>& bytes = extents.back().bytes;
    bytes.insert(bytes.end(), run.data.begin(), run.data.end());
  }
  return extents;
}

// 全体が空いた ECC ブロックを続けて書き、記録できたことを最後に 1 回だけ確かめる。
Result<void> MetadataCommitter::write_fresh(DeviceSession& session, const Placement& placement) {
  const std::vector<FreshExtent> extents = fresh_extents(placement);
  if (extents.empty()) {
    return {};
  }
  Result<void> written;
  for (const FreshExtent& extent : extents) {
    if (written.error_if_failed() == nullptr) {
      written = stream_extent(session, extent);
    }
  }
  const Result<void> confirmed = session.synchronize_cache();
  if (written.error_if_failed() == nullptr && confirmed.error_if_failed() == nullptr) {
    return {};
  }
  // どの WRITE(12) の分が記録されていないか分からないので、すべて書き直す。
  for (const FreshExtent& extent : extents) {
    for (std::size_t offset = 0; offset < extent.bytes.size(); offset += kEccBlockSize) {
      const Result<void> recorded =
          record_ecc_block(session, extent.lba + (offset / kLogicalBlockSize),
                           std::span{extent.bytes}.subspan(offset, kEccBlockSize));
      const Error* refused = recorded.error_if_failed();
      if (refused != nullptr) {
        return *refused;
      }
    }
  }
  return {};
}

Result<void> MetadataCommitter::stream_extent(DeviceSession& session, const FreshExtent& extent) {
  const std::size_t transfer =
      std::max<std::size_t>(1, session.max_transfer_blocks() / kLogicalBlocksPerEccBlock) *
      kEccBlockSize;
  for (std::size_t offset = 0; offset < extent.bytes.size(); offset += transfer) {
    Result<void> written = session.write12(
        extent.lba + (offset / kLogicalBlockSize),
        std::span{extent.bytes}.subspan(offset, std::min(transfer, extent.bytes.size() - offset)));
    if (written.error_if_failed() != nullptr) {
      return written;
    }
  }
  return {};
}

Result<std::vector<LogicalBlockAddress>> MetadataCommitter::place_created(
    DeviceSession& session, Placement& placement, const CommitRequest& request) {
  std::vector<LogicalBlockAddress> locations;
  locations.reserve(request.created.size());
  for (std::size_t index = 0; index < request.created.size(); ++index) {
    placement.owners = placement.created_owners[index];
    const Result<Taken> taken = take(session, placement, 1);
    const Taken* entry = taken.value_or_null();
    if (entry == nullptr) {
      return *taken.error_if_failed();
    }
    locations.push_back(
        LogicalBlockAddress{.logical_block_number = entry->first_block,
                            .partition_reference_number = targets_.metadata_reference});
    placement.created_runs.push_back(entry->run);
  }
  return locations;
}

Result<void> MetadataCommitter::prepare_templates(const CommitRequest& request,
                                                  std::span<const LogicalBlockAddress> locations,
                                                  Placement& placement) const {
  for (std::size_t index = 0; index < request.created.size(); ++index) {
    Result<std::vector<std::byte>> made = template_entry(
        request.created[index], locations[index].logical_block_number, utc_offset_minutes_);
    std::vector<std::byte>* entry = made.value_or_null();
    if (entry == nullptr) {
      return *made.error_if_failed();
    }
    const Result<void> replaced =
        apply_embedded(*entry, request.created[index].attributes,
                       locations[index].logical_block_number, RebuiltArea::kNone);
    const Error* unreplaced = replaced.error_if_failed();
    if (unreplaced != nullptr) {
      return *unreplaced;
    }
    placement.created_entries.push_back(std::move(*entry));
  }
  return {};
}

Result<void> MetadataCommitter::prepare_files(const CommitRequest& request,
                                              std::span<const LogicalBlockAddress> locations,
                                              const Placement& placement, Loaded& loaded) {
  for (std::size_t index = 0; index < loaded.files.size(); ++index) {
    FileSource& file = loaded.files[index];
    if (file.created.has_value()) {
      file.from = locations[*file.created];
      file.block = placement.created_entries[*file.created];
    }
    const Result<void> replaced = apply_embedded(file.block, request.files[index].attributes,
                                                 file.from.logical_block_number, RebuiltArea::kAll);
    const Error* unreplaced = replaced.error_if_failed();
    if (unreplaced != nullptr) {
      return *unreplaced;
    }
  }
  return {};
}

Result<void> MetadataCommitter::prepare_created(const CommitRequest& request,
                                                std::span<const LogicalBlockAddress> locations,
                                                Placement& placement, Loaded& loaded) const {
  for (std::size_t index = 0; index < loaded.directories.size(); ++index) {
    Source& source = loaded.directories[index];
    const DirectoryRewrite& directory = request.directories[index];
    if (source.created.has_value()) {
      source.from = locations[*source.created];
      source.block = placement.created_entries[*source.created];
    }
    Result<std::vector<std::vector<std::byte>>> encoded = encode_identifiers(directory, locations);
    std::vector<std::vector<std::byte>>* identifiers = encoded.value_or_null();
    if (identifiers == nullptr) {
      return *encoded.error_if_failed();
    }
    source.identifiers = std::move(*identifiers);
    source.content_bytes = 0;
    for (const std::vector<std::byte>& encoded_fid : source.identifiers) {
      source.content_bytes += static_cast<std::uint32_t>(encoded_fid.size());
    }
    const Result<void> replaced =
        apply_embedded(source.block, directory.attributes, source.from.logical_block_number,
                       RebuiltArea::kEmbeddedOnly);
    const Error* unreplaced = replaced.error_if_failed();
    if (unreplaced != nullptr) {
      return *unreplaced;
    }
    plan_source(source);
  }
  return prepare_files(request, locations, placement, loaded);
}

Result<std::vector<PhysicalExtent>> MetadataCommitter::load_attribute_icb(
    MetadataReads& reads, const LogicalBlockAddress& address) const {
  // ほかの実装が Metadata Partition の外に置いた ICB は、空きに戻す対象にしない。
  if (address.partition_reference_number != targets_.metadata_reference) {
    return std::vector<PhysicalExtent>{};
  }
  const Result<Lba> location = lba_of(address);
  const Lba* lba = location.value_or_null();
  if (lba == nullptr) {
    return *location.error_if_failed();
  }
  Result<std::vector<std::byte>> read = read_entry(reads, *lba, address.logical_block_number);
  const std::vector<std::byte>* block = read.value_or_null();
  if (block == nullptr) {
    return *read.error_if_failed();
  }
  std::vector<PhysicalExtent> blocks{
      PhysicalExtent{.start_lba = address.logical_block_number, .block_count = 1}};
  const std::vector<PhysicalExtent> content = content_extents(
      entry_descriptors(*block), descriptor_size_of(*block), targets_.metadata_reference);
  blocks.insert(blocks.end(), content.begin(), content.end());
  return blocks;
}

Result<std::vector<MetadataCommitter::PlacedPiece>> MetadataCommitter::take_pieces(
    DeviceSession& session, Placement& placement, std::size_t bytes) {
  std::vector<PlacedPiece> pieces;
  std::size_t placed = 0;
  while (placed < bytes) {
    const std::uint32_t remaining = blocks_of(bytes - placed);
    const Result<Taken> taken = take(session, placement, remaining);
    const Taken* piece = taken.value_or_null();
    if (piece == nullptr) {
      return *taken.error_if_failed();
    }
    const std::size_t length =
        std::min<std::size_t>(std::size_t{piece->blocks} * kLogicalBlockSize, bytes - placed);
    pieces.push_back(
        PlacedPiece{.first_block = piece->first_block, .run = piece->run, .bytes = length});
    placed += length;
  }
  return pieces;
}

Result<void> MetadataCommitter::place_attribute_icb(DeviceSession& session, Placement& placement,
                                                    std::vector<std::byte>& block,
                                                    std::span<const PhysicalExtent> previous,
                                                    std::span<const std::byte> content) {
  placement.released_attributes.insert(placement.released_attributes.end(), previous.begin(),
                                       previous.end());
  const std::span<std::byte> field =
      std::span{block}.subspan(attribute_icb_offset(block), kLongAdSize);
  std::ranges::fill(field, std::byte{0});
  if (content.empty()) {
    return {};
  }
  const Result<Taken> taken_entry = take(session, placement, 1);
  const Taken* entry = taken_entry.value_or_null();
  if (entry == nullptr) {
    return *taken_entry.error_if_failed();
  }
  Result<std::vector<PlacedPiece>> taken_pieces = take_pieces(session, placement, content.size());
  const std::vector<PlacedPiece>* placed = taken_pieces.value_or_null();
  if (placed == nullptr) {
    return *taken_pieces.error_if_failed();
  }
  std::vector<std::byte> stamped(content.begin(), content.end());
  stamp_attribute_header(stamped, placed->front().first_block);
  std::vector<AttributePiece> pieces;
  std::size_t offset = 0;
  for (const PlacedPiece& piece : *placed) {
    const std::span<const std::byte> part = std::span{stamped}.subspan(offset, piece.bytes);
    std::ranges::copy(part, slot(placement, piece.run, piece.first_block, piece.bytes).begin());
    pieces.push_back(AttributePiece{
        .location = LogicalBlockAddress{.logical_block_number = piece.first_block,
                                        .partition_reference_number = targets_.metadata_reference},
        .length = static_cast<std::uint32_t>(piece.bytes)});
    offset += piece.bytes;
  }
  const std::vector<std::byte> icb = attribute_icb_entry(
      entry->first_block, pieces,
      to_timestamp(std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now()),
                   utc_offset_minutes_));
  const std::size_t icb_bytes = std::min<std::size_t>(icb.size(), kLogicalBlockSize);
  std::ranges::copy(std::span{icb}.first(icb_bytes),
                    slot(placement, entry->run, entry->first_block, icb_bytes).begin());
  put_le(field, 0, kLogicalBlockSize, 4);
  put_le(field, 4, entry->first_block, 4);
  put_le(field, 8, targets_.metadata_reference, 2);
  return {};
}

Result<void> MetadataCommitter::place_created_icbs(DeviceSession& session, Placement& placement,
                                                   const CommitRequest& request) {
  for (std::size_t index = 0; index < request.created.size(); ++index) {
    const AttributeChange& change = request.created[index].attributes;
    if (!change.icb.has_value()) {
      continue;
    }
    std::vector<std::byte>& created = placement.created_entries[index];
    placement.owners = placement.created_owners[index];
    const Result<void> placed = place_attribute_icb(session, placement, created, {}, *change.icb);
    const Error* error = placed.error_if_failed();
    if (error != nullptr) {
      return *error;
    }
    reseal(created);
  }
  return {};
}

Result<void> MetadataCommitter::place_changed_icb(DeviceSession& session, Placement& placement,
                                                  std::vector<std::byte>& block,
                                                  std::span<const PhysicalExtent> previous,
                                                  const AttributeChange& change,
                                                  std::vector<std::uint64_t> owners) {
  if (!change.icb.has_value()) {
    return {};
  }
  placement.owners = std::move(owners);
  const Result<void> placed = place_attribute_icb(session, placement, block, previous, *change.icb);
  if (placed.error_if_failed() == nullptr) {
    reseal(block);
  }
  return placed;
}

// `created` か、`lba` にある File Entry が指すものを置くときの owners
std::vector<std::uint64_t> MetadataCommitter::owners_of(const Placement& placement,
                                                        const std::optional<std::size_t>& created,
                                                        Lba lba) {
  if (created.has_value()) {
    return placement.created_owners[*created];
  }
  return {lba / kLogicalBlocksPerEccBlock};
}

Result<void> MetadataCommitter::place_attribute_icbs(DeviceSession& session, Placement& placement,
                                                     Loaded& loaded, const CommitRequest& request) {
  for (std::size_t index = 0; index < loaded.directories.size(); ++index) {
    Source& source = loaded.directories[index];
    const Result<void> placed = place_changed_icb(
        session, placement, source.block, source.attribute_blocks,
        request.directories[index].attributes, owners_of(placement, source.created, source.lba));
    const Error* error = placed.error_if_failed();
    if (error != nullptr) {
      return *error;
    }
  }
  for (std::size_t index = 0; index < loaded.files.size(); ++index) {
    FileSource& file = loaded.files[index];
    const Result<void> placed = place_changed_icb(
        session, placement, file.block, file.attribute_blocks, request.files[index].attributes,
        owners_of(placement, file.created, file.lba));
    const Error* error = placed.error_if_failed();
    if (error != nullptr) {
      return *error;
    }
  }
  for (std::size_t index = 0; index < loaded.entries.size(); ++index) {
    EntrySource& entry = loaded.entries[index];
    const Result<void> placed = place_changed_icb(
        session, placement, entry.block, entry.attribute_blocks, request.entries[index].attributes,
        owners_of(placement, std::nullopt, entry.lba));
    const Error* error = placed.error_if_failed();
    if (error != nullptr) {
      return *error;
    }
  }
  return {};
}

Result<MetadataCommitter::Placement> MetadataCommitter::place_all(
    DeviceSession& session, Loaded& loaded, const CommitRequest& request,
    std::vector<LogicalBlockAddress>& locations) {
  Placement placement;
  prepare_placer(session, placement, loaded, request);
  const Result<void> placed = place_in(session, placement, loaded, request, locations);
  const Error* unplaced = placed.error_if_failed();
  if (unplaced != nullptr) {
    withdraw(placement);
    return *unplaced;
  }
  return placement;
}

Result<void> MetadataCommitter::place_in(DeviceSession& session, Placement& placement,
                                         Loaded& loaded, const CommitRequest& request,
                                         std::vector<LogicalBlockAddress>& locations) {
  Result<std::vector<LogicalBlockAddress>> created = place_created(session, placement, request);
  std::vector<LogicalBlockAddress>* placed = created.value_or_null();
  if (placed == nullptr) {
    return *created.error_if_failed();
  }
  locations = std::move(*placed);
  Result<void> step = prepare_templates(request, locations, placement);
  if (step.error_if_failed() == nullptr) {
    step = place_created_icbs(session, placement, request);
  }
  if (step.error_if_failed() == nullptr) {
    step = prepare_created(request, locations, placement, loaded);
  }
  if (step.error_if_failed() == nullptr) {
    step = place_attribute_icbs(session, placement, loaded, request);
  }
  if (step.error_if_failed() == nullptr) {
    step = place(session, placement, loaded.directories);
  }
  if (step.error_if_failed() == nullptr) {
    step = place_files(session, placement, loaded, request);
  }
  if (step.error_if_failed() != nullptr) {
    return step;
  }
  fill(placement, loaded.directories);
  for (std::size_t index = 0; index < locations.size(); ++index) {
    const std::span<std::byte> target =
        slot(placement, placement.created_runs[index], locations[index].logical_block_number,
             kLogicalBlockSize);
    std::ranges::copy(std::span{placement.created_entries[index]}.first(kLogicalBlockSize),
                      target.begin());
  }
  return {};
}

Result<void> MetadataCommitter::place_files(DeviceSession& session, Placement& placement,
                                            Loaded& loaded, const CommitRequest& request) {
  for (std::size_t index = 0; index < loaded.files.size(); ++index) {
    FileSource& file = loaded.files[index];
    placement.owners = owners_of(placement, file.created, file.lba);
    Result<std::vector<std::byte>> made =
        make_file_entry(session, std::move(file.block), request.files[index], placement);
    std::vector<std::byte>* entry = made.value_or_null();
    if (entry == nullptr) {
      return *made.error_if_failed();
    }
    if (file.created.has_value()) {
      placement.created_entries[*file.created] = std::move(*entry);
      placement.file_entries.emplace_back();
      continue;
    }
    placement.file_entries.push_back(std::move(*entry));
  }
  return {};
}

Result<void> MetadataCommitter::write_metadata_bitmap(DeviceSession& session,
                                                      const FreeSpaceMap& map) {
  BitmapImages images;
  const BitmapUpdate update = metadata_bitmap_update(map);
  Result<void> loaded = load_bitmap(session, images, update);
  if (loaded.error_if_failed() != nullptr) {
    return loaded;
  }
  return write_updates(session, images, update, BitmapUpdate{});
}

MetadataCommitter::BitmapUpdate MetadataCommitter::metadata_bitmap_update(
    const FreeSpaceMap& map) const {
  BitmapUpdate update{
      .lba = free_space_.metadata_bitmap_lba,
      .descriptor = space_bitmap_descriptor(
          static_cast<std::uint32_t>(free_space_.metadata_bitmap_lba - targets_.partition_start),
          map),
      .blocks = {},
      .block_count = map.block_count()};
  for (std::size_t block = 0; block < update.descriptor.size() / kLogicalBlockSize; ++block) {
    update.blocks.insert(block);
  }
  return update;
}

// Unallocated Space Bitmap のうち、`ranges` のビットを持つブロック
MetadataCommitter::BitmapUpdate MetadataCommitter::physical_bitmap_update(
    std::span<const BlockRange> ranges) const {
  BitmapUpdate update{.lba = targets_.partition_start + targets_.unallocated_space_bitmap_block,
                      .descriptor = space_bitmap_descriptor(targets_.unallocated_space_bitmap_block,
                                                            free_space_.physical),
                      .blocks = {},
                      .block_count = free_space_.physical.block_count()};
  for (const BlockRange& range : ranges) {
    const std::size_t last = descriptor_block_of(range.first_block + range.block_count - 1);
    for (std::size_t block = descriptor_block_of(range.first_block); block <= last; ++block) {
      update.blocks.insert(block);
    }
  }
  return update;
}

Result<void> MetadataCommitter::load_bitmap(DeviceSession& session, BitmapImages& images,
                                            const BitmapUpdate& update) const {
  if (update.lba == free_space_.metadata_bitmap_lba &&
      update.blocks.size() > free_space_.metadata_bitmap_blocks) {
    return failure(ErrorCode::kNoSpace, "the metadata bitmap does not fit in its extent");
  }
  for (const std::size_t block : update.blocks) {
    const Lba ecc_lba = ecc_start_of(update.lba + block);
    if (images.contains(ecc_lba)) {
      continue;
    }
    std::vector<std::byte> image(kEccBlockSize);
    const Result<void> read = read_patched(session, ecc_lba, {}, image);
    const Error* unread = read.error_if_failed();
    if (unread != nullptr) {
      return *unread;
    }
    images.emplace(ecc_lba, std::move(image));
  }
  return {};
}

Result<void> MetadataCommitter::load_bitmaps(DeviceSession& session, BitmapImages& images,
                                             std::span<const BlockRange> physical) const {
  Result<void> loaded = load_bitmap(session, images, metadata_bitmap_update(free_space_.metadata));
  if (loaded.error_if_failed() != nullptr) {
    return loaded;
  }
  return load_bitmap(session, images, physical_bitmap_update(physical));
}

// Metadata Bitmap と、Unallocated Space Bitmap のうち`physical`のビットを持つブロックを書く。
// `images` は、load_bitmaps() で読んだ中身。書く中身に替える。
Result<void> MetadataCommitter::write_bitmaps(DeviceSession& session, BitmapImages& images,
                                              std::span<const BlockRange> physical) {
  return write_updates(session, images, metadata_bitmap_update(free_space_.metadata),
                       physical_bitmap_update(physical));
}

Result<void> MetadataCommitter::write_updates(DeviceSession& session, BitmapImages& images,
                                              const BitmapUpdate& metadata,
                                              const BitmapUpdate& unallocated) {
  const BitmapChange metadata_change = change_of(recorded_metadata_, metadata);
  const BitmapChange physical_change = change_of(recorded_physical_, unallocated);
  add_candidates(
      BlockCandidates{.physical = physical_change.used, .metadata = metadata_change.used});
  std::set<Lba> touched = patch_bitmap(images, metadata);
  touched.merge(patch_bitmap(images, unallocated));
  std::vector<EccImage> overwritten;
  overwritten.reserve(touched.size());
  for (const Lba ecc_lba : touched) {
    overwritten.push_back(EccImage{.lba = ecc_lba, .bytes = images.at(ecc_lba)});
  }
  notify_overwrite(overwritten);
  for (const EccImage& image : overwritten) {
    const Result<void> recorded = record_ecc_block(session, image.lba, image.bytes);
    const Error* refused = recorded.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
  }
  assign_bitmap(recorded_metadata_, metadata);
  assign_bitmap(recorded_physical_, unallocated);
  candidates_.remove(
      BlockCandidates{.physical = physical_change.freed, .metadata = metadata_change.freed});
  return {};
}

BitmapChange MetadataCommitter::change_of(const RecordedBitmap& recorded,
                                          const BitmapUpdate& update) {
  BitmapChange change;
  for (const std::size_t block : update.blocks) {
    const BitmapChange part =
        recorded.compare(bitmap_in(update.descriptor), bits_in(block, block, update.block_count));
    change.used.insert(change.used.end(), part.used.begin(), part.used.end());
    change.freed.insert(change.freed.end(), part.freed.begin(), part.freed.end());
  }
  return change;
}

void MetadataCommitter::assign_bitmap(RecordedBitmap& recorded, const BitmapUpdate& update) {
  for (const std::size_t block : update.blocks) {
    recorded.assign(bitmap_in(update.descriptor), bits_in(block, block, update.block_count));
  }
}

// 書くブロックを`images`に入れる。変えた ECC ブロックの位置を返す
std::set<Lba> MetadataCommitter::patch_bitmap(BitmapImages& images, const BitmapUpdate& update) {
  std::set<Lba> touched;
  for (const std::size_t block : update.blocks) {
    const Lba lba = update.lba + block;
    const Lba ecc_lba = ecc_start_of(lba);
    touched.insert(ecc_lba);
    std::ranges::copy(
        std::span{update.descriptor}.subspan(block * kLogicalBlockSize, kLogicalBlockSize),
        std::next(images.at(ecc_lba).begin(),
                  static_cast<std::ptrdiff_t>((lba - ecc_lba) * kLogicalBlockSize)));
  }
  return touched;
}

Result<void> MetadataCommitter::patch_bitmap_file_entry(
    DeviceSession& session, std::uint64_t descriptor_bytes,
    std::optional<std::uint32_t> first_block) const {
  const Lba lba = targets_.partition_start + targets_.metadata_bitmap_file_block;
  MetadataReads reads(session);
  Result<std::vector<std::byte>> read = read_entry(reads, lba, targets_.metadata_bitmap_file_block);
  std::vector<std::byte>* block = read.value_or_null();
  if (block == nullptr) {
    return *read.error_if_failed();
  }
  const EntryLayout layout = layout_of(*block);
  const std::size_t allocation_bytes = allocation_length(*block, layout);
  if (allocation_bytes < kShortAdSize) {
    return failure(ErrorCode::kCorruptExtentList, "the metadata bitmap file has no extent");
  }
  const std::size_t offset = allocation_offset(*block, layout);
  std::size_t used = allocation_bytes;
  if (first_block.has_value()) {
    used = descriptor_size_of(*block);
    std::ranges::fill(std::span{*block}.subspan(offset + used, allocation_bytes - used),
                      std::byte{0});
    put_le(*block, offset + 4, *first_block, 4);
  }
  put_le(*block, offset, descriptor_bytes, 4);
  finish_entry(*block, layout, descriptor_bytes, blocks_of(descriptor_bytes), used,
               utc_offset_minutes_);
  return write_in_place(session, lba, *block);
}

Result<void> MetadataCommitter::write_entry_copy(DeviceSession& session,
                                                 std::span<const std::byte> source,
                                                 MetadataEntry target) const {
  const bool is_mirror = target == MetadataEntry::kMirror;
  const std::uint32_t block =
      is_mirror ? targets_.metadata_mirror_block : targets_.metadata_file_block;
  std::vector<std::byte> copy(source.begin(), source.end());
  put_le(copy, kTagLocationOffset, block, 4);
  put_le(copy, kFileTypeOffset, is_mirror ? kFileTypeMetadataMirror : kFileTypeMetadata, 1);
  reseal(copy);
  return write_in_place(session, targets_.partition_start + block, copy);
}

Result<void> MetadataCommitter::rebuild_metadata_copy(DeviceSession& session) {
  if (!free_space_.should_rebuild_metadata_copy) {
    return {};
  }
  const bool is_mirror_source = free_space_.metadata_source == MetadataEntry::kMirror;
  const std::uint32_t source_block =
      is_mirror_source ? targets_.metadata_mirror_block : targets_.metadata_file_block;
  MetadataReads reads(session);
  Result<std::vector<std::byte>> read =
      read_entry(reads, targets_.partition_start + source_block, source_block);
  const std::vector<std::byte>* source = read.value_or_null();
  if (source == nullptr) {
    return *read.error_if_failed();
  }
  std::vector<std::byte> restamped = *source;
  restamp(restamped, utc_offset_minutes_);
  const Result<void> rebuilt = write_entry_copy(
      session, restamped, is_mirror_source ? MetadataEntry::kMetadataFile : MetadataEntry::kMirror);
  const Error* unrebuilt = rebuilt.error_if_failed();
  if (unrebuilt != nullptr) {
    return *unrebuilt;
  }
  if (restamped != *source) {
    const Result<void> resource =
        write_entry_copy(session, restamped,
                         is_mirror_source ? MetadataEntry::kMirror : MetadataEntry::kMetadataFile);
    const Error* unresourced = resource.error_if_failed();
    if (unresourced != nullptr) {
      return *unresourced;
    }
  }
  free_space_.should_rebuild_metadata_copy = false;
  return {};
}

Result<void> MetadataCommitter::write_unallocated_bits(DeviceSession& session,
                                                       std::span<const BlockRange> ranges) {
  BitmapImages images;
  const BitmapUpdate update = physical_bitmap_update(ranges);
  Result<void> loaded = load_bitmap(session, images, update);
  if (loaded.error_if_failed() != nullptr) {
    return loaded;
  }
  return write_updates(session, images, BitmapUpdate{}, update);
}

std::vector<BlockRange> MetadataCommitter::allocate_extension(std::uint32_t ecc_blocks,
                                                              bool includes_avoided) {
  const std::optional<std::uint32_t> start =
      allocate_adjacent(free_space_.physical, ecc_blocks, includes_avoided);
  if (!start.has_value()) {
    return {};
  }
  return {BlockRange{.first_block = *start, .block_count = ecc_blocks * kLogicalBlocksPerEccBlock}};
}

std::optional<std::uint32_t> MetadataCommitter::allocate_adjacent(FreeSpaceMap& physical,
                                                                  std::uint32_t ecc_blocks,
                                                                  bool includes_avoided) const {
  const FreeSpaceSpan& last = free_space_.metadata.spans().back();
  const auto next =
      static_cast<std::uint32_t>(last.first_lba + last.block_count - targets_.partition_start);
  const std::array<AllocationWindow, 3> windows{
      AllocationWindow{.first_block = next,
                       .end_block = next + (ecc_blocks * kLogicalBlocksPerEccBlock),
                       .direction = AllocationDirection::kForward},
      data_window(), front_window()};
  for (AllocationWindow window : windows) {
    window.includes_avoided = includes_avoided;
    const std::optional<std::uint32_t> start =
        physical.allocate(ecc_blocks, free_space_.metadata_alignment_blocks, window);
    if (start.has_value()) {
      return start;
    }
  }
  return std::nullopt;
}

std::vector<BlockRange> MetadataCommitter::gather_extension(bool includes_avoided) {
  std::vector<BlockRange> added;
  if (free_space_.metadata_alignment_blocks > kLogicalBlocksPerEccBlock) {
    return added;
  }
  std::vector<DataRun> runs;
  std::uint32_t missing = kExtensionEccBlocks;
  for (AllocationWindow window : {data_window(), front_window()}) {
    window.includes_avoided = includes_avoided;
    missing -= free_space_.physical.allocate_scattered(missing, window, runs);
  }
  for (const DataRun& run : runs) {
    added.push_back(BlockRange{.first_block = run.first_block,
                               .block_count = run.ecc_blocks * kLogicalBlocksPerEccBlock});
  }
  return added;
}

AllocationWindow MetadataCommitter::data_window() const noexcept {
  return AllocationWindow{.first_block = targets_.data_start_block,
                          .end_block = free_space_.physical.block_count(),
                          .direction = AllocationDirection::kForward};
}

AllocationWindow MetadataCommitter::front_window() const noexcept {
  return AllocationWindow{.first_block = 0,
                          .end_block = targets_.data_start_block,
                          .direction = AllocationDirection::kForward};
}

// 置き場所を決める間に足した範囲を、すべてまとめて Metadata File に記録する。
Result<void> MetadataCommitter::extend_metadata_file(DeviceSession& session, Placement& placement) {
  if (!placement.unextended.has_value()) {
    return {};
  }
  Result<ExtensionPlan> planned = plan_extension(session, placement.added, free_space_.metadata);
  const ExtensionPlan* plan = planned.value_or_null();
  if (plan == nullptr) {
    failed_to_load_ = true;
    withdraw(placement);
    return *planned.error_if_failed();
  }
  const BlockRange old{
      .first_block =
          static_cast<std::uint32_t>(free_space_.metadata_bitmap_lba - targets_.partition_start),
      .block_count =
          blocks_of(SpaceBitmapDescriptor::kHeaderSize + placement.unextended->to_bitmap().size())};
  if (plan->bitmap_region.has_value()) {
    add_candidates(BlockCandidates{.physical = {old}, .metadata = {}});
  }
  const Result<void> recorded = record_extension(session, *plan, free_space_.metadata);
  const Error* unrecorded = recorded.error_if_failed();
  if (unrecorded != nullptr) {
    is_stopped_ = true;
    return *unrecorded;
  }
  if (!plan->bitmap_region.has_value()) {
    return {};
  }
  free_space_.metadata_bitmap_lba = targets_.partition_start + plan->bitmap_region->first_block;
  free_space_.metadata_bitmap_blocks = plan->bitmap_region->block_count;
  free_space_.physical.release(old.first_block, old.block_count);
  const Result<void> released = write_unallocated_bits(session, std::span{&old, 1});
  const Error* unreleased = released.error_if_failed();
  if (unreleased != nullptr) {
    is_stopped_ = true;
    return *unreleased;
  }
  return {};
}

Result<MetadataCommitter::ExtensionPlan> MetadataCommitter::plan_extension(
    DeviceSession& session, std::span<const BlockRange> added, const FreeSpaceMap& grown) {
  const Lba lba = targets_.partition_start + targets_.metadata_file_block;
  MetadataReads reads(session);
  Result<std::vector<std::byte>> read = read_entry(reads, lba, targets_.metadata_file_block);
  std::vector<std::byte>* block = read.value_or_null();
  if (block == nullptr) {
    return *read.error_if_failed();
  }
  const std::size_t entry_size = descriptor_size_of(*block);
  if (entry_size == 0) {
    return failure(ErrorCode::kUnsupportedFormat,
                   "the metadata file uses an unsupported allocation descriptor");
  }
  Result<ExtensionChain> chain = extension_chain(reads, *block, targets_.physical_reference);
  const ExtensionChain* walked = chain.value_or_null();
  if (walked == nullptr) {
    return *chain.error_if_failed();
  }
  std::vector<std::vector<std::byte>> descriptors =
      descriptors_in(entry_descriptors(*block), entry_size);
  std::vector<std::size_t> counts{descriptors.size()};
  const std::vector<std::vector<std::byte>> chained =
      descriptors_in(walked->descriptors, entry_size);
  descriptors.insert(descriptors.end(), chained.begin(), chained.end());
  counts.insert(counts.end(), walked->item_counts.begin(), walked->item_counts.end());
  if (std::reduce(counts.begin(), counts.end()) != descriptors.size()) {
    return failure(ErrorCode::kUnsupportedFormat,
                   "the metadata file allocation descriptors end before the last extent");
  }
  std::uint32_t added_blocks = 0;
  for (const BlockRange& range : added) {
    add_extension(descriptors, range.first_block, range.block_count, entry_size,
                  targets_.physical_reference);
    added_blocks += range.block_count;
  }
  ExtensionPlan plan;
  plan.added.assign(added.begin(), added.end());
  const Result<void> placed =
      plan_descriptors(session, plan, std::move(*block), std::move(descriptors), walked->blocks,
                       std::move(counts), added_blocks);
  const Error* unplaced = placed.error_if_failed();
  if (unplaced != nullptr) {
    release_plan(plan);
    return *unplaced;
  }
  if (tracks_.has_value()) {
    return plan;
  }
  const std::uint32_t bitmap_blocks =
      blocks_of(SpaceBitmapDescriptor::kHeaderSize + grown.to_bitmap().size());
  if (bitmap_blocks > free_space_.metadata_bitmap_blocks) {
    const std::uint32_t ecc_blocks =
        (bitmap_blocks + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock;
    const std::optional<std::uint32_t> region = allocate_descriptor_area(plan, ecc_blocks);
    if (!region.has_value()) {
      release_plan(plan);
      return failure(ErrorCode::kNoSpace, "no space to move the metadata bitmap");
    }
    free_space_.physical.release(*region + bitmap_blocks,
                                 (ecc_blocks * kLogicalBlocksPerEccBlock) - bitmap_blocks);
    plan.allocated.back().block_count = bitmap_blocks;
    plan.bitmap_region = BlockRange{.first_block = *region, .block_count = bitmap_blocks};
  }
  return plan;
}

Result<void> MetadataCommitter::plan_descriptors(DeviceSession& session, ExtensionPlan& plan,
                                                 std::vector<std::byte> entry,
                                                 std::vector<std::vector<std::byte>> descriptors,
                                                 std::span<const std::uint32_t> chain,
                                                 std::vector<std::size_t> counts,
                                                 std::uint32_t added_blocks) {
  const EntryLayout layout = layout_of(entry);
  const std::size_t offset = allocation_offset(entry, layout);
  const std::size_t entry_size = descriptors.front().size();
  const std::size_t capacity = (entry.size() - offset) / entry_size;
  if (capacity == 0) {
    return failure(ErrorCode::kNoSpace, "the metadata file entry has no room for a descriptor");
  }
  const std::size_t per_aed = (kLogicalBlockSize - kAedHeaderSize) / entry_size;
  const std::size_t added = descriptors.size() - std::reduce(counts.begin(), counts.end());
  const std::size_t for_new = items_for_new_aed(counts, added, capacity, per_aed);
  for (const std::uint32_t block : chain) {
    plan.aeds.push_back(AedWrite{.block = block, .is_new = false, .data = {}});
  }
  // 最後の 1 枠は、後で継続を書くために空けておく。
  for (std::size_t left = for_new; left > 0;) {
    const Result<Allocated> allocated = allocate_aed(session, plan);
    const Allocated* aed = allocated.value_or_null();
    if (aed == nullptr) {
      return *allocated.error_if_failed();
    }
    const std::size_t count = std::min(left, per_aed - 1);
    plan.aeds.push_back(AedWrite{.block = aed->first_block, .is_new = true, .data = {}});
    counts.push_back(count);
    left -= count;
  }
  std::size_t next = counts.front();
  for (std::size_t index = 0; index < plan.aeds.size(); ++index) {
    const std::optional<std::uint32_t> following =
        index + 1 < plan.aeds.size() ? std::optional{plan.aeds[index + 1].block} : std::nullopt;
    plan.aeds[index].data =
        metadata_aed(std::span{descriptors}.subspan(next, counts[index + 1]), entry_size,
                     plan.aeds[index].block, following, targets_.physical_reference);
    next += counts[index + 1];
  }
  const std::uint64_t information_length =
      le64_at(entry, kInformationLengthOffset) + (std::uint64_t{added_blocks} * kLogicalBlockSize);
  const std::uint64_t blocks_recorded = le64_at(entry, layout.blocks_recorded) + added_blocks;
  const std::span<std::byte> area = std::span{entry}.subspan(offset);
  std::ranges::fill(area, std::byte{0});
  for (std::size_t item = 0; item < counts.front(); ++item) {
    std::ranges::copy(descriptors[item],
                      area.begin() + static_cast<std::ptrdiff_t>(item * entry_size));
  }
  std::size_t used = counts.front() * entry_size;
  if (!plan.aeds.empty()) {
    put_continuation(area.subspan(used, entry_size), plan.aeds.front().block,
                     targets_.physical_reference);
    used += entry_size;
  }
  finish_entry(entry, layout, information_length, blocks_recorded, used, utc_offset_minutes_);
  plan.metadata_entry = std::move(entry);
  return {};
}

Result<MetadataCommitter::Allocated> MetadataCommitter::allocate_aed(DeviceSession& session,
                                                                     ExtensionPlan& plan) {
  if (tracks_.has_value()) {
    return allocate_in_track(session, *tracks_, 1, AreaUse::kDescriptor);
  }
  const std::optional<std::uint32_t> block = allocate_descriptor_area(plan, 1);
  if (!block.has_value()) {
    return failure(ErrorCode::kNoSpace, "no space for an allocation extent descriptor");
  }
  return Allocated{
      .first_block = *block, .first_lba = targets_.partition_start + *block, .ecc_blocks = 1};
}

std::optional<std::uint32_t> MetadataCommitter::allocate_descriptor_area(ExtensionPlan& plan,
                                                                         std::uint32_t ecc_blocks) {
  for (const bool includes_avoided : {false, true}) {
    for (AllocationWindow window : {data_window(), front_window()}) {
      window.includes_avoided = includes_avoided;
      const std::optional<std::uint32_t> first =
          free_space_.physical.allocate(ecc_blocks, 0, window);
      if (first.has_value()) {
        plan.allocated.push_back(BlockRange{.first_block = *first,
                                            .block_count = ecc_blocks * kLogicalBlocksPerEccBlock});
        return first;
      }
    }
  }
  return std::nullopt;
}

void MetadataCommitter::release_plan(const ExtensionPlan& plan) {
  for (const BlockRange& range : plan.allocated) {
    free_space_.physical.release(range.first_block, range.block_count);
  }
}

Result<void> MetadataCommitter::record_extension(DeviceSession& session, const ExtensionPlan& plan,
                                                 const FreeSpaceMap& grown) {
  if (!tracks_.has_value()) {
    std::vector<BlockRange> ranges = plan.added;
    ranges.insert(ranges.end(), plan.allocated.begin(), plan.allocated.end());
    const Result<void> unallocated = write_unallocated_bits(session, ranges);
    const Error* refused = unallocated.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
    const Result<void> bitmap = record_bitmap(session, plan, grown);
    const Error* bitmap_refused = bitmap.error_if_failed();
    if (bitmap_refused != nullptr) {
      return *bitmap_refused;
    }
  }
  const Result<void> aeds = record_aeds(session, plan);
  const Error* aeds_refused = aeds.error_if_failed();
  if (aeds_refused != nullptr) {
    return *aeds_refused;
  }
  const Result<void> entry = write_in_place(
      session, targets_.partition_start + targets_.metadata_file_block, plan.metadata_entry);
  const Error* entry_refused = entry.error_if_failed();
  if (entry_refused != nullptr) {
    return *entry_refused;
  }
  return write_entry_copy(session, plan.metadata_entry, MetadataEntry::kMirror);
}

Result<void> MetadataCommitter::record_bitmap(DeviceSession& session, const ExtensionPlan& plan,
                                              const FreeSpaceMap& grown) {
  const std::uint64_t descriptor_bytes =
      SpaceBitmapDescriptor::kHeaderSize + grown.to_bitmap().size();
  const Result<void> written = plan.bitmap_region.has_value()
                                   ? record_moved_bitmap(session, *plan.bitmap_region, grown)
                                   : write_metadata_bitmap(session, grown);
  const Error* refused = written.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  std::optional<std::uint32_t> moved_to;
  if (plan.bitmap_region.has_value()) {
    moved_to = plan.bitmap_region->first_block;
  }
  return patch_bitmap_file_entry(session, descriptor_bytes, moved_to);
}

Result<void> MetadataCommitter::record_moved_bitmap(DeviceSession& session,
                                                    const BlockRange& region,
                                                    const FreeSpaceMap& grown) {
  const std::size_t ecc_blocks =
      (region.block_count + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock;
  std::vector<std::byte> image(ecc_blocks * kEccBlockSize);
  const std::vector<std::byte> descriptor = space_bitmap_descriptor(region.first_block, grown);
  std::ranges::copy(descriptor, image.begin());
  const std::span<const std::byte> bitmap = bitmap_in(descriptor);
  const BlockRange all{.first_block = 0, .block_count = grown.block_count()};
  add_candidates(
      BlockCandidates{.physical = {}, .metadata = recorded_metadata_.compare(bitmap, all).used});
  for (std::size_t offset = 0; offset < image.size(); offset += kEccBlockSize) {
    const Result<void> written = record_ecc_block(
        session, targets_.partition_start + region.first_block + (offset / kLogicalBlockSize),
        std::span{image}.subspan(offset, kEccBlockSize));
    const Error* refused = written.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
  }
  recorded_metadata_.assign(bitmap, all);
  return {};
}

Result<void> MetadataCommitter::record_aeds(DeviceSession& session,
                                            const ExtensionPlan& plan) const {
  for (const bool is_new : {true, false}) {
    for (const AedWrite& aed : plan.aeds) {
      if (aed.is_new != is_new) {
        continue;
      }
      const Lba lba = targets_.partition_start + aed.block;
      Result<void> written;
      if (aed.is_new) {
        std::vector<std::byte> image(kEccBlockSize);
        std::ranges::copy(aed.data, image.begin());
        written = record_ecc_block(session, lba, image);
      } else {
        written = write_in_place(session, lba, aed.data);
      }
      const Error* refused = written.error_if_failed();
      if (refused != nullptr) {
        return *refused;
      }
    }
  }
  return {};
}

Result<void> MetadataCommitter::write_integrity(DeviceSession& session,
                                                std::uint32_t integrity_type,
                                                const IntegrityValues& values) const {
  MetadataReads reads(session);
  Result<std::vector<std::byte>> read = read_verified(
      reads, targets_.integrity_lba, static_cast<std::uint32_t>(targets_.integrity_lba));
  std::vector<std::byte>* block = read.value_or_null();
  if (block == nullptr) {
    return *read.error_if_failed();
  }
  if (le16_at(*block, 0) != LogicalVolumeIntegrityDescriptor::kTagId) {
    return failure(ErrorCode::kUnknownDescriptor, "expected a Logical Volume Integrity Descriptor");
  }
  const std::size_t partitions = le32_at(*block, kPartitionCountOffset);
  const std::size_t implementation_use = le32_at(*block, kImplementationUseLengthOffset);
  const std::size_t highest = std::max(targets_.physical_reference, targets_.metadata_reference);
  if (partitions <= highest || implementation_use < kImplementationUseMinimum) {
    return failure(ErrorCode::kUnsupportedFormat,
                   "the logical volume integrity descriptor cannot be updated");
  }
  put_timestamp(
      *block, kRecordingTimeOffset,
      to_timestamp(std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now()),
                   utc_offset_minutes_));
  put_le(*block, kIntegrityTypeOffset, integrity_type, 4);
  if (values.next_unique_id.has_value()) {
    put_le(*block, kNextUniqueIdOffset, *values.next_unique_id, 8);
  }
  const std::size_t sizes = kIntegrityTablesOffset + (partitions * 4);
  const std::size_t use = sizes + (partitions * 4);
  put_entity(*block, use, rurifs_implementation());
  if (integrity_type == LogicalVolumeIntegrityDescriptor::kIntegrityTypeClose) {
    if (!tracks_.has_value()) {
      put_le(*block, kIntegrityTablesOffset + (std::size_t{targets_.physical_reference} * 4),
             values.physical_free_blocks, 4);
      put_le(*block, kIntegrityTablesOffset + (std::size_t{targets_.metadata_reference} * 4),
             values.metadata_free_blocks, 4);
    }
    put_le(*block, sizes + (std::size_t{targets_.metadata_reference} * 4), values.metadata_blocks,
           4);
    put_le(*block, use + kFileCountOffset, values.file_count, 4);
    put_le(*block, use + kDirectoryCountOffset, values.directory_count, 4);
  }
  reseal(*block);
  return write_in_place(session, targets_.integrity_lba, *block);
}

std::vector<PhysicalExtent> MetadataCommitter::content_extents(
    std::span<const std::byte> descriptors, std::size_t entry_size,
    PartitionRef default_reference) const {
  std::vector<PhysicalExtent> extents;
  if (entry_size == 0) {
    return extents;
  }
  for (std::size_t entry = 0; entry + entry_size <= descriptors.size(); entry += entry_size) {
    const std::uint32_t extent = le32_at(descriptors, entry);
    const std::uint32_t reference = entry_size == kShortAdSize ? std::uint32_t{default_reference}
                                                               : le16_at(descriptors, entry + 8);
    // 記録済みと、割付け済みで未記録のエクステントだけを返す。継続は連鎖を読む側が辿る。
    if ((extent >> 30U) > 1 || reference != targets_.metadata_reference) {
      continue;
    }
    extents.push_back(PhysicalExtent{.start_lba = le32_at(descriptors, entry + 4),
                                     .block_count = blocks_of(extent & kExtentLengthMask)});
  }
  return extents;
}

void MetadataCommitter::add_released_content(BlockCandidates& released,
                                             const Source& source) const {
  for (const std::uint32_t extension : source.extension_blocks) {
    released.metadata.push_back(BlockRange{.first_block = extension, .block_count = 1});
  }
  if (source.partial.has_value()) {
    for (const std::uint32_t block : source.partial->replaced) {
      released.metadata.push_back(BlockRange{.first_block = block, .block_count = 1});
    }
    return;
  }
  append_extents(released.metadata,
                 content_extents(entry_descriptors(source.block), descriptor_size_of(source.block),
                                 source.from.partition_reference_number));
  append_extents(released.metadata, source.chained_extents);
}

BlockCandidates MetadataCommitter::released_by(const Loaded& loaded, const Placement& placement,
                                               const CommitRequest& request) const {
  BlockCandidates released;
  // 割り当てた ECC ブロックのうち、何も置かなかったブロック。
  append_extents(released.metadata, placement.unused);
  if (placement.run_end > placement.cursor) {
    released.metadata.push_back(BlockRange{.first_block = placement.cursor,
                                           .block_count = placement.run_end - placement.cursor});
  }
  for (const Source& source : loaded.directories) {
    if (!source.created.has_value()) {
      add_released_content(released, source);
    }
  }
  for (const FileSource& file : loaded.files) {
    for (const std::uint32_t block : file.extension_blocks) {
      released.metadata.push_back(BlockRange{.first_block = block, .block_count = 1});
    }
  }
  for (const RemovedSource& removed : loaded.removed) {
    append_extents(released.metadata, removed.blocks);
  }
  append_extents(released.metadata, placement.released_attributes);

  released.physical = request.unused_data;
  for (const FileRewrite& file : request.files) {
    released.physical.insert(released.physical.end(), file.released.begin(), file.released.end());
  }
  for (const RemovedEntry& removed : request.removed) {
    released.physical.insert(released.physical.end(), removed.released.begin(),
                             removed.released.end());
  }
  return released;
}

void MetadataCommitter::release(const BlockCandidates& released) {
  for (const BlockRange& range : released.physical) {
    free_space_.physical.release(range.first_block, range.block_count);
  }
  for (const BlockRange& range : released.metadata) {
    free_space_.metadata.release(range.first_block, range.block_count);
  }
}

BlockCandidates MetadataCommitter::orphaned_blocks(const Loaded& loaded,
                                                   const CommitRequest& request) {
  BlockCandidates orphaned;
  for (const RemovedSource& source : loaded.orphaned) {
    append_extents(orphaned.metadata, source.blocks);
  }
  for (const RemovedEntry& entry : request.orphaned) {
    orphaned.physical.insert(orphaned.physical.end(), entry.released.begin(), entry.released.end());
  }
  return orphaned;
}

Result<void> MetadataCommitter::open_integrity(DeviceSession& session,
                                               const CommitRequest& request) {
  // ここから先はディスクを書き換えるので、前の記録の値は Close に使えない。
  closing_.reset();
  if (is_integrity_open_) {
    return {};
  }
  const Result<void> opened =
      write_integrity(session, LogicalVolumeIntegrityDescriptor::kIntegrityTypeOpen,
                      IntegrityValues{.next_unique_id = request.next_unique_id});
  is_integrity_open_ = opened.error_if_failed() == nullptr;
  return opened;
}

Lba MetadataCommitter::integrity_lba() const noexcept { return targets_.integrity_lba; }

std::vector<std::pair<Lba, std::uint32_t>> MetadataCommitter::bitmap_areas() const {
  if (tracks_.has_value()) {
    return {};
  }
  return bitmap_areas_of(targets_, free_space_);
}

std::optional<std::uint64_t> MetadataCommitter::extension_overhead() const {
  if (free_space_.metadata_alignment_blocks > kLogicalBlocksPerEccBlock) {
    // 離れた ECC ブロックを集められない。連続した領域があるかを、コピーした表で確かめる。
    FreeSpaceMap physical = free_space_.physical;
    std::array<AllocationWindow, 2> windows{data_window(), front_window()};
    for (AllocationWindow& window : windows) {
      window.includes_avoided = true;
    }
    const bool has_run = std::ranges::any_of(windows, [&](const AllocationWindow& window) {
      return physical.allocate(kExtensionEccBlocks, free_space_.metadata_alignment_blocks, window)
          .has_value();
    });
    if (!has_run) {
      return std::nullopt;
    }
  }
  // 1 回の記録で足せる量は決まっていないので、伸ばせるだけ伸ばした後の大きさで求める。
  constexpr std::uint64_t kBitsPerByte = 8;
  const std::uint64_t free_ecc_blocks = free_space_.physical.free_ecc_blocks();
  const std::uint64_t grown_bytes =
      SpaceBitmapDescriptor::kHeaderSize +
      ((free_space_.metadata.block_count() + (free_ecc_blocks * kLogicalBlocksPerEccBlock) +
        kBitsPerByte - 1) /
       kBitsPerByte);
  const std::uint32_t bitmap_blocks = blocks_of(grown_bytes);
  std::uint64_t overhead = 0;
  if (bitmap_blocks > free_space_.metadata_bitmap_blocks) {
    overhead += (bitmap_blocks + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock;
  }
  return overhead + ((free_space_.metadata.spans().size() + free_ecc_blocks) / kInlineDescriptors);
}

IntegrityValues MetadataCommitter::closing_values(const CommitRequest& request) const {
  return IntegrityValues{
      .next_unique_id = request.next_unique_id,
      .file_count = request.file_count,
      .directory_count = request.directory_count,
      .physical_free_blocks = static_cast<std::uint32_t>(free_space_.physical.free_blocks()),
      .metadata_free_blocks = static_cast<std::uint32_t>(free_space_.metadata.free_blocks()),
      .metadata_blocks = static_cast<std::uint32_t>(free_space_.metadata.block_count())};
}

Result<void> MetadataCommitter::close_integrity(DeviceSession& session) {
  if (!closing_.has_value()) {
    return {};
  }
  const Result<void> closed =
      write_integrity(session, LogicalVolumeIntegrityDescriptor::kIntegrityTypeClose, *closing_);
  if (closed.error_if_failed() == nullptr) {
    is_integrity_open_ = false;
    closing_.reset();
  }
  return closed;
}

std::optional<std::uint64_t> MetadataCommitter::ecc_block_of(
    std::uint32_t metadata_block) const noexcept {
  const std::optional<Lba> lba = free_space_.metadata.lba_of(metadata_block);
  if (!lba.has_value()) {
    return std::nullopt;
  }
  return *lba / kLogicalBlocksPerEccBlock;
}

// ECC ブロックごとに、書き直す File Entry とその位置を集める。作るものは入れない。
MetadataCommitter::SwitchGroups MetadataCommitter::switch_groups_of(
    Loaded& loaded, Placement& placement, std::span<const EntryRewrite> rewrites) const {
  SwitchGroups groups;
  for (std::size_t index = 0; index < loaded.directories.size(); ++index) {
    const Source& source = loaded.directories[index];
    if (source.created.has_value()) {
      continue;
    }
    const Lba ecc_lba = source.lba - (source.lba % kLogicalBlocksPerEccBlock);
    SwitchGroup& group = groups[ecc_lba];
    group.entries.push_back(
        SwitchedEntry{.lba = source.lba, .block = std::move(placement.entries[index])});
    group.entry_blocks.push_back(source.from.logical_block_number);
  }
  for (std::size_t index = 0; index < loaded.files.size(); ++index) {
    const FileSource& file = loaded.files[index];
    if (file.created.has_value()) {
      continue;
    }
    SwitchGroup& group = groups[file.lba - (file.lba % kLogicalBlocksPerEccBlock)];
    group.entries.push_back(
        SwitchedEntry{.lba = file.lba, .block = std::move(placement.file_entries[index])});
    group.entry_blocks.push_back(file.from.logical_block_number);
  }
  for (std::size_t index = 0; index < rewrites.size(); ++index) {
    const EntryRewrite& rewrite = rewrites[index];
    std::vector<std::byte> block = std::move(loaded.entries[index].block);
    put_owner(block, rewrite.owner);
    put_times(block, rewrite.times, utc_offset_minutes_);
    put_link_count(block, rewrite.link_count);
    restamp(block, utc_offset_minutes_);
    reseal(block);
    const Lba lba = loaded.entries[index].lba;
    SwitchGroup& group = groups[lba - (lba % kLogicalBlocksPerEccBlock)];
    group.entries.push_back(SwitchedEntry{.lba = lba, .block = std::move(block)});
    group.entry_blocks.push_back(rewrite.icb.logical_block_number);
  }
  return groups;
}

// 書き換える ECC ブロックを読み、書いた後の中身にする。半分以上空いた ECC ブロックは、置くときに
// 読んだものを使う。
Result<MetadataCommitter::SwitchImages> MetadataCommitter::load_overwrites(DeviceSession& session,
                                                                           Placement& placement,
                                                                           SwitchGroups& groups) {
  Result<SwitchImages> patched = patch_groups(session, groups);
  SwitchImages* images = patched.value_or_null();
  if (images == nullptr) {
    return patched;
  }
  for (const auto& [ecc, index] : placement.shared) {
    Run& run = placement.runs[index];
    const auto rewritten = images->find(run.first_lba);
    if (rewritten == images->end()) {
      images->emplace(run.first_lba, std::move(run.data));
      continue;
    }
    for (const std::uint32_t block : taken_blocks(run)) {
      const std::size_t offset = std::size_t{block - run.first_block} * kLogicalBlockSize;
      std::ranges::copy(std::span{run.data}.subspan(offset, kLogicalBlockSize),
                        std::next(rewritten->second.begin(), static_cast<std::ptrdiff_t>(offset)));
    }
    run.data = {};
  }
  return patched;
}

// 使っている ECC ブロックを上書きする。書き換える File Entry を含まないものを先に書く。
Result<void> MetadataCommitter::write_overwrites(DeviceSession& session, const Placement& placement,
                                                 const SwitchGroups& groups,
                                                 const SwitchImages& images) {
  if (images.empty()) {
    return {};
  }
  notify_switch(images);
  std::set<std::uint64_t> gaps;
  for (const auto& [ecc, index] : placement.shared) {
    if (!groups.contains(ecc * kLogicalBlocksPerEccBlock)) {
      gaps.insert(ecc);
    }
  }
  const std::uint32_t run_ecc_blocks =
      std::max<std::uint32_t>(1, session.max_transfer_blocks() / kLogicalBlocksPerEccBlock);
  std::vector<EccBatch> order = write_order(gaps, {}, run_ecc_blocks);
  order.insert(order.end(), placement.order.begin(), placement.order.end());
  for (const EccBatch& batch : order) {
    std::vector<std::byte> run;
    for (const std::uint64_t ecc : batch) {
      const std::vector<std::byte>& image = images.at(ecc * kLogicalBlocksPerEccBlock);
      run.insert(run.end(), image.begin(), image.end());
    }
    const std::optional<EccWriteFailure> failed =
        record_ecc_blocks(session, batch.front() * kLogicalBlocksPerEccBlock, run);
    if (failed.has_value()) {
      stop(failed->ecc_lba, blocks_in(placement, groups, failed->ecc_lba), failed->error);
      return failed->error;
    }
  }
  filled_ecc_blocks_ += placement.shared.size();
  return {};
}

// `ecc_lba` の ECC ブロックに書こうとした、File Entry と新しいメタデータのブロック
std::vector<std::uint32_t> MetadataCommitter::blocks_in(const Placement& placement,
                                                        const SwitchGroups& groups, Lba ecc_lba) {
  std::vector<std::uint32_t> blocks;
  const auto group = groups.find(ecc_lba);
  if (group != groups.end()) {
    blocks = group->second.entry_blocks;
  }
  const auto shared = placement.shared.find(ecc_lba / kLogicalBlocksPerEccBlock);
  if (shared != placement.shared.end()) {
    const std::vector<std::uint32_t> taken = taken_blocks(placement.runs[shared->second]);
    blocks.insert(blocks.end(), taken.begin(), taken.end());
  }
  return blocks;
}

Result<MetadataCommitter::SwitchImages> MetadataCommitter::patch_groups(DeviceSession& session,
                                                                        SwitchGroups& groups) {
  SwitchImages images;
  for (auto& [ecc_lba, group] : groups) {
    const std::vector<SwitchedEntry> entries = std::move(group.entries);
    std::vector<BlockPatch> patches;
    patches.reserve(entries.size());
    for (const SwitchedEntry& entry : entries) {
      patches.push_back(BlockPatch{.lba = entry.lba, .data = entry.block});
    }
    std::vector<std::byte>& image = images[ecc_lba];
    image.resize(kEccBlockSize);
    const Result<void> read = read_patched(session, ecc_lba, patches, image);
    const Error* unread = read.error_if_failed();
    if (unread != nullptr) {
      stop(ecc_lba, group.entry_blocks, *unread);
      return *unread;
    }
  }
  return images;
}

Result<void> MetadataCommitter::write_in_place(DeviceSession& session, Lba lba,
                                               std::span<const std::byte> data) const {
  const std::size_t blocks = data.size() / kLogicalBlockSize;
  std::size_t index = 0;
  while (index < blocks) {
    const Lba first = lba + index;
    const Lba ecc_lba = first - (first % kLogicalBlocksPerEccBlock);
    const std::size_t count =
        std::min<std::size_t>(blocks - index, ecc_lba + kLogicalBlocksPerEccBlock - first);
    std::vector<BlockPatch> patches;
    patches.reserve(count);
    for (std::size_t offset = 0; offset < count; ++offset) {
      patches.push_back(BlockPatch{
          .lba = first + offset,
          .data = data.subspan((index + offset) * kLogicalBlockSize, kLogicalBlockSize)});
    }
    const Result<void> written = write_ecc_block(session, ecc_lba, patches);
    const Error* refused = written.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
    index += count;
  }
  return {};
}

Result<void> MetadataCommitter::write_ecc_block(DeviceSession& session, Lba ecc_lba,
                                                std::span<const BlockPatch> patches) const {
  std::vector<std::byte> image(kEccBlockSize);
  Result<void> read = read_patched(session, ecc_lba, patches, image);
  if (read.error_if_failed() != nullptr) {
    return read;
  }
  notify_overwrite(std::array{EccImage{.lba = ecc_lba, .bytes = image}});
  return record_ecc_block(session, ecc_lba, image);
}

Result<void> MetadataCommitter::read_patched(DeviceSession& session, Lba ecc_lba,
                                             std::span<const BlockPatch> patches,
                                             std::span<std::byte> image) {
  Result<std::size_t> read = session.read10(ecc_lba, kLogicalBlocksPerEccBlock, image);
  if (read.value_or_null() == nullptr) {
    read = session.read10(ecc_lba, kLogicalBlocksPerEccBlock, image);
  }
  const Error* unread = read.error_if_failed();
  if (unread != nullptr) {
    return *unread;
  }
  for (const BlockPatch& patch : patches) {
    std::ranges::copy(patch.data, image.begin() + static_cast<std::ptrdiff_t>(
                                                      (patch.lba - ecc_lba) * kLogicalBlockSize));
  }
  return {};
}

std::optional<EccWriteFailure> MetadataCommitter::record_ecc_blocks(
    DeviceSession& session, Lba first_lba, std::span<const std::byte> image) {
  const std::size_t transfer =
      std::max<std::size_t>(1, session.max_transfer_blocks() / kLogicalBlocksPerEccBlock) *
      kEccBlockSize;
  for (std::size_t begin = 0; begin < image.size(); begin += transfer) {
    const std::span<const std::byte> chunk =
        image.subspan(begin, std::min(transfer, image.size() - begin));
    const Lba lba = first_lba + (begin / kLogicalBlockSize);
    if (chunk.size() > kEccBlockSize) {
      Result<void> written = session.write12(lba, chunk);
      if (written.error_if_failed() == nullptr) {
        written = session.synchronize_cache();
      }
      if (written.error_if_failed() == nullptr) {
        continue;
      }
    }
    // ECC ブロックごとに、記録し直しと読み直しの手順で書く。
    for (std::size_t offset = 0; offset < chunk.size(); offset += kEccBlockSize) {
      const Lba ecc_lba = lba + (offset / kLogicalBlockSize);
      const Result<void> recorded =
          record_ecc_block(session, ecc_lba, chunk.subspan(offset, kEccBlockSize));
      const Error* refused = recorded.error_if_failed();
      if (refused != nullptr) {
        return EccWriteFailure{.ecc_lba = ecc_lba, .error = *refused};
      }
    }
  }
  return std::nullopt;
}

Result<void> MetadataCommitter::record_ecc_block(DeviceSession& session, Lba ecc_lba,
                                                 std::span<const std::byte> image) {
  Result<void> recorded;
  for (std::uint32_t attempt = 0; attempt < 2; ++attempt) {
    recorded = session.write12(ecc_lba, image);
    if (recorded.error_if_failed() == nullptr) {
      recorded = session.synchronize_cache();
    }
    if (recorded.error_if_failed() == nullptr) {
      return recorded;
    }
  }
  // 書き込みがドライブのバッファに残っていれば、ここで記録させてから読み直す。
  static_cast<void>(session.synchronize_cache());
  std::vector<std::byte> again(kEccBlockSize);
  const Result<std::size_t> reread =
      session.read10_from_medium(ecc_lba, kLogicalBlocksPerEccBlock, again);
  if (reread.value_or_null() != nullptr && std::ranges::equal(again, image)) {
    return {};
  }
  return recorded;
}

void MetadataCommitter::stop(Lba ecc_lba, std::span<const std::uint32_t> entry_blocks,
                             const Error& error) {
  is_stopped_ = true;
  std::string message = "metadata entries in the ECC block at LBA " + std::to_string(ecc_lba) +
                        " could not be written (" + std::string(to_string(error.code)) +
                        "); recording is stopped for this mount. entries:";
  for (const std::uint32_t block : entry_blocks) {
    message += " " + std::to_string(block);
  }
  logger_.log(LogLevel::kError, std::source_location::current(), message);
}

Result<void> MetadataCommitter::extend_with_pending(DeviceSession& session) {
  if (pending_.empty()) {
    return {};
  }
  std::vector<BlockRange> added;
  added.reserve(pending_.size());
  for (const FreeSpaceSpan& span : pending_) {
    added.push_back(BlockRange{
        .first_block = static_cast<std::uint32_t>(span.first_lba - targets_.partition_start),
        .block_count = span.block_count});
  }
  Result<ExtensionPlan> planned = plan_extension(session, added, free_space_.metadata);
  const ExtensionPlan* plan = planned.value_or_null();
  if (plan == nullptr) {
    failed_to_load_ = true;
    return *planned.error_if_failed();
  }
  const Result<void> recorded = record_extension(session, *plan, free_space_.metadata);
  const Error* unrecorded = recorded.error_if_failed();
  if (unrecorded != nullptr) {
    is_stopped_ = true;
    return *unrecorded;
  }
  for (const FreeSpaceSpan& span : pending_) {
    free_space_.metadata.append_span(span);
    static_cast<void>(free_space_.metadata.allocate(
        span.block_count / kLogicalBlocksPerEccBlock, 1,
        AllocationWindow{.first_block = span.first_block,
                         .end_block = span.first_block + span.block_count,
                         .direction = AllocationDirection::kForward}));
  }
  return {};
}

Result<void> MetadataCommitter::overwrite_before_appending(DeviceSession& session,
                                                           TrackSpace& tracks,
                                                           const CommitRequest& request) {
  const Result<void> opened = open_integrity(session, request);
  const Error* unopened = opened.error_if_failed();
  if (unopened != nullptr) {
    return *unopened;
  }
  if (free_space_.should_rebuild_metadata_copy) {
    const Result<void> rebuilt = rebuild_metadata_copy(session);
    const Error* unrebuilt = rebuilt.error_if_failed();
    if (unrebuilt != nullptr) {
      return *unrebuilt;
    }
  }
  return tracks.refresh(session);
}

Result<std::vector<LogicalBlockAddress>> MetadataCommitter::record_write_once(
    DeviceSession& session, TrackSpace& tracks, const CommitRequest& request) {
  Result<Loaded> read = load(session, request);
  Loaded* loaded = read.value_or_null();
  if (loaded == nullptr) {
    failed_to_load_ = true;
    return *read.error_if_failed();
  }
  const Result<void> overwritten = overwrite_before_appending(session, tracks, request);
  const Error* unoverwritten = overwritten.error_if_failed();
  if (unoverwritten != nullptr) {
    return *unoverwritten;
  }
  std::vector<LogicalBlockAddress> locations;
  Result<Placement> placed = place_all(session, *loaded, request, locations);
  Placement* placement = placed.value_or_null();
  if (placement == nullptr) {
    return *placed.error_if_failed();
  }
  const Result<void> written = write_runs(session, *placement);
  const Error* unwritten = written.error_if_failed();
  if (unwritten != nullptr) {
    return *unwritten;
  }
  const Result<void> extended = extend_with_pending(session);
  const Error* unextended = extended.error_if_failed();
  if (unextended != nullptr) {
    return *unextended;
  }
  SwitchGroups groups = switch_groups_of(*loaded, *placement, request.entries);
  loaded->directories.clear();
  placement->runs.clear();
  const Result<SwitchImages> patched = load_overwrites(session, *placement, groups);
  const SwitchImages* images = patched.value_or_null();
  if (images == nullptr) {
    return *patched.error_if_failed();
  }
  const Result<void> switched = write_overwrites(session, *placement, groups, *images);
  const Error* unswitched = switched.error_if_failed();
  if (unswitched != nullptr) {
    return *unswitched;
  }
  closing_ = closing_values(request);
  return locations;
}

Result<std::vector<LogicalBlockAddress>> MetadataCommitter::commit_write_once(
    DeviceSession& session, TrackSpace& tracks, const CommitRequest& request) {
  const Result<void> stale = refresh_stale_tracks(session, tracks);
  const Error* unrefreshed = stale.error_if_failed();
  if (unrefreshed != nullptr) {
    return *unrefreshed;
  }
  Result<std::vector<LogicalBlockAddress>> recorded = record_write_once(session, tracks, request);
  pending_.clear();
  const Result<void> refreshed = tracks.refresh(session);
  is_track_stale_ = refreshed.error_if_failed() != nullptr;
  free_blocks_ = tracks.free_blocks();
  if (recorded.value_or_null() != nullptr) {
    notify_commit();
  }
  return recorded;
}

// 全体が空いた ECC ブロックに置いたものを書き、新しく使うブロックを Space Bitmap で使用中にする。
// 失敗しても、使っている ECC ブロックは変わっていない。
Result<void> MetadataCommitter::write_placed(DeviceSession& session, const Placement& placement,
                                             BitmapImages& bitmaps, const CommitRequest& request,
                                             const BlockCandidates& released) {
  std::vector<BlockRange> physical = request.allocated_data;
  physical.insert(physical.end(), released.physical.begin(), released.physical.end());
  Result<void> loaded = load_bitmaps(session, bitmaps, physical);
  if (loaded.error_if_failed() != nullptr) {
    failed_to_load_ = true;
    return loaded;
  }
  Result<void> written = write_fresh(session, placement);
  if (written.error_if_failed() != nullptr) {
    avoid_fresh(placement);
    return written;
  }
  return write_bitmaps(session, bitmaps, request.allocated_data);
}

Result<std::vector<LogicalBlockAddress>> MetadataCommitter::commit(DeviceSession& session,
                                                                   const CommitRequest& request) {
  failed_to_load_ = false;
  if (is_stopped_) {
    return failure(ErrorCode::kReadOnly, "recording was stopped for this mount");
  }
  const Result<void> recovered = write_recovery(session);
  const Error* unrecovered = recovered.error_if_failed();
  if (unrecovered != nullptr) {
    return *unrecovered;
  }
  if (tracks_.has_value()) {
    return commit_write_once(session, *tracks_, request);
  }
  Result<Loaded> read = load(session, request);
  Loaded* loaded = read.value_or_null();
  if (loaded == nullptr) {
    failed_to_load_ = true;
    return *read.error_if_failed();
  }
  const Result<void> opened = open_integrity(session, request);
  const Error* unopened = opened.error_if_failed();
  if (unopened != nullptr) {
    return *unopened;
  }
  const Result<void> rebuilt = rebuild_metadata_copy(session);
  const Error* unrebuilt = rebuilt.error_if_failed();
  if (unrebuilt != nullptr) {
    return *unrebuilt;
  }

  std::vector<LogicalBlockAddress> locations;
  Result<Placement> placed = place_all(session, *loaded, request, locations);
  Placement* placement = placed.value_or_null();
  if (placement == nullptr) {
    return *placed.error_if_failed();
  }
  const Result<void> extended = extend_metadata_file(session, *placement);
  const Error* unextended = extended.error_if_failed();
  if (unextended != nullptr) {
    return *unextended;
  }

  // 書く中身を、書き始める前にすべて作る。
  const BlockCandidates released = released_by(*loaded, *placement, request);
  const BlockCandidates orphans = orphaned_blocks(*loaded, request);
  SwitchGroups groups = switch_groups_of(*loaded, *placement, request.entries);
  loaded->directories.clear();
  Result<SwitchImages> patched = load_overwrites(session, *placement, groups);
  const SwitchImages* images = patched.value_or_null();
  if (images == nullptr) {
    discard(*placement);
    return *patched.error_if_failed();
  }
  BitmapImages bitmaps;
  const Result<void> prepared = write_placed(session, *placement, bitmaps, request, released);
  const Error* unprepared = prepared.error_if_failed();
  if (unprepared != nullptr) {
    discard(*placement);
    return *unprepared;
  }

  add_candidates(released);
  add_candidates(orphans);
  const Result<void> switched = write_overwrites(session, *placement, groups, *images);
  const Error* unswitched = switched.error_if_failed();
  if (unswitched != nullptr) {
    return *unswitched;
  }

  release(released);
  const Result<void> finished = write_bitmaps(session, bitmaps, released.physical);
  const Error* unfinished = finished.error_if_failed();
  if (unfinished == nullptr) {
    closing_ = closing_values(request);
    notify_commit();
    return locations;
  }
  if (observer_ != nullptr) {
    observer_->after_incomplete_commit();
  }
  if (logger_.enabled(LogLevel::kWarn)) {
    logger_.log(LogLevel::kWarn, std::source_location::current(),
                "the space bitmaps were not updated after switching: " +
                    std::string(to_string(unfinished->code)));
  }
  return locations;
}

}  // namespace rurifs
