#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "rurifs/common/socket_calls.hpp"

namespace rurifs {

namespace {

constexpr std::chrono::milliseconds kBriefWait{50};

struct AbstractAddress {
  sockaddr_un address{};
  socklen_t length = 0;
};

AbstractAddress abstract_address(std::string_view name) {
  AbstractAddress result;
  result.address.sun_family = AF_UNIX;
  // 先頭の 1 バイトを 0 のままにすると、ファイルではなく抽象名前空間の名前になる
  const std::span<char> room = std::span{result.address.sun_path}.subspan(1);
  const std::string_view fitting = name.substr(0, room.size());
  std::ranges::copy(fitting, room.begin());
  result.length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + fitting.size());
  return result;
}

}  // namespace

int PosixSocketCalls::open_socket(bool is_blocking) {
  return ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | (is_blocking ? 0 : SOCK_NONBLOCK), 0);
}

int PosixSocketCalls::bind_name(int fd, const std::string& name) {
  const AbstractAddress target = abstract_address(name);
  const void* address = &target.address;
  return ::bind(fd, static_cast<const sockaddr*>(address), target.length);
}

int PosixSocketCalls::listen_on(int fd) { return ::listen(fd, SOMAXCONN); }

int PosixSocketCalls::accept_waiting(int fd) {
  return ::accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
}

int PosixSocketCalls::connect_name(int fd, const std::string& name) {
  const AbstractAddress target = abstract_address(name);
  const void* address = &target.address;
  return ::connect(fd, static_cast<const sockaddr*>(address), target.length);
}

int PosixSocketCalls::peer_of(int fd, PeerProcess* out) {
  ucred credentials{};
  socklen_t size = sizeof(credentials);
  const int result = ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size);
  out->pid = credentials.pid;
  out->uid = credentials.uid;
  return result;
}

long PosixSocketCalls::send_text(int fd, std::string_view text) {
  return ::send(fd, text.data(), text.size(), MSG_NOSIGNAL);
}

long PosixSocketCalls::receive_text(int fd, std::span<char> out) {
  return ::recv(fd, out.data(), out.size(), 0);
}

int PosixSocketCalls::close_fd(int fd) { return ::close(fd); }

void PosixSocketCalls::wait_briefly() { std::this_thread::sleep_for(kBriefWait); }

int PosixSocketCalls::last_errno() const { return errno; }

ScopedFd::ScopedFd(SocketCalls& calls, int fd) noexcept : calls_(&calls), fd_(fd) {}

ScopedFd::ScopedFd(ScopedFd&& other) noexcept
    : calls_(other.calls_), fd_(std::exchange(other.fd_, -1)) {}

ScopedFd::~ScopedFd() {
  if (fd_ >= 0) {
    calls_->close_fd(fd_);
  }
}

int ScopedFd::get() const noexcept { return fd_; }

}  // namespace rurifs
