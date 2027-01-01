#include "rurifs/device/device_opener.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>

#include <memory>

#include "rurifs/common/error.hpp"

namespace rurifs {
namespace {

constexpr int kFakeFd = 7;

class FakeSystemCalls final : public SystemCalls {
 public:
  unsigned int stat_mode_value = S_IFBLK;
  int last_open_flags = 0;

  int open_device(const char* /*path*/, int flags) override {
    last_open_flags = flags;
    return kFakeFd;
  }

  int close_device(int /*fd*/) override { return 0; }

  int sg_io(int /*fd*/, void* /*header*/) override { return 0; }

  int block_sect_get(int /*fd*/, unsigned int* out) override {
    *out = 512;
    return 0;
  }

  int stat_mode(const char* /*path*/, unsigned int* mode) override {
    *mode = stat_mode_value;
    return 0;
  }

  [[nodiscard]] int last_errno() const override { return 0; }
};

// TU-78-01
TEST(ScsiDeviceOpenerTest, OpensTheDeviceExclusivelyWhenAsked) {
  // Given
  FakeSystemCalls calls;
  ScsiDeviceOpener opener(calls);

  // When
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open("/dev/sr0", true);

  // Then
  const std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  ASSERT_NE(device, nullptr);
  EXPECT_NE(calls.last_open_flags & O_EXCL, 0);
}

// TU-78-02
TEST(ScsiDeviceOpenerTest, OpensTheDeviceWithoutExclusionWhenNotAsked) {
  // Given
  FakeSystemCalls calls;
  ScsiDeviceOpener opener(calls);

  // When
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open("/dev/sr0", false);

  // Then
  ASSERT_NE(opened.value_or_null(), nullptr);
  EXPECT_EQ(calls.last_open_flags & O_EXCL, 0);
}

// TU-78-03
TEST(ScsiDeviceOpenerTest, ReturnsNotBlockDeviceForARegularFile) {
  // Given
  FakeSystemCalls calls;
  calls.stat_mode_value = S_IFREG;
  ScsiDeviceOpener opener(calls);

  // When
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open("/tmp/disc.img", true);

  // Then
  const Error* error = opened.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNotBlockDevice);
}

}  // namespace
}  // namespace rurifs
