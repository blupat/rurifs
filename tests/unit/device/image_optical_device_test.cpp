#include "blurayfs/device/image_optical_device.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "blurayfs/common/types.hpp"
#include "blurayfs/device/media_info.hpp"
#include "blurayfs/device/optical_device.hpp"
#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

constexpr std::chrono::milliseconds kTimeout{1000};

std::vector<std::byte> make_image(std::size_t block_count) {
  std::vector<std::byte> image(block_count * kLogicalBlockSize, std::byte{0});
  for (std::size_t block = 0; block < block_count; ++block) {
    image[block * kLogicalBlockSize] = static_cast<std::byte>(block + 1);
  }
  return image;
}

std::array<std::byte, kRead10CdbSize> make_read10_cdb(std::uint32_t lba,
                                                      std::uint16_t block_count) {
  std::array<std::byte, kRead10CdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeRead10};
  cdb[2] = static_cast<std::byte>((lba >> 24U) & 0xFFU);
  cdb[3] = static_cast<std::byte>((lba >> 16U) & 0xFFU);
  cdb[4] = static_cast<std::byte>((lba >> 8U) & 0xFFU);
  cdb[5] = static_cast<std::byte>(lba & 0xFFU);
  cdb[7] = static_cast<std::byte>((block_count >> 8U) & 0xFFU);
  cdb[8] = static_cast<std::byte>(block_count & 0xFFU);
  return cdb;
}

std::array<std::byte, kRead10CdbSize> make_parameter_cdb(std::uint8_t opcode,
                                                         std::uint16_t allocation_length) {
  std::array<std::byte, kRead10CdbSize> cdb{};
  cdb[0] = std::byte{opcode};
  cdb[7] = static_cast<std::byte>((allocation_length >> 8U) & 0xFFU);
  cdb[8] = static_cast<std::byte>(allocation_length & 0xFFU);
  return cdb;
}

ImageOpticalDevice::Config make_config(const MediaProfile& media) {
  ImageOpticalDevice::Config config;
  config.media = media;
  return config;
}

std::array<std::byte, kRead10CdbSize> make_simple_cdb(std::uint8_t opcode) {
  std::array<std::byte, kRead10CdbSize> cdb{};
  cdb[0] = std::byte{opcode};
  return cdb;
}

class Sink {
 public:
  explicit Sink(std::size_t size) : storage_(size, std::byte{0}) {}

  DataBuffer data() { return DataBuffer{DataBuffer::Direction::kFromDevice, std::span{storage_}}; }

  [[nodiscard]] std::byte at(std::size_t index) const { return storage_[index]; }

 private:
  std::vector<std::byte> storage_;
};

// TU-09-01
TEST(ImageOpticalDeviceTest, TestUnitReadySucceeds) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(0);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_simple_cdb(kOpcodeTestUnitReady), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_FALSE(outcome->sense.has_value());
}

// TU-09-02
TEST(ImageOpticalDeviceTest, ReadCapacityReportsLastLbaAndBlockLength) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(kReadCapacity10DataSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_simple_cdb(kOpcodeReadCapacity10), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(outcome->transferred, kReadCapacity10DataSize);
  // ビッグエンディアン 4 バイト: 最終 LBA = 7
  EXPECT_EQ(sink.at(0), std::byte{0});
  EXPECT_EQ(sink.at(3), std::byte{7});
  // ブロック長 = 2048 = 0x00000800
  EXPECT_EQ(sink.at(5), std::byte{0});
  EXPECT_EQ(sink.at(6), std::byte{0x08});
  EXPECT_EQ(sink.at(7), std::byte{0});
}

// TU-09-03
TEST(ImageOpticalDeviceTest, Read10ReturnsRequestedBlock) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(0, 1), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(outcome->transferred, kLogicalBlockSize);
  EXPECT_EQ(sink.at(0), std::byte{1});
}

// TU-09-04
TEST(ImageOpticalDeviceTest, Read10AcceptsRequestEndingAtLastBlock) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(std::size_t{2} * kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(6, 2), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(sink.at(0), std::byte{7});
  EXPECT_EQ(sink.at(kLogicalBlockSize), std::byte{8});
}

// TU-09-05
TEST(ImageOpticalDeviceTest, Read10RejectsRequestCrossingTheEnd) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(std::size_t{2} * kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(7, 2), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyIllegalRequest);
  EXPECT_EQ(outcome->sense->asc, kAscLbaOutOfRange);
}

// TU-09-06
TEST(ImageOpticalDeviceTest, Read10RejectsLbaBeyondTheEnd) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(8, 1), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->asc, kAscLbaOutOfRange);
}

// TU-09-07
TEST(ImageOpticalDeviceTest, Read10OfZeroBlocksTransfersNothing) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(0);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(0, 0), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(outcome->transferred, 0U);
}

// TU-09-08
TEST(ImageOpticalDeviceTest, UnsupportedOpcodeIsRejected) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(0);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_simple_cdb(0xAA), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyIllegalRequest);
  EXPECT_EQ(outcome->sense->asc, kAscInvalidCommandOperationCode);
}

// TU-09-09
TEST(ImageOpticalDeviceTest, Read10WithShortCdbIsRejected) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(kLogicalBlockSize);
  DataBuffer data = sink.data();
  const std::array<std::byte, 6> cdb{std::byte{kOpcodeRead10}};

  const auto result = device.execute(cdb, data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->asc, kAscInvalidFieldInCdb);
}

// TU-09-09a
TEST(ImageOpticalDeviceTest, EmptyCdbIsRejected) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(0);
  DataBuffer data = sink.data();

  const auto result = device.execute(std::span<const std::byte>{}, data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->asc, kAscInvalidFieldInCdb);
}

// TU-09-10
TEST(ImageOpticalDeviceTest, InjectedTransferLimitIsReported) {
  const ImageOpticalDevice device(
      make_image(8), ImageOpticalDevice::Config{.max_transfer_blocks = 4, .media = {}});
  EXPECT_EQ(device.capabilities().max_transfer_blocks, 4U);
}

// TU-09-11
TEST(ImageOpticalDeviceTest, DefaultTransferLimitMatchesMeasuredHardware) {
  const ImageOpticalDevice device(make_image(8));
  EXPECT_EQ(device.capabilities().max_transfer_blocks, 128U);
}

// TU-09-12
TEST(ImageOpticalDeviceTest, InjectedReadErrorFiresOnMatchingLba) {
  ImageOpticalDevice device(make_image(8));
  device.inject_read_error(3, SenseData{kSenseKeyMediumError, 0x11, 0x00});
  Sink sink(kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(3, 1), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyMediumError);
  EXPECT_EQ(outcome->sense->asc, 0x11U);
}

// TU-09-13
TEST(ImageOpticalDeviceTest, InjectedReadErrorSkipsOtherLba) {
  ImageOpticalDevice device(make_image(8));
  device.inject_read_error(3, SenseData{kSenseKeyMediumError, 0x11, 0x00});
  Sink sink(kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(2, 1), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
}

// TU-09-14
TEST(ImageOpticalDeviceTest, InjectionMatchesByOpcodeAlone) {
  ImageOpticalDevice device(make_image(8));
  device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeTestUnitReady,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 1,
                    .sense = SenseData{kSenseKeyNotReady, kAscMediumNotPresent, 0x00}});
  Sink sink(0);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_simple_cdb(kOpcodeTestUnitReady), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_TRUE(is_no_medium(*outcome->sense));
}

// TU-09-15
TEST(ImageOpticalDeviceTest, SkipCountDelaysFiringAndFireCountLimitsIt) {
  ImageOpticalDevice device(make_image(8));
  device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                          .lba = Lba{0},
                                          .skip_count = 2,
                                          .fire_count = 1,
                                          .sense = SenseData{kSenseKeyMediumError, 0x11, 0x00}});
  Sink sink(kLogicalBlockSize);

  const std::array kExpected = {kScsiStatusGood, kScsiStatusGood, kScsiStatusCheckCondition,
                                kScsiStatusGood};
  for (std::size_t attempt = 0; attempt < kExpected.size(); ++attempt) {
    DataBuffer data = sink.data();
    const auto result = device.execute(make_read10_cdb(0, 1), data, kTimeout);
    const CommandOutcome* outcome = result.value_or_null();
    ASSERT_NE(outcome, nullptr);
    EXPECT_EQ(outcome->status, kExpected[attempt]) << "attempt " << attempt;
  }
}

// TU-09-16
TEST(ImageOpticalDeviceTest, ZeroFireCountFiresWithoutLimit) {
  ImageOpticalDevice device(make_image(8));
  device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                          .lba = std::nullopt,
                                          .skip_count = 0,
                                          .fire_count = 0,
                                          .sense = SenseData{kSenseKeyMediumError, 0x11, 0x00}});
  Sink sink(kLogicalBlockSize);

  for (int attempt = 0; attempt < 3; ++attempt) {
    DataBuffer data = sink.data();
    const auto result = device.execute(make_read10_cdb(0, 1), data, kTimeout);
    const CommandOutcome* outcome = result.value_or_null();
    ASSERT_NE(outcome, nullptr);
    EXPECT_EQ(outcome->status, kScsiStatusCheckCondition) << "attempt " << attempt;
  }
}

// TU-09-17
TEST(ImageOpticalDeviceTest, RuleWithoutOpcodeOrLbaMatchesEveryCommand) {
  ImageOpticalDevice device(make_image(8));
  device.add_injection_rule(InjectionRule{.opcode = std::nullopt,
                                          .lba = std::nullopt,
                                          .skip_count = 0,
                                          .fire_count = 0,
                                          .sense = SenseData{kSenseKeyUnitAttention, 0x28, 0x00}});
  Sink sink(kReadCapacity10DataSize);

  DataBuffer first = sink.data();
  const auto tur_result = device.execute(make_simple_cdb(kOpcodeTestUnitReady), first, kTimeout);
  const CommandOutcome* tur = tur_result.value_or_null();
  ASSERT_NE(tur, nullptr);
  EXPECT_EQ(tur->status, kScsiStatusCheckCondition);

  DataBuffer second = sink.data();
  const auto capacity_result =
      device.execute(make_simple_cdb(kOpcodeReadCapacity10), second, kTimeout);
  const CommandOutcome* capacity = capacity_result.value_or_null();
  ASSERT_NE(capacity, nullptr);
  EXPECT_EQ(capacity->status, kScsiStatusCheckCondition);
}

// READ(10) 以外は LBA を持たないため一致しない。
// TU-09-55
TEST(ImageOpticalDeviceTest, RuleWithLbaDoesNotMatchCommandWithoutLba) {
  ImageOpticalDevice device(make_image(8));
  device.add_injection_rule(InjectionRule{.opcode = std::nullopt,
                                          .lba = Lba{0},
                                          .skip_count = 0,
                                          .fire_count = 0,
                                          .sense = SenseData{kSenseKeyMediumError, 0x11, 0x00}});
  Sink sink(0);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_simple_cdb(kOpcodeTestUnitReady), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
}

// TU-09-18
TEST(ImageOpticalDeviceTest, Read10RejectsUndersizedDestination) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(kLogicalBlockSize);  // 2 ブロック要求に対して 1 ブロック分しかない
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(0, 2), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->asc, kAscInvalidFieldInCdb);
}

// TU-09-19
TEST(ImageOpticalDeviceTest, ReadCapacityOnEmptyImageReportsNoMedium) {
  ImageOpticalDevice device(std::vector<std::byte>{});
  Sink sink(kReadCapacity10DataSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_simple_cdb(kOpcodeReadCapacity10), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_TRUE(is_no_medium(*outcome->sense));
}

// TU-09-20
TEST(ImageOpticalDeviceTest, ReadCapacityRejectsUndersizedDestination) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(kReadCapacity10DataSize - 1);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_simple_cdb(kOpcodeReadCapacity10), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->asc, kAscInvalidFieldInCdb);
}

class ImageFileTest : public testing::Test {
 protected:
  void SetUp() override {
    directory_ = std::filesystem::temp_directory_path() /
                 ("blurayfs_image_" + std::to_string(::getpid()) + "_" +
                  testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::create_directories(directory_);
  }

  void TearDown() override {
    std::error_code code;
    std::filesystem::permissions(directory_, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::add, code);
    std::filesystem::remove_all(directory_, code);
  }

  std::filesystem::path directory_;
};

// TU-09-21
TEST_F(ImageFileTest, LoadsWholeFile) {
  const std::filesystem::path path = directory_ / "image.bin";
  {
    std::ofstream stream(path, std::ios::binary);
    stream << "abc";
  }

  const auto result = load_image_file(path);

  const std::vector<std::byte>* image = result.value_or_null();
  ASSERT_NE(image, nullptr);
  ASSERT_EQ(image->size(), 3U);
  EXPECT_EQ((*image)[0], std::byte{'a'});
  EXPECT_EQ((*image)[2], std::byte{'c'});
}

// TU-09-22
TEST_F(ImageFileTest, MissingFileIsDeviceNotFound) {
  const auto result = load_image_file(directory_ / "absent.bin");

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceNotFound);
}

// TU-09-23
TEST_F(ImageFileTest, DirectoryIsDeviceIo) {
  const auto result = load_image_file(directory_);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-09-24
TEST_F(ImageFileTest, UnreadableFileIsDeviceIo) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root bypasses file permissions";
  }

  const std::filesystem::path path = directory_ / "locked.bin";
  {
    std::ofstream stream(path, std::ios::binary);
    stream << "x";
  }
  std::filesystem::permissions(path, std::filesystem::perms::none);

  const auto result = load_image_file(path);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-09-25
TEST(ImageOpticalDeviceTest, GetConfigurationReportsCurrentProfile) {
  MediaProfile media;
  media.current_profile = 0x0040;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(kConfigurationHeaderSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(
      make_parameter_cdb(kOpcodeGetConfiguration, kConfigurationHeaderSize), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(outcome->transferred, kConfigurationHeaderSize);
  EXPECT_EQ(sink.at(6), std::byte{0x00});
  EXPECT_EQ(sink.at(7), std::byte{0x40});
}

// TU-09-26
TEST(ImageOpticalDeviceTest, GetConfigurationTruncatesToAllocationLength) {
  MediaProfile media;
  media.current_profile = 0x0040;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(kConfigurationHeaderSize);
  DataBuffer data = sink.data();

  const auto result =
      device.execute(make_parameter_cdb(kOpcodeGetConfiguration, 4), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(outcome->transferred, 4U);
  // 切り詰めた先は書かれない
  EXPECT_EQ(sink.at(7), std::byte{0});
}

// TU-09-27
TEST(ImageOpticalDeviceTest, ReadDiscInformationReportsDiscStatus) {
  MediaProfile media;
  media.disc_status = 1;
  media.last_track = 2;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(64);
  DataBuffer data = sink.data();

  const auto result =
      device.execute(make_parameter_cdb(kOpcodeReadDiscInformation, 64), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(std::to_integer<std::uint8_t>(sink.at(2)) & 0x03U, 1U);
  EXPECT_EQ(sink.at(6), std::byte{2});
  EXPECT_EQ(sink.at(11), std::byte{0});
}

// TU-09-28
TEST(ImageOpticalDeviceTest, ReadTrackInformationReportsWritableAddresses) {
  MediaProfile media;
  media.next_writable_address = 0x1234;
  media.last_recorded_address = 0x1233;
  media.next_writable_valid = true;
  media.last_recorded_valid = true;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(64);
  DataBuffer data = sink.data();

  const auto result =
      device.execute(make_parameter_cdb(kOpcodeReadTrackInformation, 64), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(std::to_integer<std::uint8_t>(sink.at(7)) & 0x03U, 0x03U);
  EXPECT_EQ(sink.at(14), std::byte{0x12});
  EXPECT_EQ(sink.at(15), std::byte{0x34});
  EXPECT_EQ(sink.at(30), std::byte{0x12});
  EXPECT_EQ(sink.at(31), std::byte{0x33});
  // track_size = 0 はイメージ全体 (8 ブロック) を意味する
  EXPECT_EQ(sink.at(27), std::byte{8});
}

// TU-09-29
TEST(ImageOpticalDeviceTest, Read10TouchingUnrecordedAreaIsBlankCheck) {
  MediaProfile media;
  media.unrecorded_start = 4;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(std::size_t{4} * kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(2, 4), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyBlankCheck);
  EXPECT_EQ(outcome->sense->asc, kAscNoAdditionalSenseInformation);
}

// TU-09-30
TEST(ImageOpticalDeviceTest, Read10FillsUnrecordedAreaWithZerosWhenConfigured) {
  MediaProfile media;
  media.unrecorded_start = 4;
  media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(std::size_t{4} * kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(2, 4), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(sink.at(0), std::byte{3});
  EXPECT_EQ(sink.at(kLogicalBlockSize), std::byte{4});
  EXPECT_EQ(sink.at(std::size_t{2} * kLogicalBlockSize), std::byte{0});
  EXPECT_EQ(sink.at(std::size_t{3} * kLogicalBlockSize), std::byte{0});
}

// TU-09-31
TEST(ImageOpticalDeviceTest, Read10EndingAtUnrecordedStartSucceeds) {
  MediaProfile media;
  media.unrecorded_start = 4;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(std::size_t{4} * kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(0, 4), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(sink.at(std::size_t{3} * kLogicalBlockSize), std::byte{4});
}

// TU-09-32
TEST(ImageOpticalDeviceTest, Read10WhollyInsideUnrecordedAreaIsBlankCheck) {
  MediaProfile media;
  media.unrecorded_start = 4;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(std::size_t{2} * kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(4, 2), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyBlankCheck);
}

// TU-09-33
TEST(ImageOpticalDeviceTest, GetConfigurationRejectsUndersizedDestination) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(kConfigurationHeaderSize - 1);
  DataBuffer data = sink.data();

  const auto result = device.execute(
      make_parameter_cdb(kOpcodeGetConfiguration, kConfigurationHeaderSize), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyIllegalRequest);
  EXPECT_EQ(outcome->sense->asc, kAscInvalidFieldInCdb);
}

// TU-09-34
TEST(ImageOpticalDeviceTest, OutOfRangeIsReportedBeforeBlankCheck) {
  MediaProfile media;
  media.unrecorded_start = 4;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(std::size_t{4} * kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(6, 4), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyIllegalRequest);
  EXPECT_EQ(outcome->sense->asc, kAscLbaOutOfRange);
}

// TU-09-35
TEST(ImageOpticalDeviceTest, ReadDiscInformationRejectsUndersizedDestination) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(8);
  DataBuffer data = sink.data();

  const auto result =
      device.execute(make_parameter_cdb(kOpcodeReadDiscInformation, 64), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyIllegalRequest);
  EXPECT_EQ(outcome->sense->asc, kAscInvalidFieldInCdb);
}

// TU-09-36
TEST(ImageOpticalDeviceTest, ReadTrackInformationRejectsShortCdb) {
  ImageOpticalDevice device(make_image(8));
  Sink sink(kTrackInformationResponseSize);
  DataBuffer data = sink.data();
  // アロケーション長 (バイト 7-8) が入らない長さでは転送長を決められない。
  const std::array<std::byte, 4> cdb{std::byte{kOpcodeReadTrackInformation}, std::byte{0},
                                     std::byte{0}, std::byte{0}};

  const auto result = device.execute(cdb, data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome->sense.has_value());
  EXPECT_EQ(outcome->sense->sense_key, kSenseKeyIllegalRequest);
  EXPECT_EQ(outcome->sense->asc, kAscInvalidFieldInCdb);
}

// TU-09-37
TEST(ImageOpticalDeviceTest, Read10WhollyInsideUnrecordedAreaIsZeroFilledWhenConfigured) {
  // 転送の先頭が既に未記録領域の中にある。記録済みの部分が 1 ブロックも無いため、
  // 全体をゼロで埋める。
  MediaProfile media;
  media.unrecorded_start = 4;
  media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(std::size_t{2} * kLogicalBlockSize);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_read10_cdb(4, 2), data, kTimeout);

  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(sink.at(0), std::byte{0});
  EXPECT_EQ(sink.at(kLogicalBlockSize), std::byte{0});
}

std::array<std::byte, kRead10CdbSize> make_feature_cdb(std::uint16_t feature) {
  std::array<std::byte, kRead10CdbSize> cdb = make_parameter_cdb(kOpcodeGetConfiguration, 16);
  cdb[1] = std::byte{0x02};
  cdb[2] = static_cast<std::byte>((feature >> 8U) & 0xFFU);
  cdb[3] = static_cast<std::byte>(feature & 0xFFU);
  return cdb;
}

// TU-09-48
TEST(ImageOpticalDeviceTest, ReturnsThePseudoOverwriteFeatureDescriptor) {
  for (const bool current : {true, false}) {
    MediaProfile media;
    media.current_profile = kProfileBdRSequential;
    media.pow_feature = current;
    ImageOpticalDevice device(make_image(8), make_config(media));
    Sink sink(16);
    DataBuffer data = sink.data();

    const auto result =
        device.execute(make_feature_cdb(kFeatureBdRPseudoOverwrite), data, kTimeout);

    ASSERT_NE(result.value_or_null(), nullptr);
    ASSERT_EQ(result.value_or_null()->transferred, 16U);
    std::array<std::byte, 16> response{};
    for (std::size_t index = 0; index < response.size(); ++index) {
      response[index] = sink.at(index);
    }
    const Result<bool> parsed = parse_feature_current(response, kFeatureBdRPseudoOverwrite);
    ASSERT_NE(parsed.value_or_null(), nullptr);
    EXPECT_EQ(*parsed.value_or_null(), current);
  }
}

// TU-09-49
TEST(ImageOpticalDeviceTest, ReturnsOnlyTheFeatureHeaderWithoutThePseudoOverwriteFeature) {
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(16);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_feature_cdb(kFeatureBdRPseudoOverwrite), data, kTimeout);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->transferred, kConfigurationHeaderSize);
}

// TU-09-50
TEST(ImageOpticalDeviceTest, AnswersEachDeclaredTrack) {
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  media.tracks = {
      TrackProfile{.session = 1,
                   .start = 0,
                   .size = 4,
                   .next_writable_address = 0,
                   .last_recorded_address = 3,
                   .next_writable_valid = false,
                   .last_recorded_valid = true},
      TrackProfile{.session = 258,
                   .start = 4,
                   .size = 4,
                   .next_writable_address = 6,
                   .last_recorded_address = 5,
                   .next_writable_valid = true,
                   .last_recorded_valid = true},
  };
  ImageOpticalDevice device(make_image(8), make_config(media));

  Sink disc_sink(kDiscInformationResponseSize);
  DataBuffer disc_data = disc_sink.data();
  const auto disc_result =
      device.execute(make_parameter_cdb(kOpcodeReadDiscInformation, kDiscInformationResponseSize),
                     disc_data, kTimeout);
  ASSERT_NE(disc_result.value_or_null(), nullptr);
  EXPECT_EQ(disc_sink.at(6), std::byte{2});

  for (const std::uint8_t number : {std::uint8_t{1}, std::uint8_t{2}}) {
    std::array<std::byte, kRead10CdbSize> cdb =
        make_parameter_cdb(kOpcodeReadTrackInformation, kTrackInformationResponseSize);
    cdb[1] = std::byte{0x01};
    cdb[5] = std::byte{number};
    Sink sink(kTrackInformationResponseSize);
    DataBuffer data = sink.data();
    const auto result = device.execute(cdb, data, kTimeout);
    ASSERT_NE(result.value_or_null(), nullptr);
    std::array<std::byte, kTrackInformationResponseSize> response{};
    for (std::size_t index = 0; index < response.size(); ++index) {
      response[index] = sink.at(index);
    }
    const Result<TrackInformation> parsed = parse_track_information(response);
    const TrackInformation* track = parsed.value_or_null();
    ASSERT_NE(track, nullptr);
    const TrackProfile& expected = media.tracks[number - 1U];
    EXPECT_EQ(track->session, expected.session);
    EXPECT_EQ(track->track_start, expected.start);
    EXPECT_EQ(track->track_size, expected.size);
    EXPECT_EQ(track->next_writable_address, expected.next_writable_address);
    EXPECT_EQ(track->last_recorded_address, expected.last_recorded_address);
    EXPECT_EQ(track->next_writable_valid, expected.next_writable_valid);
    EXPECT_EQ(track->last_recorded_valid, expected.last_recorded_valid);
  }
}

// TU-09-51
TEST(ImageOpticalDeviceTest, ReturnsOnlyTheFeatureHeaderForAnotherFeature) {
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  media.pow_feature = true;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(16);
  DataBuffer data = sink.data();

  const auto result = device.execute(make_feature_cdb(0x0001), data, kTimeout);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->transferred, kConfigurationHeaderSize);
}

// TU-09-52
TEST(ImageOpticalDeviceTest, AnswersAnEmptyTrackOutsideTheDeclaredTracks) {
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  media.tracks = {TrackProfile{.session = 1,
                               .start = 0,
                               .size = 8,
                               .next_writable_address = 0,
                               .last_recorded_address = 7,
                               .next_writable_valid = false,
                               .last_recorded_valid = true}};
  ImageOpticalDevice device(make_image(8), make_config(media));

  for (const std::uint8_t number : {std::uint8_t{0}, std::uint8_t{2}}) {
    std::array<std::byte, kRead10CdbSize> cdb =
        make_parameter_cdb(kOpcodeReadTrackInformation, kTrackInformationResponseSize);
    cdb[1] = std::byte{0x01};
    cdb[5] = std::byte{number};
    Sink sink(kTrackInformationResponseSize);
    DataBuffer data = sink.data();
    const auto result = device.execute(cdb, data, kTimeout);
    ASSERT_NE(result.value_or_null(), nullptr);
    std::array<std::byte, kTrackInformationResponseSize> response{};
    for (std::size_t index = 0; index < response.size(); ++index) {
      response[index] = sink.at(index);
    }
    const Result<TrackInformation> parsed = parse_track_information(response);
    const TrackInformation* track = parsed.value_or_null();
    ASSERT_NE(track, nullptr);
    EXPECT_EQ(track->track_start, 0U);
    EXPECT_EQ(track->track_size, 0U);
    EXPECT_FALSE(track->next_writable_valid);
    EXPECT_FALSE(track->last_recorded_valid);
  }
}

// TU-09-53
TEST(ImageOpticalDeviceTest, ReadDiscInformationReportsTheStateOfTheLastSession) {
  MediaProfile media;
  media.disc_status = 1;
  media.last_session_state = 1;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(64);
  DataBuffer data = sink.data();

  const auto result =
      device.execute(make_parameter_cdb(kOpcodeReadDiscInformation, 64), data, kTimeout);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(std::to_integer<std::uint8_t>(sink.at(2)) & 0x0FU, 0x05U);
}

// TU-09-54
TEST(ImageOpticalDeviceTest, ReadCapacityReportsTheDeclaredCapacityAndReadsBeyondIt) {
  MediaProfile media;
  media.capacity_blocks = 4;
  ImageOpticalDevice device(make_image(8), make_config(media));

  Sink capacity(kReadCapacity10DataSize);
  DataBuffer capacity_data = capacity.data();
  const auto reported =
      device.execute(make_simple_cdb(kOpcodeReadCapacity10), capacity_data, kTimeout);
  ASSERT_NE(reported.value_or_null(), nullptr);
  EXPECT_EQ(capacity.at(3), std::byte{3});

  Sink block(kLogicalBlockSize);
  DataBuffer block_data = block.data();
  const auto result = device.execute(make_read10_cdb(6, 1), block_data, kTimeout);
  const CommandOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->status, kScsiStatusGood);
  EXPECT_EQ(block.at(0), std::byte{7});
}

// TU-09-56
TEST(ImageOpticalDeviceTest, AcceptsStartStopUnit) {
  ImageOpticalDevice device(make_image(8));
  std::array<std::byte, kStartStopUnitCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeStartStopUnit};
  cdb[4] = std::byte{0x01};
  DataBuffer data{};

  const auto result = device.execute(cdb, data, kTimeout);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->status, kScsiStatusGood);
}

// TU-09-57
TEST(ImageOpticalDeviceTest, RejectsAShortStartStopUnitCdb) {
  ImageOpticalDevice device(make_image(8));
  std::array<std::byte, kStartStopUnitCdbSize - 1> cdb{};
  cdb[0] = std::byte{kOpcodeStartStopUnit};
  DataBuffer data{};

  const auto result = device.execute(cdb, data, kTimeout);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_TRUE(result.value_or_null()->sense.has_value());
  EXPECT_EQ(result.value_or_null()->sense->sense_key, kSenseKeyIllegalRequest);
  EXPECT_EQ(result.value_or_null()->sense->asc, kAscInvalidFieldInCdb);
}

// TU-09-63
TEST(ImageOpticalDeviceTest, AcceptsAnEjectingStartStopUnit) {
  ImageOpticalDevice device(make_image(8));
  std::array<std::byte, kStartStopUnitCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeStartStopUnit};
  cdb[4] = std::byte{0x02};
  DataBuffer data{};

  const auto result = device.execute(cdb, data, kTimeout);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->status, kScsiStatusGood);
}

// TU-09-61
TEST(ImageOpticalDeviceTest, AcceptsPreventAllowMediumRemoval) {
  ImageOpticalDevice device(make_image(8));
  std::array<std::byte, kPreventAllowCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodePreventAllowMediumRemoval};
  cdb[4] = std::byte{0x01};
  DataBuffer data{};

  const auto result = device.execute(cdb, data, kTimeout);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->status, kScsiStatusGood);
}

// TU-09-62
TEST(ImageOpticalDeviceTest, RejectsAShortPreventAllowCdb) {
  ImageOpticalDevice device(make_image(8));
  std::array<std::byte, kPreventAllowCdbSize - 1> cdb{};
  cdb[0] = std::byte{kOpcodePreventAllowMediumRemoval};
  DataBuffer data{};

  const auto result = device.execute(cdb, data, kTimeout);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_TRUE(result.value_or_null()->sense.has_value());
  EXPECT_EQ(result.value_or_null()->sense->sense_key, kSenseKeyIllegalRequest);
  EXPECT_EQ(result.value_or_null()->sense->asc, kAscInvalidFieldInCdb);
}

std::array<std::byte, 16> removable_medium_response(std::optional<bool> load,
                                                    std::size_t& transferred) {
  MediaProfile media;
  media.removable_medium_load = load;
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(16);
  DataBuffer data = sink.data();
  const auto result = device.execute(make_feature_cdb(kFeatureRemovableMedium), data, kTimeout);
  std::array<std::byte, 16> response{};
  transferred = result.value_or_null() == nullptr ? 0 : result.value_or_null()->transferred;
  for (std::size_t index = 0; index < response.size(); ++index) {
    response[index] = sink.at(index);
  }
  return response;
}

// TU-09-58
TEST(ImageOpticalDeviceTest, ReturnsTheRemovableMediumFeatureWithTheLoadBit) {
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = removable_medium_response(true, transferred);

  ASSERT_EQ(transferred, 16U);
  const Result<bool> parsed = parse_removable_medium_load(response);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  EXPECT_TRUE(*parsed.value_or_null());
}

// TU-09-59
TEST(ImageOpticalDeviceTest, ReturnsTheRemovableMediumFeatureWithoutTheLoadBit) {
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = removable_medium_response(false, transferred);

  ASSERT_EQ(transferred, 16U);
  const Result<bool> parsed = parse_removable_medium_load(response);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  EXPECT_FALSE(*parsed.value_or_null());
}

// TU-09-60
TEST(ImageOpticalDeviceTest, ReturnsOnlyTheFeatureHeaderWithoutTheRemovableMediumFeature) {
  std::size_t transferred = 0;
  static_cast<void>(removable_medium_response(std::nullopt, transferred));

  EXPECT_EQ(transferred, kConfigurationHeaderSize);
}

// TU-09-64
TEST(ImageOpticalDeviceTest, AnswersTheDeclaredFreeBlocksOfATrack) {
  // Given
  MediaProfile media;
  media.tracks = {TrackProfile{.session = 1, .start = 0, .size = 8, .free_blocks = 0x01020304}};
  ImageOpticalDevice device(make_image(8), make_config(media));
  std::array<std::byte, kRead10CdbSize> cdb =
      make_parameter_cdb(kOpcodeReadTrackInformation, kTrackInformationResponseSize);
  cdb[1] = std::byte{0x01};
  cdb[5] = std::byte{1};
  Sink sink(kTrackInformationResponseSize);
  DataBuffer data = sink.data();

  // When
  const auto result = device.execute(cdb, data, kTimeout);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(sink.at(16), std::byte{0x01});
  EXPECT_EQ(sink.at(17), std::byte{0x02});
  EXPECT_EQ(sink.at(18), std::byte{0x03});
  EXPECT_EQ(sink.at(19), std::byte{0x04});
}

}  // namespace
}  // namespace blurayfs
