#include "rurifs/udf/pathname.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/udf/byte_reader.hpp"

namespace rurifs {
namespace {

std::vector<std::byte> component(std::uint8_t type, const std::vector<std::byte>& id) {
  std::vector<std::byte> bytes;
  bytes.push_back(static_cast<std::byte>(type));
  bytes.push_back(static_cast<std::byte>(id.size()));
  bytes.push_back(std::byte{0});  // Component File Version Number (下位)
  bytes.push_back(std::byte{0});  // 同 (上位)
  bytes.insert(bytes.end(), id.begin(), id.end());
  return bytes;
}

std::vector<std::byte> cs0_8bit(std::string_view name) {
  std::vector<std::byte> bytes{std::byte{8}};
  for (const char letter : name) {
    bytes.push_back(static_cast<std::byte>(letter));
  }
  return bytes;
}

std::vector<std::byte> cs0_16bit(std::initializer_list<std::uint16_t> code_units) {
  std::vector<std::byte> bytes{std::byte{16}};
  for (const std::uint16_t unit : code_units) {
    bytes.push_back(static_cast<std::byte>(unit >> 8U));
    bytes.push_back(static_cast<std::byte>(unit & 0xFFU));
  }
  return bytes;
}

std::vector<std::byte> concat(std::initializer_list<std::vector<std::byte>> parts) {
  std::vector<std::byte> bytes;
  for (const std::vector<std::byte>& part : parts) {
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  return bytes;
}

std::vector<std::byte> name_component(std::string_view name) {
  return component(5, cs0_8bit(name));
}

std::vector<std::byte> bare_component(std::uint8_t type) { return component(type, {}); }

// TU-48-01
TEST(PathnameTest, DecodesSingleNameComponent) {
  const std::vector<std::byte> raw = name_component("foo");

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "foo");
}

// TU-48-02
TEST(PathnameTest, JoinsThreeNameComponentsWithSlashes) {
  const std::vector<std::byte> raw =
      concat({name_component("a"), name_component("b"), name_component("c")});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "a/b/c");
}

// TU-48-03
TEST(PathnameTest, DecodesAbsolutePath) {
  const std::vector<std::byte> raw = concat({bare_component(2), name_component("foo")});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "/foo");
}

// TU-48-04
TEST(PathnameTest, RestartsAtRootWhenRootComponentAppearsLater) {
  const std::vector<std::byte> raw =
      concat({name_component("a"), bare_component(2), name_component("foo")});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "/foo");
}

// TU-48-05
TEST(PathnameTest, DecodesParentComponent) {
  const std::vector<std::byte> raw = bare_component(3);

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "..");
}

// TU-48-06
TEST(PathnameTest, DecodesCurrentComponent) {
  const std::vector<std::byte> raw = bare_component(4);

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), ".");
}

// TU-48-07
TEST(PathnameTest, RejectsUnspecifiedComponentType) {
  const std::vector<std::byte> raw = concat({bare_component(1), name_component("foo")});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kUnsupportedPathComponent);
}

// TU-48-08
TEST(PathnameTest, RejectsUnknownComponentType) {
  const std::vector<std::byte> raw = concat({name_component("foo"), bare_component(6)});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kUnsupportedPathComponent);
}

// TU-48-09
TEST(PathnameTest, DecodesEmptyInputAsEmptyPath) {
  const std::vector<std::byte> raw;

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "");
}

// TU-48-10
TEST(PathnameTest, StopsBeforeATrailingRemainder) {
  std::vector<std::byte> raw = name_component("a");
  raw.push_back(std::byte{5});
  raw.push_back(std::byte{0});
  raw.push_back(std::byte{0});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "a");
}

// TU-48-11
TEST(PathnameTest, RejectsIdentifierLongerThanTheRemainder) {
  std::vector<std::byte> raw = name_component("a");
  raw[1] = std::byte{20};

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kTruncatedDescriptor);
}

// TU-48-12
TEST(PathnameTest, DecodesSixteenBitComponentIdentifier) {
  const std::vector<std::byte> raw = component(5, cs0_16bit({0x3042, 0x3044}));

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "\xE3\x81\x82\xE3\x81\x84");
}

// TU-48-13
TEST(PathnameTest, KeepsTheSeparatorForAnEmptyName) {
  const std::vector<std::byte> raw = concat({name_component("a"), component(5, {})});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "a/");
}

// TU-48-18
TEST(PathnameTest, TreatsACompressionId254ComponentAsAnEmptyElement) {
  const std::vector<std::byte> raw =
      concat({name_component("usr"), component(5, {std::byte{0xFE}}), name_component("bin")});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "usr/bin");
}

// TU-48-19
TEST(PathnameTest, EncodesAPathThatDecodesToTheSamePath) {
  const std::array<std::pair<std::string_view, std::string_view>, 3> cases{{
      {"/a/../b", "/a/../b"},
      {"a/./b", "a/./b"},
      {"a//b/", "a/b"},
  }};
  for (const auto& [path, expected] : cases) {
    const Result<std::vector<std::byte>> encoded = encode_pathname(path);
    const std::vector<std::byte>* raw = encoded.value_or_null();
    ASSERT_NE(raw, nullptr) << path;
    const Result<std::string> decoded = decode_pathname(*raw);
    ASSERT_NE(decoded.value_or_null(), nullptr) << path;
    EXPECT_EQ(*decoded.value_or_null(), expected) << path;
  }
}

// TU-48-20
TEST(PathnameTest, RejectsAComponentLongerThan255Bytes) {
  const std::string name(255, 'a');

  const Result<std::vector<std::byte>> result = encode_pathname(name);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNameTooLong);
}

// TU-48-21
TEST(PathnameTest, RejectsAnEmptyPath) {
  const Result<std::vector<std::byte>> result = encode_pathname("");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-48-22
TEST(PathnameTest, RejectsAComponentThatIsNotUtf8) {
  const Result<std::vector<std::byte>> result = encode_pathname("a/\xff");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-48-23
TEST(PathnameTest, EncodesAWideComponentWithCompressionId16) {
  const Result<std::vector<std::byte>> result = encode_pathname("\u3042");

  const std::vector<std::byte>* raw = result.value_or_null();
  ASSERT_NE(raw, nullptr);
  ASSERT_GE(raw->size(), 5U);
  EXPECT_EQ((*raw)[4], std::byte{16});
}

// TU-48-17
TEST(PathnameTest, RejectsAComponentIdentifierWithAnUnsupportedCompressionId) {
  const std::vector<std::byte> raw = component(5, {std::byte{3}, std::byte{'a'}});

  const Result<std::string> result = decode_pathname(raw);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kUnsupportedFormat);
}

// TU-48-14
TEST(PathnameTest, RejectsAHeaderWithoutAnyByte) {
  const std::vector<std::byte> raw;
  ByteReader reader{raw};

  const Result<PathComponentHeader> result = read_component_header(reader);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kTruncatedDescriptor);
}

// TU-48-15
TEST(PathnameTest, RejectsAHeaderWithoutTheIdentifierLength) {
  const std::vector<std::byte> raw{std::byte{5}};
  ByteReader reader{raw};

  const Result<PathComponentHeader> result = read_component_header(reader);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kTruncatedDescriptor);
}

// TU-48-16
TEST(PathnameTest, RejectsAHeaderWithoutTheFileVersion) {
  const std::vector<std::byte> raw{std::byte{5}, std::byte{0}, std::byte{0}};
  ByteReader reader{raw};

  const Result<PathComponentHeader> result = read_component_header(reader);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kTruncatedDescriptor);
}

}  // namespace
}  // namespace rurifs
