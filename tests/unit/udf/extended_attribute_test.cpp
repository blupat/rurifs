#include "blurayfs/udf/extended_attribute.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/types.hpp"
#include "support/image/icb_builder.hpp"

namespace blurayfs {
namespace {

constexpr LogicalBlockAddress kLocation{.logical_block_number = 40,
                                        .partition_reference_number = 0};

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

void append(std::vector<std::byte>& space, const std::vector<std::byte>& part) {
  space.insert(space.end(), part.begin(), part.end());
}

std::vector<std::byte> implementation_use(std::string_view identifier, std::string_view use,
                                          bool corrupt_header_checksum = false) {
  const std::vector<std::byte> bytes = to_bytes(use);
  return image::encode_implementation_use_attribute(identifier, bytes, corrupt_header_checksum);
}

void set_attribute_length(std::vector<std::byte>& attribute, std::uint32_t length) {
  for (std::size_t index = 0; index < 4; ++index) {
    attribute[8 + index] = static_cast<std::byte>((length >> (8U * index)) & 0xFFU);
  }
}

struct Parsed {
  Logger logger;
  ParseFailureLog failures{16};
  std::vector<RawExtendedAttribute> attributes;

  void run(const std::vector<std::byte>& space,
           ExtendedAttributeSpace origin = ExtendedAttributeSpace::kEmbedded,
           ExtendedAttributeParser::Limits limits = {}) {
    const ExtendedAttributeParser parser(logger, limits);
    attributes = parser.parse(space, origin, kLocation, failures, "/BDMV/index.bdmv");
  }
};

// TU-39-01
TEST(ExtendedAttributeParserTest, ReturnsNothingForAnEmptySpace) {
  Parsed parsed;
  parsed.run({});

  EXPECT_TRUE(parsed.attributes.empty());
  EXPECT_TRUE(parsed.failures.empty());
}

// TU-39-02
TEST(ExtendedAttributeParserTest, ReturnsNothingForAHeaderWithoutAttributes) {
  Parsed parsed;
  parsed.run(image::build_extended_attribute_header(40, 24, 0));

  EXPECT_TRUE(parsed.attributes.empty());
  EXPECT_TRUE(parsed.failures.empty());
}

// TU-39-03
TEST(ExtendedAttributeParserTest, ReadsAnImplementationUseAttributeAfterTheHeader) {
  std::vector<std::byte> space = image::build_extended_attribute_header(40, 24, 0);
  append(space, implementation_use("*test id", "AB"));

  Parsed parsed;
  parsed.run(space);

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].type, kImplementationUseAttributeType);
  EXPECT_EQ(parsed.attributes[0].subtype, 1U);
  ASSERT_TRUE(parsed.attributes[0].identifier.has_value());
  EXPECT_EQ(*parsed.attributes[0].identifier, "*test id");
  EXPECT_EQ(parsed.attributes[0].payload, to_bytes("AB"));
  EXPECT_TRUE(parsed.failures.empty());
}

// TU-39-04
TEST(ExtendedAttributeParserTest, KeepsTheRecordedOrder) {
  std::vector<std::byte> space = image::build_extended_attribute_header(40, 24, 0);
  append(space, implementation_use("*test id", "first"));
  append(space, implementation_use("*test id", "second"));
  append(space, implementation_use("*test id", "third"));

  Parsed parsed;
  parsed.run(space);

  ASSERT_EQ(parsed.attributes.size(), 3U);
  EXPECT_EQ(parsed.attributes[0].payload, to_bytes("first"));
  EXPECT_EQ(parsed.attributes[1].payload, to_bytes("second"));
  EXPECT_EQ(parsed.attributes[2].payload, to_bytes("third"));
}

// TU-39-05
TEST(ExtendedAttributeParserTest, ReadsADeviceSpecificationAttribute) {
  Parsed parsed;
  parsed.run(image::encode_device_specification_attribute(8, 3));

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].type, kDeviceSpecificationAttributeType);
  EXPECT_FALSE(parsed.attributes[0].identifier.has_value());
  const std::optional<DeviceNumbers> numbers = device_numbers_of(parsed.attributes[0]);
  ASSERT_TRUE(numbers.has_value());
  EXPECT_EQ(numbers->major, 8U);
  EXPECT_EQ(numbers->minor, 3U);
}

// TU-39-06
TEST(ExtendedAttributeParserTest, ReadsAFileTimesAttribute) {
  const std::vector<std::byte> times = image::encode_timestamp(2026, 8, 30, 3, 48, 45);

  Parsed parsed;
  parsed.run(image::encode_file_times_attribute(kFileTimeExistenceCreation, times));

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].type, kFileTimesAttributeType);
}

// TU-39-07
TEST(ExtendedAttributeParserTest, ReadsAnApplicationUseAttribute) {
  const std::vector<std::byte> use = to_bytes("AB");

  Parsed parsed;
  parsed.run(image::encode_application_use_attribute("*app id", use));

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].type, kApplicationUseAttributeType);
  ASSERT_TRUE(parsed.attributes[0].identifier.has_value());
  EXPECT_EQ(*parsed.attributes[0].identifier, "*app id");
}

// TU-39-08
TEST(ExtendedAttributeParserTest, ReadsASpaceThatHasNoHeaderDescriptor) {
  Parsed parsed;
  parsed.run(implementation_use("*test id", "AB"));

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].payload, to_bytes("AB"));
}

// TU-39-09
TEST(ExtendedAttributeParserTest, ReadsTheAttributesAfterABrokenHeaderDescriptor) {
  std::vector<std::byte> space = image::build_extended_attribute_header(40, 24, 0, true);
  append(space, implementation_use("*test id", "AB"));

  Parsed parsed;
  parsed.run(space);

  // EAHD の中身 (位置欄) を使わないため、壊れていても後続の属性は読める。
  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].payload, to_bytes("AB"));
}

// TU-39-10
TEST(ExtendedAttributeParserTest, StopsAtAnAttributeShorterThanItsCommonPart) {
  std::vector<std::byte> broken = image::encode_generic_extended_attribute(99, 1, {});
  set_attribute_length(broken, 11);

  std::vector<std::byte> space = implementation_use("*test id", "AB");
  append(space, broken);
  append(space, implementation_use("*test id", "unreachable"));

  Parsed parsed;
  parsed.run(space);

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].payload, to_bytes("AB"));
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kTruncated);
  EXPECT_EQ(parsed.failures.entries()[0].error, ErrorCode::kTruncatedDescriptor);
  EXPECT_EQ(parsed.failures.entries()[0].descriptor, "ExtendedAttribute");
}

// TU-39-11
TEST(ExtendedAttributeParserTest, StopsAtALengthThatIsNotAMultipleOfFour) {
  std::vector<std::byte> broken = image::encode_generic_extended_attribute(99, 1, {});
  set_attribute_length(broken, 13);

  Parsed parsed;
  parsed.run(broken);

  EXPECT_TRUE(parsed.attributes.empty());
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kTruncated);
}

// TU-39-12
TEST(ExtendedAttributeParserTest, StopsAtALengthThatExceedsTheSpace) {
  std::vector<std::byte> broken = image::encode_generic_extended_attribute(99, 1, {});
  set_attribute_length(broken, 16);

  Parsed parsed;
  parsed.run(broken);

  EXPECT_TRUE(parsed.attributes.empty());
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kTruncated);
}

// TU-39-13
TEST(ExtendedAttributeParserTest, StopsAtALengthOfZero) {
  std::vector<std::byte> broken = image::encode_generic_extended_attribute(99, 1, {});
  set_attribute_length(broken, 0);

  Parsed parsed;
  parsed.run(broken);

  EXPECT_TRUE(parsed.attributes.empty());
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kTruncated);
}

// TU-39-14
TEST(ExtendedAttributeParserTest, SkipsAnImplementationUseAttributeWithoutItsFixedPart) {
  // 型は 2048 だが、識別子を置く 48 バイトに満たない。
  std::vector<std::byte> short_attribute =
      image::encode_generic_extended_attribute(kImplementationUseAttributeType, 1, {});

  std::vector<std::byte> space = short_attribute;
  append(space, implementation_use("*test id", "AB"));

  Parsed parsed;
  parsed.run(space);

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].payload, to_bytes("AB"));
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kSkipped);
}

// TU-39-32
TEST(ExtendedAttributeParserTest, SkipsAnImplementationUseAttributeWithATooLongUseLength) {
  std::vector<std::byte> broken = implementation_use("*test id", "AB");
  // Implementation Use Length (BP12) を属性長を超える値にする。
  broken[12] = std::byte{0xFF};

  Parsed parsed;
  parsed.run(broken);

  EXPECT_TRUE(parsed.attributes.empty());
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kSkipped);
  EXPECT_EQ(parsed.failures.entries()[0].error, ErrorCode::kTruncatedDescriptor);
}

// TU-39-15
TEST(ExtendedAttributeParserTest, SkipsAnImplementationUseAttributeWithABrokenHeaderChecksum) {
  std::vector<std::byte> space = implementation_use("*test id", "broken", true);
  append(space, implementation_use("*test id", "sound"));

  Parsed parsed;
  parsed.run(space);

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].payload, to_bytes("sound"));
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kSkipped);
  EXPECT_EQ(parsed.failures.entries()[0].error, ErrorCode::kBadTagChecksum);
}

// TU-39-16
TEST(ExtendedAttributeParserTest, SkipsAnApplicationUseAttributeWithABrokenHeaderChecksum) {
  const std::vector<std::byte> use = to_bytes("AB");

  Parsed parsed;
  parsed.run(image::encode_application_use_attribute("*app id", use, true));

  EXPECT_TRUE(parsed.attributes.empty());
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].error, ErrorCode::kBadTagChecksum);
}

// TU-39-17
TEST(ExtendedAttributeParserTest, DropsAnAlternatePermissionsAttribute) {
  Parsed parsed;
  parsed.run(image::encode_generic_extended_attribute(kAlternatePermissionsAttributeType, 1,
                                                      to_bytes("AB")));

  EXPECT_TRUE(parsed.attributes.empty());
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].error, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kSkipped);
}

// TU-39-18
TEST(ExtendedAttributeParserTest, KeepsAnAttributeOfAnUnknownType) {
  Parsed parsed;
  // 可変部は 4 の倍数へ切り上げて記録されるため、4 バイトちょうどの値で確かめる。
  parsed.run(image::encode_generic_extended_attribute(99, 7, to_bytes("ABCD")));

  ASSERT_EQ(parsed.attributes.size(), 1U);
  EXPECT_EQ(parsed.attributes[0].type, 99U);
  EXPECT_EQ(parsed.attributes[0].subtype, 7U);
  EXPECT_FALSE(parsed.attributes[0].identifier.has_value());
  EXPECT_EQ(parsed.attributes[0].payload, to_bytes("ABCD"));
}

// TU-39-19
TEST(ExtendedAttributeParserTest, ReadsUpToTheAttributeLimit) {
  std::vector<std::byte> space;
  for (std::uint32_t index = 0; index < 1024; ++index) {
    append(space, image::encode_generic_extended_attribute(99, 1, {}));
  }

  Parsed parsed;
  parsed.run(space);

  EXPECT_EQ(parsed.attributes.size(), 1024U);
  EXPECT_TRUE(parsed.failures.empty());
}

// TU-39-20
TEST(ExtendedAttributeParserTest, StopsAtTheAttributeLimit) {
  std::vector<std::byte> space;
  for (std::uint32_t index = 0; index < 1025; ++index) {
    append(space, image::encode_generic_extended_attribute(99, 1, {}));
  }

  Parsed parsed;
  parsed.run(space);

  EXPECT_EQ(parsed.attributes.size(), 1024U);
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].action, FailureAction::kTruncated);
}

// TU-39-21
TEST(ExtendedAttributeParserTest, RecordsWhichSpaceTheAttributeCameFrom) {
  const std::vector<std::byte> space = implementation_use("*test id", "AB");

  Parsed embedded;
  embedded.run(space, ExtendedAttributeSpace::kEmbedded);
  ASSERT_EQ(embedded.attributes.size(), 1U);
  EXPECT_EQ(embedded.attributes[0].space, ExtendedAttributeSpace::kEmbedded);

  Parsed icb;
  icb.run(space, ExtendedAttributeSpace::kIcb);
  ASSERT_EQ(icb.attributes.size(), 1U);
  EXPECT_EQ(icb.attributes[0].space, ExtendedAttributeSpace::kIcb);
}

// TU-39-22
TEST(ExtendedAttributeTest, ReadsTheDeviceNumbers) {
  Parsed parsed;
  parsed.run(image::encode_device_specification_attribute(259, 1));

  ASSERT_EQ(parsed.attributes.size(), 1U);
  const std::optional<DeviceNumbers> numbers = device_numbers_of(parsed.attributes[0]);
  ASSERT_TRUE(numbers.has_value());
  EXPECT_EQ(numbers->major, 259U);
  EXPECT_EQ(numbers->minor, 1U);
}

// TU-39-23
TEST(ExtendedAttributeTest, ReadsNoDeviceNumbersFromATooShortPayload) {
  RawExtendedAttribute attribute;
  attribute.type = kDeviceSpecificationAttributeType;
  attribute.payload = to_bytes("1234567");  // Implementation Use Length 4 + Major 4 に足りない

  EXPECT_FALSE(device_numbers_of(attribute).has_value());
}

// TU-39-24
TEST(ExtendedAttributeTest, ReadsTheCreationTime) {
  const std::vector<std::byte> times = image::encode_timestamp(2026, 8, 30, 3, 48, 45);

  Parsed parsed;
  parsed.run(image::encode_file_times_attribute(kFileTimeExistenceCreation, times));

  ASSERT_EQ(parsed.attributes.size(), 1U);
  const Result<std::optional<Timestamp>> result = creation_time_of(parsed.attributes[0]);
  const std::optional<Timestamp>* recorded = result.value_or_null();
  ASSERT_NE(recorded, nullptr);
  ASSERT_TRUE(recorded->has_value());
  EXPECT_EQ((*recorded)->year, 2026);
  EXPECT_EQ((*recorded)->month, 8U);
  EXPECT_EQ((*recorded)->day, 30U);
  EXPECT_EQ((*recorded)->hour, 3U);
  EXPECT_EQ((*recorded)->minute, 48U);
  EXPECT_EQ((*recorded)->second, 45U);
}

// TU-39-25
TEST(ExtendedAttributeTest, ReadsNoCreationTimeWhenItIsNotRecorded) {
  const std::vector<std::byte> times = image::encode_timestamp(2026, 8, 30, 3, 48, 45);

  Parsed parsed;
  parsed.run(image::encode_file_times_attribute(0, times));

  ASSERT_EQ(parsed.attributes.size(), 1U);
  const Result<std::optional<Timestamp>> result = creation_time_of(parsed.attributes[0]);
  const std::optional<Timestamp>* recorded = result.value_or_null();
  ASSERT_NE(recorded, nullptr);
  // 記録されていないだけで、EA 自体は壊れていない。エラーにはしない。
  EXPECT_FALSE(recorded->has_value());
}

// TU-39-26
TEST(ExtendedAttributeTest, ReadsNoCreationTimeFromAPayloadWithoutTheExistenceField) {
  RawExtendedAttribute attribute;
  attribute.type = kFileTimesAttributeType;
  attribute.payload = to_bytes("1234");  // Data Length 4 だけで File Time Existence が無い

  const Result<std::optional<Timestamp>> result = creation_time_of(attribute);
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kTruncatedDescriptor);
}

// TU-39-27
TEST(ExtendedAttributeTest, ReadsNoCreationTimeFromATruncatedTimestamp) {
  const std::vector<std::byte> times = image::encode_timestamp(2026, 8, 30, 3, 48, 45);

  Parsed parsed;
  parsed.run(image::encode_file_times_attribute(kFileTimeExistenceCreation, times));
  ASSERT_EQ(parsed.attributes.size(), 1U);

  RawExtendedAttribute truncated = parsed.attributes[0];
  truncated.payload.resize(truncated.payload.size() - 1);
  const Result<std::optional<Timestamp>> result = creation_time_of(truncated);
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kTruncatedDescriptor);
}

// TU-39-28
TEST(ExtendedAttributeTest, ReadsNoDeviceNumbersWhenOnlyTheMinorIsTruncated) {
  RawExtendedAttribute attribute;
  attribute.type = kDeviceSpecificationAttributeType;
  // Implementation Use Length 4 + Major 4 までは読めるが Minor 4 に 1 バイト足りない。
  attribute.payload = to_bytes("12345678901");

  EXPECT_FALSE(device_numbers_of(attribute).has_value());
}

// TU-39-29
TEST(ExtendedAttributeParserTest, RecordsAFailureWithoutAPathWhenThePathIsUnknown) {
  std::vector<std::byte> broken = implementation_use("*test id", "AB");
  set_attribute_length(broken, 13);  // 4 の倍数でない

  Logger logger;
  ParseFailureLog failures{16};
  const ExtendedAttributeParser parser(logger);
  const std::vector<RawExtendedAttribute> attributes =
      parser.parse(broken, ExtendedAttributeSpace::kEmbedded, kLocation, failures, "");

  EXPECT_TRUE(attributes.empty());
  ASSERT_EQ(failures.entries().size(), 1U);
  // パスが分からない失敗も記録する。パス欄だけが空になる。
  EXPECT_FALSE(failures.entries()[0].path.has_value());
}

// TU-39-30
TEST(ExtendedAttributeParserTest, RecordsAFailureEvenWhenWarningsAreNotLogged) {
  std::vector<std::byte> broken = implementation_use("*test id", "AB");
  set_attribute_length(broken, 13);

  Logger logger;
  logger.set_level(LogLevel::kError);  // WARNING は出力対象外
  ParseFailureLog failures{16};
  const ExtendedAttributeParser parser(logger);
  const std::vector<RawExtendedAttribute> attributes =
      parser.parse(broken, ExtendedAttributeSpace::kEmbedded, kLocation, failures, "/FILE.TXT");

  EXPECT_TRUE(attributes.empty());
  // ログを出さなくても `ParseFailureLog` への記録は残る (F-11)。
  EXPECT_EQ(failures.entries().size(), 1U);
}

// TU-39-31
TEST(ExtendedAttributeParserTest, RejectsAnImplementationUseLengthShorterThanTheChecksum) {
  std::vector<std::byte> broken = implementation_use("*test id", "AB");
  // Implementation Use Length (BP12) を 0 にする。ヘッダチェックサム 2 バイトすら
  // 入らない長さであり、可変部の位置が決まらない。
  for (std::size_t index = 0; index < 4; ++index) {
    broken[12 + index] = std::byte{0};
  }

  Parsed parsed;
  parsed.run(broken);

  EXPECT_TRUE(parsed.attributes.empty());
  ASSERT_EQ(parsed.failures.entries().size(), 1U);
  EXPECT_EQ(parsed.failures.entries()[0].error, ErrorCode::kTruncatedDescriptor);
}

}  // namespace
}  // namespace blurayfs
