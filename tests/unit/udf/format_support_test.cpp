#include "rurifs/udf/format_support.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {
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

constexpr std::uint32_t kOverwritable = 4;
constexpr std::uint8_t kHardWriteProtect = 0x01;
constexpr std::uint8_t kSoftWriteProtect = 0x02;
constexpr std::size_t kDomainFlags = 2;

VolumeLayout writable_layout() {
  VolumeLayout layout = supported_layout();
  LvidState integrity;
  integrity.integrity_type = 1;
  integrity.minimum_write_revision = 0x0250;
  integrity.number_of_partitions = static_cast<std::uint32_t>(layout.partitions.size());
  integrity.has_implementation_use = true;
  layout.integrity = integrity;
  for (PartitionEntry& entry : layout.partitions) {
    entry.access_type = kOverwritable;
  }
  layout.partitions[0].has_unallocated_space_bitmap = true;
  MetadataPartitionMapPayload payload;
  payload.metadata_bitmap_file_icb =
      LogicalBlockAddress{.logical_block_number = 33, .partition_reference_number = 0};
  layout.partitions[1].metadata_payload = payload;
  return layout;
}

VolumeLayout write_once_layout() {
  VolumeLayout layout = writable_layout();
  layout.integrity->minimum_write_revision = 0x0260;
  for (PartitionEntry& entry : layout.partitions) {
    entry.access_type = 0;
    entry.has_unallocated_space_bitmap = false;
  }
  layout.partitions[1].metadata_payload = MetadataPartitionMapPayload{};
  return layout;
}

MediaInfo pseudo_overwrite_media() {
  MediaInfo media = recorded_media(DiscStatus::kIncomplete);
  media.type = MediaType::kBdR;
  media.has_pseudo_overwrite = true;
  return media;
}

WriteFeatures writable_drive() { return WriteFeatures{.can_write = true, .can_stream = false}; }

EntityId file_set_domain(std::uint8_t flags = 0) {
  EntityId domain = entity_id("*OSTA UDF Compliant");
  domain.suffix[kDomainFlags] = flags;
  return domain;
}

WriteSupport write_once_support_of(const VolumeLayout& layout) {
  return classify_write_support(layout, pseudo_overwrite_media(), file_set_domain(),
                                TreeWriteFacts{}, writable_drive());
}

// TU-42-19
TEST(ClassifyWriteSupportTest, ReportsAWritableVolume) {
  EXPECT_EQ(classify_write_support(writable_layout(), recorded_media(), file_set_domain(),
                                   TreeWriteFacts{}, writable_drive()),
            WriteSupport::kWritable);
}

// TU-42-20
TEST(ClassifyWriteSupportTest, ReportsABdRNotFormattedForPseudoOverwrite) {
  MediaInfo media = pseudo_overwrite_media();
  media.has_pseudo_overwrite = false;

  EXPECT_EQ(classify_write_support(write_once_layout(), media, file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kUnsupportedWriteMedium);
}

// TU-42-21
TEST(ClassifyWriteSupportTest, ReportsASoftWriteProtectedLogicalVolume) {
  VolumeLayout layout = writable_layout();
  layout.domain_id.suffix[kDomainFlags] = kSoftWriteProtect;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kWriteProtected);
}

// TU-42-22
TEST(ClassifyWriteSupportTest, ReportsAHardWriteProtectedFileSet) {
  EXPECT_EQ(classify_write_support(writable_layout(), recorded_media(),
                                   file_set_domain(kHardWriteProtect), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kWriteProtected);
}

// TU-42-23
TEST(ClassifyWriteSupportTest, ReportsAMissingIntegrityDescriptor) {
  VolumeLayout layout = writable_layout();
  layout.integrity = std::nullopt;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kIntegrityNotClosed);
}

// TU-42-24
TEST(ClassifyWriteSupportTest, ReportsAnOpenIntegrityDescriptor) {
  VolumeLayout layout = writable_layout();
  layout.integrity->integrity_type = 0;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kIntegrityNotClosed);
}

// TU-42-25
TEST(ClassifyWriteSupportTest, ReportsANewerMinimumWriteRevision) {
  VolumeLayout layout = writable_layout();
  layout.integrity->minimum_write_revision = 0x0260;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kNewerWriteRevision);
}

// TU-42-26
TEST(ClassifyWriteSupportTest, ReportsAPartitionThatIsNotOverwritable) {
  VolumeLayout layout = writable_layout();
  layout.partitions[0].access_type = 1;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kNotOverwritable);
}

// TU-42-27
TEST(ClassifyWriteSupportTest, ReportsAPhysicalPartitionWithoutASpaceBitmap) {
  VolumeLayout layout = writable_layout();
  layout.partitions[0].has_unallocated_space_bitmap = false;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kNoUnallocatedSpaceBitmap);
}

// TU-42-28
TEST(ClassifyWriteSupportTest, ReportsAPhysicalPartitionWithASpaceTable) {
  VolumeLayout layout = writable_layout();
  layout.partitions[0].has_unallocated_space_table = true;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kNoUnallocatedSpaceBitmap);
}

// TU-42-29
TEST(ClassifyWriteSupportTest, ReportsAMetadataPartitionWithoutABitmapFile) {
  VolumeLayout layout = writable_layout();
  layout.partitions[1].metadata_payload->metadata_bitmap_file_icb = std::nullopt;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kNoMetadataBitmap);
}

// TU-42-30
TEST(ClassifyWriteSupportTest, ReportsAMetadataPartitionWithoutItsMapPayload) {
  VolumeLayout layout = writable_layout();
  layout.partitions[1].metadata_payload = std::nullopt;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kNoMetadataBitmap);
}

constexpr std::array kAllWriteSupports{
    WriteSupport::kWritable,           WriteSupport::kUnsupportedWriteMedium,
    WriteSupport::kWriteProtected,     WriteSupport::kIntegrityNotClosed,
    WriteSupport::kNewerWriteRevision, WriteSupport::kIntegrityNotUpdatable,
    WriteSupport::kNotOverwritable,    WriteSupport::kNoUnallocatedSpaceBitmap,
    WriteSupport::kNoMetadataBitmap,   WriteSupport::kUnmaintainedSpaceStructure,
    WriteSupport::kDuplicatedMetadata, WriteSupport::kUniqueIdMapping,
    WriteSupport::kNamedStreams,       WriteSupport::kDriveCannotWrite,
    WriteSupport::kFinalizedDisc};

// TU-42-31
TEST(ClassifyWriteSupportTest, NamesEveryReasonDistinctly) {
  std::set<std::string> names;
  for (const WriteSupport support : kAllWriteSupports) {
    const std::string_view name = to_string(support);
    EXPECT_FALSE(name.empty());
    names.emplace(name);
  }
  EXPECT_EQ(names.size(), kAllWriteSupports.size());
}

// TU-42-32
TEST(ClassifyWriteSupportTest, NamesAnUnlistedValueUnknown) {
  EXPECT_EQ(to_string(static_cast<WriteSupport>(0xFF)), "unknown");
}

VolumeLayout open_layout(std::string_view implementation) {
  VolumeLayout layout = writable_layout();
  layout.integrity->integrity_type = 0;
  layout.integrity->implementation_id = entity_id(implementation);
  return layout;
}

// TU-42-33
TEST(ClassifyWriteSupportTest, ReportsAUniqueIdMappingStream) {
  EXPECT_EQ(classify_write_support(writable_layout(), recorded_media(), file_set_domain(),
                                   TreeWriteFacts{.has_unique_id_mapping = true}, writable_drive()),
            WriteSupport::kUniqueIdMapping);
}

// TU-42-34
TEST(ClassifyWriteSupportTest, ReportsNamedStreams) {
  EXPECT_EQ(classify_write_support(writable_layout(), recorded_media(), file_set_domain(),
                                   TreeWriteFacts{.has_named_streams = true}, writable_drive()),
            WriteSupport::kNamedStreams);
}

// TU-42-35
TEST(ClassifyWriteSupportTest, AcceptsAnIntegrityDescriptorLeftOpenByRurifs) {
  EXPECT_EQ(classify_write_support(open_layout("*rurifs"), recorded_media(), file_set_domain(),
                                   TreeWriteFacts{}, writable_drive()),
            WriteSupport::kWritable);
}

// TU-42-36
TEST(ClassifyWriteSupportTest, ReportsAnIntegrityDescriptorLeftOpenByAnotherImplementation) {
  EXPECT_EQ(classify_write_support(open_layout("*Other"), recorded_media(), file_set_domain(),
                                   TreeWriteFacts{}, writable_drive()),
            WriteSupport::kIntegrityNotClosed);
}

// TU-42-37
TEST(ClassifyWriteSupportTest, ReportsAnOpenIntegrityDescriptorWithoutAnImplementation) {
  EXPECT_EQ(classify_write_support(open_layout(""), recorded_media(), file_set_domain(),
                                   TreeWriteFacts{}, writable_drive()),
            WriteSupport::kIntegrityNotClosed);
}

// TU-42-39
TEST(ClassifyWriteSupportTest, ReportsADuplicatedMetadataFile) {
  VolumeLayout layout = writable_layout();
  layout.partitions[1].metadata_payload->duplicate_metadata_flag = true;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kDuplicatedMetadata);
}

// TU-42-38
TEST(ClassifyWriteSupportTest, ReportsTheUniqueIdMappingBeforeNamedStreams) {
  EXPECT_EQ(classify_write_support(
                writable_layout(), recorded_media(), file_set_domain(),
                TreeWriteFacts{.has_unique_id_mapping = true, .has_named_streams = true},
                writable_drive()),
            WriteSupport::kUniqueIdMapping);
}

// TU-42-40
TEST(ClassifyWriteSupportTest, RefusesAnIntegrityDescriptorWithFewerPartitionsThanTheMaps) {
  VolumeLayout layout = writable_layout();
  layout.integrity->number_of_partitions = static_cast<std::uint32_t>(layout.partitions.size()) - 1;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kIntegrityNotUpdatable);
}

// TU-42-41
TEST(ClassifyWriteSupportTest, RefusesAnIntegrityDescriptorWithoutImplementationUse) {
  VolumeLayout layout = writable_layout();
  layout.integrity->has_implementation_use = false;

  EXPECT_EQ(classify_write_support(layout, recorded_media(), file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kIntegrityNotUpdatable);
}

// TU-42-42
TEST(ClassifyWriteSupportTest, RefusesWhenTheDriveCannotWriteTheDisc) {
  EXPECT_EQ(classify_write_support(writable_layout(), recorded_media(), file_set_domain(),
                                   TreeWriteFacts{}, WriteFeatures{}),
            WriteSupport::kDriveCannotWrite);
}

// TU-42-43
TEST(ClassifyWriteSupportTest, ReportsAWritableBdRFormattedForPseudoOverwrite) {
  EXPECT_EQ(write_once_support_of(write_once_layout()), WriteSupport::kWritable);
}

// TU-42-44
TEST(ClassifyWriteSupportTest, ReportsAnOverwritablePartitionOnABdR) {
  VolumeLayout layout = write_once_layout();
  layout.partitions[0].access_type = 4;

  EXPECT_EQ(write_once_support_of(layout), WriteSupport::kNotOverwritable);
}

// TU-42-45
TEST(ClassifyWriteSupportTest, ReportsASpaceBitmapOnABdR) {
  VolumeLayout layout = write_once_layout();
  layout.partitions[0].has_unallocated_space_bitmap = true;

  EXPECT_EQ(write_once_support_of(layout), WriteSupport::kUnmaintainedSpaceStructure);
}

// TU-42-46
TEST(ClassifyWriteSupportTest, ReportsASpaceTableOnABdR) {
  VolumeLayout layout = write_once_layout();
  layout.partitions[0].has_unallocated_space_table = true;

  EXPECT_EQ(write_once_support_of(layout), WriteSupport::kUnmaintainedSpaceStructure);
}

// TU-42-47
TEST(ClassifyWriteSupportTest, ReportsAMetadataBitmapOnABdR) {
  VolumeLayout layout = write_once_layout();
  MetadataPartitionMapPayload payload;
  payload.metadata_bitmap_file_icb =
      LogicalBlockAddress{.logical_block_number = 33, .partition_reference_number = 0};
  layout.partitions[1].metadata_payload = payload;

  EXPECT_EQ(write_once_support_of(layout), WriteSupport::kUnmaintainedSpaceStructure);
}

// TU-42-48
TEST(ClassifyWriteSupportTest, ReportsANewerWriteRevisionOnABdR) {
  VolumeLayout layout = write_once_layout();
  layout.integrity->minimum_write_revision = 0x0261;

  EXPECT_EQ(write_once_support_of(layout), WriteSupport::kNewerWriteRevision);
}

// TU-42-49
TEST(ClassifyWriteSupportTest, RefusesAFinalizedBdR) {
  MediaInfo media = pseudo_overwrite_media();
  media.status = DiscStatus::kFinalized;

  EXPECT_EQ(classify_write_support(write_once_layout(), media, file_set_domain(), TreeWriteFacts{},
                                   writable_drive()),
            WriteSupport::kFinalizedDisc);
}

// TU-42-50
TEST(ClassifyWriteSupportTest, ReportsAFinalizedBdRBeforeTheMissingFeatures) {
  MediaInfo media = pseudo_overwrite_media();
  media.status = DiscStatus::kFinalized;
  media.has_pseudo_overwrite = false;

  EXPECT_EQ(classify_write_support(write_once_layout(), media, file_set_domain(), TreeWriteFacts{},
                                   WriteFeatures{}),
            WriteSupport::kFinalizedDisc);
}

}  // namespace
}  // namespace rurifs
