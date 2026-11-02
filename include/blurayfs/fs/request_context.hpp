#ifndef BLURAYFS_FS_REQUEST_CONTEXT_HPP
#define BLURAYFS_FS_REQUEST_CONTEXT_HPP

#include <cstdint>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/fs/attr_policy.hpp"

namespace blurayfs {

struct RequestContext {
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  bool has_cap_sys_admin = false;

  const AttrPolicy& attr_policy;
  Statistics& stats;
  Logger& log;
};

}  // namespace blurayfs

#endif  // BLURAYFS_FS_REQUEST_CONTEXT_HPP
