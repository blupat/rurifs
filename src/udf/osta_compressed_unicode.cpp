#include "rurifs/udf/osta_compressed_unicode.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace rurifs {
namespace {

constexpr std::uint8_t kCompressionId8 = 8;
constexpr std::uint8_t kCompressionId16 = 16;
constexpr std::uint8_t kCompressionId254 = 254;
constexpr std::uint8_t kCompressionId255 = 255;

constexpr unsigned int kBitsPerByte = 8;

constexpr char32_t kUtf8TwoByteBase = 0x80;
constexpr char32_t kUtf8ThreeByteBase = 0x800;
constexpr char32_t kUtf8FourByteBase = 0x10000;

constexpr char32_t kHighSurrogateFirst = 0xD800;
constexpr char32_t kLowSurrogateFirst = 0xDC00;
constexpr char32_t kSurrogateLast = 0xE000;
constexpr char32_t kSurrogateMask = 0x3FF;
constexpr unsigned int kSurrogateShift = 10;

Error unsupported(std::string_view detail) {
  return Error{.code = ErrorCode::kUnsupportedFormat,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::string{detail}};
}

Error truncated(std::string_view detail) {
  return Error{.code = ErrorCode::kTruncatedDescriptor,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::string{detail}};
}

bool is_high_surrogate(char32_t unit) {
  if (unit < kHighSurrogateFirst) {
    return false;
  }
  return unit < kLowSurrogateFirst;
}

bool is_low_surrogate(char32_t unit) {
  if (unit < kLowSurrogateFirst) {
    return false;
  }
  return unit < kSurrogateLast;
}

char utf8_continuation_byte(char32_t value, unsigned int shift) {
  return static_cast<char>(0x80U | ((static_cast<unsigned int>(value) >> shift) & 0x3FU));
}

void append_utf8(std::string& out, char32_t point) {
  if (point < kUtf8TwoByteBase) {
    out.push_back(static_cast<char>(point));
    return;
  }
  if (point < kUtf8ThreeByteBase) {
    out.push_back(static_cast<char>(0xC0U | (static_cast<unsigned int>(point) >> 6U)));
    out.push_back(utf8_continuation_byte(point, 0));
    return;
  }
  if (point < kUtf8FourByteBase) {
    out.push_back(static_cast<char>(0xE0U | (static_cast<unsigned int>(point) >> 12U)));
    out.push_back(utf8_continuation_byte(point, 6));
    out.push_back(utf8_continuation_byte(point, 0));
    return;
  }
  out.push_back(static_cast<char>(0xF0U | (static_cast<unsigned int>(point) >> 18U)));
  out.push_back(utf8_continuation_byte(point, 12));
  out.push_back(utf8_continuation_byte(point, 6));
  out.push_back(utf8_continuation_byte(point, 0));
}

std::string decode_eight_bit(std::span<const std::byte> body) {
  std::string out;
  for (const std::byte value : body) {
    append_utf8(out, std::to_integer<char32_t>(value));
  }
  return out;
}

char32_t read_be16(std::span<const std::byte> body, std::size_t offset) {
  const auto high = std::to_integer<char32_t>(body[offset]);
  const auto low = std::to_integer<char32_t>(body[offset + 1]);
  return static_cast<char32_t>((high << kBitsPerByte) | low);
}

constexpr std::string_view kSurrogateDetail = "lone UTF-16 surrogate in OSTA CS0 string";

Result<char32_t> combine_surrogates(std::span<const std::byte> body, std::size_t& offset,
                                    char32_t high) {
  if (offset >= body.size()) {
    return unsupported(kSurrogateDetail);
  }
  const char32_t low = read_be16(body, offset);
  if (!is_low_surrogate(low)) {
    return unsupported(kSurrogateDetail);
  }
  offset += 2;
  const char32_t high_part = (high - kHighSurrogateFirst) & kSurrogateMask;
  const char32_t low_part = (low - kLowSurrogateFirst) & kSurrogateMask;
  return static_cast<char32_t>(kUtf8FourByteBase + (high_part << kSurrogateShift) + low_part);
}

Result<std::string> decode_sixteen_bit(std::span<const std::byte> body) {
  if ((body.size() % 2) != 0) {
    return unsupported("OSTA CS0 16-bit string has an odd byte length");
  }

  std::string out;
  std::size_t offset = 0;
  while (offset < body.size()) {
    const char32_t unit = read_be16(body, offset);
    offset += 2;

    if (is_low_surrogate(unit)) {
      return unsupported(kSurrogateDetail);
    }
    if (!is_high_surrogate(unit)) {
      append_utf8(out, unit);
      continue;
    }

    const Result<char32_t> point = combine_surrogates(body, offset, unit);
    const char32_t* combined = point.value_or_null();
    if (combined == nullptr) {
      return *point.error_if_failed();
    }
    append_utf8(out, *combined);
  }
  return out;
}

constexpr std::size_t kMaxDstringLength = 255;
constexpr char32_t kByteOrderMark = 0xFEFF;
constexpr char32_t kSwappedByteOrderMark = 0xFFFE;

Error invalid_text(std::string_view detail) {
  return Error{.code = ErrorCode::kInvalidOption,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::string{detail}};
}

struct Utf8Point {
  char32_t value = 0;
  std::size_t length = 0;
};

std::size_t utf8_sequence_length(unsigned int lead) noexcept {
  if (lead < kUtf8TwoByteBase) {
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

std::optional<Utf8Point> next_utf8_point(std::string_view text, std::size_t offset) noexcept {
  static constexpr std::array<unsigned int, 5> kLeadMask{0U, 0x7FU, 0x1FU, 0x0FU, 0x07U};
  static constexpr std::array<char32_t, 5> kMinimum{0, 0, kUtf8TwoByteBase, kUtf8ThreeByteBase,
                                                    kUtf8FourByteBase};
  static constexpr char32_t kLastCodePoint = 0x10FFFF;

  const auto lead = static_cast<unsigned char>(text[offset]);
  const std::size_t length = utf8_sequence_length(lead);
  if (length == 0 || length > text.size() - offset) {
    return std::nullopt;
  }

  auto value = static_cast<char32_t>(lead & kLeadMask.at(length));
  for (std::size_t index = 1; index < length; ++index) {
    const auto continuation = static_cast<unsigned char>(text[offset + index]);
    if ((continuation & 0xC0U) != 0x80U) {
      return std::nullopt;
    }
    value = (value << 6U) | (continuation & 0x3FU);
  }

  const bool surrogate = value >= kHighSurrogateFirst && value < kSurrogateLast;
  if (value < kMinimum.at(length) || surrogate || value > kLastCodePoint) {
    return std::nullopt;
  }
  return Utf8Point{.value = value, .length = length};
}

Result<std::vector<char32_t>> decode_utf8(std::string_view text) {
  std::vector<char32_t> points;
  std::size_t offset = 0;
  while (offset < text.size()) {
    const std::optional<Utf8Point> point = next_utf8_point(text, offset);
    if (!point.has_value()) {
      return invalid_text("text is not valid UTF-8");
    }
    if (point->value == kByteOrderMark || point->value == kSwappedByteOrderMark) {
      return invalid_text("CS0 has no byte order mark");
    }
    points.push_back(point->value);
    offset += point->length;
  }
  return points;
}

void append_be16(std::vector<std::byte>& out, char32_t unit) {
  out.push_back(static_cast<std::byte>((unit >> kBitsPerByte) & 0xFFU));
  out.push_back(static_cast<std::byte>(unit & 0xFFU));
}

}  // namespace

Result<std::vector<std::byte>> OstaCompressedUnicode::encode_cs0(std::string_view text) {
  const Result<std::vector<char32_t>> decoded = decode_utf8(text);
  const std::vector<char32_t>* points = decoded.value_or_null();
  if (points == nullptr) {
    return *decoded.error_if_failed();
  }

  std::vector<std::byte> out;
  if (points->empty()) {
    return out;
  }

  const bool eight_bit =
      std::ranges::all_of(*points, [](char32_t point) { return point <= 0xFFU; });
  if (eight_bit) {
    out.push_back(static_cast<std::byte>(kCompressionId8));
    for (const char32_t point : *points) {
      out.push_back(static_cast<std::byte>(point));
    }
    return out;
  }

  out.push_back(static_cast<std::byte>(kCompressionId16));
  for (const char32_t point : *points) {
    if (point < kUtf8FourByteBase) {
      append_be16(out, point);
      continue;
    }
    const char32_t offset = point - kUtf8FourByteBase;
    append_be16(out, kHighSurrogateFirst + (offset >> kSurrogateShift));
    append_be16(out, kLowSurrogateFirst + (offset & kSurrogateMask));
  }
  return out;
}

Result<std::vector<std::byte>> OstaCompressedUnicode::encode_dstring(std::string_view text,
                                                                     std::size_t field_size) {
  const Result<std::vector<std::byte>> encoded = encode_cs0(text);
  const std::vector<std::byte>* cs0 = encoded.value_or_null();
  if (cs0 == nullptr) {
    return *encoded.error_if_failed();
  }
  if (cs0->size() >= field_size || cs0->size() > kMaxDstringLength) {
    return invalid_text("text does not fit the dstring field");
  }

  std::vector<std::byte> field(field_size, std::byte{0});
  std::ranges::copy(*cs0, field.begin());
  field.back() = static_cast<std::byte>(cs0->size());
  return field;
}

Result<std::string> OstaCompressedUnicode::decode_cs0(std::span<const std::byte> data) {
  if (data.empty()) {
    return std::string{};
  }

  const auto compression_id = std::to_integer<std::uint8_t>(data[0]);
  const std::span<const std::byte> body = data.subspan(1);

  if (compression_id == kCompressionId8) {
    return decode_eight_bit(body);
  }
  if (compression_id == kCompressionId16) {
    return decode_sixteen_bit(body);
  }
  if (compression_id == kCompressionId254 || compression_id == kCompressionId255) {
    return std::string{};
  }
  return unsupported("unsupported OSTA CS0 compression id " + std::to_string(compression_id));
}

Result<std::string> OstaCompressedUnicode::decode_dstring(std::span<const std::byte> field) {
  if (field.empty()) {
    return truncated("dstring field has no length byte");
  }

  const auto length = std::to_integer<std::size_t>(field.back());
  const std::size_t capacity = field.size() - 1;
  if (length > capacity) {
    return truncated("dstring length byte " + std::to_string(length) + " exceeds the field (" +
                     std::to_string(capacity) + " bytes available)");
  }
  return decode_cs0(field.first(length));
}

}  // namespace rurifs
