#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <set>
#include <string>

#include "rurifs/device/file_calls.hpp"

namespace rurifs {
namespace {

class PosixFileCallsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-file-calls-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    directory_ = pattern;
  }

  void TearDown() override { std::filesystem::remove_all(directory_); }

  [[nodiscard]] std::string path(const char* name) const { return (directory_ / name).string(); }

  PosixFileCalls calls_;
  std::filesystem::path directory_;
};

// TU-99-01
TEST_F(PosixFileCallsTest, WritesAndReadsBackAFile) {
  const std::string file = path("a");
  const int writer = calls_.open_file(file.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
  ASSERT_GE(writer, 0);
  const std::array<char, 3> text{'a', 'b', 'c'};
  EXPECT_EQ(calls_.write_some(writer, text.data(), text.size()), 3);
  EXPECT_EQ(calls_.data_sync(writer), 0);
  EXPECT_EQ(calls_.close_file(writer), 0);
  const int reader = calls_.open_file(file.c_str(), O_RDONLY, 0);
  ASSERT_GE(reader, 0);
  std::array<char, 8> read{};
  EXPECT_EQ(calls_.read_some(reader, read.data(), read.size()), 3);
  EXPECT_EQ(read[2], 'c');
  EXPECT_EQ(calls_.close_file(reader), 0);
}

// TU-99-02
TEST_F(PosixFileCallsTest, ReportsTheStatusOfAFile) {
  const std::string file = path("b");
  const int fd = calls_.open_file(file.c_str(), O_WRONLY | O_CREAT, 0600);
  ASSERT_GE(fd, 0);
  const std::array<char, 5> text{};
  ASSERT_EQ(calls_.write_some(fd, text.data(), text.size()), 5);
  ASSERT_EQ(calls_.close_file(fd), 0);
  FileStatus status;
  ASSERT_EQ(calls_.status(file.c_str(), &status), 0);
  EXPECT_EQ(status.mode & 0777U, 0600U);
  EXPECT_EQ(status.uid, calls_.current_uid());
  EXPECT_EQ(status.size, 5U);
  EXPECT_GT(status.modified_ns, 0);
}

// TU-99-03
TEST_F(PosixFileCallsTest, ReportsErrnoForAMissingPath) {
  FileStatus status;
  EXPECT_EQ(calls_.status(path("missing").c_str(), &status), -1);
  EXPECT_EQ(calls_.last_errno(), ENOENT);
}

// TU-99-04
TEST_F(PosixFileCallsTest, MakesChangesAndRemovesADirectory) {
  const std::string sub = path("sub");
  ASSERT_EQ(calls_.make_directory(sub.c_str(), 0700), 0);
  ASSERT_EQ(calls_.change_mode(sub.c_str(), 0750), 0);
  FileStatus status;
  ASSERT_EQ(calls_.status(sub.c_str(), &status), 0);
  EXPECT_EQ(status.mode & 0777U, 0750U);
  EXPECT_TRUE(S_ISDIR(status.mode));
  EXPECT_EQ(calls_.remove_directory(sub.c_str()), 0);
  EXPECT_EQ(calls_.status(sub.c_str(), &status), -1);
}

// TU-99-05
TEST_F(PosixFileCallsTest, RenamesAndRemovesAFile) {
  const std::string from = path("from");
  const std::string to = path("to");
  const int fd = calls_.open_file(from.c_str(), O_WRONLY | O_CREAT, 0600);
  ASSERT_GE(fd, 0);
  ASSERT_EQ(calls_.close_file(fd), 0);
  ASSERT_EQ(calls_.rename_path(from.c_str(), to.c_str()), 0);
  FileStatus status;
  EXPECT_EQ(calls_.status(from.c_str(), &status), -1);
  EXPECT_EQ(calls_.remove_file(to.c_str()), 0);
  EXPECT_EQ(calls_.status(to.c_str(), &status), -1);
}

// TU-99-06
TEST_F(PosixFileCallsTest, ListsTheEntriesOfADirectory) {
  const std::string file = path("x");
  const int fd = calls_.open_file(file.c_str(), O_WRONLY | O_CREAT, 0600);
  ASSERT_GE(fd, 0);
  ASSERT_EQ(calls_.close_file(fd), 0);
  void* listing = calls_.open_directory(directory_.c_str());
  ASSERT_NE(listing, nullptr);
  std::set<std::string> names;
  for (const char* name = calls_.next_entry(listing); name != nullptr;
       name = calls_.next_entry(listing)) {
    names.insert(name);
  }
  EXPECT_EQ(calls_.close_directory(listing), 0);
  EXPECT_TRUE(names.contains("x"));
}

// TU-99-07
TEST_F(PosixFileCallsTest, RefusesASecondExclusiveLock) {
  const std::string file = path("lock");
  const int first = calls_.open_file(file.c_str(), O_RDWR | O_CREAT, 0600);
  const int second = calls_.open_file(file.c_str(), O_RDWR, 0);
  ASSERT_GE(first, 0);
  ASSERT_GE(second, 0);
  EXPECT_EQ(calls_.lock_file(first, LOCK_EX | LOCK_NB), 0);
  EXPECT_EQ(calls_.lock_file(second, LOCK_EX | LOCK_NB), -1);
  EXPECT_EQ(calls_.last_errno(), EWOULDBLOCK);
  EXPECT_EQ(calls_.close_file(second), 0);
  EXPECT_EQ(calls_.close_file(first), 0);
}

// TU-99-08
TEST_F(PosixFileCallsTest, FillsRandomBytes) {
  std::array<std::byte, 16> random{};
  EXPECT_EQ(calls_.get_random(random.data(), random.size()), 16);
}

// TU-99-09
TEST_F(PosixFileCallsTest, LinksAFileUnderAnotherName) {
  const std::string file = path("x");
  const std::string other = path("y");
  const int fd = calls_.open_file(file.c_str(), O_WRONLY | O_CREAT, 0600);
  ASSERT_GE(fd, 0);
  ASSERT_EQ(calls_.write_some(fd, "a", 1), 1);
  ASSERT_EQ(calls_.close_file(fd), 0);

  ASSERT_EQ(calls_.link_path(file.c_str(), other.c_str()), 0);

  FileStatus status;
  ASSERT_EQ(calls_.status(other.c_str(), &status), 0);
  EXPECT_EQ(status.size, 1U);
  EXPECT_EQ(status.links, 2U);
}

}  // namespace
}  // namespace rurifs
