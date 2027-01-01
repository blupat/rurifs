#ifndef RURIFS_FUSE_ERRNO_MAP_HPP
#define RURIFS_FUSE_ERRNO_MAP_HPP

#include "rurifs/common/error.hpp"

namespace rurifs {

[[nodiscard]] int to_errno(ErrorCode code) noexcept;

}  // namespace rurifs

#endif  // RURIFS_FUSE_ERRNO_MAP_HPP
