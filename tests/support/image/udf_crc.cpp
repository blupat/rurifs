// udf_crc.hpp の実装。`src/udf/` とは独立に書く（理由はヘッダを参照）。
#include "support/image/udf_crc.hpp"

#include <cassert>

namespace blurayfs::image {
namespace {

// CRC-CCITT の生成多項式 x^16 + x^12 + x^5 + 1 の下位 16 bit 表現。
constexpr std::uint16_t kPolynomial = 0x1021;

// 最上位ビットのマスク。
constexpr std::uint16_t kMsb = 0x8000;

constexpr int kBitsPerByte = 8;

}  // namespace

std::uint16_t crc_ccitt(std::span<const std::byte> data) {
  std::uint16_t crc = 0;
  for (const std::byte value : data) {
    const auto octet =
        static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(value) << kBitsPerByte);
    crc = static_cast<std::uint16_t>(crc ^ octet);
    for (int bit = 0; bit < kBitsPerByte; ++bit) {
      const bool msb_set = (crc & kMsb) != 0;
      crc = static_cast<std::uint16_t>(crc << 1U);
      if (msb_set) {
        crc = static_cast<std::uint16_t>(crc ^ kPolynomial);
      }
    }
  }
  return crc;
}

std::uint8_t tag_checksum(std::span<const std::byte> tag) {
  // 呼び出し側が組み立てたタグに対して使う。ディスク由来のデータではないので
  // assert でよい（開発ガイドラインの assert の使い分けに従う）。
  assert(tag.size() >= kTagSize);

  unsigned int sum = 0;
  for (std::size_t index = 0; index < kTagSize; ++index) {
    if (index == kTagChecksumOffset) {
      continue;
    }
    sum += std::to_integer<unsigned int>(tag[index]);
  }
  return static_cast<std::uint8_t>(sum & 0xFFU);
}

}  // namespace blurayfs::image
