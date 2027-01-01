#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <system_error>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/umount/umount_calls.hpp"

namespace rurifs {
namespace {

class PosixUmountCallsTest : public testing::Test {
 protected:
  void SetUp() override {
    directory_ = std::filesystem::canonical(std::filesystem::temp_directory_path()) /
                 ("rurifs-umount-" + std::to_string(::getpid()) + "-" +
                  testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::create_directories(directory_);
  }
  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }

  // `body` を実行するシェルスクリプトを作り、そのパスを返す
  [[nodiscard]] std::string script(const std::string& body) const {
    const std::filesystem::path path = directory_ / "program";
    {
      std::ofstream out(path);
      out << "#!/bin/sh\n" << body << '\n';
    }
    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    return path.string();
  }

  [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }

 private:
  std::filesystem::path directory_;
};

// TU-124-01
TEST_F(PosixUmountCallsTest, ResolvesSymlinksAndDots) {
  std::filesystem::create_directory(directory() / "real");
  std::filesystem::create_symlink(directory() / "real", directory() / "link");
  PosixUmountCalls calls;

  const Result<std::string> resolved = calls.canonical_path((directory() / "." / "link").string());

  ASSERT_NE(resolved.value_or_null(), nullptr);
  EXPECT_EQ(*resolved.value_or_null(), (directory() / "real").string());
}

// TU-124-02
TEST_F(PosixUmountCallsTest, FailsToResolveAMissingPath) {
  PosixUmountCalls calls;

  const Result<std::string> resolved = calls.canonical_path((directory() / "missing").string());

  ASSERT_NE(resolved.error_if_failed(), nullptr);
  EXPECT_EQ(resolved.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-124-03
TEST_F(PosixUmountCallsTest, SucceedsWhenTheProgramSucceeds) {
  PosixUmountCalls calls(script("exit 0"));

  const Result<void> result = calls.unmount("/bd");

  EXPECT_EQ(result.error_if_failed(), nullptr);
}

// TU-124-04
TEST_F(PosixUmountCallsTest, NamesTheProgramThatCannotBeRun) {
  const std::string program = (directory() / "missing").string();
  PosixUmountCalls calls(program);

  const Result<void> result = calls.unmount("/bd");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kHostIo);
  EXPECT_NE(result.error_if_failed()->detail.find(program), std::string::npos);
}

// TU-124-05
TEST_F(PosixUmountCallsTest, FailsWhenASignalEndsTheProgram) {
  PosixUmountCalls calls(script("kill -KILL $$"));

  const Result<void> result = calls.unmount("/bd");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kHostIo);
}

// TU-124-09
TEST_F(PosixUmountCallsTest, FailsWhenTheProgramFails) {
  PosixUmountCalls calls(script("exit 1"));

  const Result<void> result = calls.unmount("/bd");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kHostIo);
}

// TU-124-11
TEST_F(PosixUmountCallsTest, NoticesAFailureWhenTheParentIgnoredSigchld) {
  PosixUmountCalls calls(script("exit 1"));
  const auto previous = std::signal(SIGCHLD, SIG_IGN);

  const Result<void> result = calls.unmount("/bd");

  std::signal(SIGCHLD, previous);
  EXPECT_NE(result.error_if_failed(), nullptr);
}

// TU-124-10
TEST_F(PosixUmountCallsTest, PassesTheMountpointToTheProgram) {
  const std::filesystem::path output = directory() / "arguments";
  PosixUmountCalls calls(script("echo \"$@\" > '" + output.string() + "'"));

  const Result<void> result = calls.unmount("/my disc");

  ASSERT_EQ(result.error_if_failed(), nullptr);
  std::ifstream in(output);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), "-u /my disc\n");
}

// TU-124-06
TEST_F(PosixUmountCallsTest, EndsAProcessWithSigterm) {
  const ::pid_t child = ::fork();
  if (child == 0) {
    ::pause();
    ::_exit(0);
  }
  ASSERT_GT(child, 0);
  PosixUmountCalls calls;

  const int process = calls.open_process(child);
  calls.ask_to_finish(process);

  int status = 0;
  ::waitpid(child, &status, 0);
  ::close(process);
  EXPECT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGTERM);
}

// TU-124-07
TEST_F(PosixUmountCallsTest, CannotOpenAMissingProcess) {
  PosixUmountCalls calls;

  EXPECT_LT(calls.open_process(std::numeric_limits<int>::max()), 0);
}

// TU-124-08
TEST_F(PosixUmountCallsTest, ListsTheMounts) {
  PosixUmountCalls calls;

  const std::vector<MountEntry> mounts = calls.mount_table();

  EXPECT_NE(mount_at(mounts, "/"), nullptr);
}

}  // namespace
}  // namespace rurifs
