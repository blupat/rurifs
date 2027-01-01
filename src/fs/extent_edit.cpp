#include "rurifs/fs/extent_edit.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/flush_plan.hpp"

namespace rurifs {
namespace {

std::uint64_t end_of(const FileExtent& extent) noexcept {
  return extent.file_offset + extent.length;
}

FileExtent hole(std::uint64_t begin, std::uint64_t end) {
  return FileExtent{.file_offset = begin,
                    .length = end - begin,
                    .location = {},
                    .kind = ExtentKind::kNotAllocated};
}

FileExtent head_of(const FileExtent& extent, std::uint64_t offset) {
  FileExtent head = extent;
  head.length = offset - extent.file_offset;
  return head;
}

FileExtent tail_of(const FileExtent& extent, std::uint64_t offset) {
  FileExtent tail = extent;
  tail.file_offset = offset;
  tail.length = end_of(extent) - offset;
  if (tail.kind != ExtentKind::kNotAllocated) {
    tail.location.logical_block_number +=
        static_cast<std::uint32_t>((offset - extent.file_offset) / kLogicalBlockSize);
  }
  return tail;
}

std::vector<FileExtent> split_at(std::span<const FileExtent> extents, std::uint64_t offset) {
  std::vector<FileExtent> split;
  for (const FileExtent& extent : extents) {
    if (extent.file_offset >= offset || end_of(extent) <= offset) {
      split.push_back(extent);
      continue;
    }
    split.push_back(head_of(extent, offset));
    split.push_back(tail_of(extent, offset));
  }
  return split;
}

std::size_t keep_before(std::vector<FileExtent>& extents, std::size_t index, std::uint64_t offset,
                        std::vector<FileExtent>& result) {
  while (index < extents.size() && extents[index].file_offset < offset) {
    const FileExtent extent = extents[index];
    if (end_of(extent) <= offset) {
      result.push_back(extent);
      ++index;
      continue;
    }
    result.push_back(head_of(extent, offset));
    extents[index] = tail_of(extent, offset);
  }
  return index;
}

std::size_t drop_before(std::vector<FileExtent>& extents, std::size_t index, std::uint64_t offset) {
  while (index < extents.size() && extents[index].file_offset < offset) {
    const FileExtent extent = extents[index];
    if (end_of(extent) <= offset) {
      ++index;
      continue;
    }
    extents[index] = tail_of(extent, offset);
  }
  return index;
}

std::vector<FileExtent> normalized(std::span<const FileExtent> extents) {
  std::vector<FileExtent> joined;
  for (const FileExtent& extent : extents) {
    if (!joined.empty() && joined.back().kind == ExtentKind::kNotAllocated &&
        extent.kind == ExtentKind::kNotAllocated) {
      joined.back().length += extent.length;
      continue;
    }
    joined.push_back(extent);
  }
  std::vector<FileExtent> result;
  for (const FileExtent& extent : joined) {
    append_split(extent, result);
  }
  return result;
}

struct BlockSpan {
  std::uint64_t first = 0;
  std::uint64_t end = 0;
};

std::vector<BlockSpan> occupied_spans(std::span<const FileExtent> extents, PartitionRef physical) {
  std::vector<BlockSpan> spans;
  spans.reserve(extents.size());
  for (const FileExtent& extent : extents) {
    if (extent.kind == ExtentKind::kNotAllocated ||
        extent.location.partition_reference_number != physical) {
      continue;
    }
    const std::uint64_t first = extent.location.logical_block_number;
    const std::uint64_t count = (extent.length + kLogicalBlockSize - 1) / kLogicalBlockSize;
    spans.push_back(BlockSpan{.first = first, .end = first + count});
  }
  std::ranges::sort(spans, {}, &BlockSpan::first);
  std::vector<BlockSpan> merged;
  merged.reserve(spans.size());
  for (const BlockSpan& span : spans) {
    if (!merged.empty() && span.first <= merged.back().end) {
      merged.back().end = std::max(merged.back().end, span.end);
      continue;
    }
    merged.push_back(span);
  }
  return merged;
}

}  // namespace

std::uint64_t covered_end(std::span<const FileExtent> extents) noexcept {
  return extents.empty() ? 0 : end_of(extents.back());
}

std::vector<FileExtent> cut_extents(std::span<const FileExtent> extents, std::uint64_t size) {
  std::vector<FileExtent> kept;
  for (const FileExtent& extent : split_at(extents, size)) {
    if (extent.file_offset < size) {
      kept.push_back(extent);
    }
  }
  return normalized(kept);
}

std::vector<FileExtent> extend_last_to_block(std::span<const FileExtent> extents) {
  std::vector<FileExtent> extended(extents.begin(), extents.end());
  if (!extended.empty()) {
    const std::uint64_t end = end_of(extended.back());
    const std::uint64_t rounded =
        (end + kLogicalBlockSize - 1) / kLogicalBlockSize * kLogicalBlockSize;
    extended.back().length += rounded - end;
  }
  return extended;
}

std::vector<FileExtent> set_hole(std::span<const FileExtent> extents, std::uint64_t begin,
                                 std::uint64_t end) {
  std::vector<FileExtent> pieces = split_at(split_at(extents, begin), end);
  std::vector<FileExtent> result;
  for (const FileExtent& extent : pieces) {
    if (extent.file_offset >= begin && end_of(extent) <= end) {
      result.push_back(hole(extent.file_offset, end_of(extent)));
    } else {
      result.push_back(extent);
    }
  }
  const std::uint64_t covered = covered_end(result);
  if (covered < end) {
    result.push_back(hole(covered, end));
  }
  return normalized(result);
}

std::vector<ByteRange> holes_in(std::span<const FileExtent> extents, std::uint64_t begin,
                                std::uint64_t end) {
  std::vector<ByteRange> holes;
  for (const FileExtent& extent : extents) {
    const std::uint64_t first = std::max(begin, extent.file_offset);
    const std::uint64_t last = std::min(end, end_of(extent));
    if (extent.kind == ExtentKind::kNotAllocated && first < last) {
      holes.push_back(ByteRange{.offset = first, .length = last - first});
    }
  }
  const std::uint64_t covered = std::max(begin, covered_end(extents));
  if (covered < end) {
    holes.push_back(ByteRange{.offset = covered, .length = end - covered});
  }
  return holes;
}

std::vector<FileExtent> place_extents(std::span<const FileExtent> extents,
                                      std::span<const FileExtent> placed) {
  std::vector<FileExtent> rest(extents.begin(), extents.end());
  std::vector<FileExtent> result;
  std::size_t index = 0;
  for (const FileExtent& extent : placed) {
    index = keep_before(rest, index, extent.file_offset, result);
    index = drop_before(rest, index, end_of(extent));
    result.push_back(extent);
  }
  for (const FileExtent& extent : std::span<const FileExtent>(rest).subspan(index)) {
    result.push_back(extent);
  }
  std::vector<FileExtent> filled;
  std::uint64_t cursor = 0;
  for (const FileExtent& extent : result) {
    if (extent.file_offset > cursor) {
      filled.push_back(hole(cursor, extent.file_offset));
    }
    filled.push_back(extent);
    cursor = end_of(extent);
  }
  return normalized(filled);
}

std::uint64_t unplaced_bytes(std::span<const FileExtent> extents,
                             std::span<const ByteRange> ranges) noexcept {
  std::uint64_t unplaced = 0;
  for (const ByteRange& range : ranges) {
    const std::uint64_t stop = range.offset + range.length;
    unplaced += range.length;
    auto extent = std::ranges::partition_point(
        extents, [&range](const FileExtent& each) { return end_of(each) <= range.offset; });
    for (; extent != extents.end() && extent->file_offset < stop; ++extent) {
      if (extent->kind != ExtentKind::kNotAllocated) {
        unplaced -= std::min(stop, end_of(*extent)) - std::max(range.offset, extent->file_offset);
      }
    }
  }
  return unplaced;
}

std::uint64_t unplaced_in(const Node& node, std::span<const ByteRange> ranges) {
  const auto* embedded = std::get_if<EmbeddedData>(&node.content());
  if (embedded != nullptr) {
    const std::array<FileExtent, 1> inside{FileExtent{.file_offset = 0,
                                                      .length = embedded->size(),
                                                      .location = {},
                                                      .kind = ExtentKind::kRecorded}};
    return unplaced_bytes(inside, ranges);
  }
  return unplaced_bytes(extents_of(&node), ranges);
}

std::vector<FileExtent> extents_of(const Node* node) {
  if (node == nullptr) {
    return {};
  }
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node->content());
  return extents == nullptr ? std::vector<FileExtent>{} : *extents;
}

std::vector<BlockRange> released_blocks(std::span<const FileExtent> before,
                                        std::span<const FileExtent> after, PartitionRef physical) {
  const std::vector<BlockSpan> previous = occupied_spans(before, physical);
  const std::vector<BlockSpan> kept = occupied_spans(after, physical);
  std::vector<BlockRange> released;
  std::size_t next_kept = 0;
  for (const BlockSpan& span : previous) {
    while (next_kept < kept.size() && kept[next_kept].end <= span.first) {
      ++next_kept;
    }
    std::uint64_t position = span.first;
    for (std::size_t index = next_kept; index < kept.size() && kept[index].first < span.end;
         ++index) {
      if (position < kept[index].first) {
        released.push_back(
            BlockRange{.first_block = static_cast<std::uint32_t>(position),
                       .block_count = static_cast<std::uint32_t>(kept[index].first - position)});
      }
      position = std::max(position, kept[index].end);
    }
    if (position < span.end) {
      released.push_back(
          BlockRange{.first_block = static_cast<std::uint32_t>(position),
                     .block_count = static_cast<std::uint32_t>(span.end - position)});
    }
  }
  return released;
}

}  // namespace rurifs
