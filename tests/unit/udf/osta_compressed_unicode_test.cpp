#include "rurifs/udf/osta_compressed_unicode.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"

namespace rurifs {
namespace {

std::vector<std::byte> bytes_of(std::initializer_list<int> values) {
  std::vector<std::byte> data;
  data.reserve(values.size());
  for (const int value : values) {
    data.push_back(static_cast<std::byte>(value));
  }
  return data;
}

// ソース中に生の非 ASCII 文字を置くと、ファイルの符号化に結果が依存する。
std::string utf8_of(std::initializer_list<int> values) {
  std::string text;
  text.reserve(values.size());
  for (const int value : values) {
    text.push_back(static_cast<char>(value));
  }
  return text;
}

// TU-15-01
TEST(OstaCompressedUnicodeTest, DecodesEightBitAscii) {
  const std::vector<std::byte> data = bytes_of({8, 'B', 'D', '-', 'R', 'E'});

  const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

  const std::string* decoded = result.value_or_null();
  ASSERT_NE(decoded, nullptr);
  EXPECT_EQ(*decoded, "BD-RE");
}

// TU-15-02
TEST(OstaCompressedUnicodeTest, DecodesSixteenBitToUtf8) {
  // U+3042 HIRAGANA LETTER A → E3 81 82
  const std::vector<std::byte> data = bytes_of({16, 0x30, 0x42});

  const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

  const std::string* decoded = result.value_or_null();
  ASSERT_NE(decoded, nullptr);
  EXPECT_EQ(*decoded, utf8_of({0xE3, 0x81, 0x82}));
}

// TU-15-03
TEST(OstaCompressedUnicodeTest, RejectsOddLengthSixteenBit) {
  const std::vector<std::byte> data = bytes_of({16, 0x00});

  const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-15-04
TEST(OstaCompressedUnicodeTest, DecodesCompressionIds254And255ToEmptyString) {
  for (const int compression_id : {254, 255}) {
    const std::vector<std::byte> data = bytes_of({compression_id, 'A'});

    const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

    const std::string* decoded = result.value_or_null();
    ASSERT_NE(decoded, nullptr) << "compression id " << compression_id;
    EXPECT_TRUE(decoded->empty());
  }
}

// TU-15-05
TEST(OstaCompressedUnicodeTest, DecodesEmptyInputToEmptyString) {
  const Result<std::string> result = OstaCompressedUnicode::decode_cs0({});

  const std::string* decoded = result.value_or_null();
  ASSERT_NE(decoded, nullptr);
  EXPECT_TRUE(decoded->empty());
}

// TU-15-06
TEST(OstaCompressedUnicodeTest, DecodesCompressionIdOnlyToEmptyString) {
  const Result<std::string> eight_bit_result = OstaCompressedUnicode::decode_cs0(bytes_of({8}));
  const Result<std::string> sixteen_bit_result = OstaCompressedUnicode::decode_cs0(bytes_of({16}));

  const std::string* eight_bit = eight_bit_result.value_or_null();
  ASSERT_NE(eight_bit, nullptr);
  EXPECT_TRUE(eight_bit->empty());
  const std::string* sixteen_bit = sixteen_bit_result.value_or_null();
  ASSERT_NE(sixteen_bit, nullptr);
  EXPECT_TRUE(sixteen_bit->empty());
}

// TU-15-07
TEST(OstaCompressedUnicodeTest, DecodesSurrogatePairToFourByteUtf8) {
  // U+1F600 GRINNING FACE = D83D DE00 → F0 9F 98 80
  const std::vector<std::byte> data = bytes_of({16, 0xD8, 0x3D, 0xDE, 0x00});

  const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

  const std::string* decoded = result.value_or_null();
  ASSERT_NE(decoded, nullptr);
  EXPECT_EQ(*decoded, utf8_of({0xF0, 0x9F, 0x98, 0x80}));
}

// TU-15-08
TEST(OstaCompressedUnicodeTest, RejectsLoneLowSurrogate) {
  const std::vector<std::byte> data = bytes_of({16, 0xDC, 0x00});

  const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-15-09
TEST(OstaCompressedUnicodeTest, DecodesDstringUsingTrailingLengthByte) {
  // 8 バイトの領域。末尾の 3 が「先頭 3 バイトが CS0」を意味する。
  const std::vector<std::byte> field = bytes_of({8, 'B', 'D', 0, 0, 0, 0, 3});

  const Result<std::string> result = OstaCompressedUnicode::decode_dstring(field);

  const std::string* decoded = result.value_or_null();
  ASSERT_NE(decoded, nullptr);
  EXPECT_EQ(*decoded, "BD");
}

// TU-15-10
TEST(OstaCompressedUnicodeTest, RejectsDstringWhoseLengthExceedsTheField) {
  const std::vector<std::byte> field = bytes_of({8, 'B', 'D', 0, 0, 0, 0, 200});

  const Result<std::string> result = OstaCompressedUnicode::decode_dstring(field);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-15-11
TEST(OstaCompressedUnicodeTest, RejectsHighSurrogateAtEndOfInput) {
  const std::vector<std::byte> data = bytes_of({16, 0xD8, 0x3D});

  const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-15-12
TEST(OstaCompressedUnicodeTest, RejectsHighSurrogateFollowedByNonSurrogate) {
  const std::vector<std::byte> data = bytes_of({16, 0xD8, 0x3D, 0x00, 0x41});

  const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-15-13
TEST(OstaCompressedUnicodeTest, DecodesEightBitAboveAsciiAsTwoByteUtf8) {
  // 圧縮 ID 8 の 1 バイトは符号位置そのもの。U+00E9 → C3 A9
  const std::vector<std::byte> data = bytes_of({8, 0xE9});

  const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

  const std::string* decoded = result.value_or_null();
  ASSERT_NE(decoded, nullptr);
  EXPECT_EQ(*decoded, utf8_of({0xC3, 0xA9}));
}

// TU-15-14
TEST(OstaCompressedUnicodeTest, RejectsEmptyDstringField) {
  const Result<std::string> result = OstaCompressedUnicode::decode_dstring({});

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-15-15
TEST(OstaCompressedUnicodeTest, DecodesDstringWithZeroLengthToEmptyString) {
  const std::vector<std::byte> field = bytes_of({0, 0, 0, 0, 0, 0, 0, 0});

  const Result<std::string> result = OstaCompressedUnicode::decode_dstring(field);

  const std::string* decoded = result.value_or_null();
  ASSERT_NE(decoded, nullptr);
  EXPECT_TRUE(decoded->empty());
}

// TU-15-16
TEST(OstaCompressedUnicodeTest, RejectsUnsupportedCompressionIdsOtherThan254And255) {
  for (const int compression_id : {0, 1, 7, 9, 15, 17}) {
    const std::vector<std::byte> data = bytes_of({compression_id, 'A'});

    const Result<std::string> result = OstaCompressedUnicode::decode_cs0(data);

    const Error* error = result.error_if_failed();
    ASSERT_NE(error, nullptr) << "compression id " << compression_id;
    EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  }
}

void expect_encoded(std::string_view text, const std::vector<std::byte>& expected) {
  const Result<std::vector<std::byte>> result = OstaCompressedUnicode::encode_cs0(text);
  const std::vector<std::byte>* encoded = result.value_or_null();
  ASSERT_NE(encoded, nullptr);
  EXPECT_EQ(*encoded, expected);
}

void expect_invalid_text(std::string_view text) {
  const Result<std::vector<std::byte>> result = OstaCompressedUnicode::encode_cs0(text);
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-15-17
TEST(OstaCompressedUnicodeTest, EncodesAsciiWithCompressionId8) {
  // When / Then
  expect_encoded("AB", bytes_of({8, 'A', 'B'}));
}

// TU-15-18
TEST(OstaCompressedUnicodeTest, EncodesLatin1WithCompressionId8) {
  // When / Then
  expect_encoded(utf8_of({0xC3, 0xA9}), bytes_of({8, 0xE9}));
}

// TU-15-19
TEST(OstaCompressedUnicodeTest, EncodesBeyondLatin1WithCompressionId16) {
  // When / Then
  expect_encoded(utf8_of({0xE3, 0x81, 0x82}), bytes_of({16, 0x30, 0x42}));
}

// TU-15-20
TEST(OstaCompressedUnicodeTest, EncodesSupplementaryPlaneAsASurrogatePair) {
  // When / Then
  expect_encoded(utf8_of({0xF0, 0x9F, 0x98, 0x80}), bytes_of({16, 0xD8, 0x3D, 0xDE, 0x00}));
}

// TU-15-21
TEST(OstaCompressedUnicodeTest, EncodesEmptyTextAsNoBytes) {
  // When / Then
  expect_encoded("", {});
}

// TU-15-22
TEST(OstaCompressedUnicodeTest, RejectsAnInvalidLeadByte) {
  // When / Then
  expect_invalid_text(utf8_of({0xFF}));
}

// TU-15-23
TEST(OstaCompressedUnicodeTest, RejectsTextEndingInsideASequence) {
  // When / Then
  expect_invalid_text(utf8_of({0xE3, 0x81}));
}

// TU-15-24
TEST(OstaCompressedUnicodeTest, RejectsAnInvalidContinuationByte) {
  // When / Then
  expect_invalid_text(utf8_of({0xE3, 0x41, 0x41}));
}

// TU-15-25
TEST(OstaCompressedUnicodeTest, RejectsAnOverlongSequence) {
  // When / Then
  expect_invalid_text(utf8_of({0xC0, 0x80}));
}

// TU-15-26
TEST(OstaCompressedUnicodeTest, RejectsASurrogateCodePoint) {
  // When / Then
  expect_invalid_text(utf8_of({0xED, 0xA0, 0x80}));
}

// TU-15-27
TEST(OstaCompressedUnicodeTest, RejectsACodePointBeyondUnicode) {
  // When / Then
  expect_invalid_text(utf8_of({0xF4, 0x90, 0x80, 0x80}));
}

// TU-15-28
TEST(OstaCompressedUnicodeTest, EncodesADstringThatDecodesBack) {
  // When
  const Result<std::vector<std::byte>> result = OstaCompressedUnicode::encode_dstring("AB", 8);

  // Then
  const std::vector<std::byte>* field = result.value_or_null();
  ASSERT_NE(field, nullptr);
  ASSERT_EQ(field->size(), 8U);
  EXPECT_EQ(field->back(), std::byte{3});
  const Result<std::string> decoded = OstaCompressedUnicode::decode_dstring(*field);
  ASSERT_NE(decoded.value_or_null(), nullptr);
  EXPECT_EQ(*decoded.value_or_null(), "AB");
}

// TU-15-29
TEST(OstaCompressedUnicodeTest, EncodesAnEmptyDstringAsAllZeros) {
  // When
  const Result<std::vector<std::byte>> result = OstaCompressedUnicode::encode_dstring("", 4);

  // Then
  const std::vector<std::byte>* field = result.value_or_null();
  ASSERT_NE(field, nullptr);
  EXPECT_EQ(*field, std::vector<std::byte>(4, std::byte{0}));
}

// TU-15-30
TEST(OstaCompressedUnicodeTest, RejectsADstringThatFillsTheField) {
  // When
  const Result<std::vector<std::byte>> result = OstaCompressedUnicode::encode_dstring("ABC", 4);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-15-31
TEST(OstaCompressedUnicodeTest, RejectsADstringThatIsNotUtf8) {
  // When
  const Result<std::vector<std::byte>> result =
      OstaCompressedUnicode::encode_dstring(utf8_of({0xFF}), 8);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-15-32
TEST(OstaCompressedUnicodeTest, EncodesADstringOneByteSmallerThanTheField) {
  // When
  const Result<std::vector<std::byte>> result = OstaCompressedUnicode::encode_dstring("ABC", 5);

  // Then
  const std::vector<std::byte>* field = result.value_or_null();
  ASSERT_NE(field, nullptr);
  EXPECT_EQ(field->back(), std::byte{4});
}

// TU-15-33
TEST(OstaCompressedUnicodeTest, EncodesADstringOf255Bytes) {
  // When
  const Result<std::vector<std::byte>> result =
      OstaCompressedUnicode::encode_dstring(std::string(254, 'A'), 512);

  // Then
  const std::vector<std::byte>* field = result.value_or_null();
  ASSERT_NE(field, nullptr);
  EXPECT_EQ(field->back(), std::byte{255});
}

// TU-15-34
TEST(OstaCompressedUnicodeTest, RejectsADstringThatDoesNotFitTheLengthByte) {
  // When
  const Result<std::vector<std::byte>> result =
      OstaCompressedUnicode::encode_dstring(std::string(255, 'A'), 512);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-15-35
TEST(OstaCompressedUnicodeTest, RejectsAByteOrderMark) {
  // When / Then
  expect_invalid_text(utf8_of({0xEF, 0xBB, 0xBF}));
}

// TU-15-36
TEST(OstaCompressedUnicodeTest, RejectsASwappedByteOrderMark) {
  // When / Then
  expect_invalid_text(utf8_of({0xEF, 0xBF, 0xBE}));
}

}  // namespace
}  // namespace rurifs
