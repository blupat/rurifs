#ifndef BLURAYFS_COMMON_FILE_MODE_HPP
#define BLURAYFS_COMMON_FILE_MODE_HPP

#include <cstdint>

#include "blurayfs/common/types.hpp"

namespace blurayfs {

// Permissions のビット位置。
//
// ChAttr (0x2000 / 0x0100 / 0x0008) と Delete (0x4000 / 0x0200 / 0x0010) は
// 対応する POSIX の許可ビットが無いため定義しない。
inline constexpr std::uint32_t kUdfPermissionOwnerRead = 0x1000;
inline constexpr std::uint32_t kUdfPermissionOwnerWrite = 0x0800;
inline constexpr std::uint32_t kUdfPermissionOwnerExecute = 0x0400;
inline constexpr std::uint32_t kUdfPermissionGroupRead = 0x0080;
inline constexpr std::uint32_t kUdfPermissionGroupWrite = 0x0040;
inline constexpr std::uint32_t kUdfPermissionGroupExecute = 0x0020;
inline constexpr std::uint32_t kUdfPermissionOtherRead = 0x0004;
inline constexpr std::uint32_t kUdfPermissionOtherWrite = 0x0002;
inline constexpr std::uint32_t kUdfPermissionOtherExecute = 0x0001;

[[nodiscard]] std::uint32_t inode_mode_of(FileKind kind, std::uint32_t permissions) noexcept;

}  // namespace blurayfs

#endif  // BLURAYFS_COMMON_FILE_MODE_HPP
