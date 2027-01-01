#include "rurifs/fuse/errno_map.hpp"

#include <gtest/gtest.h>

#include <cerrno>

#include "rurifs/common/error.hpp"

namespace rurifs {
namespace {

// TU-50-01
TEST(ErrnoMapTest, MapsDeviceIoToEio) { EXPECT_EQ(to_errno(ErrorCode::kDeviceIo), EIO); }

// TU-50-03
TEST(ErrnoMapTest, MapsMediaChangedToEio) { EXPECT_EQ(to_errno(ErrorCode::kMediaChanged), EIO); }

// TU-50-04
TEST(ErrnoMapTest, MapsUnsupportedDeviceToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kUnsupportedDevice), EIO);
}

// TU-50-05
TEST(ErrnoMapTest, MapsNotFoundToEnoent) { EXPECT_EQ(to_errno(ErrorCode::kNotFound), ENOENT); }

// TU-50-06
TEST(ErrnoMapTest, MapsNotDirectoryToEnotdir) {
  EXPECT_EQ(to_errno(ErrorCode::kNotDirectory), ENOTDIR);
}

// TU-50-07
TEST(ErrnoMapTest, MapsNoXattrToEnodata) { EXPECT_EQ(to_errno(ErrorCode::kNoXattr), ENODATA); }

// TU-50-08
TEST(ErrnoMapTest, MapsBufferTooSmallToErange) {
  EXPECT_EQ(to_errno(ErrorCode::kBufferTooSmall), ERANGE);
}

// TU-50-09
TEST(ErrnoMapTest, MapsBrokenSymlinkToEio) { EXPECT_EQ(to_errno(ErrorCode::kBrokenSymlink), EIO); }

// TU-50-34
TEST(ErrnoMapTest, MapsInvalidTimestampToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kInvalidTimestamp), EIO);
}

// TU-50-37
TEST(ErrnoMapTest, MapsNoSpaceToEnospc) { EXPECT_EQ(to_errno(ErrorCode::kNoSpace), ENOSPC); }

// TU-50-38
TEST(ErrnoMapTest, MapsNotSupportedToEopnotsupp) {
  EXPECT_EQ(to_errno(ErrorCode::kNotSupported), EOPNOTSUPP);
}

// TU-50-39
TEST(ErrnoMapTest, MapsExistsToEexist) { EXPECT_EQ(to_errno(ErrorCode::kExists), EEXIST); }

// TU-50-40
TEST(ErrnoMapTest, MapsNotEmptyToEnotempty) {
  EXPECT_EQ(to_errno(ErrorCode::kNotEmpty), ENOTEMPTY);
}

// TU-50-41
TEST(ErrnoMapTest, MapsTooManyLinksToEmlink) {
  EXPECT_EQ(to_errno(ErrorCode::kTooManyLinks), EMLINK);
}

// TU-50-42
TEST(ErrnoMapTest, MapsTooBigToE2big) { EXPECT_EQ(to_errno(ErrorCode::kTooBig), E2BIG); }

// TU-50-43
TEST(ErrnoMapTest, MapsHostIoToEio) { EXPECT_EQ(to_errno(ErrorCode::kHostIo), EIO); }

// TU-50-36
TEST(ErrnoMapTest, MapsInvalidUniqueIdToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kInvalidUniqueId), EIO);
}

// TU-50-10
TEST(ErrnoMapTest, MapsNoDataAtOffsetToEnxio) {
  EXPECT_EQ(to_errno(ErrorCode::kNoDataAtOffset), ENXIO);
}

// TU-50-11
TEST(ErrnoMapTest, MapsPermissionDeniedToEperm) {
  EXPECT_EQ(to_errno(ErrorCode::kPermissionDenied), EPERM);
}

// TU-50-12
TEST(ErrnoMapTest, MapsReadOnlyToErofs) { EXPECT_EQ(to_errno(ErrorCode::kReadOnly), EROFS); }

// TU-50-13
TEST(ErrnoMapTest, MapsIcbCycleDetectedToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kIcbCycleDetected), EIO);
}

// TU-50-14
TEST(ErrnoMapTest, MapsTruncatedDescriptorToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kTruncatedDescriptor), EIO);
}

// TU-50-15
TEST(ErrnoMapTest, MapsBadTagChecksumToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kBadTagChecksum), EIO);
}

// TU-50-16
TEST(ErrnoMapTest, MapsBadTagCrcToEio) { EXPECT_EQ(to_errno(ErrorCode::kBadTagCrc), EIO); }

// TU-50-17
TEST(ErrnoMapTest, MapsTagLocationMismatchToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kTagLocationMismatch), EIO);
}

// TU-50-18
TEST(ErrnoMapTest, MapsUnknownDescriptorToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kUnknownDescriptor), EIO);
}

// TU-50-19
TEST(ErrnoMapTest, MapsUnsupportedFormatToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kUnsupportedFormat), EIO);
}

// TU-50-20
TEST(ErrnoMapTest, MapsUnsupportedFileTypeToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kUnsupportedFileType), EIO);
}

// TU-50-21
TEST(ErrnoMapTest, MapsUnsupportedPathComponentToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kUnsupportedPathComponent), EIO);
}

// TU-50-22
TEST(ErrnoMapTest, MapsCorruptExtentListToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kCorruptExtentList), EIO);
}

// TU-50-23
TEST(ErrnoMapTest, MapsIsDirectoryToEisdir) {
  EXPECT_EQ(to_errno(ErrorCode::kIsDirectory), EISDIR);
}

// TU-50-24
TEST(ErrnoMapTest, MapsNameTooLongToEnametoolong) {
  EXPECT_EQ(to_errno(ErrorCode::kNameTooLong), ENAMETOOLONG);
}

// TU-50-25
TEST(ErrnoMapTest, MapsDeviceBusyToEbusy) { EXPECT_EQ(to_errno(ErrorCode::kDeviceBusy), EBUSY); }

// TU-50-26
TEST(ErrnoMapTest, MapsDevicePermissionToEacces) {
  EXPECT_EQ(to_errno(ErrorCode::kDevicePermission), EACCES);
}

// TU-50-27
TEST(ErrnoMapTest, MapsDeviceNotFoundToEnoent) {
  EXPECT_EQ(to_errno(ErrorCode::kDeviceNotFound), ENOENT);
}

// TU-50-28
TEST(ErrnoMapTest, MapsNoMediumToEnomedium) {
  EXPECT_EQ(to_errno(ErrorCode::kNoMedium), ENOMEDIUM);
}

// TU-50-29
TEST(ErrnoMapTest, MapsTrayOpenToEnomedium) {
  EXPECT_EQ(to_errno(ErrorCode::kTrayOpen), ENOMEDIUM);
}

// TU-50-30
TEST(ErrnoMapTest, MapsReadyTimeoutToEtimedout) {
  EXPECT_EQ(to_errno(ErrorCode::kReadyTimeout), ETIMEDOUT);
}

// TU-50-31
TEST(ErrnoMapTest, MapsUnitAttentionExhaustedToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kUnitAttentionExhausted), EIO);
}

// TU-50-32
TEST(ErrnoMapTest, MapsInvalidOptionToEinval) {
  EXPECT_EQ(to_errno(ErrorCode::kInvalidOption), EINVAL);
}

// switch に default を持たないための到達点。
// ErrorCode の基底型は std::uint16_t なので、任意の 16 bit 値が有効な値である。
// TU-50-35
TEST(ErrnoMapTest, MapsNotBlockDeviceToEnotblk) {
  EXPECT_EQ(to_errno(ErrorCode::kNotBlockDevice), ENOTBLK);
}

// TU-50-33
TEST(ErrnoMapTest, ReturnsEioForAnUnlistedValue) {
  EXPECT_EQ(to_errno(static_cast<ErrorCode>(0xFFFFU)), EIO);
}

// TU-50-45
TEST(ErrnoMapTest, MapsJournalNotAppliedToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kJournalNotApplied), EIO);
}

// TU-50-46
TEST(ErrnoMapTest, MapsDiscNotRecoveredToEio) {
  EXPECT_EQ(to_errno(ErrorCode::kDiscNotRecovered), EIO);
}

}  // namespace
}  // namespace rurifs
