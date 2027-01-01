// SocketCalls の結果を決めておき、呼ばれ方を覚えるスタブ。
#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_SCRIPTED_SOCKETS_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_SCRIPTED_SOCKETS_HPP

#include <algorithm>
#include <cstddef>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>

#include "rurifs/common/socket_calls.hpp"

namespace rurifs::fixture {

class ScriptedSockets final : public SocketCalls {
 public:
  int open_socket(bool /*is_blocking*/) override {
    if (fails_to_open) {
      return -1;
    }
    return add_open_fd();
  }
  int bind_name(int /*fd*/, const std::string& /*name*/) override {
    ++binds;
    return binds <= failing_binds ? -1 : 0;
  }
  int listen_on(int /*fd*/) override { return fails_to_listen ? -1 : 0; }
  int accept_waiting(int /*fd*/) override {
    ++accepts;
    return -1;
  }
  int connect_name(int /*fd*/, const std::string& name) override {
    ++connects;
    connected_name = name;
    return connects <= failing_connects ? -1 : 0;
  }
  int peer_of(int /*fd*/, PeerProcess* out) override {
    *out = peer;
    return fails_to_identify ? -1 : 0;
  }
  long send_text(int /*fd*/, std::string_view text) override {
    return static_cast<long>(text.size());
  }
  long receive_text(int /*fd*/, std::span<char> out) override {
    if (watched != nullptr) {
      shown_before_receive = watched->str();
    }
    if (received_without_text <= 0) {
      return received_without_text;
    }
    std::ranges::copy(reply, out.begin());
    return static_cast<long>(reply.size());
  }
  int close_fd(int fd) override {
    open_fds.erase(fd);
    return 0;
  }
  void wait_briefly() override { ++waits; }
  [[nodiscard]] int last_errno() const override { return error; }

  // このスタブが閉じるのを見張る記述子を 1 つ増やす
  int add_open_fd() {
    ++next_fd;
    open_fds.insert(next_fd);
    return next_fd;
  }

  bool fails_to_open = false;
  bool fails_to_listen = false;
  bool fails_to_identify = false;
  int failing_binds = 0;
  int failing_connects = 0;
  int error = 0;
  PeerProcess peer;
  std::string reply;
  // 0 以下なら、文の代わりにこの値を返す
  long received_without_text = 1;
  // 受信が呼ばれた時点の、この出力の中身を shown_before_receive に残す
  const std::ostringstream* watched = nullptr;
  std::string shown_before_receive;

  int binds = 0;
  int accepts = 0;
  int connects = 0;
  int waits = 0;
  std::string connected_name;
  std::set<int> open_fds;
  int next_fd = 100;
};

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_SCRIPTED_SOCKETS_HPP
