#include "rurifs/udf/xattr_mapper.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/extended_attribute.hpp"

namespace rurifs {
namespace {

constexpr LogicalBlockAddress kLocation{.logical_block_number = 12,
                                        .partition_reference_number = 0};

constexpr std::byte kValueFill{0x5A};

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

void append_le32(std::vector<std::byte>& out, std::uint32_t value) {
  for (std::size_t shift = 0; shift < 32; shift += 8) {
    out.push_back(static_cast<std::byte>((value >> shift) & 0xFFU));
  }
}

// 長さ欄は引数で与える。`name` / `value` の実長と食い違わせた並びも作れる。
std::vector<std::byte> rurifs_payload(std::string_view name, std::span<const std::byte> value,
                                      std::optional<std::uint32_t> declared_name_length = {},
                                      std::optional<std::uint32_t> declared_value_length = {}) {
  std::vector<std::byte> payload;
  append_le32(payload, declared_name_length.value_or(static_cast<std::uint32_t>(name.size())));
  append_le32(payload, declared_value_length.value_or(static_cast<std::uint32_t>(value.size())));
  const std::vector<std::byte> name_bytes = to_bytes(name);
  payload.insert(payload.end(), name_bytes.begin(), name_bytes.end());
  payload.insert(payload.end(), value.begin(), value.end());
  return payload;
}

RawExtendedAttribute rurifs_attribute(std::vector<std::byte> payload) {
  RawExtendedAttribute attribute;
  attribute.type = kImplementationUseAttributeType;
  attribute.identifier = std::string(kRurifsXattrIdentifier);
  attribute.payload = std::move(payload);
  return attribute;
}

RawExtendedAttribute udf_attribute(std::string_view identifier, std::vector<std::byte> payload) {
  RawExtendedAttribute attribute;
  attribute.type = kImplementationUseAttributeType;
  attribute.identifier = std::string(identifier);
  attribute.payload = std::move(payload);
  return attribute;
}

struct Mapping {
  Logger logger;
  ParseFailureLog failures{16};
  std::vector<XattrEntry> entries;
  // 空にすると「パス不明」の経路を通る。
  std::string path = "/a";

  void run(const std::vector<RawExtendedAttribute>& attributes,
           XattrMapper::Limits limits = XattrMapper::Limits{}) {
    const XattrMapper mapper(logger, limits);
    entries = mapper.map(attributes, kLocation, failures, path);
  }
};

// TU-41-01
TEST(XattrMapperTest, MapsARurifsAttribute) {
  const std::vector<std::byte> value(3, kValueFill);
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("user.foo", value))});

  ASSERT_EQ(mapping.entries.size(), 1U);
  EXPECT_EQ(mapping.entries[0].name, "user.foo");
  EXPECT_EQ(mapping.entries[0].value, value);
  EXPECT_FALSE(mapping.entries[0].read_only);
  EXPECT_TRUE(mapping.failures.entries().empty());
}

// TU-41-02
TEST(XattrMapperTest, MapsARurifsAttributeWithAnEmptyValue) {
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("user.foo", {}))});

  ASSERT_EQ(mapping.entries.size(), 1U);
  EXPECT_TRUE(mapping.entries[0].value.empty());
}

// TU-41-03
TEST(XattrMapperTest, DropsARurifsAttributeWithAnEmptyName) {
  const std::vector<std::byte> value(3, kValueFill);
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("", value))});

  EXPECT_TRUE(mapping.entries.empty());
}

// TU-41-04
TEST(XattrMapperTest, DropsARurifsAttributeWhoseLengthsExceedThePayload) {
  const std::vector<std::byte> value(3, kValueFill);
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("user.foo", value, std::nullopt, 64))});

  EXPECT_TRUE(mapping.entries.empty());
  EXPECT_FALSE(mapping.failures.entries().empty());
}

// TU-41-05
TEST(XattrMapperTest, MapsARurifsAttributeWhoseValueIsExactlyAtTheLimit) {
  const XattrMapper::Limits limits;
  const std::vector<std::byte> value(limits.max_value_bytes, kValueFill);
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("user.foo", value))});

  ASSERT_EQ(mapping.entries.size(), 1U);
  EXPECT_EQ(mapping.entries[0].value.size(), limits.max_value_bytes);
}

// TU-41-06
TEST(XattrMapperTest, DropsARurifsAttributeWhoseValueExceedsTheLimit) {
  const XattrMapper::Limits limits;
  const std::vector<std::byte> value(limits.max_value_bytes + 1, kValueFill);
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("user.foo", value))});

  EXPECT_TRUE(mapping.entries.empty());
  EXPECT_FALSE(mapping.failures.entries().empty());
}

// TU-41-07
TEST(XattrMapperTest, MapsTheDvdCgmsInfoAttribute) {
  Mapping mapping;

  mapping.run({udf_attribute("*UDF DVD CGMS Info", to_bytes("cgms"))});

  ASSERT_EQ(mapping.entries.size(), 1U);
  EXPECT_EQ(mapping.entries[0].name, "user.udf.dvd_cgms_info");
  EXPECT_EQ(mapping.entries[0].value, to_bytes("cgms"));
  EXPECT_TRUE(mapping.entries[0].read_only);
}

// TU-41-08
TEST(XattrMapperTest, MapsTheOs2EaLengthAttribute) {
  Mapping mapping;

  mapping.run({udf_attribute("*UDF OS/2 EALength", to_bytes("len"))});

  ASSERT_EQ(mapping.entries.size(), 1U);
  EXPECT_EQ(mapping.entries[0].name, "user.udf.os2_ealength");
  EXPECT_TRUE(mapping.entries[0].read_only);
}

// TU-41-09
TEST(XattrMapperTest, MapsTheMacAttributes) {
  Mapping mapping;

  mapping.run({udf_attribute("*UDF Mac VolumeInfo", to_bytes("vol")),
               udf_attribute("*UDF Mac FinderInfo", to_bytes("fnd"))});

  ASSERT_EQ(mapping.entries.size(), 2U);
  EXPECT_EQ(mapping.entries[0].name, "user.udf.mac_volumeinfo");
  EXPECT_EQ(mapping.entries[1].name, "user.udf.mac_finderinfo");
}

// TU-41-10
TEST(XattrMapperTest, MapsTheOs400DirInfoAttribute) {
  Mapping mapping;

  mapping.run({udf_attribute("*UDF OS/400 DirInfo", to_bytes("dir"))});

  ASSERT_EQ(mapping.entries.size(), 1U);
  EXPECT_EQ(mapping.entries[0].name, "user.udf.os400_dirinfo");
}

// TU-41-11
TEST(XattrMapperTest, DropsTheFreeSpaceAttributes) {
  Mapping mapping;

  mapping.run({udf_attribute("*UDF FreeEASpace", to_bytes("....")),
               udf_attribute("*UDF FreeAppEASpace", to_bytes("...."))});

  EXPECT_TRUE(mapping.entries.empty());
}

// TU-41-12
TEST(XattrMapperTest, DropsAnAttributeWithAnUnknownIdentifier) {
  Mapping mapping;

  mapping.run({udf_attribute("*Some Other Writer", to_bytes("data"))});

  EXPECT_TRUE(mapping.entries.empty());
}

// TU-41-13
TEST(XattrMapperTest, DropsAnAttributeWithoutAnIdentifier) {
  RawExtendedAttribute attribute;
  attribute.type = kDeviceSpecificationAttributeType;
  attribute.payload = to_bytes("dev");
  Mapping mapping;

  mapping.run({attribute});

  EXPECT_TRUE(mapping.entries.empty());
}

// TU-41-14
TEST(XattrMapperTest, KeepsTheFirstOfTwoAttributesWithTheSameName) {
  const std::vector<std::byte> first(3, kValueFill);
  const std::vector<std::byte> second(5, std::byte{0x11});
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("user.foo", first)),
               rurifs_attribute(rurifs_payload("user.foo", second))});

  ASSERT_EQ(mapping.entries.size(), 1U);
  EXPECT_EQ(mapping.entries[0].value, first);
}

// TU-41-15
TEST(XattrMapperTest, KeepsTheRecordedOrderOfTheMappedAttributes) {
  RawExtendedAttribute without_identifier;
  without_identifier.type = kFileTimesAttributeType;
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("user.first", to_bytes("1"))),
               udf_attribute("*Some Other Writer", to_bytes("x")), without_identifier,
               udf_attribute("*UDF DVD CGMS Info", to_bytes("2"))});

  ASSERT_EQ(mapping.entries.size(), 2U);
  EXPECT_EQ(mapping.entries[0].name, "user.first");
  EXPECT_EQ(mapping.entries[1].name, "user.udf.dvd_cgms_info");
}

// TU-41-16
TEST(XattrMapperTest, ReturnsAnEmptyListForAnEmptyInput) {
  Mapping mapping;

  mapping.run({});

  EXPECT_TRUE(mapping.entries.empty());
  EXPECT_TRUE(mapping.failures.entries().empty());
}

// TU-41-17
TEST(XattrMapperTest, MapsTheSecurityAndTrustedNamespaces) {
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("security.NTACL", to_bytes("acl"))),
               rurifs_attribute(rurifs_payload("trusted.foo", to_bytes("t")))});

  ASSERT_EQ(mapping.entries.size(), 2U);
  EXPECT_EQ(mapping.entries[0].name, "security.NTACL");
  EXPECT_EQ(mapping.entries[1].name, "trusted.foo");
}

// TU-41-18
TEST(XattrMapperTest, ExposesTheAccessAclName) {
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("system.posix_acl_access", to_bytes("acl")))});

  ASSERT_EQ(mapping.entries.size(), 1U);
  EXPECT_EQ(mapping.entries[0].name, "system.posix_acl_access");
}

// TU-41-26
TEST(XattrMapperTest, DropsAnAttributeInADisallowedNamespace) {
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload("system.foo", to_bytes("v")))});

  EXPECT_TRUE(mapping.entries.empty());
}

// TU-41-19
TEST(XattrMapperTest, DropsAnAttributeWhoseNameIsTooLong) {
  const std::string name = "user." + std::string(251, 'x');
  ASSERT_EQ(name.size(), 256U);
  Mapping mapping;

  mapping.run({rurifs_attribute(rurifs_payload(name, to_bytes("v")))});

  EXPECT_TRUE(mapping.entries.empty());
}

// TU-41-20
TEST(XattrMapperTest, DropsARurifsAttributeWithAnIncompleteHeader) {
  Mapping mapping;

  mapping.run({rurifs_attribute(std::vector<std::byte>(4, std::byte{0}))});

  EXPECT_TRUE(mapping.entries.empty());
  EXPECT_FALSE(mapping.failures.entries().empty());
}

// TU-41-21
TEST(XattrMapperTest, DropsAnApplicationUseAttribute) {
  RawExtendedAttribute attribute;
  attribute.type = kApplicationUseAttributeType;
  attribute.identifier = std::string(kRurifsXattrIdentifier);
  attribute.payload = rurifs_payload("user.foo", to_bytes("v"));
  Mapping mapping;

  mapping.run({attribute});

  EXPECT_TRUE(mapping.entries.empty());
}

// TU-41-22
TEST(XattrMapperTest, DropsAnImplementationUseAttributeWithoutAnIdentifier) {
  RawExtendedAttribute attribute;
  attribute.type = kImplementationUseAttributeType;
  attribute.identifier = std::nullopt;
  attribute.payload = to_bytes("v");
  Mapping mapping;

  mapping.run({attribute});

  EXPECT_TRUE(mapping.entries.empty());
  EXPECT_TRUE(mapping.failures.entries().empty());
}

// TU-41-23
TEST(XattrMapperTest, DropsAKnownUdfAttributeWhoseValueExceedsTheLimit) {
  Mapping mapping;

  mapping.run({udf_attribute("*UDF DVD CGMS Info", std::vector<std::byte>(5, kValueFill))},
              XattrMapper::Limits{.max_value_bytes = 4});

  EXPECT_TRUE(mapping.entries.empty());
  ASSERT_EQ(mapping.failures.entries().size(), 1U);
  EXPECT_EQ(mapping.failures.entries()[0].error, ErrorCode::kUnsupportedFormat);
}

// TU-41-24
TEST(XattrMapperTest, RecordsAFailureWithoutAPathWhenThePathIsUnknown) {
  Mapping mapping;
  mapping.path.clear();

  mapping.run({rurifs_attribute(std::vector<std::byte>(4, std::byte{0}))});

  ASSERT_EQ(mapping.failures.entries().size(), 1U);
  EXPECT_FALSE(mapping.failures.entries()[0].path.has_value());
}

// TU-41-25
TEST(XattrMapperTest, RecordsAFailureEvenWhenWarningsAreDisabled) {
  Mapping mapping;
  mapping.logger.set_level(LogLevel::kError);

  mapping.run({rurifs_attribute(std::vector<std::byte>(4, std::byte{0}))});

  EXPECT_TRUE(mapping.entries.empty());
  EXPECT_EQ(mapping.failures.entries().size(), 1U);
}

}  // namespace
}  // namespace rurifs
