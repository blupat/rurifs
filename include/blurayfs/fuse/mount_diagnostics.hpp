#ifndef BLURAYFS_FUSE_MOUNT_DIAGNOSTICS_HPP
#define BLURAYFS_FUSE_MOUNT_DIAGNOSTICS_HPP

#include <string>

#include "blurayfs/common/error.hpp"

namespace blurayfs {

[[nodiscard]] std::string describe_mount_failure(const Error& error);

}  // namespace blurayfs

#endif  // BLURAYFS_FUSE_MOUNT_DIAGNOSTICS_HPP
