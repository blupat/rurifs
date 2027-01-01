#ifndef RURIFS_FUSE_MOUNT_DIAGNOSTICS_HPP
#define RURIFS_FUSE_MOUNT_DIAGNOSTICS_HPP

#include <string>

#include "rurifs/common/error.hpp"

namespace rurifs {

[[nodiscard]] std::string describe_mount_failure(const Error& error);

}  // namespace rurifs

#endif  // RURIFS_FUSE_MOUNT_DIAGNOSTICS_HPP
