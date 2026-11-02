#include "blurayfs/udf/extended_attribute.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <source_location>
#include <string>
#include <utility>

#include "blurayfs/udf/byte_reader.hpp"

namespace blurayfs {

namespace {

constexpr std::string_view kDescriptorLabel = "ExtendedAttribute";

// Descriptor Tag 16 バイト + 位置欄 2 つで 24 バイト。
constexpr std::uint16_t kHeaderTagId = 262;
constexpr std::size_t kHeaderSize = 24;

// Attribute Type 4 + Attribute Subtype 1 + 予約 3 + Attribute Length 4。
constexpr std::size_t kCommonHeaderSize = 12;

// Implementation Use / Application Use Extended Attribute で、可変部が始まる位置。
// 共通部 12 + Use Length 4 + regid 32。
constexpr std::size_t kUseAreaOffset = 48;

// 上記の可変部の先頭に置かれるヘッダチェックサムの大きさ。
constexpr std::size_t kUseChecksumSize = 2;

// ヘッダチェックサムの対象となる先頭バイト数。
constexpr std::size_t kUseChecksumCoverage = 48;

constexpr std::uint32_t kAttributeAlignment = 4;

// 失敗の記録に要る文脈。`parse()` の 1 回の呼び出しの間、値が変わらない。
struct FailureContext {
  ParseFailureLog& failures;
  Logger& logger;
  LogicalBlockAddress location;
  std::string_view path;
};

void report(const FailureContext& context, ErrorCode code, FailureAction action,
            std::string_view detail) {
  const std::string_view path = context.path;
  context.failures.record(
      ParseFailure{.location = context.location,
                   .descriptor = kDescriptorLabel,
                   .error = code,
                   .action = action,
                   .path = path.empty() ? std::nullopt : std::make_optional(std::string(path)),
                   .detail = std::string(detail)});
  if (!context.logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "extended attribute: path=";
  message += path.empty() ? "(unknown)" : std::string(path);
  message += " reason=";
  message += detail;
  context.logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

std::uint32_t read_le32(std::span<const std::byte> data, std::size_t offset) {
  return static_cast<std::uint32_t>(data[offset]) |
         (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
         (static_cast<std::uint32_t>(data[offset + 2]) << 16U) |
         (static_cast<std::uint32_t>(data[offset + 3]) << 24U);
}

std::uint16_t read_le16(std::span<const std::byte> data, std::size_t offset) {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset]) |
                                    (static_cast<std::uint16_t>(data[offset + 1]) << 8U));
}

struct AttributeHeader {
  std::uint32_t type = 0;
  std::uint8_t subtype = 0;
  std::uint32_t length = 0;
};

bool is_usable_length(std::uint32_t length, std::size_t remaining) noexcept {
  if (length < kCommonHeaderSize) {
    return false;
  }
  return length % kAttributeAlignment == 0 && length <= remaining;
}

std::uint16_t use_area_checksum(std::span<const std::byte> attribute) noexcept {
  std::uint32_t sum = 0;
  for (const std::byte value : attribute.first(kUseChecksumCoverage)) {
    sum += static_cast<std::uint32_t>(value);
  }
  return static_cast<std::uint16_t>(sum & 0xFFFFU);
}

template <std::size_t N>
void copy_into(std::array<std::uint8_t, N>& out, std::span<const std::byte> source) {
  auto destination = out.begin();
  for (const std::byte value : source.first(std::min(N, source.size()))) {
    *destination = std::to_integer<std::uint8_t>(value);
    ++destination;
  }
}

EntityId read_regid(std::span<const std::byte> attribute) {
  EntityId identifier;
  const std::span<const std::byte> field = attribute.subspan(16, 32);
  identifier.flags = std::to_integer<std::uint8_t>(field[0]);
  copy_into(identifier.identifier, field.subspan(1, EntityId::kIdentifierSize));
  copy_into(identifier.suffix, field.subspan(24, EntityId::kSuffixSize));
  return identifier;
}

bool fill_use_area(RawExtendedAttribute& target, std::span<const std::byte> attribute,
                   const FailureContext& context) {
  if (attribute.size() < kUseAreaOffset + kUseChecksumSize) {
    report(context, ErrorCode::kTruncatedDescriptor, FailureAction::kSkipped,
           "implementation use attribute shorter than its fixed part");
    return false;
  }
  const std::uint32_t length = read_le32(attribute, kCommonHeaderSize);
  if (length < kUseChecksumSize || kUseAreaOffset + length > attribute.size()) {
    report(context, ErrorCode::kTruncatedDescriptor, FailureAction::kSkipped,
           "implementation use length exceeds the attribute");
    return false;
  }

  if (read_le16(attribute, kUseAreaOffset) != use_area_checksum(attribute)) {
    report(context, ErrorCode::kBadTagChecksum, FailureAction::kSkipped,
           "implementation use header checksum mismatch");
    return false;
  }

  target.identifier = read_regid(attribute).identifier_string();
  const std::span<const std::byte> payload =
      attribute.subspan(kUseAreaOffset + kUseChecksumSize, length - kUseChecksumSize);
  target.payload.assign(payload.begin(), payload.end());
  return true;
}

std::optional<RawExtendedAttribute> build_attribute(const AttributeHeader& header,
                                                    std::span<const std::byte> attribute,
                                                    ExtendedAttributeSpace origin,
                                                    const FailureContext& context) {
  if (header.type == kAlternatePermissionsAttributeType) {
    report(context, ErrorCode::kUnsupportedFormat, FailureAction::kSkipped,
           "alternate permissions attribute shall not be recorded");
    return std::nullopt;
  }

  RawExtendedAttribute result;
  result.type = header.type;
  result.subtype = header.subtype;
  result.length = header.length;
  result.space = origin;

  if (header.type == kImplementationUseAttributeType ||
      header.type == kApplicationUseAttributeType) {
    if (!fill_use_area(result, attribute, context)) {
      return std::nullopt;
    }
    return result;
  }

  const std::span<const std::byte> payload = attribute.subspan(kCommonHeaderSize);
  result.payload.assign(payload.begin(), payload.end());
  return result;
}

bool has_header_descriptor(std::span<const std::byte> space) {
  if (space.size() < kHeaderSize) {
    return false;
  }
  return read_le16(space, 0) == kHeaderTagId;
}

}  // namespace

ExtendedAttributeParser::ExtendedAttributeParser(Logger& logger) noexcept
    : ExtendedAttributeParser(logger, Limits{}) {}

ExtendedAttributeParser::ExtendedAttributeParser(Logger& logger, Limits limits) noexcept
    : logger_(logger), limits_(limits) {}

std::vector<RawExtendedAttribute> ExtendedAttributeParser::parse(
    std::span<const std::byte> space, ExtendedAttributeSpace origin,
    const LogicalBlockAddress& location, ParseFailureLog& failures, std::string_view path) const {
  std::vector<RawExtendedAttribute> attributes;
  if (space.empty()) {
    return attributes;
  }
  const FailureContext context{
      .failures = failures, .logger = logger_, .location = location, .path = path};

  // ヘッダが無い空間も走査する。属性は自己記述的であり、ヘッダの位置欄が無くても
  // 先頭から順にたどれば全件に届く。位置欄を頼りにすると、それが壊れた媒体で
  // 読める属性まで落とすことになる。
  std::size_t offset = has_header_descriptor(space) ? kHeaderSize : 0;

  while (offset + kCommonHeaderSize <= space.size()) {
    const std::span<const std::byte> rest = space.subspan(offset);
    const AttributeHeader header{.type = read_le32(rest, 0),
                                 .subtype = std::to_integer<std::uint8_t>(rest[4]),
                                 .length = read_le32(rest, 8)};
    if (!is_usable_length(header.length, space.size() - offset)) {
      report(context, ErrorCode::kTruncatedDescriptor, FailureAction::kTruncated,
             "attribute length does not locate the next attribute");
      return attributes;
    }
    if (attributes.size() >= limits_.max_attributes) {
      report(context, ErrorCode::kTruncatedDescriptor, FailureAction::kTruncated,
             "attribute count limit reached");
      return attributes;
    }
    std::optional<RawExtendedAttribute> attribute =
        build_attribute(header, space.subspan(offset, header.length), origin, context);
    if (attribute.has_value()) {
      attributes.push_back(std::move(*attribute));
    }
    offset += header.length;
  }
  return attributes;
}

std::optional<DeviceNumbers> device_numbers_of(const RawExtendedAttribute& attribute) {
  // Implementation Use Length 4 + Major 4 + Minor 4。
  // payload は共通部の直後から始まるため、先頭 4 バイトが Implementation Use Length。
  ByteReader reader(attribute.payload);
  static_cast<void>(reader.skip(4));
  const Result<std::uint32_t> major = reader.le32();
  const Result<std::uint32_t> minor = reader.le32();
  // `ByteReader` は読み出しに失敗しても位置を進めない。Major が読めなければ
  // Minor も必ず読めないため、最後に読んだ 1 件だけを見れば足りる。
  if (minor.error_if_failed() != nullptr) {
    return std::nullopt;
  }
  return DeviceNumbers{.major = *major.value_or_null(), .minor = *minor.value_or_null()};
}

Result<std::optional<Timestamp>> creation_time_of(const RawExtendedAttribute& attribute) {
  // Data Length 4 + File Time Existence 4 + File Times。
  // 生成日時は File Time Existence のビット 0 が立っているとき、File Times の先頭に来る。
  ByteReader reader(attribute.payload);
  static_cast<void>(reader.skip(4));
  const Result<std::uint32_t> existence = reader.le32();
  const Error* existence_error = existence.error_if_failed();
  if (existence_error != nullptr) {
    return *existence_error;
  }
  if ((*existence.value_or_null() & kFileTimeExistenceCreation) == 0) {
    return std::optional<Timestamp>{};
  }

  Timestamp stamp;
  const Result<std::uint16_t> type_and_timezone = reader.le16();
  const Result<std::uint16_t> year = reader.le16();
  const Result<std::uint8_t> month = reader.u8();
  const Result<std::uint8_t> day = reader.u8();
  const Result<std::uint8_t> hour = reader.u8();
  const Result<std::uint8_t> minute = reader.u8();
  const Result<std::uint8_t> second = reader.u8();
  const Result<std::uint8_t> centiseconds = reader.u8();
  const Result<std::uint8_t> hundreds_of_microseconds = reader.u8();
  const Result<std::uint8_t> microseconds = reader.u8();
  const Error* times_error = microseconds.error_if_failed();
  if (times_error != nullptr) {
    return *times_error;
  }
  stamp.type_and_timezone = *type_and_timezone.value_or_null();
  stamp.year = static_cast<std::int16_t>(*year.value_or_null());
  stamp.month = *month.value_or_null();
  stamp.day = *day.value_or_null();
  stamp.hour = *hour.value_or_null();
  stamp.minute = *minute.value_or_null();
  stamp.second = *second.value_or_null();
  stamp.centiseconds = *centiseconds.value_or_null();
  stamp.hundreds_of_microseconds = *hundreds_of_microseconds.value_or_null();
  stamp.microseconds = *microseconds.value_or_null();
  return std::optional<Timestamp>{stamp};
}

}  // namespace blurayfs
