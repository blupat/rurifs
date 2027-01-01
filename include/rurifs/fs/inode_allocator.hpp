#ifndef RURIFS_FS_INODE_ALLOCATOR_HPP
#define RURIFS_FS_INODE_ALLOCATOR_HPP

#include <algorithm>
#include <cstdint>
#include <unordered_set>

#include "rurifs/common/types.hpp"

namespace rurifs {

enum class UniqueIdIssue : std::uint8_t { kNone, kZero, kDuplicate, kOutOfRange };

struct InodeAssignment {
  Ino ino = 0;
  UniqueIdIssue issue = UniqueIdIssue::kNone;
};

class InodeAllocator {
 public:
  [[nodiscard]] InodeAssignment assign(std::uint64_t unique_id) {
    max_unique_id_ = std::max(max_unique_id_, unique_id);
    const UniqueIdIssue issue = issue_of(unique_id, used_.contains(unique_id));
    if (issue != UniqueIdIssue::kNone) {
      const Ino substitute = kSubstituteBit | substitute_count_;
      ++substitute_count_;
      return InodeAssignment{.ino = substitute, .issue = issue};
    }
    used_.insert(unique_id);
    return InodeAssignment{.ino = ino_of(unique_id), .issue = UniqueIdIssue::kNone};
  }

  [[nodiscard]] std::uint64_t max_unique_id() const noexcept { return max_unique_id_; }

  [[nodiscard]] static std::uint64_t unique_id_of(Ino ino) noexcept {
    if (ino == kRootIno) {
      return 0;
    }
    return ino - 2;
  }

  [[nodiscard]] static Ino ino_of(std::uint64_t unique_id) noexcept { return unique_id + 2; }

 private:
  [[nodiscard]] static UniqueIdIssue issue_of(std::uint64_t unique_id, bool is_used) noexcept {
    if (unique_id == 0) {
      return UniqueIdIssue::kZero;
    }
    if (unique_id >= kSubstituteBit - 2) {
      return UniqueIdIssue::kOutOfRange;
    }
    if (is_used) {
      return UniqueIdIssue::kDuplicate;
    }
    return UniqueIdIssue::kNone;
  }

  std::unordered_set<std::uint64_t> used_;
  std::uint64_t max_unique_id_ = 0;
  std::uint64_t substitute_count_ = 0;
};

}  // namespace rurifs

#endif  // RURIFS_FS_INODE_ALLOCATOR_HPP
