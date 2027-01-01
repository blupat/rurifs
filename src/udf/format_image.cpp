#include "rurifs/udf/format_image.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/file_mode.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/descriptor_writer.hpp"
#include "rurifs/udf/format_support.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "rurifs/udf/xattr_space.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kBlocksPerCluster = kLogicalBlocksPerEccBlock;
constexpr std::uint64_t kMainVdsLba = 32;
constexpr std::uint64_t kIntegrityLba = 64;
constexpr std::uint64_t kAnchorLba = 256;
constexpr std::uint64_t kVdsBlocks = 16;
constexpr std::uint64_t kIntegrityBlocks = 4;
constexpr std::uint64_t kHeadBlocks = 288;
constexpr std::uint64_t kVolumeRecognitionLba = 16;
constexpr std::uint64_t kReserveVdsFromEnd = 32;
constexpr std::uint64_t kAnchorFromEnd = 257;

constexpr std::uint16_t kSerialNumber = 0;
constexpr std::uint16_t kMinimumReadRevision = 0x0250;
constexpr std::uint16_t kPartitionNumber = 0;
constexpr PartitionRef kMetadataReference = 1;
constexpr std::uint32_t kFileSetBlock = 0;
constexpr std::uint32_t kRootBlock = 1;
constexpr std::uint32_t kReservedMetadataBlocks = 2;
constexpr std::uint32_t kAllocationUnit = 32;

constexpr std::uint8_t kOsClassUnix = 4;
constexpr std::uint8_t kOsIdentifierLinux = 5;
constexpr std::string_view kDomainIdentifier = "*OSTA UDF Compliant";
constexpr std::string_view kLvInfoIdentifier = "*UDF LV Info";
constexpr std::string_view kPartitionContents = "+NSR03";
constexpr std::string_view kVolumeName = "RURIFS";
constexpr std::string_view kLogicalVolumePrefix = "RURIFS_";
constexpr std::string_view kVolumeSetTag = "rurifs";

constexpr std::size_t kVolumeSetIdentifierSize = 128;
constexpr std::uint8_t kCompressionId8 = 8;
constexpr std::string_view kHexDigits = "0123456789abcdef";
constexpr std::size_t kTimeHexDigits = 8;
constexpr std::size_t kShortRandomBytes = 4;

constexpr std::uint16_t kStrategyType4 = 4;
constexpr std::uint8_t kFileTypeDirectory = 4;
constexpr std::uint8_t kFileTypeMetadata = 250;
constexpr std::uint8_t kFileTypeMetadataMirror = 251;
constexpr std::uint8_t kFileTypeMetadataBitmap = 252;
constexpr std::uint16_t kIcbFlagsEmbedded = 3;
constexpr std::uint32_t kUnspecifiedId = 0xFFFFFFFF;
constexpr std::uint32_t kUnknownFreeBlocks = 0xFFFFFFFF;
constexpr std::uint32_t kRootMode = 0755;
constexpr std::uint64_t kNextUniqueId = 16;

constexpr std::size_t kSpaceBitmapHeaderBytes = SpaceBitmapDescriptor::kHeaderSize;
constexpr std::size_t kBitsPerByte = 8;
constexpr std::byte kAllFree{0xFF};
constexpr std::byte kFirstTwoBlocksUsed{0xFC};
constexpr std::uint32_t kPartitionFlagAllocated = 1;
constexpr std::uint16_t kTimestampUtc = 0x1000;

void append_hex(std::string& text, std::span<const std::byte> bytes) {
  for (const std::byte value : bytes) {
    text.push_back(kHexDigits[std::to_integer<std::size_t>(value) >> 4U]);
    text.push_back(kHexDigits[std::to_integer<std::size_t>(value) & 0xFU]);
  }
}

void append_time_hex(std::string& text, std::uint32_t time) {
  for (std::size_t digit = 0; digit < kTimeHexDigits; ++digit) {
    text.push_back(kHexDigits[(time >> (28U - (digit * 4U))) & 0xFU]);
  }
}

EntityId entity_of(std::string_view name) {
  EntityId id;
  std::ranges::copy(name, id.identifier.begin());
  return id;
}

EntityId implementation_entity() {
  EntityId id = entity_of(kRurifsImplementationIdentifier);
  id.suffix[0] = kOsClassUnix;
  id.suffix[1] = kOsIdentifierLinux;
  return id;
}

EntityId revision_entity(std::string_view name, std::uint16_t revision) {
  EntityId id = entity_of(name);
  id.suffix[0] = static_cast<std::uint8_t>(revision & 0xFFU);
  id.suffix[1] = static_cast<std::uint8_t>(revision >> 8U);
  return id;
}

EntityId udf_entity(std::string_view name, std::uint16_t revision) {
  EntityId id = revision_entity(name, revision);
  id.suffix[2] = kOsClassUnix;
  id.suffix[3] = kOsIdentifierLinux;
  return id;
}

DescriptorTag tag_at(std::uint64_t location) {
  return DescriptorTag{.identifier = 0,
                       .descriptor_version = 0,
                       .serial_number = kSerialNumber,
                       .descriptor_crc = 0,
                       .descriptor_crc_length = 0,
                       .tag_location = static_cast<std::uint32_t>(location)};
}

std::uint32_t bytes_of_blocks(std::uint64_t blocks) noexcept {
  return static_cast<std::uint32_t>(blocks * kLogicalBlockSize);
}

Lba lba_of_block(std::uint32_t block) noexcept { return kPartitionStart + block; }

class RegionWriter {
 public:
  void open(Lba start, std::uint64_t blocks) {
    regions_.push_back(FormatRegion{.start = start,
                                    .data = std::vector<std::byte>(blocks * kLogicalBlockSize),
                                    .sync_after = false});
  }

  void sync() { regions_.back().sync_after = true; }

  void place(Lba lba, const std::vector<std::byte>& bytes) {
    const std::size_t offset = (lba - regions_.back().start) * kLogicalBlockSize;
    std::ranges::copy(bytes, regions_.back().data.begin() + static_cast<std::ptrdiff_t>(offset));
  }

  void place(Lba lba, const Result<std::vector<std::byte>>& written) { place(lba, take(written)); }

  [[nodiscard]] std::vector<std::byte> take(const Result<std::vector<std::byte>>& written) {
    const std::vector<std::byte>* bytes = written.value_or_null();
    if (bytes == nullptr) {
      status_ = *written.error_if_failed();
      return {};
    }
    return *bytes;
  }

  [[nodiscard]] Result<std::vector<FormatRegion>> finish() {
    const Error* failure = status_.error_if_failed();
    if (failure != nullptr) {
      return *failure;
    }
    return std::move(regions_);
  }

 private:
  std::vector<FormatRegion> regions_;
  Result<void> status_;
};

class FormatImage {
 public:
  FormatImage(const DiscLayout& layout, const FormatIdentity& identity) noexcept
      : layout_(layout), identity_(identity) {}

  [[nodiscard]] Result<std::vector<FormatRegion>> build_bd_r() {
    place_tail();
    regions_.open(0, kHeadBlocks);
    place_volume_recognition();
    place_head();
    regions_.sync();
    regions_.open(layout_.metadata_start, 3 * kBlocksPerCluster);
    place_metadata_entries();
    place_file_set_and_root();
    regions_.sync();
    return regions_.finish();
  }

  [[nodiscard]] Result<std::vector<FormatRegion>> build_bd_re() {
    regions_.open(0, kBlocksPerCluster);
    regions_.sync();
    place_space_bitmap();
    regions_.open(lba_of_block(layout_.metadata_file_block), kBlocksPerCluster);
    place_metadata_file(layout_.metadata_file_block, kFileTypeMetadata);
    place_metadata_bitmap_entry();
    regions_.open(lba_of_block(layout_.metadata_bitmap_sbd_block), kBlocksPerCluster);
    place_metadata_bitmap();
    regions_.open(lba_of_block(layout_.metadata_extent_block), kBlocksPerCluster);
    place_file_set_and_root();
    regions_.open(lba_of_block(layout_.metadata_mirror_block), kBlocksPerCluster);
    place_metadata_file(layout_.metadata_mirror_block, kFileTypeMetadataMirror);
    place_tail();
    regions_.open(kMainVdsLba, kHeadBlocks - kMainVdsLba);
    place_head();
    regions_.sync();
    regions_.open(0, kBlocksPerCluster);
    place_volume_recognition();
    regions_.sync();
    return regions_.finish();
  }

 private:
  void place_volume_recognition() {
    regions_.place(kVolumeRecognitionLba,
                   DescriptorWriter::write_volume_structure(VolumeStructureId::kBea01));
    regions_.place(kVolumeRecognitionLba + 1,
                   DescriptorWriter::write_volume_structure(VolumeStructureId::kNsr03));
    regions_.place(kVolumeRecognitionLba + 2,
                   DescriptorWriter::write_volume_structure(VolumeStructureId::kTea01));
  }

  void place_head() {
    place_volume_descriptors(kMainVdsLba);
    place_integrity();
    place_anchor(kAnchorLba);
  }

  void place_tail() {
    regions_.open(layout_.total_blocks - kTailBlocks, kTailBlocks);
    place_anchor(layout_.total_blocks - kAnchorFromEnd);
    place_volume_descriptors(layout_.total_blocks - kReserveVdsFromEnd);
    place_anchor(layout_.total_blocks - 1);
  }

  void place_anchor(Lba lba) {
    AnchorVolumeDescriptorPointer anchor{tag_at(lba)};
    anchor.main_vds = ExtentAd{.length = bytes_of_blocks(kVdsBlocks),
                               .location = static_cast<std::uint32_t>(kMainVdsLba)};
    anchor.reserve_vds =
        ExtentAd{.length = bytes_of_blocks(kVdsBlocks),
                 .location = static_cast<std::uint32_t>(layout_.total_blocks - kReserveVdsFromEnd)};
    regions_.place(lba, DescriptorWriter::write(anchor));
  }

  void place_volume_descriptors(Lba start) {
    place_primary(start);
    place_partition(start + 1);
    place_logical_volume(start + 2);
    place_unallocated_space(start + 3);
    place_implementation_use(start + 4);
    regions_.place(start + 5, DescriptorWriter::write(TerminatingDescriptor{tag_at(start + 5)}));
  }

  void place_primary(Lba lba) {
    PrimaryVolumeDescriptor primary{tag_at(lba)};
    primary.volume_descriptor_sequence_number = 1;
    primary.volume_identifier = std::string{kVolumeName};
    primary.volume_sequence_number = 1;
    primary.maximum_volume_sequence_number = 1;
    primary.volume_set_identifier =
        make_volume_set_identifier(identity_.volume_set_time, identity_.random);
    primary.application_id = implementation_entity();
    primary.recording_time = identity_.recording_time;
    primary.implementation_id = implementation_entity();
    regions_.place(lba, DescriptorWriter::write(primary));
  }

  void place_partition(Lba lba) {
    PartitionDescriptor partition{tag_at(lba)};
    partition.volume_descriptor_sequence_number = 2;
    partition.partition_flags = kPartitionFlagAllocated;
    partition.partition_number = kPartitionNumber;
    partition.partition_contents = entity_of(kPartitionContents);
    fill_partition_header(partition);
    partition.access_type = layout_.access_type;
    partition.starting_location = static_cast<std::uint32_t>(kPartitionStart);
    partition.length = layout_.partition_blocks;
    partition.implementation_id = implementation_entity();
    regions_.place(lba, DescriptorWriter::write(partition));
  }

  void fill_partition_header(PartitionDescriptor& partition) const {
    constexpr std::size_t kUnallocatedSpaceBitmapOffset = 8;
    if (layout_.space_bitmap_blocks == 0) {
      return;
    }
    const std::vector<std::byte> bitmap = DescriptorWriter::write_short_ad(
        static_cast<std::uint32_t>(kSpaceBitmapHeaderBytes +
                                   (layout_.partition_blocks / kBitsPerByte)),
        0);
    std::ranges::transform(bitmap,
                           partition.partition_contents_use.begin() + kUnallocatedSpaceBitmapOffset,
                           [](std::byte value) { return std::to_integer<std::uint8_t>(value); });
  }

  void place_logical_volume(Lba lba) {
    LogicalVolumeDescriptor volume{tag_at(lba)};
    volume.volume_descriptor_sequence_number = 3;
    volume.logical_volume_identifier = logical_volume_identifier();
    volume.logical_block_size = kLogicalBlockSize;
    volume.domain_id = revision_entity(kDomainIdentifier, layout_.udf_revision);
    volume.file_set_location = LogicalBlockAddress{
        .logical_block_number = kFileSetBlock, .partition_reference_number = kMetadataReference};
    volume.implementation_id = implementation_entity();
    volume.integrity_sequence = ExtentAd{.length = bytes_of_blocks(kIntegrityBlocks),
                                         .location = static_cast<std::uint32_t>(kIntegrityLba)};
    PartitionMapRecord physical;
    physical.type = 1;
    physical.volume_sequence_number = 1;
    physical.partition_number = kPartitionNumber;
    PartitionMapRecord metadata;
    metadata.type = 2;
    metadata.partition_type_id = udf_entity(kMetadataPartitionIdentifier, layout_.udf_revision);
    metadata.volume_sequence_number = 1;
    metadata.partition_number = kPartitionNumber;
    metadata.metadata_file_location = layout_.metadata_file_block;
    metadata.metadata_mirror_file_location = layout_.metadata_mirror_block;
    metadata.metadata_bitmap_file_location = layout_.metadata_bitmap_block;
    metadata.metadata_allocation_unit_size = kAllocationUnit;
    metadata.metadata_alignment_unit_size = kAllocationUnit;
    metadata.metadata_duplicate_flag = false;
    volume.partition_maps = {physical, metadata};
    regions_.place(lba, DescriptorWriter::write(volume));
  }

  void place_unallocated_space(Lba lba) {
    UnallocatedSpaceDescriptor space{tag_at(lba)};
    space.volume_descriptor_sequence_number = 4;
    if (layout_.media == MediaType::kBdRe) {
      const std::uint64_t total = layout_.total_blocks;
      add_free_extent(space, 19, 32);
      add_free_extent(space, 48, 64);
      add_free_extent(space, 68, kAnchorLba);
      add_free_extent(space, kAnchorLba + 1, kPartitionStart);
      add_free_extent(space, total - kTailBlocks, total - kAnchorFromEnd);
      add_free_extent(space, total - kAnchorFromEnd + 1, total - kReserveVdsFromEnd);
      add_free_extent(space, total - kReserveVdsFromEnd + kVdsBlocks, total - 1);
    }
    regions_.place(lba, DescriptorWriter::write(space));
  }

  static void add_free_extent(UnallocatedSpaceDescriptor& space, Lba first, Lba end) {
    space.allocation_descriptors.push_back(ExtentAd{.length = bytes_of_blocks(end - first),
                                                    .location = static_cast<std::uint32_t>(first)});
  }

  void place_implementation_use(Lba lba) {
    ImplementationUseVolumeDescriptor use{tag_at(lba)};
    use.volume_descriptor_sequence_number = 5;
    use.implementation_id = udf_entity(kLvInfoIdentifier, layout_.udf_revision);
    use.logical_volume_identifier = logical_volume_identifier();
    use.lv_info_implementation_id = implementation_entity();
    regions_.place(lba, DescriptorWriter::write(use));
  }

  [[nodiscard]] std::uint32_t free_blocks_in_partition() const noexcept {
    return layout_.partition_blocks - layout_.metadata_extent_block -
           layout_.metadata_extent_blocks - static_cast<std::uint32_t>(kBlocksPerCluster);
  }

  [[nodiscard]] std::vector<std::uint32_t> free_space_table() const {
    if (layout_.media == MediaType::kBdR) {
      return {kUnknownFreeBlocks, kUnknownFreeBlocks};
    }
    return {free_blocks_in_partition(), layout_.metadata_extent_blocks - kReservedMetadataBlocks};
  }

  [[nodiscard]] std::string logical_volume_identifier() const {
    std::string text{kLogicalVolumePrefix};
    append_time_hex(text, identity_.volume_set_time);
    return text;
  }

  void place_integrity() {
    LogicalVolumeIntegrityDescriptor integrity{tag_at(kIntegrityLba)};
    integrity.recording_time = identity_.recording_time;
    integrity.integrity_type = LogicalVolumeIntegrityDescriptor::kIntegrityTypeClose;
    integrity.next_unique_id = kNextUniqueId;
    integrity.free_space_table = free_space_table();
    integrity.size_table = {layout_.partition_blocks, layout_.metadata_extent_blocks};
    integrity.has_implementation_use = true;
    integrity.implementation_id = implementation_entity();
    integrity.file_count = 0;
    integrity.directory_count = 1;
    integrity.minimum_read_revision = kMinimumReadRevision;
    integrity.minimum_write_revision = layout_.udf_revision;
    integrity.maximum_write_revision = layout_.udf_revision;
    regions_.place(kIntegrityLba, DescriptorWriter::write(integrity));
    regions_.place(kIntegrityLba + 1,
                   DescriptorWriter::write(TerminatingDescriptor{tag_at(kIntegrityLba + 1)}));
  }

  [[nodiscard]] ExtendedFileEntry system_entry(std::uint32_t block, std::uint8_t file_type,
                                               std::uint32_t extent_block,
                                               std::uint32_t information_bytes) const {
    ExtendedFileEntry entry{tag_at(block)};
    fill_common(entry, file_type);
    entry.information_length = information_bytes;
    entry.object_size = information_bytes;
    entry.logical_blocks_recorded = (information_bytes + kLogicalBlockSize - 1) / kLogicalBlockSize;
    entry.allocation_descriptors_or_embedded_data =
        DescriptorWriter::write_short_ad(information_bytes, extent_block);
    return entry;
  }

  void fill_common(ExtendedFileEntry& entry, std::uint8_t file_type) const {
    entry.icb_tag.strategy_type = kStrategyType4;
    entry.icb_tag.maximum_number_of_entries = 1;
    entry.icb_tag.file_type = file_type;
    entry.uid = kUnspecifiedId;
    entry.gid = kUnspecifiedId;
    entry.access_time = identity_.recording_time;
    entry.modification_time = identity_.recording_time;
    entry.creation_time = identity_.recording_time;
    entry.attribute_time = identity_.recording_time;
    entry.implementation_id = implementation_entity();
  }

  void place_metadata_file(std::uint32_t block, std::uint8_t file_type) {
    regions_.place(lba_of_block(block), DescriptorWriter::write(metadata_entry(block, file_type)));
  }

  // Metadata File か Mirror の Extended File Entry。Extended Attributes 欄に識別鍵を持つ
  [[nodiscard]] ExtendedFileEntry metadata_entry(std::uint32_t block,
                                                 std::uint8_t file_type) const {
    ExtendedFileEntry entry = system_entry(block, file_type, layout_.metadata_extent_block,
                                           bytes_of_blocks(layout_.metadata_extent_blocks));
    std::vector<std::byte> space = journal_key_space(identity_.journal_key);
    stamp_attribute_header(space, block);
    entry.length_of_extended_attributes = static_cast<std::uint32_t>(space.size());
    entry.extended_attributes = std::move(space);
    return entry;
  }

  void place_metadata_entries() {
    place_metadata_file(layout_.metadata_file_block, kFileTypeMetadata);
    place_metadata_file(layout_.metadata_mirror_block, kFileTypeMetadataMirror);
  }

  [[nodiscard]] std::size_t metadata_bitmap_bytes() const noexcept {
    return layout_.metadata_extent_blocks / kBitsPerByte;
  }

  void place_metadata_bitmap_entry() {
    regions_.place(
        lba_of_block(layout_.metadata_bitmap_block),
        DescriptorWriter::write(system_entry(
            layout_.metadata_bitmap_block, kFileTypeMetadataBitmap,
            layout_.metadata_bitmap_sbd_block,
            static_cast<std::uint32_t>(kSpaceBitmapHeaderBytes + metadata_bitmap_bytes()))));
  }

  void place_metadata_bitmap() {
    SpaceBitmapDescriptor bitmap{tag_at(layout_.metadata_bitmap_sbd_block)};
    bitmap.number_of_bits = layout_.metadata_extent_blocks;
    bitmap.bitmap.assign(metadata_bitmap_bytes(), kAllFree);
    bitmap.bitmap.front() = kFirstTwoBlocksUsed;
    regions_.place(lba_of_block(layout_.metadata_bitmap_sbd_block),
                   DescriptorWriter::write(bitmap));
  }

  void place_space_bitmap() {
    regions_.open(kPartitionStart, layout_.space_bitmap_blocks);
    SpaceBitmapDescriptor bitmap{tag_at(0)};
    bitmap.number_of_bits = layout_.partition_blocks;
    bitmap.bitmap.assign(layout_.partition_blocks / kBitsPerByte, kAllFree);
    const std::size_t managed_bytes =
        (layout_.metadata_extent_block + layout_.metadata_extent_blocks) / kBitsPerByte;
    std::fill_n(bitmap.bitmap.begin(), managed_bytes, std::byte{0});
    std::fill_n(bitmap.bitmap.end() - static_cast<std::ptrdiff_t>(kBlocksPerCluster / kBitsPerByte),
                kBlocksPerCluster / kBitsPerByte, std::byte{0});
    regions_.place(kPartitionStart, DescriptorWriter::write(bitmap));
  }

  void place_file_set_and_root() {
    const Lba first = lba_of_block(layout_.metadata_extent_block);
    const LogicalBlockAddress root{.logical_block_number = kRootBlock,
                                   .partition_reference_number = kMetadataReference};
    FileSetDescriptor file_set{tag_at(kFileSetBlock)};
    file_set.recording_time = identity_.recording_time;
    file_set.logical_volume_identifier = logical_volume_identifier();
    file_set.file_set_identifier = std::string{kVolumeName};
    file_set.domain_id = revision_entity(kDomainIdentifier, layout_.udf_revision);
    file_set.root_directory_icb = root;
    regions_.place(first, DescriptorWriter::write(file_set));

    FileIdentifierDescriptor parent{tag_at(kRootBlock)};
    parent.file_version_number = 1;
    parent.file_characteristics = FileIdentifierDescriptor::kCharacteristicDirectory |
                                  FileIdentifierDescriptor::kCharacteristicParent;
    parent.icb = root;
    const std::vector<std::byte> content = regions_.take(DescriptorWriter::write(parent));

    ExtendedFileEntry entry{tag_at(kRootBlock)};
    fill_common(entry, kFileTypeDirectory);
    entry.file_link_count = 1;
    entry.permissions = udf_permissions_of(kRootMode);
    entry.icb_tag.flags = kIcbFlagsEmbedded;
    entry.information_length = content.size();
    entry.object_size = content.size();
    entry.allocation_descriptors_or_embedded_data = content;
    regions_.place(first + 1, DescriptorWriter::write(entry));
  }

  const DiscLayout& layout_;
  const FormatIdentity& identity_;
  RegionWriter regions_;
};

}  // namespace

Result<FormatIdentity> make_format_identity(const std::filesystem::path& random_source) {
  using std::chrono::floor;
  const std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
  const auto day = floor<std::chrono::days>(now);
  const std::chrono::year_month_day date{day};
  const std::chrono::hh_mm_ss time{floor<std::chrono::seconds>(now - day)};

  FormatIdentity identity;
  identity.recording_time =
      Timestamp{.type_and_timezone = kTimestampUtc,
                .year = static_cast<std::int16_t>(static_cast<int>(date.year())),
                .month = static_cast<std::uint8_t>(static_cast<unsigned int>(date.month())),
                .day = static_cast<std::uint8_t>(static_cast<unsigned int>(date.day())),
                .hour = static_cast<std::uint8_t>(time.hours().count()),
                .minute = static_cast<std::uint8_t>(time.minutes().count()),
                .second = static_cast<std::uint8_t>(time.seconds().count()),
                .centiseconds = 0,
                .hundreds_of_microseconds = 0,
                .microseconds = 0};
  identity.volume_set_time = static_cast<std::uint32_t>(
      std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count());
  std::ifstream source(random_source, std::ios::binary);
  std::array<char, kFormatRandomBytes + kJournalKeyBytes> random{};
  source.read(random.data(), static_cast<std::streamsize>(random.size()));
  if (!source) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "cannot read random bytes from " + random_source.string()};
  }
  const std::span<const std::byte> bytes = std::as_bytes(std::span{random});
  std::ranges::copy(bytes.first(kFormatRandomBytes), identity.random.begin());
  std::ranges::copy(bytes.subspan(kFormatRandomBytes), identity.journal_key.begin());
  return identity;
}

std::vector<std::byte> make_volume_set_identifier(
    std::uint32_t time, std::span<const std::byte, kFormatRandomBytes> random) {
  std::string text;
  append_time_hex(text, time);
  append_hex(text, random.first<kShortRandomBytes>());
  text += kVolumeSetTag;
  append_hex(text, random.subspan<kShortRandomBytes>());

  std::vector<std::byte> field(kVolumeSetIdentifierSize, std::byte{0});
  field[0] = static_cast<std::byte>(kCompressionId8);
  std::ranges::copy(std::as_bytes(std::span{text}), field.begin() + 1);
  field.back() = static_cast<std::byte>(text.size() + 1);
  return field;
}

Result<std::vector<FormatRegion>> build_format_regions(const DiscLayout& layout,
                                                       const FormatIdentity& identity) {
  FormatImage image{layout, identity};
  return layout.media == MediaType::kBdR ? image.build_bd_r() : image.build_bd_re();
}

}  // namespace rurifs
