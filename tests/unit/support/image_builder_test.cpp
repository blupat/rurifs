#include "support/image/image_builder.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "support/image/icb_builder.hpp"
#include "support/image/udf_crc.hpp"

namespace rurifs::image {
namespace {

std::uint16_t le16_at(std::span<const std::byte> image, std::size_t offset) {
  return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(image[offset]) |
                                    (std::to_integer<std::uint16_t>(image[offset + 1]) << 8U));
}

std::uint32_t le32_at(std::span<const std::byte> image, std::size_t offset) {
  return static_cast<std::uint32_t>(le16_at(image, offset)) |
         (static_cast<std::uint32_t>(le16_at(image, offset + 2)) << 16U);
}

std::span<const std::byte> block_at(std::span<const std::byte> image, std::uint32_t lba) {
  return image.subspan(static_cast<std::size_t>(lba) * kLogicalBlockSize, kLogicalBlockSize);
}

std::string identifier_at(std::span<const std::byte> image, std::uint32_t lba) {
  const std::span<const std::byte> block = block_at(image, lba);
  std::string text;
  for (std::size_t index = 1; index <= 5; ++index) {
    text.push_back(static_cast<char>(std::to_integer<unsigned char>(block[index])));
  }
  return text;
}

struct TagView {
  std::uint16_t id = 0;
  std::uint8_t checksum = 0;
  std::uint16_t crc = 0;
  std::uint16_t crc_length = 0;
  std::uint32_t location = 0;
};

TagView read_tag(std::span<const std::byte> image, std::uint32_t lba) {
  const std::span<const std::byte> block = block_at(image, lba);
  TagView tag;
  tag.id = le16_at(block, 0);
  tag.checksum = std::to_integer<std::uint8_t>(block[kTagChecksumOffset]);
  tag.crc = le16_at(block, 8);
  tag.crc_length = le16_at(block, 10);
  tag.location = le32_at(block, 12);
  return tag;
}

bool checksum_matches(std::span<const std::byte> image, std::uint32_t lba) {
  const std::span<const std::byte> block = block_at(image, lba);
  return tag_checksum(block) == read_tag(image, lba).checksum;
}

bool crc_matches(std::span<const std::byte> image, std::uint32_t lba) {
  const TagView tag = read_tag(image, lba);
  const std::span<const std::byte> body =
      block_at(image, lba).subspan(kDescriptorTagSize, tag.crc_length);
  return crc_ccitt(body) == tag.crc;
}

bool location_matches(std::span<const std::byte> image, std::uint32_t lba) {
  return read_tag(image, lba).location == lba;
}

bool block_is_zero(std::span<const std::byte> image, std::uint32_t lba) {
  const std::span<const std::byte> block = block_at(image, lba);
  for (const std::byte value : block) {
    if (value != std::byte{0}) {
      return false;
    }
  }
  return true;
}

std::vector<std::uint32_t> default_descriptor_lbas() {
  std::vector<std::uint32_t> lbas;
  for (std::uint32_t index = 0; index < 6; ++index) {
    lbas.push_back(ImageBuilder::main_vds_lba_of(index));
    lbas.push_back(ImageBuilder::reserve_vds_lba_of(index));
  }
  lbas.push_back(kLvidLba);
  lbas.push_back(kDefaultAnchorLba);
  return lbas;
}

// TU-22-05
TEST(ImageBuilderTest, DefaultImageHasVrsAnchorAndVds) {
  const std::vector<std::byte> image = ImageBuilder{}.build();

  ASSERT_EQ(image.size(), kDefaultTotalBlocks * kLogicalBlockSize);

  EXPECT_EQ(identifier_at(image, kVrsStartLba), "BEA01");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 1), "NSR03");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 2), "TEA01");

  EXPECT_EQ(read_tag(image, kDefaultAnchorLba).id, 2);
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(0)).id, 1);
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(5)).id, 8);
  EXPECT_EQ(read_tag(image, kLvidLba).id, 9);
}

// TU-22-59
TEST(ImageBuilderTest, AnchorPointsAtBothVolumeDescriptorSequences) {
  const std::vector<std::byte> image = ImageBuilder{}.build();
  const std::span<const std::byte> anchor = block_at(image, kDefaultAnchorLba);

  EXPECT_EQ(le32_at(anchor, 16), kVdsBlocks * kLogicalBlockSize);
  EXPECT_EQ(le32_at(anchor, 20), kMainVdsLba);
  EXPECT_EQ(le32_at(anchor, 24), kVdsBlocks * kLogicalBlockSize);
  EXPECT_EQ(le32_at(anchor, 28), kReserveVdsLba);
}

// TU-22-19
TEST(ImageBuilderTest, BridgeImageKeepsIso9660BetweenUdfIdentifiers) {
  const std::vector<std::byte> image = ImageBuilder{}.with_iso9660_bridge().build();

  EXPECT_EQ(identifier_at(image, kVrsStartLba), "BEA01");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 1), "CD001");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 2), "NSR03");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 3), "TEA01");
}

// TU-22-06
TEST(ImageBuilderTest, EveryDescriptorSelfVerifies) {
  const std::vector<std::byte> image = ImageBuilder{}.build();

  for (const std::uint32_t lba : default_descriptor_lbas()) {
    EXPECT_TRUE(checksum_matches(image, lba)) << "checksum mismatch at LBA " << lba;
    EXPECT_TRUE(crc_matches(image, lba)) << "CRC mismatch at LBA " << lba;
    EXPECT_TRUE(location_matches(image, lba)) << "tag location mismatch at LBA " << lba;
  }
}

// TU-22-07
TEST(ImageBuilderTest, PlacesAnchorAtRequestedLocation) {
  constexpr std::uint32_t kRequested = 300;
  const ImageBuilder builder = ImageBuilder{}.with_avdp_at(kRequested);
  const std::vector<std::byte> image = builder.build();

  EXPECT_EQ(builder.avdp_lba(), kRequested);
  EXPECT_EQ(read_tag(image, kRequested).id, 2);
  EXPECT_EQ(read_tag(image, kRequested).location, kRequested);
  EXPECT_TRUE(crc_matches(image, kRequested));
  EXPECT_TRUE(block_is_zero(image, kDefaultAnchorLba));
}

// TU-22-60
TEST(ImageBuilderTest, PlacesTailAnchorAtLastBlock) {
  const ImageBuilder builder = ImageBuilder{}.with_tail_avdp();
  const std::vector<std::byte> image = builder.build();

  EXPECT_EQ(builder.tail_avdp_lba(), kDefaultTotalBlocks - 1);
  EXPECT_EQ(read_tag(image, builder.tail_avdp_lba()).id, 2);
  EXPECT_TRUE(location_matches(image, builder.tail_avdp_lba()));
}

// TU-22-08
TEST(ImageBuilderTest, CorruptsOnlyTheRequestedCrc) {
  const std::uint32_t target = ImageBuilder::main_vds_lba_of(0);
  const std::vector<std::byte> image = ImageBuilder{}.corrupt_crc_at(target).build();

  EXPECT_FALSE(crc_matches(image, target));
  // 同じ descriptor の Checksum と Tag Location は正しいままである。
  EXPECT_TRUE(checksum_matches(image, target));
  EXPECT_TRUE(location_matches(image, target));

  for (const std::uint32_t lba : default_descriptor_lbas()) {
    if (lba == target) {
      continue;
    }
    EXPECT_TRUE(crc_matches(image, lba)) << "unexpected CRC damage at LBA " << lba;
  }
}

// TU-22-09
TEST(ImageBuilderTest, CorruptsOnlyTheRequestedTagLocation) {
  const std::uint32_t target = ImageBuilder::main_vds_lba_of(3);
  const std::vector<std::byte> image = ImageBuilder{}.corrupt_tag_location_at(target).build();

  EXPECT_FALSE(location_matches(image, target));
  // Checksum は崩した Tag Location の上で計算されるため一致する。
  EXPECT_TRUE(checksum_matches(image, target));
  EXPECT_TRUE(crc_matches(image, target));

  for (const std::uint32_t lba : default_descriptor_lbas()) {
    if (lba == target) {
      continue;
    }
    EXPECT_TRUE(location_matches(image, lba)) << "unexpected location damage at LBA " << lba;
  }
}

// TU-22-10
TEST(ImageBuilderTest, TruncatesImageInsideDescriptor) {
  const std::uint32_t target = ImageBuilder::main_vds_lba_of(2);
  const std::vector<std::byte> image = ImageBuilder{}.truncate_at(target).build();

  EXPECT_EQ(image.size(),
            (static_cast<std::size_t>(target) * kLogicalBlockSize) + kTruncatedPrefixBytes);
  // タグは残るので Tag Id は読める。本体が足りないため CRC は検証できない。
  EXPECT_EQ(read_tag(image, target).id, 5);
  EXPECT_GT(read_tag(image, target).crc_length, kTruncatedPrefixBytes - kDescriptorTagSize);
}

// TU-22-11
TEST(ImageBuilderTest, InsertsUnknownDescriptorBeforeTerminator) {
  const std::vector<std::byte> image = ImageBuilder{}.with_unknown_descriptor().build();

  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(5)).id, kUnknownTagId);
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(6)).id, 8);
  // 未知 descriptor も Checksum と CRC は正しい。落ちるのは Tag Id の解釈だけである。
  EXPECT_TRUE(checksum_matches(image, ImageBuilder::main_vds_lba_of(5)));
  EXPECT_TRUE(crc_matches(image, ImageBuilder::main_vds_lba_of(5)));
}

// TU-22-12
TEST(ImageBuilderTest, OmitsVolumeRecognitionSequence) {
  const std::vector<std::byte> image = ImageBuilder{}.without_vrs().build();

  EXPECT_TRUE(block_is_zero(image, kVrsStartLba));
  EXPECT_EQ(read_tag(image, kDefaultAnchorLba).id, 2);
}

// TU-22-61
TEST(ImageBuilderTest, OmitsAnchor) {
  const std::vector<std::byte> image = ImageBuilder{}.without_avdp().with_tail_avdp().build();

  EXPECT_TRUE(block_is_zero(image, kDefaultAnchorLba));
  EXPECT_TRUE(block_is_zero(image, static_cast<std::uint32_t>(kDefaultTotalBlocks - 1)));
}

// TU-22-62
TEST(ImageBuilderTest, OmitsBothVolumeDescriptorSequences) {
  const std::vector<std::byte> image = ImageBuilder{}.without_vds().build();

  EXPECT_TRUE(block_is_zero(image, ImageBuilder::main_vds_lba_of(0)));
  EXPECT_TRUE(block_is_zero(image, ImageBuilder::reserve_vds_lba_of(0)));
  EXPECT_TRUE(block_is_zero(image, kLvidLba));
  // AVDP は残る。VDS が読めないことだけを試験できる。
  EXPECT_EQ(read_tag(image, kDefaultAnchorLba).id, 2);
}

// TU-22-22
TEST(ImageBuilderTest, OmitsOnlyMainVolumeDescriptorSequence) {
  const std::vector<std::byte> image = ImageBuilder{}.without_main_vds().build();

  EXPECT_TRUE(block_is_zero(image, ImageBuilder::main_vds_lba_of(0)));
  EXPECT_EQ(read_tag(image, ImageBuilder::reserve_vds_lba_of(0)).id, 1);
}

std::span<const std::byte> partition_maps_of(std::span<const std::byte> image) {
  const std::span<const std::byte> lvd = block_at(image, ImageBuilder::main_vds_lba_of(3));
  return lvd.subspan(440, le32_at(lvd, 264));
}

std::string entity_identifier_of_map(std::span<const std::byte> map) {
  std::string text;
  for (std::size_t index = 5; index < 5 + 23; ++index) {
    const auto character = static_cast<char>(std::to_integer<unsigned char>(map[index]));
    if (character == '\0') {
      break;
    }
    text.push_back(character);
  }
  return text;
}

// TU-22-13
TEST(ImageBuilderTest, WritesPhysicalPartitionMapAsType1) {
  const std::vector<std::byte> image =
      ImageBuilder{}.with_partition_map(PartitionMapKind::kPhysical).build();
  const std::span<const std::byte> maps = partition_maps_of(image);

  ASSERT_EQ(maps.size(), 6U);
  EXPECT_EQ(std::to_integer<int>(maps[0]), 1);
  EXPECT_EQ(std::to_integer<int>(maps[1]), 6);
}

// TU-22-63
TEST(ImageBuilderTest, WritesTypeTwoPartitionMapsWithTheirIdentifiers) {
  struct Expectation {
    PartitionMapKind kind;
    std::string identifier;
  };
  const std::vector<Expectation> expectations{
      {PartitionMapKind::kSparable, "*UDF Sparable Partition"},
      {PartitionMapKind::kMetadata, "*UDF Metadata Partition"},
      {PartitionMapKind::kVirtual, "*UDF Virtual Partition"},
      {PartitionMapKind::kUnknown, "*UDF Unknown Partition"},
  };

  for (const Expectation& expectation : expectations) {
    const std::vector<std::byte> image =
        ImageBuilder{}.with_partition_map(expectation.kind).build();
    const std::span<const std::byte> maps = partition_maps_of(image);

    ASSERT_EQ(maps.size(), 64U) << expectation.identifier;
    EXPECT_EQ(std::to_integer<int>(maps[0]), 2) << expectation.identifier;
    EXPECT_EQ(std::to_integer<int>(maps[1]), 64) << expectation.identifier;
    EXPECT_EQ(entity_identifier_of_map(maps), expectation.identifier);
  }
}

// TU-22-23
TEST(ImageBuilderTest, PlacesBootSectorsBeforeTheUdfIdentifier) {
  const std::vector<std::byte> image = ImageBuilder{}.with_boot_sectors().build();

  EXPECT_EQ(identifier_at(image, kVrsStartLba), "BEA01");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 1), "BOOT2");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 2), "CDW02");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 3), "NSR03");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 4), "TEA01");
}

// TU-22-24
TEST(ImageBuilderTest, PlacesUnknownIdentifierBeforeTheUdfIdentifier) {
  const std::vector<std::byte> image = ImageBuilder{}.with_unknown_vrs_identifier().build();

  EXPECT_EQ(identifier_at(image, kVrsStartLba + 1), kUnknownVrsIdentifier);
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 2), "NSR03");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 3), "TEA01");
}

// TU-22-25
TEST(ImageBuilderTest, PlacesSecondEditionIdentifier) {
  const std::vector<std::byte> image = ImageBuilder{}.with_nsr02().build();

  EXPECT_EQ(identifier_at(image, kVrsStartLba + 1), "NSR02");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 2), "TEA01");
}

// TU-22-26
TEST(ImageBuilderTest, PlacesAnchorsAtAllThreeCandidates) {
  constexpr std::uint32_t kMiddle = static_cast<std::uint32_t>(kDefaultTotalBlocks - 1) - 256;
  const ImageBuilder builder = ImageBuilder{}.with_extra_avdp_at(kMiddle).with_tail_avdp();
  const std::vector<std::byte> image = builder.build();

  for (const std::uint32_t lba : {kDefaultAnchorLba, kMiddle, builder.tail_avdp_lba()}) {
    EXPECT_EQ(read_tag(image, lba).id, 2) << "no anchor at LBA " << lba;
    EXPECT_TRUE(location_matches(image, lba)) << "tag location mismatch at LBA " << lba;
    EXPECT_TRUE(crc_matches(image, lba)) << "CRC mismatch at LBA " << lba;
  }
}

// TU-22-53
TEST(ImageBuilderTest, PlacesAnExtraRecognitionSequence) {
  constexpr std::uint32_t kExtra = 512 + kVrsStartLba;
  const std::vector<std::byte> image = ImageBuilder{}.with_extra_vrs_at(kExtra).build();

  EXPECT_EQ(identifier_at(image, kVrsStartLba), "BEA01");
  EXPECT_EQ(identifier_at(image, kExtra), "BEA01");
  EXPECT_EQ(identifier_at(image, kExtra + 1), "NSR03");
  EXPECT_EQ(identifier_at(image, kExtra + 2), "TEA01");
}

// TU-22-54
TEST(ImageBuilderTest, PlacesABlankSectorBeforeTheUdfIdentifier) {
  const std::vector<std::byte> image = ImageBuilder{}.with_blank_vrs_sector().build();
  const std::span<const std::byte> blank = block_at(image, kVrsStartLba + 1);

  EXPECT_TRUE(std::ranges::all_of(blank, [](std::byte value) { return value == std::byte{0}; }));
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 2), "NSR03");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 3), "TEA01");
}

// TU-22-55
TEST(ImageBuilderTest, OmitsTheTerminator) {
  const std::vector<std::byte> image = ImageBuilder{}.without_terminator().build();

  EXPECT_EQ(identifier_at(image, kVrsStartLba), "BEA01");
  EXPECT_EQ(identifier_at(image, kVrsStartLba + 1), "NSR03");
  EXPECT_TRUE(std::ranges::all_of(block_at(image, kVrsStartLba + 2),
                                  [](std::byte value) { return value == std::byte{0}; }));
}

// TU-22-27
TEST(ImageBuilderTest, OmitsPartitionDescriptorAndShiftsTheRest) {
  const std::vector<std::byte> image = ImageBuilder{}.without_pd().build();

  // 0=PVD / 1=IUVD / 2=LVD / 3=USD / 4=TD へ繰り上がる。
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(1)).id, 4);
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(2)).id, 6);
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(4)).id, 8);
  EXPECT_TRUE(block_is_zero(image, ImageBuilder::main_vds_lba_of(5)));
}

// TU-22-65
TEST(ImageBuilderTest, OmitsLogicalVolumeDescriptorAndShiftsTheRest) {
  const std::vector<std::byte> image = ImageBuilder{}.without_lvd().build();

  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(2)).id, 5);
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(3)).id, 7);
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(4)).id, 8);
}

// TU-22-66
TEST(ImageBuilderTest, WritesTheRequestedFreeSpaceIntoTheIntegrityDescriptor) {
  // Given
  const std::vector<std::byte> image = ImageBuilder{}.with_free_space(0xFFFFFFFF).build();

  // When
  const std::span<const std::byte> lvid = block_at(image, kLvidLba);

  // Then
  EXPECT_EQ(le32_at(lvid, 80), 0xFFFFFFFFU);
}

// TU-22-28
TEST(ImageBuilderTest, OmitsIntegrityDescriptorAndItsReference) {
  const std::vector<std::byte> image = ImageBuilder{}.without_lvid().build();
  const std::span<const std::byte> lvd = block_at(image, ImageBuilder::main_vds_lba_of(3));

  EXPECT_TRUE(block_is_zero(image, kLvidLba));
  EXPECT_EQ(le32_at(lvd, 432), 0U);  // Integrity Sequence Extent の長さ
  EXPECT_EQ(le32_at(lvd, 436), 0U);  // 同 位置
  EXPECT_TRUE(crc_matches(image, ImageBuilder::main_vds_lba_of(3)));
}

// TU-22-29
TEST(ImageBuilderTest, PointsTheIntegrityExtentAtTheRequestedLba) {
  const std::vector<std::byte> image = ImageBuilder{}.with_integrity_at(kMainVdsLba).build();
  const std::span<const std::byte> lvd = block_at(image, ImageBuilder::main_vds_lba_of(3));

  EXPECT_EQ(le32_at(lvd, 432), kLvidBlocks * kLogicalBlockSize);  // 長さは変わらない
  EXPECT_EQ(le32_at(lvd, 436), kMainVdsLba);                      // 位置だけが変わる
  EXPECT_TRUE(crc_matches(image, ImageBuilder::main_vds_lba_of(3)));
}

// TU-22-20
TEST(ImageBuilderTest, HonoursRequestedTotalBlocks) {
  constexpr std::uint64_t kBlocks = 600;
  const ImageBuilder builder = ImageBuilder{}.with_total_blocks(kBlocks).with_tail_avdp();
  const std::vector<std::byte> image = builder.build();

  EXPECT_EQ(image.size(), kBlocks * kLogicalBlockSize);
  EXPECT_EQ(builder.tail_avdp_lba(), kBlocks - 1);
  EXPECT_EQ(read_tag(image, builder.tail_avdp_lba()).id, 2);
}

// TU-22-21
TEST(ImageBuilderTest, WritesRequestedVolumeIdentifier) {
  const std::vector<std::byte> image = ImageBuilder{}.with_volume_identifier("MY VOLUME").build();
  const std::span<const std::byte> pvd = block_at(image, ImageBuilder::main_vds_lba_of(0));

  // dstring: 先頭に圧縮 ID 8、末尾 1 バイト (24 + 31) に CS0 の長さ。
  EXPECT_EQ(std::to_integer<int>(pvd[24]), 8);
  EXPECT_EQ(std::to_integer<int>(pvd[24 + 31]), 10);
  EXPECT_EQ(static_cast<char>(std::to_integer<unsigned char>(pvd[25])), 'M');
}

// TU-22-30
TEST(ImageBuilderTest, WritesRequestedPartitionNumberIntoThePartitionMap) {
  constexpr std::uint16_t kNumber = 1;
  const std::vector<std::byte> image = ImageBuilder{}.with_partition_map_number(kNumber).build();

  // Partition Map 側だけが変わる。Partition Descriptor の番号は 0 のまま。
  const std::span<const std::byte> maps = partition_maps_of(image);
  ASSERT_EQ(maps.size(), 6U + 64U);
  EXPECT_EQ(le16_at(maps, 4), kNumber);
  EXPECT_EQ(le16_at(maps.subspan(6), 38), kNumber);

  const std::span<const std::byte> partition = block_at(image, ImageBuilder::main_vds_lba_of(2));
  EXPECT_EQ(le16_at(partition, 22), 0U);
}

// TU-22-31
TEST(ImageBuilderTest, HonoursRequestedVdsExtentLength) {
  constexpr std::uint32_t kBlocks = 5;
  const std::vector<std::byte> image = ImageBuilder{}.with_vds_extent_blocks(kBlocks).build();
  const std::span<const std::byte> avdp = block_at(image, kDefaultAnchorLba);

  // Main / Reserve の双方に効く。位置は変わらない。
  EXPECT_EQ(le32_at(avdp, 16), kBlocks * kLogicalBlockSize);
  EXPECT_EQ(le32_at(avdp, 20), kMainVdsLba);
  EXPECT_EQ(le32_at(avdp, 24), kBlocks * kLogicalBlockSize);
  EXPECT_EQ(le32_at(avdp, 28), kReserveVdsLba);
}

// TU-22-32
TEST(ImageBuilderTest, WritesASparableMapWithItsIdentifier) {
  const std::vector<std::byte> image =
      ImageBuilder{}.with_partition_map(PartitionMapKind::kSparable).build();
  const std::span<const std::byte> maps = partition_maps_of(image);

  ASSERT_EQ(maps.size(), 64U);
  EXPECT_EQ(std::to_integer<int>(maps[0]), 2);
  EXPECT_EQ(std::to_integer<int>(maps[1]), 64);
  EXPECT_EQ(entity_identifier_of_map(maps), "*UDF Sparable Partition");
}

// long_ad 1 件 (長さ・Logical Block Number・Partition Reference Number) を読む。
struct LongAdView {
  std::uint32_t length = 0;
  std::uint32_t block = 0;
  std::uint16_t partition = 0;
};

LongAdView long_ad_at(std::span<const std::byte> bytes, std::size_t offset) {
  return LongAdView{.length = le32_at(bytes, offset) & 0x3FFFFFFFU,
                    .block = le32_at(bytes, offset + 4),
                    .partition = le16_at(bytes, offset + 8)};
}

// File Entry の L_EA フィールド (BP168)・L_AD フィールド (BP172)・可変部の先頭 (BP176)。
constexpr std::size_t kLengthOfExtendedAttributesOffset = 168;
constexpr std::size_t kLengthOfAllocationDescriptorsOffset = 172;
constexpr std::size_t kFileEntryVariableOffset = 176;

// File Entry の Allocation Descriptor の列の先頭の位置。
std::size_t allocation_descriptors_offset(std::span<const std::byte> entry) {
  return kFileEntryVariableOffset + le32_at(entry, kLengthOfExtendedAttributesOffset);
}

// ルートの中身の FID の先頭の位置 (親・FILE.TXT・DIR・EXTERN.TXT・CHARDEV の順)。
constexpr std::array<std::size_t, 5> kRootFidOffsets{0, 40, 88, 132, 184};

// FID の ICB フィールド (long_ad) の位置。
constexpr std::size_t kFidIcbOffset = 20;

// Metadata Partition Map の後半のフィールドの、Partition Map の先頭からの位置。
constexpr std::size_t kMetadataFileLocationOffset = 40;
constexpr std::size_t kMetadataMirrorFileLocationOffset = 44;
constexpr std::size_t kMetadataBitmapFileLocationOffset = 48;
constexpr std::size_t kMetadataFlagsOffset = 58;

// 固定の配置のツリーの descriptor と、その位置 (物理 LBA とツリーの中のブロック番号) と
// Tag Identifier (256 = File Set Descriptor、257 = FID、261 = File Entry)。
struct TreeDescriptor {
  std::uint32_t lba;
  std::uint32_t block;
  std::uint16_t tag_id;
};

constexpr std::array<TreeDescriptor, 7> kFixedTreeDescriptors{{
    {kFileSetLba, kFileSetBlock, 256},
    {kRootIcbLba, kRootIcbBlock, 261},
    {kRootContentLba, kRootContentBlock, 257},
    {kRegularFileIcbLba, kRegularFileIcbBlock, 261},
    {kSubDirectoryIcbLba, kSubDirectoryIcbBlock, 261},
    {kSubDirectoryContentLba, kSubDirectoryContentBlock, 257},
    {kExternalFileIcbLba, kExternalFileIcbBlock, 261},
}};

// Metadata File (`icb_lba` の File Entry) が指すエクステント。
// Metadata File と Mirror は Extended File Entry で、可変長の欄は 216 バイト目から、
// Length of Extended Attributes は 208 バイト目にある。
constexpr std::size_t kExtendedEntryVariableOffset = 216;
constexpr std::size_t kExtendedEntryEaLengthOffset = 208;

LongAdView short_ad_of_metadata_file(std::span<const std::byte> image, std::uint32_t icb_lba) {
  const std::span<const std::byte> entry = block_at(image, icb_lba);
  const std::size_t offset =
      kExtendedEntryVariableOffset + le32_at(entry, kExtendedEntryEaLengthOffset);
  return LongAdView{.length = le32_at(entry, offset) & 0x3FFFFFFFU,
                    .block = le32_at(entry, offset + 4),
                    .partition = 0};
}

// TU-22-67
TEST(ImageBuilderTest, PlacesTheTreeInTheMetadataFileWithBlockNumbersOfTheMetadataPartition) {
  const std::vector<std::byte> image = ImageBuilder{}.build();
  const LongAdView metadata_file = short_ad_of_metadata_file(image, kMetadataFileIcbLba);

  EXPECT_EQ(metadata_file.block + kPartitionStartLba, kMetadataDataLba);
  EXPECT_EQ(metadata_file.length, kMetadataPartitionBlocks * kLogicalBlockSize);
  for (const TreeDescriptor& descriptor : kFixedTreeDescriptors) {
    // ディレクトリの中身は FID の列であり、先頭の FID のタグを読む。
    const TagView tag = read_tag(image, descriptor.lba);
    EXPECT_EQ(tag.id, descriptor.tag_id) << descriptor.lba;
    EXPECT_EQ(tag.location, descriptor.block) << descriptor.lba;
  }
}

// TU-22-68
TEST(ImageBuilderTest, PointsTheFileSetAndTheFileIdentifiersAtTheMetadataPartition) {
  const std::vector<std::byte> image = ImageBuilder{}.build();
  const std::span<const std::byte> lvd = block_at(image, ImageBuilder::main_vds_lba_of(3));
  const std::span<const std::byte> root_content = block_at(image, kRootContentLba);

  const LongAdView file_set = long_ad_at(lvd, 248);
  EXPECT_EQ(file_set.block, kFileSetBlock);
  EXPECT_EQ(file_set.partition, 1U);
  for (std::size_t index = 0; index < 4; ++index) {
    EXPECT_EQ(long_ad_at(root_content, kRootFidOffsets.at(index) + kFidIcbOffset).partition, 1U)
        << index;
  }
}

// TU-22-69
TEST(ImageBuilderTest, RecordsAPhysicalAndAMetadataPartitionMap) {
  const std::vector<std::byte> image = ImageBuilder{}.build();
  const std::span<const std::byte> maps = partition_maps_of(image);

  ASSERT_EQ(maps.size(), 6U + 64U);
  EXPECT_EQ(std::to_integer<int>(maps[0]), 1);
  const std::span<const std::byte> metadata_map = maps.subspan(6);
  EXPECT_EQ(entity_identifier_of_map(metadata_map), "*UDF Metadata Partition");
  EXPECT_EQ(le32_at(metadata_map, kMetadataFileLocationOffset),
            kMetadataFileIcbLba - kPartitionStartLba);
  EXPECT_EQ(le32_at(metadata_map, kMetadataMirrorFileLocationOffset),
            kMetadataMirrorFileIcbLba - kPartitionStartLba);
  EXPECT_EQ(le32_at(metadata_map, kMetadataBitmapFileLocationOffset), 0xFFFFFFFFU);
}

// TU-22-70
TEST(ImageBuilderTest, PointsTheExternalFileAtThePhysicalPartitionWithALongAd) {
  const std::vector<std::byte> image = ImageBuilder{}.build();
  const std::span<const std::byte> entry = block_at(image, kExternalFileIcbLba);

  // ICB Tag の Flags (BP34) の下位 3 bit が 1 = long_ad。
  EXPECT_EQ(le16_at(entry, 34) & 0x7U, 1U);
  const LongAdView extent = long_ad_at(entry, allocation_descriptors_offset(entry));
  EXPECT_EQ(extent.partition, 0U);
  EXPECT_EQ(extent.block + kPartitionStartLba, kExternalFileDataLba);
  EXPECT_EQ(extent.length, kExternalFileContent.size());
  const std::span<const std::byte> data = block_at(image, kExternalFileDataLba);
  std::string content;
  for (const std::byte value : data.first(kExternalFileContent.size())) {
    content.push_back(static_cast<char>(std::to_integer<unsigned char>(value)));
  }
  EXPECT_EQ(content, kExternalFileContent);
}

// TU-22-71
TEST(ImageBuilderTest, DuplicatesTheMetadataFileIntoTheMirrorFile) {
  const std::vector<std::byte> image = ImageBuilder{}.build();
  const LongAdView metadata_file = short_ad_of_metadata_file(image, kMetadataFileIcbLba);
  const LongAdView mirror_file = short_ad_of_metadata_file(image, kMetadataMirrorFileIcbLba);
  const std::span<const std::byte> maps = partition_maps_of(image);
  ASSERT_EQ(maps.size(), 6U + 64U);
  const std::span<const std::byte> metadata_map = maps.subspan(6);

  EXPECT_NE(mirror_file.block, metadata_file.block);
  EXPECT_EQ(mirror_file.block + kPartitionStartLba, kMetadataMirrorDataLba);
  const std::span<const std::byte> bytes(image);
  const std::size_t length = std::size_t{kMetadataPartitionBlocks} * kLogicalBlockSize;
  EXPECT_TRUE(std::ranges::equal(
      bytes.subspan(std::size_t{kMetadataDataLba} * kLogicalBlockSize, length),
      bytes.subspan(std::size_t{kMetadataMirrorDataLba} * kLogicalBlockSize, length)));
  EXPECT_EQ(std::to_integer<int>(metadata_map[kMetadataFlagsOffset]) & 1, 1);
}

// TU-22-72
TEST(ImageBuilderTest, SharesTheMetadataFileExtentWithTheMirrorFileForALargeTree) {
  constexpr std::uint32_t kBranchFactor = 2;
  constexpr std::uint32_t kDepth = 2;
  const std::vector<std::byte> image =
      ImageBuilder{}
          .with_large_tree(kBranchFactor, kDepth)
          .with_total_blocks(ImageBuilder::large_tree_required_blocks(kBranchFactor, kDepth))
          .build();
  const LongAdView metadata_file = short_ad_of_metadata_file(image, kMetadataFileIcbLba);
  const LongAdView mirror_file = short_ad_of_metadata_file(image, kMetadataMirrorFileIcbLba);
  const std::span<const std::byte> maps = partition_maps_of(image);
  ASSERT_EQ(maps.size(), 6U + 64U);
  const std::span<const std::byte> metadata_map = maps.subspan(6);

  EXPECT_EQ(metadata_file.block + kPartitionStartLba, kDefaultAnchorLba + 1);
  EXPECT_GT(metadata_file.length, 0U);
  EXPECT_EQ(mirror_file.block, metadata_file.block);
  EXPECT_EQ(mirror_file.length, metadata_file.length);
  EXPECT_EQ(std::to_integer<int>(metadata_map[kMetadataFlagsOffset]) & 1, 0);
}

// TU-22-73
TEST(ImageBuilderTest, PlacesTheTreeInThePhysicalPartitionForAPhysicalPartitionMap) {
  const std::vector<std::byte> image =
      ImageBuilder{}.with_partition_map(PartitionMapKind::kPhysical).build();
  const std::span<const std::byte> lvd = block_at(image, ImageBuilder::main_vds_lba_of(3));

  EXPECT_TRUE(block_is_zero(image, kMetadataFileIcbLba));
  const LongAdView file_set = long_ad_at(lvd, 248);
  EXPECT_EQ(file_set.block, kFileSetLba - kPartitionStartLba);
  EXPECT_EQ(file_set.partition, 0U);
  EXPECT_EQ(read_tag(image, kFileSetLba).location, kFileSetLba - kPartitionStartLba);
}

// TU-22-74
TEST(ImageBuilderTest, PlacesTheRequestedExtendedAttributesInTheRegularFileEntry) {
  const std::vector<std::byte> attributes = encode_rurifs_xattr_attribute(
      "user.foo", std::vector<std::byte>{std::byte{'b'}, std::byte{'a'}, std::byte{'r'}});
  const std::vector<std::byte> image =
      ImageBuilder{}.with_regular_file_extended_attributes(attributes).build();
  const std::span<const std::byte> entry = block_at(image, kRegularFileIcbLba);

  const std::vector<std::byte> header = build_extended_attribute_header(kRegularFileIcbBlock, 0, 0);
  ASSERT_EQ(le32_at(entry, kLengthOfExtendedAttributesOffset), header.size() + attributes.size());
  EXPECT_TRUE(std::ranges::equal(entry.subspan(kFileEntryVariableOffset, header.size()), header));
  EXPECT_TRUE(std::ranges::equal(
      entry.subspan(kFileEntryVariableOffset + header.size(), attributes.size()), attributes));
}

// TU-22-75
TEST(ImageBuilderTest, AddsACharacterDeviceWithItsDeviceNumbers) {
  constexpr std::uint32_t kMajor = 10;
  constexpr std::uint32_t kMinor = 200;
  const std::vector<std::byte> image = ImageBuilder{}.with_character_device(kMajor, kMinor).build();
  const std::span<const std::byte> root_content = block_at(image, kRootContentLba);
  const std::span<const std::byte> entry = block_at(image, kCharacterDeviceIcbLba);

  EXPECT_EQ(long_ad_at(root_content, kRootFidOffsets.at(4) + kFidIcbOffset).block,
            kCharacterDeviceIcbBlock);
  // ICB Tag の File Type (BP27)。
  EXPECT_EQ(std::to_integer<int>(entry[27]), 7);
  const std::vector<std::byte> attribute = encode_device_specification_attribute(kMajor, kMinor);
  const std::size_t header_size = build_extended_attribute_header(0, 0, 0).size();
  EXPECT_TRUE(std::ranges::equal(
      entry.subspan(kFileEntryVariableOffset + header_size, attribute.size()), attribute));
}

// TU-22-76
TEST(ImageBuilderTest, PlacesTheContentOfALargeTreeFileInThePhysicalPartition) {
  constexpr std::uint32_t kBranchFactor = 2;
  constexpr std::uint32_t kDepth = 1;
  constexpr std::uint32_t kContentSize = 16;
  const std::vector<std::byte> image =
      ImageBuilder{}
          .with_large_tree(kBranchFactor, kDepth, kContentSize)
          .with_total_blocks(
              ImageBuilder::large_tree_required_blocks(kBranchFactor, kDepth, kContentSize))
          .build();
  // ツリーは LBA 257 から File Set Descriptor・ルートの File Entry・末端のファイル 2 件の順に並ぶ。
  constexpr std::uint32_t kFirstFileLba = kDefaultAnchorLba + 1 + 2;
  const std::span<const std::byte> entry = block_at(image, kFirstFileLba);

  EXPECT_EQ(le16_at(entry, 34) & 0x7U, 1U);
  EXPECT_EQ(le32_at(entry, kLengthOfAllocationDescriptorsOffset), 16U);
  const LongAdView extent = long_ad_at(entry, allocation_descriptors_offset(entry));
  EXPECT_EQ(extent.partition, 0U);
  EXPECT_EQ(extent.length, kContentSize);
  const std::span<const std::byte> data = block_at(image, extent.block + kPartitionStartLba);
  EXPECT_TRUE(std::ranges::all_of(data.first(kContentSize),
                                  [](std::byte value) { return value == std::byte{'x'}; }));
}

// TU-22-77
TEST(ImageBuilderTest, WritesASecondPartitionAndItsPartitionMap) {
  constexpr std::uint32_t kReadOnly = 1;
  constexpr std::uint32_t kOverwritable = 4;
  const std::vector<std::byte> image = ImageBuilder{}.with_second_partition(kReadOnly).build();

  const std::span<const std::byte> first = block_at(image, ImageBuilder::main_vds_lba_of(2));
  EXPECT_EQ(le16_at(first, 22), 0U);
  EXPECT_EQ(le32_at(first, 184), kOverwritable);
  EXPECT_EQ(le32_at(first, 188), kPartitionStartLba);
  EXPECT_EQ(le32_at(first, 192), kSecondPartitionStartLba - kPartitionStartLba);

  const std::span<const std::byte> second = block_at(image, ImageBuilder::main_vds_lba_of(3));
  EXPECT_EQ(read_tag(image, ImageBuilder::main_vds_lba_of(3)).id, 5);
  EXPECT_EQ(le16_at(second, 22), kSecondPartitionNumber);
  EXPECT_EQ(le32_at(second, 184), kReadOnly);
  EXPECT_EQ(le32_at(second, 188), kSecondPartitionStartLba);
  EXPECT_EQ(le32_at(second, 192), kDefaultTotalBlocks - kSecondPartitionStartLba);

  const std::span<const std::byte> lvd = block_at(image, ImageBuilder::main_vds_lba_of(4));
  ASSERT_EQ(le32_at(lvd, 264), 6U + 64U + 6U);
  EXPECT_EQ(le32_at(lvd, 268), 3U);
  const std::span<const std::byte> last_map = lvd.subspan(440 + 6 + 64, 6);
  EXPECT_EQ(std::to_integer<unsigned>(last_map[0]), 1U);
  EXPECT_EQ(le16_at(last_map, 4), kSecondPartitionNumber);
}

// TU-22-78
TEST(ImageBuilderTest, WritesThePartitionAccessType) {
  constexpr std::uint32_t kOverwritable = 4;
  const std::vector<std::byte> image =
      ImageBuilder{}.with_partition_access_type(kOverwritable).build();

  const std::span<const std::byte> partition = block_at(image, ImageBuilder::main_vds_lba_of(2));
  EXPECT_EQ(le32_at(partition, 184), kOverwritable);
}

// TU-22-79
TEST(ImageBuilderTest, WritesTheUnallocatedSpaceLengthsOfThePartitionHeader) {
  const std::vector<std::byte> image = ImageBuilder{}.with_unallocated_space(2048, 4096).build();

  const std::span<const std::byte> partition = block_at(image, ImageBuilder::main_vds_lba_of(2));
  EXPECT_EQ(le32_at(partition, 56), 2048U);
  EXPECT_EQ(le32_at(partition, 64), 4096U);
}

// TU-22-80
TEST(ImageBuilderTest, WritesTheDomainFlagsOfTheLogicalVolumeAndTheFileSet) {
  const std::vector<std::byte> image = ImageBuilder{}.with_domain_flags(1, 2).build();

  const std::span<const std::byte> lvd = block_at(image, ImageBuilder::main_vds_lba_of(3));
  EXPECT_EQ(std::to_integer<unsigned>(lvd[216 + 24 + 2]), 1U);
  const std::span<const std::byte> fsd = block_at(image, kFileSetLba);
  EXPECT_EQ(std::to_integer<unsigned>(fsd[416 + 24 + 2]), 2U);
}

// TU-22-84
TEST(ImageBuilderTest, WritesANextUniqueIdAboveEveryDefaultUniqueId) {
  // When
  const std::vector<std::byte> image = ImageBuilder{}.build();

  // Then
  const std::span<const std::byte> integrity = block_at(image, kLvidLba);
  EXPECT_EQ(le32_at(integrity, 40), 16U);
  EXPECT_EQ(le32_at(integrity, 44), 1U);
}

// TU-22-85
TEST(ImageBuilderTest, WritesTheGivenNextUniqueId) {
  // When
  const std::vector<std::byte> image = ImageBuilder{}.with_next_unique_id(17).build();

  // Then
  const std::span<const std::byte> integrity = block_at(image, kLvidLba);
  EXPECT_EQ(le32_at(integrity, 40), 17U);
  EXPECT_EQ(le32_at(integrity, 44), 0U);
}

// TU-22-81
TEST(ImageBuilderTest, PlacesTheSpaceBitmaps) {
  constexpr std::uint16_t kSpaceBitmapTagId = 264;
  constexpr std::uint16_t kFileEntryTagId = 261;
  constexpr std::size_t kAllocationDescriptorsOffset = 176;
  const std::vector<std::byte> image = ImageBuilder{}.with_space_bitmaps().build();

  const std::span<const std::byte> partition = block_at(image, ImageBuilder::main_vds_lba_of(2));
  EXPECT_EQ(le32_at(partition, 68), kSpaceBitmapLba - kPartitionStartLba);
  const std::span<const std::byte> bitmap = block_at(image, kSpaceBitmapLba);
  EXPECT_EQ(le16_at(bitmap, 0), kSpaceBitmapTagId);
  EXPECT_EQ(le32_at(partition, 64), 24U + le32_at(bitmap, 20));

  const std::span<const std::byte> metadata_map = partition_maps_of(image).subspan(6);
  EXPECT_EQ(le32_at(metadata_map, kMetadataBitmapFileLocationOffset),
            kMetadataBitmapFileIcbLba - kPartitionStartLba);
  const std::span<const std::byte> entry = block_at(image, kMetadataBitmapFileIcbLba);
  EXPECT_EQ(le16_at(entry, 0), kFileEntryTagId);
  EXPECT_EQ(le32_at(entry, kAllocationDescriptorsOffset + 4),
            kMetadataBitmapLba - kPartitionStartLba);
  EXPECT_EQ(le16_at(block_at(image, kMetadataBitmapLba), 0), kSpaceBitmapTagId);
}

// TU-22-89
TEST(ImageBuilderTest, ClearsTheDuplicateMetadataFlagWithSpaceBitmaps) {
  constexpr std::size_t kFlagsOffset = 58;
  const std::vector<std::byte> plain = ImageBuilder{}.build();
  const std::vector<std::byte> writable = ImageBuilder{}.with_space_bitmaps().build();

  EXPECT_EQ(std::to_integer<unsigned>(partition_maps_of(plain).subspan(6)[kFlagsOffset]) & 1U, 1U);
  EXPECT_EQ(std::to_integer<unsigned>(partition_maps_of(writable).subspan(6)[kFlagsOffset]) & 1U,
            0U);
}

// TU-22-90
TEST(ImageBuilderTest, PlacesTheRequestedContentInTheRegularFileEntry) {
  // Given
  const std::string content(1000, 'A');

  // When
  const std::vector<std::byte> image = ImageBuilder{}.with_regular_file_content(content).build();

  // Then
  const std::span<const std::byte> entry = block_at(image, kRegularFileIcbLba);
  constexpr std::size_t kInformationLengthOffset = 56;
  EXPECT_EQ(le32_at(entry, kInformationLengthOffset), content.size());
  EXPECT_TRUE(std::ranges::equal(entry.subspan(kFileEntryVariableOffset, content.size()),
                                 std::as_bytes(std::span{content})));
}

}  // namespace
}  // namespace rurifs::image
