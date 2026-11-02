#ifndef BLURAYFS_FUSE_ERRNO_MAP_HPP
#define BLURAYFS_FUSE_ERRNO_MAP_HPP

#include "blurayfs/common/error.hpp"

namespace blurayfs {

[[nodiscard]] int to_errno(ErrorCode code) noexcept;

}  // namespace blurayfs

#endif  // BLURAYFS_FUSE_ERRNO_MAP_HPP
