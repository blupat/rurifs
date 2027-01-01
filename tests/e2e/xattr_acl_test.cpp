#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "support/e2e/dos_attributes.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/writable_image.hpp"

namespace rurifs::e2e {
namespace {

constexpr std::size_t kLargeValue = std::size_t{64} * 1024;
constexpr std::uint16_t kUserObj = 0x01;
constexpr std::uint16_t kUser = 0x02;
constexpr std::uint16_t kGroupObj = 0x04;
constexpr std::uint16_t kMask = 0x10;
constexpr std::uint16_t kOther = 0x20;
constexpr std::uint32_t kUndefinedId = 0xFFFFFFFFU;

class XattrAclTest : public ::testing::TestWithParam<int> {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    std::ranges::replace(name, '/', '-');
    image_ = std::make_unique<WritableImage>(GetParam(), "xattr-" + name);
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

  [[nodiscard]] std::string path(std::string_view name) const {
    return (mounted_->mountpoint() / std::string{name}).string();
  }

  std::unique_ptr<WritableImage> image_;
  std::unique_ptr<MountedImage> mounted_;
};

INSTANTIATE_TEST_SUITE_P(Media, XattrAclTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

bool make_file(const std::string& path) {
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  return fd >= 0 && ::close(fd) == 0;
}

int set(const std::string& path, const char* name, const std::vector<char>& value) {
  return ::setxattr(path.c_str(), name, value.data(), value.size(), 0);
}

// 値を読む。無ければ空で、`error` に errno を入れる
std::vector<char> get(const std::string& path, const char* name, int& error) {
  std::vector<char> value(kLargeValue);
  const ::ssize_t got = ::getxattr(path.c_str(), name, value.data(), value.size());
  error = got < 0 ? errno : 0;
  value.resize(got < 0 ? 0 : static_cast<std::size_t>(got));
  return value;
}

void push_le(std::vector<char>& out, std::uint32_t value, std::size_t width) {
  for (std::size_t index = 0; index < width; ++index) {
    out.push_back(static_cast<char>((value >> (8 * index)) & 0xFFU));
  }
}

// 名前付きのユーザー（自分）と MASK を持つ ACL。MASK は r-x
std::vector<char> named_acl() {
  std::vector<char> value;
  push_le(value, 2, 4);
  const std::vector<std::array<std::uint32_t, 3>> entries{{kUserObj, 7, kUndefinedId},
                                                          {kUser, 6, ::getuid()},
                                                          {kGroupObj, 4, kUndefinedId},
                                                          {kMask, 5, kUndefinedId},
                                                          {kOther, 0, kUndefinedId}};
  for (const std::array<std::uint32_t, 3>& entry : entries) {
    push_le(value, entry[0], 2);
    push_le(value, entry[1], 2);
    push_le(value, entry[2], 4);
  }
  return value;
}

// TE-11-01
TEST_P(XattrAclTest, KeepsAUserXattrAcrossARemount) {
  mount();
  ASSERT_TRUE(make_file(path("f")));
  const std::vector<char> value{'a', 'b', 'c'};
  ASSERT_EQ(set(path("f"), "user.a", value), 0);

  remount();

  int error = 0;
  EXPECT_EQ(get(path("f"), "user.a", error), value);
  EXPECT_EQ(error, 0);
}

// TE-11-02
TEST_P(XattrAclTest, KeepsARemovalAcrossARemount) {
  mount();
  ASSERT_TRUE(make_file(path("f")));
  ASSERT_EQ(set(path("f"), "user.a", {'a'}), 0);
  remount();
  ASSERT_EQ(::removexattr(path("f").c_str(), "user.a"), 0);

  remount();

  int error = 0;
  static_cast<void>(get(path("f"), "user.a", error));
  EXPECT_EQ(error, ENODATA);
}

// TE-11-03
TEST_P(XattrAclTest, KeepsALargeValueAcrossARemount) {
  mount();
  ASSERT_TRUE(make_file(path("f")));
  std::vector<char> value(kLargeValue);
  for (std::size_t index = 0; index < value.size(); ++index) {
    value[index] = static_cast<char>(index % 251);
  }
  ASSERT_EQ(set(path("f"), "user.big", value), 0);

  remount();

  int error = 0;
  EXPECT_EQ(get(path("f"), "user.big", error), value);
}

// TE-11-04
TEST_P(XattrAclTest, KeepsAnAccessAclAndItsGroupBits) {
  mount();
  ASSERT_TRUE(make_file(path("f")));
  const std::vector<char> acl = named_acl();
  ASSERT_EQ(set(path("f"), "system.posix_acl_access", acl), 0);

  remount();

  struct stat attributes{};
  ASSERT_EQ(::stat(path("f").c_str(), &attributes), 0);
  EXPECT_EQ(attributes.st_mode & 0777U, 0750U);
  int error = 0;
  EXPECT_EQ(get(path("f"), "system.posix_acl_access", error), acl);
}

// TE-11-05
TEST_P(XattrAclTest, InheritsTheDefaultAcl) {
  mount();
  ASSERT_EQ(::mkdir(path("d").c_str(), 0755), 0);
  ASSERT_EQ(set(path("d"), "system.posix_acl_default", named_acl()), 0);
  ASSERT_TRUE(make_file(path("d/f")));
  ASSERT_EQ(::mkdir(path("d/e").c_str(), 0755), 0);

  remount();

  int error = 0;
  EXPECT_FALSE(get(path("d/f"), "system.posix_acl_access", error).empty());
  EXPECT_FALSE(get(path("d/e"), "system.posix_acl_access", error).empty());
  EXPECT_EQ(get(path("d/e"), "system.posix_acl_default", error), named_acl());
}

// TE-11-06
TEST_P(XattrAclTest, ReadsTheCreationTimeFromTheDosAttributes) {
  // Given
  mount();
  const FileTime before = now_in_microseconds();
  ASSERT_TRUE(make_file(path("f")));
  const FileTime after = now_in_microseconds();

  // When
  int error = 0;
  const std::vector<char> value = get(path("f"), kDosAttribName, error);

  // Then
  const std::optional<FileTime> created = creation_time_of(value);
  ASSERT_TRUE(created.has_value()) << error;
  EXPECT_LE(before, *created);
  EXPECT_LE(*created, after);
}

// TE-11-07
TEST_P(XattrAclTest, DoesNotListTheDosAttributes) {
  // Given
  mount();
  ASSERT_TRUE(make_file(path("f")));
  ASSERT_EQ(::mkdir(path("d").c_str(), 0755), 0);

  // When
  const ::ssize_t file_names = ::listxattr(path("f").c_str(), nullptr, 0);
  const ::ssize_t directory_names = ::listxattr(path("d").c_str(), nullptr, 0);

  // Then
  EXPECT_EQ(file_names, 0);
  EXPECT_EQ(directory_names, 0);
}

// TE-11-08
TEST_P(XattrAclTest, KeepsTheDosAttributesAcrossARemount) {
  // Given
  mount();
  ASSERT_TRUE(make_file(path("f")));
  int error = 0;
  const std::vector<char> before = get(path("f"), kDosAttribName, error);
  ASSERT_EQ(before.size(), kDosAttribBytes);

  // When
  remount();

  // Then
  EXPECT_EQ(get(path("f"), kDosAttribName, error), before);
}

}  // namespace
}  // namespace rurifs::e2e
