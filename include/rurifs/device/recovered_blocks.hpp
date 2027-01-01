#ifndef RURIFS_DEVICE_RECOVERED_BLOCKS_HPP
#define RURIFS_DEVICE_RECOVERED_BLOCKS_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"

namespace rurifs {

struct RecoveredBlock {
  Lba lba = 0;
  std::vector<std::byte> image;
};

class RecoveredBlocks {
 public:
  void put(Lba lba, std::vector<std::byte> image);
  void forget(Lba first, std::uint64_t block_count);
  void clear() noexcept;
  [[nodiscard]] bool empty() const noexcept;
  [[nodiscard]] const std::vector<RecoveredBlock>& in_order() const noexcept;
  [[nodiscard]] std::span<const std::byte> part_at(Lba lba, Lba end) const;
  [[nodiscard]] Lba next_from(Lba lba, Lba end) const;

 private:
  std::vector<RecoveredBlock> blocks_;
};

}  // namespace rurifs

#endif  // RURIFS_DEVICE_RECOVERED_BLOCKS_HPP
