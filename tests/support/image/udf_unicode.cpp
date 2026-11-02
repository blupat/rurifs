// udf_unicode.hpp の実装。`src/udf/` とは独立に書く（理由はヘッダを参照）。
#include "support/image/udf_unicode.hpp"

#include <algorithm>
#include <cassert>

namespace blurayfs::image {
namespace {

constexpr char32_t kMaxEightBit = 0xFF;
constexpr char32_t kMaxBasicPlane = 0xFFFF;
constexpr char32_t kSupplementaryBase = 0x10000;
constexpr char32_t kHighSurrogateBase = 0xD800;
constexpr char32_t kLowSurrogateBase = 0xDC00;
constexpr char32_t kSurrogateMask = 0x3FF;
constexpr int kSurrogateShift = 10;

constexpr unsigned int kContinuationBits = 6;
constexpr unsigned int kContinuationValueMask = 0x3F;

// UTF-8 の先頭バイトから、その符号位置を構成するバイト数を求める。
// 1〜4を返す。先頭バイトとして不正なら 0。
std::size_t sequence_length(unsigned int lead) {
  if (lead < 0x80U) {
    return 1;
  }
  if ((lead & 0xE0U) == 0xC0U) {
    return 2;
  }
  if ((lead & 0xF0U) == 0xE0U) {
    return 3;
  }
  if ((lead & 0xF8U) == 0xF0U) {
    return 4;
  }
  return 0;
}

// 先頭バイトのうち符号位置に寄与するビットを取り出す。
char32_t lead_bits(unsigned int lead, std::size_t length) {
  switch (length) {
    case 1:
      return static_cast<char32_t>(lead);
    case 2:
      return static_cast<char32_t>(lead & 0x1FU);
    case 3:
      return static_cast<char32_t>(lead & 0x0FU);
    default:
      return static_cast<char32_t>(lead & 0x07U);
  }
}

unsigned int octet_at(std::string_view text, std::size_t index) {
  return static_cast<unsigned int>(static_cast<unsigned char>(text[index]));
}

// UTF-8 を符号位置の列へ復号する。
//
// 入力はテストコードが与えるリテラルに限るため、不正な列は `assert` で落とす
// （ディスク由来のデータではないので `Result` を持ち込まない）。
std::vector<char32_t> decode_utf8(std::string_view text) {
  std::vector<char32_t> points;
  std::size_t index = 0;
  while (index < text.size()) {
    const std::size_t length = sequence_length(octet_at(text, index));
    assert(length != 0);
    assert(index + length <= text.size());

    char32_t point = lead_bits(octet_at(text, index), length);
    for (std::size_t offset = 1; offset < length; ++offset) {
      const unsigned int continuation = octet_at(text, index + offset);
      assert((continuation & 0xC0U) == 0x80U);
      point = static_cast<char32_t>((point << kContinuationBits) |
                                    (continuation & kContinuationValueMask));
    }
    points.push_back(point);
    index += length;
  }
  return points;
}

void push_be16(std::vector<std::byte>& out, char32_t unit) {
  out.push_back(static_cast<std::byte>((unit >> 8U) & 0xFFU));
  out.push_back(static_cast<std::byte>(unit & 0xFFU));
}

// 符号位置 1 つを UTF-16BE として追加する。BMP 外はサロゲートペアになる。
void push_utf16be(std::vector<std::byte>& out, char32_t point) {
  if (point <= kMaxBasicPlane) {
    push_be16(out, point);
    return;
  }
  const char32_t adjusted = point - kSupplementaryBase;
  push_be16(out, kHighSurrogateBase + (adjusted >> kSurrogateShift));
  push_be16(out, kLowSurrogateBase + (adjusted & kSurrogateMask));
}

bool fits_in_eight_bits(const std::vector<char32_t>& points) {
  return std::ranges::all_of(points, [](char32_t point) { return point <= kMaxEightBit; });
}

}  // namespace

std::vector<std::byte> encode_cs0(std::string_view text) {
  const std::vector<char32_t> points = decode_utf8(text);
  if (points.empty()) {
    return {};
  }

  std::vector<std::byte> out;
  if (fits_in_eight_bits(points)) {
    out.push_back(static_cast<std::byte>(kCompressionId8));
    for (const char32_t point : points) {
      out.push_back(static_cast<std::byte>(point));
    }
    return out;
  }

  out.push_back(static_cast<std::byte>(kCompressionId16));
  for (const char32_t point : points) {
    push_utf16be(out, point);
  }
  return out;
}

std::vector<std::byte> encode_dstring(std::string_view text, std::size_t field_size) {
  assert(field_size >= 1);

  const std::vector<std::byte> encoded = encode_cs0(text);
  assert(encoded.size() < field_size);

  std::vector<std::byte> field(field_size, std::byte{0});
  std::ranges::copy(encoded, field.begin());
  field[field_size - 1] = static_cast<std::byte>(encoded.size());
  return field;
}

}  // namespace blurayfs::image
