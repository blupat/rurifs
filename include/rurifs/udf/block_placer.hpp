#ifndef RURIFS_UDF_BLOCK_PLACER_HPP
#define RURIFS_UDF_BLOCK_PLACER_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "rurifs/udf/free_space.hpp"

namespace rurifs {

// ECC ブロックは、番号（物理 LBA ÷ 32）で表す。

// 1 つの WRITE(12) で書く、番号が続く ECC ブロック
using EccBatch = std::vector<std::uint64_t>;

// 書き換える ECC ブロックを、書く順番に並べる。`first` にあるものをすべて先にする
[[nodiscard]] std::vector<EccBatch> write_order(const std::set<std::uint64_t>& rewritten,
                                                const std::set<std::uint64_t>& first,
                                                std::uint32_t run_ecc_blocks);

// 新しいメタデータの置き場所を選ぶのに使う空きのコピー
struct PlacementSpace {
  // 1 ブロックでも空いた ECC ブロック
  std::map<std::uint64_t, PartialEccBlock> rewritable;
  // 半分以上空いた ECC ブロック（空きの多い順）
  std::vector<std::pair<std::uint64_t, PartialEccBlock>> gaps;
  std::map<std::uint64_t, std::size_t> gap_positions;  // 番号から、gaps の中の位置
  // 全体が空いた ECC ブロックの、続く範囲の長さ（番号の昇順）
  std::vector<std::uint64_t> whole_ranges;
  std::vector<std::uint32_t> whole_starts;  // その範囲ごとの、先頭のブロック番号
  // 空きを残したまま Metadata File を伸ばしてよい ECC ブロックの数
  std::uint64_t extendable_ecc_blocks = 0;

  void add_gap(std::uint64_t ecc, const PartialEccBlock& block);
};

// 全体が空いた ECC ブロックのうち、前から使ってよい範囲の数
inline constexpr std::size_t kMaxFreshRanges = 8;

// 全体が空いた ECC ブロックの使い方
enum class FreshSource : std::uint8_t {
  kFront,      // 番号の小さいほうから
  kLongest,    // 長い範囲から
  kExtension,  // Metadata File を伸ばした、続いた場所
};

// 全体が空いた ECC ブロックの続く範囲から、使い方と、書く範囲の数を求める
class FreshRanges {
 public:
  FreshRanges() = default;
  FreshRanges(std::span<const std::uint64_t> lengths, std::uint64_t extendable_ecc_blocks);

  [[nodiscard]] FreshSource source_for(std::uint64_t ecc_blocks) const;
  [[nodiscard]] std::size_t count_for(std::uint64_t ecc_blocks) const;
  // 長い順の、`lengths` の中の位置
  [[nodiscard]] std::vector<std::size_t> longest_first() const;

 private:
  [[nodiscard]] static std::size_t ranges_in(std::span<const std::uint64_t> totals,
                                             std::uint64_t ecc_blocks);

  std::vector<std::uint64_t> lengths_;
  std::vector<std::uint64_t> front_totals_;    // 前からの長さの累計
  std::vector<std::uint64_t> longest_totals_;  // 長い順の長さの累計
  std::uint64_t extendable_ecc_blocks_ = 0;
};

// 置き場所 1 つ。first_block は Metadata Partition の中のブロック番号
struct PlacedSpot {
  std::uint64_t ecc = 0;
  std::uint32_t ecc_first_block = 0;
  std::uint32_t first_block = 0;
  std::uint32_t free_mask = 0;  // 置く前の空き
};

// 新しいメタデータを、使っている ECC ブロックの空いたブロックに置く場所を選ぶ。それを指す
// File Entry より後に書く ECC ブロックは選ばない。
class BlockPlacer {
 public:
  BlockPlacer() = default;
  BlockPlacer(std::span<const EccBatch> order, std::shared_ptr<const PlacementSpace> space,
              std::uint32_t run_ecc_blocks, std::uint32_t max_gap_writes);

  // `owners` は、置くものを指す File Entry がある ECC ブロック（無ければ空）。置ける場所が無ければ
  // 値を返さない
  [[nodiscard]] std::optional<PlacedSpot> take(std::uint32_t blocks,
                                               std::span<const std::uint64_t> owners);
  // 読めなかった ECC ブロックを使わない
  void reject(std::uint64_t ecc);
  [[nodiscard]] std::size_t gap_writes() const noexcept;
  [[nodiscard]] bool is_rewritten(std::uint64_t ecc) const;

 private:
  struct Candidate {
    std::uint64_t ecc = 0;
    std::size_t batch = 0;
    PartialEccBlock block;
  };

  // 使ってよい、書き換える ECC ブロック。`before` より前のまとまりのすべてと、`same`
  struct Reach {
    std::size_t before = 0;
    std::optional<std::uint64_t> same;
  };

  [[nodiscard]] Reach reach_of(std::span<const std::uint64_t> owners) const;
  [[nodiscard]] std::optional<PlacedSpot> take_same(std::uint32_t blocks, const Reach& reach);
  [[nodiscard]] std::optional<PlacedSpot> take_before(std::uint32_t blocks, const Reach& reach);
  [[nodiscard]] std::optional<PlacedSpot> take_gap(std::uint32_t blocks);
  [[nodiscard]] std::optional<PlacedSpot> take_used_gap(std::uint32_t blocks);
  [[nodiscard]] std::optional<PlacedSpot> take_new_gap(std::uint32_t blocks);
  [[nodiscard]] std::optional<PlacedSpot> open_gap(std::size_t position, std::uint32_t blocks);
  [[nodiscard]] std::set<std::size_t> joining_gaps() const;
  [[nodiscard]] static std::optional<PlacedSpot> take_from(Candidate& candidate,
                                                           std::uint32_t blocks);

  std::shared_ptr<const PlacementSpace> space_ = std::make_shared<const PlacementSpace>();
  std::map<std::uint64_t, std::size_t> batches_;
  std::size_t batch_count_ = 0;
  std::vector<Candidate> rewritten_;                // 書く順番
  std::map<std::uint64_t, std::size_t> positions_;  // rewritten_ の中の位置
  std::size_t first_open_ = 0;                      // rewritten_ の、これより前はすべて埋まっている
  std::vector<Candidate> open_gaps_;                // 置いた、半分以上空いた ECC ブロック
  std::set<std::uint64_t> used_gaps_;               // その番号
  std::set<std::uint64_t> rejected_;
  bool has_open_gap_ = true;  // 1 ブロックも置けないと分かるまで真
  std::uint32_t run_ecc_blocks_ = 1;
  std::uint32_t max_gap_writes_ = 0;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_BLOCK_PLACER_HPP
