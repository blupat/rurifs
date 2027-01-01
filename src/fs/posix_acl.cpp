#include "rurifs/fs/posix_acl.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "rurifs/common/error.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kAclVersion = 2;
constexpr std::size_t kHeaderBytes = 4;
constexpr std::size_t kEntryBytes = 8;
constexpr std::uint32_t kPermissionMask = 07;
constexpr std::uint32_t kOwnerShift = 6;
constexpr std::uint32_t kGroupShift = 3;
constexpr std::uint32_t kPermissionBits = 0777;

std::uint32_t le_at(std::span<const std::byte> data, std::size_t offset, std::size_t width) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < width; ++index) {
    value |= std::to_integer<std::uint32_t>(data[offset + index]) << (8 * index);
  }
  return value;
}

void push_le(std::vector<std::byte>& out, std::uint32_t value, std::size_t width) {
  for (std::size_t index = 0; index < width; ++index) {
    out.push_back(static_cast<std::byte>((value >> (8 * index)) & 0xFFU));
  }
}

bool has_tag(std::span<const AclEntry> entries, std::uint16_t tag) noexcept {
  return std::ranges::any_of(entries, [tag](const AclEntry& entry) { return entry.tag == tag; });
}

// グループの許可を持つ項目。ACL_MASK があればそれ、無ければ ACL_GROUP_OBJ
std::uint16_t group_class_tag(std::span<const AclEntry> entries) noexcept {
  return has_tag(entries, kAclMask) ? kAclMask : kAclGroupObj;
}

std::uint32_t permissions_of(std::span<const AclEntry> entries, std::uint16_t tag) noexcept {
  std::uint32_t permissions = 0;
  for (const AclEntry& entry : entries) {
    if (entry.tag == tag) {
      permissions = entry.permissions & kPermissionMask;
    }
  }
  return permissions;
}

// tag の項目の許可を `bits` と AND し、`mode` の `shift` の 3 ビットも ACL の値と AND する
void mask_class(std::vector<AclEntry>& entries, std::uint16_t tag, std::uint32_t& mode,
                std::uint32_t shift) {
  for (AclEntry& entry : entries) {
    if (entry.tag != tag) {
      continue;
    }
    entry.permissions =
        static_cast<std::uint16_t>(entry.permissions & ((mode >> shift) & kPermissionMask));
    mode = (mode & ~(kPermissionMask << shift)) | (std::uint32_t{entry.permissions} << shift);
  }
}

void set_class(std::vector<AclEntry>& entries, std::uint16_t tag, std::uint32_t permissions) {
  for (AclEntry& entry : entries) {
    if (entry.tag == tag) {
      entry.permissions = static_cast<std::uint16_t>(permissions);
    }
  }
}

Error invalid_acl(const char* detail) {
  return Error{.code = ErrorCode::kInvalidOption,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = detail};
}

}  // namespace

Result<std::vector<AclEntry>> parse_acl(std::span<const std::byte> value) {
  if (value.size() < kHeaderBytes || (value.size() - kHeaderBytes) % kEntryBytes != 0) {
    return invalid_acl("the acl length is not a whole number of entries");
  }
  if (le_at(value, 0, 4) != kAclVersion) {
    return invalid_acl("the acl version is not 2");
  }
  std::vector<AclEntry> entries;
  for (std::size_t offset = kHeaderBytes; offset < value.size(); offset += kEntryBytes) {
    entries.push_back(
        AclEntry{.tag = static_cast<std::uint16_t>(le_at(value, offset, 2)),
                 .permissions = static_cast<std::uint16_t>(le_at(value, offset + 2, 2)),
                 .id = le_at(value, offset + 4, 4)});
  }
  if (!has_tag(entries, kAclUserObj) || !has_tag(entries, kAclGroupObj) ||
      !has_tag(entries, kAclOther)) {
    return invalid_acl("the acl lacks an owner, group or other entry");
  }
  return entries;
}

std::vector<std::byte> encode_acl(std::span<const AclEntry> entries) {
  std::vector<std::byte> value;
  push_le(value, kAclVersion, 4);
  for (const AclEntry& entry : entries) {
    push_le(value, entry.tag, 2);
    push_le(value, entry.permissions, 2);
    push_le(value, entry.id, 4);
  }
  return value;
}

bool is_mode_equivalent(std::span<const AclEntry> entries) noexcept {
  return std::ranges::all_of(entries, [](const AclEntry& entry) {
    return entry.tag == kAclUserObj || entry.tag == kAclGroupObj || entry.tag == kAclOther;
  });
}

std::uint32_t permission_bits_of(std::span<const AclEntry> entries) noexcept {
  return (permissions_of(entries, kAclUserObj) << kOwnerShift) |
         (permissions_of(entries, group_class_tag(entries)) << kGroupShift) |
         permissions_of(entries, kAclOther);
}

std::vector<AclEntry> with_permission_bits(std::span<const AclEntry> entries, std::uint32_t mode) {
  std::vector<AclEntry> result(entries.begin(), entries.end());
  set_class(result, kAclUserObj, (mode >> kOwnerShift) & kPermissionMask);
  set_class(result, group_class_tag(entries), (mode >> kGroupShift) & kPermissionMask);
  set_class(result, kAclOther, mode & kPermissionMask);
  return result;
}

std::vector<AclEntry> inherited_acl(std::span<const AclEntry> defaults, std::uint32_t& mode) {
  std::vector<AclEntry> result(defaults.begin(), defaults.end());
  std::uint32_t bits = mode & kPermissionBits;
  mask_class(result, kAclUserObj, bits, kOwnerShift);
  mask_class(result, group_class_tag(defaults), bits, kGroupShift);
  mask_class(result, kAclOther, bits, 0);
  mode = (mode & ~kPermissionBits) | bits;
  return result;
}

}  // namespace rurifs
