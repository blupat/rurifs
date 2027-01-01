#include "rurifs/fs/tree_writer.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/extent_edit.hpp"
#include "rurifs/fs/inode_allocator.hpp"
#include "rurifs/udf/xattr_space.hpp"

namespace rurifs {

namespace {

OwnerAttributes owner_of(const InodeAttr& attr) {
  return OwnerAttributes{.mode = attr.mode, .uid = attr.uid, .gid = attr.gid};
}

using Locations = std::unordered_map<Ino, LogicalBlockAddress>;

// File Entry を持つか。このマウントで作って記録したか、マウントで読んだノード（ICB の位置を持つ）。
bool has_entry(const Locations& placed, Ino ino, const Node& node) {
  return placed.contains(ino) || node.icb() != LogicalBlockAddress{};
}

LogicalBlockAddress location_of(const Locations& placed, Ino ino, const Node& node) {
  const auto found = placed.find(ino);
  return found == placed.end() ? node.icb() : found->second;
}

std::uint16_t link_count_of(const Node& node) noexcept {
  return static_cast<std::uint16_t>(node.attr().link_count);
}

// 要求を組み立てる状態
struct Walk {
  const MetadataTree& tree;
  const Snapshot& base;
  const Locations& placed;
  std::span<const Ino> first;
  PartitionRef physical = 0;
  std::map<Ino, std::size_t> created;
  std::vector<Ino> created_inos;
};

// 記録済みのノードの Extended Attributes Space のうち、`base` と違う側
AttributeChange attribute_change(const Walk& walk, Ino ino, const Node& node) {
  const ExtendedAttributeSpaces none{};
  const ExtendedAttributeSpaces* now = node.xattr_spaces();
  const Node* before = walk.base.node(ino);
  const ExtendedAttributeSpaces* then = before == nullptr ? nullptr : before->xattr_spaces();
  const ExtendedAttributeSpaces& current = now == nullptr ? none : *now;
  const ExtendedAttributeSpaces& recorded = then == nullptr ? none : *then;
  AttributeChange change;
  if (current.embedded != recorded.embedded) {
    change.embedded = current.embedded;
  }
  if (current.icb != recorded.icb) {
    change.icb = current.icb;
  }
  return change;
}

// 作るノードの Extended Attributes Space のうち、空でない側
AttributeChange created_attributes(const Node& node) {
  AttributeChange change;
  const ExtendedAttributeSpaces* spaces = node.xattr_spaces();
  if (spaces == nullptr) {
    return change;
  }
  if (!spaces->embedded.empty()) {
    change.embedded = spaces->embedded;
  }
  if (!spaces->icb.empty()) {
    change.icb = spaces->icb;
  }
  return change;
}

// 作るノードの CommitRequest::created の添字。無ければ積む。
std::size_t created_index(Walk& walk, Ino ino, const Node& node, CommitRequest& request) {
  const auto found = walk.created.find(ino);
  if (found != walk.created.end()) {
    return found->second;
  }
  CreatedEntry entry{.kind = node.attr().kind,
                     .unique_id = InodeAllocator::unique_id_of(ino),
                     .owner = owner_of(node.attr()),
                     .times = node.attr().times,
                     .link_count = link_count_of(node),
                     .symlink_target = {},
                     .attributes = created_attributes(node)};
  const auto* target = std::get_if<SymlinkTarget>(&node.content());
  if (target != nullptr) {
    entry.symlink_target = *target;
  }
  request.created.push_back(std::move(entry));
  walk.created.emplace(ino, request.created.size() - 1);
  walk.created_inos.push_back(ino);
  return request.created.size() - 1;
}

DirectoryRecord record_of(Walk& walk, const DirEntry& entry, const Node& child,
                          CommitRequest& request) {
  DirectoryRecord record{.name = entry.name,
                         .icb = {},
                         .unique_id = entry.unique_id,
                         .is_directory = entry.kind == FileKind::kDirectory,
                         .is_hidden = entry.hidden,
                         .created = std::nullopt};
  if (has_entry(walk.placed, entry.ino, child)) {
    record.icb = location_of(walk.placed, entry.ino, child);
  } else {
    record.created = created_index(walk, entry.ino, child, request);
  }
  return record;
}

// `directory` と、その下のディレクトリのうち、`base` とノードが違うものを `request.directories`
// に積む。
void collect_directories(Walk& walk, const Node& directory, const Node& parent,
                         CommitRequest& request) {
  const Ino ino = directory.attr().ino;
  const Ino parent_ino = parent.attr().ino;
  const bool is_changed = walk.base.node(ino) != &directory;
  DirectoryRewrite rewrite{
      .icb = {},
      .parent = {},
      .parent_unique_id = static_cast<std::uint32_t>(InodeAllocator::unique_id_of(parent_ino)),
      .entries = {},
      .owner = owner_of(directory.attr()),
      .times = directory.attr().times,
      .created = std::nullopt,
      .parent_created = std::nullopt,
      .link_count = link_count_of(directory),
      .switches_first = std::ranges::find(walk.first, ino) != walk.first.end()};
  std::vector<const Node*> subdirectories;
  for (const DirEntry& entry : directory.children()) {
    const Node* child = walk.tree.node(entry.ino);
    if (child == nullptr) {
      continue;
    }
    if (is_changed) {
      rewrite.entries.push_back(record_of(walk, entry, *child, request));
    }
    if (entry.kind == FileKind::kDirectory) {
      subdirectories.push_back(child);
    }
  }
  if (is_changed) {
    if (has_entry(walk.placed, ino, directory)) {
      rewrite.icb = location_of(walk.placed, ino, directory);
      rewrite.attributes = attribute_change(walk, ino, directory);
    } else {
      rewrite.created = created_index(walk, ino, directory, request);
    }
    if (has_entry(walk.placed, parent_ino, parent)) {
      rewrite.parent = location_of(walk.placed, parent_ino, parent);
    } else {
      rewrite.parent_created = created_index(walk, parent_ino, parent, request);
    }
    request.directories.push_back(std::move(rewrite));
  }
  for (const Node* child : subdirectories) {
    collect_directories(walk, *child, directory, request);
  }
}

std::vector<FileExtent> extents_in(const Snapshot& snapshot, Ino ino) {
  return extents_of(snapshot.node(ino));
}

// エクステントの列を持たないノード（embedded data のファイル・シンボリックリンクなど）。
void collect_entry(Walk& walk, Ino ino, const Node& node, CommitRequest& request) {
  if (has_entry(walk.placed, ino, node)) {
    request.entries.push_back(EntryRewrite{.icb = location_of(walk.placed, ino, node),
                                           .owner = owner_of(node.attr()),
                                           .times = node.attr().times,
                                           .link_count = link_count_of(node),
                                           .attributes = attribute_change(walk, ino, node)});
    return;
  }
  static_cast<void>(created_index(walk, ino, node, request));
}

// `changed` のうち、ディレクトリでないノードを `request.files`・`entries`・`created` に積む。
void collect_files(Walk& walk, std::span<const Ino> changed, CommitRequest& request) {
  for (const Ino ino : changed) {
    const Node* node = walk.tree.node(ino);
    if (node == nullptr || node->attr().kind == FileKind::kDirectory) {
      continue;
    }
    const auto* content = std::get_if<std::vector<FileExtent>>(&node->content());
    if (content == nullptr) {
      collect_entry(walk, ino, *node, request);
      continue;
    }
    const std::vector<FileExtent>& extents = *content;
    std::vector<BlockRange> released =
        released_blocks(extents_in(walk.base, ino), extents, walk.physical);
    const bool exists = has_entry(walk.placed, ino, *node);
    if (!exists && node->attr().link_count == 0) {
      request.unused_data.insert(request.unused_data.end(), released.begin(), released.end());
      continue;
    }
    FileRewrite rewrite{.icb = {},
                        .extents = extents,
                        .information_length = node->attr().size,
                        .released = std::move(released),
                        .times = node->attr().times,
                        .owner = owner_of(node->attr()),
                        .created = std::nullopt,
                        .link_count = link_count_of(*node)};
    if (exists) {
      rewrite.icb = location_of(walk.placed, ino, *node);
      rewrite.attributes = attribute_change(walk, ino, *node);
    } else {
      rewrite.created = created_index(walk, ino, *node, request);
    }
    request.files.push_back(std::move(rewrite));
  }
}

// `base` にあり記録するバージョンに無いノードを `request.removed` に積む。
void collect_removed(const Walk& walk, std::span<const Ino> changed, CommitRequest& request) {
  for (const Ino ino : changed) {
    const Node* before = walk.base.node(ino);
    if (before == nullptr || walk.tree.node(ino) != nullptr) {
      continue;
    }
    RemovedEntry removed{.icb = std::nullopt,
                         .is_directory = before->attr().kind == FileKind::kDirectory,
                         .released = {}};
    if (has_entry(walk.placed, ino, *before)) {
      removed.icb = location_of(walk.placed, ino, *before);
    }
    removed.released = released_blocks(extents_of(before), {}, walk.physical);
    request.removed.push_back(std::move(removed));
  }
}

// 開いたまま名前を除いて、File Entry をまだ残すノードを `request.orphaned` に積む。
void collect_orphaned(const Walk& walk, std::span<const Ino> changed, CommitRequest& request) {
  for (const Ino ino : changed) {
    const Node* node = walk.tree.node(ino);
    const bool is_orphaned =
        node != nullptr && node->attr().link_count == 0 && has_entry(walk.placed, ino, *node);
    if (is_orphaned) {
      request.orphaned.push_back(
          RemovedEntry{.icb = location_of(walk.placed, ino, *node),
                       .is_directory = node->attr().kind == FileKind::kDirectory,
                       .released = released_blocks(extents_of(node), {}, walk.physical)});
    }
  }
}

// `changed` のファイルを `before` から `next`
// へ差し替えると、どのバージョンも占めなくなるブロック。
std::vector<BlockRange> abandoned_blocks(const Snapshot& before, const MetadataTree& next,
                                         std::span<const Ino> changed, const Snapshot& recorded,
                                         const Snapshot& recording, PartitionRef physical) {
  std::vector<BlockRange> abandoned;
  for (const Ino ino : changed) {
    std::vector<FileExtent> kept = extents_in(recorded, ino);
    const std::vector<FileExtent> in_recording = extents_in(recording, ino);
    kept.insert(kept.end(), in_recording.begin(), in_recording.end());
    const std::vector<FileExtent> in_next = extents_of(next.node(ino));
    kept.insert(kept.end(), in_next.begin(), in_next.end());
    const std::vector<BlockRange> lost = released_blocks(extents_in(before, ino), kept, physical);
    abandoned.insert(abandoned.end(), lost.begin(), lost.end());
  }
  return abandoned;
}

// `from` の区画のノードのうち、`other` とノードが違うもの。
void add_differing(const MetadataTree::NodeMap& from, const MetadataTree::NodeMap& other,
                   std::vector<Ino>& inos) {
  for (const auto& [ino, node] : from) {
    const auto found = other.find(ino);
    if (found == other.end() || found->second != node) {
      inos.push_back(ino);
    }
  }
}

// 2 つのバージョンでノードが違う inode 番号（昇順）。
std::vector<Ino> changed_inos(const MetadataTree& before, const MetadataTree& after) {
  std::vector<Ino> inos;
  for (std::size_t index = 0; index < before.buckets().size(); ++index) {
    const std::shared_ptr<const MetadataTree::NodeMap>& old_bucket = before.buckets()[index];
    const std::shared_ptr<const MetadataTree::NodeMap>& new_bucket = after.buckets()[index];
    if (old_bucket != new_bucket) {
      add_differing(*old_bucket, *new_bucket, inos);
      add_differing(*new_bucket, *old_bucket, inos);
    }
  }
  std::ranges::sort(inos);
  const auto duplicates = std::ranges::unique(inos);
  inos.erase(duplicates.begin(), duplicates.end());
  return inos;
}

void apply_edit(std::vector<DirEntry>& children, const EntryEdit& edit) {
  if (!edit.entry.has_value()) {
    std::erase_if(children, [&edit](const DirEntry& entry) { return entry.name == edit.name; });
    return;
  }
  const auto position = std::ranges::lower_bound(children, edit.name, {}, &DirEntry::name);
  if (position != children.end() && position->name == edit.name) {
    *position = *edit.entry;
    return;
  }
  children.insert(position, *edit.entry);
}

std::shared_ptr<const Node> with_children(const Node& node, std::vector<DirEntry> children) {
  std::shared_ptr<const ExtendedAttributeSpaces> spaces;
  if (node.xattr_spaces() != nullptr) {
    spaces = std::make_shared<const ExtendedAttributeSpaces>(*node.xattr_spaces());
  }
  return std::make_shared<const Node>(node.attr(), std::move(children), node.content(),
                                      node.covered_length(), node.has_named_streams(),
                                      std::move(spaces), node.icb());
}

bool touches(const NamespaceChange& change, Ino directory) {
  return std::ranges::any_of(
      change.edits, [directory](const EntryEdit& edit) { return edit.directory == directory; });
}

// 途中の版のディレクトリに残す子か。最後に記録したバージョンにある（File Entry
// を持つ）か、この記録で 作る（選んだノード）なら残す。
bool keeps_child(Ino ino, const MetadataTree& base,
                 const std::unordered_map<Ino, std::shared_ptr<const Node>>& replaced) {
  return base.node(ino) != nullptr || replaced.contains(ino);
}

// 記録が成功したときに空きに戻るブロック
std::vector<BlockRange> released_by(const CommitRequest& request) {
  std::vector<BlockRange> released = request.unused_data;
  for (const FileRewrite& file : request.files) {
    released.insert(released.end(), file.released.begin(), file.released.end());
  }
  for (const RemovedEntry& removed : request.removed) {
    released.insert(released.end(), removed.released.begin(), removed.released.end());
  }
  return released;
}

// 親を指す File Identifier Descriptor の長さと、ブロックの終わりの詰めの長さ
constexpr std::uint64_t kParentIdentifierBytes = 40;
constexpr std::uint64_t kPaddingBytes = 32;

std::uint64_t ecc_blocks_of(std::uint64_t blocks) noexcept {
  return (blocks + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock;
}

bool has_child(const Node& directory, std::string_view name) {
  return std::ranges::binary_search(directory.children(), name, {}, &DirEntry::name);
}

// 長さが `bytes` のディレクトリの内容の全体を、新しい場所へ書き直すブロックの数。
std::uint64_t list_blocks_of(const Node& directory, std::uint64_t bytes, bool is_write_once) {
  const std::size_t embedded =
      directory.xattr_spaces() == nullptr ? 0 : directory.xattr_spaces()->embedded.size();
  if (kExtendedFileEntryHeadBytes + embedded + bytes <= kLogicalBlockSize) {
    return 0;
  }
  const std::uint64_t padding = (bytes + kLogicalBlockSize - 1) / kLogicalBlockSize * kPaddingBytes;
  std::uint64_t blocks = (bytes + padding + kLogicalBlockSize - 1) / kLogicalBlockSize;
  // 変わったブロックだけを置き換えるときは、消した名前の分も残る。
  blocks *= is_write_once ? 2 : 1;
  return blocks > kLogicalBlocksPerEccBlock ? blocks + 1 : blocks;
}

// ノードの Extended Attribute ICB の内容。無ければ空
std::span<const std::byte> attribute_icb_of(const Node* node) {
  if (node == nullptr || node->xattr_spaces() == nullptr) {
    return {};
  }
  return node->xattr_spaces()->icb;
}

// File Entry に収まらないエクステントを続ける Allocation Extent Descriptor の数。多めに見る
std::size_t extension_blocks_of(const Node& node) {
  constexpr std::size_t kInlineExtents = 100;
  constexpr std::size_t kExtentsPerBlock = 125;
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
  if (extents == nullptr || extents->size() <= kInlineExtents) {
    return 0;
  }
  return (extents->size() - kInlineExtents + kExtentsPerBlock - 1) / kExtentsPerBlock;
}

constexpr std::uint64_t kFirstUniqueId = 16;
constexpr std::uint64_t kLowerMask = 0xFFFFFFFF;
constexpr std::uint64_t kIdentifierFixedBytes = 38;
constexpr std::uint64_t kIdentifierAlignment = 4;
constexpr std::uint64_t kMaxEncodedNameBytes = 255;
// UTF-8 の続きのバイトの範囲と、U+0100 以上の文字・4 バイトの文字の先頭のバイトの最初の値
constexpr unsigned char kContinuationFirst = 0x80;
constexpr unsigned char kLeadFirst = 0xC0;
constexpr unsigned char kSixteenBitLeadFirst = 0xC4;
constexpr unsigned char kFourByteLeadFirst = 0xF0;

// マウントで最初に振る UniqueID。LVID の値は古いことがあるので、木の最大値も超える。
std::uint64_t first_unique_id(std::uint64_t recorded, const MetadataTree& tree) {
  std::uint64_t first = std::max(recorded, kFirstUniqueId);
  for (const Ino ino : tree.inodes()) {
    if (ino < kSubstituteBit) {
      first = std::max(first, InodeAllocator::unique_id_of(ino) + 1);
    }
  }
  if ((first & kLowerMask) < kFirstUniqueId) {
    first += kFirstUniqueId - (first & kLowerMask);
  }
  return first;
}

// 木の File Entry の数を、LVID の Implementation Use の数え方で数える（リンクの無いノードを除く）
void count_nodes(const MetadataTree& tree, CommitRequest& request) {
  for (const std::shared_ptr<const MetadataTree::NodeMap>& bucket : tree.buckets()) {
    for (const auto& [ino, node] : *bucket) {
      if (node->attr().link_count == 0) {
        continue;
      }
      if (node->attr().kind == FileKind::kDirectory) {
        ++request.directory_count;
      } else {
        ++request.file_count;
      }
    }
  }
}

}  // namespace

TreeWriter::TreeWriter(SnapshotSource& source, MetadataCommitter& committer, DeviceIoLock& lock,
                       std::uint64_t next_unique_id)
    : source_(source),
      committer_(committer),
      lock_(lock),
      recorded_(source.acquire()),
      next_unique_id_(first_unique_id(next_unique_id, *recorded_.version())) {}

EditGuard TreeWriter::hold_edits() { return EditGuard{edits_}; }

void TreeWriter::add_abandoned(const EditGuard& edits, const MetadataTree& next,
                               std::span<const Ino> changed, std::span<const EntryEdit> entries) {
  mark_edited(edits, next, changed, entries);
  const std::vector<BlockRange> abandoned = abandoned_blocks(
      source_.acquire(), next, changed, recorded_, recording_, committer_.physical_reference());
  unused_.insert(unused_.end(), abandoned.begin(), abandoned.end());
}

// 編集で捨てる dirty データのレコードにも、伸ばしたサイズのように、残る変更があるためである。
void TreeWriter::date_back([[maybe_unused]] const EditGuard& edits, Ino ino,
                           std::chrono::steady_clock::time_point since) {
  EditedNode& edited = edited_.at(ino);
  edited.since = std::min(edited.since, since);
  if (edited.taken.has_value()) {
    edited.taken = std::min(*edited.taken, since);
  }
}

void TreeWriter::add_unused([[maybe_unused]] const EditGuard& edits,
                            std::span<const BlockRange> unused) {
  unused_.insert(unused_.end(), unused.begin(), unused.end());
}

void TreeWriter::add_allocated([[maybe_unused]] const EditGuard& edits,
                               std::span<const DataRun> runs) {
  for (const DataRun& run : runs) {
    allocated_.push_back(BlockRange{.first_block = run.first_block,
                                    .block_count = run.ecc_blocks * kLogicalBlocksPerEccBlock});
  }
}

void TreeWriter::add_change([[maybe_unused]] const EditGuard& edits, NamespaceChange change) {
  change.sequence = next_sequence_++;
  change.made = std::chrono::steady_clock::now();
  count_names(change);
  changes_.push_back(std::move(change));
}

// 続けて置くものは、前の ECC ブロックの残りに入らなければ、残りを捨てて新しい ECC ブロックに置く。
// 捨てる量は、置くもの 1 つの大きさを超えない。
std::uint64_t placed_ecc_blocks(const UnrecordedLoad& load, std::uint64_t singles) noexcept {
  const std::uint64_t blocks = singles + load.piece_blocks;
  if (blocks <= kLogicalBlocksPerEccBlock) {
    return ecc_blocks_of(blocks);
  }
  return std::min(ecc_blocks_of(singles) + load.piece_ecc_blocks,
                  ecc_blocks_of((blocks * 2) + kLogicalBlocksPerEccBlock - 1));
}

std::uint64_t name_bytes_of(std::string_view name) noexcept {
  std::uint64_t characters = 0;
  std::uint64_t units = 0;
  bool is_eight_bit = true;
  for (const char letter : name) {
    const auto byte = static_cast<unsigned char>(letter);
    if (byte >= kContinuationFirst && byte < kLeadFirst) {
      continue;
    }
    ++characters;
    units += byte >= kFourByteLeadFirst ? 2 : 1;
    is_eight_bit = is_eight_bit && byte < kSixteenBitLeadFirst;
  }
  const std::uint64_t encoded =
      std::min<std::uint64_t>(1 + (is_eight_bit ? characters : units * 2), kMaxEncodedNameBytes);
  return (kIdentifierFixedBytes + encoded + kIdentifierAlignment - 1) / kIdentifierAlignment *
         kIdentifierAlignment;
}

void TreeWriter::count_names(const NamespaceChange& change) {
  for (const EntryEdit& edit : change.edits) {
    const std::pair<Ino, std::string> key{edit.directory, edit.name};
    const std::uint64_t bytes = name_bytes_of(edit.name);
    name_bytes_ -= names_.erase(key) * bytes;
    if (edit.entry.has_value()) {
      names_.insert(key);
      name_bytes_ += bytes;
    }
  }
}

std::vector<NamespaceChange> TreeWriter::pending_changes(
    [[maybe_unused]] const EditGuard& edits) const {
  return {changes_.begin(), changes_.end()};
}

Result<std::uint64_t> TreeWriter::take_unique_id([[maybe_unused]] const EditGuard& edits) {
  const std::uint64_t value = next_unique_id_;
  if (value >= kSubstituteBit - 2) {
    return Error{.code = ErrorCode::kNoSpace,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no unique id is left for a new file"};
  }
  next_unique_id_ = (value & kLowerMask) == kLowerMask
                        ? (value & ~kLowerMask) + (kLowerMask + 1) + kFirstUniqueId
                        : value + 1;
  return value;
}

bool TreeWriter::is_unrecorded([[maybe_unused]] const EditGuard& edits, Ino ino) const {
  return source_.acquire().node(ino) != recorded_.node(ino);
}

std::optional<std::uint64_t> TreeWriter::entry_ecc_block([[maybe_unused]] const EditGuard& edits,
                                                         Ino ino) const {
  const Snapshot current = source_.acquire();
  const Node* node = current.node(ino);
  if (node == nullptr) {
    return std::nullopt;
  }
  const LogicalBlockAddress location = location_of(placed_, ino, *node);
  if (location == LogicalBlockAddress{}) {
    return std::nullopt;
  }
  return committer_.ecc_block_of(location.logical_block_number);
}

NodeLoad TreeWriter::node_load(const EditGuard& edits, Ino ino) const {
  const Snapshot current = source_.acquire();
  const Node* node = current.node(ino);
  if (node == nullptr) {
    return NodeLoad{};
  }
  NodeLoad load;
  load.entry_block = entry_ecc_block(edits, ino);
  if (!load.entry_block.has_value() && node->attr().link_count > 0) {
    load.pieces.push_back(1);
  }
  const std::span<const std::byte> attributes = attribute_icb_of(node);
  if (!attributes.empty() &&
      !std::ranges::equal(attributes, attribute_icb_of(recorded_.node(ino)))) {
    load.pieces.push_back(1);
    load.pieces.push_back(static_cast<std::uint32_t>((attributes.size() + kLogicalBlockSize - 1) /
                                                     kLogicalBlockSize));
  }
  load.pieces.insert(load.pieces.end(), extension_blocks_of(*node), 1);
  if (node->attr().kind == FileKind::kDirectory) {
    load.list_blocks = static_cast<std::uint32_t>(
        list_blocks_of(*node, list_bytes_after(*node, {}), committer_.is_write_once()));
  }
  return load;
}

std::vector<Ino> TreeWriter::unrecorded_inos([[maybe_unused]] const EditGuard& edits) const {
  return changed_inos(*recorded_.version(), *source_.acquire().version());
}

std::shared_ptr<const Node> TreeWriter::partial_directory(
    Ino directory, std::span<const NamespaceChange* const> selected, const Snapshot& current,
    const std::unordered_map<Ino, std::shared_ptr<const Node>>& replaced) const {
  const std::shared_ptr<const MetadataTree> base = recorded_.version();
  std::shared_ptr<const Node> attrs = current.version()->shared_node(directory);
  if (attrs == nullptr) {
    attrs = base->shared_node(directory);
  }
  if (attrs == nullptr) {
    return nullptr;
  }
  std::vector<DirEntry> children;
  const Node* before = base->node(directory);
  if (before != nullptr) {
    children.assign(before->children().begin(), before->children().end());
  }
  for (const NamespaceChange* change : selected) {
    for (const EntryEdit& edit : change->edits) {
      if (edit.directory == directory) {
        apply_edit(children, edit);
      }
    }
  }
  std::erase_if(children, [&base, &replaced](const DirEntry& entry) {
    return !keeps_child(entry.ino, *base, replaced);
  });
  const bool is_complete = std::ranges::none_of(changes_, [&](const NamespaceChange& change) {
    return touches(change, directory) && std::ranges::find(selected, &change) == selected.end();
  });
  if (is_complete && attrs == current.version()->shared_node(directory)) {
    return attrs;
  }
  return with_children(*attrs, std::move(children));
}

std::set<Ino> TreeWriter::partial_directories(
    std::span<const NamespaceChange* const> chosen,
    const std::unordered_map<Ino, std::shared_ptr<const Node>>& replaced) const {
  std::set<Ino> directories;
  for (const NamespaceChange* change : chosen) {
    for (const EntryEdit& edit : change->edits) {
      directories.insert(edit.directory);
    }
  }
  for (const NamespaceChange& change : changes_) {
    for (const EntryEdit& edit : change.edits) {
      if (replaced.contains(edit.directory)) {
        directories.insert(edit.directory);
      }
    }
  }
  return directories;
}

std::shared_ptr<const MetadataTree> TreeWriter::partial_version(
    const Snapshot& current, std::span<const Ino> selected,
    std::span<const NamespaceChange* const> chosen, std::span<const Ino> removed) const {
  const std::shared_ptr<const MetadataTree> version = current.version();
  std::unordered_map<Ino, std::shared_ptr<const Node>> replaced;
  for (const Ino ino : selected) {
    std::shared_ptr<const Node> node = version->shared_node(ino);
    if (node != nullptr) {
      replaced.insert_or_assign(ino, std::move(node));
    }
  }
  for (const Ino directory : partial_directories(chosen, replaced)) {
    std::shared_ptr<const Node> node = partial_directory(directory, chosen, current, replaced);
    if (node != nullptr) {
      replaced.insert_or_assign(directory, std::move(node));
    }
  }
  std::vector<std::shared_ptr<const Node>> nodes;
  for (const auto& [ino, node] : replaced) {
    if (std::ranges::find(removed, ino) == removed.end()) {
      nodes.push_back(node);
    }
  }
  return std::make_shared<const MetadataTree>(recorded_.version()->with_nodes(nodes, removed));
}

Recording TreeWriter::begin_record(const EditGuard& edits, std::span<const Ino> selected,
                                   std::span<const std::uint64_t> changes) {
  const Snapshot current = source_.acquire();
  std::vector<const NamespaceChange*> chosen;
  std::vector<Ino> removed;
  std::vector<Ino> first;
  std::vector<std::uint64_t> sequences;
  for (const NamespaceChange& change : changes_) {
    if (std::ranges::find(changes, change.sequence) == changes.end()) {
      continue;
    }
    chosen.push_back(&change);
    sequences.push_back(change.sequence);
    removed.insert(removed.end(), change.removed.begin(), change.removed.end());
    if (change.first.has_value()) {
      first.push_back(*change.first);
    }
  }
  const std::vector<Ino> unrecorded = unrecorded_inos(edits);
  const bool selects_all = std::ranges::all_of(unrecorded, [selected](Ino ino) {
    return std::ranges::find(selected, ino) != selected.end();
  });
  if (selects_all && chosen.size() == changes_.size()) {
    recording_ = current;
  } else {
    recording_ = Snapshot{partial_version(current, selected, chosen, removed)};
  }
  // 記録の間にもう一度編集されたノードは、もう一度書き直すので、記録しているものとは別に数える。
  UnrecordedLoad taken;
  for (const Ino ino : changed_inos(*recorded_.version(), *recording_.version())) {
    const auto edited = edited_.find(ino);
    if (edited == edited_.end()) {
      continue;
    }
    add_load(taken, edited->second);
    if (recording_.node(ino) == current.node(ino)) {
      remove_load(edited_load_, edited->second);
      edited->second.attribute_ecc_blocks = 0;
      edited->second.single_blocks = 0;
      edited->second.piece_blocks = 0;
      edited->second.piece_ecc_blocks = 0;
      edited->second.taken = std::chrono::steady_clock::now();
    }
  }
  recording_ecc_blocks_ += placed_ecc_blocks(taken, taken.single_blocks);
  return Recording{.base = recorded_,
                   .target = recording_,
                   .unused = std::exchange(unused_, {}),
                   .allocated = std::exchange(allocated_, {}),
                   .changes = std::move(sequences),
                   .first = std::move(first),
                   .next_unique_id = next_unique_id_};
}

Result<RecordOutcome> TreeWriter::record(const Recording& recording, ReadOrder::Turn& turn) {
  const MetadataTree& target = *recording.target.version();
  CommitRequest request;
  request.next_unique_id = recording.next_unique_id;
  request.unused_data = recording.unused;
  request.allocated_data = recording.allocated;
  request.fills_gaps = recording.fills_gaps;
  request.max_gap_writes = recording.max_gap_writes;
  request.fresh_blocks = recording.fresh_blocks;
  request.spare_ecc_blocks = recording.spare_ecc_blocks;
  Walk walk{.tree = target,
            .base = recording.base,
            .placed = placed_,
            .first = recording.first,
            .physical = committer_.physical_reference(),
            .created = {},
            .created_inos = {}};
  collect_directories(walk, *target.root(), *target.root(), request);
  const std::vector<Ino> changed = changed_inos(*recording.base.version(), target);
  collect_files(walk, changed, request);
  collect_removed(walk, changed, request);
  collect_orphaned(walk, changed, request);
  count_nodes(target, request);
  // 記録は読み出しと同じ順番に並ぶ (F-20)。Turn を待つ間はほかのロックを持たない。
  turn.wait();
  DeviceSession session = lock_.begin_session("commit-metadata");
  Result<std::vector<LogicalBlockAddress>> committed = committer_.commit(session, request);
  const std::vector<LogicalBlockAddress>* locations = committed.value_or_null();
  if (locations == nullptr) {
    return *committed.error_if_failed();
  }
  RecordOutcome outcome;
  outcome.released = released_by(request);
  for (std::size_t index = 0; index < locations->size(); ++index) {
    outcome.placed.emplace_back(walk.created_inos[index], (*locations)[index]);
  }
  return outcome;
}

void TreeWriter::end_record([[maybe_unused]] const EditGuard& edits, const Recording& recording,
                            const RecordOutcome* outcome) {
  recording_ = Snapshot{};
  if (outcome != nullptr) {
    for (const Ino ino : changed_inos(*recorded_.version(), *recording.target.version())) {
      if (recording.target.node(ino) == nullptr) {
        placed_.erase(ino);
      }
    }
    // 作って記録の前に消したノードは、どちらのバージョンにも無い。
    const Snapshot current = source_.acquire();
    std::erase_if(edited_, [&current, &recording](const auto& edited) {
      return current.node(edited.first) == recording.target.node(edited.first);
    });
    // 記録の間に編集されたノードに残るのは、記録を始めた後の編集だけである。
    for (auto& [ino, edited] : edited_) {
      edited.since = edited.taken.value_or(edited.since);
    }
    recorded_ = recording.target;
    std::erase_if(changes_, [&recording](const NamespaceChange& change) {
      return std::ranges::find(recording.changes, change.sequence) != recording.changes.end();
    });
    names_.clear();
    name_bytes_ = 0;
    for (const NamespaceChange& change : changes_) {
      count_names(change);
    }
    for (const auto& [ino, location] : outcome->placed) {
      placed_.insert_or_assign(ino, location);
    }
    count_edited();
    return;
  }
  count_edited();
  unused_.insert(unused_.end(), recording.unused.begin(), recording.unused.end());
  allocated_.insert(allocated_.end(), recording.allocated.begin(), recording.allocated.end());
  const Snapshot current = source_.acquire();
  const std::vector<BlockRange> abandoned =
      abandoned_blocks(recording.target, *current.version(),
                       changed_inos(*recording.target.version(), *current.version()), recorded_,
                       recording_, committer_.physical_reference());
  unused_.insert(unused_.end(), abandoned.begin(), abandoned.end());
}

void TreeWriter::add_load(UnrecordedLoad& load, const EditedNode& edited) {
  load.attribute_ecc_blocks += edited.attribute_ecc_blocks;
  load.single_blocks += edited.single_blocks;
  load.piece_blocks += edited.piece_blocks;
  load.piece_ecc_blocks += edited.piece_ecc_blocks;
}

void TreeWriter::remove_load(UnrecordedLoad& load, const EditedNode& edited) {
  load.attribute_ecc_blocks -= edited.attribute_ecc_blocks;
  load.single_blocks -= edited.single_blocks;
  load.piece_blocks -= edited.piece_blocks;
  load.piece_ecc_blocks -= edited.piece_ecc_blocks;
}

std::uint64_t TreeWriter::list_bytes_after(const Node& next,
                                           std::span<const EntryEdit> entries) const {
  const Ino ino = next.attr().ino;
  const auto known = edited_.find(ino);
  const std::optional<std::uint64_t> counted =
      known == edited_.end() ? std::nullopt : known->second.list_bytes;
  const Snapshot current = source_.acquire();
  const Node* before = current.node(ino);
  if (before == nullptr || !counted.has_value()) {
    std::uint64_t bytes = kParentIdentifierBytes;
    for (const DirEntry& entry : next.children()) {
      bytes += name_bytes_of(entry.name);
    }
    return bytes;
  }
  std::uint64_t bytes = *counted;
  for (const EntryEdit& entry : entries) {
    if (entry.directory == ino) {
      bytes += has_child(next, entry.name) ? name_bytes_of(entry.name) : 0;
      bytes -= has_child(*before, entry.name) ? name_bytes_of(entry.name) : 0;
    }
  }
  return bytes;
}

// ノードを公開した後に、記録するときに要るもの。next は変えた後のノード（除いたなら nullptr）
TreeWriter::EditedNode TreeWriter::edited_after(Ino ino, const Node* next,
                                                std::span<const EntryEdit> entries) const {
  const auto known = edited_.find(ino);
  EditedNode edited{
      .since = known == edited_.end() ? std::chrono::steady_clock::now() : known->second.since,
      .taken = known == edited_.end() ? std::nullopt : known->second.taken,
      .entry_block = entry_block_of(source_.acquire().node(ino), ino),
      .list_bytes = std::nullopt};
  if (next == nullptr) {
    return edited;
  }
  if (next->attr().link_count > 0 && !has_entry(placed_, ino, *next)) {
    ++edited.single_blocks;
  }
  const std::span<const std::byte> attributes = attribute_icb_of(next);
  if (!attributes.empty() &&
      !std::ranges::equal(attributes, attribute_icb_of(recorded_.node(ino)))) {
    edited.attribute_ecc_blocks = (attributes.size() + kEccBlockSize - 1) / kEccBlockSize;
    ++edited.single_blocks;
    const std::uint64_t blocks = (attributes.size() + kLogicalBlockSize - 1) / kLogicalBlockSize;
    edited.piece_blocks += blocks;
    // 内容が ECC ブロックの終わりまで埋めると、次の File Entry が新しい ECC ブロックから始まる。
    edited.piece_ecc_blocks += (blocks / kLogicalBlocksPerEccBlock) + 1;
  }
  if (next->attr().kind == FileKind::kDirectory) {
    edited.list_bytes = list_bytes_after(*next, entries);
    const std::uint64_t blocks =
        list_blocks_of(*next, *edited.list_bytes, committer_.is_write_once());
    edited.piece_blocks += blocks;
    edited.piece_ecc_blocks += ecc_blocks_of(blocks);
  }
  return edited;
}

void TreeWriter::settle_recorded([[maybe_unused]] const EditGuard& edits) {
  recording_ecc_blocks_ = 0;
}

void TreeWriter::mark_edited([[maybe_unused]] const EditGuard& edits, const MetadataTree& next,
                             std::span<const Ino> changed, std::span<const EntryEdit> entries) {
  for (const Ino ino : changed) {
    const EditedNode edited = edited_after(ino, next.node(ino), entries);
    if (edited.entry_block.has_value()) {
      edited_blocks_.insert(*edited.entry_block);
    }
    const auto [position, is_new] = edited_.try_emplace(ino, edited);
    if (!is_new) {
      remove_load(edited_load_, position->second);
      position->second = edited;
    }
    add_load(edited_load_, edited);
  }
}

// File Entry がある、Metadata Partition の ECC ブロックの番号。物理 LBA で引く表は、記録の間に
// 書き出しのスレッドが差し替えるので、編集のスレッドからは使えない。
std::optional<std::uint64_t> TreeWriter::entry_block_of(const Node* node, Ino ino) const {
  if (node == nullptr || !has_entry(placed_, ino, *node)) {
    return std::nullopt;
  }
  return location_of(placed_, ino, *node).logical_block_number / kLogicalBlocksPerEccBlock;
}

// 記録の後に求め直す。File Entry のできたノードなどを数えないためである。
void TreeWriter::count_edited() {
  edited_blocks_.clear();
  edited_load_ = UnrecordedLoad{};
  const Snapshot current = source_.acquire();
  for (auto& [ino, edited] : edited_) {
    edited = edited_after(ino, current.node(ino), {});
    edited.taken.reset();
    if (edited.entry_block.has_value()) {
      edited_blocks_.insert(*edited.entry_block);
    }
    add_load(edited_load_, edited);
  }
}

UnrecordedLoad TreeWriter::unrecorded_load([[maybe_unused]] const EditGuard& edits) const {
  UnrecordedLoad load = edited_load_;
  load.recording_ecc_blocks = recording_ecc_blocks_;
  load.nodes = edited_.size();
  load.entry_ecc_blocks = edited_blocks_.size();
  load.name_bytes = name_bytes_;
  return load;
}

UnrecordedLoad TreeWriter::load_after(const EditGuard& edits,
                                      std::span<const std::shared_ptr<const Node>> nodes,
                                      std::span<const Ino> removed,
                                      std::span<const EntryEdit> entries) const {
  UnrecordedLoad load = unrecorded_load(edits);
  std::map<Ino, const Node*> changed;
  for (const std::shared_ptr<const Node>& node : nodes) {
    changed.insert_or_assign(node->attr().ino, node.get());
  }
  for (const Ino ino : removed) {
    changed.insert_or_assign(ino, nullptr);
  }
  std::set<std::uint64_t> added_blocks;
  for (const auto& [ino, next] : changed) {
    const auto known = edited_.find(ino);
    if (known == edited_.end()) {
      ++load.nodes;
    } else {
      remove_load(load, known->second);
    }
    const EditedNode edited = edited_after(ino, next, entries);
    if (edited.entry_block.has_value() && !edited_blocks_.contains(*edited.entry_block)) {
      added_blocks.insert(*edited.entry_block);
    }
    add_load(load, edited);
  }
  load.entry_ecc_blocks += added_blocks.size();
  return load;
}

bool TreeWriter::has_embedded_record([[maybe_unused]] const EditGuard& edits, Ino ino) const {
  const Node* node = recorded_.node(ino);
  if (node == nullptr) {
    return false;
  }
  const auto* embedded = std::get_if<EmbeddedData>(&node->content());
  return embedded != nullptr && !embedded->empty();
}

std::map<Ino, std::chrono::steady_clock::time_point> TreeWriter::edit_times(
    [[maybe_unused]] const EditGuard& edits) const {
  std::map<Ino, std::chrono::steady_clock::time_point> times;
  for (const auto& [ino, edited] : edited_) {
    times.emplace(ino, edited.since);
  }
  return times;
}

void TreeWriter::reserve_unique_id([[maybe_unused]] const EditGuard& edits,
                                   std::uint64_t unique_id) {
  if (unique_id < next_unique_id_) {
    return;
  }
  next_unique_id_ = unique_id + 1;
  if ((next_unique_id_ & kLowerMask) < kFirstUniqueId) {
    next_unique_id_ += kFirstUniqueId - (next_unique_id_ & kLowerMask);
  }
}

IntegrityValues TreeWriter::integrity_values([[maybe_unused]] const EditGuard& edits) const {
  CommitRequest request;
  request.next_unique_id = next_unique_id_;
  count_nodes(*recorded_.version(), request);
  return committer_.closing_values(request);
}

Result<void> TreeWriter::record_journal_key(const JournalKey& key, ReadOrder::Turn& turn) {
  IntegrityValues closing;
  {
    const EditGuard edits = hold_edits();
    closing = integrity_values(edits);
  }
  // 記録は読み出しと同じ順番に並ぶ (F-20)。Turn を待つ間はほかのロックを持たない。
  turn.wait();
  DeviceSession session = lock_.begin_session("record-journal-key");
  return committer_.record_journal_key(session, key, closing);
}

}  // namespace rurifs
