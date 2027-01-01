#ifndef RURIFS_COMMON_SOCKET_CALLS_HPP
#define RURIFS_COMMON_SOCKET_CALLS_HPP

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace rurifs {

struct PeerProcess {
  int pid = 0;
  std::uint32_t uid = 0;
};

class SocketCalls {
 public:
  SocketCalls() = default;
  SocketCalls(const SocketCalls&) = delete;
  SocketCalls& operator=(const SocketCalls&) = delete;
  virtual ~SocketCalls() = default;

  virtual int open_socket(bool is_blocking) = 0;
  virtual int bind_name(int fd, const std::string& name) = 0;
  virtual int listen_on(int fd) = 0;
  virtual int accept_waiting(int fd) = 0;
  virtual int connect_name(int fd, const std::string& name) = 0;
  virtual int peer_of(int fd, PeerProcess* out) = 0;
  virtual long send_text(int fd, std::string_view text) = 0;
  virtual long receive_text(int fd, std::span<char> out) = 0;
  virtual int close_fd(int fd) = 0;
  virtual void wait_briefly() = 0;
  [[nodiscard]] virtual int last_errno() const = 0;
};

class PosixSocketCalls final : public SocketCalls {
 public:
  int open_socket(bool is_blocking) override;
  int bind_name(int fd, const std::string& name) override;
  int listen_on(int fd) override;
  int accept_waiting(int fd) override;
  int connect_name(int fd, const std::string& name) override;
  int peer_of(int fd, PeerProcess* out) override;
  long send_text(int fd, std::string_view text) override;
  long receive_text(int fd, std::span<char> out) override;
  int close_fd(int fd) override;
  void wait_briefly() override;
  [[nodiscard]] int last_errno() const override;
};

class ScopedFd {
 public:
  ScopedFd(SocketCalls& calls, int fd) noexcept;
  ScopedFd(ScopedFd&& other) noexcept;
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  ScopedFd& operator=(ScopedFd&&) = delete;
  ~ScopedFd();

  [[nodiscard]] int get() const noexcept;

 private:
  SocketCalls* calls_;
  int fd_;
};

}  // namespace rurifs

#endif  // RURIFS_COMMON_SOCKET_CALLS_HPP
