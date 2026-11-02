#include "blurayfs/fs/file_system.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace blurayfs {
namespace {

std::uint64_t readable_length(const Node& node, const EmbeddedData* embedded) noexcept {
  if (embedded == nullptr) {
    return node.attr().size;
  }
  return std::min<std::uint64_t>(node.attr().size, embedded->size());
}

Result<std::uint64_t> seek_without_extents(const Node& node, std::uint64_t offset,
                                           std::uint64_t size, bool want_hole) {
  if (std::get_if<EmbeddedData>(&node.content()) == nullptr) {
    return Error{.code = ErrorCode::kNoDataAtOffset,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "seek on a symbolic link"};
  }
  if (want_hole) {
    return size;
  }
  return offset;
}

}  // namespace

FileSystem::FileSystem(const SnapshotSource& tree, BlockCache& cache, ReadOrder& order,
                       PartitionMapper& mapper, AttrPolicy policy,
                       std::uint64_t drive_free_blocks) noexcept
    : tree_(tree),
      cache_(cache),
      order_(order),
      mapper_(mapper),
      policy_(policy),
      drive_free_blocks_(drive_free_blocks) {}

Snapshot FileSystem::acquire_snapshot() const { return tree_.acquire(); }

InodeAttr FileSystem::apply_policy(const InodeAttr& attr) const noexcept {
  return policy_.apply(attr);
}

Result<std::vector<FileSystem::Segment>> FileSystem::split(const Node& node, std::uint64_t offset,
                                                           std::uint64_t size) const {
  std::vector<Segment> segments;

  const auto* embedded = std::get_if<EmbeddedData>(&node.content());
  const std::uint64_t limit = readable_length(node, embedded);

  // ファイル末尾でクリップする (F-26: 末尾を越える読み出しは 0 バイト)。
  // `offset + size` を先に計算すると、大きな size で桁があふれる。
  if (offset >= limit) {
    return segments;
  }
  const std::uint64_t end = offset + std::min<std::uint64_t>(size, limit - offset);
  if (offset >= end) {
    return segments;
  }

  // Allocation Descriptor を解決できなかった範囲への要求は失敗とする (F-02)。
  if (offset >= node.covered_length()) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "read beyond the range covered by allocation descriptors"};
  }

  if (embedded != nullptr) {
    const std::span<const std::byte> whole{*embedded};
    segments.push_back(Segment{.file_offset = offset,
                               .length = end - offset,
                               .source = SegmentSource::kEmbedded,
                               .location = {},
                               .block_offset = 0,
                               .embedded = whole.subspan(offset, end - offset)});
    return segments;
  }

  const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
  if (extents == nullptr) {
    // シンボリックリンクは read(2) の対象ではない。
    return segments;
  }

  std::uint64_t expected = offset;
  for (const FileExtent& extent : *extents) {
    const std::uint64_t begin = std::max(offset, extent.file_offset);
    const std::uint64_t stop = std::min(end, extent.file_offset + extent.length);
    if (begin >= stop) {
      continue;
    }
    // 区間の連続性を確かめる。隙間が生じるのはエクステント列が壊れている場合であり、
    // ディスク由来のデータの検査であるため事前条件ではない。
    if (begin != expected) {
      return Error{.code = ErrorCode::kCorruptExtentList,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "extent list has a gap inside the requested range"};
    }
    expected = stop;

    // ゼロ埋めの判定は ExtentKind だけで決まる。記録状態は参照しない (F-02)。
    const bool recorded = (extent.kind == ExtentKind::kRecorded);
    const std::uint64_t delta = begin - extent.file_offset;
    LogicalBlockAddress location = extent.location;
    location.logical_block_number += static_cast<std::uint32_t>(delta / kLogicalBlockSize);
    segments.push_back(
        Segment{.file_offset = begin,
                .length = stop - begin,
                .source = recorded ? SegmentSource::kPhysical : SegmentSource::kZeroFill,
                .location = location,
                .block_offset = static_cast<std::uint32_t>(delta % kLogicalBlockSize),
                .embedded = {}});
  }
  return segments;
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
  if (segment.source == SegmentSource::kEmbedded) {
    std::ranges::copy(segment.embedded, target.begin());
    filled += target.size();
    return {};
  }
  return fill_physical(segment, target, filled, turn);
}

ReadOrder::Turn FileSystem::begin_read() { return order_.begin(); }

Result<std::size_t> FileSystem::read_file(const Snapshot& snap, Ino ino, std::uint64_t offset,
                                          std::span<std::byte> out) {
  ReadOrder::Turn turn = order_.begin();
  return read_file(snap, ino, offset, out, turn);
}

Result<std::size_t> FileSystem::read_file(const Snapshot& snap, Ino ino, std::uint64_t offset,
                                          std::span<std::byte> out, ReadOrder::Turn& turn) {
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
                 .detail = "read on a directory"};
  }

  const Result<std::vector<Segment>> plan = split(*node, offset, out.size());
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

void FileSystem::read_ahead(const Snapshot& snap, Ino ino, ReadAheadRange range,
                            ReadOrder::Turn& turn) {
  if (range.length == 0) {
    return;
  }
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    return;
  }
  const Result<std::vector<Segment>> plan = split(*node, range.offset, range.length);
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
  return apply_policy(node->attr());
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
  if (node->attr().kind != FileKind::kDirectory) {
    return Error{.code = ErrorCode::kNotDirectory,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "lookup on a non-directory"};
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
  stat.free_blocks = std::min(stat.free_blocks, stat.total_blocks);
  stat.total_files = snap.node_count();
  return stat;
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

  const std::uint64_t size = node->attr().size;
  if (offset >= size) {
    return Error{.code = ErrorCode::kNoDataAtOffset,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "seek beyond the end of the file"};
  }
  const bool want_hole = (target == SeekTarget::kHole);

  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  if (extents == nullptr) {
    return seek_without_extents(*node, offset, size, want_hole);
  }

  for (const FileExtent& extent : *extents) {
    if (extent.file_offset + extent.length <= offset) {
      continue;
    }
    if (is_hole(extent.kind) == want_hole) {
      // 既に目的の領域にいるなら offset 自身を返す。
      return std::max(offset, extent.file_offset);
    }
  }

  // 解決できなかった範囲 [covered_length, size) は安全側に倒して「データ」として
  // 報告する。穴と報告すると cp --sparse がデータの欠落を検知できなくなる。
  if (node->covered_length() < size) {
    if (want_hole) {
      return Error{.code = ErrorCode::kNoDataAtOffset,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "no hole at or after the given offset"};
    }
    return std::max(offset, node->covered_length());
  }
  // ファイル末尾は常に穴である。
  if (want_hole) {
    return size;
  }
  return Error{.code = ErrorCode::kNoDataAtOffset,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "no data at or after the given offset"};
}

}  // namespace blurayfs
