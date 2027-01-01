#ifndef RURIFS_FS_REQUEST_CONTEXT_HPP
#define RURIFS_FS_REQUEST_CONTEXT_HPP

#include <cstdint>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/fs/attr_policy.hpp"

namespace rurifs {

struct RequestContext {
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  bool has_cap_sys_admin = false;

  const AttrPolicy& attr_policy;
  Statistics& stats;
  Logger& log;
};

}  // namespace rurifs

#endif  // RURIFS_FS_REQUEST_CONTEXT_HPP
