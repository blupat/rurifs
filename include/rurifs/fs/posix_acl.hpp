#ifndef RURIFS_FS_POSIX_ACL_HPP
#define RURIFS_FS_POSIX_ACL_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/common/result.hpp"

namespace rurifs {

inline constexpr std::string_view kAccessAclName = "system.posix_acl_access";
inline constexpr std::string_view kDefaultAclName = "system.posix_acl_default";

inline constexpr std::uint16_t kAclUserObj = 0x01;
inline constexpr std::uint16_t kAclUser = 0x02;
inline constexpr std::uint16_t kAclGroupObj = 0x04;
inline constexpr std::uint16_t kAclGroup = 0x08;
inline constexpr std::uint16_t kAclMask = 0x10;
inline constexpr std::uint16_t kAclOther = 0x20;

struct AclEntry {
  std::uint16_t tag = 0;
  std::uint16_t permissions = 0;
  std::uint32_t id = 0;

  friend bool operator==(const AclEntry&, const AclEntry&) = default;
};

[[nodiscard]] Result<std::vector<AclEntry>> parse_acl(std::span<const std::byte> value);
[[nodiscard]] std::vector<std::byte> encode_acl(std::span<const AclEntry> entries);
[[nodiscard]] bool is_mode_equivalent(std::span<const AclEntry> entries) noexcept;
[[nodiscard]] std::uint32_t permission_bits_of(std::span<const AclEntry> entries) noexcept;
[[nodiscard]] std::vector<AclEntry> with_permission_bits(std::span<const AclEntry> entries,
                                                         std::uint32_t mode);
[[nodiscard]] std::vector<AclEntry> inherited_acl(std::span<const AclEntry> defaults,
                                                  std::uint32_t& mode);

}  // namespace rurifs

#endif  // RURIFS_FS_POSIX_ACL_HPP
