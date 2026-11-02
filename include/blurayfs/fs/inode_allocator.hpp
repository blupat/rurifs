#ifndef BLURAYFS_FS_INODE_ALLOCATOR_HPP
#define BLURAYFS_FS_INODE_ALLOCATOR_HPP

#include <cstdint>

#include "blurayfs/common/types.hpp"

namespace blurayfs {

class InodeAllocator {
 public:
  explicit InodeAllocator(const LogicalBlockAddress& root_addr) noexcept : root_addr_(root_addr) {}

  [[nodiscard]] Ino from_icb(const LogicalBlockAddress& addr) const noexcept {
    if (addr == root_addr_) {
      return kRootIno;
    }
    const Ino raw = (static_cast<Ino>(addr.partition_reference_number) << 32) |
                    static_cast<Ino>(addr.logical_block_number);
    return raw + 2;
  }

 private:
  LogicalBlockAddress root_addr_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_FS_INODE_ALLOCATOR_HPP
