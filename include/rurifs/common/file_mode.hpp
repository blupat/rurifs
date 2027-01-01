#ifndef RURIFS_COMMON_FILE_MODE_HPP
#define RURIFS_COMMON_FILE_MODE_HPP

#include <cstdint>

#include "rurifs/common/types.hpp"

namespace rurifs {

// Permissions のビット位置。
inline constexpr std::uint32_t kUdfPermissionOwnerDelete = 0x4000;
inline constexpr std::uint32_t kUdfPermissionOwnerChangeAttribute = 0x2000;
inline constexpr std::uint32_t kUdfPermissionOwnerRead = 0x1000;
inline constexpr std::uint32_t kUdfPermissionOwnerWrite = 0x0800;
inline constexpr std::uint32_t kUdfPermissionOwnerExecute = 0x0400;
inline constexpr std::uint32_t kUdfPermissionGroupDelete = 0x0200;
inline constexpr std::uint32_t kUdfPermissionGroupRead = 0x0080;
inline constexpr std::uint32_t kUdfPermissionGroupWrite = 0x0040;
inline constexpr std::uint32_t kUdfPermissionGroupExecute = 0x0020;
inline constexpr std::uint32_t kUdfPermissionOtherDelete = 0x0010;
inline constexpr std::uint32_t kUdfPermissionOtherRead = 0x0004;
inline constexpr std::uint32_t kUdfPermissionOtherWrite = 0x0002;
inline constexpr std::uint32_t kUdfPermissionOtherExecute = 0x0001;

[[nodiscard]] std::uint32_t inode_mode_of(FileKind kind, std::uint32_t permissions) noexcept;

[[nodiscard]] std::uint32_t udf_permissions_of(std::uint32_t mode) noexcept;

}  // namespace rurifs

#endif  // RURIFS_COMMON_FILE_MODE_HPP
