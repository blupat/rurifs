#include "rurifs/fuse/unmount_endpoint.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "rurifs/common/error.hpp"
#include "support/fixture/scripted_sockets.hpp"

namespace rurifs {
namespace {

using fixture::ScriptedSockets;

// ほかのテストや本物のマウントと重ならない「取り付け元」
std::string test_source() {
  return "test-" + std::to_string(::getpid()) + "-" +
         testing::UnitTest::GetInstance()->current_test_info()->name();
}

bool succeeded(const Result<void>& result) { return result.error_if_failed() == nullptr; }

ScopedFd connected_to(PosixSocketCalls& calls, const std::string& source) {
  ScopedFd client(calls, calls.open_socket(true));
  static_cast<void>(calls.connect_name(client.get(), unmount_endpoint_name(source)));
  return client;
}

// 届いた文。届かなければ空
std::string received(PosixSocketCalls& calls, const ScopedFd& client) {
  std::array<char, 256> buffer{};
  const long size = calls.receive_text(client.get(), buffer);
  return size <= 0 ? "" : std::string(buffer.data(), static_cast<std::size_t>(size));
}

struct Warnings {
  explicit Warnings(LogLevel level) {
    logger.set_level(level);
    auto owned = std::make_unique<MemorySink>(std::numeric_limits<std::size_t>::max());
    sink = owned.get();
    logger.add_sink(std::move(owned));
  }

  Logger logger;
  MemorySink* sink = nullptr;
};

// TU-122-01
TEST(UnmountEndpointTest, SendsTheOutcomeWhenItIsDestroyed) {
  PosixSocketCalls calls;
  std::optional<UnmountEndpoint> endpoint(std::in_place, calls);
  ASSERT_TRUE(succeeded(endpoint->open(test_source())));
  const ScopedFd client = connected_to(calls, test_source());

  endpoint->stop_accepting();
  endpoint->set_outcome(UnmountOutcome::kNotFlushed);
  endpoint.reset();

  EXPECT_EQ(received(calls, client), message_of(UnmountOutcome::kNotFlushed));
}

// TU-122-02
TEST(UnmountEndpointTest, SendsNothingWithoutAnOutcome) {
  PosixSocketCalls calls;
  std::optional<UnmountEndpoint> endpoint(std::in_place, calls);
  ASSERT_TRUE(succeeded(endpoint->open(test_source())));
  const ScopedFd client = connected_to(calls, test_source());

  endpoint->stop_accepting();
  endpoint.reset();

  EXPECT_EQ(received(calls, client), "");
}

// TU-122-03
TEST(UnmountEndpointTest, RefusesAConnectionAfterItStopsAccepting) {
  PosixSocketCalls calls;
  UnmountEndpoint endpoint(calls);
  ASSERT_TRUE(succeeded(endpoint.open(test_source())));
  endpoint.stop_accepting();

  const ScopedFd client(calls, calls.open_socket(true));

  EXPECT_LT(calls.connect_name(client.get(), unmount_endpoint_name(test_source())), 0);
}

// TU-122-04
TEST(UnmountEndpointTest, FailsWhenTheNameCannotBeUsed) {
  ScriptedSockets calls;
  calls.failing_binds = 1;
  calls.error = EADDRINUSE;
  UnmountEndpoint endpoint(calls);

  const Result<void> opened = endpoint.open("rurifs-1");

  ASSERT_NE(opened.error_if_failed(), nullptr);
  EXPECT_EQ(opened.error_if_failed()->code, ErrorCode::kHostIo);
}

// TU-122-05
TEST(UnmountEndpointTest, FailsWithoutASocket) {
  ScriptedSockets calls;
  calls.fails_to_open = true;
  UnmountEndpoint endpoint(calls);

  const Result<void> opened = endpoint.open("rurifs-1");

  ASSERT_NE(opened.error_if_failed(), nullptr);
  EXPECT_EQ(opened.error_if_failed()->code, ErrorCode::kHostIo);
}

// TU-122-06
TEST(UnmountEndpointTest, FailsWhenItCannotListen) {
  ScriptedSockets calls;
  calls.fails_to_listen = true;
  UnmountEndpoint endpoint(calls);

  const Result<void> opened = endpoint.open("rurifs-1");

  ASSERT_NE(opened.error_if_failed(), nullptr);
  EXPECT_EQ(opened.error_if_failed()->code, ErrorCode::kHostIo);
}

// TU-122-07
TEST(UnmountEndpointTest, AcceptsNobodyWhenItIsNotOpen) {
  ScriptedSockets calls;
  UnmountEndpoint endpoint(calls);

  endpoint.stop_accepting();

  EXPECT_EQ(calls.accepts, 0);
}

// TU-122-08
TEST(UnmountEndpointTest, WarnsWhenItCannotOpen) {
  ScriptedSockets calls;
  calls.fails_to_open = true;
  UnmountEndpoint endpoint(calls);
  Warnings warnings(LogLevel::kInfo);

  open_unmount_endpoint(endpoint, "rurifs-1", warnings.logger);

  EXPECT_EQ(warnings.sink->records().size(), 1U);
}

// TU-122-09
TEST(UnmountEndpointTest, DoesNotWarnBelowTheLogLevel) {
  ScriptedSockets calls;
  calls.fails_to_open = true;
  UnmountEndpoint endpoint(calls);
  Warnings warnings(LogLevel::kError);

  open_unmount_endpoint(endpoint, "rurifs-1", warnings.logger);

  EXPECT_TRUE(warnings.sink->records().empty());
}

// TU-122-10
TEST(UnmountEndpointTest, OpensWithoutAWarning) {
  PosixSocketCalls calls;
  UnmountEndpoint endpoint(calls);
  Warnings warnings(LogLevel::kInfo);

  open_unmount_endpoint(endpoint, test_source(), warnings.logger);

  const ScopedFd client(calls, calls.open_socket(true));
  EXPECT_EQ(calls.connect_name(client.get(), unmount_endpoint_name(test_source())), 0);
  EXPECT_TRUE(warnings.sink->records().empty());
}

// TU-122-11
TEST(UnmountEndpointTest, SucceedsWhenNothingWentWrong) {
  EXPECT_EQ(unmount_outcome_of(0, false, true), UnmountOutcome::kSucceeded);
}

// TU-122-12
TEST(UnmountEndpointTest, SucceedsWhenASignalEndedTheSession) {
  EXPECT_EQ(unmount_outcome_of(SIGTERM, false, true), UnmountOutcome::kSucceeded);
}

// TU-122-13
TEST(UnmountEndpointTest, FailsWhenTheSessionFailed) {
  EXPECT_EQ(unmount_outcome_of(-EIO, false, true), UnmountOutcome::kSessionFailed);
}

// TU-122-14
TEST(UnmountEndpointTest, FailsWhenTheMediumChanged) {
  EXPECT_EQ(unmount_outcome_of(0, true, true), UnmountOutcome::kMediumChanged);
}

// TU-122-15
TEST(UnmountEndpointTest, SendsTheOutcomeToEveryClient) {
  PosixSocketCalls calls;
  std::optional<UnmountEndpoint> endpoint(std::in_place, calls);
  ASSERT_TRUE(succeeded(endpoint->open(test_source())));
  const ScopedFd first = connected_to(calls, test_source());
  const ScopedFd second = connected_to(calls, test_source());

  endpoint->stop_accepting();
  endpoint->set_outcome(UnmountOutcome::kSucceeded);
  endpoint.reset();

  EXPECT_EQ(received(calls, first), message_of(UnmountOutcome::kSucceeded));
  EXPECT_EQ(received(calls, second), message_of(UnmountOutcome::kSucceeded));
}

// TU-122-16
TEST(UnmountEndpointTest, ReportsTheLostChangesFirst) {
  EXPECT_EQ(unmount_outcome_of(-EIO, true, false), UnmountOutcome::kNotFlushed);
}

}  // namespace
}  // namespace rurifs
