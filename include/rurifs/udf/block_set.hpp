#ifndef RURIFS_UDF_BLOCK_SET_HPP
#define RURIFS_UDF_BLOCK_SET_HPP

#include <cstdint>
#include <map>
#include <vector>

namespace rurifs {

// partition の中のブロックの範囲
struct BlockRange {
  std::uint32_t first_block = 0;
  std::uint32_t block_count = 0;

  friend bool operator==(const BlockRange&, const BlockRange&) = default;
};

class BlockSet {
 public:
  void add(const BlockRange& range);
  void remove(const BlockRange& range);
  [[nodiscard]] std::vector<BlockRange> ranges() const;

 private:
  std::map<std::uint32_t, std::uint32_t> ends_;  // 範囲の先頭から、終わり（含まない）
};

}  // namespace rurifs

#endif  // RURIFS_UDF_BLOCK_SET_HPP
