#include "blurayfs/udf/format_support.hpp"

#include <algorithm>
#include <vector>

#include "blurayfs/common/types.hpp"

namespace blurayfs {

namespace {

// UDF が定める Domain Identifier。
constexpr std::string_view kOstaDomainIdentifier = "*OSTA UDF Compliant";

[[nodiscard]] bool is_nsr(const VolumeRecognitionEntry& entry) noexcept {
  if (entry.identifier == "NSR02") {
    return true;
  }
  return entry.identifier == "NSR03";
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

}  // namespace blurayfs
