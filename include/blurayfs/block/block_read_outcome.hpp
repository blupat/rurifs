#ifndef BLURAYFS_BLOCK_BLOCK_READ_OUTCOME_HPP
#define BLURAYFS_BLOCK_BLOCK_READ_OUTCOME_HPP

#include <cstddef>

namespace blurayfs {

class BlockReadOutcome {
 public:
  [[nodiscard]] static BlockReadOutcome recorded(std::size_t transferred) noexcept {
    return BlockReadOutcome{false, transferred};
  }

  [[nodiscard]] static BlockReadOutcome unrecorded() noexcept { return BlockReadOutcome{true, 0}; }

  [[nodiscard]] bool is_unrecorded() const noexcept { return unrecorded_; }

  [[nodiscard]] std::size_t transferred() const noexcept { return transferred_; }

 private:
  BlockReadOutcome(bool unrecorded, std::size_t transferred) noexcept
      : unrecorded_(unrecorded), transferred_(transferred) {}

  bool unrecorded_;
  std::size_t transferred_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_BLOCK_BLOCK_READ_OUTCOME_HPP
