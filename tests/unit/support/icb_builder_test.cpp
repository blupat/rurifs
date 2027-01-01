#include "support/image/icb_builder.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "support/image/udf_crc.hpp"

namespace rurifs::image {
namespace {

std::uint16_t le16_at(std::span<const std::byte> bytes, std::size_t offset) {
  return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(bytes[offset]) |
                                    (std::to_integer<std::uint16_t>(bytes[offset + 1]) << 8U));
}

std::uint32_t le32_at(std::span<const std::byte> bytes, std::size_t offset) {
  return static_cast<std::uint32_t>(le16_at(bytes, offset)) |
         (static_cast<std::uint32_t>(le16_at(bytes, offset + 2)) << 16U);
}

std::string text_at(std::span<const std::byte> bytes, std::size_t offset, std::size_t length) {
  std::string text;
  for (std::size_t index = 0; index < length; ++index) {
    text.push_back(static_cast<char>(std::to_integer<unsigned char>(bytes[offset + index])));
  }
  return text;
}

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

// `icb_builder.cpp` の実装とは独立に、ここで別に計算する。
std::uint16_t header_checksum_of(std::span<const std::byte> attribute) {
  std::uint32_t sum = 0;
  for (std::size_t index = 0; index < 48; ++index) {
    sum += std::to_integer<std::uint32_t>(attribute[index]);
  }
  return static_cast<std::uint16_t>(sum & 0xFFFFU);
}

constexpr std::size_t kFilePermissionsOffset = 44;
constexpr std::size_t kFileExtendedAttributeIcbOffset = 112;
constexpr std::size_t kFileLengthOfExtendedAttributesOffset = 168;
constexpr std::size_t kFileLengthOfAllocationDescriptorsOffset = 172;
constexpr std::size_t kFileExtendedAttributesOffset = 176;

constexpr std::size_t kExtendedFileExtendedAttributeIcbOffset = 136;
constexpr std::size_t kExtendedFileLengthOfExtendedAttributesOffset = 208;
constexpr std::size_t kExtendedFileExtendedAttributesOffset = 216;

constexpr std::size_t kAttributeTypeOffset = 0;
constexpr std::size_t kAttributeSubtypeOffset = 4;
constexpr std::size_t kAttributeLengthOffset = 8;

constexpr std::size_t kImplementationUseLengthOffset = 12;
constexpr std::size_t kImplementationIdentifierOffset = 16;
constexpr std::size_t kImplementationUseOffset = 48;

// TU-22-37
TEST(IcbBuilderTest, WritesThePermissionsOfBothFileEntryKinds) {
  FileEntryParams params;
  params.permissions = 0x14A5;

  EXPECT_EQ(le32_at(build_file_entry(params), kFilePermissionsOffset), 0x14A5U);
  EXPECT_EQ(le32_at(build_extended_file_entry(params), kFilePermissionsOffset), 0x14A5U);
}

// TU-22-38
TEST(IcbBuilderTest, EmbedsTheExtendedAttributesBeforeTheAllocationDescriptors) {
  const std::vector<std::byte> attributes = encode_device_specification_attribute(8, 1);
  const std::vector<std::byte> descriptors = encode_short_ad(2048, 0, 40);
  FileEntryParams params;
  params.allocation_descriptors = descriptors;
  params.extended_attributes = attributes;

  const std::vector<std::byte> entry = build_file_entry(params);
  EXPECT_EQ(le32_at(entry, kFileLengthOfExtendedAttributesOffset), attributes.size());
  EXPECT_EQ(le32_at(entry, kFileLengthOfAllocationDescriptorsOffset), descriptors.size());
  const std::span<const std::byte> area =
      std::span<const std::byte>(entry).subspan(kFileExtendedAttributesOffset);
  EXPECT_TRUE(std::equal(attributes.begin(), attributes.end(), area.begin()));
  EXPECT_TRUE(std::equal(descriptors.begin(), descriptors.end(),
                         area.begin() + static_cast<std::ptrdiff_t>(attributes.size())));

  const std::vector<std::byte> extended = build_extended_file_entry(params);
  EXPECT_EQ(le32_at(extended, kExtendedFileLengthOfExtendedAttributesOffset), attributes.size());
  EXPECT_TRUE(std::equal(
      attributes.begin(), attributes.end(),
      std::span<const std::byte>(extended).subspan(kExtendedFileExtendedAttributesOffset).begin()));
}

// TU-22-39
TEST(IcbBuilderTest, PointsAtTheExtendedAttributeIcb) {
  FileEntryParams params;
  params.extended_attribute_icb_block = 77;
  params.extended_attribute_icb_partition = 1;
  params.extended_attribute_icb_length = 2048;

  const std::vector<std::byte> entry = build_file_entry(params);
  EXPECT_EQ(le32_at(entry, kFileExtendedAttributeIcbOffset), 2048U);
  EXPECT_EQ(le32_at(entry, kFileExtendedAttributeIcbOffset + 4), 77U);
  EXPECT_EQ(le16_at(entry, kFileExtendedAttributeIcbOffset + 8), 1U);

  const std::vector<std::byte> extended = build_extended_file_entry(params);
  EXPECT_EQ(le32_at(extended, kExtendedFileExtendedAttributeIcbOffset), 2048U);
  EXPECT_EQ(le32_at(extended, kExtendedFileExtendedAttributeIcbOffset + 4), 77U);
  EXPECT_EQ(le16_at(extended, kExtendedFileExtendedAttributeIcbOffset + 8), 1U);
}

// TU-22-40
TEST(IcbBuilderTest, TagsTheExtendedAttributeHeader) {
  const std::vector<std::byte> header = build_extended_attribute_header(64, 24, 0);

  EXPECT_EQ(le16_at(header, 0), 262U);
  EXPECT_EQ(le32_at(header, 12), 64U);  // Tag Location
  EXPECT_EQ(std::to_integer<std::uint8_t>(header[kTagChecksumOffset]), tag_checksum(header));
  const std::span<const std::byte> body = std::span<const std::byte>(header).subspan(kTagSize);
  EXPECT_EQ(le16_at(header, 8), crc_ccitt(body));
  EXPECT_EQ(le16_at(header, 10), body.size());
  EXPECT_EQ(le32_at(header, kTagSize), 24U);     // Implementation Attributes Location
  EXPECT_EQ(le32_at(header, kTagSize + 4), 0U);  // Application Attributes Location
}

// TU-22-41
TEST(IcbBuilderTest, CorruptsOnlyTheChecksumOfTheExtendedAttributeHeader) {
  const std::vector<std::byte> sound = build_extended_attribute_header(64, 24, 0);
  const std::vector<std::byte> broken = build_extended_attribute_header(64, 24, 0, true);

  const auto sound_checksum = std::to_integer<std::uint8_t>(sound[kTagChecksumOffset]);
  const auto broken_checksum = std::to_integer<std::uint8_t>(broken[kTagChecksumOffset]);
  EXPECT_EQ(broken_checksum, static_cast<std::uint8_t>(sound_checksum + 1));
  EXPECT_NE(broken_checksum, tag_checksum(broken));
  EXPECT_EQ(le16_at(broken, 8), crc_ccitt(std::span<const std::byte>(broken).subspan(kTagSize)));
}

// TU-22-42
TEST(IcbBuilderTest, EncodesAnImplementationUseAttribute) {
  const std::vector<std::byte> use = to_bytes("payload");
  const std::vector<std::byte> attribute =
      encode_implementation_use_attribute("*test id", std::span<const std::byte>(use));

  EXPECT_EQ(le32_at(attribute, kAttributeTypeOffset), 2048U);
  EXPECT_EQ(std::to_integer<std::uint8_t>(attribute[kAttributeSubtypeOffset]), 1U);
  const std::uint32_t length = le32_at(attribute, kAttributeLengthOffset);
  EXPECT_EQ(length, attribute.size());
  EXPECT_EQ(length % 4U, 0U);
  // Implementation Use はヘッダチェックサム 2 バイトを含む長さで書く。
  EXPECT_EQ(le32_at(attribute, kImplementationUseLengthOffset), 2U + use.size());
  EXPECT_EQ(text_at(attribute, kImplementationIdentifierOffset + 1, 8), "*test id");
  EXPECT_EQ(le16_at(attribute, kImplementationUseOffset), header_checksum_of(attribute));
  EXPECT_EQ(text_at(attribute, kImplementationUseOffset + 2, use.size()), "payload");
}

// TU-22-43
TEST(IcbBuilderTest, CorruptsOnlyTheHeaderChecksumOfAnImplementationUseAttribute) {
  const std::vector<std::byte> use = to_bytes("payload");
  const std::vector<std::byte> sound =
      encode_implementation_use_attribute("*test id", std::span<const std::byte>(use));
  const std::vector<std::byte> broken =
      encode_implementation_use_attribute("*test id", std::span<const std::byte>(use), true);

  EXPECT_EQ(le16_at(broken, kImplementationUseOffset),
            static_cast<std::uint16_t>(le16_at(sound, kImplementationUseOffset) + 1));
  EXPECT_NE(le16_at(broken, kImplementationUseOffset), header_checksum_of(broken));
  EXPECT_EQ(broken.size(), sound.size());
  EXPECT_EQ(text_at(broken, kImplementationUseOffset + 2, use.size()), "payload");
}

// TU-22-48
TEST(IcbBuilderTest, EncodesAnApplicationUseAttribute) {
  const std::vector<std::byte> use = to_bytes("payload");
  const std::vector<std::byte> attribute =
      encode_application_use_attribute("*test id", std::span<const std::byte>(use));

  EXPECT_EQ(le32_at(attribute, kAttributeTypeOffset), 65536U);
  EXPECT_EQ(le16_at(attribute, kImplementationUseOffset), header_checksum_of(attribute));
}

// TU-22-44
TEST(IcbBuilderTest, EncodesADeviceSpecificationAttribute) {
  const std::vector<std::byte> attribute = encode_device_specification_attribute(8, 3);

  EXPECT_EQ(le32_at(attribute, kAttributeTypeOffset), 12U);
  EXPECT_EQ(le32_at(attribute, kAttributeLengthOffset), 24U);
  EXPECT_EQ(attribute.size(), 24U);
  EXPECT_EQ(le32_at(attribute, 12), 0U);  // Implementation Use Length
  EXPECT_EQ(le32_at(attribute, 16), 8U);  // Major Device Number
  EXPECT_EQ(le32_at(attribute, 20), 3U);  // Minor Device Number
}

// TU-22-45
TEST(IcbBuilderTest, EncodesAFileTimesAttribute) {
  const std::vector<std::byte> times = encode_timestamp(2026, 8, 30, 3, 48, 45);
  const std::vector<std::byte> attribute =
      encode_file_times_attribute(1, std::span<const std::byte>(times));

  EXPECT_EQ(le32_at(attribute, kAttributeTypeOffset), 5U);
  EXPECT_EQ(le32_at(attribute, kAttributeLengthOffset), attribute.size());
  EXPECT_EQ(le32_at(attribute, 12), 4U + times.size());  // Data Length
  EXPECT_EQ(le32_at(attribute, 16), 1U);                 // File Time Existence
  EXPECT_TRUE(std::equal(times.begin(), times.end(),
                         std::span<const std::byte>(attribute).subspan(20).begin()));
}

// TU-22-51
TEST(IcbBuilderTest, EncodesTheGivenTypeAndTimezone) {
  const std::vector<std::byte> given = encode_timestamp(2026, 9, 26, 18, 10, 19, 0x121C);
  const std::vector<std::byte> fallback = encode_timestamp(2026, 9, 26, 18, 10, 19);

  EXPECT_EQ(le16_at(given, 0), 0x121CU);
  EXPECT_EQ(le16_at(fallback, 0), 0x1000U);
}

// TU-22-52
TEST(IcbBuilderTest, WritesTheModificationMonthOnlyIntoTheModificationTime) {
  constexpr std::size_t kFileEntryAccessTimeOffset = 72;
  constexpr std::size_t kTimestampSize = 12;
  constexpr std::size_t kMonthOffset = 4;
  constexpr std::size_t kExtendedFileEntryAccessTimeOffset = 80;
  const std::vector<std::byte> entry = build_file_entry({.file_type = 5,
                                                         .icb_flags = 3,
                                                         .modification_month = 13,
                                                         .attribute_month = 14,
                                                         .allocation_descriptors = {}});
  const std::vector<std::byte> extended = build_extended_file_entry(
      {.file_type = 5, .icb_flags = 3, .creation_month = 15, .allocation_descriptors = {}});

  const auto month_of = [](const std::vector<std::byte>& bytes, std::size_t first,
                           std::size_t index) {
    return std::to_integer<unsigned>(bytes[first + (index * kTimestampSize) + kMonthOffset]);
  };
  EXPECT_EQ(month_of(entry, kFileEntryAccessTimeOffset, 0), 8U);              // Access Time
  EXPECT_EQ(month_of(entry, kFileEntryAccessTimeOffset, 1), 13U);             // Modification Time
  EXPECT_EQ(month_of(entry, kFileEntryAccessTimeOffset, 2), 14U);             // Attribute Time
  EXPECT_EQ(month_of(extended, kExtendedFileEntryAccessTimeOffset, 1), 8U);   // Modification Time
  EXPECT_EQ(month_of(extended, kExtendedFileEntryAccessTimeOffset, 2), 15U);  // Creation Time
}

// TU-22-46
TEST(IcbBuilderTest, EncodesARurifsXattrAttribute) {
  const std::vector<std::byte> value = to_bytes("AB");
  const std::vector<std::byte> attribute =
      encode_rurifs_xattr_attribute("user.test", std::span<const std::byte>(value));

  EXPECT_EQ(le32_at(attribute, kAttributeTypeOffset), 2048U);
  EXPECT_EQ(text_at(attribute, kImplementationIdentifierOffset + 1, kRurifsXattrIdentifier.size()),
            kRurifsXattrIdentifier);
  EXPECT_EQ(le16_at(attribute, kImplementationUseOffset), header_checksum_of(attribute));
  EXPECT_EQ(le32_at(attribute, kImplementationUseOffset + 2), 9U);  // 名前長
  EXPECT_EQ(le32_at(attribute, kImplementationUseOffset + 6), 2U);  // 値長
  EXPECT_EQ(text_at(attribute, kImplementationUseOffset + 10, 9), "user.test");
  EXPECT_EQ(text_at(attribute, kImplementationUseOffset + 19, 2), "AB");
}

// TU-22-47
TEST(IcbBuilderTest, RoundsAnAttributeLengthUpToAMultipleOfFour) {
  const std::vector<std::byte> payload = to_bytes("abcde");
  const std::vector<std::byte> attribute =
      encode_generic_extended_attribute(9, 1, std::span<const std::byte>(payload));

  EXPECT_EQ(le32_at(attribute, kAttributeTypeOffset), 9U);
  EXPECT_EQ(le32_at(attribute, kAttributeLengthOffset), 20U);  // 12 + ceil(5, 4)
  EXPECT_EQ(attribute.size(), 20U);
  EXPECT_EQ(text_at(attribute, 12, payload.size()), "abcde");
  EXPECT_EQ(std::to_integer<std::uint8_t>(attribute[17]), 0U);
  EXPECT_EQ(std::to_integer<std::uint8_t>(attribute[18]), 0U);
  EXPECT_EQ(std::to_integer<std::uint8_t>(attribute[19]), 0U);
}

// TU-22-82
TEST(IcbBuilderTest, WritesAUniqueIdDerivedFromTheTagLocationByDefault) {
  // When
  const std::vector<std::byte> entry =
      build_file_entry({.tag_location = 5, .allocation_descriptors = {}});
  const std::vector<std::byte> extended =
      build_extended_file_entry({.tag_location = 5, .allocation_descriptors = {}});

  // Then
  EXPECT_EQ(le32_at(entry, 160), 21U);
  EXPECT_EQ(le32_at(entry, 164), 0U);
  EXPECT_EQ(le32_at(extended, 200), 21U);
  EXPECT_EQ(le32_at(extended, 204), 0U);
}

// TU-22-83
TEST(IcbBuilderTest, WritesTheGivenUniqueId) {
  // When
  const std::vector<std::byte> entry =
      build_file_entry({.tag_location = 5, .allocation_descriptors = {}, .unique_id = 77});
  const std::vector<std::byte> extended =
      build_extended_file_entry({.tag_location = 5, .allocation_descriptors = {}, .unique_id = 77});

  // Then
  EXPECT_EQ(le32_at(entry, 160), 77U);
  EXPECT_EQ(le32_at(extended, 200), 77U);
}

// TU-22-86
TEST(IcbBuilderTest, WritesTheSystemStreamDirectoryIcb) {
  // When
  const std::vector<std::byte> descriptor =
      build_file_set_descriptor({.tag_location = 2,
                                 .logical_volume_identifier = "V",
                                 .file_set_identifier = "S",
                                 .system_stream_icb_block = 7,
                                 .system_stream_icb_partition = 1});

  // Then
  EXPECT_EQ(le32_at(descriptor, 464), 2048U);
  EXPECT_EQ(le32_at(descriptor, 468), 7U);
  EXPECT_EQ(le16_at(descriptor, 472), 1U);
}

// TU-22-87
TEST(IcbBuilderTest, LeavesTheSystemStreamDirectoryIcbZeroByDefault) {
  // When
  const std::vector<std::byte> descriptor = build_file_set_descriptor(
      {.tag_location = 2, .logical_volume_identifier = "V", .file_set_identifier = "S"});

  // Then
  EXPECT_EQ(le32_at(descriptor, 464), 0U);
  EXPECT_EQ(le32_at(descriptor, 468), 0U);
  EXPECT_EQ(le16_at(descriptor, 472), 0U);
}

// TU-22-88
TEST(IcbBuilderTest, WritesTheUdfUniqueIdOfAFileIdentifier) {
  // When
  const std::vector<std::byte> descriptor =
      build_file_identifier({.icb_block = 9, .name = "a", .icb_unique_id = 0x12345678});

  // Then
  EXPECT_EQ(le32_at(descriptor, 32), 0x12345678U);
}

}  // namespace
}  // namespace rurifs::image
