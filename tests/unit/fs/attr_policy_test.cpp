#include "blurayfs/fs/attr_policy.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <cstdint>

#include "blurayfs/common/types.hpp"
#include "blurayfs/fs/metadata_tree.hpp"

namespace blurayfs {
namespace {

InodeAttr make_attr(FileKind kind, std::uint32_t mode, std::uint32_t uid, std::uint32_t gid) {
  InodeAttr attr;
  attr.ino = 7;
  attr.kind = kind;
  attr.size = 1234;
  attr.link_count = 3;
  attr.mode = mode;
  attr.uid = uid;
  attr.gid = gid;
  attr.blocks = 8;
  return attr;
}

// TU-43-01
TEST(AttrPolicyTest, KeepsEveryFieldWhenNothingIsConfigured) {
  const AttrPolicy policy;
  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, 1000U, 1000U));

  EXPECT_EQ(attr.uid, 1000U);
  EXPECT_EQ(attr.gid, 1000U);
  EXPECT_EQ(attr.mode, S_IFREG | 0644U);
}

// TU-43-02
TEST(AttrPolicyTest, FallsBackWhenTheOwnerIsNotRecorded) {
  AttrPolicy policy;
  policy.fallback_uid = 1000U;

  const InodeAttr attr =
      policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, AttrPolicy::kUnsetId, 0U));

  EXPECT_EQ(attr.uid, 1000U);
}

// TU-43-03
TEST(AttrPolicyTest, FallsBackWhenTheGroupIsNotRecorded) {
  AttrPolicy policy;
  policy.fallback_gid = 1000U;

  const InodeAttr attr =
      policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, 0U, AttrPolicy::kUnsetId));

  EXPECT_EQ(attr.gid, 1000U);
}

// TU-43-04
TEST(AttrPolicyTest, OverridesTheRecordedOwner) {
  AttrPolicy policy;
  policy.force_uid = 42U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, 1000U, 0U));

  EXPECT_EQ(attr.uid, 42U);
}

// TU-43-05
TEST(AttrPolicyTest, PrefersTheForcedOwnerOverTheFallback) {
  AttrPolicy policy;
  policy.force_uid = 42U;
  policy.fallback_uid = 1000U;

  const InodeAttr attr =
      policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, AttrPolicy::kUnsetId, 0U));

  EXPECT_EQ(attr.uid, 42U);
}

// TU-43-06
TEST(AttrPolicyTest, OverridesTheRecordedGroup) {
  AttrPolicy policy;
  policy.force_gid = 42U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, 0U, 1000U));

  EXPECT_EQ(attr.gid, 42U);
}

// TU-43-07
TEST(AttrPolicyTest, PrefersTheForcedGroupOverTheFallback) {
  AttrPolicy policy;
  policy.force_gid = 42U;
  policy.fallback_gid = 1000U;

  const InodeAttr attr =
      policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, 0U, AttrPolicy::kUnsetId));

  EXPECT_EQ(attr.gid, 42U);
}

// TU-43-08
TEST(AttrPolicyTest, AppliesTheFileMaskToARegularFile) {
  AttrPolicy policy;
  policy.file_mask = 0022U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0666U, 0U, 0U));

  EXPECT_EQ(attr.mode, S_IFREG | 0644U);
}

// TU-43-09
TEST(AttrPolicyTest, AppliesTheDirectoryMaskToADirectory) {
  AttrPolicy policy;
  policy.dir_mask = 0022U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kDirectory, S_IFDIR | 0777U, 0U, 0U));

  EXPECT_EQ(attr.mode, S_IFDIR | 0755U);
}

// TU-43-10
TEST(AttrPolicyTest, DoesNotApplyTheDirectoryMaskToARegularFile) {
  AttrPolicy policy;
  policy.dir_mask = 0777U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0666U, 0U, 0U));

  EXPECT_EQ(attr.mode, S_IFREG | 0666U);
}

// TU-43-11
TEST(AttrPolicyTest, DoesNotApplyTheFileMaskToADirectory) {
  AttrPolicy policy;
  policy.file_mask = 0777U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kDirectory, S_IFDIR | 0755U, 0U, 0U));

  EXPECT_EQ(attr.mode, S_IFDIR | 0755U);
}

// TU-43-12
TEST(AttrPolicyTest, NeverGrantsAPermissionThatIsNotRecorded) {
  AttrPolicy policy;
  policy.file_mask = 0111U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, 0U, 0U));

  EXPECT_EQ(attr.mode, S_IFREG | 0644U);
}

// TU-43-13
TEST(AttrPolicyTest, AlwaysDropsSetuidSetgidAndSticky) {
  const AttrPolicy policy;
  const std::uint32_t recorded = S_IFREG | S_ISUID | S_ISGID | S_ISVTX | 0755U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, recorded, 0U, 0U));

  EXPECT_EQ(attr.mode, S_IFREG | 0755U);
}

// TU-43-14
TEST(AttrPolicyTest, KeepsTheFileTypeBitsWhenTheMaskRemovesEveryPermission) {
  AttrPolicy policy;
  policy.file_mask = 0777U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0644U, 0U, 0U));

  EXPECT_EQ(attr.mode, static_cast<std::uint32_t>(S_IFREG));
}

// TU-43-15
TEST(AttrPolicyTest, LeavesTheFieldsOtherThanOwnershipAndPermissionsUntouched) {
  AttrPolicy policy;
  policy.force_uid = 42U;
  policy.file_mask = 0022U;

  const InodeAttr attr = policy.apply(make_attr(FileKind::kRegular, S_IFREG | 0666U, 1000U, 1000U));

  EXPECT_EQ(attr.ino, 7U);
  EXPECT_EQ(attr.size, 1234U);
  EXPECT_EQ(attr.link_count, 3U);
  EXPECT_EQ(attr.blocks, 8U);
}

}  // namespace
}  // namespace blurayfs
