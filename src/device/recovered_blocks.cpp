#include "rurifs/device/recovered_blocks.hpp"

#include <algorithm>
#include <utility>

namespace rurifs {

void RecoveredBlocks::put(Lba lba, std::vector<std::byte> image) {
  forget(lba, kLogicalBlocksPerEccBlock);
  blocks_.push_back(RecoveredBlock{.lba = lba, .image = std::move(image)});
}

void RecoveredBlocks::forget(Lba first, std::uint64_t block_count) {
  std::erase_if(blocks_, [first, block_count](const RecoveredBlock& block) {
    return block.lba >= first && block.lba < first + block_count;
  });
}

void RecoveredBlocks::clear() noexcept { blocks_.clear(); }

bool RecoveredBlocks::empty() const noexcept { return blocks_.empty(); }

const std::vector<RecoveredBlock>& RecoveredBlocks::in_order() const noexcept { return blocks_; }

std::span<const std::byte> RecoveredBlocks::part_at(Lba lba, Lba end) const {
  const Lba ecc_lba = lba - (lba % kLogicalBlocksPerEccBlock);
  const auto found = std::ranges::find(blocks_, ecc_lba, &RecoveredBlock::lba);
  if (found == blocks_.end()) {
    return {};
  }
  const Lba stop = std::min<Lba>(end, ecc_lba + kLogicalBlocksPerEccBlock);
  return std::span{found->image}.subspan((lba - ecc_lba) * kLogicalBlockSize,
                                         (stop - lba) * kLogicalBlockSize);
}

Lba RecoveredBlocks::next_from(Lba lba, Lba end) const {
  Lba next = end;
  for (const RecoveredBlock& block : blocks_) {
    if (block.lba > lba) {
      next = std::min(next, block.lba);
    }
  }
  return next;
}

}  // namespace rurifs
