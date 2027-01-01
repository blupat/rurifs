#include "rurifs/udf/xattr_mapper.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <utility>

#include "rurifs/udf/byte_reader.hpp"
#include "rurifs/udf/extended_attribute.hpp"

namespace rurifs {

namespace {

constexpr std::string_view kDescriptorLabel = "XattrMapper";

// `*rurifs Linux XATTR` の可変部の固定長 (名前長 4 + 値長 4)。
// ヘッダチェックサムは `ExtendedAttributeParser` が取り除いた後である。
constexpr std::size_t kRurifsHeaderSize = 8;

constexpr std::size_t kMaxNameLength = 255;

// 既知の識別子と、公開する xattr 名の対応。
//
// `*UDF FreeEASpace` / `*UDF FreeAppEASpace` は空き領域であり中身を持たないため
// 表に入れない。
constexpr std::array<std::pair<std::string_view, std::string_view>, 5> kKnownUdfAttributes{{
    {"*UDF DVD CGMS Info", "user.udf.dvd_cgms_info"},
    {"*UDF OS/2 EALength", "user.udf.os2_ealength"},
    {"*UDF Mac VolumeInfo", "user.udf.mac_volumeinfo"},
    {"*UDF Mac FinderInfo", "user.udf.mac_finderinfo"},
    {"*UDF OS/400 DirInfo", "user.udf.os400_dirinfo"},
}};

// 公開してよい名前空間 (F-15)。
constexpr std::array<std::string_view, 3> kAllowedNamespaces{"user.", "security.", "trusted."};

// `system.` のうち公開する名前（POSIX ACL。F-29）。
constexpr std::array<std::string_view, 2> kAclNames{"system.posix_acl_access",
                                                    "system.posix_acl_default"};

// 失敗の記録に要る文脈。`map()` の 1 回の呼び出しの間、値が変わらない。
struct FailureContext {
  ParseFailureLog& failures;
  Logger& logger;
  LogicalBlockAddress location;
  std::string_view path;
};

void report(const FailureContext& context, ErrorCode code, std::string_view detail) {
  const std::string_view path = context.path;
  context.failures.record(
      ParseFailure{.location = context.location,
                   .descriptor = kDescriptorLabel,
                   .error = code,
                   .action = FailureAction::kSkipped,
                   .path = path.empty() ? std::nullopt : std::make_optional(std::string(path)),
                   .detail = std::string(detail)});
  if (!context.logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "extended attribute not exposed: path=";
  message += path.empty() ? "(unknown)" : std::string(path);
  message += " reason=";
  message += detail;
  context.logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

bool is_exposable_name(std::string_view name) {
  if (name.empty() || name.size() > kMaxNameLength) {
    return false;
  }
  if (std::ranges::find(kAclNames, name) != kAclNames.end()) {
    return true;
  }
  return std::ranges::any_of(kAllowedNamespaces,
                             [name](std::string_view prefix) { return name.starts_with(prefix); });
}

std::string_view known_udf_name(std::string_view identifier) {
  const auto* const found = std::ranges::find(
      kKnownUdfAttributes, identifier, &std::pair<std::string_view, std::string_view>::first);
  return found == kKnownUdfAttributes.end() ? std::string_view{} : found->second;
}

std::optional<XattrEntry> decode_rurifs_xattr(const RawExtendedAttribute& attribute,
                                              std::size_t max_value_bytes,
                                              const FailureContext& context) {
  ByteReader reader(attribute.payload);
  const Result<std::uint32_t> name_length = reader.le32();
  const Result<std::uint32_t> value_length = reader.le32();
  if (value_length.error_if_failed() != nullptr) {
    report(context, ErrorCode::kTruncatedDescriptor, "rurifs xattr header is incomplete");
    return std::nullopt;
  }
  const std::size_t name_size = *name_length.value_or_null();
  const std::size_t value_size = *value_length.value_or_null();
  if (name_size + value_size + kRurifsHeaderSize > attribute.payload.size()) {
    report(context, ErrorCode::kTruncatedDescriptor,
           "rurifs xattr name and value exceed the attribute");
    return std::nullopt;
  }
  if (value_size > max_value_bytes) {
    report(context, ErrorCode::kUnsupportedFormat, "rurifs xattr value exceeds the size limit");
    return std::nullopt;
  }

  // ここから先は上の検査で長さが足りていることが分かっているため、
  // 可変部を直接切り出す (読み出しの失敗が起こり得ない形にする)。
  const std::span<const std::byte> body(attribute.payload);
  const std::span<const std::byte> name_span = body.subspan(kRurifsHeaderSize, name_size);
  const std::span<const std::byte> value_span =
      body.subspan(kRurifsHeaderSize + name_size, value_size);
  XattrEntry entry;
  for (const std::byte character : name_span) {
    entry.name.push_back(static_cast<char>(character));
  }
  if (!is_exposable_name(entry.name)) {
    return std::nullopt;
  }
  entry.value.assign(value_span.begin(), value_span.end());
  return entry;
}

std::optional<XattrEntry> map_attribute(const RawExtendedAttribute& attribute,
                                        std::size_t max_value_bytes,
                                        const FailureContext& context) {
  if (attribute.type != kImplementationUseAttributeType || !attribute.identifier.has_value()) {
    // 識別子を持たない属性 (Device Specification / File Times など) は
    // 名前を決められない。`InodeAttr` の側で使う。
    return std::nullopt;
  }
  if (*attribute.identifier == kRurifsXattrIdentifier) {
    return decode_rurifs_xattr(attribute, max_value_bytes, context);
  }
  const std::string_view name = known_udf_name(*attribute.identifier);
  if (name.empty()) {
    return std::nullopt;
  }
  if (attribute.payload.size() > max_value_bytes) {
    report(context, ErrorCode::kUnsupportedFormat, "udf attribute value exceeds the size limit");
    return std::nullopt;
  }
  return XattrEntry{.name = std::string(name),
                    .value = {attribute.payload.begin(), attribute.payload.end()},
                    .read_only = true};
}

}  // namespace

XattrMapper::XattrMapper(Logger& logger) noexcept : XattrMapper(logger, Limits{}) {}

XattrMapper::XattrMapper(Logger& logger, Limits limits) noexcept
    : logger_(logger), limits_(limits) {}

std::vector<XattrEntry> XattrMapper::map(std::span<const RawExtendedAttribute> attributes,
                                         const LogicalBlockAddress& location,
                                         ParseFailureLog& failures, std::string_view path) const {
  const FailureContext context{
      .failures = failures, .logger = logger_, .location = location, .path = path};
  std::vector<XattrEntry> entries;
  for (const RawExtendedAttribute& attribute : attributes) {
    std::optional<XattrEntry> entry = map_attribute(attribute, limits_.max_value_bytes, context);
    if (!entry.has_value()) {
      continue;
    }
    const bool duplicated = std::ranges::any_of(
        entries, [&entry](const XattrEntry& existing) { return existing.name == entry->name; });
    if (duplicated) {
      // xattr の名前は一意である。先に現れたほうを残す。
      continue;
    }
    entries.push_back(std::move(*entry));
  }
  return entries;
}

}  // namespace rurifs
