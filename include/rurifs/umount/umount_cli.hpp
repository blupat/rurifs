#ifndef RURIFS_UMOUNT_UMOUNT_CLI_HPP
#define RURIFS_UMOUNT_UMOUNT_CLI_HPP

#include <ostream>
#include <string>

#include "rurifs/common/mount_table.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/socket_calls.hpp"
#include "rurifs/umount/umount_calls.hpp"

namespace rurifs {

inline constexpr int kUmountExitSuccess = 0;

inline constexpr int kUmountExitNotUnmounted = 1;

inline constexpr int kUmountExitUnconfirmed = 2;

struct ParsedUmountCommand {
  std::string mountpoint;
  bool help_requested = false;
  bool version_requested = false;
};

class UmountCli {
 public:
  static constexpr int kConnectAttempts = 20;

  UmountCli(SocketCalls& sockets, UmountCalls& calls) noexcept;

  [[nodiscard]] static Result<ParsedUmountCommand> parse(int argc, const char* const* argv);

  static void write_usage(std::ostream& out);

  static void write_version(std::ostream& out);

  [[nodiscard]] int run(const std::string& mountpoint, std::ostream& out, std::ostream& err);

 private:
  [[nodiscard]] Result<MountEntry> find_mount(const std::string& path);
  [[nodiscard]] Result<ScopedFd> connect_to(const MountEntry& mount);
  [[nodiscard]] Result<ScopedFd> open_peer(const ScopedFd& connection, const MountEntry& mount);
  [[nodiscard]] bool is_mounted_elsewhere(const MountEntry& mount, std::ostream& err);
  [[nodiscard]] int wait_for_outcome(const ScopedFd& connection, std::ostream& out,
                                     std::ostream& err);

  SocketCalls& sockets_;
  UmountCalls& calls_;
};

}  // namespace rurifs

#endif  // RURIFS_UMOUNT_UMOUNT_CLI_HPP
