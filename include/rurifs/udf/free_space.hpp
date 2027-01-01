#ifndef RURIFS_UDF_FREE_SPACE_HPP
#define RURIFS_UDF_FREE_SPACE_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/udf/partition_mapper.hpp"

namespace rurifs {

// partition の中のブロックと物理 LBA の対応の 1 区間
struct FreeSpaceSpan {
  std::uint32_t first_block = 0;
  std::uint32_t block_count = 0;
  Lba first_lba = 0;
};

enum class AllocationDirection : std::uint8_t { kForward, kBackward };

// 割り当てを探す範囲 (partition の中のブロック番号。end_block は含まない) と向き
struct AllocationWindow {
  std::uint32_t first_block = 0;
  std::uint32_t end_block = 0;
  AllocationDirection direction = AllocationDirection::kForward;
  bool includes_avoided = false;  // 後に回すと決めたブロックも割り当てるか
};

// Physical Partition の中の、連続して割り当てた ECC ブロック
struct DataRun {
  std::uint32_t first_block = 0;
  std::uint32_t ecc_blocks = 0;
};

// 使っている（1 ブロックでも使用中の）ECC ブロックの数と、その中の空いているブロックの数
struct GapUsage {
  std::uint64_t used_ecc_blocks = 0;
  std::uint64_t free_blocks = 0;
};

// 一部だけが空いた ECC ブロック。free_mask は最下位のビットが first_block で、1 が空き
struct PartialEccBlock {
  std::uint32_t first_block = 0;
  std::uint32_t free_mask = 0;
};

inline constexpr std::uint32_t kAllBlocksFree = 0xFFFFFFFF;

// 写せる、32 ブロック分の空きのビット（1 が空き）
class BlockBits {
 public:
  BlockBits() noexcept = default;
  BlockBits(const BlockBits& other) noexcept : bits_(other.load()) {}
  BlockBits& operator=(const BlockBits& other) = delete;
  BlockBits(BlockBits&& other) noexcept : bits_(other.load()) {}
  BlockBits& operator=(BlockBits&& other) = delete;
  ~BlockBits() = default;

  [[nodiscard]] std::uint32_t load() const noexcept { return bits_.load(); }
  void set(std::uint32_t mask) noexcept { bits_.fetch_or(mask); }
  [[nodiscard]] std::uint32_t take(std::uint32_t mask) noexcept {
    return bits_.fetch_and(~mask) & mask;
  }

 private:
  std::atomic<std::uint32_t> bits_{0};
};

[[nodiscard]] std::optional<std::uint64_t> take_blocks(std::span<BlockBits> words,
                                                       std::uint64_t first_block,
                                                       std::uint64_t block_count) noexcept;

class FreeSpaceMap {
 public:
  FreeSpaceMap(std::span<const std::byte> bitmap, std::uint32_t block_count,
               std::vector<FreeSpaceSpan> spans);

  [[nodiscard]] std::uint64_t free_ecc_blocks() const noexcept;
  [[nodiscard]] std::uint32_t free_mask(std::uint32_t first_block) const noexcept;
  [[nodiscard]] std::uint64_t free_blocks() const noexcept;
  [[nodiscard]] std::uint32_t block_count() const noexcept;
  [[nodiscard]] GapUsage gap_usage() const;
  [[nodiscard]] bool has_many_gaps() const;
  // 区間に全体が入る ECC ブロックのすべて
  [[nodiscard]] std::vector<PartialEccBlock> ecc_blocks() const;
  [[nodiscard]] std::vector<PartialEccBlock> half_free_ecc_blocks() const;
  [[nodiscard]] std::optional<std::uint32_t> allocate(std::uint32_t ecc_blocks,
                                                      std::uint32_t alignment_blocks,
                                                      const AllocationWindow& window);
  [[nodiscard]] std::uint32_t allocate_scattered(std::uint32_t ecc_blocks,
                                                 const AllocationWindow& window,
                                                 std::vector<DataRun>& runs);
  void release(std::uint32_t first_block, std::uint32_t block_count);
  void mark_used(std::uint32_t first_block, std::uint32_t block_count) noexcept;
  void avoid(std::uint32_t first_block, std::uint32_t block_count) noexcept;
  [[nodiscard]] bool is_avoided(std::uint32_t first_block,
                                std::uint32_t block_count) const noexcept;
  void append_span(const FreeSpaceSpan& span);
  [[nodiscard]] std::optional<Lba> lba_of(std::uint32_t block) const noexcept;
  [[nodiscard]] std::vector<std::byte> to_bitmap() const;
  [[nodiscard]] std::span<const FreeSpaceSpan> spans() const noexcept;

 private:
  [[nodiscard]] static std::uint64_t first_ecc_block_in(const FreeSpaceSpan& span) noexcept;
  [[nodiscard]] std::optional<std::uint64_t> first_used_block(
      std::uint64_t first_block, std::uint64_t block_count) const noexcept;
  [[nodiscard]] static bool is_placeable(std::uint64_t start, std::uint64_t wanted,
                                         std::uint64_t alignment,
                                         const AllocationWindow& window) noexcept;
  [[nodiscard]] std::uint64_t positions_in(const FreeSpaceSpan& span,
                                           std::uint64_t wanted) const noexcept;
  [[nodiscard]] std::optional<std::uint64_t> take_if_free(std::uint64_t start, std::uint64_t wanted,
                                                          bool includes_avoided) noexcept;
  [[nodiscard]] std::optional<std::uint64_t> take_in_span(const FreeSpaceSpan& span,
                                                          std::uint64_t wanted,
                                                          std::uint64_t alignment,
                                                          const AllocationWindow& window) noexcept;
  [[nodiscard]] std::uint32_t take_scattered_in_span(const FreeSpaceSpan& span,
                                                     std::uint32_t ecc_blocks,
                                                     const AllocationWindow& window,
                                                     std::vector<DataRun>& runs);

  std::vector<BlockBits> words_;
  std::vector<BlockBits> avoided_;
  std::uint32_t block_count_ = 0;
  std::vector<FreeSpaceSpan> spans_;
};

// Metadata File の区間の列から、割付け済みの区間を FreeSpaceSpan の列にする
[[nodiscard]] std::vector<FreeSpaceSpan> spans_of(
    std::span<const MetadataPartition::PhysicalRun> runs);

enum class MetadataEntry : std::uint8_t { kMetadataFile, kMirror };

struct FreeSpace {
  FreeSpaceMap physical;
  FreeSpaceMap metadata;
  std::uint32_t metadata_alignment_blocks = 0;
  // Metadata Bitmap の Space Bitmap Descriptor を置いた最初のエクステントの物理 LBA とブロック数
  Lba metadata_bitmap_lba = 0;
  std::uint32_t metadata_bitmap_blocks = 0;
  MetadataEntry metadata_source = MetadataEntry::kMetadataFile;
  bool should_rebuild_metadata_copy = false;
  Lba metadata_last_lba = 0;
};

// Metadata File のエクステントと Physical Partition の位置から、追記型（BD-R）の FreeSpace を作る。
// どのブロックも使用中で、位置の対応だけを持つ
[[nodiscard]] FreeSpace write_once_free_space_of(
    std::span<const MetadataPartition::PhysicalRun> metadata_runs, Lba partition_start,
    std::uint32_t partition_blocks);

// 割り付け済みの最後のエクステントの、最後のブロックの物理 LBA
[[nodiscard]] std::optional<Lba> metadata_last_lba_of(
    std::span<const MetadataPartition::PhysicalRun> metadata_runs) noexcept;

// 続けて空いた `blocks` ブロックの、最初の位置（0〜31）
[[nodiscard]] std::optional<std::uint32_t> first_free_run(std::uint32_t free_mask,
                                                          std::uint32_t blocks) noexcept;

// ECC ブロックの番号の集合を書くときの、書き込みの塊の数
[[nodiscard]] std::size_t rewrite_runs(const std::set<std::uint64_t>& ecc_blocks,
                                       std::uint32_t run_ecc_blocks) noexcept;

}  // namespace rurifs

#endif  // RURIFS_UDF_FREE_SPACE_HPP
