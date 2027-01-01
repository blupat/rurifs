#include "rurifs/common/file_mode.hpp"

#include <sys/stat.h>

#include <cstdint>

#include "rurifs/common/types.hpp"

namespace rurifs {
namespace {

std::uint32_t mapped_bit(std::uint32_t permissions, std::uint32_t udf_bit,
                         std::uint32_t posix_bit) noexcept {
  if ((permissions & udf_bit) == 0) {
    return 0;
  }
  return posix_bit;
}

std::uint32_t type_bits_of(FileKind kind) noexcept {
  switch (kind) {
    case FileKind::kDirectory:
      return S_IFDIR;
    case FileKind::kRegular:
      return S_IFREG;
    case FileKind::kBlockDevice:
      return S_IFBLK;
    case FileKind::kCharDevice:
      return S_IFCHR;
    case FileKind::kFifo:
      return S_IFIFO;
    case FileKind::kSocket:
      return S_IFSOCK;
    case FileKind::kSymlink:
      return S_IFLNK;
    case FileKind::kUnsupported:
      return 0;
  }
  // 列挙にない値を渡された場合。`-Wswitch` を効かせるため default ラベルは書かない。
  return 0;
}

}  // namespace

std::uint32_t inode_mode_of(FileKind kind, std::uint32_t permissions) noexcept {
  std::uint32_t mode = type_bits_of(kind);
  mode |= mapped_bit(permissions, kUdfPermissionOwnerRead, S_IRUSR);
  mode |= mapped_bit(permissions, kUdfPermissionOwnerWrite, S_IWUSR);
  mode |= mapped_bit(permissions, kUdfPermissionOwnerExecute, S_IXUSR);
  mode |= mapped_bit(permissions, kUdfPermissionGroupRead, S_IRGRP);
  mode |= mapped_bit(permissions, kUdfPermissionGroupWrite, S_IWGRP);
  mode |= mapped_bit(permissions, kUdfPermissionGroupExecute, S_IXGRP);
  mode |= mapped_bit(permissions, kUdfPermissionOtherRead, S_IROTH);
  mode |= mapped_bit(permissions, kUdfPermissionOtherWrite, S_IWOTH);
  mode |= mapped_bit(permissions, kUdfPermissionOtherExecute, S_IXOTH);
  return mode;
}

std::uint32_t udf_permissions_of(std::uint32_t mode) noexcept {
  std::uint32_t permissions = kUdfPermissionOwnerChangeAttribute;
  permissions |= mapped_bit(mode, S_IRUSR, kUdfPermissionOwnerRead);
  permissions |= mapped_bit(mode, S_IWUSR, kUdfPermissionOwnerWrite | kUdfPermissionOwnerDelete);
  permissions |= mapped_bit(mode, S_IXUSR, kUdfPermissionOwnerExecute);
  permissions |= mapped_bit(mode, S_IRGRP, kUdfPermissionGroupRead);
  permissions |= mapped_bit(mode, S_IWGRP, kUdfPermissionGroupWrite | kUdfPermissionGroupDelete);
  permissions |= mapped_bit(mode, S_IXGRP, kUdfPermissionGroupExecute);
  permissions |= mapped_bit(mode, S_IROTH, kUdfPermissionOtherRead);
  permissions |= mapped_bit(mode, S_IWOTH, kUdfPermissionOtherWrite | kUdfPermissionOtherDelete);
  permissions |= mapped_bit(mode, S_IXOTH, kUdfPermissionOtherExecute);
  return permissions;
}

}  // namespace rurifs
