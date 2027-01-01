#ifndef RURIFS_FS_COMMIT_LOAD_HPP
#define RURIFS_FS_COMMIT_LOAD_HPP

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/udf/block_placer.hpp"

namespace rurifs {

// 1 回の記録で、全体が空いた ECC ブロックに置いてよいブロックの数（16 MiB）
inline constexpr std::uint64_t kMaxFreshBlocks = 8192;

// 1 回の記録の上限と、数えるのに使う空き
struct WriteLimits {
  std::uint32_t max_writes = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t run_ecc_blocks = 1;  // 1 つの WRITE(12) で書く ECC ブロックの数の上限
  PlacementSpace space;
  bool counts_new = false;      // 新しく置くものも数えるか（BD-RE）
  bool rewrites_lists = false;  // ディレクトリの内容の全体を書き直すか
};

// 1 回の記録の WRITE(12) の数。Space Bitmap と LVID は数えない
struct CommitWrites {
  std::size_t rewrites = 0;        // 書き換える File Entry がある ECC ブロック
  std::size_t gap_writes = 0;      // 半分以上空いた ECC ブロック
  std::uint64_t fresh_blocks = 0;  // 全体が空いた ECC ブロックに置くブロックの数
  // それを書く範囲の数の見込み。大きなディレクトリを変えるなら 1 まで
  std::size_t fresh_ranges = 0;

  [[nodiscard]] std::size_t total() const noexcept;
};

[[nodiscard]] std::uint32_t changed_list_blocks(std::uint32_t all, std::uint32_t edits,
                                                bool rewrites_lists) noexcept;

// 選んだ変更を 1 回で記録するときの、WRITE(12) の数を数える。`limits` と `loads` は、この
// オブジェクトより長く生きる必要がある。
class CommitLoad {
 public:
  CommitLoad(const WriteLimits& limits, const std::map<Ino, NodeLoad>& loads,
             std::span<const NamespaceChange> changes);

  // ノードと NamespaceChange を足す。上限を超えるなら足さずに偽を返す
  [[nodiscard]] bool add(std::span<const Ino> nodes, const NamespaceChange* change);
  // 上限を超えても足す
  void force(std::span<const Ino> nodes, const NamespaceChange* change);
  [[nodiscard]] const CommitWrites& writes() const noexcept;

 private:
  // 続けて置く `blocks` ブロック。`node` の File Entry か、それが指すもの
  struct Item {
    std::uint32_t blocks = 0;
    Ino node = 0;
  };

  struct Placed {
    BlockPlacer placer;
    std::uint64_t fresh_blocks = 0;
  };

  // 足した後の状態
  struct Growth {
    std::set<std::uint64_t> rewritten;
    std::set<std::uint64_t> first;
    std::vector<Item> items;
    std::vector<Ino> nodes;
    std::map<Ino, std::uint32_t> list_edits;
    bool has_large_list = false;
    Placed placed;
    CommitWrites writes;
  };

  [[nodiscard]] bool is_unlimited() const noexcept;
  [[nodiscard]] bool is_full_for(const Growth& growth) const;
  [[nodiscard]] Growth grown_by(std::span<const Ino> nodes, const NamespaceChange* change) const;
  void add_node(Growth& growth, Ino node) const;
  void add_list(Growth& growth, Ino directory) const;
  [[nodiscard]] bool is_large_list(Ino directory) const;
  void add_first(Growth& growth, Ino directory) const;
  void place(Growth& growth) const;
  void place_items(Growth& growth, std::span<const Item> items) const;
  void accept(Growth growth);
  [[nodiscard]] std::uint32_t list_blocks_after(Ino directory, std::uint32_t edits) const;
  [[nodiscard]] std::vector<std::uint64_t> owners_of(
      Ino node, const std::set<std::uint64_t>& rewritten) const;
  [[nodiscard]] BlockPlacer placer_for(std::span<const EccBatch> order, bool has_large_list) const;
  [[nodiscard]] bool fits(const CommitWrites& after) const noexcept;

  const WriteLimits& limits_;
  const std::map<Ino, NodeLoad>& loads_;
  std::shared_ptr<const PlacementSpace> space_;
  FreshRanges fresh_;
  std::map<Ino, std::set<Ino>> parents_;  // エントリを持つディレクトリ
  std::set<Ino> nodes_;
  std::map<Ino, std::uint32_t> list_edits_;  // ディレクトリごとの、変えるエントリの数
  bool has_large_list_ = false;              // 内容が隙間に収まらないディレクトリを変えるか
  std::set<std::uint64_t> rewritten_;
  std::set<std::uint64_t> first_;
  std::vector<Item> items_;
  Placed placed_;
  CommitWrites writes_;
};

}  // namespace rurifs

#endif  // RURIFS_FS_COMMIT_LOAD_HPP
