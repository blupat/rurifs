#ifndef RURIFS_UDF_RECLAIM_CANDIDATES_HPP
#define RURIFS_UDF_RECLAIM_CANDIDATES_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/udf/block_set.hpp"
#include "rurifs/udf/free_space.hpp"

namespace rurifs {

// Physical Partition と Metadata Partition のブロックの範囲
struct BlockCandidates {
  std::vector<BlockRange> physical;
  std::vector<BlockRange> metadata;

  [[nodiscard]] bool empty() const noexcept;

  friend bool operator==(const BlockCandidates&, const BlockCandidates&) = default;
};

class CandidateSet {
 public:
  void add(const BlockCandidates& blocks);
  void remove(const BlockCandidates& blocks);
  [[nodiscard]] BlockCandidates blocks() const;

 private:
  BlockSet physical_;
  BlockSet metadata_;
};

// 書くビット列で変わるブロック
struct BitmapChange {
  std::vector<BlockRange> used;   // 空きから使用中になる
  std::vector<BlockRange> freed;  // 使用中から空きになる
};

class RecordedBitmap {
 public:
  explicit RecordedBitmap(const FreeSpaceMap& map);

  [[nodiscard]] BitmapChange compare(std::span<const std::byte> bitmap,
                                     const BlockRange& range) const;
  void assign(std::span<const std::byte> bitmap, const BlockRange& range);

 private:
  [[nodiscard]] bool is_free(std::uint32_t block) const noexcept;

  std::vector<std::byte> bitmap_;
  std::uint32_t block_count_;
};

class ReferenceFilter {
 public:
  ReferenceFilter(const BlockCandidates& candidates, PartitionRef physical, PartitionRef metadata);

  void mark(const LogicalBlockAddress& first, std::uint32_t block_count);
  [[nodiscard]] BlockCandidates unreferenced() const;

 private:
  CandidateSet candidates_;
  PartitionRef physical_;
  PartitionRef metadata_;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_RECLAIM_CANDIDATES_HPP
