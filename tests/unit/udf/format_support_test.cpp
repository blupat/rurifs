#include "blurayfs/udf/format_support.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "blurayfs/common/types.hpp"
#include "blurayfs/device/media_info.hpp"
#include "blurayfs/udf/volume_probe.hpp"

namespace blurayfs {
namespace {

EntityId entity_id(std::string_view identifier) {
  EntityId id;
  for (std::size_t index = 0; index < identifier.size(); ++index) {
    id.identifier[index] = static_cast<std::uint8_t>(identifier[index]);
  }
  return id;
}

PartitionEntry partition(PartitionMapKind kind, PartitionRef reference_number = 0) {
  return PartitionEntry{.reference_number = reference_number,
                        .kind = kind,
                        .starting_location = 0,
                        .length_blocks = 1,
                        .free_blocks = 0,
                        .metadata_payload = std::nullopt};
}

MediaInfo recorded_media(DiscStatus status = DiscStatus::kFinalized) {
  return MediaInfo{.type = MediaType::kBdRe, .status = status, .total_blocks = 64};
}

VolumeLayout supported_layout() {
  VolumeLayout layout;
  layout.volume_recognition = {VolumeRecognitionEntry{.lba = 256, .identifier = "BEA01"},
                               VolumeRecognitionEntry{.lba = 257, .identifier = "NSR03"}};
  layout.anchors = {AnchorRecord{}};
  layout.domain_id = entity_id("*OSTA UDF Compliant");
  layout.partitions = {partition(PartitionMapKind::kPhysical, 0),
                       partition(PartitionMapKind::kMetadata, 1)};
  return layout;
}

// TU-42-01
TEST(ClassifyFormatTest, ReportsABlankMedium) {
  EXPECT_EQ(classify_format(supported_layout(), recorded_media(DiscStatus::kEmpty)),
            FormatSupport::kBlankMedium);
}

// TU-42-02
TEST(ClassifyFormatTest, ReportsABlankMediumBeforeAnyOtherReason) {
  const VolumeLayout empty;

  EXPECT_EQ(classify_format(empty, recorded_media(DiscStatus::kEmpty)),
            FormatSupport::kBlankMedium);
}

// TU-42-03
TEST(ClassifyFormatTest, ReportsAVolumeWithoutNsr) {
  VolumeLayout layout = supported_layout();
  layout.volume_recognition = {VolumeRecognitionEntry{.lba = 256, .identifier = "BEA01"},
                               VolumeRecognitionEntry{.lba = 258, .identifier = "TEA01"}};

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kNotUdf);
}

// TU-42-04
TEST(ClassifyFormatTest, AcceptsBothNsrRevisions) {
  for (const std::string_view identifier : {"NSR02", "NSR03"}) {
    VolumeLayout layout = supported_layout();
    layout.volume_recognition = {
        VolumeRecognitionEntry{.lba = 257, .identifier = std::string(identifier)}};

    EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kSupported) << identifier;
  }
}

// TU-42-05
TEST(ClassifyFormatTest, ReportsAVolumeWithoutAnAnchor) {
  VolumeLayout layout = supported_layout();
  layout.anchors.clear();

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kNoAnchor);
}

// TU-42-06
TEST(ClassifyFormatTest, ReportsAForeignDomainIdentifier) {
  VolumeLayout layout = supported_layout();
  layout.domain_id = entity_id("*Some Other Domain");

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kForeignDomain);
}

// TU-42-07
TEST(ClassifyFormatTest, ReportsAnEmptyDomainIdentifier) {
  VolumeLayout layout = supported_layout();
  layout.domain_id = EntityId{};

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kForeignDomain);
}

// TU-42-08
TEST(ClassifyFormatTest, ReportsAVirtualPartitionMap) {
  VolumeLayout layout = supported_layout();
  layout.partitions = {partition(PartitionMapKind::kVirtual)};

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kVirtualPartition);
}

// TU-42-09
TEST(ClassifyFormatTest, ReportsAVolumeWithoutAMetadataPartitionMap) {
  VolumeLayout layout = supported_layout();
  layout.partitions = {partition(PartitionMapKind::kPhysical)};

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kNoMetadataPartition);
}

// TU-42-10
TEST(ClassifyFormatTest, ReportsASparableOnlyVolume) {
  VolumeLayout layout = supported_layout();
  layout.partitions = {partition(PartitionMapKind::kSparable)};

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kSparablePartition);
}

// TU-42-11
TEST(ClassifyFormatTest, AcceptsASupportedVolume) {
  EXPECT_EQ(classify_format(supported_layout(), recorded_media()), FormatSupport::kSupported);
}

// TU-42-12
TEST(ClassifyFormatTest, ReportsAnEmptyPartitionTable) {
  VolumeLayout layout = supported_layout();
  layout.partitions.clear();

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kNoMetadataPartition);
}

// TU-42-13
TEST(ClassifyFormatTest, ReportsTheVirtualPartitionMapFirst) {
  VolumeLayout layout = supported_layout();
  layout.partitions = {partition(PartitionMapKind::kMetadata, 0),
                       partition(PartitionMapKind::kVirtual, 1)};

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kVirtualPartition);
}

// TU-42-14
TEST(FormatSupportToStringTest, NamesEveryValueDistinctly) {
  constexpr std::array<FormatSupport, 9> kAll{
      FormatSupport::kSupported,          FormatSupport::kUnsupportedMedia,
      FormatSupport::kBlankMedium,        FormatSupport::kNotUdf,
      FormatSupport::kNoAnchor,           FormatSupport::kForeignDomain,
      FormatSupport::kVirtualPartition,   FormatSupport::kSparablePartition,
      FormatSupport::kNoMetadataPartition};
  std::set<std::string_view> names;

  for (const FormatSupport support : kAll) {
    const std::string_view name = to_string(support);
    EXPECT_FALSE(name.empty());
    names.insert(name);
  }

  EXPECT_EQ(names.size(), kAll.size());
}

// TU-42-15
TEST(FormatSupportToStringTest, NamesAValueOutsideTheEnumeration) {
  EXPECT_EQ(to_string(static_cast<FormatSupport>(0xFFU)), "unknown");
}

// TU-42-16
TEST(ClassifyFormatTest, ReportsTheSparablePartitionMapFirst) {
  VolumeLayout layout = supported_layout();
  layout.partitions = {partition(PartitionMapKind::kMetadata, 0),
                       partition(PartitionMapKind::kSparable, 1)};

  EXPECT_EQ(classify_format(layout, recorded_media()), FormatSupport::kSparablePartition);
}

// TU-42-17
TEST(ClassifyFormatTest, ReportsANonBluRayMedium) {
  MediaInfo media = recorded_media();
  media.type = MediaType::kDvd;

  EXPECT_EQ(classify_format(supported_layout(), media), FormatSupport::kUnsupportedMedia);
}

// TU-42-18
TEST(ClassifyFormatTest, ReportsANonBluRayMediumBeforeABlankMedium) {
  MediaInfo media = recorded_media(DiscStatus::kEmpty);
  media.type = MediaType::kCd;

  EXPECT_EQ(classify_format(supported_layout(), media), FormatSupport::kUnsupportedMedia);
}

}  // namespace
}  // namespace blurayfs
