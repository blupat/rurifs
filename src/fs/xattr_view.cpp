#include "blurayfs/fs/xattr_view.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/udf/extended_attribute.hpp"
#include "blurayfs/udf/xattr_mapper.hpp"

namespace blurayfs {
namespace {

std::vector<XattrEntry> collect(const Node& node, const RequestContext& context) {
  const ExtendedAttributeSpaces* const spaces = node.xattr_spaces();
  if (spaces == nullptr) {
    return {};
  }

  // 解析失敗はマウント時のツリー構築で記録済みである。同じバイト列を要求のたびに
  // 解析し直しても新しい情報にはならないため、ここでは件数だけを数える記録先へ渡す。
  ParseFailureLog failures(0);
  // `Node` は自身の ICB の位置を保持しない。記録先が上記のとおり件数だけを数えるため、
  // 位置は使われない。
  const LogicalBlockAddress location;
  const ExtendedAttributeParser parser(context.log);

  std::vector<RawExtendedAttribute> attributes = parser.parse(
      spaces->embedded, ExtendedAttributeSpace::kEmbedded, location, failures, std::string_view{});
  const std::vector<RawExtendedAttribute> from_icb = parser.parse(
      spaces->icb, ExtendedAttributeSpace::kIcb, location, failures, std::string_view{});
  attributes.insert(attributes.end(), from_icb.begin(), from_icb.end());

  // 2 つの空間を 1 回のマッピングへまとめて渡す。`XattrMapper` は名前の重複を落とすため、
  // 空間をまたぐ重複もこの 1 回で取り除かれる。
  const XattrMapper mapper(context.log);
  std::vector<XattrEntry> entries = mapper.map(attributes, location, failures, std::string_view{});
  std::erase_if(entries, [&context](const XattrEntry& entry) {
    return !context.has_cap_sys_admin && entry.name.starts_with(kTrustedXattrPrefix);
  });
  return entries;
}

}  // namespace

XattrView::XattrView(const Node& node, const RequestContext& context)
    : entries_(collect(node, context)) {}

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
  // 解決の順序は 実体 → 合成 → `kNoXattr` である。F-16 の `user.DOSATTRIB` の合成は、
  // 実体が見つからなかったときの分岐としてこの位置へ入る (M4)。
  const XattrEntry* const entry = find_stored(name);
  if (entry == nullptr) {
    return Error{.code = ErrorCode::kNoXattr,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such extended attribute"};
  }

  const std::size_t length = entry->value.size();
  if (out.empty()) {
    return length;
  }
  if (out.size() < length) {
    return Error{.code = ErrorCode::kBufferTooSmall,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "getxattr buffer is smaller than the value"};
  }
  std::ranges::copy(entry->value, out.begin());
  return length;
}

}  // namespace blurayfs
