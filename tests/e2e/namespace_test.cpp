#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/writable_image.hpp"

namespace rurifs::e2e {
namespace {

class NamespaceTest : public ::testing::TestWithParam<int> {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    std::ranges::replace(name, '/', '-');
    image_ = std::make_unique<WritableImage>(GetParam(), "namespace-" + name);
    ASSERT_TRUE(image_->is_ready());
  }

  void TearDown() override {
    mounted_.reset();
    image_.reset();
  }

  void mount() { mounted_ = std::make_unique<MountedImage>(image_->path()); }

  void remount() {
    ASSERT_EQ(mounted_->unmount(), 0);
    mount();
  }

  [[nodiscard]] std::filesystem::path path(std::string_view name) const {
    return mounted_->mountpoint() / std::string{name};
  }

  std::unique_ptr<WritableImage> image_;
  std::unique_ptr<MountedImage> mounted_;
};

INSTANTIATE_TEST_SUITE_P(Media, NamespaceTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

bool put(const std::filesystem::path& path, std::string_view content) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) {
    return false;
  }
  const ::ssize_t written = ::write(fd, content.data(), content.size());
  return ::close(fd) == 0 && std::cmp_equal(written, content.size());
}

std::string get(const std::filesystem::path& path) {
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) {
    return {};
  }
  std::array<char, 256> buffer{};
  const ::ssize_t got = ::read(fd, buffer.data(), buffer.size());
  ::close(fd);
  return got < 0 ? std::string{} : std::string(buffer.data(), static_cast<std::size_t>(got));
}

bool is_present(const std::filesystem::path& path) {
  struct stat attributes{};
  return ::lstat(path.c_str(), &attributes) == 0;
}

// 別のプロセスで lstat(2) し、種類・リンクの数・サイズが期待どおりか。
bool seen_by_another_process(const std::filesystem::path& path, mode_t type, nlink_t links,
                             off_t size) {
  const ::pid_t pid = ::fork();
  if (pid == 0) {
    struct stat attributes{};
    const bool is_expected = ::lstat(path.c_str(), &attributes) == 0 &&
                             (attributes.st_mode & S_IFMT) == type &&
                             attributes.st_nlink == links && attributes.st_size == size;
    ::_exit(is_expected ? 0 : 1);
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void build_tree(const std::filesystem::path& root) {
  ASSERT_EQ(::mkdir((root / "d").c_str(), 0755), 0);
  ASSERT_TRUE(put(root / "d" / "f", "hello"));
  ASSERT_EQ(::symlink("f", (root / "d" / "l").c_str()), 0);
  ASSERT_EQ(::link((root / "d" / "f").c_str(), (root / "d" / "g").c_str()), 0);
}

// TE-08-01
TEST_P(NamespaceTest, AnotherProcessSeesTheChangesAtOnce) {
  mount();

  build_tree(mounted_->mountpoint());

  EXPECT_TRUE(seen_by_another_process(path("d/f"), S_IFREG, 2, 5));
  EXPECT_TRUE(seen_by_another_process(path("d/g"), S_IFREG, 2, 5));
  EXPECT_TRUE(seen_by_another_process(path("d/l"), S_IFLNK, 1, 1));
  struct stat directory{};
  ASSERT_EQ(::stat(path("d").c_str(), &directory), 0);
  EXPECT_TRUE(S_ISDIR(directory.st_mode));
}

// TE-08-02
TEST_P(NamespaceTest, ReadsTheTreeAgainAfterRemounting) {
  mount();
  build_tree(mounted_->mountpoint());

  remount();

  EXPECT_EQ(get(path("d/f")), "hello");
  EXPECT_EQ(get(path("d/g")), "hello");
  std::array<char, 16> target{};
  const ::ssize_t length = ::readlink(path("d/l").c_str(), target.data(), target.size());
  ASSERT_EQ(length, 1);
  EXPECT_EQ(target[0], 'f');
  struct stat attributes{};
  ASSERT_EQ(::stat(path("d/f").c_str(), &attributes), 0);
  EXPECT_EQ(attributes.st_nlink, 2U);
}

// TE-08-03
TEST_P(NamespaceTest, KeepsTheInodeNumberAcrossARemount) {
  mount();
  build_tree(mounted_->mountpoint());
  struct stat before{};
  ASSERT_EQ(::stat(path("d/f").c_str(), &before), 0);

  remount();

  struct stat after{};
  ASSERT_EQ(::stat(path("d/f").c_str(), &after), 0);
  EXPECT_EQ(after.st_ino, before.st_ino);
}

// TE-08-04
TEST_P(NamespaceTest, RenamesSurviveARemount) {
  mount();
  ASSERT_TRUE(put(path("a"), "a"));
  ASSERT_TRUE(put(path("b"), "b"));
  ASSERT_TRUE(put(path("c"), "new"));
  ASSERT_TRUE(put(path("t"), "old"));
  ASSERT_EQ(::mkdir(path("x").c_str(), 0755), 0);

  ASSERT_EQ(::rename(path("a").c_str(), path("a2").c_str()), 0);
  ASSERT_EQ(::rename(path("b").c_str(), path("x/b").c_str()), 0);
  ASSERT_EQ(::rename(path("c").c_str(), path("t").c_str()), 0);
  remount();

  EXPECT_EQ(get(path("a2")), "a");
  EXPECT_FALSE(is_present(path("a")));
  EXPECT_EQ(get(path("x/b")), "b");
  EXPECT_FALSE(is_present(path("b")));
  EXPECT_EQ(get(path("t")), "new");
  EXPECT_FALSE(is_present(path("c")));
}

// TE-08-05
TEST_P(NamespaceTest, AnUnlinkedOpenFileStaysUsable) {
  mount();
  ASSERT_TRUE(put(path("f"), ""));
  const int fd = ::open(path("f").c_str(), O_RDWR);
  ASSERT_GE(fd, 0);

  ASSERT_EQ(::unlink(path("f").c_str()), 0);
  const std::string_view data = "still here";
  const ::ssize_t written = ::pwrite(fd, data.data(), data.size(), 0);
  std::array<char, 16> buffer{};
  const ::ssize_t got = ::pread(fd, buffer.data(), data.size(), 0);
  ::close(fd);

  EXPECT_TRUE(std::cmp_equal(written, data.size()));
  ASSERT_TRUE(std::cmp_equal(got, data.size()));
  EXPECT_EQ(std::string_view(buffer.data(), data.size()), data);
  EXPECT_FALSE(is_present(path("f")));
  remount();
  EXPECT_FALSE(is_present(path("f")));
}

// TE-08-06
TEST_P(NamespaceTest, RemovalsSurviveARemount) {
  mount();
  ASSERT_EQ(::mkdir(path("full").c_str(), 0755), 0);
  ASSERT_TRUE(put(path("full/inner"), "x"));
  ASSERT_EQ(::mkdir(path("empty").c_str(), 0755), 0);
  ASSERT_TRUE(put(path("gone"), "x"));

  const int refused = ::rmdir(path("full").c_str());
  const int refused_errno = errno;
  ASSERT_EQ(::rmdir(path("empty").c_str()), 0);
  ASSERT_EQ(::unlink(path("gone").c_str()), 0);
  remount();

  EXPECT_EQ(refused, -1);
  EXPECT_EQ(refused_errno, ENOTEMPTY);
  EXPECT_TRUE(is_present(path("full/inner")));
  EXPECT_FALSE(is_present(path("empty")));
  EXPECT_FALSE(is_present(path("gone")));
}

// TE-08-07
TEST_P(NamespaceTest, RefusesToMakeAFifo) {
  mount();

  const int made = ::mkfifo(path("fifo").c_str(), 0644);

  EXPECT_EQ(made, -1);
  EXPECT_EQ(errno, EROFS);
}

std::size_t count_names(const std::filesystem::path& directory) {
  return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator(directory),
                                                std::filesystem::directory_iterator()));
}

// TE-08-08
TEST_P(NamespaceTest, ShowsEveryNameOfADirectoryGrownBeyondOneMebibyte) {
  // Given
  constexpr std::size_t kFirst = 200;
  constexpr std::size_t kAdded = 8500;
  constexpr std::size_t kNameBytes = 250;
  const BlankImage blank(GetParam(), "large-directory");
  ASSERT_EQ(format_image(blank.path()).exit_code, 0);
  mounted_ = std::make_unique<MountedImage>(blank.path());
  ASSERT_EQ(::mkdir(path("d").c_str(), 0755), 0);
  ASSERT_TRUE(put(path("d/f"), "hello"));
  for (std::size_t index = 1; index < kFirst; ++index) {
    ASSERT_EQ(::link(path("d/f").c_str(), path("d/" + std::to_string(index)).c_str()), 0);
  }
  ASSERT_EQ(mounted_->unmount(), 0);
  mounted_ = std::make_unique<MountedImage>(blank.path());

  // When
  for (std::size_t index = 0; index < kAdded; ++index) {
    std::string name = std::to_string(index);
    name.resize(kNameBytes, 'n');
    ASSERT_EQ(::link(path("d/f").c_str(), path("d/" + name).c_str()), 0);
  }
  ASSERT_EQ(mounted_->unmount(), 0);
  mounted_ = std::make_unique<MountedImage>(blank.path());

  // Then
  EXPECT_EQ(count_names(path("d")), kFirst + kAdded);
  EXPECT_TRUE(put(path("d/new"), "x"));
  mounted_.reset();
}

}  // namespace
}  // namespace rurifs::e2e
