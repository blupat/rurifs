#include "rurifs/common/file_mode.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <cstdint>

#include "rurifs/common/types.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kAllPermissions =
    kUdfPermissionOwnerRead | kUdfPermissionOwnerWrite | kUdfPermissionOwnerExecute |
    kUdfPermissionGroupRead | kUdfPermissionGroupWrite | kUdfPermissionGroupExecute |
    kUdfPermissionOtherRead | kUdfPermissionOtherWrite | kUdfPermissionOtherExecute;
constexpr std::uint32_t kDeletePermissions =
    kUdfPermissionOwnerDelete | kUdfPermissionGroupDelete | kUdfPermissionOtherDelete;

// TU-38-01
TEST(FileModeTest, MapsTheOwnerPermissions) {
  const std::uint32_t permissions =
      kUdfPermissionOwnerRead | kUdfPermissionOwnerWrite | kUdfPermissionOwnerExecute;

  EXPECT_EQ(inode_mode_of(FileKind::kRegular, permissions), 0100700U);
}

// TU-38-02
TEST(FileModeTest, MapsTheGroupPermissions) {
  const std::uint32_t permissions =
      kUdfPermissionGroupRead | kUdfPermissionGroupWrite | kUdfPermissionGroupExecute;

  EXPECT_EQ(inode_mode_of(FileKind::kRegular, permissions), 0100070U);
}

// TU-38-03
TEST(FileModeTest, MapsTheOtherPermissions) {
  const std::uint32_t permissions =
      kUdfPermissionOtherRead | kUdfPermissionOtherWrite | kUdfPermissionOtherExecute;

  EXPECT_EQ(inode_mode_of(FileKind::kRegular, permissions), 0100007U);
}

// TU-38-04
TEST(FileModeTest, MapsEveryPermissionBitOfADirectory) {
  EXPECT_EQ(inode_mode_of(FileKind::kDirectory, kAllPermissions), 0040777U);
}

// TU-38-05
TEST(FileModeTest, LeavesEveryPermissionBitClearWhenNoneIsRecorded) {
  EXPECT_EQ(inode_mode_of(FileKind::kDirectory, 0), 0040000U);
}

// TU-38-06
TEST(FileModeTest, DropsThePermissionsThatHaveNoPosixCounterpart) {
  // ChAttr (0x2000 / 0x0100 / 0x0008) と Delete (0x4000 / 0x0200 / 0x0010)。
  const std::uint32_t permissions = 0x2000U | 0x0100U | 0x0008U | 0x4000U | 0x0200U | 0x0010U;

  EXPECT_EQ(inode_mode_of(FileKind::kRegular, permissions), 0100000U);
}

// TU-38-07
TEST(FileModeTest, MarksASymbolicLink) {
  EXPECT_EQ(inode_mode_of(FileKind::kSymlink, 0) & S_IFMT, static_cast<std::uint32_t>(S_IFLNK));
}

// TU-38-08
TEST(FileModeTest, MarksTheDeviceKinds) {
  EXPECT_EQ(inode_mode_of(FileKind::kBlockDevice, 0) & S_IFMT, static_cast<std::uint32_t>(S_IFBLK));
  EXPECT_EQ(inode_mode_of(FileKind::kCharDevice, 0) & S_IFMT, static_cast<std::uint32_t>(S_IFCHR));
}

// TU-38-09
TEST(FileModeTest, MarksTheFifoAndSocketKinds) {
  EXPECT_EQ(inode_mode_of(FileKind::kFifo, 0) & S_IFMT, static_cast<std::uint32_t>(S_IFIFO));
  EXPECT_EQ(inode_mode_of(FileKind::kSocket, 0) & S_IFMT, static_cast<std::uint32_t>(S_IFSOCK));
}

// TU-38-10
TEST(FileModeTest, LeavesTheTypeBitsClearForAKindItCannotName) {
  // 種別ビットは立たないが、許可ビットは写す。
  EXPECT_EQ(inode_mode_of(FileKind::kUnsupported, kAllPermissions), 0000777U);
  EXPECT_EQ(inode_mode_of(static_cast<FileKind>(0xFFU), kAllPermissions), 0000777U);
}

// TU-38-11
TEST(FileModeTest, WritesTheRwxBitsOfTheModeIntoThePermissions) {
  EXPECT_EQ(udf_permissions_of(0100751U) & kAllPermissions,
            kUdfPermissionOwnerRead | kUdfPermissionOwnerWrite | kUdfPermissionOwnerExecute |
                kUdfPermissionGroupRead | kUdfPermissionGroupExecute | kUdfPermissionOtherExecute);
}

// TU-38-12
TEST(FileModeTest, LetsOnlyTheOwnerChangeTheAttributes) {
  EXPECT_EQ(udf_permissions_of(0), kUdfPermissionOwnerChangeAttribute);
}

// TU-38-13
TEST(FileModeTest, LetsTheOwnerDeleteWhenTheOwnerCanWrite) {
  EXPECT_EQ(udf_permissions_of(0200U) & kDeletePermissions, kUdfPermissionOwnerDelete);
}

// TU-38-14
TEST(FileModeTest, LetsTheGroupDeleteWhenTheGroupCanWrite) {
  EXPECT_EQ(udf_permissions_of(0020U) & kDeletePermissions, kUdfPermissionGroupDelete);
}

// TU-38-15
TEST(FileModeTest, LetsOthersDeleteWhenOthersCanWrite) {
  EXPECT_EQ(udf_permissions_of(0002U) & kDeletePermissions, kUdfPermissionOtherDelete);
}

}  // namespace
}  // namespace rurifs
