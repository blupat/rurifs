#include "rurifs/umount/umount_cli.hpp"

#include <array>
#include <cerrno>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>

#include "rurifs/common/error.hpp"
#include "rurifs/common/unmount_report.hpp"
#include "rurifs/common/version.hpp"

namespace rurifs {

namespace {

constexpr std::size_t kMessageBytes = 256;

Error failure(ErrorCode code, std::string detail) {
  return Error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
}

void report(std::ostream& err, const Error& error) {
  err << "rurifs-umount: " << error.detail << '\n';
}

}  // namespace

UmountCli::UmountCli(SocketCalls& sockets, UmountCalls& calls) noexcept
    : sockets_(sockets), calls_(calls) {}

Result<ParsedUmountCommand> UmountCli::parse(int argc, const char* const* argv) {
  ParsedUmountCommand command;
  const std::span<const char* const> arguments{argv, static_cast<std::size_t>(argc)};
  for (std::size_t index = 1; index < arguments.size(); ++index) {
    const std::string_view argument = arguments[index];
    if (argument == "-h" || argument == "--help") {
      command.help_requested = true;
      return command;
    }
    if (argument == "-V" || argument == "--version") {
      command.version_requested = true;
      return command;
    }
    if (argument.starts_with('-')) {
      return failure(ErrorCode::kInvalidOption, "unknown option: " + std::string{argument});
    }
    if (!command.mountpoint.empty()) {
      return failure(ErrorCode::kInvalidOption,
                     "more than one mountpoint: " + std::string{argument});
    }
    command.mountpoint = argument;
  }
  if (command.mountpoint.empty()) {
    return failure(ErrorCode::kInvalidOption, "no mountpoint given");
  }
  return command;
}

void UmountCli::write_usage(std::ostream& out) {
  out << "usage: rurifs-umount <mountpoint>\n"
         "       rurifs-umount -h | --help | -V | --version\n"
         "\n"
         "Unmounts a rurifs mount and waits until everything is recorded on the disc.\n"
         "\n"
         "If the same mount is also visible at another place (a bind mount), rurifs keeps\n"
         "running until that place is unmounted too. Places that are visible only inside\n"
         "another mount namespace, such as a container, are not found: they stop working,\n"
         "but the changes made there are recorded.\n"
         "\n"
         "exit status:\n"
         "  0  unmounted, and everything is recorded on the disc\n"
         "  1  not unmounted\n"
         "  2  unmounted, but the recording failed or could not be confirmed\n";
}

void UmountCli::write_version(std::ostream& out) { out << "rurifs-umount " << kVersion << '\n'; }

Result<MountEntry> UmountCli::find_mount(const std::string& path) {
  const Result<std::string> resolved = calls_.canonical_path(path);
  const std::string* mountpoint = resolved.value_or_null();
  if (mountpoint == nullptr) {
    return *resolved.error_if_failed();
  }
  const std::vector<MountEntry> mounts = calls_.mount_table();
  const MountEntry* mount = mount_at(mounts, *mountpoint);
  if (mount == nullptr || !mount->user_id.has_value()) {
    return failure(ErrorCode::kNotFound, *mountpoint + " is not a rurifs mount");
  }
  return *mount;
}

Result<ScopedFd> UmountCli::connect_to(const MountEntry& mount) {
  ScopedFd connection(sockets_, sockets_.open_socket(/*is_blocking=*/true));
  if (connection.get() < 0) {
    return failure(ErrorCode::kHostIo, "cannot create a socket");
  }
  const std::string name = unmount_endpoint_name(mount.source);
  int connected = sockets_.connect_name(connection.get(), name);
  for (int attempt = 1;
       attempt < kConnectAttempts && connected != 0 && sockets_.last_errno() == ECONNREFUSED;
       ++attempt) {
    sockets_.wait_briefly();
    connected = sockets_.connect_name(connection.get(), name);
  }
  if (connected != 0) {
    return failure(ErrorCode::kHostIo, "cannot reach rurifs for " + mount.mountpoint + ": " +
                                           std::generic_category().message(sockets_.last_errno()) +
                                           "; if it is not running, use 'fusermount3 -u'");
  }
  return connection;
}

Result<ScopedFd> UmountCli::open_peer(const ScopedFd& connection, const MountEntry& mount) {
  PeerProcess peer;
  if (sockets_.peer_of(connection.get(), &peer) != 0) {
    return failure(ErrorCode::kHostIo, "cannot identify the rurifs process");
  }
  if (peer.uid != mount.user_id) {
    return failure(ErrorCode::kPermissionDenied,
                   "the process that answers for " + mount.mountpoint + " belongs to another user");
  }
  ScopedFd process(sockets_, calls_.open_process(peer.pid));
  if (process.get() < 0) {
    return failure(ErrorCode::kHostIo, "cannot open the rurifs process");
  }
  return process;
}

bool UmountCli::is_mounted_elsewhere(const MountEntry& mount, std::ostream& err) {
  bool is_found = false;
  for (const MountEntry& other : calls_.mount_table()) {
    if (other.source == mount.source) {
      err << "rurifs-umount: still mounted at " << other.mountpoint << '\n';
      is_found = true;
    }
  }
  return is_found;
}

int UmountCli::wait_for_outcome(const ScopedFd& connection, std::ostream& out, std::ostream& err) {
  std::array<char, kMessageBytes> buffer{};
  const long received = sockets_.receive_text(connection.get(), buffer);
  if (received <= 0) {
    err << "rurifs-umount: rurifs ended without reporting the result; the changes may not be "
           "recorded\n";
    return kUmountExitUnconfirmed;
  }
  const std::string_view message{buffer.data(), static_cast<std::size_t>(received)};
  if (message != message_of(UnmountOutcome::kSucceeded)) {
    err << "rurifs-umount: " << message << '\n';
    return kUmountExitUnconfirmed;
  }
  out << message << '\n';
  return kUmountExitSuccess;
}

int UmountCli::run(const std::string& mountpoint, std::ostream& out, std::ostream& err) {
  const Result<MountEntry> found = find_mount(mountpoint);
  const MountEntry* mount = found.value_or_null();
  if (mount == nullptr) {
    report(err, *found.error_if_failed());
    return kUmountExitNotUnmounted;
  }
  const Result<ScopedFd> connected = connect_to(*mount);
  const ScopedFd* connection = connected.value_or_null();
  if (connection == nullptr) {
    report(err, *connected.error_if_failed());
    return kUmountExitNotUnmounted;
  }
  const Result<ScopedFd> opened = open_peer(*connection, *mount);
  const ScopedFd* process = opened.value_or_null();
  if (process == nullptr) {
    report(err, *opened.error_if_failed());
    return kUmountExitNotUnmounted;
  }
  const Result<void> unmounted = calls_.unmount(mount->mountpoint);
  const Error* refusal = unmounted.error_if_failed();
  if (refusal != nullptr) {
    report(err, *refusal);
    err << "rurifs-umount: " << mount->mountpoint << " is still mounted\n";
    return kUmountExitNotUnmounted;
  }
  if (is_mounted_elsewhere(*mount, err)) {
    err << "rurifs-umount: rurifs keeps running until these places are unmounted too\n";
    return kUmountExitUnconfirmed;
  }
  out << "waiting until everything is recorded on the disc...\n" << std::flush;
  calls_.ask_to_finish(process->get());
  return wait_for_outcome(*connection, out, err);
}

}  // namespace rurifs
