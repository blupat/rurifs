#include "rurifs/fs/namespace_editor.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/fs/inode_allocator.hpp"
#include "rurifs/fs/posix_acl.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/udf/osta_compressed_unicode.hpp"
#include "rurifs/udf/pathname.hpp"
#include "rurifs/udf/xattr_space.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kMaxLinkCount = 65535;
constexpr std::uint32_t kSymlinkMode = 0777;
constexpr std::uint32_t kPermissionBits = 0777;
constexpr std::size_t kMaxNameBytes = 255;

FileTime now_file_time() {
  return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
}

Error failure(ErrorCode code, std::string detail) {
  return Error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
}

Result<void> check_name(std::string_view name) {
  const Result<std::vector<std::byte>> encoded = OstaCompressedUnicode::encode_cs0(name);
  const std::vector<std::byte>* bytes = encoded.value_or_null();
  if (bytes == nullptr) {
    return *encoded.error_if_failed();
  }
  if (bytes->size() > kMaxNameBytes) {
    return failure(ErrorCode::kNameTooLong, "the name is too long");
  }
  return {};
}

Result<const Node*> directory_of(const Snapshot& snap, Ino ino) {
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    return failure(ErrorCode::kNotFound, "no such directory");
  }
  if (node->attr().kind != FileKind::kDirectory) {
    return failure(ErrorCode::kNotDirectory, "not a directory");
  }
  return node;
}

const DirEntry* find_entry(const Node& directory, std::string_view name) {
  const std::span<const DirEntry> children = directory.children();
  const auto found = std::ranges::lower_bound(children, name, {}, &DirEntry::name);
  if (found == children.end() || found->name != name) {
    return nullptr;
  }
  return &*found;
}

std::shared_ptr<const Node> rebuilt(const Node& node, const InodeAttr& attr,
                                    std::vector<DirEntry> children) {
  std::shared_ptr<const ExtendedAttributeSpaces> spaces;
  if (node.xattr_spaces() != nullptr) {
    spaces = std::make_shared<const ExtendedAttributeSpaces>(*node.xattr_spaces());
  }
  return std::make_shared<const Node>(attr, std::move(children), node.content(),
                                      node.covered_length(), node.has_named_streams(),
                                      std::move(spaces), node.icb());
}

std::shared_ptr<const Node> with_attr(const Node& node, const InodeAttr& attr) {
  return rebuilt(node, attr, {node.children().begin(), node.children().end()});
}

void touch_modified(InodeAttr& attr, FileTime now) {
  attr.times.access = now;
  attr.times.modify = now;
  attr.times.attribute = now;
  attr.times.access_invalid = false;
  attr.times.modify_invalid = false;
  attr.times.attribute_invalid = false;
}

void touch_attribute(InodeAttr& attr, FileTime now) {
  attr.times.attribute = now;
  attr.times.attribute_invalid = false;
}

std::uint32_t type_bits_of(FileKind kind) {
  if (kind == FileKind::kDirectory) {
    return S_IFDIR;
  }
  if (kind == FileKind::kSymlink) {
    return S_IFLNK;
  }
  return S_IFREG;
}

// 移動先の名前 replaced を moved で上書きしてよいか。上書きしないなら成功。
Result<void> check_replace(const Node& moved, const Node* replaced, RenameMode mode) {
  if (replaced == nullptr) {
    return {};
  }
  if (mode == RenameMode::kNoReplace) {
    return failure(ErrorCode::kExists, "the name already exists");
  }
  const bool is_moved_directory = moved.attr().kind == FileKind::kDirectory;
  const bool is_replaced_directory = replaced->attr().kind == FileKind::kDirectory;
  if (is_moved_directory && !is_replaced_directory) {
    return failure(ErrorCode::kNotDirectory, "not a directory");
  }
  if (!is_moved_directory && is_replaced_directory) {
    return failure(ErrorCode::kIsDirectory, "is a directory");
  }
  if (is_replaced_directory && !replaced->children().empty()) {
    return failure(ErrorCode::kNotEmpty, "the directory is not empty");
  }
  return {};
}

// 作るものの許可と Extended Attributes Space
struct Inheritance {
  std::uint32_t mode = 0;
  std::shared_ptr<const ExtendedAttributeSpaces> spaces;
};

// 親の Default ACL を受け継ぐ。親が Default ACL を持たなければ umask を当てる
Result<Inheritance> inherit_acl(const Node& parent, const Node& child, const NewOwner& owner) {
  std::uint32_t mode = owner.mode & kPermissionBits;
  if (child.attr().kind == FileKind::kSymlink) {
    return Inheritance{.mode = mode, .spaces = nullptr};
  }
  Logger quiet;
  const std::vector<XattrEntry> stored = collect_xattrs(parent.xattr_spaces(), quiet);
  const auto found = std::ranges::find(stored, kDefaultAclName, &XattrEntry::name);
  if (found == stored.end()) {
    return Inheritance{.mode = mode & ~owner.umask, .spaces = nullptr};
  }
  const Result<std::vector<AclEntry>> parsed = parse_acl(found->value);
  const std::vector<AclEntry>* defaults = parsed.value_or_null();
  if (defaults == nullptr) {
    return *parsed.error_if_failed();
  }
  const std::vector<AclEntry> access = inherited_acl(*defaults, mode);
  std::vector<XattrEntry> acls;
  if (!is_mode_equivalent(access)) {
    acls.push_back(XattrEntry{
        .name = std::string{kAccessAclName}, .value = encode_acl(access), .read_only = false});
  }
  if (child.attr().kind == FileKind::kDirectory) {
    acls.push_back(XattrEntry{
        .name = std::string{kDefaultAclName}, .value = found->value, .read_only = false});
  }
  if (acls.empty()) {
    return Inheritance{.mode = mode, .spaces = nullptr};
  }
  return Inheritance{.mode = mode,
                     .spaces = std::make_shared<const ExtendedAttributeSpaces>(
                         new_xattr_spaces(acls, attribute_room(child)))};
}

// レコードのノードの値の属性。種類・サイズ・ブロック数は `kept` のものを使う（無ければ値から作る）
InodeAttr attr_of_value(const NodeValue& value, const Node* kept) {
  InodeAttr attr = kept == nullptr ? InodeAttr{.ino = value.ino,
                                               .kind = value.kind,
                                               .size = value.size,
                                               .link_count = 0,
                                               .mode = 0,
                                               .uid = 0,
                                               .gid = 0,
                                               .rdev = 0,
                                               .blocks = 0,
                                               .times = {}}
                                   : kept->attr();
  attr.mode = value.mode;
  attr.uid = value.uid;
  attr.gid = value.gid;
  attr.link_count = value.link_count;
  attr.times = value.times;
  return attr;
}

std::shared_ptr<const ExtendedAttributeSpaces> spaces_of(const NodeValue& value) {
  if (value.spaces.embedded.empty() && value.spaces.icb.empty()) {
    return nullptr;
  }
  return std::make_shared<const ExtendedAttributeSpaces>(value.spaces);
}

// ジャーナルから戻す、まだ木に無いノード
std::shared_ptr<const Node> new_node_of(const NodeValue& value) {
  FileContent content = std::vector<FileExtent>{};
  if (value.kind == FileKind::kSymlink) {
    content = SymlinkTarget{value.symlink_target};
  }
  return std::make_shared<const Node>(attr_of_value(value, nullptr), std::vector<DirEntry>{},
                                      std::move(content), 0, false, spaces_of(value));
}

// 名前空間の変更 1 つを、変更のログのレコードにする。ノードの値は公開する次のバージョンから取る
// `orphans`は、開いているので木に残すリンク数 0 のノード。異常終了の後は開いているプロセスが
// 無いので、ジャーナルから戻すときは除く
ChangeRecord record_of(const NamespaceChange& change, const MetadataTree& next,
                       std::span<const Ino> orphans) {
  NamespaceRecord record;
  for (const EntryEdit& edit : change.edits) {
    record.entries.push_back(
        EntryValue{.directory = edit.directory, .name = edit.name, .entry = edit.entry});
  }
  for (const Ino ino : change.members) {
    record.nodes.push_back(node_value_of(*next.node(ino)));
  }
  record.removed = change.removed;
  record.removed.insert(record.removed.end(), orphans.begin(), orphans.end());
  return record;
}

}  // namespace

void NamespaceEditor::set_journal(JournalSink* journal) noexcept { journal_ = journal; }

NamespaceEditor::NamespaceEditor(SnapshotSource& source, DirtyLayer& dirty, TreeWriter& writer,
                                 SpaceAccount& space, FileSystem& filesystem) noexcept
    : source_(source), dirty_(dirty), writer_(writer), space_(space), fs_(filesystem) {}

const Node* NamespaceEditor::node_in(const Draft& draft, const Snapshot& snap, Ino ino) {
  const auto found = draft.nodes.find(ino);
  return found == draft.nodes.end() ? snap.node(ino) : found->second.get();
}

void NamespaceEditor::put_entry(Draft& draft, const Snapshot& snap, Ino directory,
                                std::string_view name, std::optional<DirEntry> entry,
                                FileTime now) {
  const Node& node = *node_in(draft, snap, directory);
  std::vector<DirEntry> children{node.children().begin(), node.children().end()};
  const auto position = std::ranges::lower_bound(children, name, {}, &DirEntry::name);
  const bool exists = position != children.end() && position->name == name;
  if (!entry.has_value()) {
    children.erase(position);
  } else if (exists) {
    *position = *entry;
  } else {
    children.insert(position, *entry);
  }
  InodeAttr attr = node.attr();
  touch_modified(attr, now);
  draft.nodes.insert_or_assign(directory, rebuilt(node, attr, std::move(children)));
  draft.change.edits.push_back(
      EntryEdit{.directory = directory, .name = std::string{name}, .entry = std::move(entry)});
  draft.change.members.push_back(directory);
}

void NamespaceEditor::change_links(Draft& draft, const Snapshot& snap, Ino ino, int delta) {
  const Node& node = *node_in(draft, snap, ino);
  InodeAttr attr = node.attr();
  attr.link_count = static_cast<std::uint32_t>(static_cast<int>(attr.link_count) + delta);
  draft.nodes.insert_or_assign(ino, with_attr(node, attr));
}

void NamespaceEditor::drop_link(Draft& draft, const Node& node, FileTime now) {
  InodeAttr attr = node.attr();
  attr.link_count -= 1;
  touch_attribute(attr, now);
  if (attr.link_count > 0) {
    draft.nodes.insert_or_assign(attr.ino, with_attr(node, attr));
    draft.change.members.push_back(attr.ino);
    return;
  }
  if (open_counts_.contains(attr.ino)) {
    draft.nodes.insert_or_assign(attr.ino, with_attr(node, attr));
    return;
  }
  draft.removed.push_back(attr.ino);
}

void NamespaceEditor::publish(const EditGuard& edits, const Snapshot& snap, Draft draft) {
  std::vector<std::shared_ptr<const Node>> nodes;
  std::vector<Ino> changed = draft.removed;
  for (const auto& [ino, node] : draft.nodes) {
    nodes.push_back(node);
    changed.push_back(ino);
  }
  auto next =
      std::make_shared<const MetadataTree>(snap.version()->with_nodes(nodes, draft.removed));
  writer_.add_abandoned(edits, *next, changed, draft.change.edits);
  std::vector<Ino>& members = draft.change.members;
  std::erase_if(members, [&draft](Ino ino) {
    return std::ranges::find(draft.removed, ino) != draft.removed.end();
  });
  std::ranges::sort(members);
  const auto duplicates = std::ranges::unique(members);
  members.erase(duplicates.begin(), duplicates.end());
  draft.change.removed = draft.removed;
  // 変更を積む（時刻を入れる）のを先にし、ジャーナルに書くのはその後にする。
  // 記録していない変更の時刻より後に書いた .seg を、古い部分として消さないため
  std::optional<ChangeRecord> record;
  if (journal_ != nullptr) {
    std::vector<Ino> orphans;
    for (const auto& [ino, node] : draft.nodes) {
      if (node->attr().link_count == 0) {
        orphans.push_back(ino);
      }
    }
    record = record_of(draft.change, *next, orphans);
  }
  writer_.add_change(edits, std::move(draft.change));
  if (record.has_value()) {
    journal_->on_change(*record);
  }
  const SpaceAccount::Change change = space_.begin_change();
  space_.replace(change, snap, *next, changed, writer_.unrecorded_load(edits));
  if (draft.removed.empty()) {
    source_.publish(std::move(next));
    return;
  }
  const std::vector<DirtyLayer::DirtyStep> discard{
      DirtyLayer::DirtyStep{.kind = DirtyLayer::DirtyStep::Kind::kDiscard,
                            .first = 0,
                            .second = std::numeric_limits<std::uint64_t>::max(),
                            .content = {}}};
  dirty_.edit(draft.removed.front(), discard, source_, std::move(next), std::nullopt);
}

Result<InodeAttr> NamespaceEditor::attr_of(Ino ino) const {
  return fs_.getattr(fs_.acquire_snapshot(), ino);
}

Result<void> NamespaceEditor::admit_names(const UnrecordedLoad& added) {
  const SpaceAccount::Change change = space_.begin_change();
  if (!space_.admits_load(change, added)) {
    return failure(ErrorCode::kNoSpace, "no space for a new name");
  }
  return {};
}

// 下書きを公開した後に、記録していない変更のすべてを記録できるかを確かめる。何も変えない。
Result<void> NamespaceEditor::admit_draft(const EditGuard& edits, const Draft& draft) {
  std::vector<std::shared_ptr<const Node>> nodes;
  nodes.reserve(draft.nodes.size());
  for (const auto& [ino, node] : draft.nodes) {
    nodes.push_back(node);
  }
  const UnrecordedLoad load = writer_.load_after(edits, nodes, draft.removed, draft.change.edits);
  const SpaceAccount::Change change = space_.begin_change();
  if (!space_.admits_edit(change, load)) {
    return failure(ErrorCode::kNoSpace, "no space to record the change of the directory");
  }
  return {};
}

Result<InodeAttr> NamespaceEditor::add_new(Ino parent, std::string_view name, const NewOwner& owner,
                                           const NewContent& content) {
  Ino ino = 0;
  {
    const EditGuard edits = writer_.hold_edits();
    const Snapshot snap = source_.acquire();
    const Result<const Node*> found = directory_of(snap, parent);
    const Node* const* directory = found.value_or_null();
    if (directory == nullptr) {
      return *found.error_if_failed();
    }
    const Result<void> checked = check_name(name);
    const Error* invalid = checked.error_if_failed();
    if (invalid != nullptr) {
      return *invalid;
    }
    if (find_entry(**directory, name) != nullptr) {
      return failure(ErrorCode::kExists, "the name already exists");
    }
    const bool is_directory = content.kind == FileKind::kDirectory;
    if (is_directory && (*directory)->attr().link_count >= kMaxLinkCount) {
      return failure(ErrorCode::kTooManyLinks, "too many links");
    }
    const Result<void> admitted =
        admit_names(UnrecordedLoad{.nodes = 1, .name_bytes = name_bytes_of(name)});
    const Error* full = admitted.error_if_failed();
    if (full != nullptr) {
      return *full;
    }
    const Result<std::uint64_t> taken = writer_.take_unique_id(edits);
    const std::uint64_t* unique_id = taken.value_or_null();
    if (unique_id == nullptr) {
      return *taken.error_if_failed();
    }
    ino = InodeAllocator::ino_of(*unique_id);
    const FileTime now = now_file_time();
    InodeAttr attr{.ino = ino,
                   .kind = content.kind,
                   .size = content.size,
                   .link_count = 1,
                   .mode = type_bits_of(content.kind) | (owner.mode & kPermissionBits),
                   .uid = owner.uid,
                   .gid = owner.gid,
                   .rdev = 0,
                   .blocks = 0,
                   .times = {}};
    touch_modified(attr, now);
    attr.times.create = now;
    const Node provisional(attr, {}, content.content, 0, false, nullptr);
    Result<Inheritance> inherited = inherit_acl(**directory, provisional, owner);
    Inheritance* inheritance = inherited.value_or_null();
    if (inheritance == nullptr) {
      return *inherited.error_if_failed();
    }
    attr.mode = type_bits_of(content.kind) | inheritance->mode;
    Draft draft;
    draft.nodes.emplace(
        ino, std::make_shared<const Node>(attr, std::vector<DirEntry>{}, content.content, 0, false,
                                          std::move(inheritance->spaces)));
    put_entry(draft, snap, parent, name,
              DirEntry{.name = std::string{name},
                       .ino = ino,
                       .kind = content.kind,
                       .hidden = false,
                       .unique_id = static_cast<std::uint32_t>(*unique_id)},
              now);
    if (is_directory) {
      change_links(draft, snap, parent, 1);
    }
    draft.change.members.push_back(ino);
    const Result<void> recordable = admit_draft(edits, draft);
    const Error* unrecordable = recordable.error_if_failed();
    if (unrecordable != nullptr) {
      return *unrecordable;
    }
    if (content.is_opened) {
      open_counts_[ino] = 1;
    }
    publish(edits, snap, std::move(draft));
  }
  return attr_of(ino);
}

Result<InodeAttr> NamespaceEditor::create(Ino parent, std::string_view name,
                                          const NewOwner& owner) {
  return add_new(parent, name, owner,
                 NewContent{.kind = FileKind::kRegular,
                            .content = std::vector<FileExtent>{},
                            .size = 0,
                            .is_opened = true});
}

Result<InodeAttr> NamespaceEditor::make_file(Ino parent, std::string_view name,
                                             const NewOwner& owner) {
  return add_new(parent, name, owner,
                 NewContent{.kind = FileKind::kRegular,
                            .content = std::vector<FileExtent>{},
                            .size = 0,
                            .is_opened = false});
}

Result<InodeAttr> NamespaceEditor::make_directory(Ino parent, std::string_view name,
                                                  const NewOwner& owner) {
  return add_new(
      parent, name, owner,
      NewContent{
          .kind = FileKind::kDirectory, .content = EmbeddedData{}, .size = 0, .is_opened = false});
}

Result<InodeAttr> NamespaceEditor::make_symlink(Ino parent, std::string_view name,
                                                std::string_view target, const NewOwner& owner) {
  const Result<std::vector<std::byte>> encoded = encode_pathname(target);
  const std::vector<std::byte>* components = encoded.value_or_null();
  if (components == nullptr) {
    return *encoded.error_if_failed();
  }
  if (components->size() > kMaxEmbeddedPathBytes) {
    return failure(ErrorCode::kNameTooLong, "the symbolic link target is too long");
  }
  return add_new(parent, name, NewOwner{.mode = kSymlinkMode, .uid = owner.uid, .gid = owner.gid},
                 NewContent{.kind = FileKind::kSymlink,
                            .content = SymlinkTarget{target},
                            .size = components->size(),
                            .is_opened = false});
}

Result<InodeAttr> NamespaceEditor::link(Ino ino, Ino parent, std::string_view name) {
  {
    const EditGuard edits = writer_.hold_edits();
    const Snapshot snap = source_.acquire();
    const Node* target = snap.node(ino);
    if (target == nullptr || target->attr().link_count == 0) {
      return failure(ErrorCode::kNotFound, "no such file");
    }
    if (target->attr().kind == FileKind::kDirectory) {
      return failure(ErrorCode::kPermissionDenied, "a directory cannot be linked");
    }
    if (target->attr().link_count >= kMaxLinkCount) {
      return failure(ErrorCode::kTooManyLinks, "too many links");
    }
    const Result<const Node*> found = directory_of(snap, parent);
    const Node* const* directory = found.value_or_null();
    if (directory == nullptr) {
      return *found.error_if_failed();
    }
    const Result<void> checked = check_name(name);
    const Error* invalid = checked.error_if_failed();
    if (invalid != nullptr) {
      return *invalid;
    }
    if (find_entry(**directory, name) != nullptr) {
      return failure(ErrorCode::kExists, "the name already exists");
    }
    const Result<void> admitted =
        admit_names(UnrecordedLoad{.nodes = 1, .name_bytes = name_bytes_of(name)});
    const Error* full = admitted.error_if_failed();
    if (full != nullptr) {
      return *full;
    }
    const Result<std::uint64_t> taken = writer_.take_unique_id(edits);
    const std::uint64_t* unique_id = taken.value_or_null();
    if (unique_id == nullptr) {
      return *taken.error_if_failed();
    }
    const FileTime now = now_file_time();
    InodeAttr attr = target->attr();
    attr.link_count += 1;
    touch_attribute(attr, now);
    Draft draft;
    draft.nodes.emplace(ino, with_attr(*target, attr));
    put_entry(draft, snap, parent, name,
              DirEntry{.name = std::string{name},
                       .ino = ino,
                       .kind = attr.kind,
                       .hidden = false,
                       .unique_id = static_cast<std::uint32_t>(*unique_id)},
              now);
    draft.change.members.push_back(ino);
    const Result<void> recordable = admit_draft(edits, draft);
    const Error* unrecordable = recordable.error_if_failed();
    if (unrecordable != nullptr) {
      return *unrecordable;
    }
    publish(edits, snap, std::move(draft));
  }
  return attr_of(ino);
}

Result<void> NamespaceEditor::remove(Ino parent, std::string_view name, bool is_directory) {
  const EditGuard edits = writer_.hold_edits();
  const Snapshot snap = source_.acquire();
  const Result<const Node*> found = directory_of(snap, parent);
  const Node* const* directory = found.value_or_null();
  if (directory == nullptr) {
    return *found.error_if_failed();
  }
  const DirEntry* entry = find_entry(**directory, name);
  if (entry == nullptr) {
    return failure(ErrorCode::kNotFound, "no such name");
  }
  const Node* node = snap.node(entry->ino);
  const bool is_found_directory = node->attr().kind == FileKind::kDirectory;
  if (is_directory && !is_found_directory) {
    return failure(ErrorCode::kNotDirectory, "not a directory");
  }
  if (is_directory && !node->children().empty()) {
    return failure(ErrorCode::kNotEmpty, "the directory is not empty");
  }
  if (!is_directory && is_found_directory) {
    return failure(ErrorCode::kIsDirectory, "is a directory");
  }
  const FileTime now = now_file_time();
  Draft draft;
  put_entry(draft, snap, parent, name, std::nullopt, now);
  if (is_directory) {
    draft.removed.push_back(entry->ino);
    change_links(draft, snap, parent, -1);
  } else {
    drop_link(draft, *node, now);
  }
  const Result<void> recordable = admit_draft(edits, draft);
  const Error* unrecordable = recordable.error_if_failed();
  if (unrecordable != nullptr) {
    return *unrecordable;
  }
  publish(edits, snap, std::move(draft));
  return {};
}

Result<void> NamespaceEditor::unlink(Ino parent, std::string_view name) {
  return remove(parent, name, false);
}

Result<void> NamespaceEditor::remove_directory(Ino parent, std::string_view name) {
  return remove(parent, name, true);
}

Result<void> NamespaceEditor::move(const Snapshot& snap, Draft& draft,
                                   const RenameRequest& request) {
  const Result<const Node*> from = directory_of(snap, request.parent);
  const Node* const* source = from.value_or_null();
  if (source == nullptr) {
    return *from.error_if_failed();
  }
  const Result<const Node*> into = directory_of(snap, request.new_parent);
  const Node* const* destination = into.value_or_null();
  if (destination == nullptr) {
    return *into.error_if_failed();
  }
  const Result<void> checked = check_name(request.new_name);
  const Error* invalid = checked.error_if_failed();
  if (invalid != nullptr) {
    return *invalid;
  }
  const DirEntry* entry = find_entry(**source, request.name);
  if (entry == nullptr) {
    return failure(ErrorCode::kNotFound, "no such name");
  }
  const Node& moved = *snap.node(entry->ino);
  const DirEntry* target = find_entry(**destination, request.new_name);
  const Node* replaced = target == nullptr ? nullptr : snap.node(target->ino);
  const Result<void> replaceable = check_replace(moved, replaced, request.mode);
  const Error* refused = replaceable.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  if (replaced == &moved) {
    return {};
  }
  // ディレクトリをディレクトリでないものへ移す組み合わせは check_replace() が拒んでいるので、
  // 上書きしなければ移動先の親のリンクが 1 つ増える。
  const bool adds_link = moved.attr().kind == FileKind::kDirectory &&
                         request.parent != request.new_parent && replaced == nullptr;
  if (adds_link && (*destination)->attr().link_count >= kMaxLinkCount) {
    return failure(ErrorCode::kTooManyLinks, "too many links");
  }
  apply_move(snap, draft, request, *entry, replaced);
  return {};
}

void NamespaceEditor::apply_move(const Snapshot& snap, Draft& draft, const RenameRequest& request,
                                 const DirEntry& entry, const Node* replaced) {
  const FileTime now = now_file_time();
  const Node& moved = *snap.node(entry.ino);
  DirEntry renamed = entry;
  renamed.name = std::string{request.new_name};
  put_entry(draft, snap, request.parent, request.name, std::nullopt, now);
  put_entry(draft, snap, request.new_parent, request.new_name, renamed, now);
  InodeAttr attr = moved.attr();
  touch_attribute(attr, now);
  draft.nodes.insert_or_assign(entry.ino, with_attr(moved, attr));
  draft.change.members.push_back(entry.ino);
  const bool is_across = request.parent != request.new_parent;
  if (moved.attr().kind == FileKind::kDirectory && is_across) {
    change_links(draft, snap, request.parent, -1);
    change_links(draft, snap, request.new_parent, 1);
  }
  if (replaced != nullptr && replaced->attr().kind == FileKind::kDirectory) {
    draft.removed.push_back(replaced->attr().ino);
    change_links(draft, snap, request.new_parent, -1);
  } else if (replaced != nullptr) {
    drop_link(draft, *replaced, now);
  }
  if (is_across) {
    draft.change.first = request.new_parent;
  }
}

Result<void> NamespaceEditor::rename(Ino parent, std::string_view name, Ino new_parent,
                                     std::string_view new_name, RenameMode mode) {
  const EditGuard edits = writer_.hold_edits();
  const Snapshot snap = source_.acquire();
  Draft draft;
  const Result<void> moved = move(snap, draft,
                                  RenameRequest{.parent = parent,
                                                .name = name,
                                                .new_parent = new_parent,
                                                .new_name = new_name,
                                                .mode = mode});
  const Error* refused = moved.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  if (draft.change.edits.empty()) {
    return {};
  }
  const Result<void> recordable = admit_draft(edits, draft);
  const Error* unrecordable = recordable.error_if_failed();
  if (unrecordable != nullptr) {
    return *unrecordable;
  }
  publish(edits, snap, std::move(draft));
  return {};
}

Result<void> NamespaceEditor::open(Ino ino) {
  const EditGuard edits = writer_.hold_edits();
  if (source_.acquire().node(ino) == nullptr) {
    return failure(ErrorCode::kNotFound, "no such file");
  }
  ++open_counts_[ino];
  return {};
}

bool NamespaceEditor::release(Ino ino) {
  const EditGuard edits = writer_.hold_edits();
  const auto found = open_counts_.find(ino);
  if (found == open_counts_.end()) {
    return false;
  }
  if (--found->second > 0) {
    return false;
  }
  open_counts_.erase(found);
  const Snapshot snap = source_.acquire();
  if (snap.node(ino)->attr().link_count > 0) {
    return false;
  }
  Draft draft;
  draft.removed.push_back(ino);
  publish(edits, snap, std::move(draft));
  return true;
}

Result<void> NamespaceEditor::replay_entry(Draft& draft, const Snapshot& snap,
                                           const EntryValue& value, FileTime now) {
  const Node* directory = node_in(draft, snap, value.directory);
  if (directory == nullptr || directory->attr().kind != FileKind::kDirectory) {
    return failure(ErrorCode::kNotFound, "the directory of a journaled entry is missing");
  }
  const bool has_target =
      !value.entry.has_value() || node_in(draft, snap, value.entry->ino) != nullptr;
  if (!has_target) {
    return failure(ErrorCode::kNotFound, "the node of a journaled entry is missing");
  }
  if (!value.entry.has_value() && find_entry(*directory, value.name) == nullptr) {
    return {};
  }
  put_entry(draft, snap, value.directory, value.name, value.entry, now);
  return {};
}

// 名前を足すだけのレコード（作成・link）は、木に無い名前を、普段の操作と同じく先に確かめる。
Result<void> NamespaceEditor::admit_replayed(const EditGuard& edits, const Snapshot& snap,
                                             const NamespaceRecord& record, const Draft& draft) {
  UnrecordedLoad added;
  bool only_adds = true;
  for (const EntryValue& value : record.entries) {
    only_adds = only_adds && value.entry.has_value();
    const Node* directory = snap.node(value.directory);
    if (directory == nullptr || find_entry(*directory, value.name) == nullptr) {
      ++added.nodes;
      added.name_bytes += name_bytes_of(value.name);
    }
  }
  if (only_adds && added.nodes > 0) {
    const Result<void> admitted = admit_names(added);
    const Error* full = admitted.error_if_failed();
    if (full != nullptr) {
      return *full;
    }
  }
  return admit_draft(edits, draft);
}

Result<void> NamespaceEditor::replay(const NamespaceRecord& record) {
  const EditGuard edits = writer_.hold_edits();
  const Snapshot snap = source_.acquire();
  const FileTime now = now_file_time();
  Draft draft;
  for (const NodeValue& value : record.nodes) {
    if (snap.node(value.ino) == nullptr) {
      writer_.reserve_unique_id(edits, value.unique_id);
      draft.nodes.insert_or_assign(value.ino, new_node_of(value));
      draft.change.members.push_back(value.ino);
    }
  }
  for (const EntryValue& value : record.entries) {
    const Result<void> replayed = replay_entry(draft, snap, value, now);
    const Error* refused = replayed.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
  }
  for (const NodeValue& value : record.nodes) {
    const Node* kept = snap.node(value.ino);
    if (kept != nullptr) {
      const Node& current = *node_in(draft, snap, value.ino);
      draft.nodes.insert_or_assign(
          value.ino,
          std::make_shared<const Node>(
              attr_of_value(value, &current),
              std::vector<DirEntry>{current.children().begin(), current.children().end()},
              current.content(), current.covered_length(), current.has_named_streams(),
              spaces_of(value), current.icb()));
      draft.change.members.push_back(value.ino);
    }
  }
  for (const Ino ino : record.removed) {
    if (snap.node(ino) != nullptr) {
      draft.nodes.erase(ino);
      draft.removed.push_back(ino);
    }
  }
  const Result<void> admitted = admit_replayed(edits, snap, record, draft);
  const Error* full = admitted.error_if_failed();
  if (full != nullptr) {
    return *full;
  }
  publish(edits, snap, std::move(draft));
  return {};
}

}  // namespace rurifs
