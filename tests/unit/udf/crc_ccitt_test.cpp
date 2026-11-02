#include "blurayfs/udf/crc_ccitt.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace blurayfs {
namespace {

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  bytes.reserve(text.size());
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(static_cast<unsigned char>(character)));
  }
  return bytes;
}

// TU-14-01
TEST(CrcCcittTest, ReturnsZeroForEmptyInput) { EXPECT_EQ(crc_ccitt({}), 0); }

// TU-14-02
TEST(CrcCcittTest, MatchesKnownVector) { EXPECT_EQ(crc_ccitt(to_bytes("123456789")), 0x31C3); }

// TU-14-03
TEST(CrcCcittTest, ReturnsZeroForSingleZeroByte) {
  const std::array<std::byte, 1> single{std::byte{0x00}};

  EXPECT_EQ(crc_ccitt(single), 0);
}

// TU-14-04
TEST(CrcCcittTest, LengthAffectsResult) {
  const std::array<std::byte, 3> shorter{std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
  const std::array<std::byte, 4> longer{std::byte{0x01}, std::byte{0x02}, std::byte{0x03},
                                        std::byte{0x00}};

  // 末尾に 0x00 を足しても値が変わる。長さそのものが結果に効いている。
  EXPECT_NE(crc_ccitt(shorter), crc_ccitt(longer));
}

// TU-14-05
TEST(CrcCcittTest, AppliesPolynomialWhenMsbSet) {
  const std::array<std::byte, 1> high{std::byte{0x80}};

  EXPECT_EQ(crc_ccitt(high), 0x9188);
}

}  // namespace
}  // namespace blurayfs
