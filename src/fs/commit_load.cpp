#include "rurifs/fs/commit_load.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/udf/block_placer.hpp"

namespace rurifs {

std::size_t CommitWrites::total() const noexcept { return rewrites + gap_writes + fresh_ranges; }

std::uint32_t changed_list_blocks(std::uint32_t all, std::uint32_t edits,
                                  bool rewrites_lists) noexcept {
  if (edits == 0) {
    return 0;
  }
  return rewrites_lists ? all : std::min(all, (2 * edits) + 1);
}

CommitLoad::CommitLoad(const WriteLimits& limits, const std::map<Ino, NodeLoad>& loads,
                       std::span<const NamespaceChange> changes)
    : limits_(limits),
      loads_(loads),
      space_(std::make_shared<const PlacementSpace>(limits.space)),
      fresh_(limits.space.whole_ranges, limits.space.extendable_ecc_blocks) {
  for (const NamespaceChange& change : changes) {
    for (const EntryEdit& edit : change.edits) {
      if (edit.entry.has_value()) {
        parents_[edit.entry->ino].insert(edit.directory);
      }
    }
  }
  placed_.placer = placer_for({}, false);
}

bool CommitLoad::add(std::span<const Ino> nodes, const NamespaceChange* change) {
  if (is_unlimited()) {
    return true;
  }
  Growth growth = grown_by(nodes, change);
  if (is_full_for(growth)) {
    return false;
  }
  place(growth);
  if (!fits(growth.writes)) {
    return false;
  }
  accept(std::move(growth));
  return true;
}

void CommitLoad::force(std::span<const Ino> nodes, const NamespaceChange* change) {
  if (is_unlimited()) {
    return;
  }
  Growth growth = grown_by(nodes, change);
  place(growth);
  accept(std::move(growth));
}

const CommitWrites& CommitLoad::writes() const noexcept { return writes_; }

// 数えても選ぶものが変わらない（アンマウント）
bool CommitLoad::is_unlimited() const noexcept {
  return limits_.max_writes == std::numeric_limits<std::uint32_t>::max();
}

// 置いてみるまでもなく入らないか。残りの多い変更を調べる時間を抑える。
bool CommitLoad::is_full_for(const Growth& growth) const {
  return writes_.total() >= limits_.max_writes && growth.rewritten.size() > rewritten_.size() &&
         write_order(growth.rewritten, growth.first, limits_.run_ecc_blocks).size() >
             writes_.rewrites;
}

CommitLoad::Growth CommitLoad::grown_by(std::span<const Ino> nodes,
                                        const NamespaceChange* change) const {
  Growth growth{.rewritten = rewritten_,
                .first = first_,
                .items = {},
                .nodes = {},
                .list_edits = {},
                .has_large_list = has_large_list_,
                .placed = {},
                .writes = {}};
  for (const Ino node : nodes) {
    add_node(growth, node);
  }
  if (change != nullptr) {
    for (const EntryEdit& edit : change->edits) {
      add_node(growth, edit.directory);
      add_list(growth, edit.directory);
    }
    if (change->first.has_value()) {
      add_first(growth, *change->first);
    }
  }
  return growth;
}

// `directory` を木に入れる File Entry を、先に書くものにする
void CommitLoad::add_first(Growth& growth, Ino directory) const {
  for (const std::uint64_t ecc : owners_of(directory, growth.rewritten)) {
    growth.first.insert(ecc);
  }
}

void CommitLoad::add_node(Growth& growth, Ino node) const {
  const auto load = loads_.find(node);
  if (load == loads_.end() || nodes_.contains(node) ||
      std::ranges::find(growth.nodes, node) != growth.nodes.end()) {
    return;
  }
  growth.nodes.push_back(node);
  if (load->second.entry_block.has_value()) {
    growth.rewritten.insert(*load->second.entry_block);
  }
  for (const std::uint32_t blocks : load->second.pieces) {
    growth.items.push_back(Item{.blocks = blocks, .node = node});
  }
}

// ディレクトリのエントリを 1 つ変えると増える、内容のブロック
void CommitLoad::add_list(Growth& growth, Ino directory) const {
  const auto known = list_edits_.find(directory);
  std::uint32_t& edits =
      growth.list_edits.try_emplace(directory, known == list_edits_.end() ? 0 : known->second)
          .first->second;
  const std::uint32_t before = list_blocks_after(directory, edits);
  growth.has_large_list = growth.has_large_list || is_large_list(directory);
  ++edits;
  const std::uint32_t added = list_blocks_after(directory, edits) - before;
  if (limits_.rewrites_lists && added != 0) {
    growth.items.push_back(Item{.blocks = added, .node = directory});
    return;
  }
  growth.items.insert(growth.items.end(), added, Item{.blocks = 1, .node = directory});
}

// 変えるエントリが `edits` 個のときに書く、ディレクトリの内容のブロックの数
std::uint32_t CommitLoad::list_blocks_after(Ino directory, std::uint32_t edits) const {
  const auto load = loads_.find(directory);
  return load == loads_.end()
             ? 0
             : changed_list_blocks(load->second.list_blocks, edits, limits_.rewrites_lists);
}

// 書き換える ECC ブロックと隙間の上限が変わらなければ、足した分だけを置く。変われば、初めから
// 置き直す。
void CommitLoad::place(Growth& growth) const {
  const bool is_same = growth.rewritten == rewritten_ && growth.first == first_ &&
                       growth.has_large_list == has_large_list_;
  if (is_same) {
    growth.placed = placed_;
    growth.writes.rewrites = writes_.rewrites;
  } else {
    const std::vector<EccBatch> order =
        write_order(growth.rewritten, growth.first, limits_.run_ecc_blocks);
    growth.writes.rewrites = order.size();
    growth.placed.placer = placer_for(order, growth.has_large_list);
    place_items(growth, items_);
  }
  place_items(growth, growth.items);
  growth.writes.gap_writes = growth.placed.placer.gap_writes();
  growth.writes.fresh_blocks = growth.placed.fresh_blocks;
  growth.writes.fresh_ranges = fresh_.count_for(
      (growth.placed.fresh_blocks + kLogicalBlocksPerEccBlock - 1) / kLogicalBlocksPerEccBlock);
  if (growth.has_large_list) {
    growth.writes.fresh_ranges = std::min<std::size_t>(1, growth.writes.fresh_ranges);
  }
}

void CommitLoad::place_items(Growth& growth, std::span<const Item> items) const {
  if (!limits_.counts_new) {
    return;
  }
  for (const Item& item : items) {
    const std::vector<std::uint64_t> owners = owners_of(item.node, growth.rewritten);
    if (!growth.placed.placer.take(item.blocks, owners).has_value()) {
      growth.placed.fresh_blocks += item.blocks;
    }
  }
}

// `node` に置くものを指す File Entry がある ECC ブロック。まだ File Entry
// が無いノードは、エントリを 持つディレクトリへたどる
std::vector<std::uint64_t> CommitLoad::owners_of(Ino node,
                                                 const std::set<std::uint64_t>& rewritten) const {
  std::vector<std::uint64_t> owners;
  std::vector<Ino> pending{node};
  std::set<Ino> visited;  // 記録していない変更をまとめると、親子が入れ替わって循環することがある
  while (!pending.empty()) {
    const Ino current = pending.back();
    pending.pop_back();
    if (!visited.insert(current).second) {
      continue;
    }
    const auto load = loads_.find(current);
    const std::optional<std::uint64_t> entry =
        load == loads_.end() ? std::nullopt : load->second.entry_block;
    if (entry.has_value()) {
      if (rewritten.contains(*entry)) {
        owners.push_back(*entry);
      }
      continue;
    }
    const auto parents = parents_.find(current);
    if (parents != parents_.end()) {
      pending.insert(pending.end(), parents->second.begin(), parents->second.end());
    }
  }
  return owners;
}

// 内容が、上限まで使った半分空きの ECC ブロックに収まらないか
bool CommitLoad::is_large_list(Ino directory) const {
  const auto load = loads_.find(directory);
  return load != loads_.end() && load->second.list_blocks > std::uint64_t{limits_.max_writes} *
                                                                kLogicalBlocksPerEccBlock / 2;
}

// 大きなディレクトリを変えるときは、半分以上空いた ECC ブロックへの書き込みの数から、全体が空いた
// ECC ブロックに書く 1 つを残す。残さないと、エントリを多く変えたときに、何回もの記録に分かれる。
BlockPlacer CommitLoad::placer_for(std::span<const EccBatch> order, bool has_large_list) const {
  const std::size_t others = has_large_list ? order.size() + 1 : 0;
  const std::uint32_t max_gap_writes =
      limits_.max_writes -
      static_cast<std::uint32_t>(std::min<std::size_t>(others, limits_.max_writes));
  return {order, space_, limits_.run_ecc_blocks, max_gap_writes};
}

void CommitLoad::accept(Growth growth) {
  rewritten_ = std::move(growth.rewritten);
  has_large_list_ = growth.has_large_list;
  first_ = std::move(growth.first);
  items_.insert(items_.end(), growth.items.begin(), growth.items.end());
  nodes_.insert(growth.nodes.begin(), growth.nodes.end());
  for (const auto& [directory, edits] : growth.list_edits) {
    list_edits_.insert_or_assign(directory, edits);
  }
  placed_ = std::move(growth.placed);
  writes_ = growth.writes;
}

// 上限までか、足す前から増えないか
bool CommitLoad::fits(const CommitWrites& after) const noexcept {
  const bool has_room = after.total() <= limits_.max_writes || after.total() <= writes_.total();
  return has_room &&
         (after.fresh_blocks <= kMaxFreshBlocks || after.fresh_blocks <= writes_.fresh_blocks);
}

}  // namespace rurifs
