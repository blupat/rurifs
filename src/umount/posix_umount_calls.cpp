#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/umount/umount_calls.hpp"

// glibc のこのヘッダーは、C++ から呼ぶための extern "C" を持たない
extern "C" {
#include <sys/pidfd.h>
}

namespace rurifs {

namespace {

Error failure(ErrorCode code, std::string detail) {
  return Error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
}

}  // namespace

PosixUmountCalls::PosixUmountCalls(std::string program) : program_(std::move(program)) {}

Result<std::string> PosixUmountCalls::canonical_path(const std::string& path) {
  std::array<char, PATH_MAX> resolved{};
  if (::realpath(path.c_str(), resolved.data()) == nullptr) {
    return failure(ErrorCode::kNotFound, path + ": " + std::generic_category().message(errno));
  }
  return std::string{resolved.data()};
}

std::vector<MountEntry> PosixUmountCalls::mount_table() { return read_mount_table(); }

Result<void> PosixUmountCalls::unmount(const std::string& mountpoint) {
  std::string option = "-u";
  std::string target = mountpoint;
  const std::array<char*, 4> arguments{program_.data(), option.data(), target.data(), nullptr};
  // 無視を親から受け継いでいると、waitpid() が終わり方を返さない
  std::signal(SIGCHLD, SIG_DFL);
  ::pid_t child = -1;
  const int spawned =
      ::posix_spawnp(&child, program_.c_str(), nullptr, nullptr, arguments.data(), ::environ);
  if (spawned != 0) {
    return failure(ErrorCode::kHostIo,
                   "cannot run " + program_ + ": " + std::generic_category().message(spawned));
  }
  int status = 0;
  ::waitpid(child, &status, 0);
  if (status != 0) {
    return failure(ErrorCode::kHostIo, program_ + " failed");
  }
  return {};
}

int PosixUmountCalls::open_process(int pid) { return ::pidfd_open(pid, 0); }

void PosixUmountCalls::ask_to_finish(int process_fd) {
  ::pidfd_send_signal(process_fd, SIGTERM, nullptr, 0);
}

}  // namespace rurifs
