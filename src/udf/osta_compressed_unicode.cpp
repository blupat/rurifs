#include "blurayfs/udf/osta_compressed_unicode.hpp"

#include <cstdint>
#include <string_view>

namespace blurayfs {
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

}  // namespace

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

}  // namespace blurayfs
