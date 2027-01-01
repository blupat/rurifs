#include "rurifs/udf/block_placer.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "rurifs/udf/free_space.hpp"

namespace rurifs {
namespace {

void append_batches(std::vector<EccBatch>& order, const std::set<std::uint64_t>& ecc_blocks,
                    std::uint32_t run_ecc_blocks) {
  EccBatch batch;
  for (const std::uint64_t ecc : ecc_blocks) {
    if (!batch.empty() && (ecc != batch.back() + 1 || batch.size() >= run_ecc_blocks)) {
      order.push_back(std::exchange(batch, {}));
    }
    batch.push_back(ecc);
  }
  if (!batch.empty()) {
    order.push_back(std::move(batch));
  }
}

}  // namespace

std::vector<EccBatch> write_order(const std::set<std::uint64_t>& rewritten,
                                  const std::set<std::uint64_t>& first,
                                  std::uint32_t run_ecc_blocks) {
  std::set<std::uint64_t> later = rewritten;
  for (const std::uint64_t ecc : first) {
    later.erase(ecc);
  }
  std::vector<EccBatch> order;
  append_batches(order, first, run_ecc_blocks);
  append_batches(order, later, run_ecc_blocks);
  return order;
}

void PlacementSpace::add_gap(std::uint64_t ecc, const PartialEccBlock& block) {
  gap_positions.emplace(ecc, gaps.size());
  gaps.emplace_back(ecc, block);
}

FreshRanges::FreshRanges(std::span<const std::uint64_t> lengths,
                         std::uint64_t extendable_ecc_blocks)
    : lengths_(lengths.begin(), lengths.end()),
      front_totals_(lengths_),
      longest_totals_(lengths_),
      extendable_ecc_blocks_(extendable_ecc_blocks) {
  std::ranges::sort(longest_totals_, std::ranges::greater{});
  std::partial_sum(front_totals_.begin(), front_totals_.end(), front_totals_.begin());
  std::partial_sum(longest_totals_.begin(), longest_totals_.end(), longest_totals_.begin());
}

FreshSource FreshRanges::source_for(std::uint64_t ecc_blocks) const {
  if (ranges_in(front_totals_, ecc_blocks) <= kMaxFreshRanges) {
    return FreshSource::kFront;
  }
  if (ranges_in(longest_totals_, ecc_blocks) <= kMaxFreshRanges ||
      ecc_blocks > extendable_ecc_blocks_) {
    return FreshSource::kLongest;
  }
  return FreshSource::kExtension;
}

std::size_t FreshRanges::count_for(std::uint64_t ecc_blocks) const {
  const std::size_t ranges = ranges_in(longest_totals_, ecc_blocks);
  return ecc_blocks <= extendable_ecc_blocks_ ? std::min<std::size_t>(1, ranges) : ranges;
}

std::vector<std::size_t> FreshRanges::longest_first() const {
  std::vector<std::size_t> positions(lengths_.size());
  std::iota(positions.begin(), positions.end(), std::size_t{0});
  std::ranges::stable_sort(positions, std::ranges::greater{},
                           [this](std::size_t position) { return lengths_[position]; });
  return positions;
}

std::size_t FreshRanges::ranges_in(std::span<const std::uint64_t> totals,
                                   std::uint64_t ecc_blocks) {
  if (ecc_blocks == 0) {
    return 0;
  }
  const auto last = std::ranges::lower_bound(totals, ecc_blocks);
  return static_cast<std::size_t>(last - totals.begin()) + 1;
}

BlockPlacer::BlockPlacer(std::span<const EccBatch> order,
                         std::shared_ptr<const PlacementSpace> space, std::uint32_t run_ecc_blocks,
                         std::uint32_t max_gap_writes)
    : space_(std::move(space)),
      batch_count_(order.size()),
      run_ecc_blocks_(run_ecc_blocks),
      max_gap_writes_(max_gap_writes) {
  for (std::size_t batch = 0; batch < order.size(); ++batch) {
    for (const std::uint64_t ecc : order[batch]) {
      batches_.emplace(ecc, batch);
      const auto found = space_->rewritable.find(ecc);
      if (found != space_->rewritable.end()) {
        positions_.emplace(ecc, rewritten_.size());
        rewritten_.push_back(Candidate{.ecc = ecc, .batch = batch, .block = found->second});
      }
    }
  }
}

std::optional<PlacedSpot> BlockPlacer::take(std::uint32_t blocks,
                                            std::span<const std::uint64_t> owners) {
  const Reach reach = reach_of(owners);
  std::optional<PlacedSpot> spot = take_same(blocks, reach);
  if (!spot.has_value()) {
    spot = take_before(blocks, reach);
  }
  if (!spot.has_value()) {
    spot = take_gap(blocks);
  }
  return spot;
}

void BlockPlacer::reject(std::uint64_t ecc) {
  std::erase_if(open_gaps_, [ecc](const Candidate& candidate) { return candidate.ecc == ecc; });
  used_gaps_.erase(ecc);
  rejected_.insert(ecc);
}

std::size_t BlockPlacer::gap_writes() const noexcept {
  return rewrite_runs(used_gaps_, run_ecc_blocks_);
}

bool BlockPlacer::is_rewritten(std::uint64_t ecc) const { return batches_.contains(ecc); }

BlockPlacer::Reach BlockPlacer::reach_of(std::span<const std::uint64_t> owners) const {
  Reach reach{.before = batch_count_, .same = std::nullopt};
  for (const std::uint64_t owner : owners) {
    const std::size_t batch = batches_.at(owner);
    if (batch < reach.before) {
      reach = Reach{.before = batch, .same = owner};
    } else if (batch == reach.before && reach.same != owner) {
      reach.same.reset();
    }
  }
  return reach;
}

std::optional<PlacedSpot> BlockPlacer::take_same(std::uint32_t blocks, const Reach& reach) {
  if (!reach.same.has_value()) {
    return std::nullopt;
  }
  const auto found = positions_.find(*reach.same);
  return found == positions_.end() ? std::nullopt : take_from(rewritten_[found->second], blocks);
}

std::optional<PlacedSpot> BlockPlacer::take_before(std::uint32_t blocks, const Reach& reach) {
  while (first_open_ < rewritten_.size() && rewritten_[first_open_].block.free_mask == 0) {
    ++first_open_;
  }
  for (std::size_t index = first_open_;
       index < rewritten_.size() && rewritten_[index].batch < reach.before; ++index) {
    const std::optional<PlacedSpot> spot = take_from(rewritten_[index], blocks);
    if (spot.has_value()) {
      return spot;
    }
  }
  return std::nullopt;
}

std::optional<PlacedSpot> BlockPlacer::take_gap(std::uint32_t blocks) {
  if (!has_open_gap_) {
    return std::nullopt;
  }
  std::optional<PlacedSpot> spot = take_used_gap(blocks);
  if (!spot.has_value()) {
    spot = take_new_gap(blocks);
  }
  has_open_gap_ = spot.has_value() || blocks > 1;
  return spot;
}

std::optional<PlacedSpot> BlockPlacer::take_used_gap(std::uint32_t blocks) {
  for (Candidate& candidate : open_gaps_) {
    const std::optional<PlacedSpot> spot = take_from(candidate, blocks);
    if (spot.has_value()) {
      return spot;
    }
  }
  return std::nullopt;
}

std::optional<PlacedSpot> BlockPlacer::take_new_gap(std::uint32_t blocks) {
  std::optional<PlacedSpot> spot;
  if (used_gaps_.size() < max_gap_writes_) {
    for (std::size_t position = 0; position < space_->gaps.size() && !spot.has_value();
         ++position) {
      spot = open_gap(position, blocks);
    }
    return spot;
  }
  for (const std::size_t position : joining_gaps()) {
    spot = open_gap(position, blocks);
    if (spot.has_value()) {
      return spot;
    }
  }
  return std::nullopt;
}

std::optional<PlacedSpot> BlockPlacer::open_gap(std::size_t position, std::uint32_t blocks) {
  const auto& [ecc, block] = space_->gaps[position];
  if (batches_.contains(ecc) || used_gaps_.contains(ecc) || rejected_.contains(ecc)) {
    return std::nullopt;
  }
  Candidate candidate{.ecc = ecc, .batch = 0, .block = block};
  const std::optional<PlacedSpot> spot = take_from(candidate, blocks);
  if (spot.has_value()) {
    used_gaps_.insert(ecc);
    open_gaps_.push_back(candidate);
  }
  return spot;
}

// 使っているものと番号が続き、足しても書き込みの数が上限を超えないもの
std::set<std::size_t> BlockPlacer::joining_gaps() const {
  std::set<std::size_t> positions;
  for (const std::uint64_t used : used_gaps_) {
    for (const std::uint64_t ecc : {used - 1, used + 1}) {
      const auto found = space_->gap_positions.find(ecc);
      if (found == space_->gap_positions.end()) {
        continue;
      }
      std::set<std::uint64_t> grown = used_gaps_;
      grown.insert(ecc);
      if (rewrite_runs(grown, run_ecc_blocks_) <= max_gap_writes_) {
        positions.insert(found->second);
      }
    }
  }
  return positions;
}

std::optional<PlacedSpot> BlockPlacer::take_from(Candidate& candidate, std::uint32_t blocks) {
  const std::optional<std::uint32_t> offset = first_free_run(candidate.block.free_mask, blocks);
  if (!offset.has_value()) {
    return std::nullopt;
  }
  const PlacedSpot spot{.ecc = candidate.ecc,
                        .ecc_first_block = candidate.block.first_block,
                        .first_block = candidate.block.first_block + *offset,
                        .free_mask = candidate.block.free_mask};
  candidate.block.free_mask &=
      ~static_cast<std::uint32_t>(((std::uint64_t{1} << blocks) - 1) << *offset);
  return spot;
}

}  // namespace rurifs
