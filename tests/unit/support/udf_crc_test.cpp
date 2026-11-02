#include "support/image/udf_crc.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace blurayfs::image {
namespace {

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  bytes.reserve(text.size());
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(static_cast<unsigned char>(character)));
  }
  return bytes;
}

// TU-22-01
TEST(ImageUdfCrcTest, MatchesKnownVector) {
  const std::vector<std::byte> data = to_bytes("123456789");

  // 多項式 0x1021・初期値 0・反転なし・最終 XOR なしの CRC-CCITT に対する
  // 広く知られた検査値。
  EXPECT_EQ(crc_ccitt(data), 0x31C3);
}

// TU-22-14
TEST(ImageUdfCrcTest, ReturnsZeroForZeroInput) {
  EXPECT_EQ(crc_ccitt({}), 0);

  const std::array<std::byte, 1> single{std::byte{0x00}};
  EXPECT_EQ(crc_ccitt(single), 0);
}

// TU-22-15
TEST(ImageUdfCrcTest, AppliesPolynomialWhenMsbSet) {
  const std::array<std::byte, 1> low{std::byte{0x01}};
  const std::array<std::byte, 1> high{std::byte{0x80}};

  // 0x80 は 1 ビット目のシフトで最上位ビットが立ち、多項式との XOR が起きる。
  EXPECT_EQ(crc_ccitt(high), 0x9188);
  EXPECT_NE(crc_ccitt(low), crc_ccitt(high));
}

// TU-22-02
TEST(ImageUdfCrcTest, ChecksumSkipsItsOwnByte) {
  std::array<std::byte, kTagSize> tag{};
  for (std::size_t index = 0; index < kTagSize; ++index) {
    tag[index] = static_cast<std::byte>(index + 1);
  }
  // バイト 4 には除外されることを確かめるための大きな値を置く。
  tag[kTagChecksumOffset] = std::byte{0xFF};

  // 1..16 の総和 136 から、除外されるバイト 4 の本来の値 5 を引いた 131。
  EXPECT_EQ(tag_checksum(tag), 131);
}

// TU-22-56
TEST(ImageUdfCrcTest, ChecksumWrapsToLowestByte) {
  std::array<std::byte, kTagSize> tag{};
  tag.fill(std::byte{0xFF});

  // 0xFF が 15 バイト（バイト 4 は除外）で 3825。下位 8 bit は 0xF1。
  EXPECT_EQ(tag_checksum(tag), 0xF1);
}

// TU-22-57
TEST(ImageUdfCrcTest, ChecksumIgnoresBytesBeyondTag) {
  std::array<std::byte, kTagSize + 4> oversized{};
  oversized.fill(std::byte{0x00});
  for (std::size_t index = kTagSize; index < oversized.size(); ++index) {
    oversized[index] = std::byte{0xFF};
  }

  EXPECT_EQ(tag_checksum(oversized), 0);
}

}  // namespace
}  // namespace blurayfs::image
