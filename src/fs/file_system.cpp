#include "rurifs/fs/file_system.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/fs/extent_edit.hpp"

namespace rurifs {
namespace {

FileTime now_file_time() {
  return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
}

std::uint64_t readable_length(const Node& node, const EmbeddedData* embedded) noexcept {
  if (embedded == nullptr) {
    return node.attr().size;
  }
  return std::min<std::uint64_t>(node.attr().size, embedded->size());
}

const Node* newest_node(const Snapshot& snapshot, Ino ino, const Node* node) {
  const Node* newest = snapshot.node(ino);
  return newest == nullptr ? node : newest;
}

struct Region {
  bool is_data = false;
  std::uint64_t end = std::numeric_limits<std::uint64_t>::max();
};

Region disk_region(const Node& node, std::uint64_t position) {
  const std::uint64_t size = node.attr().size;
  if (position >= size) {
    return Region{};
  }
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
  if (extents == nullptr) {
    return Region{.is_data = true, .end = size};
  }
  const auto extent = std::ranges::partition_point(*extents, [position](const FileExtent& each) {
    return each.file_offset + each.length <= position;
  });
  if (extent != extents->end()) {
    return Region{.is_data = !is_hole(extent->kind), .end = extent->file_offset + extent->length};
  }
  if (position < node.covered_length()) {
    return Region{.is_data = false, .end = node.covered_length()};
  }
  return Region{.is_data = true, .end = size};
}

bool has_child(const Node& node, Ino ino) {
  return std::ranges::any_of(node.children(),
                             [ino](const DirEntry& entry) { return entry.ino == ino; });
}

const Node* parent_of(const Snapshot& snap, const Node& directory) {
  const Ino ino = directory.attr().ino;
  if (ino == kRootIno) {
    return &directory;
  }
  const std::shared_ptr<const MetadataTree> version = snap.version();
  for (const std::shared_ptr<const MetadataTree::NodeMap>& bucket : version->buckets()) {
    for (const std::shared_ptr<const Node>& node : std::views::values(*bucket)) {
      if (has_child(*node, ino)) {
        return node.get();
      }
    }
  }
  return nullptr;
}

}  // namespace

FileSystem::FileSystem(const SnapshotSource& tree, BlockCache& cache, ReadOrder& order,
                       PartitionMapper& mapper, DirtyLayer& dirty, AttrPolicy policy,
                       std::uint64_t drive_free_blocks, std::uint32_t max_extents) noexcept
    : tree_(tree),
      cache_(cache),
      order_(order),
      mapper_(mapper),
      policy_(policy),
      drive_free_blocks_(drive_free_blocks),
      max_extents_(max_extents),
      dirty_(dirty) {}

Snapshot FileSystem::acquire_snapshot() const { return tree_.acquire(); }

InodeAttr FileSystem::apply_policy(const InodeAttr& attr) const noexcept {
  return policy_.apply(attr);
}

Result<std::vector<FileSystem::Segment>> FileSystem::split(const Node& node, std::uint64_t offset,
                                                           std::uint64_t size,
                                                           const DirtyLayer::View& view) const {
  std::vector<Segment> segments;

  const std::uint64_t limit =
      std::max(readable_length(node, std::get_if<EmbeddedData>(&node.content())), view.end);

  // 論理的なサイズでクリップする (F-26: 末尾を越える読み出しは 0 バイト)。
  // `offset + size` を先に計算すると、大きな size で桁があふれる。
  if (offset >= limit) {
    return segments;
  }
  const std::uint64_t end = offset + std::min<std::uint64_t>(size, limit - offset);

  std::uint64_t cursor = offset;
  bool is_complete = true;
  for (const DirtyLayer::Piece& piece : view.pieces) {
    if (piece.offset > cursor) {
      const Result<bool> done = split_disk(node, cursor, piece.offset, segments);
      const bool* reached = done.value_or_null();
      if (reached == nullptr) {
        return *done.error_if_failed();
      }
      is_complete = *reached;
    }
    if (!is_complete) {
      break;
    }
    segments.push_back(Segment{.file_offset = piece.offset,
                               .length = piece.bytes.size(),
                               .source = SegmentSource::kDirty,
                               .location = {},
                               .block_offset = 0,
                               .bytes = piece.bytes});
    cursor = piece.offset + piece.bytes.size();
  }
  if (is_complete && cursor < end) {
    const Result<bool> done = split_disk(node, cursor, end, segments);
    const bool* reached = done.value_or_null();
    if (reached == nullptr) {
      return *done.error_if_failed();
    }
    is_complete = *reached;
  }
  // Allocation Descriptor を解決できなかった範囲から始まる要求は失敗とする (F-02)。
  if (!is_complete && segments.empty()) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "read beyond the range covered by allocation descriptors"};
  }
  return segments;
}

Result<bool> FileSystem::split_disk(const Node& node, std::uint64_t begin, std::uint64_t end,
                                    std::vector<Segment>& segments) const {
  const auto* embedded = std::get_if<EmbeddedData>(&node.content());
  const std::uint64_t node_limit = readable_length(node, embedded);
  const std::uint64_t disk_end = std::min(end, node_limit);

  if (begin < disk_end) {
    // Allocation Descriptor を解決できた範囲より先は区間にしない (F-02)。
    const std::uint64_t covered_end = std::min(disk_end, node.covered_length());
    if (begin >= covered_end) {
      return false;
    }
    if (embedded != nullptr) {
      const std::span<const std::byte> whole{*embedded};
      segments.push_back(Segment{.file_offset = begin,
                                 .length = covered_end - begin,
                                 .source = SegmentSource::kEmbedded,
                                 .location = {},
                                 .block_offset = 0,
                                 .bytes = whole.subspan(begin, covered_end - begin)});
    }
    // シンボリックリンクは read(2) の対象ではない。エクステントの列が無ければ区間を積まない。
    const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
    if (extents != nullptr) {
      const Result<void> done = split_extents(*extents, begin, covered_end, segments);
      const Error* failure = done.error_if_failed();
      if (failure != nullptr) {
        return *failure;
      }
    }
    if (covered_end < disk_end) {
      return false;
    }
  }

  // ノードの末尾と dirty 範囲の末尾の間（末尾を越えて書いたときの穴）はゼロで読める。
  const std::uint64_t zero_begin = std::max(begin, node_limit);
  if (zero_begin < end) {
    segments.push_back(Segment{.file_offset = zero_begin,
                               .length = end - zero_begin,
                               .source = SegmentSource::kZeroFill,
                               .location = {},
                               .block_offset = 0,
                               .bytes = {}});
  }
  return true;
}

Result<void> FileSystem::split_extents(std::span<const FileExtent> extents, std::uint64_t begin,
                                       std::uint64_t end, std::vector<Segment>& segments) {
  std::uint64_t expected = begin;
  for (const FileExtent& extent : extents) {
    const std::uint64_t from = std::max(begin, extent.file_offset);
    const std::uint64_t stop = std::min(end, extent.file_offset + extent.length);
    if (from >= stop) {
      continue;
    }
    // 区間の連続性を確かめる。隙間が生じるのはエクステント列が壊れている場合であり、
    // ディスク由来のデータの検査であるため事前条件ではない。
    if (from != expected) {
      return Error{.code = ErrorCode::kCorruptExtentList,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "extent list has a gap inside the requested range"};
    }
    expected = stop;

    // ゼロ埋めの判定は ExtentKind だけで決まる。記録状態は参照しない (F-02)。
    const bool recorded = (extent.kind == ExtentKind::kRecorded);
    const std::uint64_t delta = from - extent.file_offset;
    LogicalBlockAddress location = extent.location;
    location.logical_block_number += static_cast<std::uint32_t>(delta / kLogicalBlockSize);
    segments.push_back(
        Segment{.file_offset = from,
                .length = stop - from,
                .source = recorded ? SegmentSource::kPhysical : SegmentSource::kZeroFill,
                .location = location,
                .block_offset = static_cast<std::uint32_t>(delta % kLogicalBlockSize),
                .bytes = {}});
  }
  return {};
}

Result<Lba> FileSystem::resolve_lba(const Segment& segment, std::uint64_t advance) const {
  const std::uint64_t byte_index = segment.block_offset + advance;
  LogicalBlockAddress location = segment.location;
  location.logical_block_number += static_cast<std::uint32_t>(byte_index / kLogicalBlockSize);
  return mapper_.to_physical(location);
}

Result<void> FileSystem::fill_physical(const Segment& segment, std::span<std::byte> target,
                                       std::size_t& filled, ReadOrder::Turn& turn) {
  std::size_t done = 0;
  while (done < target.size()) {
    const Result<Lba> resolved = resolve_lba(segment, done);
    const Lba* lba = resolved.value_or_null();
    if (lba == nullptr) {
      return *resolved.error_if_failed();
    }

    // ECC ブロック内の位置を出す。区間が ECC ブロックをまたぐ場合はここで分かれる。
    const std::size_t in_block = (segment.block_offset + done) % kLogicalBlockSize;
    const std::size_t in_ecc = ((*lba % kLogicalBlocksPerEccBlock) * kLogicalBlockSize) + in_block;
    const std::size_t take = std::min(target.size() - done, kEccBlockSize - in_ecc);

    Result<BlockCache::BlockReadResult> read =
        cache_.read_block(*lba / kLogicalBlocksPerEccBlock, &turn);
    const BlockCache::BlockReadResult* block = read.value_or_null();
    if (block == nullptr) {
      return *read.error_if_failed();
    }
    if (block->unrecorded) {
      // 種別 0 の Allocation Descriptor が指す範囲が未記録であれば、それは構造的な破損である。
      return Error{.code = ErrorCode::kCorruptExtentList,
                   .sense = std::nullopt,
                   .lba = *lba,
                   .detail = "recorded extent points at an unrecorded area"};
    }

    std::ranges::copy(block->ref.data().subspan(in_ecc, take),
                      target.begin() + static_cast<std::ptrdiff_t>(done));
    done += take;
    filled += take;
  }
  return {};
}

Result<void> FileSystem::fill_segment(const Segment& segment, std::span<std::byte> target,
                                      std::size_t& filled, ReadOrder::Turn& turn) {
  if (segment.source == SegmentSource::kZeroFill) {
    std::ranges::fill(target, std::byte{0});
    filled += target.size();
    return {};
  }
  if (segment.source == SegmentSource::kEmbedded || segment.source == SegmentSource::kDirty) {
    std::ranges::copy(segment.bytes, target.begin());
    filled += target.size();
    return {};
  }
  return fill_physical(segment, target, filled, turn);
}

ReadOrder::Turn FileSystem::begin_read() { return order_.begin(); }

Result<std::size_t> FileSystem::read_file(Ino ino, std::uint64_t offset, std::span<std::byte> out) {
  ReadOrder::Turn turn = order_.begin();
  return read_file(ino, offset, out, turn);
}

Result<std::size_t> FileSystem::read_file(Ino ino, std::uint64_t offset, std::span<std::byte> out,
                                          ReadOrder::Turn& turn) {
  // dirty 層は、ここで写し取ってからデータロックを放す。ディスクの区間を読む（Turn を待つ）ときは
  // ロックを持たない (F-20)。スナップショットは同じロックの中で、Turn を取った後に取る。
  const DirtyLayer::View view = dirty_.collect(ino, offset, out.size(), tree_);
  const Node* node = view.snapshot.node(ino);
  if (node == nullptr) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such inode"};
  }
  if (node->attr().kind == FileKind::kDirectory) {
    return Error{.code = ErrorCode::kIsDirectory,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "read on a directory"};
  }

  const Result<std::vector<Segment>> plan = split(*node, offset, out.size(), view);
  const std::vector<Segment>* segments = plan.value_or_null();
  if (segments == nullptr) {
    return *plan.error_if_failed();
  }

  std::size_t filled = 0;
  for (const Segment& segment : *segments) {
    const std::span<std::byte> target = out.subspan(segment.file_offset - offset, segment.length);
    const Result<void> done = fill_segment(segment, target, filled, turn);
    const Error* failure = done.error_if_failed();
    if (failure == nullptr) {
      continue;
    }
    // 途中で失敗したときは、そこまでに埋めた長さを返す。0 バイトなら失敗を返す。
    if (filled == 0) {
      return *failure;
    }
    return filled;
  }
  return filled;
}

void FileSystem::read_ahead(Ino ino, ReadAheadRange range, ReadOrder::Turn& turn) {
  if (range.length == 0) {
    return;
  }
  const DirtyLayer::View view = dirty_.collect(ino, range.offset, range.length, tree_);
  const Node* node = view.snapshot.node(ino);
  if (node == nullptr) {
    return;
  }
  const Result<std::vector<Segment>> plan = split(*node, range.offset, range.length, view);
  const std::vector<Segment>* segments = plan.value_or_null();
  if (segments == nullptr || segments->empty()) {
    return;
  }
  const Segment& first = segments->front();
  if (first.source != SegmentSource::kPhysical) {
    return;
  }
  prefetch_segment(first, turn);
}

void FileSystem::prefetch_segment(const Segment& segment, ReadOrder::Turn& turn) {
  const Result<Lba> first = resolve_lba(segment, 0);
  const Lba* first_lba = first.value_or_null();
  if (first_lba == nullptr) {
    return;
  }
  const Lba last_lba =
      *first_lba + ((segment.block_offset + segment.length - 1) / kLogicalBlockSize);
  bool fetched_any = false;
  for (EccBlockNo block = *first_lba / kLogicalBlocksPerEccBlock;
       block <= last_lba / kLogicalBlocksPerEccBlock; ++block) {
    const BlockCache::PrefetchOutcome outcome = cache_.prefetch_block(block, turn);
    if (outcome == BlockCache::PrefetchOutcome::kStopped) {
      return;
    }
    if (outcome == BlockCache::PrefetchOutcome::kCached && fetched_any) {
      return;
    }
    fetched_any = fetched_any || outcome == BlockCache::PrefetchOutcome::kFetched;
  }
}

Result<InodeAttr> FileSystem::getattr(const Snapshot& snap, Ino ino) const {
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such inode"};
  }
  InodeAttr attr = node->attr();
  const DirtyLayer::Ranges dirty = dirty_.ranges_of(ino, tree_);
  const Node* newest = newest_node(dirty.snapshot, ino, node);
  constexpr std::uint64_t kSectorBytes = 512;
  const auto* target = std::get_if<SymlinkTarget>(&newest->content());
  attr.size =
      target == nullptr ? std::max(newest->attr().size, dirty.end) : std::uint64_t{target->size()};
  attr.blocks = newest->attr().blocks +
                ((unplaced_in(*newest, dirty.ranges) + kSectorBytes - 1) / kSectorBytes);
  apply_modified(ino, attr);
  return apply_policy(attr);
}

void FileSystem::apply_modified(Ino ino, InodeAttr& attr) const {
  const std::optional<FileTime> modified = dirty_.modified_of(ino);
  if (!modified.has_value()) {
    return;
  }
  attr.times.access = *modified;
  attr.times.modify = *modified;
  attr.times.attribute = *modified;
  attr.times.access_invalid = false;
  attr.times.modify_invalid = false;
  attr.times.attribute_invalid = false;
}

Result<InodeAttr> FileSystem::lookup(const Snapshot& snap, Ino parent,
                                     std::string_view name) const {
  const Node* node = snap.node(parent);
  if (node == nullptr) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such inode"};
  }
  if (name == ".") {
    return getattr(snap, parent);
  }
  if (node->attr().kind != FileKind::kDirectory) {
    return Error{.code = ErrorCode::kNotDirectory,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "lookup on a non-directory"};
  }
  if (name == "..") {
    const Node* above = parent_of(snap, *node);
    if (above == nullptr) {
      return Error{.code = ErrorCode::kNotFound,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "no parent directory"};
    }
    return getattr(snap, above->attr().ino);
  }

  // `Node::children()` は名前昇順に整列済みである。
  const std::span<const DirEntry> children = node->children();
  const auto found = std::ranges::lower_bound(children, name, {}, &DirEntry::name);
  if (found == children.end()) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such directory entry"};
  }
  if (found->name != name) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such directory entry"};
  }
  return getattr(snap, found->ino);
}

Result<DirSpan> FileSystem::readdir(const Snapshot& snap, Ino ino, std::uint64_t cookie) const {
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such inode"};
  }
  if (node->attr().kind != FileKind::kDirectory) {
    return Error{.code = ErrorCode::kNotDirectory,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "readdir on a non-directory"};
  }

  const std::span<const DirEntry> children = node->children();
  // seekdir(2) は任意の値を渡せる。範囲外を異常として扱わない。
  if (cookie >= children.size()) {
    return DirSpan{.entries = {}, .first_cookie = cookie};
  }
  return DirSpan{.entries = children.subspan(cookie), .first_cookie = cookie};
}

Result<std::string_view> FileSystem::readlink(const Snapshot& snap, Ino ino) const {
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such inode"};
  }
  if (node->attr().kind != FileKind::kSymlink) {
    return Error{.code = ErrorCode::kUnsupportedFileType,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "readlink on a non-symlink"};
  }
  const auto* target = std::get_if<SymlinkTarget>(&node->content());
  if (target == nullptr) {
    return Error{.code = ErrorCode::kBrokenSymlink,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "path component list could not be decoded"};
  }
  return std::string_view{*target};
}

bool FileSystem::medium_changed() const noexcept { return cache_.medium_changed(); }

FsStat FileSystem::statfs() const noexcept {
  const Snapshot snap = tree_.acquire();
  FsStat stat;
  for (const PartitionEntry& entry : mapper_.entries()) {
    if (entry.kind == PartitionMapKind::kMetadata) {
      continue;
    }
    stat.total_blocks += entry.length_blocks;
    if (entry.free_blocks != kUnknownFreeSpace) {
      stat.free_blocks += entry.free_blocks;
    }
  }
  if (has_unknown_free_space(mapper_.entries())) {
    stat.free_blocks += drive_free_blocks_;
  }
  if (space_ != nullptr) {
    stat.free_blocks = space_->free_blocks();
  }
  stat.free_blocks = std::min(stat.free_blocks, stat.total_blocks);
  stat.total_files = snap.node_count();
  return stat;
}

void FileSystem::set_space(SpaceAccount* space) noexcept { space_ = space; }

// 判定してから載せるまで使える空きのロックを放さず、同時の書き込みが同じ空きを当てにしないようにする。
Result<DirtyLayer::WriteEffect> FileSystem::put_data(Ino ino, std::uint64_t offset,
                                                     std::span<const std::byte> data) {
  if (space_ == nullptr) {
    dirty_.mark_modified(ino, now_file_time());
    return dirty_.write(ino, offset, data);
  }
  const SpaceAccount::Change change = space_->begin_change();
  if (!space_->admits_write(change, ino, offset, data.size())) {
    return Error{.code = ErrorCode::kNoSpace,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no space for the written data"};
  }
  dirty_.mark_modified(ino, now_file_time());
  const DirtyLayer::WriteEffect effect = dirty_.write(ino, offset, data);
  space_->touch(change, ino);
  return effect;
}

Result<FileSystem::WriteOutcome> FileSystem::write_file(Ino ino, std::uint64_t offset,
                                                        std::span<const std::byte> data) {
  const Snapshot snap = tree_.acquire();
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such inode"};
  }
  if (node->attr().kind == FileKind::kDirectory) {
    return Error{.code = ErrorCode::kIsDirectory,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "write on a directory"};
  }
  if (node->attr().kind != FileKind::kRegular) {
    return Error{.code = ErrorCode::kInvalidOption,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "write on a file that is not a regular file"};
  }
  if (data.size() > std::numeric_limits<std::uint64_t>::max() - offset) {
    return Error{.code = ErrorCode::kInvalidOption,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "write beyond the largest file offset"};
  }
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  if (extents != nullptr && extents->size() >= max_extents_) {
    return Error{.code = ErrorCode::kNoSpace,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the file has reached the extent limit"};
  }
  const Result<DirtyLayer::WriteEffect> put = put_data(ino, offset, data);
  const DirtyLayer::WriteEffect* effect = put.value_or_null();
  if (effect == nullptr) {
    return *put.error_if_failed();
  }
  return WriteOutcome{.written = data.size(), .effect = *effect};
}

Result<std::uint64_t> FileSystem::lseek(const Snapshot& snap, Ino ino, std::uint64_t offset,
                                        SeekTarget target) const {
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    return Error{.code = ErrorCode::kNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no such inode"};
  }

  if (node->attr().kind == FileKind::kSymlink) {
    return Error{.code = ErrorCode::kNoDataAtOffset,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "seek on a symbolic link"};
  }
  const bool want_hole = (target == SeekTarget::kHole);

  std::uint64_t position = offset;
  while (true) {
    const DirtyLayer::Next dirty = dirty_.next_range(ino, position, tree_);
    const Node* newest = newest_node(dirty.snapshot, ino, node);
    const std::uint64_t size = std::max(newest->attr().size, dirty.end);
    if (position >= size) {
      if (want_hole && position > offset) {
        return std::max(offset, size);
      }
      return Error{.code = ErrorCode::kNoDataAtOffset,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "nothing to seek to at or after the given offset"};
    }
    Region region{.is_data = true, .end = dirty.stop};
    if (dirty.begin > position) {
      region = disk_region(*newest, position);
      region.end = std::min(region.end, dirty.begin);
    }
    if (region.is_data != want_hole) {
      return position;
    }
    position = region.end;
  }
}

}  // namespace rurifs
