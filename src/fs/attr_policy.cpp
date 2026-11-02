#include "blurayfs/fs/attr_policy.hpp"

#include <sys/stat.h>

#include <cstdint>
#include <optional>

#include "blurayfs/common/types.hpp"
#include "blurayfs/fs/metadata_tree.hpp"

namespace blurayfs {
namespace {

// `st_mode` のうち本ポリシーが組み立て直す部分。種別ビットはここに含まれない。
constexpr std::uint32_t kOwnershipBits = S_ISUID | S_ISGID | S_ISVTX;
constexpr std::uint32_t kAccessBits = S_IRWXU | S_IRWXG | S_IRWXO;

std::uint32_t resolve_id(std::uint32_t recorded, std::optional<std::uint32_t> forced,
                         std::uint32_t fallback) noexcept {
  if (forced.has_value()) {
    return *forced;
  }
  if (recorded == AttrPolicy::kUnsetId) {
    return fallback;
  }
  return recorded;
}

}  // namespace

InodeAttr AttrPolicy::apply(InodeAttr attr) const noexcept {
  attr.uid = resolve_id(attr.uid, force_uid, fallback_uid);
  attr.gid = resolve_id(attr.gid, force_gid, fallback_gid);

  const std::uint32_t mask = (attr.kind == FileKind::kDirectory) ? dir_mask : file_mask;
  // 種別ビットだけを残し、許可 9 ビットをマスク後の値で組み直す。
  // setuid / setgid / sticky はここで捨てられ、再び足されることはない。
  attr.mode = (attr.mode & ~(kOwnershipBits | kAccessBits)) | (attr.mode & kAccessBits & ~mask);
  return attr;
}

}  // namespace blurayfs
