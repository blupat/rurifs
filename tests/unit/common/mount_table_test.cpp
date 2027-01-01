#include "rurifs/common/mount_table.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace rurifs {
namespace {

std::vector<MountEntry> parsed(const std::string& text) {
  std::istringstream table(text);
  return parse_mount_table(table);
}

// TU-118-01
TEST(MountTableTest, ReadsAFuseMount) {
  const std::vector<MountEntry> mounts =
      parsed("99 32 0:45 / /home/u/bd rw,nosuid - fuse rurifs-1 rw,user_id=1000,group_id=100\n");

  ASSERT_EQ(mounts.size(), 1U);
  EXPECT_EQ(mounts[0].source, "rurifs-1");
  EXPECT_EQ(mounts[0].mountpoint, "/home/u/bd");
  EXPECT_EQ(mounts[0].user_id, std::optional<std::uint32_t>{1000});
}

// TU-118-02
TEST(MountTableTest, HasNoUserIdForAnotherFileSystem) {
  const std::vector<MountEntry> mounts = parsed("32 1 8:1 / / rw - ext4 /dev/sda1 rw\n");

  ASSERT_EQ(mounts.size(), 1U);
  EXPECT_FALSE(mounts[0].user_id.has_value());
}

// TU-118-03
TEST(MountTableTest, SkipsOptionalFields) {
  const std::vector<MountEntry> mounts =
      parsed("99 32 0:45 / /bd rw shared:1 master:2 - fuse rurifs rw,user_id=7\n");

  ASSERT_EQ(mounts.size(), 1U);
  EXPECT_EQ(mounts[0].user_id, std::optional<std::uint32_t>{7});
}

// TU-118-04
TEST(MountTableTest, DecodesAnEscapedSpace) {
  const std::vector<MountEntry> mounts =
      parsed("99 32 0:45 / /my\\040disc rw - fuse rurifs rw,user_id=7\n");

  ASSERT_EQ(mounts.size(), 1U);
  EXPECT_EQ(mounts[0].mountpoint, "/my disc");
}

// TU-118-05
TEST(MountTableTest, SkipsAShortLine) {
  const std::vector<MountEntry> mounts =
      parsed("99 32 0:45\n32 1 8:1 / / rw - ext4 /dev/sda1 rw\n");

  ASSERT_EQ(mounts.size(), 1U);
  EXPECT_EQ(mounts[0].mountpoint, "/");
}

// TU-118-06
TEST(MountTableTest, SkipsALineWithoutTheSeparator) {
  EXPECT_TRUE(parsed("99 32 0:45 / /bd rw shared:1 fuse rurifs rw\n").empty());
}

// TU-118-07
TEST(MountTableTest, KeepsABackslashThatIsNotAnEscape) {
  const std::vector<MountEntry> mounts =
      parsed("99 32 0:45 / /a\\09b\\4 rw - fuse rurifs rw,user_id=7\n");

  ASSERT_EQ(mounts.size(), 1U);
  EXPECT_EQ(mounts[0].mountpoint, "/a\\09b\\4");
}

// TU-118-08
TEST(MountTableTest, HasNoUserIdWhenTheValueIsNotANumber) {
  const std::vector<MountEntry> mounts = parsed("99 32 0:45 / /bd rw - fuse rurifs rw,user_id=x\n");

  ASSERT_EQ(mounts.size(), 1U);
  EXPECT_FALSE(mounts[0].user_id.has_value());
}

// TU-118-09
TEST(MountTableTest, FindsTheTopmostMount) {
  const std::vector<MountEntry> mounts{{"/bd", "first", std::nullopt},
                                       {"/bd", "second", std::nullopt},
                                       {"/other", "third", std::nullopt}};

  const MountEntry* found = mount_at(mounts, "/bd");

  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->source, "second");
}

// TU-118-10
TEST(MountTableTest, FindsNothingAtAnotherPlace) {
  const std::vector<MountEntry> mounts{{"/bd", "first", std::nullopt}};

  EXPECT_EQ(mount_at(mounts, "/b"), nullptr);
}

// TU-118-11
TEST(MountTableTest, ReadsTheMountsOfThisProcess) {
  const std::vector<MountEntry> mounts = read_mount_table();

  EXPECT_NE(mount_at(mounts, "/"), nullptr);
}

}  // namespace
}  // namespace rurifs
