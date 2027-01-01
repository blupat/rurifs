#ifndef RURIFS_COMMON_MOUNT_TABLE_HPP
#define RURIFS_COMMON_MOUNT_TABLE_HPP

#include <cstdint>
#include <istream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rurifs {

struct MountEntry {
  std::string mountpoint;
  std::string source;
  std::optional<std::uint32_t> user_id;
};

[[nodiscard]] std::vector<MountEntry> parse_mount_table(std::istream& table);

[[nodiscard]] std::vector<MountEntry> read_mount_table();

[[nodiscard]] const MountEntry* mount_at(std::span<const MountEntry> mounts,
                                         std::string_view mountpoint) noexcept;

}  // namespace rurifs

#endif  // RURIFS_COMMON_MOUNT_TABLE_HPP
