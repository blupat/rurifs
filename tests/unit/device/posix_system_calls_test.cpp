#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>

#include <cerrno>

#include "blurayfs/device/system_calls.hpp"

namespace blurayfs {
namespace {

constexpr const char* kNullDevice = "/dev/null";

// TU-11-01
TEST(PosixSystemCallsTest, OpensNullDevice) {
  PosixSystemCalls calls;

  const int fd = calls.open_device(kNullDevice, O_RDONLY);
  ASSERT_GE(fd, 0);

  calls.close_device(fd);
}

// TU-11-02
TEST(PosixSystemCallsTest, ClosesAnOpenedDevice) {
  PosixSystemCalls calls;
  const int fd = calls.open_device(kNullDevice, O_RDONLY);
  ASSERT_GE(fd, 0);

  EXPECT_EQ(calls.close_device(fd), 0);
}

// TU-11-03
TEST(PosixSystemCallsTest, ReportsErrnoForMissingPath) {
  PosixSystemCalls calls;

  const int fd = calls.open_device("/nonexistent/blurayfs/device", O_RDONLY);

  EXPECT_EQ(fd, -1);
  EXPECT_EQ(calls.last_errno(), ENOENT);
}

// TU-11-04
TEST(PosixSystemCallsTest, SgIoFailsOnNonSgDevice) {
  PosixSystemCalls calls;
  const int fd = calls.open_device(kNullDevice, O_RDONLY);
  ASSERT_GE(fd, 0);

  // sg_io_hdr_t の中身は見られずに失敗するため、ダミーの領域で足りる。
  int dummy_header = 0;
  EXPECT_EQ(calls.sg_io(fd, &dummy_header), -1);
  EXPECT_NE(calls.last_errno(), 0);

  EXPECT_EQ(calls.close_device(fd), 0);
}

// TU-11-05
TEST(PosixSystemCallsTest, BlockSectGetFailsOnNonBlockDevice) {
  PosixSystemCalls calls;
  const int fd = calls.open_device(kNullDevice, O_RDONLY);
  ASSERT_GE(fd, 0);

  unsigned int sectors = 0;
  EXPECT_EQ(calls.block_sect_get(fd, &sectors), -1);
  EXPECT_NE(calls.last_errno(), 0);

  EXPECT_EQ(calls.close_device(fd), 0);
}

// TU-11-06
TEST(PosixSystemCallsTest, StatModeReportsACharacterDevice) {
  PosixSystemCalls calls;
  unsigned int mode = 0;

  EXPECT_EQ(calls.stat_mode(kNullDevice, &mode), 0);
  EXPECT_TRUE(S_ISCHR(mode));
}

// TU-11-07
TEST(PosixSystemCallsTest, StatModeReportsErrnoForMissingPath) {
  PosixSystemCalls calls;
  unsigned int mode = 0;

  EXPECT_EQ(calls.stat_mode("/nonexistent/blurayfs/device", &mode), -1);
  EXPECT_EQ(calls.last_errno(), ENOENT);
}

}  // namespace
}  // namespace blurayfs
