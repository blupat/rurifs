#include "rurifs/dump/capacity.hpp"

#include <algorithm>
#include <variant>
#include <vector>

namespace rurifs {
namespace {

struct Interval {
  Lba start = 0;
  Lba end = 0;
};

void add_blocks(std::vector<Interval>& used, Lba start, std::uint64_t count) {
  used.push_back(Interval{.start = start, .end = start + count});
}

void add_physical_extent(std::vector<Interval>& used, const PhysicalExtent& extent) {
  add_blocks(used, extent.start_lba, extent.block_count);
}

void add_icb(std::vector<Interval>& used, const PartitionMapper& partitions,
             const LogicalBlockAddress& icb) {
  const Result<Lba> physical = partitions.to_physical(icb);
  const Lba* start = physical.value_or_null();
  if (start != nullptr) {
    add_blocks(used, *start, 1);
  }
}

void add_metadata_file_entries(std::vector<Interval>& used, const PartitionMapper& partitions) {
  for (const PartitionEntry& entry : partitions.entries()) {
    if (!entry.metadata_payload.has_value()) {
      continue;
    }
    const MetadataPartitionMapPayload& payload = *entry.metadata_payload;
    add_icb(used, partitions, payload.metadata_file_icb);
    add_icb(used, partitions, payload.metadata_mirror_file_icb);
    if (payload.metadata_bitmap_file_icb.has_value()) {
      add_icb(used, partitions, *payload.metadata_bitmap_file_icb);
    }
  }
}

std::uint64_t add_file_extents(std::vector<Interval>& used, const PartitionMapper& partitions,
                               const std::vector<FileExtent>& extents) {
  std::uint64_t recorded = 0;
  for (const FileExtent& extent : extents) {
    if (extent.kind != ExtentKind::kRecorded) {
      continue;
    }
    ++recorded;
    const Result<Lba> physical = partitions.to_physical(extent.location);
    const Lba* start = physical.value_or_null();
    if (start != nullptr) {
      add_blocks(used, *start, (extent.length + kLogicalBlockSize - 1) / kLogicalBlockSize);
    }
  }
  return recorded;
}

void count_extents(CapacityStats& stats, std::uint64_t recorded) {
  if (recorded == 0) {
    return;
  }
  ++stats.file_count;
  stats.extent_count += recorded;
  stats.max_extents = std::max(stats.max_extents, recorded);
}

void visit_node(const Node& node, const PartitionMapper& partitions, std::vector<Interval>& used,
                CapacityStats& stats) {
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
  if (extents == nullptr) {
    return;
  }
  const std::uint64_t recorded = add_file_extents(used, partitions, *extents);
  if (node.attr().kind == FileKind::kRegular) {
    count_extents(stats, recorded);
  }
}

std::vector<Interval> merged(std::vector<Interval> used) {
  std::ranges::sort(used, {}, &Interval::start);
  std::vector<Interval> result;
  for (const Interval& interval : used) {
    if (!result.empty() && interval.start <= result.back().end) {
      result.back().end = std::max(result.back().end, interval.end);
      continue;
    }
    result.push_back(interval);
  }
  return result;
}

std::uint64_t used_blocks(std::span<const Interval> used, std::size_t& cursor, Lba first,
                          Lba last) {
  while (cursor < used.size() && used[cursor].end <= first) {
    ++cursor;
  }
  std::uint64_t blocks = 0;
  for (std::size_t index = cursor; index < used.size() && used[index].start < last; ++index) {
    const Lba begin = std::max(first, used[index].start);
    const Lba stop = std::min(last, used[index].end);
    blocks += stop - begin;
  }
  return blocks;
}

void count_ecc_block(std::span<const Interval> used, std::size_t& cursor, Lba first, Lba last,
                     CapacityStats& stats) {
  const std::uint64_t blocks = last - first;
  const std::uint64_t in_use = used_blocks(used, cursor, first, last);
  if (in_use == 0) {
    stats.unrecoverable_bytes += blocks * kLogicalBlockSize;
    return;
  }
  stats.padding_bytes += (blocks - in_use) * kLogicalBlockSize;
}

void count_recorded_part(std::span<const Interval> used, std::size_t& cursor, const Chunk& part,
                         CapacityStats& stats) {
  const Lba part_end = part.start_lba + part.block_count;
  for (Lba ecc = part.start_lba / kLogicalBlocksPerEccBlock * kLogicalBlocksPerEccBlock;
       ecc < part_end; ecc += kLogicalBlocksPerEccBlock) {
    const Lba first = std::max(ecc, part.start_lba);
    const Lba last = std::min(ecc + kLogicalBlocksPerEccBlock, part_end);
    count_ecc_block(used, cursor, first, last, stats);
  }
}

}  // namespace

CapacityStats compute_capacity(const MetadataTree& tree, const PartitionMapper& partitions,
                               const RecordedRangeMap& range) {
  CapacityStats stats;
  std::vector<Interval> used;
  for (const Ino ino : tree.inodes()) {
    visit_node(*tree.node(ino), partitions, used, stats);
  }
  for (const PhysicalExtent& extent : partitions.metadata_extents()) {
    add_physical_extent(used, extent);
  }
  add_metadata_file_entries(used, partitions);
  const std::vector<Interval> in_use = merged(std::move(used));

  for (const PartitionEntry& entry : partitions.entries()) {
    if (entry.kind != PartitionMapKind::kPhysical) {
      continue;
    }
    const Chunk whole{.start_lba = entry.starting_location, .block_count = entry.length_blocks};
    std::size_t cursor = 0;
    for (const Chunk& part : range.recorded_parts(whole)) {
      count_recorded_part(in_use, cursor, part, stats);
    }
  }
  return stats;
}

}  // namespace rurifs
