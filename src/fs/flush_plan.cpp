#include "rurifs/fs/flush_plan.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <variant>
#include <vector>

namespace rurifs {
namespace {

struct Interval {
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
};

// dirty 区間を、接するものと重なるものをつないだ区間の列にする。区間は昇順に並んでいる。
std::vector<Interval> merged_intervals(std::span<const ByteRange> dirty) {
  std::vector<Interval> merged;
  for (const ByteRange& piece : dirty) {
    const std::uint64_t end = piece.offset + piece.length;
    if (!merged.empty() && merged.back().end >= piece.offset) {
      merged.back().end = std::max(merged.back().end, end);
      continue;
    }
    merged.push_back(Interval{.begin = piece.offset, .end = end});
  }
  return merged;
}

// 区間に重なる 64 KiB の番号。
void add_blocks(const Interval& interval, std::set<std::uint64_t>& blocks) {
  if (interval.begin >= interval.end) {
    return;
  }
  const std::uint64_t last = (interval.end - 1) / kEccBlockSize;
  for (std::uint64_t block = interval.begin / kEccBlockSize; block <= last; ++block) {
    blocks.insert(block);
  }
}

// 今のエクステントのうち、ファイルの中の位置 [begin, end) の部分。位置は切った分だけ進める。
// 穴は位置を持たないので進めない。
FileExtent part_of(const FileExtent& extent, std::uint64_t begin, std::uint64_t end) noexcept {
  FileExtent part = extent;
  part.file_offset = begin;
  part.length = end - begin;
  if (extent.kind != ExtentKind::kNotAllocated) {
    part.location.logical_block_number +=
        static_cast<std::uint32_t>((begin - extent.file_offset) / kLogicalBlockSize);
  }
  return part;
}

// 今のエクステントのうち、書いた範囲の外の部分。書いた範囲は昇順に並んでいる。
void keep_unwritten(const FileExtent& extent, std::span<const DataPlacement> placement,
                    std::vector<FileExtent>& kept) {
  std::uint64_t cursor = extent.file_offset;
  const std::uint64_t end = extent.file_offset + extent.length;
  auto written = std::ranges::partition_point(placement, [cursor](const DataPlacement& each) {
    return each.file_offset + each.length <= cursor;
  });
  for (; written != placement.end() && written->file_offset < end; ++written) {
    if (written->file_offset > cursor) {
      kept.push_back(part_of(extent, cursor, written->file_offset));
    }
    cursor = written->file_offset + written->length;
  }
  if (cursor < end) {
    kept.push_back(part_of(extent, cursor, end));
  }
}

// 前のエクステントに続けられるか。種類が同じで、記録済みなら位置も続くもの。
bool continues(const FileExtent& previous, const FileExtent& next) noexcept {
  if (previous.kind != next.kind || previous.length % kLogicalBlockSize != 0) {
    return false;
  }
  if (previous.kind == ExtentKind::kNotAllocated) {
    return true;
  }
  return previous.location.partition_reference_number == next.location.partition_reference_number &&
         previous.location.logical_block_number + (previous.length / kLogicalBlockSize) ==
             next.location.logical_block_number;
}

// 前のエクステントに続けられればつなぎ、続けられなければ足す。
void push_joined(std::vector<FileExtent>& joined, const FileExtent& extent) {
  if (!joined.empty() && continues(joined.back(), extent)) {
    joined.back().length += extent.length;
    return;
  }
  joined.push_back(extent);
}

// 64 KiB の区切りの全体が予約に載るときの、予約の先頭のブロック番号。
std::optional<std::uint32_t> reserved_block(std::uint64_t offset,
                                            std::span<const FileExtent> joined,
                                            const DataArea& area) {
  const auto after = std::ranges::upper_bound(joined, offset, {}, &FileExtent::file_offset);
  if (after == joined.begin()) {
    return std::nullopt;
  }
  const FileExtent& extent = *std::prev(after);
  if (extent.kind != ExtentKind::kNotRecorded ||
      extent.location.partition_reference_number != area.physical ||
      offset + kEccBlockSize > extent.file_offset + extent.length) {
    return std::nullopt;
  }
  // ECC ブロックの先頭かは、バイトの位置で確かめる。論理ブロックの途中から始まる位置も除かれる。
  const std::uint64_t position =
      (std::uint64_t{extent.location.logical_block_number} * kLogicalBlockSize) +
      (offset - extent.file_offset);
  const std::uint64_t first_ecc = std::uint64_t{area.first_ecc_block} * kLogicalBlockSize;
  const std::uint64_t end = std::uint64_t{area.block_count} * kLogicalBlockSize;
  if (position % kEccBlockSize != first_ecc || position + kEccBlockSize > end) {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(position / kLogicalBlockSize);
}

// `planned` の終わりに続けて書けるか。どちらも予約でないか、予約の位置が続くもの。
bool is_next(const PlannedRange& planned, const std::optional<std::uint32_t>& block) noexcept {
  if (!planned.first_block.has_value()) {
    return !block.has_value();
  }
  return block == *planned.first_block +
                      static_cast<std::uint32_t>(planned.range.length / kLogicalBlockSize);
}

std::uint64_t block_end(std::uint64_t offset) noexcept {
  return (offset + kEccBlockSize - 1) / kEccBlockSize * kEccBlockSize;
}

// `offset` より後ろで終わる最初のエクステントから後ろ。
std::span<const FileExtent> extents_from(std::span<const FileExtent> extents,
                                         std::uint64_t offset) noexcept {
  const auto first = std::ranges::partition_point(extents, [offset](const FileExtent& extent) {
    return extent.file_offset + extent.length <= offset;
  });
  return extents.subspan(static_cast<std::size_t>(first - extents.begin()));
}

// 1 つの範囲を、予約へ書く部分と新しく割り当てて書く部分に分ける。
std::vector<PlannedRange> split_range(const FlushRange& range, std::span<const FileExtent> joined,
                                      const DataArea& area) {
  std::vector<PlannedRange> planned;
  for (std::uint64_t done = 0; done < range.length; done += kEccBlockSize) {
    const std::uint64_t length = std::min<std::uint64_t>(kEccBlockSize, range.length - done);
    const std::optional<std::uint32_t> block = reserved_block(range.offset + done, joined, area);
    if (!planned.empty() && is_next(planned.back(), block)) {
      planned.back().range.length += length;
      continue;
    }
    planned.push_back(
        PlannedRange{.range = FlushRange{.offset = range.offset + done, .length = length},
                     .first_block = block,
                     .kept = {}});
  }
  return planned;
}

// 予約の範囲から、論理ブロックへ広げた dirty を除いた部分。
void add_unwritten(const ByteRange& reserved, std::span<const Interval> written,
                   std::vector<ByteRange>& kept) {
  std::uint64_t cursor = reserved.offset;
  const std::uint64_t end = reserved.offset + reserved.length;
  auto dirty = std::ranges::partition_point(
      written, [cursor](const Interval& each) { return each.end <= cursor; });
  for (; dirty != written.end() && dirty->begin < end; ++dirty) {
    const std::uint64_t first = dirty->begin / kLogicalBlockSize * kLogicalBlockSize;
    if (first > cursor) {
      kept.push_back(ByteRange{.offset = cursor, .length = first - cursor});
    }
    cursor = (dirty->end + kLogicalBlockSize - 1) / kLogicalBlockSize * kLogicalBlockSize;
  }
  if (cursor < end) {
    kept.push_back(ByteRange{.offset = cursor, .length = end - cursor});
  }
}

// 書き出す範囲の区切りに載る予約のうち、まだ書いていない部分。
std::vector<ByteRange> kept_reservations(const FlushRange& range,
                                         std::span<const FileExtent> extents,
                                         std::span<const Interval> written) {
  const std::uint64_t end = block_end(range.offset + range.length);
  std::vector<ByteRange> kept;
  for (const FileExtent& extent : extents_from(extents, range.offset)) {
    if (extent.file_offset >= end) {
      break;
    }
    if (extent.kind != ExtentKind::kNotRecorded) {
      continue;
    }
    // 論理ブロックの途中で終わる予約の、最後の論理ブロックは書く。
    const std::uint64_t first = std::max(range.offset, extent.file_offset);
    const std::uint64_t last =
        std::min(end, extent.file_offset + extent.length) / kLogicalBlockSize * kLogicalBlockSize;
    add_unwritten(ByteRange{.offset = first, .length = std::max(first, last) - first}, written,
                  kept);
  }
  return kept;
}

// run の先頭 `origin` に対する区間の位置を積む。
void add_placement(const DataPlacement& origin, const Interval& part, ExtentKind kind,
                   std::vector<DataPlacement>& placed) {
  if (part.begin >= part.end) {
    return;
  }
  placed.push_back(DataPlacement{
      .file_offset = part.begin,
      .length = part.end - part.begin,
      .first_block =
          origin.first_block +
          static_cast<std::uint32_t>((part.begin - origin.file_offset) / kLogicalBlockSize),
      .kind = kind});
}

void place_run(const PlannedRange& planned, const DataRun& run, std::uint64_t begin,
               std::vector<DataPlacement>& placed) {
  const std::uint64_t run_end = begin + (std::uint64_t{run.ecc_blocks} * kEccBlockSize);
  const std::uint64_t written_end = std::min(run_end, planned.range.offset + planned.range.length);
  const DataPlacement origin{.file_offset = begin, .length = 0, .first_block = run.first_block};
  std::uint64_t cursor = begin;
  for (const ByteRange& kept : kept_within(planned.kept, begin, run_end)) {
    const Interval rest{.begin = kept.offset, .end = kept.offset + kept.length};
    add_placement(origin, Interval{.begin = cursor, .end = std::min(rest.begin, written_end)},
                  ExtentKind::kRecorded, placed);
    // 予約へ直接書くときは、今のエクステントがそのまま残る。
    if (!planned.first_block.has_value()) {
      add_placement(origin, rest, ExtentKind::kNotRecorded, placed);
    }
    cursor = rest.end;
  }
  add_placement(origin, Interval{.begin = cursor, .end = written_end}, ExtentKind::kRecorded,
                placed);
}

std::size_t tail_blocks(std::uint64_t length) noexcept {
  return static_cast<std::size_t>((length + kLogicalBlockSize - 1) / kLogicalBlockSize);
}

// 空きが `free` ブロックの ECC ブロックに、`size` ブロックの端数を `left`
// 個まで詰める。詰めた数を返す。
std::uint32_t pack_into(std::array<std::uint32_t, kLogicalBlocksPerEccBlock + 1>& room,
                        std::size_t free, std::size_t size, std::uint32_t left) noexcept {
  const auto per_block = static_cast<std::uint32_t>(free / size);
  const std::uint32_t full = std::min(room.at(free), left / per_block);
  room.at(free) -= full;
  room.at(free - (per_block * size)) += full;
  const std::uint32_t rest = left - (full * per_block);
  if (rest == 0 || room.at(free) == 0) {
    return full * per_block;
  }
  room.at(free) -= 1;
  room.at(free - (rest * size)) += 1;
  return left;
}

bool has_region(std::span<const FileExtent> extents, std::uint64_t begin, std::uint64_t end) {
  for (const FileExtent& extent : extents_from(extents, begin)) {
    if (extent.file_offset >= end) {
      return false;
    }
    if (extent.kind != ExtentKind::kNotAllocated) {
      return true;
    }
  }
  return false;
}

void add_moving(const FlushRange& range, std::span<const FileExtent> extents,
                std::vector<std::uint64_t>& moving) {
  const std::uint64_t end = range.offset + range.length;
  for (std::uint64_t offset = range.offset; offset < end; offset += kEccBlockSize) {
    if (has_region(extents, offset, offset + kEccBlockSize)) {
      moving.push_back(offset / kEccBlockSize);
    }
  }
}

bool is_listed(std::span<const std::uint64_t> parts, std::uint64_t offset) {
  return std::ranges::binary_search(parts, offset / kEccBlockSize);
}

std::uint64_t required_ecc_blocks(const FilePlan& plan, std::span<const std::uint64_t> required) {
  std::uint64_t count = plan.tail.has_value() && is_listed(required, plan.tail->offset) ? 1U : 0U;
  for (const PlannedRange& planned : plan.ranges) {
    if (!planned.first_block.has_value()) {
      const std::uint64_t first = planned.range.offset / kEccBlockSize;
      const std::uint64_t end =
          block_end(planned.range.offset + planned.range.length) / kEccBlockSize;
      count += static_cast<std::uint64_t>(std::ranges::lower_bound(required, end) -
                                          std::ranges::lower_bound(required, first));
    }
  }
  return count;
}

struct PieceBudget {
  std::uint64_t left = 0;
  bool is_leading = true;
};

bool admits_piece(const PlannedRange& planned, PieceBudget& budget) {
  const std::uint64_t needed = planned.first_block.has_value() ? 0 : 1;
  budget.is_leading = budget.is_leading && needed <= budget.left;
  budget.left -= budget.is_leading ? needed : 0;
  return budget.is_leading;
}

void append_piece(const PlannedRange& planned, std::uint64_t offset, FilePlan& part) {
  const std::uint64_t end = planned.range.offset + planned.range.length;
  const std::uint64_t length = std::min<std::uint64_t>(kEccBlockSize, end - offset);
  if (offset != planned.range.offset && !part.ranges.empty()) {
    FlushRange& last = part.ranges.back().range;
    if (last.offset + last.length == offset) {
      last.length += length;
      return;
    }
  }
  PlannedRange piece{.range = FlushRange{.offset = offset, .length = length},
                     .first_block = planned.first_block,
                     .kept = kept_within(planned.kept, offset, block_end(end))};
  if (piece.first_block.has_value()) {
    *piece.first_block +=
        static_cast<std::uint32_t>((offset - planned.range.offset) / kLogicalBlockSize);
  }
  part.ranges.push_back(std::move(piece));
}

}  // namespace

void EccDemand::add_blocks(std::uint64_t ecc_blocks) noexcept { blocks_ += ecc_blocks; }

void EccDemand::add_tail(std::uint64_t length) noexcept { ++tails_.at(tail_blocks(length)); }

void EccDemand::add(const FilePlan& plan) noexcept {
  for (const PlannedRange& planned : plan.ranges) {
    if (!planned.first_block.has_value()) {
      add_blocks((planned.range.length + kEccBlockSize - 1) / kEccBlockSize);
    }
  }
  if (plan.tail.has_value()) {
    add_tail(plan.tail->length);
  }
}

void EccDemand::add(const EccDemand& other) noexcept {
  blocks_ += other.blocks_;
  std::ranges::transform(tails_, other.tails_, tails_.begin(), std::plus{});
}

void EccDemand::remove(const EccDemand& other) noexcept {
  blocks_ -= other.blocks_;
  std::ranges::transform(tails_, other.tails_, tails_.begin(), std::minus{});
}

std::uint64_t EccDemand::ecc_blocks() const noexcept {
  // 空いている論理ブロックの数ごとの、端数を置いた ECC ブロックの個数
  std::array<std::uint32_t, kLogicalBlocksPerEccBlock + 1> room{};
  std::uint64_t opened = 0;
  for (std::size_t size = kLogicalBlocksPerEccBlock; size > 0; --size) {
    std::uint32_t left = tails_.at(size);
    for (std::size_t free = size; free < room.size() && left > 0; ++free) {
      left -= pack_into(room, free, size, left);
    }
    const auto per_block = static_cast<std::uint32_t>(kLogicalBlocksPerEccBlock / size);
    const std::uint32_t blocks = (left + per_block - 1) / per_block;
    opened += blocks;
    room.at(kLogicalBlocksPerEccBlock) = blocks;
    static_cast<void>(pack_into(room, kLogicalBlocksPerEccBlock, size, left));
    room.at(kLogicalBlocksPerEccBlock) = 0;
  }
  return blocks_ + opened;
}

std::uint64_t EccDemand::tails() const noexcept {
  return std::accumulate(tails_.begin(), tails_.end(), std::uint64_t{0});
}

FilePlan plan_file(const Node& node, std::span<const ByteRange> dirty, std::uint64_t dirty_end,
                   const DataArea& area, bool packs_tails, std::uint32_t max_extents) {
  const std::uint64_t node_size = node.attr().size;
  const std::vector<FileExtent> extents = extents_of(&node);
  std::vector<FlushRange> ranges =
      flush_ranges(dirty, node_size, std::max(node_size, dirty_end),
                   std::holds_alternative<EmbeddedData>(node.content()));
  FilePlan plan;
  if (packs_tails && extents.size() * 2 < max_extents) {
    plan.tail = take_tail(ranges);
  }
  if (plan.tail.has_value() &&
      has_reservation(extents, plan.tail->offset, plan.tail->offset + kEccBlockSize)) {
    ranges.push_back(*plan.tail);
    plan.tail.reset();
  }
  plan.ranges = split_reserved(ranges, extents, area);
  const std::vector<Interval> written = merged_intervals(dirty);
  std::size_t pieces = extents.size();
  for (PlannedRange& planned : plan.ranges) {
    planned.kept = kept_reservations(planned.range, extents, written);
    pieces += planned.kept.size() * 2;
    if (!planned.first_block.has_value()) {
      add_moving(planned.range, extents, plan.moving);
    }
  }
  if (pieces * 2 >= max_extents) {
    for (PlannedRange& planned : plan.ranges) {
      planned.kept.clear();
    }
  }
  return plan;
}

std::vector<PlannedRange> split_reserved(std::span<const FlushRange> ranges,
                                         std::span<const FileExtent> extents,
                                         const DataArea& area) {
  // 最大エクステント長で分かれた予約をつなげて見る。
  std::vector<FileExtent> joined;
  for (const FileExtent& extent : extents) {
    push_joined(joined, extent);
  }
  std::vector<PlannedRange> planned;
  for (const FlushRange& range : ranges) {
    const std::vector<PlannedRange> parts = split_range(range, joined, area);
    planned.insert(planned.end(), parts.begin(), parts.end());
  }
  return planned;
}

FilePlan leading_part(const FilePlan& plan, std::uint64_t ecc_blocks,
                      std::span<const std::uint64_t> required) {
  FilePlan part;
  const std::uint64_t held = required_ecc_blocks(plan, required);
  if (held > ecc_blocks) {
    return part;
  }
  if (plan.tail.has_value() && is_listed(required, plan.tail->offset)) {
    part.tail = plan.tail;
  }
  PieceBudget budget{.left = ecc_blocks - held};
  for (const PlannedRange& planned : plan.ranges) {
    const std::uint64_t end = planned.range.offset + planned.range.length;
    for (std::uint64_t offset = planned.range.offset; offset < end; offset += kEccBlockSize) {
      const bool is_free = planned.first_block.has_value() || is_listed(plan.moving, offset);
      if (is_listed(required, offset) || (is_free && admits_piece(planned, budget))) {
        append_piece(planned, offset, part);
      }
    }
  }
  return part;
}

FilePlan move_reserved(const FilePlan& plan, const std::set<std::size_t>& moved) {
  FilePlan next = plan;
  for (const std::size_t index : moved) {
    PlannedRange& planned = next.ranges[index];
    planned.first_block.reset();
    const std::uint64_t end = planned.range.offset + planned.range.length;
    for (std::uint64_t offset = planned.range.offset; offset < end; offset += kEccBlockSize) {
      next.moving.push_back(offset / kEccBlockSize);
    }
  }
  std::ranges::sort(next.moving);
  return next;
}

std::vector<DataPlacement> place_range(const PlannedRange& planned, std::span<const DataRun> runs) {
  std::vector<DataPlacement> placed;
  std::uint64_t begin = planned.range.offset;
  for (const DataRun& run : runs) {
    place_run(planned, run, begin, placed);
    begin += std::uint64_t{run.ecc_blocks} * kEccBlockSize;
  }
  return placed;
}

std::vector<ByteRange> kept_within(std::span<const ByteRange> kept, std::uint64_t begin,
                                   std::uint64_t end) {
  std::vector<ByteRange> within;
  auto part = std::ranges::partition_point(
      kept, [begin](const ByteRange& each) { return each.offset + each.length <= begin; });
  for (; part != kept.end() && part->offset < end; ++part) {
    const std::uint64_t first = std::max(begin, part->offset);
    const std::uint64_t last = std::min(end, part->offset + part->length);
    within.push_back(ByteRange{.offset = first, .length = last - first});
  }
  return within;
}

bool has_reservation(std::span<const FileExtent> extents, std::uint64_t begin,
                     std::uint64_t end) noexcept {
  for (const FileExtent& extent : extents_from(extents, begin)) {
    if (extent.file_offset >= end) {
      return false;
    }
    if (extent.kind == ExtentKind::kNotRecorded) {
      return true;
    }
  }
  return false;
}

void append_split(const FileExtent& extent, std::vector<FileExtent>& extents) {
  FileExtent rest = extent;
  while (rest.length > kMaxExtentLength) {
    FileExtent head = rest;
    head.length = kMaxExtentLength;
    extents.push_back(head);
    rest.file_offset += kMaxExtentLength;
    rest.length -= kMaxExtentLength;
    if (rest.kind != ExtentKind::kNotAllocated) {
      rest.location.logical_block_number +=
          static_cast<std::uint32_t>(kMaxExtentLength / kLogicalBlockSize);
    }
  }
  extents.push_back(rest);
}

std::vector<FlushRange> flush_ranges(std::span<const ByteRange> dirty, std::uint64_t node_size,
                                     std::uint64_t logical_size, bool is_embedded) {
  std::set<std::uint64_t> blocks;
  for (const Interval& interval : merged_intervals(dirty)) {
    add_blocks(interval, blocks);
  }
  // 埋め込みデータは、今の内容をエクステントへ移すので、どの契機でも書く。
  if (is_embedded) {
    add_blocks(Interval{.begin = 0, .end = node_size}, blocks);
  }
  // 今の最後のエクステントの端数を、最後でなくさないために書き直す。
  const bool grows = !blocks.empty() && (*blocks.rbegin() + 1) * kEccBlockSize > node_size;
  if (grows && node_size % kLogicalBlockSize != 0) {
    blocks.insert(node_size / kEccBlockSize);
  }

  std::vector<FlushRange> ranges;
  for (const std::uint64_t block : blocks) {
    const std::uint64_t begin = block * kEccBlockSize;
    if (begin >= logical_size) {
      break;
    }
    const std::uint64_t end = std::min(begin + kEccBlockSize, logical_size);
    if (!ranges.empty() && ranges.back().offset + ranges.back().length == begin) {
      ranges.back().length += end - begin;
      continue;
    }
    ranges.push_back(FlushRange{.offset = begin, .length = end - begin});
  }
  // 末尾の端数は、64 KiB の倍数の部分と分けて、常に 64 KiB 未満にする。
  if (!ranges.empty() && is_tail(ranges.back()) && ranges.back().length > kEccBlockSize) {
    FlushRange& last = ranges.back();
    const std::uint64_t whole = last.length - (last.length % kEccBlockSize);
    const FlushRange tail{.offset = last.offset + whole, .length = last.length - whole};
    last.length = whole;
    ranges.push_back(tail);
  }
  return ranges;
}

std::vector<FileExtent> replace_extents(std::span<const FileExtent> extents,
                                        std::span<const DataPlacement> placement,
                                        PartitionRef physical, std::uint64_t file_size) {
  std::vector<DataPlacement> occupied(placement.begin(), placement.end());
  for (DataPlacement& written : occupied) {
    written.length =
        (written.length + kLogicalBlockSize - 1) / kLogicalBlockSize * kLogicalBlockSize;
  }
  std::ranges::sort(occupied, {}, &DataPlacement::file_offset);
  std::vector<FileExtent> pieces;
  for (const FileExtent& extent : extents) {
    keep_unwritten(extent, occupied, pieces);
  }
  std::uint64_t limit = file_size;
  for (const FileExtent& kept : pieces) {
    limit = std::max(limit, kept.file_offset + kept.length);
  }
  for (const DataPlacement& written : occupied) {
    if (written.kind == ExtentKind::kNotRecorded) {
      limit = std::max(limit, written.file_offset + written.length);
    }
    pieces.push_back(
        FileExtent{.file_offset = written.file_offset,
                   .length = written.length,
                   .location = LogicalBlockAddress{.logical_block_number = written.first_block,
                                                   .partition_reference_number = physical},
                   .kind = written.kind});
  }
  std::ranges::sort(pieces, {}, &FileExtent::file_offset);

  std::vector<FileExtent> joined;
  std::uint64_t cursor = 0;
  for (FileExtent piece : pieces) {
    if (piece.file_offset > cursor) {
      push_joined(joined, FileExtent{.file_offset = cursor,
                                     .length = piece.file_offset - cursor,
                                     .location = {},
                                     .kind = ExtentKind::kNotAllocated});
    }
    piece.length = std::min(piece.length, limit - piece.file_offset);
    push_joined(joined, piece);
    cursor = piece.file_offset + piece.length;
  }
  if (cursor < limit) {
    push_joined(joined, FileExtent{.file_offset = cursor,
                                   .length = limit - cursor,
                                   .location = {},
                                   .kind = ExtentKind::kNotAllocated});
  }

  std::vector<FileExtent> result;
  for (const FileExtent& extent : joined) {
    append_split(extent, result);
  }
  return result;
}

bool is_tail(const FlushRange& range) noexcept { return range.length % kEccBlockSize != 0; }

std::optional<FlushRange> take_tail(std::vector<FlushRange>& ranges) {
  if (ranges.empty() || !is_tail(ranges.back())) {
    return std::nullopt;
  }
  const FlushRange tail = ranges.back();
  ranges.pop_back();
  return tail;
}

std::vector<TailSlot> pack_tails(std::span<const std::uint64_t> tail_lengths) {
  std::vector<std::size_t> order(tail_lengths.size());
  std::iota(order.begin(), order.end(), std::size_t{0});
  std::ranges::stable_sort(order, std::ranges::greater{},
                           [tail_lengths](std::size_t tail) { return tail_lengths[tail]; });
  std::vector<std::uint32_t> used;
  std::vector<TailSlot> slots(tail_lengths.size());
  for (const std::size_t tail : order) {
    const auto blocks = static_cast<std::uint32_t>((tail_lengths[tail] + kLogicalBlockSize - 1) /
                                                   kLogicalBlockSize);
    const auto fits = std::ranges::find_if(used, [blocks](std::uint32_t taken) {
      return taken + blocks <= kLogicalBlocksPerEccBlock;
    });
    const auto ecc_block = static_cast<std::size_t>(fits - used.begin());
    if (fits == used.end()) {
      used.push_back(0);
    }
    slots[tail] = TailSlot{.tail = tail, .ecc_block = ecc_block, .block_offset = used[ecc_block]};
    used[ecc_block] += blocks;
  }
  return slots;
}

std::uint64_t st_blocks_of(std::span<const FileExtent> extents) noexcept {
  constexpr std::uint64_t kSectorBytes = 512;
  std::uint64_t bytes = 0;
  for (const FileExtent& extent : extents) {
    if (extent.kind != ExtentKind::kNotAllocated) {
      bytes += extent.length;
    }
  }
  return (bytes + kSectorBytes - 1) / kSectorBytes;
}

}  // namespace rurifs
