#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "support/e2e/cached_image.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/sha256_file.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace blurayfs::e2e {
namespace {

std::filesystem::path test_image() {
  return ensure_cached_image(
      "mount-and-read", std::string(image::kGeneratorFormatVersion) + "-v1", [] {
        image::ImageBuilder builder;
        builder.with_permissions(image::kAllPermissionsGranted, image::kAllPermissionsGranted);
        return builder.build();
      });
}

std::string read_whole_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::uint64_t blocked_signals(::pid_t pid, const std::string& tid) {
  std::ifstream status("/proc/" + std::to_string(pid) + "/task/" + tid + "/status");
  const std::string prefix = "SigBlk:";
  std::string line;
  while (std::getline(status, line)) {
    if (line.starts_with(prefix)) {
      return std::stoull(line.substr(prefix.size()), nullptr, 16);
    }
  }
  return 0;
}

class MountAndReadTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available in this environment";
    }
    mounted_ = std::make_unique<MountedImage>(test_image());
  }

  std::unique_ptr<MountedImage> mounted_;
};

// TE-01-01
TEST_F(MountAndReadTest, ListsTheRootDirectory) {
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(mounted_->mountpoint())) {
    names.push_back(entry.path().filename().string());
  }
  EXPECT_NE(std::ranges::find(names, std::string{image::kRegularFileName}), names.end());
  EXPECT_NE(std::ranges::find(names, std::string{image::kSubDirectoryName}), names.end());
}

// TE-01-02
TEST_F(MountAndReadTest, ReadsTheRegularFileContent) {
  const std::filesystem::path file = mounted_->mountpoint() / std::string{image::kRegularFileName};
  EXPECT_EQ(read_whole_file(file), std::string{image::kRegularFileContent});
}

// TE-01-03
TEST_F(MountAndReadTest, CopiesTheRegularFile) {
  const std::filesystem::path source =
      mounted_->mountpoint() / std::string{image::kRegularFileName};
  const std::filesystem::path destination =
      std::filesystem::temp_directory_path() / "blurayfs-e2e-copy.txt";
  std::filesystem::copy_file(source, destination,
                             std::filesystem::copy_options::overwrite_existing);
  EXPECT_EQ(read_whole_file(destination), std::string{image::kRegularFileContent});
  std::filesystem::remove(destination);
}

// TE-01-04
TEST_F(MountAndReadTest, FindsAllEntriesRecursively) {
  std::size_t count = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(mounted_->mountpoint())) {
    static_cast<void>(entry);
    ++count;
  }
  // FILE.TXT・DIR・EXTERN.TXT の 3 エントリが見つかる（DIR の中身は空）。
  EXPECT_EQ(count, 3U);
}

// TE-01-05
TEST_F(MountAndReadTest, MatchesTheExpectedSha256) {
  const std::filesystem::path file = mounted_->mountpoint() / std::string{image::kRegularFileName};
  const std::filesystem::path reference =
      std::filesystem::temp_directory_path() / "blurayfs-e2e-reference.txt";
  {
    std::ofstream out(reference, std::ios::binary | std::ios::trunc);
    out << image::kRegularFileContent;
  }
  const std::string expected = sha256_of(reference);
  const std::string actual = sha256_of(file);
  std::filesystem::remove(reference);
  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(actual, expected);
}

// TE-01-06
TEST_F(MountAndReadTest, UnmountsWithExitCodeZero) { EXPECT_EQ(mounted_->unmount(), 0); }

// TE-01-12
TEST_F(MountAndReadTest, UnmountsWithExitCodeZeroOnSigterm) {
  EXPECT_EQ(mounted_->stop_with_signal(SIGTERM), 0);
  EXPECT_FALSE(mounted_->left_mounted_after_signal());
}

// TE-01-13
TEST_F(MountAndReadTest, StartsEveryOtherThreadWithTheSessionSignalsBlocked) {
  // 要求に応答があれば、待ち受けのスレッドを起こした後のセッションループが動いている
  ASSERT_FALSE(std::filesystem::is_empty(mounted_->mountpoint()));
  const ::pid_t pid = mounted_->daemon_pid();
  const std::uint64_t session_signals = (std::uint64_t{1} << (SIGHUP - 1)) |
                                        (std::uint64_t{1} << (SIGINT - 1)) |
                                        (std::uint64_t{1} << (SIGTERM - 1));
  int checked = 0;
  for (const auto& entry :
       std::filesystem::directory_iterator("/proc/" + std::to_string(pid) + "/task")) {
    const std::string tid = entry.path().filename().string();
    if (tid == std::to_string(pid)) {
      continue;
    }
    ++checked;
    EXPECT_EQ(blocked_signals(pid, tid) & session_signals, session_signals) << "tid " << tid;
  }
  EXPECT_GT(checked, 0);
}

// TE-01-07
TEST_F(MountAndReadTest, AppearsAsReadOnlyInProcMounts) {
  std::ifstream mounts("/proc/mounts");
  std::string line;
  bool found = false;
  while (std::getline(mounts, line)) {
    if (line.find(mounted_->mountpoint().string()) != std::string::npos) {
      found = true;
      EXPECT_NE(line.find("ro,"), std::string::npos) << line;
    }
  }
  EXPECT_TRUE(found);
}

// TE-01-08
TEST_F(MountAndReadTest, RejectsOpeningForWrite) {
  const std::filesystem::path file = mounted_->mountpoint() / std::string{image::kRegularFileName};
  const int fd = ::open(file.c_str(), O_WRONLY);
  const int open_errno = errno;
  EXPECT_LT(fd, 0);
  EXPECT_EQ(open_errno, EROFS);
  if (fd >= 0) {
    ::close(fd);
  }
}

// TE-01-09
TEST_F(MountAndReadTest, RejectsUnlink) {
  const std::filesystem::path file = mounted_->mountpoint() / std::string{image::kRegularFileName};
  const int result = ::unlink(file.c_str());
  const int unlink_errno = errno;
  EXPECT_NE(result, 0);
  EXPECT_EQ(unlink_errno, EROFS);
}

// TE-01-10
TEST_F(MountAndReadTest, ReadsAFileStoredOutsideTheIcb) {
  const std::filesystem::path file = mounted_->mountpoint() / std::string{image::kExternalFileName};
  EXPECT_EQ(read_whole_file(file), std::string{image::kExternalFileContent});
}

}  // namespace
}  // namespace blurayfs::e2e
