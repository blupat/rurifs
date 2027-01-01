#include "rurifs/udf/format_support.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/udf/descriptor.hpp"

namespace rurifs {

namespace {

// UDF が定める Domain Identifier。
constexpr std::string_view kOstaDomainIdentifier = "*OSTA UDF Compliant";

[[nodiscard]] bool is_nsr(const VolumeRecognitionEntry& entry) noexcept {
  if (entry.identifier == "NSR02") {
    return true;
  }
  return entry.identifier == "NSR03";
}

constexpr std::size_t kDomainFlagsIndex = 2;
constexpr std::uint8_t kWriteProtectFlags = 0x03;
constexpr std::uint32_t kAccessTypeOverwritable = 4;
constexpr std::uint32_t kAccessTypePseudoOverwritable = 0;
constexpr std::uint16_t kRewritableWriteRevision = 0x0250;
constexpr std::uint16_t kWriteOnceWriteRevision = 0x0260;

[[nodiscard]] bool is_write_protected(const EntityId& domain) noexcept {
  return (domain.suffix[kDomainFlagsIndex] & kWriteProtectFlags) != 0;
}

[[nodiscard]] bool has_space_bitmap_only(const PartitionEntry& entry) noexcept {
  if (entry.kind != PartitionMapKind::kPhysical) {
    return true;
  }
  return entry.has_unallocated_space_bitmap && !entry.has_unallocated_space_table;
}

[[nodiscard]] bool has_metadata_bitmap(const PartitionEntry& entry) noexcept {
  if (entry.kind != PartitionMapKind::kMetadata) {
    return true;
  }
  return entry.metadata_payload.has_value() &&
         entry.metadata_payload->metadata_bitmap_file_icb.has_value();
}

[[nodiscard]] bool has_space_structure(const PartitionEntry& entry) noexcept {
  if (entry.has_unallocated_space_bitmap || entry.has_unallocated_space_table) {
    return true;
  }
  return entry.metadata_payload.has_value() &&
         entry.metadata_payload->metadata_bitmap_file_icb.has_value();
}

[[nodiscard]] WriteSupport classify_rewritable_partitions(
    const std::vector<PartitionEntry>& partitions) noexcept {
  if (!std::ranges::all_of(partitions, [](const PartitionEntry& entry) noexcept {
        return entry.access_type == kAccessTypeOverwritable;
      })) {
    return WriteSupport::kNotOverwritable;
  }
  if (!std::ranges::all_of(partitions, has_space_bitmap_only)) {
    return WriteSupport::kNoUnallocatedSpaceBitmap;
  }
  if (!std::ranges::all_of(partitions, has_metadata_bitmap)) {
    return WriteSupport::kNoMetadataBitmap;
  }
  return WriteSupport::kWritable;
}

[[nodiscard]] WriteSupport classify_write_once_partitions(
    const std::vector<PartitionEntry>& partitions) noexcept {
  if (!std::ranges::all_of(partitions, [](const PartitionEntry& entry) noexcept {
        return entry.access_type == kAccessTypePseudoOverwritable;
      })) {
    return WriteSupport::kNotOverwritable;
  }
  if (std::ranges::any_of(partitions, has_space_structure)) {
    return WriteSupport::kUnmaintainedSpaceStructure;
  }
  return WriteSupport::kWritable;
}

[[nodiscard]] bool has_partition_kind(const std::vector<PartitionEntry>& partitions,
                                      PartitionMapKind kind) noexcept {
  return std::ranges::any_of(
      partitions, [kind](const PartitionEntry& entry) noexcept { return entry.kind == kind; });
}

}  // namespace

std::string_view to_string(FormatSupport support) noexcept {
  switch (support) {
    case FormatSupport::kSupported:
      return "supported";
    case FormatSupport::kUnsupportedMedia:
      return "not a Blu-ray disc";
    case FormatSupport::kBlankMedium:
      return "blank medium";
    case FormatSupport::kNotUdf:
      return "not a UDF volume";
    case FormatSupport::kNoAnchor:
      return "no anchor volume descriptor pointer";
    case FormatSupport::kForeignDomain:
      return "foreign UDF domain identifier";
    case FormatSupport::kVirtualPartition:
      return "virtual partition map (write-once UDF)";
    case FormatSupport::kSparablePartition:
      return "sparable partition map (sparing table)";
    case FormatSupport::kNoMetadataPartition:
      return "no metadata partition map";
  }
  return "unknown";
}

FormatSupport classify_format(const VolumeLayout& layout, const MediaInfo& media) {
  if (is_unsupported_media(media.type)) {
    return FormatSupport::kUnsupportedMedia;
  }
  if (media.status == DiscStatus::kEmpty) {
    return FormatSupport::kBlankMedium;
  }
  if (!std::ranges::any_of(layout.volume_recognition, is_nsr)) {
    return FormatSupport::kNotUdf;
  }
  if (layout.anchors.empty()) {
    return FormatSupport::kNoAnchor;
  }
  if (layout.domain_id.identifier_string() != kOstaDomainIdentifier) {
    return FormatSupport::kForeignDomain;
  }
  if (has_partition_kind(layout.partitions, PartitionMapKind::kVirtual)) {
    return FormatSupport::kVirtualPartition;
  }
  if (has_partition_kind(layout.partitions, PartitionMapKind::kSparable)) {
    return FormatSupport::kSparablePartition;
  }
  if (!has_partition_kind(layout.partitions, PartitionMapKind::kMetadata)) {
    return FormatSupport::kNoMetadataPartition;
  }
  return FormatSupport::kSupported;
}

namespace {

bool has_duplicated_metadata(const PartitionEntry& entry) noexcept {
  return entry.metadata_payload.has_value() && entry.metadata_payload->duplicate_metadata_flag;
}

bool is_rurifs(const EntityId& id) noexcept {
  EntityId expected;
  std::ranges::copy(kRurifsImplementationIdentifier, expected.identifier.begin());
  return id.identifier == expected.identifier;
}

bool is_integrity_usable(const LvidState& integrity) noexcept {
  if (integrity.integrity_type == LogicalVolumeIntegrityDescriptor::kIntegrityTypeClose) {
    return true;
  }
  return is_left_open_by_rurifs(integrity);
}

WriteSupport classify_write_medium(const MediaInfo& media, const WriteFeatures& drive) noexcept {
  if (media.type == MediaType::kBdR && media.status == DiscStatus::kFinalized) {
    return WriteSupport::kFinalizedDisc;
  }
  if (media.type != MediaType::kBdRe && !media.has_pseudo_overwrite) {
    return WriteSupport::kUnsupportedWriteMedium;
  }
  if (!drive.can_write) {
    return WriteSupport::kDriveCannotWrite;
  }
  return WriteSupport::kWritable;
}

bool is_integrity_updatable(const LvidState& integrity, std::size_t partition_count) noexcept {
  return integrity.number_of_partitions >= partition_count && integrity.has_implementation_use;
}

}  // namespace

bool is_left_open_by_rurifs(const LvidState& integrity) noexcept {
  return integrity.integrity_type != LogicalVolumeIntegrityDescriptor::kIntegrityTypeClose &&
         is_rurifs(integrity.implementation_id);
}

std::string_view to_string(WriteSupport support) noexcept {
  switch (support) {
    case WriteSupport::kWritable:
      return "writable";
    case WriteSupport::kFinalizedDisc:
      return "the BD-R is finalized";
    case WriteSupport::kUnsupportedWriteMedium:
      return "writing is supported only on BD-RE and BD-R formatted for pseudo overwrite";
    case WriteSupport::kDriveCannotWrite:
      return "the drive cannot write the disc";
    case WriteSupport::kWriteProtected:
      return "the volume or the file set is write-protected";
    case WriteSupport::kIntegrityNotClosed:
      return "the logical volume integrity descriptor is not closed";
    case WriteSupport::kNewerWriteRevision:
      return "the volume requires a newer UDF revision to write";
    case WriteSupport::kIntegrityNotUpdatable:
      return "the logical volume integrity descriptor cannot be updated";
    case WriteSupport::kNotOverwritable:
      return "a partition has an access type rurifs cannot write on this medium";
    case WriteSupport::kNoUnallocatedSpaceBitmap:
      return "the partition has no unallocated space bitmap, or has an unallocated space table";
    case WriteSupport::kNoMetadataBitmap:
      return "the metadata partition has no metadata bitmap file";
    case WriteSupport::kUnmaintainedSpaceStructure:
      return "the volume has space bitmaps or tables rurifs does not maintain on BD-R";
    case WriteSupport::kDuplicatedMetadata:
      return "the metadata mirror file is a separate copy";
    case WriteSupport::kUniqueIdMapping:
      return "the volume has a unique id mapping data stream";
    case WriteSupport::kNamedStreams:
      return "a file or a directory has named streams";
  }
  return "unknown";
}

WriteSupport classify_write_support(const VolumeLayout& layout, const MediaInfo& media,
                                    const EntityId& file_set_domain, const TreeWriteFacts& tree,
                                    const WriteFeatures& drive) {
  const WriteSupport medium = classify_write_medium(media, drive);
  if (medium != WriteSupport::kWritable) {
    return medium;
  }
  const bool is_rewritable = media.type == MediaType::kBdRe;
  if (is_write_protected(layout.domain_id) || is_write_protected(file_set_domain)) {
    return WriteSupport::kWriteProtected;
  }
  if (!layout.integrity.has_value() || !is_integrity_usable(*layout.integrity)) {
    return WriteSupport::kIntegrityNotClosed;
  }
  if (layout.integrity->minimum_write_revision >
      (is_rewritable ? kRewritableWriteRevision : kWriteOnceWriteRevision)) {
    return WriteSupport::kNewerWriteRevision;
  }
  if (!is_integrity_updatable(*layout.integrity, layout.partitions.size())) {
    return WriteSupport::kIntegrityNotUpdatable;
  }
  const WriteSupport space = is_rewritable ? classify_rewritable_partitions(layout.partitions)
                                           : classify_write_once_partitions(layout.partitions);
  if (space != WriteSupport::kWritable) {
    return space;
  }
  if (std::ranges::any_of(layout.partitions, has_duplicated_metadata)) {
    return WriteSupport::kDuplicatedMetadata;
  }
  if (tree.has_unique_id_mapping) {
    return WriteSupport::kUniqueIdMapping;
  }
  if (tree.has_named_streams) {
    return WriteSupport::kNamedStreams;
  }
  return WriteSupport::kWritable;
}

}  // namespace rurifs
