#include "blurayfs/device/scsi_optical_device.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <scsi/sg.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

constexpr int kFakeFd = 7;

class FakeSystemCalls final : public SystemCalls {
 public:
  int open_result = kFakeFd;
  int errno_value = 0;
  int block_sect_get_result = 0;
  unsigned int block_sect_get_value = 512;
  int sg_io_result = 0;
  int stat_result = 0;
  unsigned int stat_mode_value = S_IFBLK;

  unsigned char status = 0;
  unsigned short host_status = 0;
  int resid = 0;
  std::vector<unsigned char> sense_to_write;

  int last_open_flags = 0;
  std::string last_open_path;
  int close_calls = 0;
  int last_dxfer_direction = -1;
  unsigned int last_dxfer_len = 0;
  const void* last_dxferp = nullptr;
  unsigned char last_cmd_len = 0;
  std::vector<unsigned char> last_cdb;

  int open_device(const char* path, int flags) override {
    last_open_path = path;
    last_open_flags = flags;
    return open_result;
  }

  int close_device(int /*fd*/) override {
    ++close_calls;
    return 0;
  }

  int sg_io(int /*fd*/, void* header) override {
    auto* hdr = static_cast<sg_io_hdr_t*>(header);
    last_dxfer_direction = hdr->dxfer_direction;
    last_dxfer_len = hdr->dxfer_len;
    last_dxferp = hdr->dxferp;
    last_cmd_len = hdr->cmd_len;
    last_cdb.assign(hdr->cmdp, hdr->cmdp + hdr->cmd_len);

    hdr->status = status;
    hdr->host_status = host_status;
    hdr->resid = resid;
    hdr->sb_len_wr = static_cast<unsigned char>(sense_to_write.size());
    for (std::size_t index = 0; index < sense_to_write.size(); ++index) {
      hdr->sbp[index] = sense_to_write[index];
    }
    return sg_io_result;
  }

  int block_sect_get(int /*fd*/, unsigned int* out) override {
    *out = block_sect_get_value;
    return block_sect_get_result;
  }

  int stat_mode(const char* /*path*/, unsigned int* mode) override {
    *mode = stat_mode_value;
    return stat_result;
  }

  [[nodiscard]] int last_errno() const override { return errno_value; }
};

std::vector<unsigned char> make_sense_bytes(unsigned char sense_key, unsigned char asc,
                                            unsigned char ascq) {
  std::vector<unsigned char> sense(18, 0);
  sense[0] = 0x70;
  sense[2] = sense_key;
  sense[12] = asc;
  sense[13] = ascq;
  return sense;
}

Result<void> open_device(ScsiOpticalDevice& device) { return device.open("/dev/sr0", false); }

// TU-12-01
TEST(ScsiOpticalDeviceTest, ConvertsBlkSectGetToLogicalBlocks) {
  FakeSystemCalls calls;
  calls.block_sect_get_value = 512;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());
  EXPECT_EQ(device.capabilities().max_transfer_blocks, 128U);
}

// TU-12-02
TEST(ScsiOpticalDeviceTest, RejectsZeroTransferLimit) {
  FakeSystemCalls calls;
  calls.block_sect_get_value = 0;
  ScsiOpticalDevice device(calls);
  const Result<void> result = open_device(device);
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-12-03
TEST(ScsiOpticalDeviceTest, RejectsLimitBelowOneLogicalBlock) {
  FakeSystemCalls calls;
  calls.block_sect_get_value = 3;  // 3 * 512 = 1536 バイト < 2048 バイト
  ScsiOpticalDevice device(calls);
  const Result<void> result = open_device(device);
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-12-04
TEST(ScsiOpticalDeviceTest, AcceptsExactlyOneLogicalBlock) {
  FakeSystemCalls calls;
  calls.block_sect_get_value = 4;  // 4 * 512 = 2048 バイト
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());
  EXPECT_EQ(device.capabilities().max_transfer_blocks, 1U);
}

// TU-12-05
TEST(ScsiOpticalDeviceTest, ReportsBlkSectGetFailure) {
  FakeSystemCalls calls;
  calls.block_sect_get_result = -1;
  ScsiOpticalDevice device(calls);

  const Result<void> result = open_device(device);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-12-06
TEST(ScsiOpticalDeviceTest, MapsEnoentToDeviceNotFound) {
  FakeSystemCalls calls;
  calls.open_result = -1;
  calls.errno_value = ENOENT;
  ScsiOpticalDevice device(calls);

  const Result<void> result = open_device(device);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceNotFound);
}

// TU-12-07
TEST(ScsiOpticalDeviceTest, MapsEaccesToDevicePermission) {
  FakeSystemCalls calls;
  calls.open_result = -1;
  calls.errno_value = EACCES;
  ScsiOpticalDevice device(calls);

  const Result<void> result = open_device(device);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDevicePermission);
}

// TU-12-08
TEST(ScsiOpticalDeviceTest, MapsEbusyToDeviceBusy) {
  FakeSystemCalls calls;
  calls.open_result = -1;
  calls.errno_value = EBUSY;
  ScsiOpticalDevice device(calls);

  const Result<void> result = open_device(device);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceBusy);
}

// TU-12-09
TEST(ScsiOpticalDeviceTest, MapsOtherErrnoToDeviceIo) {
  FakeSystemCalls calls;
  calls.open_result = -1;
  calls.errno_value = EIO;
  ScsiOpticalDevice device(calls);

  const Result<void> result = open_device(device);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-12-25
TEST(ScsiOpticalDeviceTest, MapsEnomediumToNoMedium) {
  FakeSystemCalls calls;
  calls.open_result = -1;
  calls.errno_value = ENOMEDIUM;
  ScsiOpticalDevice device(calls);

  const Result<void> result = open_device(device);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoMedium);
}

// TU-12-10
TEST(ScsiOpticalDeviceTest, ExclusiveOpenAddsOExcl) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(device.open("/dev/sr0", true).has_value());
  EXPECT_NE(calls.last_open_flags & O_EXCL, 0);
  EXPECT_NE(calls.last_open_flags & O_NONBLOCK, 0);
  EXPECT_EQ(calls.last_open_path, "/dev/sr0");
}

// TU-12-11
TEST(ScsiOpticalDeviceTest, SharedOpenOmitsOExcl) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);

  ASSERT_TRUE(device.open("/dev/sr0", false).has_value());

  EXPECT_EQ(calls.last_open_flags & O_EXCL, 0);
}

// TU-12-12
TEST(ScsiOpticalDeviceTest, GoodStatusReportsTransferredBytes) {
  FakeSystemCalls calls;
  calls.resid = 48;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());
  std::vector<std::byte> buffer(2048);
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};
  const std::array<std::byte, 6> cdb{};
  const Result<CommandOutcome> result = device.execute(cdb, data, std::chrono::milliseconds(1000));
  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, 0U);
  EXPECT_EQ(outcome->transferred, 2048U - 48U);
  EXPECT_FALSE(outcome->sense.has_value());
}

// TU-12-13
TEST(ScsiOpticalDeviceTest, CheckConditionCarriesSense) {
  FakeSystemCalls calls;
  calls.status = kScsiStatusCheckCondition;
  calls.sense_to_write = make_sense_bytes(kSenseKeyMediumError, 0x11, 0x04);
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());

  std::vector<std::byte> buffer(2048);
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};
  const std::array<std::byte, 10> cdb{};

  const Result<CommandOutcome> result = device.execute(cdb, data, std::chrono::milliseconds(1000));

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyMediumError);
  EXPECT_EQ(outcome->sense->asc, 0x11U);
  EXPECT_EQ(outcome->sense->ascq, 0x04U);
}

// TU-12-14
TEST(ScsiOpticalDeviceTest, IoctlFailureBecomesDeviceIo) {
  FakeSystemCalls calls;
  calls.sg_io_result = -1;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());
  DataBuffer data{};
  const std::array<std::byte, 6> cdb{};
  const Result<CommandOutcome> result = device.execute(cdb, data, std::chrono::milliseconds(1000));
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-12-15
TEST(ScsiOpticalDeviceTest, HostStatusFailureBecomesDeviceIo) {
  FakeSystemCalls calls;
  calls.host_status = 0x07;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());

  DataBuffer data{};
  const std::array<std::byte, 6> cdb{};

  const Result<CommandOutcome> result = device.execute(cdb, data, std::chrono::milliseconds(1000));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-12-16
TEST(ScsiOpticalDeviceTest, NoneDirectionSendsSgDxferNone) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());
  DataBuffer data{};
  const std::array<std::byte, 6> cdb{std::byte{0x00}};
  ASSERT_TRUE(device.execute(cdb, data, std::chrono::milliseconds(1000)).has_value());
  EXPECT_EQ(calls.last_dxfer_direction, SG_DXFER_NONE);
  EXPECT_EQ(calls.last_dxfer_len, 0U);
  EXPECT_EQ(calls.last_cmd_len, 6U);
}

// TU-12-17
TEST(ScsiOpticalDeviceTest, FromDeviceDirectionPassesBuffer) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());
  std::vector<std::byte> buffer(2048);
  DataBuffer data{.direction = DataBuffer::Direction::kFromDevice, .buffer = buffer};
  const std::array<std::byte, 10> cdb{std::byte{0x28}};
  ASSERT_TRUE(device.execute(cdb, data, std::chrono::milliseconds(1000)).has_value());
  EXPECT_EQ(calls.last_dxfer_direction, SG_DXFER_FROM_DEV);
  EXPECT_EQ(calls.last_dxfer_len, 2048U);
  EXPECT_EQ(calls.last_dxferp, buffer.data());
  ASSERT_EQ(calls.last_cdb.size(), 10U);
  EXPECT_EQ(calls.last_cdb[0], 0x28U);
}

// TU-12-21
TEST(ScsiOpticalDeviceTest, ToDeviceDirectionSendsSgDxferToDev) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());

  std::vector<std::byte> buffer(16);
  DataBuffer data{.direction = DataBuffer::Direction::kToDevice, .buffer = buffer};
  const std::array<std::byte, 6> cdb{};

  ASSERT_TRUE(device.execute(cdb, data, std::chrono::milliseconds(1000)).has_value());

  EXPECT_EQ(calls.last_dxfer_direction, SG_DXFER_TO_DEV);
  EXPECT_EQ(calls.last_dxfer_len, 16U);
}

// TU-12-24
TEST(ScsiOpticalDeviceTest, TreatsAnOutOfRangeDirectionAsNoTransfer) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());

  std::vector<std::byte> buffer(16);
  DataBuffer data{.direction = static_cast<DataBuffer::Direction>(0xFFU), .buffer = buffer};
  const std::array<std::byte, 6> cdb{};

  ASSERT_TRUE(device.execute(cdb, data, std::chrono::milliseconds(1000)).has_value());

  EXPECT_EQ(calls.last_dxfer_direction, SG_DXFER_NONE);
}

// TU-12-18
TEST(ScsiOpticalDeviceTest, ExecuteOnUnopenedDeviceFails) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);
  DataBuffer data{};
  const std::array<std::byte, 6> cdb{};
  const Result<CommandOutcome> result = device.execute(cdb, data, std::chrono::milliseconds(1000));
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceNotFound);
}

// TU-12-22
TEST(ScsiOpticalDeviceTest, RejectsOversizedCdb) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);
  ASSERT_TRUE(open_device(device).has_value());

  DataBuffer data{};
  const std::array<std::byte, kMaxCdbSize + 1> cdb{};

  const Result<CommandOutcome> result = device.execute(cdb, data, std::chrono::milliseconds(1000));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-12-19
TEST(ScsiOpticalDeviceTest, DestructorClosesOpenedDevice) {
  FakeSystemCalls calls;
  {
    ScsiOpticalDevice device(calls);
    ASSERT_TRUE(open_device(device).has_value());
    EXPECT_EQ(calls.close_calls, 0);
  }
  EXPECT_EQ(calls.close_calls, 1);
}

// TU-12-20
TEST(ScsiOpticalDeviceTest, DestructorDoesNotCloseUnopenedDevice) {
  FakeSystemCalls calls;
  {
    ScsiOpticalDevice device(calls);
  }
  EXPECT_EQ(calls.close_calls, 0);
}

// TU-12-23
TEST(ScsiOpticalDeviceTest, FailedCapabilityQueryClosesTheDescriptor) {
  FakeSystemCalls calls;
  calls.block_sect_get_result = -1;
  {
    ScsiOpticalDevice device(calls);
    ASSERT_FALSE(open_device(device).has_value());
    // open() の中で閉じ済み。デストラクタは二重に閉じない。
    EXPECT_EQ(calls.close_calls, 1);
  }
  EXPECT_EQ(calls.close_calls, 1);
}

// TU-12-26
TEST(ScsiOpticalDeviceTest, RejectsANodeThatIsNotABlockDevice) {
  FakeSystemCalls calls;
  calls.stat_mode_value = S_IFCHR;
  ScsiOpticalDevice device(calls);

  const Result<void> result = open_device(device);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNotBlockDevice);
  EXPECT_TRUE(calls.last_open_path.empty());
}

// TU-12-27
TEST(ScsiOpticalDeviceTest, MapsAFailedStatWithoutOpening) {
  FakeSystemCalls calls;
  calls.stat_result = -1;
  calls.errno_value = ENOENT;
  ScsiOpticalDevice device(calls);

  const Result<void> result = open_device(device);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceNotFound);
  EXPECT_TRUE(calls.last_open_path.empty());
}

// TU-12-28
TEST(ScsiOpticalDeviceTest, OpensForReadingAndWritingWithoutBlocking) {
  FakeSystemCalls calls;
  ScsiOpticalDevice device(calls);

  const Result<void> opened = open_device(device);

  ASSERT_EQ(opened.error_if_failed(), nullptr);

  EXPECT_EQ(calls.last_open_flags & O_ACCMODE, O_RDWR);
  EXPECT_NE(calls.last_open_flags & O_NONBLOCK, 0);
}

}  // namespace
}  // namespace blurayfs
