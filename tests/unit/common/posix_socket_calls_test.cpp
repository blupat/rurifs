#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>

#include "rurifs/common/socket_calls.hpp"

namespace rurifs {
namespace {

std::string test_name() {
  return "rurifs-test/" + std::to_string(::getpid()) + "/" +
         testing::UnitTest::GetInstance()->current_test_info()->name();
}

// 待ち受けているソケットと、そこにつないだソケット
struct Connected {
  Connected()
      : listener(std::in_place, calls, calls.open_socket(false)),
        client(calls, calls.open_socket(true)) {
    is_ready = calls.bind_name(listener->get(), test_name()) == 0 &&
               calls.listen_on(listener->get()) == 0 &&
               calls.connect_name(client.get(), test_name()) == 0;
  }

  PosixSocketCalls calls;
  std::optional<ScopedFd> listener;
  ScopedFd client;
  bool is_ready = false;
};

// TU-119-01
TEST(PosixSocketCallsTest, IdentifiesThePeerBeforeItAccepts) {
  Connected sockets;
  ASSERT_TRUE(sockets.is_ready);

  PeerProcess peer;
  const int result = sockets.calls.peer_of(sockets.client.get(), &peer);

  EXPECT_EQ(result, 0);
  EXPECT_EQ(peer.pid, ::getpid());
  EXPECT_EQ(peer.uid, ::geteuid());
}

// TU-119-02
TEST(PosixSocketCallsTest, DoesNotWaitWhenNobodyIsConnecting) {
  PosixSocketCalls calls;
  const ScopedFd listener(calls, calls.open_socket(false));
  ASSERT_EQ(calls.bind_name(listener.get(), test_name()), 0);
  ASSERT_EQ(calls.listen_on(listener.get()), 0);

  EXPECT_LT(calls.accept_waiting(listener.get()), 0);
}

// TU-119-03
TEST(PosixSocketCallsTest, ReceivesOneMessageAtATime) {
  Connected sockets;
  ASSERT_TRUE(sockets.is_ready);
  const ScopedFd accepted(sockets.calls, sockets.calls.accept_waiting(sockets.listener->get()));
  ASSERT_GE(accepted.get(), 0);
  ASSERT_EQ(sockets.calls.send_text(accepted.get(), "first"), 5);
  ASSERT_EQ(sockets.calls.send_text(accepted.get(), "second"), 6);

  std::array<char, 64> buffer{};
  const long received = sockets.calls.receive_text(sockets.client.get(), buffer);

  ASSERT_EQ(received, 5);
  EXPECT_EQ(std::string(buffer.data(), static_cast<std::size_t>(received)), "first");
}

// TU-119-04
TEST(PosixSocketCallsTest, FailsToReceiveWhenThePeerEndsWithoutAccepting) {
  Connected sockets;
  ASSERT_TRUE(sockets.is_ready);
  sockets.listener.reset();

  std::array<char, 64> buffer{};
  EXPECT_LT(sockets.calls.receive_text(sockets.client.get(), buffer), 0);
}

// TU-119-05
TEST(PosixSocketCallsTest, IsRefusedWhenNobodyListens) {
  PosixSocketCalls calls;
  const ScopedFd client(calls, calls.open_socket(true));

  const int result = calls.connect_name(client.get(), test_name());

  EXPECT_LT(result, 0);
  EXPECT_EQ(calls.last_errno(), ECONNREFUSED);
}

// TU-119-06
TEST(PosixSocketCallsTest, CannotUseANameInUse) {
  PosixSocketCalls calls;
  const ScopedFd first(calls, calls.open_socket(false));
  const ScopedFd second(calls, calls.open_socket(false));
  ASSERT_EQ(calls.bind_name(first.get(), test_name()), 0);

  const int result = calls.bind_name(second.get(), test_name());

  EXPECT_LT(result, 0);
  EXPECT_EQ(calls.last_errno(), EADDRINUSE);
}

// TU-119-07
TEST(PosixSocketCallsTest, SurvivesSendingToAClosedPeer) {
  PosixSocketCalls calls;
  const ScopedFd listener(calls, calls.open_socket(false));
  ASSERT_EQ(calls.bind_name(listener.get(), test_name()), 0);
  ASSERT_EQ(calls.listen_on(listener.get()), 0);
  std::optional<ScopedFd> client(std::in_place, calls, calls.open_socket(true));
  ASSERT_EQ(calls.connect_name(client->get(), test_name()), 0);
  const ScopedFd accepted(calls, calls.accept_waiting(listener.get()));
  client.reset();

  EXPECT_LT(calls.send_text(accepted.get(), "late"), 0);
}

// TU-119-08
TEST(PosixSocketCallsTest, WaitsAWhile) {
  PosixSocketCalls calls;
  const auto begun = std::chrono::steady_clock::now();

  calls.wait_briefly();

  EXPECT_GE(std::chrono::steady_clock::now() - begun, std::chrono::milliseconds{50});
}

// TU-119-09
TEST(PosixSocketCallsTest, AcceptsANameLongerThanTheAddress) {
  PosixSocketCalls calls;
  const ScopedFd listener(calls, calls.open_socket(false));

  EXPECT_EQ(calls.bind_name(listener.get(), test_name() + std::string(200, 'x')), 0);
}

// 閉じた回数だけを数える
class CountingCloses final : public SocketCalls {
 public:
  int open_socket(bool /*is_blocking*/) override { return -1; }
  int bind_name(int /*fd*/, const std::string& /*name*/) override { return -1; }
  int listen_on(int /*fd*/) override { return -1; }
  int accept_waiting(int /*fd*/) override { return -1; }
  int connect_name(int /*fd*/, const std::string& /*name*/) override { return -1; }
  int peer_of(int /*fd*/, PeerProcess* /*out*/) override { return -1; }
  long send_text(int /*fd*/, std::string_view /*text*/) override { return -1; }
  long receive_text(int /*fd*/, std::span<char> /*out*/) override { return -1; }
  int close_fd(int fd) override {
    last_closed = fd;
    ++closes;
    return 0;
  }
  void wait_briefly() override {}
  [[nodiscard]] int last_errno() const override { return 0; }

  int closes = 0;
  int last_closed = -1;
};

// TU-120-01
TEST(ScopedFdTest, ClosesOnceWhenItIsDestroyed) {
  CountingCloses calls;
  {
    const ScopedFd owner(calls, 7);
  }

  EXPECT_EQ(calls.closes, 1);
  EXPECT_EQ(calls.last_closed, 7);
}

// TU-120-02
TEST(ScopedFdTest, ClosesNothingAfterItIsMoved) {
  CountingCloses calls;
  std::optional<ScopedFd> first(std::in_place, calls, 7);
  const ScopedFd second(std::move(*first));

  first.reset();

  EXPECT_EQ(calls.closes, 0);
  EXPECT_EQ(second.get(), 7);
}

}  // namespace
}  // namespace rurifs
