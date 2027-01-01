#include "rurifs/fs/xattr_view.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/extended_attribute.hpp"
#include "rurifs/udf/xattr_mapper.hpp"

namespace rurifs {
namespace {

constexpr std::string_view kDosAttribName = "user.DOSATTRIB";

constexpr std::uint64_t kDosAttribVersion = 5;
constexpr std::uint64_t kValidAttributes = 0x01;
constexpr std::uint64_t kValidCreationTime = 0x10;
constexpr std::uint64_t kAttributeHidden = 0x02;
constexpr std::uint64_t kAttributeDirectory = 0x10;

constexpr FileTime kWindowsEpoch =
    std::chrono::sys_days{std::chrono::year{1601} / std::chrono::January / 1};
constexpr std::uint64_t kTicksPerMicrosecond = 10;

using DosAttribValue = std::array<std::byte, 24>;

void put_le(std::span<std::byte> field, std::uint64_t value) noexcept {
  for (std::byte& target : field) {
    target = static_cast<std::byte>(value & 0xFFU);
    value >>= 8U;
  }
}

std::optional<std::uint64_t> creation_ticks_of(const Timestamps& times) noexcept {
  if (!times.create.has_value() || times.create_invalid || *times.create < kWindowsEpoch) {
    return std::nullopt;
  }
  return static_cast<std::uint64_t>((*times.create - kWindowsEpoch).count()) * kTicksPerMicrosecond;
}

std::optional<DosAttribValue> synthesize_dosattrib(const InodeAttr& attr) noexcept {
  if (attr.kind != FileKind::kRegular && attr.kind != FileKind::kDirectory) {
    return std::nullopt;
  }

  const std::uint64_t hidden = attr.is_hidden ? kAttributeHidden : 0;
  const std::uint64_t directory = attr.kind == FileKind::kDirectory ? kAttributeDirectory : 0;
  const std::optional<std::uint64_t> created = creation_ticks_of(attr.times);
  const std::uint64_t creation_field = created.has_value() ? kValidCreationTime : 0;

  DosAttribValue value{};
  const std::span<std::byte> bytes{value};
  put_le(bytes.subspan(2, 2), kDosAttribVersion);
  put_le(bytes.subspan(4, 2), kDosAttribVersion);
  put_le(bytes.subspan(8, 4), kValidAttributes | creation_field);
  put_le(bytes.subspan(12, 4), hidden | directory);
  put_le(bytes.subspan(16, 8), created.value_or(0));
  return value;
}

Result<std::size_t> copy_value(std::span<const std::byte> value, std::span<std::byte> out) {
  if (out.empty()) {
    return value.size();
  }
  if (out.size() < value.size()) {
    return Error{.code = ErrorCode::kBufferTooSmall,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "getxattr buffer is smaller than the value"};
  }
  std::ranges::copy(value, out.begin());
  return value.size();
}

std::vector<XattrEntry> collect(const Node& node, const RequestContext& context) {
  std::vector<XattrEntry> entries = collect_xattrs(node.xattr_spaces(), context.log);
  std::erase_if(entries, [&context](const XattrEntry& entry) {
    return !context.has_cap_sys_admin && entry.name.starts_with(kTrustedXattrPrefix);
  });
  return entries;
}

}  // namespace

std::vector<XattrEntry> collect_xattrs(const ExtendedAttributeSpaces* spaces, Logger& log) {
  if (spaces == nullptr) {
    return {};
  }

  // 解析失敗はマウント時のツリー構築で記録済みである。同じバイト列を要求のたびに
  // 解析し直しても新しい情報にはならないため、ここでは件数だけを数える記録先へ渡す。
  ParseFailureLog failures(0);
  // `Node` は自身の ICB の位置を保持しない。記録先が上記のとおり件数だけを数えるため、
  // 位置は使われない。
  const LogicalBlockAddress location;
  const ExtendedAttributeParser parser(log);

  std::vector<RawExtendedAttribute> attributes = parser.parse(
      spaces->embedded, ExtendedAttributeSpace::kEmbedded, location, failures, std::string_view{});
  const std::vector<RawExtendedAttribute> from_icb = parser.parse(
      spaces->icb, ExtendedAttributeSpace::kIcb, location, failures, std::string_view{});
  attributes.insert(attributes.end(), from_icb.begin(), from_icb.end());

  // 2 つの空間を 1 回のマッピングへまとめて渡す。`XattrMapper` は名前の重複を落とすため、
  // 空間をまたぐ重複もこの 1 回で取り除かれる。
  const XattrMapper mapper(log);
  return mapper.map(attributes, location, failures, std::string_view{});
}

XattrView::XattrView(const Node& node, const RequestContext& context)
    : entries_(collect(node, context)), attr_(node.attr()) {}

const XattrEntry* XattrView::find_stored(std::string_view name) const noexcept {
  const auto found = std::ranges::find(entries_, name, &XattrEntry::name);
  if (found == entries_.end()) {
    return nullptr;
  }
  return &*found;
}

Result<std::size_t> XattrView::list(std::span<char> out) const {
  std::size_t needed = 0;
  for (const XattrEntry& entry : entries_) {
    needed += entry.name.size() + 1;  // 名前と終端の NUL
  }

  // 大きさ 0 のスパンは必要バイト数の問い合わせである (F-15)。
  if (out.empty()) {
    return needed;
  }
  if (out.size() < needed) {
    return Error{.code = ErrorCode::kBufferTooSmall,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "listxattr buffer is smaller than the name list"};
  }

  std::size_t written = 0;
  for (const XattrEntry& entry : entries_) {
    std::ranges::copy(entry.name, out.begin() + static_cast<std::ptrdiff_t>(written));
    written += entry.name.size();
    out[written] = '\0';
    ++written;
  }
  return written;
}

Result<std::size_t> XattrView::get(std::string_view name, std::span<std::byte> out) const {
  const XattrEntry* const entry = find_stored(name);
  if (entry != nullptr) {
    return copy_value(entry->value, out);
  }
  if (name == kDosAttribName) {
    const std::optional<DosAttribValue> synthesized = synthesize_dosattrib(attr_);
    if (synthesized.has_value()) {
      return copy_value(*synthesized, out);
    }
  }
  return Error{.code = ErrorCode::kNoXattr,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "no such extended attribute"};
}

}  // namespace rurifs
