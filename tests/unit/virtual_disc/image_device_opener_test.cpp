#include "rurifs/virtual_disc/image_device_opener.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/system_calls.hpp"

namespace rurifs {
namespace {

constexpr std::chrono::milliseconds kTimeout{1000};
constexpr std::size_t kImageBlocks = 64;
constexpr std::chrono::milliseconds kWriteDelay{20};
constexpr const char* kWriteDelayVariable = "RURIFS_TEST_WRITE_DELAY_MS";

// テストの間だけ記録の待ち時間の環境変数を置き、終わったら消す。
class WriteDelayVariable {
 public:
  explicit WriteDelayVariable(const char* value) { ::setenv(kWriteDelayVariable, value, 1); }
  ~WriteDelayVariable() { ::unsetenv(kWriteDelayVariable); }

  WriteDelayVariable(const WriteDelayVariable&) = delete;
  WriteDelayVariable& operator=(const WriteDelayVariable&) = delete;
  WriteDelayVariable(WriteDelayVariable&&) = delete;
  WriteDelayVariable& operator=(WriteDelayVariable&&) = delete;
};

class ImageDeviceOpenerTest : public testing::Test {
 protected:
  void SetUp() override {
    directory_ = std::filesystem::temp_directory_path() /
                 ("rurifs_image_opener_" + std::to_string(::getpid()) + "_" +
                  testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::create_directories(directory_);
    image_ = directory_ / "disc.img";
  }

  void TearDown() override {
    std::error_code code;
    std::filesystem::remove_all(directory_, code);
  }

  void write_image() const {
    std::ofstream stream(image_, std::ios::binary);
    const std::string zeros(kImageBlocks * kLogicalBlockSize, '\0');
    stream << zeros;
  }

  std::filesystem::path directory_;
  std::filesystem::path image_;
};

std::uint32_t last_lba(OpticalDevice& device) {
  std::array<std::byte, kReadCapacity10DataSize> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};
  std::array<std::byte, kRead10CdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeReadCapacity10};
  static_cast<void>(device.execute(cdb, data, kTimeout));
  return (std::to_integer<std::uint32_t>(response[0]) << 24U) |
         (std::to_integer<std::uint32_t>(response[1]) << 16U) |
         (std::to_integer<std::uint32_t>(response[2]) << 8U) |
         std::to_integer<std::uint32_t>(response[3]);
}

std::uint8_t execute_status(OpticalDevice& device, std::span<const std::byte> cdb,
                            DataBuffer& data) {
  const Result<CommandOutcome> result = device.execute(cdb, data, kTimeout);
  const CommandOutcome* outcome = result.value_or_null();
  if (outcome == nullptr) {
    return 0xFF;
  }
  return outcome->status;
}

struct TimedWrite {
  std::uint8_t status = 0xFF;
  std::chrono::steady_clock::duration elapsed{};
};

// LBA 0 に 1 ブロックを WRITE(12) し、その状態と所要時間を返す。
TimedWrite write_one_block(OpticalDevice& device) {
  std::array<std::byte, kWrite12CdbSize> write{};
  write[0] = std::byte{kOpcodeWrite12};
  scsi_put_be32(write, 6, 1);
  std::vector<std::byte> payload(kLogicalBlockSize, std::byte{0x5B});
  DataBuffer data{DataBuffer::Direction::kToDevice, std::span{payload}};
  const auto started = std::chrono::steady_clock::now();
  const std::uint8_t status = execute_status(device, write, data);
  return TimedWrite{.status = status, .elapsed = std::chrono::steady_clock::now() - started};
}

// make_device_opener() が返した開き方でイメージを開き、1 ブロックを書く。
TimedWrite write_with_make_device_opener(const std::filesystem::path& image) {
  PosixSystemCalls calls;
  const std::unique_ptr<DeviceOpener> opener = make_device_opener(calls);
  Result<std::unique_ptr<OpticalDevice>> opened = opener->open(image.string(), true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  if (device == nullptr) {
    return TimedWrite{};
  }
  return write_one_block(**device);
}

// TU-79-01
TEST_F(ImageDeviceOpenerTest, OpensTheImageFile) {
  // Given
  write_image();
  ImageDeviceOpener opener;

  // When
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open(image_.string(), true);

  // Then
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  ASSERT_NE(device, nullptr);
  EXPECT_EQ(last_lba(**device), kImageBlocks - 1);
}

// TU-79-02
TEST_F(ImageDeviceOpenerTest, ReturnsDeviceNotFoundForAMissingImage) {
  // Given
  ImageDeviceOpener opener;

  // When
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open(image_.string(), true);

  // Then
  const Error* error = opened.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceNotFound);
}

// TU-79-03
TEST_F(ImageDeviceOpenerTest, WritesRecordedDataBackToTheImageFile) {
  // Given
  write_image();
  ImageDeviceOpener opener;
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open(image_.string(), true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  ASSERT_NE(device, nullptr);

  // When
  std::array<std::byte, kWrite12CdbSize> write{};
  write[0] = std::byte{kOpcodeWrite12};
  scsi_put_be32(write, 6, 1);
  std::vector<std::byte> payload(kLogicalBlockSize, std::byte{0x5A});
  DataBuffer written{DataBuffer::Direction::kToDevice, std::span{payload}};
  ASSERT_EQ(execute_status(**device, write, written), kScsiStatusGood);
  std::array<std::byte, kSynchronizeCacheCdbSize> sync{};
  sync[0] = std::byte{kOpcodeSynchronizeCache};
  DataBuffer none{};
  ASSERT_EQ(execute_status(**device, sync, none), kScsiStatusGood);

  // Then
  std::ifstream stream(image_, std::ios::binary);
  char first = 0;
  stream.get(first);
  EXPECT_EQ(static_cast<unsigned char>(first), 0x5AU);
}

// TU-79-04
TEST_F(ImageDeviceOpenerTest, MakeDeviceOpenerOpensImageFiles) {
  // Given
  write_image();
  PosixSystemCalls calls;
  const std::unique_ptr<DeviceOpener> opener = make_device_opener(calls);

  // When
  Result<std::unique_ptr<OpticalDevice>> opened = opener->open(image_.string(), true);

  // Then
  EXPECT_NE(opened.value_or_null(), nullptr);
}

// TU-79-05
TEST_F(ImageDeviceOpenerTest, OpensADeviceThatWaitsBeforeRecording) {
  // Given
  write_image();
  ImageDeviceOpener opener(ImageDeviceOpener::Faults{.write_delay = kWriteDelay});
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open(image_.string(), true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  ASSERT_NE(device, nullptr);

  // When
  const TimedWrite written = write_one_block(**device);

  // Then
  EXPECT_EQ(written.status, kScsiStatusGood);
  EXPECT_GE(written.elapsed, kWriteDelay);
}

// TU-79-06
TEST_F(ImageDeviceOpenerTest, MakeDeviceOpenerReadsTheWriteDelayFromTheEnvironment) {
  // Given
  write_image();
  const WriteDelayVariable variable("20");

  // When
  const TimedWrite written = write_with_make_device_opener(image_);

  // Then
  EXPECT_EQ(written.status, kScsiStatusGood);
  EXPECT_GE(written.elapsed, kWriteDelay);
}

// TU-79-07
TEST_F(ImageDeviceOpenerTest, MakeDeviceOpenerIgnoresAWriteDelayThatIsNotANumber) {
  // Given
  write_image();
  const WriteDelayVariable variable("abc");

  // When
  const TimedWrite written = write_with_make_device_opener(image_);

  // Then
  EXPECT_EQ(written.status, kScsiStatusGood);
}

// TU-79-08
TEST_F(ImageDeviceOpenerTest, MakeDeviceOpenerIgnoresAWriteDelayWithTrailingCharacters) {
  // Given
  write_image();
  const WriteDelayVariable variable("1000x");

  // When
  const TimedWrite written = write_with_make_device_opener(image_);

  // Then
  EXPECT_EQ(written.status, kScsiStatusGood);
  EXPECT_LT(written.elapsed, std::chrono::milliseconds{1000});
}

// テストの間だけ環境変数を置き、終わったら消す
class TestVariable {
 public:
  TestVariable(const char* name, const char* value) : name_(name) { ::setenv(name, value, 1); }
  ~TestVariable() { ::unsetenv(name_); }

  TestVariable(const TestVariable&) = delete;
  TestVariable& operator=(const TestVariable&) = delete;
  TestVariable(TestVariable&&) = delete;
  TestVariable& operator=(TestVariable&&) = delete;

 private:
  const char* name_;
};

// イメージファイルの LBA 0 の先頭のバイト
std::byte first_byte_of(const std::filesystem::path& image) {
  std::ifstream stream(image, std::ios::binary);
  char value = 0;
  stream.get(value);
  return static_cast<std::byte>(value);
}

// 開き方で開いたデバイスに 1 ブロックを書く（止める指定があればここで止まる）
void write_with(DeviceOpener& opener, const std::filesystem::path& image) {
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open(image.string(), true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  if (device != nullptr) {
    static_cast<void>(write_one_block(**device));
  }
}

// TU-79-09
TEST_F(ImageDeviceOpenerTest, StopsTheProcessAfterTheGivenNumberOfWrites) {
  // Given
  write_image();
  ImageDeviceOpener opener(ImageDeviceOpener::Faults{.kill_after_writes = 1});

  // When / Then
  EXPECT_EXIT(write_with(opener, image_), testing::KilledBySignal(SIGKILL), "");
  EXPECT_EQ(first_byte_of(image_), std::byte{0x5B});
}

// TU-79-10
TEST_F(ImageDeviceOpenerTest, KeepsRunningBeforeTheGivenNumberOfWrites) {
  // Given
  write_image();
  ImageDeviceOpener opener(ImageDeviceOpener::Faults{.kill_after_writes = 2});
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open(image_.string(), true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  ASSERT_NE(device, nullptr);

  // When
  const TimedWrite written = write_one_block(**device);

  // Then
  EXPECT_EQ(written.status, kScsiStatusGood);
}

// TU-79-11
TEST_F(ImageDeviceOpenerTest, FailsTheWritesAtTheGivenLba) {
  // Given
  write_image();
  ImageDeviceOpener opener(ImageDeviceOpener::Faults{.fail_write_lba = 0});
  Result<std::unique_ptr<OpticalDevice>> opened = opener.open(image_.string(), true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  ASSERT_NE(device, nullptr);

  // When
  const TimedWrite first = write_one_block(**device);
  const TimedWrite second = write_one_block(**device);

  // Then
  EXPECT_EQ(first.status, kScsiStatusCheckCondition);
  EXPECT_EQ(second.status, kScsiStatusCheckCondition);
}

// TU-79-12
TEST_F(ImageDeviceOpenerTest, MakeDeviceOpenerReadsTheWritesBeforeStoppingFromTheEnvironment) {
  // Given
  write_image();
  const TestVariable variable("RURIFS_TEST_KILL_AFTER_WRITES", "1");
  PosixSystemCalls calls;
  const std::unique_ptr<DeviceOpener> opener = make_device_opener(calls);

  // When / Then
  EXPECT_EXIT(write_with(*opener, image_), testing::KilledBySignal(SIGKILL), "");
}

// TU-79-13
TEST_F(ImageDeviceOpenerTest, MakeDeviceOpenerReadsTheFailingLbaFromTheEnvironment) {
  // Given
  write_image();
  const TestVariable variable("RURIFS_TEST_FAIL_WRITE_LBA", "0");

  // When
  const TimedWrite written = write_with_make_device_opener(image_);

  // Then
  EXPECT_EQ(written.status, kScsiStatusCheckCondition);
}

// TU-79-14
TEST_F(ImageDeviceOpenerTest, FailsTheWritesAtTheGivenLbaOnlyTheGivenNumberOfTimes) {
  // Given
  write_image();
  const TestVariable lba("RURIFS_TEST_FAIL_WRITE_LBA", "0");
  const TestVariable count("RURIFS_TEST_FAIL_WRITE_COUNT", "1");
  PosixSystemCalls calls;
  const std::unique_ptr<DeviceOpener> opener = make_device_opener(calls);
  Result<std::unique_ptr<OpticalDevice>> opened = opener->open(image_.string(), true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  ASSERT_NE(device, nullptr);

  // When
  const TimedWrite first = write_one_block(**device);
  const TimedWrite second = write_one_block(**device);

  // Then
  EXPECT_EQ(first.status, kScsiStatusCheckCondition);
  EXPECT_EQ(second.status, kScsiStatusGood);
}

// TU-79-15
TEST_F(ImageDeviceOpenerTest, MakeDeviceOpenerIgnoresAFailCountBeyondItsRange) {
  // Given
  write_image();
  const TestVariable lba("RURIFS_TEST_FAIL_WRITE_LBA", "0");
  const TestVariable count("RURIFS_TEST_FAIL_WRITE_COUNT", "4294967296");
  PosixSystemCalls calls;
  const std::unique_ptr<DeviceOpener> opener = make_device_opener(calls);
  Result<std::unique_ptr<OpticalDevice>> opened = opener->open(image_.string(), true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  ASSERT_NE(device, nullptr);

  // When
  const TimedWrite first = write_one_block(**device);
  const TimedWrite second = write_one_block(**device);

  // Then
  EXPECT_EQ(first.status, kScsiStatusCheckCondition);
  EXPECT_EQ(second.status, kScsiStatusCheckCondition);
}

std::string first_block_of(const std::filesystem::path& image) {
  std::ifstream stream(image, std::ios::binary);
  std::string block(kLogicalBlockSize, ' ');
  stream.read(block.data(), static_cast<std::streamsize>(block.size()));
  return block;
}

// `loss` を指定して、ECC ブロック 0 に書いた直後に止める
void stop_losing(const char* loss, const std::filesystem::path& image) {
  const TestVariable stop("RURIFS_TEST_KILL_AFTER_WRITES", "1");
  const TestVariable variable("RURIFS_TEST_LOSE_UNSYNCED", loss);
  PosixSystemCalls calls;
  const std::unique_ptr<DeviceOpener> opener = make_device_opener(calls);
  write_with(*opener, image);
}

// TU-79-16
TEST_F(ImageDeviceOpenerTest, MakeDeviceOpenerReadsWhatIsLostFromTheEnvironment) {
  // Given
  write_image();
  const std::string before = first_block_of(image_);

  // When / Then
  EXPECT_EXIT(stop_losing("even", image_), testing::KilledBySignal(SIGKILL), "");
  EXPECT_EQ(first_block_of(image_), before);
  EXPECT_EXIT(stop_losing("odd", image_), testing::KilledBySignal(SIGKILL), "");
  EXPECT_NE(first_block_of(image_), before);
  write_image();
  EXPECT_EXIT(stop_losing("other", image_), testing::KilledBySignal(SIGKILL), "");
  EXPECT_NE(first_block_of(image_), before);
}

// TU-79-17
TEST_F(ImageDeviceOpenerTest, WritesAsUsualWithoutStopping) {
  write_image();
  for (const char* loss : {"odd", "even", "other"}) {
    SCOPED_TRACE(loss);
    const TestVariable variable("RURIFS_TEST_LOSE_UNSYNCED", loss);

    EXPECT_EQ(write_with_make_device_opener(image_).status, kScsiStatusGood);
  }
}

}  // namespace
}  // namespace rurifs
