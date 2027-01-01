#ifndef RURIFS_FS_FLUSH_PLAN_HPP
#define RURIFS_FS_FLUSH_PLAN_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/extent_edit.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/metadata_committer.hpp"

namespace rurifs {

// 1 回の記録で、メタデータを書く WRITE(12) の数の上限の既定値
inline constexpr std::uint32_t kMaxCommitWrites = 8;

enum class FlushTrigger : std::uint8_t {
  kInterval,
  kDirtyLimit,
  kFreeEdits,  // 空きのため。dirty を持たないノードの編集だけを記録する
  kFreeAll,    // 空きのため。dirty も書く
  kUnmount,
};

// 空きのために要る書き出し
enum class SpaceNeed : std::uint8_t {
  kNone,
  kEdits,
  kAll,
};

// 書き出す 1 範囲。offset は 64 KiB の倍数。length は 64 KiB の倍数か、論理的なサイズで切った端数
struct FlushRange {
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

// ディスクに書いた 1 区間（Physical Partition の中のブロック）
struct DataPlacement {
  std::uint64_t file_offset = 0;
  std::uint64_t length = 0;
  std::uint32_t first_block = 0;
  // kNotRecorded は、同じ ECC ブロックへ移した、まだ書いていない予約
  ExtentKind kind = ExtentKind::kRecorded;
};

// 相乗りさせる端数 1 つの置き場所
struct TailSlot {
  std::size_t tail = 0;
  std::size_t ecc_block = 0;
  std::uint32_t block_offset = 0;
};

// 書き出す範囲のうち、新しく割り当てて書く部分か、予約へ書く部分（first_block があるもの）
struct PlannedRange {
  FlushRange range;
  std::optional<std::uint32_t> first_block;
  // 範囲の 64 KiB の区切りの中の、まだ書いていない予約（昇順）
  std::vector<ByteRange> kept;
};

// 1 ファイルの書き出しの計画。書く範囲と、相乗りさせる端数
struct FilePlan {
  std::vector<PlannedRange> ranges;
  std::optional<FlushRange> tail;
  // 新しく割り当てて書く 64 KiB の区切りのうち、割り当て済みの領域が載るものの番号（昇順）
  std::vector<std::uint64_t> moving;
};

// 新しく割り当てる ECC ブロックの数を数える
class EccDemand {
 public:
  void add_blocks(std::uint64_t ecc_blocks) noexcept;
  void add_tail(std::uint64_t length) noexcept;
  void add(const FilePlan& plan) noexcept;
  void add(const EccDemand& other) noexcept;
  void remove(const EccDemand& other) noexcept;
  [[nodiscard]] std::uint64_t ecc_blocks() const noexcept;
  [[nodiscard]] std::uint64_t tails() const noexcept;

 private:
  std::uint64_t blocks_ = 0;
  // 端数の論理ブロックの数（1〜32）ごとの個数
  std::array<std::uint32_t, kLogicalBlocksPerEccBlock + 1> tails_{};
};

[[nodiscard]] FilePlan plan_file(const Node& node, std::span<const ByteRange> dirty,
                                 std::uint64_t dirty_end, const DataArea& area, bool packs_tails,
                                 std::uint32_t max_extents);

[[nodiscard]] std::vector<PlannedRange> split_reserved(std::span<const FlushRange> ranges,
                                                       std::span<const FileExtent> extents,
                                                       const DataArea& area);
[[nodiscard]] FilePlan leading_part(const FilePlan& plan, std::uint64_t ecc_blocks,
                                    std::span<const std::uint64_t> required);
// 予約へ書く範囲のうち、番号を `moved` で指したものを、新しく割り当てる範囲に替える
[[nodiscard]] FilePlan move_reserved(const FilePlan& plan, const std::set<std::size_t>& moved);
[[nodiscard]] std::vector<DataPlacement> place_range(const PlannedRange& planned,
                                                     std::span<const DataRun> runs);
[[nodiscard]] std::vector<ByteRange> kept_within(std::span<const ByteRange> kept,
                                                 std::uint64_t begin, std::uint64_t end);
[[nodiscard]] bool has_reservation(std::span<const FileExtent> extents, std::uint64_t begin,
                                   std::uint64_t end) noexcept;
[[nodiscard]] std::vector<FlushRange> flush_ranges(std::span<const ByteRange> dirty,
                                                   std::uint64_t node_size,
                                                   std::uint64_t logical_size, bool is_embedded);
[[nodiscard]] std::vector<FileExtent> replace_extents(std::span<const FileExtent> extents,
                                                      std::span<const DataPlacement> placement,
                                                      PartitionRef physical,
                                                      std::uint64_t file_size);
[[nodiscard]] bool is_tail(const FlushRange& range) noexcept;

inline constexpr std::uint64_t kMaxExtentLength = 0x3FFFF800;

void append_split(const FileExtent& extent, std::vector<FileExtent>& extents);

[[nodiscard]] std::uint64_t st_blocks_of(std::span<const FileExtent> extents) noexcept;

[[nodiscard]] std::optional<FlushRange> take_tail(std::vector<FlushRange>& ranges);
[[nodiscard]] std::vector<TailSlot> pack_tails(std::span<const std::uint64_t> tail_lengths);

}  // namespace rurifs

#endif  // RURIFS_FS_FLUSH_PLAN_HPP
