#include "support/image/udf_unicode.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

namespace blurayfs::image {
namespace {

std::vector<std::byte> bytes_of(std::initializer_list<int> values) {
  std::vector<std::byte> result;
  result.reserve(values.size());
  for (const int value : values) {
    result.push_back(static_cast<std::byte>(value));
  }
  return result;
}

// TU-22-03
TEST(ImageUdfUnicodeTest, EncodesAsciiWithCompressionId8) {
  const std::vector<std::byte> encoded = encode_cs0("BLURAY");

  EXPECT_EQ(encoded, bytes_of({8, 'B', 'L', 'U', 'R', 'A', 'Y'}));
}

// TU-22-58
TEST(ImageUdfUnicodeTest, EncodesLatin1WithCompressionId8) {
  // U+00FF は 8 bit に収まる上限。ここまでは圧縮 ID 8 を選ぶ。
  const std::vector<std::byte> encoded = encode_cs0("ÿ");

  EXPECT_EQ(encoded, bytes_of({8, 0xFF}));
}

// TU-22-04
TEST(ImageUdfUnicodeTest, EncodesNonLatin1WithCompressionId16) {
  // U+3042 (ひらがな「あ」)。1 文字でも 8 bit を超えれば全体が 16 bit になる。
  const std::vector<std::byte> encoded = encode_cs0("Aあ");

  EXPECT_EQ(encoded, bytes_of({16, 0x00, 'A', 0x30, 0x42}));
}

// TU-22-16
TEST(ImageUdfUnicodeTest, EncodesEmptyStringWithoutCompressionId) {
  EXPECT_TRUE(encode_cs0("").empty());
}

// TU-22-17
TEST(ImageUdfUnicodeTest, EncodesSupplementaryPlaneAsSurrogatePair) {
  // U+1F600。0x1F600 - 0x10000 = 0xF600 → 上位 0xD83D / 下位 0xDE00。
  const std::vector<std::byte> encoded = encode_cs0("\U0001F600");

  EXPECT_EQ(encoded, bytes_of({16, 0xD8, 0x3D, 0xDE, 0x00}));
}

// TU-22-18
TEST(ImageUdfUnicodeTest, EncodesDstringWithTrailingLength) {
  const std::vector<std::byte> field = encode_dstring("OK", 8);

  ASSERT_EQ(field.size(), 8U);
  // 圧縮 ID + 2 文字 = 3 バイト。残りはゼロ、末尾に長さ 3。
  EXPECT_EQ(field, bytes_of({8, 'O', 'K', 0, 0, 0, 0, 3}));
}

// TU-22-64
TEST(ImageUdfUnicodeTest, EncodesEmptyDstringWithZeroLength) {
  const std::vector<std::byte> field = encode_dstring("", 4);

  EXPECT_EQ(field, bytes_of({0, 0, 0, 0}));
}

}  // namespace
}  // namespace blurayfs::image
