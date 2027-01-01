#ifndef RURIFS_FS_ATTR_POLICY_HPP
#define RURIFS_FS_ATTR_POLICY_HPP

#include <cstdint>
#include <optional>

#include "rurifs/fs/metadata_tree.hpp"

namespace rurifs {

struct AttrPolicy {
  static constexpr std::uint32_t kUnsetId = kUnsetOwnerId;

  std::optional<std::uint32_t> force_uid;
  std::optional<std::uint32_t> force_gid;
  std::uint32_t fallback_uid = 0;
  std::uint32_t fallback_gid = 0;
  std::uint32_t file_mask = 0;
  std::uint32_t dir_mask = 0;

  [[nodiscard]] InodeAttr apply(InodeAttr attr) const noexcept;
};

}  // namespace rurifs

#endif  // RURIFS_FS_ATTR_POLICY_HPP
