#ifndef RURIFS_FS_ATTR_CHANGE_HPP
#define RURIFS_FS_ATTR_CHANGE_HPP

#include <cstdint>
#include <optional>

#include "rurifs/common/types.hpp"

namespace rurifs {

struct AttrChange {
  std::optional<std::uint64_t> size;
  std::optional<std::uint32_t> mode;
  std::optional<std::uint32_t> uid;
  std::optional<std::uint32_t> gid;
  std::optional<FileTime> access;
  std::optional<FileTime> modify;
};

enum class FallocateMode : std::uint8_t {
  kReserve,
  kReserveKeepSize,
  kPunchHole,
  kZeroRange,
  kZeroRangeKeepSize,
  kUnsupported,
};

}  // namespace rurifs

#endif  // RURIFS_FS_ATTR_CHANGE_HPP
