#ifndef RURIFS_COMMON_UNMOUNT_REPORT_HPP
#define RURIFS_COMMON_UNMOUNT_REPORT_HPP

#include <cstdint>
#include <string>
#include <string_view>

namespace rurifs {

enum class UnmountOutcome : std::uint8_t {
  kSucceeded,
  kNotFlushed,
  kMediumChanged,
  kSessionFailed,
};

[[nodiscard]] std::string_view message_of(UnmountOutcome outcome) noexcept;

[[nodiscard]] std::string new_mount_source();

[[nodiscard]] std::string unmount_endpoint_name(std::string_view source);

}  // namespace rurifs

#endif  // RURIFS_COMMON_UNMOUNT_REPORT_HPP
