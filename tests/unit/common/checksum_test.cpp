#include "rurifs/common/checksum.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace rurifs {
namespace {

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

// TU-98-01
TEST(ChecksumTest, Crc32cMatchesTheCheckValue) {
  EXPECT_EQ(crc32c(bytes_of("123456789")), 0xE3069283U);
}

// TU-98-02
TEST(ChecksumTest, Crc32cOfEmptyInputIsZero) { EXPECT_EQ(crc32c({}), 0U); }

// TU-98-05
TEST(ChecksumTest, Crc32cAddsTheRangesInOrder) {
  Crc32c crc;
  for (const std::string_view part : {"1234", "", "56789"}) {
    crc.add(bytes_of(part));
  }
  EXPECT_EQ(crc.value(), 0xE3069283U);
}

// TU-98-03
TEST(ChecksumTest, Crc64MatchesTheCheckValue) {
  EXPECT_EQ(crc64(bytes_of("123456789")), 0x6C40DF5F0B497347ULL);
}

// TU-98-04
TEST(ChecksumTest, Crc64OfEmptyInputIsZero) { EXPECT_EQ(crc64({}), 0ULL); }

}  // namespace
}  // namespace rurifs
