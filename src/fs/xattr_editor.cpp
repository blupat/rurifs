#include "rurifs/fs/xattr_editor.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/fs/posix_acl.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/udf/xattr_space.hpp"

namespace rurifs {
namespace {

constexpr std::size_t kMaxNameBytes = 255;
constexpr std::size_t kMaxValueBytes = std::size_t{64} * 1024;
constexpr std::size_t kTwoLongAds = 32;
constexpr std::uint32_t kPermissionBits = 0777;
constexpr std::string_view kReadOnlyPrefix = "user.udf.";
constexpr std::array<std::string_view, 3> kWritableNamespaces{"user.", "security.", "trusted."};

Error failure(ErrorCode code, const char* detail) {
  return Error{.code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = detail};
}

FileTime now_file_time() {
  return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
}

Result<void> check_name(std::string_view name, std::optional<std::span<const std::byte>> value) {
  if (name.size() > kMaxNameBytes) {
    return failure(ErrorCode::kTooBig, "the xattr name is longer than 255 bytes");
  }
  if (value.has_value() && value->size() > kMaxValueBytes) {
    return failure(ErrorCode::kTooBig, "the xattr value is larger than 64 KiB");
  }
  if (name.starts_with(kReadOnlyPrefix)) {
    return failure(ErrorCode::kPermissionDenied, "user.udf. attributes are read-only");
  }
  if (name == kAccessAclName || name == kDefaultAclName) {
    return {};
  }
  if (std::ranges::none_of(kWritableNamespaces,
                           [name](std::string_view prefix) { return name.starts_with(prefix); })) {
    return failure(ErrorCode::kNotSupported, "the xattr namespace is not supported");
  }
  return {};
}

// `kCreate` で名前がある、`kReplace`（削除を含む）で名前が無いときに失敗する
Result<void> check_presence(std::span<const XattrEntry> current, std::string_view name,
                            XattrSetMode mode) {
  const bool exists = std::ranges::find(current, name, &XattrEntry::name) != current.end();
  if (mode == XattrSetMode::kCreate && exists) {
    return failure(ErrorCode::kExists, "the extended attribute exists");
  }
  if (mode == XattrSetMode::kReplace && !exists) {
    return failure(ErrorCode::kNoXattr, "no such extended attribute");
  }
  return {};
}

// Access ACL の設定なら許可ビットを ACL に合わせ、許可ビットだけで表せるなら記録する値を無くす
Result<void> apply_access_acl(std::string_view name,
                              std::optional<std::span<const std::byte>> value, InodeAttr& attr,
                              std::optional<std::span<const std::byte>>& stored) {
  if (!value.has_value() || name != kAccessAclName) {
    return {};
  }
  const Result<std::vector<AclEntry>> parsed = parse_acl(*value);
  const std::vector<AclEntry>* entries = parsed.value_or_null();
  if (entries == nullptr) {
    return *parsed.error_if_failed();
  }
  attr.mode = (attr.mode & ~kPermissionBits) | permission_bits_of(*entries);
  if (is_mode_equivalent(*entries)) {
    stored = std::nullopt;
  }
  return {};
}

// Extended Attribute ICB に置く内容の長さ
std::size_t icb_bytes_of(const Node& node) {
  return node.xattr_spaces() == nullptr ? 0 : node.xattr_spaces()->icb.size();
}

}  // namespace

std::size_t attribute_room(const Node& node) {
  constexpr std::size_t kEntryRoom = kLogicalBlockSize - kExtendedFileEntryHeadBytes;
  if (node.attr().kind == FileKind::kSymlink) {
    return 0;
  }
  std::size_t need = kTwoLongAds;
  const auto* embedded = std::get_if<EmbeddedData>(&node.content());
  if (node.attr().kind != FileKind::kDirectory && embedded != nullptr) {
    need = embedded->size();
  }
  return need >= kEntryRoom ? 0 : kEntryRoom - need;
}

void XattrEditor::set_journal(JournalSink* journal) noexcept { journal_ = journal; }

XattrEditor::XattrEditor(SnapshotSource& source, TreeWriter& writer, SpaceAccount& space,
                         Logger& logger) noexcept
    : source_(source), writer_(writer), space_(space), logger_(logger) {}

Result<void> XattrEditor::set(Ino ino, std::string_view name, std::span<const std::byte> value,
                              XattrSetMode mode) {
  return apply(ino, name, value, mode);
}

Result<void> XattrEditor::remove(Ino ino, std::string_view name) {
  return apply(ino, name, std::nullopt, XattrSetMode::kReplace);
}

// 大きくなる Extended Attribute ICB は、新しい内容として余裕分を残して入るかも確かめる。
Result<void> XattrEditor::admit(const EditGuard& edits, const Node& node,
                                const std::shared_ptr<const Node>& next) {
  const std::size_t before = icb_bytes_of(node);
  const std::size_t after = icb_bytes_of(*next);
  const UnrecordedLoad load = writer_.load_after(edits, std::span{&next, 1}, {}, {});
  const SpaceAccount::Change change = space_.begin_change();
  const UnrecordedLoad added{.nodes = 1,
                             .attribute_ecc_blocks = (after + kEccBlockSize - 1) / kEccBlockSize};
  if ((after > before && !space_.admits_load(change, added)) || !space_.admits_edit(change, load)) {
    return failure(ErrorCode::kNoSpace, "no space to record the extended attributes");
  }
  return {};
}

Result<void> XattrEditor::apply(Ino ino, std::string_view name,
                                std::optional<std::span<const std::byte>> value,
                                XattrSetMode mode) {
  const Result<void> checked = check_name(name, value);
  const Error* refused = checked.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  const EditGuard edits = writer_.hold_edits();
  const Snapshot snapshot = source_.acquire();
  const Node* node = snapshot.node(ino);
  if (node == nullptr) {
    return failure(ErrorCode::kNotFound, "no such inode");
  }
  const std::vector<XattrEntry> current = collect_xattrs(node->xattr_spaces(), logger_);
  const Result<void> present = check_presence(current, name, mode);
  const Error* absent = present.error_if_failed();
  if (absent != nullptr) {
    return *absent;
  }
  InodeAttr attr = node->attr();
  std::optional<std::span<const std::byte>> stored = value;
  const Result<void> synced = apply_access_acl(name, value, attr, stored);
  const Error* unsynced = synced.error_if_failed();
  if (unsynced != nullptr) {
    return *unsynced;
  }
  const ExtendedAttributeSpaces before =
      node->xattr_spaces() == nullptr ? ExtendedAttributeSpaces{} : *node->xattr_spaces();
  Result<ExtendedAttributeSpaces> edited = with_xattr(before, name, stored, attribute_room(*node));
  const ExtendedAttributeSpaces* after = edited.value_or_null();
  if (after == nullptr) {
    return *edited.error_if_failed();
  }
  attr.times.attribute = now_file_time();
  attr.times.attribute_invalid = false;
  std::shared_ptr<const ExtendedAttributeSpaces> spaces;
  if (!after->embedded.empty() || !after->icb.empty()) {
    spaces = std::make_shared<const ExtendedAttributeSpaces>(*after);
  }
  const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
      attr, std::vector<DirEntry>(node->children().begin(), node->children().end()),
      node->content(), node->covered_length(), node->has_named_streams(), std::move(spaces),
      node->icb())};
  const Result<void> admitted = admit(edits, *node, replaced[0]);
  const Error* full = admitted.error_if_failed();
  if (full != nullptr) {
    return *full;
  }
  const std::array<Ino, 1> changed{ino};
  auto next = std::make_shared<const MetadataTree>(snapshot.version()->with_nodes(replaced));
  writer_.add_abandoned(edits, *next, changed);
  if (journal_ != nullptr) {
    journal_->on_change(NodeRecord{.node = node_value_of(*replaced[0])});
  }
  const SpaceAccount::Change change = space_.begin_change();
  space_.replace(change, snapshot, *next, changed, writer_.unrecorded_load(edits));
  source_.publish(std::move(next));
  return {};
}

Result<void> XattrEditor::replay(const NodeRecord& record) {
  const NodeValue& value = record.node;
  const EditGuard edits = writer_.hold_edits();
  const Snapshot snapshot = source_.acquire();
  const Node* node = snapshot.node(value.ino);
  if (node == nullptr) {
    return failure(ErrorCode::kNotFound, "no such inode");
  }
  InodeAttr attr = node->attr();
  attr.mode = value.mode;
  attr.uid = value.uid;
  attr.gid = value.gid;
  attr.times = value.times;
  std::shared_ptr<const ExtendedAttributeSpaces> spaces;
  if (!value.spaces.embedded.empty() || !value.spaces.icb.empty()) {
    spaces = std::make_shared<const ExtendedAttributeSpaces>(value.spaces);
  }
  const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
      attr, std::vector<DirEntry>(node->children().begin(), node->children().end()),
      node->content(), node->covered_length(), node->has_named_streams(), std::move(spaces),
      node->icb())};
  const Result<void> admitted = admit(edits, *node, replaced[0]);
  const Error* full = admitted.error_if_failed();
  if (full != nullptr) {
    return *full;
  }
  const std::array<Ino, 1> changed{value.ino};
  auto next = std::make_shared<const MetadataTree>(snapshot.version()->with_nodes(replaced));
  writer_.add_abandoned(edits, *next, changed);
  const SpaceAccount::Change change = space_.begin_change();
  space_.replace(change, snapshot, *next, changed, writer_.unrecorded_load(edits));
  source_.publish(std::move(next));
  return {};
}

}  // namespace rurifs
