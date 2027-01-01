#include "rurifs/umount/umount_cli.hpp"

#include <gtest/gtest.h>

#include <cerrno>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/unmount_report.hpp"
#include "rurifs/common/version.hpp"
#include "support/fixture/scripted_sockets.hpp"

namespace rurifs {
namespace {

using fixture::ScriptedSockets;

constexpr int kPeerPid = 4321;
constexpr std::uint32_t kOwner = 1000;

Error failed(ErrorCode code, const std::string& detail) {
  return Error{.code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = detail};
}

// /home/u/bd に rurifs のマウントがあり、アンマウントすると `after` の一覧になる
class ScriptedUmount final : public UmountCalls {
 public:
  explicit ScriptedUmount(ScriptedSockets& sockets) : sockets_(sockets) {}

  Result<std::string> canonical_path(const std::string& path) override {
    if (fails_to_resolve) {
      return failed(ErrorCode::kNotFound, path + ": not found");
    }
    return std::string{"/home/u/bd"};
  }
  std::vector<MountEntry> mount_table() override { return unmounts == 0 ? before : after; }
  Result<void> unmount(const std::string& mountpoint) override {
    unmounted = mountpoint;
    if (!refusal.empty()) {
      return failed(ErrorCode::kHostIo, refusal);
    }
    ++unmounts;
    return {};
  }
  int open_process(int pid) override {
    opened_pid = pid;
    if (fails_to_open_process) {
      return -1;
    }
    process_fd = sockets_.add_open_fd();
    return process_fd;
  }
  void ask_to_finish(int fd) override {
    signalled_fds.push_back(fd);
    unmounts_before_signal = unmounts;
  }

  bool fails_to_resolve = false;
  bool fails_to_open_process = false;
  std::string refusal;
  std::vector<MountEntry> before{{"/home/u/bd", "rurifs-1", kOwner}};
  std::vector<MountEntry> after;

  std::string unmounted;
  int unmounts = 0;
  int unmounts_before_signal = 0;
  int opened_pid = 0;
  int process_fd = -1;
  std::vector<int> signalled_fds;

 private:
  ScriptedSockets& sockets_;
};

struct Umount {
  Umount() {
    sockets.peer = PeerProcess{.pid = kPeerPid, .uid = kOwner};
    sockets.reply = message_of(UnmountOutcome::kSucceeded);
  }

  int run() {
    UmountCli cli(sockets, calls);
    return cli.run("bd", out, err);
  }

  ScriptedSockets sockets;
  ScriptedUmount calls{sockets};
  std::ostringstream out;
  std::ostringstream err;
};

Result<ParsedUmountCommand> parsed(std::vector<const char*> arguments) {
  arguments.insert(arguments.begin(), "rurifs-umount");
  return UmountCli::parse(static_cast<int>(arguments.size()), arguments.data());
}

void expect_invalid(const Result<ParsedUmountCommand>& result) {
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-123-01
TEST(UmountCliTest, ParsesTheMountpoint) {
  const Result<ParsedUmountCommand> result = parsed({"/bd"});

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->mountpoint, "/bd");
}

// TU-123-02
TEST(UmountCliTest, ParsesTheHelpRequest) {
  for (const char* option : {"-h", "--help"}) {
    const Result<ParsedUmountCommand> result = parsed({option});
    ASSERT_NE(result.value_or_null(), nullptr);
    EXPECT_TRUE(result.value_or_null()->help_requested) << option;
  }
}

// TU-123-03
TEST(UmountCliTest, ParsesTheVersionRequest) {
  for (const char* option : {"-V", "--version"}) {
    const Result<ParsedUmountCommand> result = parsed({option});
    ASSERT_NE(result.value_or_null(), nullptr);
    EXPECT_TRUE(result.value_or_null()->version_requested) << option;
  }
}

// TU-123-04
TEST(UmountCliTest, RejectsNoMountpoint) { expect_invalid(parsed({})); }

// TU-123-05
TEST(UmountCliTest, RejectsAnUnknownOption) { expect_invalid(parsed({"-z", "/bd"})); }

// TU-123-06
TEST(UmountCliTest, RejectsTwoMountpoints) { expect_invalid(parsed({"/a", "/b"})); }

// TU-123-26
TEST(UmountCliTest, RejectsAnEmptyArgumentList) { expect_invalid(UmountCli::parse(0, nullptr)); }

// TU-123-07
TEST(UmountCliTest, ExplainsTheExitStatusesInTheUsage) {
  std::ostringstream out;

  UmountCli::write_usage(out);

  EXPECT_NE(out.str().find("\n  0  "), std::string::npos);
  EXPECT_NE(out.str().find("\n  1  "), std::string::npos);
  EXPECT_NE(out.str().find("\n  2  "), std::string::npos);
}

// TU-123-27
TEST(UmountCliTest, WritesTheVersion) {
  std::ostringstream out;

  UmountCli::write_version(out);

  EXPECT_EQ(out.str(), "rurifs-umount " + std::string{kVersion} + "\n");
}

// TU-123-08
TEST(UmountCliTest, SucceedsWhenTheRecordingSucceeded) {
  Umount umount;

  EXPECT_EQ(umount.run(), kUmountExitSuccess);
  EXPECT_EQ(umount.calls.unmounted, "/home/u/bd");
  EXPECT_EQ(umount.sockets.connected_name, unmount_endpoint_name("rurifs-1"));
}

// TU-123-09
TEST(UmountCliTest, ShowsTheReasonWhenTheRecordingFailed) {
  Umount umount;
  umount.sockets.reply = message_of(UnmountOutcome::kNotFlushed);

  EXPECT_EQ(umount.run(), kUmountExitUnconfirmed);
  EXPECT_NE(umount.err.str().find(umount.sockets.reply), std::string::npos);
}

// TU-123-10
TEST(UmountCliTest, CannotConfirmWhenTheConnectionEndsWithoutAResult) {
  for (const long received : {0L, -1L}) {
    Umount umount;
    umount.sockets.received_without_text = received;

    EXPECT_EQ(umount.run(), kUmountExitUnconfirmed) << received;
    EXPECT_FALSE(umount.err.str().empty()) << received;
  }
}

// TU-123-11
TEST(UmountCliTest, SendsNoSignalWhenTheUnmountFails) {
  Umount umount;
  umount.calls.refusal = "fusermount3 failed";

  EXPECT_EQ(umount.run(), kUmountExitNotUnmounted);
  EXPECT_TRUE(umount.calls.signalled_fds.empty());
}

// TU-123-30
TEST(UmountCliTest, ShowsWhyTheUnmountFailed) {
  Umount umount;
  umount.calls.refusal = "cannot run fusermount3: No such file or directory";

  static_cast<void>(umount.run());

  EXPECT_NE(umount.err.str().find(umount.calls.refusal), std::string::npos);
}

// TU-123-12
TEST(UmountCliTest, ListsTheOtherPlacesOfTheSameMount) {
  Umount umount;
  umount.calls.after = {{"/srv/share", "rurifs-1", kOwner}, {"/srv/more", "rurifs-1", kOwner}};

  EXPECT_EQ(umount.run(), kUmountExitUnconfirmed);
  EXPECT_NE(umount.err.str().find("/srv/share"), std::string::npos);
  EXPECT_NE(umount.err.str().find("/srv/more"), std::string::npos);
}

// TU-123-29
TEST(UmountCliTest, SendsNoSignalWhileAnotherPlaceIsMounted) {
  Umount umount;
  umount.calls.after = {{"/srv/share", "rurifs-1", kOwner}};

  static_cast<void>(umount.run());

  EXPECT_TRUE(umount.calls.signalled_fds.empty());
}

// TU-123-25
TEST(UmountCliTest, IgnoresOtherMounts) {
  Umount umount;
  umount.calls.after = {{"/home/u/other", "rurifs-2", kOwner}};

  EXPECT_EQ(umount.run(), kUmountExitSuccess);
}

// アンマウントせずに終わることを確かめる
void expect_untouched(Umount& umount) {
  EXPECT_EQ(umount.run(), kUmountExitNotUnmounted);
  EXPECT_TRUE(umount.calls.unmounted.empty());
  EXPECT_FALSE(umount.err.str().empty());
}

// TU-123-13
TEST(UmountCliTest, LeavesAPathThatCannotBeResolved) {
  Umount umount;
  umount.calls.fails_to_resolve = true;
  expect_untouched(umount);
}

// TU-123-14
TEST(UmountCliTest, LeavesADirectoryThatIsNotMounted) {
  Umount umount;
  umount.calls.before = {{"/elsewhere", "rurifs-1", kOwner}};
  expect_untouched(umount);
}

// TU-123-15
TEST(UmountCliTest, LeavesAMountThatIsNotFuse) {
  Umount umount;
  umount.calls.before = {{"/home/u/bd", "/dev/sda1", std::nullopt}};
  expect_untouched(umount);
}

// TU-123-16
TEST(UmountCliTest, WaitsForTheEndpointToOpen) {
  Umount umount;
  umount.sockets.failing_connects = 1;
  umount.sockets.error = ECONNREFUSED;

  EXPECT_EQ(umount.run(), kUmountExitSuccess);
  EXPECT_EQ(umount.sockets.waits, 1);
}

// TU-123-17
TEST(UmountCliTest, GivesUpWhenNobodyListens) {
  Umount umount;
  umount.sockets.failing_connects = std::numeric_limits<int>::max();
  umount.sockets.error = ECONNREFUSED;
  expect_untouched(umount);
  EXPECT_EQ(umount.sockets.connects, UmountCli::kConnectAttempts);
}

// TU-123-18
TEST(UmountCliTest, DoesNotRetryAfterAnotherConnectionError) {
  Umount umount;
  umount.sockets.failing_connects = std::numeric_limits<int>::max();
  umount.sockets.error = EACCES;
  expect_untouched(umount);
  EXPECT_EQ(umount.sockets.connects, 1);
}

// TU-123-19
TEST(UmountCliTest, LeavesTheMountWithoutASocket) {
  Umount umount;
  umount.sockets.fails_to_open = true;
  expect_untouched(umount);
}

// TU-123-20
TEST(UmountCliTest, LeavesTheMountWhenThePeerIsUnknown) {
  Umount umount;
  umount.sockets.fails_to_identify = true;
  expect_untouched(umount);
}

// TU-123-21
TEST(UmountCliTest, LeavesTheMountWhenThePeerBelongsToAnotherUser) {
  Umount umount;
  umount.sockets.peer.uid = kOwner + 1;
  expect_untouched(umount);
}

// TU-123-22
TEST(UmountCliTest, LeavesTheMountWhenTheProcessCannotBeOpened) {
  Umount umount;
  umount.calls.fails_to_open_process = true;
  expect_untouched(umount);
}

// TU-123-23
TEST(UmountCliTest, TellsThatItIsWaitingBeforeTheResultArrives) {
  Umount umount;
  umount.sockets.watched = &umount.out;

  static_cast<void>(umount.run());

  EXPECT_NE(umount.sockets.shown_before_receive.find("waiting"), std::string::npos);
}

// TU-123-28
TEST(UmountCliTest, SignalsTheProcessOnceAfterTheUnmount) {
  Umount umount;

  static_cast<void>(umount.run());

  EXPECT_EQ(umount.calls.opened_pid, kPeerPid);
  EXPECT_EQ(umount.calls.signalled_fds, std::vector<int>{umount.calls.process_fd});
  EXPECT_EQ(umount.calls.unmounts_before_signal, 1);
}

// TU-123-24
TEST(UmountCliTest, ClosesWhatItOpened) {
  Umount umount;

  static_cast<void>(umount.run());

  EXPECT_TRUE(umount.sockets.open_fds.empty());
}

}  // namespace
}  // namespace rurifs
