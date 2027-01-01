#include "rurifs/udf/block_set.hpp"

#include <algorithm>

namespace rurifs {

void BlockSet::add(const BlockRange& range) {
  if (range.block_count == 0) {
    return;
  }
  std::uint32_t first = range.first_block;
  std::uint32_t end = range.first_block + range.block_count;
  auto next = ends_.upper_bound(end);
  while (next != ends_.begin()) {
    const auto found = std::prev(next);
    if (found->second < first) {
      break;
    }
    first = std::min(first, found->first);
    end = std::max(end, found->second);
    next = ends_.erase(found);
  }
  ends_.emplace(first, end);
}

void BlockSet::remove(const BlockRange& range) {
  const std::uint32_t first = range.first_block;
  const std::uint32_t end = range.first_block + range.block_count;
  auto next = ends_.lower_bound(end);
  while (next != ends_.begin()) {
    const auto found = std::prev(next);
    const auto [found_first, found_end] = *found;
    if (found_end <= first) {
      break;
    }
    next = ends_.erase(found);
    if (found_end > end) {
      next = ends_.emplace(end, found_end).first;
    }
    if (found_first < first) {
      ends_.emplace(found_first, first);
      break;
    }
  }
}

std::vector<BlockRange> BlockSet::ranges() const {
  std::vector<BlockRange> ranges;
  ranges.reserve(ends_.size());
  for (const auto& [first, end] : ends_) {
    ranges.push_back(BlockRange{.first_block = first, .block_count = end - first});
  }
  return ranges;
}

}  // namespace rurifs
