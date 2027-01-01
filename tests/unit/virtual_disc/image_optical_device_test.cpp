#include "rurifs/virtual_disc/image_optical_device.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"

namespace rurifs {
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

  const auto result = device.execute(make_simple_cdb(0xA8), data, kTimeout);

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

constexpr std::uint32_t kEccBlocks = kLogicalBlocksPerEccBlock;

std::array<std::byte, kWrite12CdbSize> make_write12_cdb(std::uint32_t lba,
                                                        std::uint32_t block_count) {
  std::array<std::byte, kWrite12CdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeWrite12};
  scsi_put_be32(cdb, 2, lba);
  scsi_put_be32(cdb, 6, block_count);
  return cdb;
}

std::array<std::byte, kSynchronizeCacheCdbSize> make_synchronize_cache_cdb() {
  std::array<std::byte, kSynchronizeCacheCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeSynchronizeCache};
  return cdb;
}

MediaProfile bd_re_media() {
  MediaProfile media;
  media.current_profile = kProfileBdRe;
  return media;
}

TrackProfile blank_track(Lba start, std::uint64_t size) {
  return TrackProfile{.session = 1,
                      .start = start,
                      .size = size,
                      .next_writable_address = start,
                      .last_recorded_address = 0,
                      .next_writable_valid = true,
                      .last_recorded_valid = false,
                      .free_blocks = size};
}

MediaProfile bd_r_media(std::vector<TrackProfile> tracks) {
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  media.tracks = std::move(tracks);
  media.unrecorded_start = 0;
  media.unrecorded_read = MediaProfile::UnrecordedRead::kBlankCheck;
  return media;
}

MediaProfile bd_r_media() { return bd_r_media({blank_track(0, 64)}); }

MediaProfile bd_r_media_with_status(std::uint8_t disc_status) {
  MediaProfile media = bd_r_media();
  media.disc_status = disc_status;
  return media;
}

// 失敗を表す値。execute() は CommandOutcome を必ず返すため、テストの中では現れない。
constexpr std::uint8_t kNoOutcome = 0xFF;

CommandOutcome outcome_of(const Result<CommandOutcome>& result) {
  const CommandOutcome* outcome = result.value_or_null();
  if (outcome == nullptr) {
    return CommandOutcome{.status = kNoOutcome, .sense = std::nullopt, .transferred = 0};
  }
  return *outcome;
}

CommandOutcome write_blocks(ImageOpticalDevice& device, std::uint32_t lba,
                            std::uint32_t block_count, std::byte fill) {
  std::vector<std::byte> payload(static_cast<std::size_t>(block_count) * kLogicalBlockSize, fill);
  DataBuffer data{DataBuffer::Direction::kToDevice, std::span{payload}};
  return outcome_of(device.execute(make_write12_cdb(lba, block_count), data, kTimeout));
}

CommandOutcome synchronize(ImageOpticalDevice& device) {
  DataBuffer none{};
  return outcome_of(device.execute(make_synchronize_cache_cdb(), none, kTimeout));
}

struct ReadBack {
  CommandOutcome outcome;
  std::vector<std::byte> bytes;
};

ReadBack read_blocks(ImageOpticalDevice& device, std::uint32_t lba, std::uint16_t block_count) {
  ReadBack read{.outcome = {},
                .bytes = std::vector<std::byte>(
                    static_cast<std::size_t>(block_count) * kLogicalBlockSize, std::byte{0xEE})};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{read.bytes}};
  read.outcome = outcome_of(device.execute(make_read10_cdb(lba, block_count), data, kTimeout));
  return read;
}

TrackInformation track_info(ImageOpticalDevice& device, std::uint32_t track) {
  std::array<std::byte, kTrackInformationResponseSize> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};
  std::array<std::byte, kRead10CdbSize> cdb =
      make_parameter_cdb(kOpcodeReadTrackInformation, kTrackInformationResponseSize);
  scsi_put_be32(cdb, 2, track);
  static_cast<void>(device.execute(cdb, data, kTimeout));
  Result<TrackInformation> parsed = parse_track_information(response);
  const TrackInformation* info = parsed.value_or_null();
  if (info == nullptr) {
    return TrackInformation{};
  }
  return *info;
}

std::byte block_head(const ReadBack& read, std::size_t block) {
  return read.bytes[block * kLogicalBlockSize];
}

// TU-09-65
TEST(ImageOpticalDeviceTest, RecordsAFullEccBlockWithoutSynchronizeCache) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_re_media()));
  ASSERT_EQ(write_blocks(device, 0, kEccBlocks, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 0, 1);

  // Then
  ASSERT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0x5A});
}

// TU-09-66
TEST(ImageOpticalDeviceTest, DoesNotRecordAPartialEccBlockBeforeSynchronizeCache) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_re_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 0, 1);

  // Then
  ASSERT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{1});
}

// TU-09-67
TEST(ImageOpticalDeviceTest, KeepsTheRestOfAnEccBlockOnBdRe) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_re_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 0, kEccBlocks);

  // Then
  ASSERT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0x5A});
  for (std::size_t block = 1; block < kEccBlocks; ++block) {
    EXPECT_EQ(block_head(read, block), static_cast<std::byte>(block + 1)) << block;
  }
}

// TU-09-68
TEST(ImageOpticalDeviceTest, RecordsPendingDataWhenTheNextWriteIsNotContiguous) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_re_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(write_blocks(device, 64, 1, std::byte{0x6B}).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 0, 1);

  // Then
  ASSERT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0x5A});
}

// TU-09-69
TEST(ImageOpticalDeviceTest, AdvancesTheNwaButNotTheLraOnAcceptedWrite) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_EQ(track.next_writable_address, 1U);
  EXPECT_FALSE(track.last_recorded_valid);
}

// TU-09-70
TEST(ImageOpticalDeviceTest, AdvancesTheLraAndNwaToTheEccBoundaryAfterSynchronizeCache) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_TRUE(track.last_recorded_valid);
  EXPECT_EQ(track.last_recorded_address, 31U);
  EXPECT_EQ(track.next_writable_address, 32U);
}

// TU-09-71
TEST(ImageOpticalDeviceTest, ZeroFillsTheRestOfAnEccBlockOnBdR) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 0, kEccBlocks);

  // Then
  ASSERT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0x5A});
  for (std::size_t block = 1; block < kEccBlocks; ++block) {
    EXPECT_EQ(block_head(read, block), std::byte{0}) << block;
  }
}

// TU-09-72
TEST(ImageOpticalDeviceTest, DoesNotReturnUnrecordedDataOnBdR) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 0, 1);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusCheckCondition);
  ASSERT_TRUE(read.outcome.sense.has_value());
  EXPECT_EQ(read.outcome.sense->sense_key, kSenseKeyBlankCheck);
  EXPECT_EQ(read.outcome.sense->asc, kAscNoAdditionalSenseInformation);
}

// TU-09-73
TEST(ImageOpticalDeviceTest, RecordsOnBdRWhenWritesFillAnEccBlock) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  ASSERT_EQ(write_blocks(device, 0, 16, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(write_blocks(device, 16, 16, std::byte{0x6B}).status, kScsiStatusGood);

  // When
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_TRUE(track.last_recorded_valid);
  EXPECT_EQ(track.last_recorded_address, 31U);
}

void expect_sense(const CommandOutcome& outcome, std::uint8_t sense_key, std::uint8_t asc,
                  std::uint8_t ascq) {
  EXPECT_EQ(outcome.status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome.sense.has_value());
  EXPECT_EQ(outcome.sense->sense_key, sense_key);
  EXPECT_EQ(outcome.sense->asc, asc);
  EXPECT_EQ(outcome.sense->ascq, ascq);
}

// TU-09-74
TEST(ImageOpticalDeviceTest, RejectsABdRWriteAwayFromTheNwa) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));

  // When
  const CommandOutcome outcome = write_blocks(device, 32, 1, std::byte{0x5A});

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscLbaOutOfRange, kAscqInvalidAddressForWrite);
}

// TU-09-75
TEST(ImageOpticalDeviceTest, RejectsABdRWriteWithoutDeclaredTracks) {
  // Given
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  ImageOpticalDevice device(make_image(64), make_config(media));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 1, std::byte{0x5A});

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscLbaOutOfRange, kAscqInvalidAddressForWrite);
}

// TU-09-76
TEST(ImageOpticalDeviceTest, RejectsABdRWriteCrossingTheTrackEnd) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media({blank_track(0, 32)})));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 33, std::byte{0x5A});

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscLbaOutOfRange, kAscqInvalidAddressForWrite);
}

// TU-09-77
TEST(ImageOpticalDeviceTest, RejectsAWriteToAReadOnlyMedium) {
  // Given
  MediaProfile media;
  media.current_profile = 0x0040;
  ImageOpticalDevice device(make_image(64), make_config(media));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 1, std::byte{0x5A});

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscCannotWriteMedium, kAscqIncompatibleFormat);
}

// TU-09-78
TEST(ImageOpticalDeviceTest, RejectsAWriteBeyondTheImage) {
  // Given
  ImageOpticalDevice device(make_image(8), make_config(bd_re_media()));

  // When
  const CommandOutcome outcome = write_blocks(device, 7, 2, std::byte{0x5A});

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscLbaOutOfRange, 0);
}

// TU-09-79
TEST(ImageOpticalDeviceTest, RejectsAWriteWithAShortSourceBuffer) {
  // Given
  ImageOpticalDevice device(make_image(8), make_config(bd_re_media()));
  std::vector<std::byte> payload(kLogicalBlockSize);
  DataBuffer data{DataBuffer::Direction::kToDevice, std::span{payload}};

  // When
  const CommandOutcome outcome = outcome_of(device.execute(make_write12_cdb(0, 2), data, kTimeout));

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscInvalidFieldInCdb, 0);
}

// TU-09-80
TEST(ImageOpticalDeviceTest, RejectsAShortWrite12Cdb) {
  // Given
  ImageOpticalDevice device(make_image(8), make_config(bd_re_media()));
  const std::array<std::byte, kWrite12CdbSize> full = make_write12_cdb(0, 1);
  std::vector<std::byte> payload(kLogicalBlockSize);
  DataBuffer data{DataBuffer::Direction::kToDevice, std::span{payload}};

  // When
  const CommandOutcome outcome = outcome_of(
      device.execute(std::span<const std::byte>{full}.first(kWrite12CdbSize - 1), data, kTimeout));

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscInvalidFieldInCdb, 0);
}

// TU-09-81
TEST(ImageOpticalDeviceTest, RejectsAShortSynchronizeCacheCdb) {
  // Given
  ImageOpticalDevice device(make_image(8), make_config(bd_re_media()));
  const std::array<std::byte, kSynchronizeCacheCdbSize> full = make_synchronize_cache_cdb();
  DataBuffer none{};

  // When
  const CommandOutcome outcome = outcome_of(device.execute(
      std::span<const std::byte>{full}.first(kSynchronizeCacheCdbSize - 1), none, kTimeout));

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscInvalidFieldInCdb, 0);
}

// TU-09-82
TEST(ImageOpticalDeviceTest, SynchronizeCacheSucceedsWithNothingPending) {
  // Given
  ImageOpticalDevice device(make_image(8), make_config(bd_re_media()));

  // When
  const CommandOutcome outcome = synchronize(device);

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
}

// TU-09-83
TEST(ImageOpticalDeviceTest, AcceptsAZeroLengthWrite) {
  // Given
  // 書けない媒体でも GOOD になることで、転送長 0 の判定が媒体の判定より前にあることを確かめる。
  MediaProfile media;
  media.current_profile = 0x0040;
  ImageOpticalDevice device(make_image(8), make_config(media));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 0, std::byte{0x5A});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  EXPECT_EQ(outcome.transferred, 0U);
}

InjectionRule write_failure_at(Lba lba) {
  return InjectionRule{
      .opcode = kOpcodeWrite12,
      .lba = lba,
      .skip_count = 0,
      .fire_count = 1,
      .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x0C, .ascq = 0}};
}

// TU-09-84
TEST(ImageOpticalDeviceTest, InjectionMatchesTheWrite12Lba) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_re_media()));
  device.add_injection_rule(write_failure_at(5));

  // When
  const CommandOutcome outcome = write_blocks(device, 5, 1, std::byte{0x5A});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome.sense.has_value());
  EXPECT_EQ(outcome.sense->sense_key, kSenseKeyMediumError);
}

// TU-09-85
TEST(ImageOpticalDeviceTest, DoesNotRecordAWriteThatFailedByInjection) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_re_media()));
  device.add_injection_rule(write_failure_at(5));
  ASSERT_EQ(write_blocks(device, 5, kEccBlocks, std::byte{0x5A}).status, kScsiStatusCheckCondition);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 5, 1);

  // Then
  ASSERT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{6});
}

// TU-09-86
TEST(ImageOpticalDeviceTest, InjectionMatchesSynchronizeCache) {
  // Given
  ImageOpticalDevice device(make_image(8), make_config(bd_re_media()));
  device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeSynchronizeCache,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 1,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x0C, .ascq = 0}});

  // When
  const CommandOutcome outcome = synchronize(device);

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusCheckCondition);
}

// TU-09-87
TEST(ImageOpticalDeviceTest, ReturnsRecordedDataOnBdRAfterSynchronizeCache) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 0, 1);

  // Then
  ASSERT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0x5A});
}

// TU-09-88
TEST(ImageOpticalDeviceTest, RejectsABdRWriteToATrackWithoutAValidNwa) {
  // Given
  TrackProfile track = blank_track(0, 64);
  track.next_writable_valid = false;
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media({track})));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 1, std::byte{0x5A});

  // Then
  expect_sense(outcome, kSenseKeyIllegalRequest, kAscLbaOutOfRange, kAscqInvalidAddressForWrite);
}

// TU-09-89
TEST(ImageOpticalDeviceTest, UpdatesOnlyTheTrackThatReceivedTheSecondTrackWrite) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(bd_r_media({blank_track(0, 32), blank_track(32, 32)})));
  ASSERT_EQ(write_blocks(device, 32, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const TrackInformation first = track_info(device, 1);
  const TrackInformation second = track_info(device, 2);

  // Then
  EXPECT_FALSE(first.last_recorded_valid);
  EXPECT_TRUE(second.last_recorded_valid);
  EXPECT_EQ(second.last_recorded_address, 63U);
}

// TU-09-90
TEST(ImageOpticalDeviceTest, UpdatesOnlyTheTrackThatReceivedTheFirstTrackWrite) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(bd_r_media({blank_track(0, 32), blank_track(32, 32)})));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const TrackInformation first = track_info(device, 1);
  const TrackInformation second = track_info(device, 2);

  // Then
  EXPECT_TRUE(first.last_recorded_valid);
  EXPECT_EQ(first.last_recorded_address, 31U);
  EXPECT_FALSE(second.last_recorded_valid);
}

// TU-09-91
TEST(ImageOpticalDeviceTest, AcceptsTheNextTrackNwaAfterTheFirstTrackIsFilled) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(bd_r_media({blank_track(0, 32), blank_track(32, 32)})));
  ASSERT_EQ(write_blocks(device, 0, 32, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const CommandOutcome outcome = write_blocks(device, 32, 1, std::byte{0xA5});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
}

// TU-09-92
TEST(ImageOpticalDeviceTest, ClearsNwaValidWhenPaddingReachesTheTrackEnd) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(bd_r_media({blank_track(0, 32), blank_track(32, 32)})));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const TrackInformation first = track_info(device, 1);

  // Then
  EXPECT_FALSE(first.next_writable_valid);
}

MediaProfile tracked_media(std::vector<TrackProfile> tracks) {
  MediaProfile media = bd_r_media(std::move(tracks));
  media.unrecorded_from_tracks = true;
  return media;
}

TrackProfile track_with(Lba start, std::optional<Lba> next_writable,
                        std::optional<Lba> last_recorded) {
  return TrackProfile{.session = 1,
                      .start = start,
                      .size = 32,
                      .next_writable_address = next_writable.value_or(0),
                      .last_recorded_address = last_recorded.value_or(0),
                      .next_writable_valid = next_writable.has_value(),
                      .last_recorded_valid = last_recorded.has_value(),
                      .free_blocks = 0};
}

// TU-09-93
TEST(ImageOpticalDeviceTest, ReadsDataRecordedInTheSecondTrack) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(tracked_media({blank_track(0, 32), blank_track(32, 32)})));
  ASSERT_EQ(write_blocks(device, 32, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 32, 1);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0x5A});
}

// TU-09-94
TEST(ImageOpticalDeviceTest, TreatsBlocksFromTheNwaAsUnrecorded) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(tracked_media({track_with(0, 0, std::nullopt)})));

  // When
  const ReadBack read = read_blocks(device, 0, 1);

  // Then
  expect_sense(read.outcome, kSenseKeyBlankCheck, kAscNoAdditionalSenseInformation, 0);
}

// TU-09-95
TEST(ImageOpticalDeviceTest, TreatsBlocksBeforeTheNwaAsRecorded) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(tracked_media({track_with(0, 4, std::nullopt)})));

  // When
  const ReadBack read = read_blocks(device, 3, 1);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{4});
}

// TU-09-96
TEST(ImageOpticalDeviceTest, TreatsBlocksAfterTheLraAsUnrecorded) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(tracked_media({track_with(0, std::nullopt, 3)})));

  // When
  const ReadBack read = read_blocks(device, 4, 1);

  // Then
  expect_sense(read.outcome, kSenseKeyBlankCheck, kAscNoAdditionalSenseInformation, 0);
}

// TU-09-97
TEST(ImageOpticalDeviceTest, TreatsTheLraBlockAsRecorded) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(tracked_media({track_with(0, std::nullopt, 3)})));

  // When
  const ReadBack read = read_blocks(device, 3, 1);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{4});
}

// TU-09-98
TEST(ImageOpticalDeviceTest, TreatsATrackWithoutNwaOrLraAsRecorded) {
  // Given
  ImageOpticalDevice device(
      make_image(64), make_config(tracked_media({track_with(0, std::nullopt, std::nullopt)})));

  // When
  const ReadBack read = read_blocks(device, 0, 1);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{1});
}

// TU-09-99
TEST(ImageOpticalDeviceTest, TreatsBlocksOutsideEveryTrackAsRecorded) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(tracked_media({track_with(0, 0, std::nullopt)})));

  // When
  const ReadBack read = read_blocks(device, 40, 1);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{41});
}

// TU-09-100
TEST(ImageOpticalDeviceTest, ZerosOnlyTheUnrecordedBlocksOfTheRange) {
  // Given
  MediaProfile media =
      tracked_media({track_with(0, std::nullopt, 0), track_with(32, std::nullopt, std::nullopt)});
  media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  ImageOpticalDevice device(make_image(64), make_config(media));

  // When
  const ReadBack read = read_blocks(device, 31, 2);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0});
  EXPECT_EQ(block_head(read, 1), std::byte{33});
}

// RecordSink に渡された範囲と状態を書き留める。fail が真なら失敗を返す。
struct SinkLog {
  bool fail = false;
  std::optional<Lba> start;
  std::size_t blocks = 0;
  std::optional<MediaProfile> media;
};

class LoggingRecordSink final : public RecordSink {
 public:
  explicit LoggingRecordSink(SinkLog& log) : log_(&log) {}

  Result<void> recorded(Lba start, std::span<const std::byte> data,
                        const MediaProfile& media) override {
    if (log_->fail) {
      return Error{.code = ErrorCode::kDeviceIo,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "sink failed"};
    }
    log_->start = start;
    log_->blocks = data.size() / kLogicalBlockSize;
    log_->media = media;
    return {};
  }

 private:
  SinkLog* log_;
};

// 最初に渡された範囲と状態だけを書き留める。
class FirstRecordLog final : public RecordSink {
 public:
  explicit FirstRecordLog(SinkLog& log) : log_(&log) {}

  Result<void> recorded(Lba start, std::span<const std::byte> data,
                        const MediaProfile& media) override {
    if (!log_->start.has_value()) {
      log_->start = start;
      log_->blocks = data.size() / kLogicalBlockSize;
      log_->media = media;
    }
    return {};
  }

 private:
  SinkLog* log_;
};

// TU-09-101
TEST(ImageOpticalDeviceTest, PassesTheRecordedRangeAndStateToTheRecordSink) {
  // Given
  SinkLog log;
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const CommandOutcome outcome = synchronize(device);

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  EXPECT_EQ(log.start, std::optional<Lba>{0});
  EXPECT_EQ(log.blocks, 32U);
  ASSERT_TRUE(log.media.has_value());
  ASSERT_EQ(log.media->tracks.size(), 1U);
  EXPECT_TRUE(log.media->tracks[0].last_recorded_valid);
  EXPECT_EQ(log.media->tracks[0].last_recorded_address, 31U);
}

// TU-09-102
TEST(ImageOpticalDeviceTest, ReportsAWriteErrorWhenTheRecordSinkFailsOnWrite) {
  // Given
  SinkLog log{.fail = true, .start = std::nullopt, .blocks = 0, .media = std::nullopt};
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 32, std::byte{0x5A});

  // Then
  expect_sense(outcome, kSenseKeyMediumError, kAscWriteError, 0);
}

// TU-09-103
TEST(ImageOpticalDeviceTest, ReportsAWriteErrorWhenTheRecordSinkFailsOnSynchronizeCache) {
  // Given
  SinkLog log{.fail = true, .start = std::nullopt, .blocks = 0, .media = std::nullopt};
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const CommandOutcome outcome = synchronize(device);

  // Then
  expect_sense(outcome, kSenseKeyMediumError, kAscWriteError, 0);
}

// TU-09-104
TEST(ImageOpticalDeviceTest, TreatsBlocksBeforeTheFirstTrackAsRecorded) {
  // Given
  ImageOpticalDevice device(make_image(64),
                            make_config(tracked_media({track_with(32, 32, std::nullopt)})));

  // When
  const ReadBack read = read_blocks(device, 0, 1);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{1});
}

// TU-09-105
TEST(ImageOpticalDeviceTest, PassesTheNwaOfTheRecordedEndToTheRecordSink) {
  // Given
  SinkLog log;
  ImageOpticalDevice device(make_image(128),
                            make_config(bd_r_media({blank_track(0, 64), blank_track(64, 64)})));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));

  // When
  ASSERT_EQ(write_blocks(device, 0, 40, std::byte{0x5A}).status, kScsiStatusGood);

  // Then
  ASSERT_TRUE(log.media.has_value());
  ASSERT_EQ(log.media->tracks.size(), 2U);
  EXPECT_TRUE(log.media->tracks[0].next_writable_valid);
  EXPECT_EQ(log.media->tracks[0].next_writable_address, 32U);
  EXPECT_EQ(log.media->tracks[1].next_writable_address, 64U);
}

// TU-09-106
TEST(ImageOpticalDeviceTest, KeepsTheAcceptedNwaInMemoryWhileDataIsPending) {
  // Given
  SinkLog log;
  ImageOpticalDevice device(make_image(128),
                            make_config(bd_r_media({blank_track(0, 64), blank_track(64, 64)})));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));
  ASSERT_EQ(write_blocks(device, 0, 40, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_EQ(track.next_writable_address, 40U);
}

// TU-09-107
TEST(ImageOpticalDeviceTest, PassesTheNwaOfARangeNotYetRecordedInTheSameCommand) {
  // Given
  SinkLog log;
  ImageOpticalDevice device(make_image(128),
                            make_config(bd_r_media({blank_track(0, 64), blank_track(64, 64)})));
  device.attach_record_sink(std::make_unique<FirstRecordLog>(log));
  ASSERT_EQ(write_blocks(device, 0, 10, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  ASSERT_EQ(write_blocks(device, 64, 40, std::byte{0xA5}).status, kScsiStatusGood);

  // Then
  ASSERT_TRUE(log.media.has_value());
  ASSERT_EQ(log.media->tracks.size(), 2U);
  EXPECT_TRUE(log.media->tracks[1].next_writable_valid);
  EXPECT_EQ(log.media->tracks[1].next_writable_address, 64U);
}

// TU-09-108
TEST(ImageOpticalDeviceTest, LeavesTheTrackStateOfBdReUnchangedInTheRecordedState) {
  // Given
  SinkLog log;
  MediaProfile media = bd_re_media();
  media.tracks = {track_with(0, std::nullopt, 63)};
  media.tracks[0].size = 64;
  ImageOpticalDevice device(make_image(64), make_config(media));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));

  // When
  ASSERT_EQ(write_blocks(device, 0, 40, std::byte{0x5A}).status, kScsiStatusGood);

  // Then
  ASSERT_TRUE(log.media.has_value());
  ASSERT_EQ(log.media->tracks.size(), 1U);
  EXPECT_FALSE(log.media->tracks[0].next_writable_valid);
  EXPECT_EQ(log.media->tracks[0].next_writable_address, 0U);
}

MediaProfile unformatted_bd_re() {
  MediaProfile media = bd_re_media();
  media.disc_status = 0;
  media.last_session_state = 0;
  return media;
}

std::array<std::byte, kFormatParameterListSize> format_parameters() {
  std::array<std::byte, kFormatParameterListSize> parameters{};
  parameters[1] = std::byte{0x02};
  parameters[3] = std::byte{0x08};
  return parameters;
}

CommandOutcome format_unit(ImageOpticalDevice& device, std::span<const std::byte> cdb,
                           std::span<std::byte> parameters) {
  DataBuffer data{DataBuffer::Direction::kToDevice, parameters};
  return outcome_of(device.execute(cdb, data, kTimeout));
}

CommandOutcome format_unit(ImageOpticalDevice& device) {
  std::array<std::byte, kFormatUnitCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeFormatUnit};
  cdb[1] = std::byte{0x11};
  std::array<std::byte, kFormatParameterListSize> parameters = format_parameters();
  return format_unit(device, cdb, parameters);
}

struct SenseReply {
  CommandOutcome outcome;
  std::array<std::byte, kRequestSenseDataSize> bytes{};

  [[nodiscard]] SenseData sense() const {
    return SenseData{.sense_key = std::to_integer<std::uint8_t>(bytes[2]),
                     .asc = std::to_integer<std::uint8_t>(bytes[12]),
                     .ascq = std::to_integer<std::uint8_t>(bytes[13])};
  }
  [[nodiscard]] bool sksv() const { return (bytes[15] & std::byte{0x80}) != std::byte{0}; }
  [[nodiscard]] std::uint16_t progress() const { return scsi_be16(bytes, 16); }
};

SenseReply request_sense(ImageOpticalDevice& device) {
  SenseReply reply{};
  std::array<std::byte, kRequestSenseCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeRequestSense};
  cdb[4] = std::byte{kRequestSenseDataSize};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{reply.bytes}};
  reply.outcome = outcome_of(device.execute(cdb, data, kTimeout));
  return reply;
}

struct CapacityReply {
  CommandOutcome outcome;
  std::array<std::byte, kFormatCapacitiesResponseSize> bytes{};

  [[nodiscard]] std::uint8_t descriptor_type() const {
    return std::to_integer<std::uint8_t>(bytes[8]) & 0x03U;
  }
};

CapacityReply read_format_capacities(ImageOpticalDevice& device) {
  CapacityReply reply{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{reply.bytes}};
  reply.outcome = outcome_of(
      device.execute(make_parameter_cdb(kOpcodeReadFormatCapacities, kFormatCapacitiesResponseSize),
                     data, kTimeout));
  return reply;
}

void finish_format(ImageOpticalDevice& device) {
  for (int poll = 0; poll < 3; ++poll) {
    static_cast<void>(request_sense(device));
  }
}

// TU-09-109
TEST(ImageOpticalDeviceTest, ReportsAnUnformattedCapacityDescriptor) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));

  // When
  const CapacityReply reply = read_format_capacities(device);

  // Then
  EXPECT_EQ(reply.outcome.status, kScsiStatusGood);
  EXPECT_EQ(reply.descriptor_type(), 0x01U);
  EXPECT_EQ(scsi_be32(reply.bytes, 4), 64U);
}

// TU-09-110
TEST(ImageOpticalDeviceTest, ReportsAFormattedCapacityDescriptorByDefault) {
  // Given
  ImageOpticalDevice device(make_image(64));

  // When
  const CapacityReply reply = read_format_capacities(device);

  // Then
  EXPECT_EQ(reply.descriptor_type(), 0x02U);
}

// TU-09-111
TEST(ImageOpticalDeviceTest, AnswersNotReadyWhileFormatting) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));

  // When
  const CommandOutcome formatted = format_unit(device);
  DataBuffer none{};
  const CommandOutcome ready =
      outcome_of(device.execute(make_simple_cdb(kOpcodeTestUnitReady), none, kTimeout));

  // Then
  EXPECT_EQ(formatted.status, kScsiStatusGood);
  expect_sense(ready, kSenseKeyNotReady, kAscLogicalUnitNotReady, kAscqFormatInProgress);
}

// TU-09-112
TEST(ImageOpticalDeviceTest, ReportsFormatProgressInRequestSense) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);

  // When
  const SenseReply first = request_sense(device);
  const SenseReply second = request_sense(device);

  // Then
  EXPECT_EQ(first.outcome.status, kScsiStatusGood);
  for (const SenseReply* reply : {&first, &second}) {
    EXPECT_EQ(reply->sense().sense_key, kSenseKeyNotReady);
    EXPECT_EQ(reply->sense().asc, kAscLogicalUnitNotReady);
    EXPECT_EQ(reply->sense().ascq, kAscqFormatInProgress);
    EXPECT_TRUE(reply->sksv());
  }
  EXPECT_EQ(first.progress(), 0U);
  EXPECT_EQ(second.progress(), 0x8000U);
}

// TU-09-113
TEST(ImageOpticalDeviceTest, AnswersGetConfigurationWhileFormatting) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);
  std::array<std::byte, kConfigurationHeaderSize> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};

  // When
  const CommandOutcome outcome = outcome_of(device.execute(
      make_parameter_cdb(kOpcodeGetConfiguration, kConfigurationHeaderSize), data, kTimeout));

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
}

// TU-09-114
TEST(ImageOpticalDeviceTest, CompletesTheFormatAfterTheProgressPolls) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);
  static_cast<void>(request_sense(device));
  static_cast<void>(request_sense(device));

  // When
  const SenseReply last = request_sense(device);
  const CapacityReply capacity = read_format_capacities(device);

  // Then
  EXPECT_EQ(last.sense().sense_key, kSenseKeyNoSense);
  EXPECT_EQ(last.sense().asc, 0U);
  EXPECT_EQ(last.sense().ascq, 0U);
  EXPECT_FALSE(last.sksv());
  EXPECT_EQ(capacity.descriptor_type(), 0x02U);
}

// TU-09-115
TEST(ImageOpticalDeviceTest, LeavesAFormattedBdRWithAnIncompleteDiscAndOneTrack) {
  // Given
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  media.disc_status = 0;
  ImageOpticalDevice device(make_image(64), make_config(media));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);
  finish_format(device);
  std::array<std::byte, kDiscInformationResponseSize> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};
  static_cast<void>(
      device.execute(make_parameter_cdb(kOpcodeReadDiscInformation, kDiscInformationResponseSize),
                     data, kTimeout));

  // When
  const Result<DiscInformation> disc = parse_disc_information(response);
  const TrackInformation track = track_info(device, 1);

  // Then
  ASSERT_NE(disc.value_or_null(), nullptr);
  EXPECT_EQ(disc.value_or_null()->status, DiscStatus::kIncomplete);
  EXPECT_EQ(track.track_start, 0U);
  EXPECT_EQ(track.track_size, 64U);
  EXPECT_TRUE(track.next_writable_valid);
  EXPECT_EQ(track.next_writable_address, 0U);
}

// TU-09-116
TEST(ImageOpticalDeviceTest, EndsTheFormatWithTheConfiguredFailure) {
  // Given
  ImageOpticalDevice::Config config = make_config(unformatted_bd_re());
  config.format_failure = SenseData{.sense_key = kSenseKeyMediumError,
                                    .asc = kAscFormatCorrupted,
                                    .ascq = kAscqFormatCommandFailed};
  ImageOpticalDevice device(make_image(64), config);
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);
  static_cast<void>(request_sense(device));
  static_cast<void>(request_sense(device));

  // When
  const SenseReply last = request_sense(device);
  const CapacityReply capacity = read_format_capacities(device);

  // Then
  EXPECT_EQ(last.sense().sense_key, kSenseKeyMediumError);
  EXPECT_EQ(last.sense().asc, kAscFormatCorrupted);
  EXPECT_EQ(last.sense().ascq, kAscqFormatCommandFailed);
  EXPECT_EQ(capacity.descriptor_type(), 0x01U);
}

// TU-09-117
TEST(ImageOpticalDeviceTest, ReportsNoSenseWhenIdle) {
  // Given
  ImageOpticalDevice device(make_image(64));

  // When
  const SenseReply reply = request_sense(device);

  // Then
  EXPECT_EQ(reply.outcome.status, kScsiStatusGood);
  EXPECT_EQ(reply.sense().sense_key, kSenseKeyNoSense);
  EXPECT_EQ(reply.sense().asc, 0U);
  EXPECT_EQ(reply.sense().ascq, 0U);
  EXPECT_FALSE(reply.sksv());
}

std::array<std::byte, kFormatUnitCdbSize> format_unit_cdb() {
  std::array<std::byte, kFormatUnitCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeFormatUnit};
  cdb[1] = std::byte{0x11};
  return cdb;
}

// TU-09-118
TEST(ImageOpticalDeviceTest, RejectsAShortFormatUnitCdb) {
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  const std::array<std::byte, kFormatUnitCdbSize> cdb = format_unit_cdb();
  std::array<std::byte, kFormatParameterListSize> parameters = format_parameters();

  const CommandOutcome outcome = format_unit(
      device, std::span<const std::byte>{cdb}.first(kFormatUnitCdbSize - 1), parameters);

  expect_sense(outcome, kSenseKeyIllegalRequest, kAscInvalidFieldInCdb, 0);
}

// TU-09-119
TEST(ImageOpticalDeviceTest, RejectsAFormatUnitWithoutFormatData) {
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  std::array<std::byte, kFormatUnitCdbSize> cdb = format_unit_cdb();
  cdb[1] = std::byte{0x01};
  std::array<std::byte, kFormatParameterListSize> parameters = format_parameters();

  const CommandOutcome outcome = format_unit(device, cdb, parameters);

  expect_sense(outcome, kSenseKeyIllegalRequest, kAscInvalidFieldInCdb, 0);
}

// TU-09-120
TEST(ImageOpticalDeviceTest, RejectsAShortFormatParameterList) {
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  const std::array<std::byte, kFormatUnitCdbSize> cdb = format_unit_cdb();
  std::array<std::byte, kFormatParameterListSize> parameters = format_parameters();

  const CommandOutcome outcome = format_unit(
      device, cdb, std::span<std::byte>{parameters}.first(kFormatParameterListSize - 1));

  expect_sense(outcome, kSenseKeyIllegalRequest, kAscInvalidFieldInCdb, 0);
}

CommandOutcome format_with_parameter(std::size_t offset, std::byte value) {
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  const std::array<std::byte, kFormatUnitCdbSize> cdb = format_unit_cdb();
  std::array<std::byte, kFormatParameterListSize> parameters = format_parameters();
  parameters.at(offset) = value;
  return format_unit(device, cdb, parameters);
}

// TU-09-121
TEST(ImageOpticalDeviceTest, RejectsAFormatWithoutImmed) {
  expect_sense(format_with_parameter(1, std::byte{0x00}), kSenseKeyIllegalRequest,
               kAscInvalidFieldInParameterList, 0);
}

// TU-09-122
TEST(ImageOpticalDeviceTest, RejectsAFormatDescriptorLengthOtherThanEight) {
  expect_sense(format_with_parameter(3, std::byte{0x04}), kSenseKeyIllegalRequest,
               kAscInvalidFieldInParameterList, 0);
}

// TU-09-123
TEST(ImageOpticalDeviceTest, RejectsAFormatTypeOtherThanFullFormat) {
  expect_sense(format_with_parameter(8, std::byte{0x04}), kSenseKeyIllegalRequest,
               kAscInvalidFieldInParameterList, 0);
}

// TU-09-124
TEST(ImageOpticalDeviceTest, RejectsFormattingABdRom) {
  MediaProfile media;
  media.current_profile = 0x0040;
  ImageOpticalDevice device(make_image(64), make_config(media));

  expect_sense(format_unit(device), kSenseKeyIllegalRequest, kAscCannotWriteMedium,
               kAscqIncompatibleFormat);
}

// TU-09-125
TEST(ImageOpticalDeviceTest, RejectsFormattingAFormattedBdR) {
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));

  expect_sense(format_unit(device), kSenseKeyIllegalRequest, kAscCannotWriteMedium,
               kAscqCannotFormatIncompatibleMedium);
}

// TU-09-126
TEST(ImageOpticalDeviceTest, RejectsReadingAnUnformattedBdRe) {
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));

  expect_sense(read_blocks(device, 0, 1).outcome, kSenseKeyIllegalRequest, kAscCannotWriteMedium,
               kAscqMediumNotFormatted);
}

// TU-09-127
TEST(ImageOpticalDeviceTest, RejectsWritingAnUnformattedBdRe) {
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));

  expect_sense(write_blocks(device, 0, 1, std::byte{0x5A}), kSenseKeyIllegalRequest,
               kAscCannotWriteMedium, kAscqMediumNotFormatted);
}

// TU-09-128
TEST(ImageOpticalDeviceTest, PassesTheFormattedStateToTheRecordSink) {
  // Given
  SinkLog log;
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);

  // When
  finish_format(device);

  // Then
  EXPECT_EQ(log.blocks, 0U);
  ASSERT_TRUE(log.media.has_value());
  EXPECT_EQ(log.media->disc_status, 2U);
}

// TU-09-129
TEST(ImageOpticalDeviceTest, ReportsAWriteErrorWhenTheFormattedStateCannotBeKept) {
  // Given
  SinkLog log{.fail = true, .start = std::nullopt, .blocks = 0, .media = std::nullopt};
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);
  static_cast<void>(request_sense(device));
  static_cast<void>(request_sense(device));

  // When
  const SenseReply last = request_sense(device);

  // Then
  EXPECT_EQ(last.sense().sense_key, kSenseKeyMediumError);
  EXPECT_EQ(last.sense().asc, kAscWriteError);
}

// TU-09-130
TEST(ImageOpticalDeviceTest, RejectsAShortRequestSenseCdb) {
  ImageOpticalDevice device(make_image(64));
  std::array<std::byte, kRequestSenseCdbSize - 1> cdb{};
  cdb[0] = std::byte{kOpcodeRequestSense};
  std::array<std::byte, kRequestSenseDataSize> sense{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{sense}};

  expect_sense(outcome_of(device.execute(cdb, data, kTimeout)), kSenseKeyIllegalRequest,
               kAscInvalidFieldInCdb, 0);
}

// TU-09-131
TEST(ImageOpticalDeviceTest, RejectsARequestSenseBufferShorterThanTheAllocationLength) {
  ImageOpticalDevice device(make_image(64));
  std::array<std::byte, kRequestSenseCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeRequestSense};
  cdb[4] = std::byte{kRequestSenseDataSize};
  std::array<std::byte, kRequestSenseDataSize - 1> sense{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{sense}};

  expect_sense(outcome_of(device.execute(cdb, data, kTimeout)), kSenseKeyIllegalRequest,
               kAscInvalidFieldInCdb, 0);
}

// TU-09-132
TEST(ImageOpticalDeviceTest, RejectsAFormatCapacitiesBufferShorterThanTheAllocationLength) {
  ImageOpticalDevice device(make_image(64));
  std::array<std::byte, kFormatCapacitiesResponseSize - 1> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};

  expect_sense(outcome_of(device.execute(
                   make_parameter_cdb(kOpcodeReadFormatCapacities, kFormatCapacitiesResponseSize),
                   data, kTimeout)),
               kSenseKeyIllegalRequest, kAscInvalidFieldInCdb, 0);
}

// TU-09-133
TEST(ImageOpticalDeviceTest, ReplacesTheDeclaredTracksOfAFormattedBdR) {
  // Given
  MediaProfile media = bd_r_media({blank_track(0, 32)});
  media.disc_status = 0;
  ImageOpticalDevice device(make_image(64), make_config(media));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);
  finish_format(device);

  // When
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_EQ(track.track_size, 64U);
}

MediaProfile bd_r_with_disc_status(std::uint8_t disc_status, std::uint8_t last_session_state,
                                   std::vector<TrackProfile> tracks) {
  MediaProfile media = bd_r_media(std::move(tracks));
  media.disc_status = disc_status;
  media.last_session_state = last_session_state;
  return media;
}

TrackProfile session_track(std::uint16_t session, Lba start) {
  TrackProfile track = blank_track(start, 32);
  track.session = session;
  return track;
}

// TU-09-134
TEST(ImageOpticalDeviceTest, RejectsFormattingARecordedBdR) {
  ImageOpticalDevice device(make_image(64),
                            make_config(bd_r_with_disc_status(1, 1, {session_track(1, 0)})));

  expect_sense(format_unit(device), kSenseKeyIllegalRequest, kAscCannotWriteMedium,
               kAscqCannotFormatIncompatibleMedium);
}

// TU-09-135
TEST(ImageOpticalDeviceTest, ReportsUnknownCapacityForARecordedBdRWithoutClosedSessions) {
  ImageOpticalDevice device(make_image(64),
                            make_config(bd_r_with_disc_status(1, 1, {session_track(1, 0)})));

  EXPECT_EQ(read_format_capacities(device).descriptor_type(), 0x03U);
}

// TU-09-136
TEST(ImageOpticalDeviceTest, ReportsFormattedForABdRWhoseLastSessionIsClosed) {
  ImageOpticalDevice device(make_image(64),
                            make_config(bd_r_with_disc_status(2, 3, {session_track(1, 0)})));

  EXPECT_EQ(read_format_capacities(device).descriptor_type(), 0x02U);
}

// TU-09-137
TEST(ImageOpticalDeviceTest, ReportsFormattedForABdRWithAnEarlierSession) {
  ImageOpticalDevice device(
      make_image(64),
      make_config(bd_r_with_disc_status(1, 1, {session_track(1, 0), session_track(2, 32)})));

  EXPECT_EQ(read_format_capacities(device).descriptor_type(), 0x02U);
}

// TU-09-138
TEST(ImageOpticalDeviceTest, ReportsUnformattedForABlankBdR) {
  ImageOpticalDevice device(make_image(64),
                            make_config(bd_r_with_disc_status(0, 0, {session_track(1, 0)})));

  EXPECT_EQ(read_format_capacities(device).descriptor_type(), 0x01U);
}

MediaProfile recorded_srm_bd_r(std::optional<bool> pow_feature) {
  MediaProfile media = bd_r_media({session_track(1, 0)});
  media.disc_status = 1;
  media.last_session_state = 1;
  media.pow_feature = pow_feature;
  return media;
}

// TU-09-139
TEST(ImageOpticalDeviceTest, ReportsUnknownCapacityForARecordedSrmWithoutPow) {
  ImageOpticalDevice device(make_image(64), make_config(recorded_srm_bd_r(false)));

  EXPECT_EQ(read_format_capacities(device).descriptor_type(), 0x03U);
}

// TU-09-140
TEST(ImageOpticalDeviceTest, ReportsFormattedForASrmWithPow) {
  ImageOpticalDevice device(make_image(64), make_config(recorded_srm_bd_r(true)));

  EXPECT_EQ(read_format_capacities(device).descriptor_type(), 0x02U);
}

// TU-09-141
TEST(ImageOpticalDeviceTest, ReportsThePseudoOverwriteFeatureAfterFormattingABdR) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_with_disc_status(0, 0, {})));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);
  finish_format(device);
  std::array<std::byte, 16> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};

  // When
  static_cast<void>(device.execute(make_feature_cdb(kFeatureBdRPseudoOverwrite), data, kTimeout));

  // Then
  const Result<bool> current = parse_feature_current(response, kFeatureBdRPseudoOverwrite);
  ASSERT_NE(current.value_or_null(), nullptr);
  EXPECT_TRUE(*current.value_or_null());
}

// TU-09-142
TEST(ImageOpticalDeviceTest, FinalizesAFormattedBdRe) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(unformatted_bd_re()));
  ASSERT_EQ(format_unit(device).status, kScsiStatusGood);
  finish_format(device);
  std::array<std::byte, kDiscInformationResponseSize> response{};
  DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{response}};

  // When
  static_cast<void>(
      device.execute(make_parameter_cdb(kOpcodeReadDiscInformation, kDiscInformationResponseSize),
                     data, kTimeout));

  // Then
  const Result<DiscInformation> disc = parse_disc_information(response);
  ASSERT_NE(disc.value_or_null(), nullptr);
  EXPECT_EQ(disc.value_or_null()->status, DiscStatus::kFinalized);
  EXPECT_TRUE(disc.value_or_null()->last_session_complete);
}

std::array<std::byte, kReserveTrackCdbSize> reserve_track_cdb(std::uint32_t lba) {
  std::array<std::byte, kReserveTrackCdbSize> cdb{};
  cdb[0] = std::byte{kOpcodeReserveTrack};
  cdb[1] = std::byte{0x01};
  scsi_put_be32(cdb, 2, lba);
  return cdb;
}

CommandOutcome reserve_track(ImageOpticalDevice& device, std::span<const std::byte> cdb) {
  DataBuffer none{};
  const Result<CommandOutcome> result = device.execute(cdb, none, kTimeout);
  const CommandOutcome* outcome = result.value_or_null();
  if (outcome == nullptr) {
    return CommandOutcome{.status = kNoOutcome, .sense = std::nullopt, .transferred = 0};
  }
  return *outcome;
}

CommandOutcome reserve_track(ImageOpticalDevice& device, std::uint32_t lba) {
  return reserve_track(device, reserve_track_cdb(lba));
}

void expect_invalid_field(const CommandOutcome& outcome) {
  ASSERT_EQ(outcome.status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome.sense.has_value());
  EXPECT_EQ(outcome.sense->asc, kAscInvalidFieldInCdb);
}

// TU-09-143
TEST(ImageOpticalDeviceTest, ReserveTrackSplitsTheTrackAtTheLba) {
  // Given
  SinkLog log;
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));

  // When
  const CommandOutcome outcome = reserve_track(device, 64);

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  ASSERT_TRUE(log.media.has_value());
  ASSERT_EQ(log.media->tracks.size(), 2U);
  EXPECT_EQ(log.media->tracks[0].size, 64U);
  EXPECT_EQ(log.media->tracks[1].start, 64U);
  EXPECT_EQ(log.media->tracks[1].size, 64U);
  EXPECT_EQ(log.media->tracks[1].next_writable_address, 64U);
  EXPECT_TRUE(log.media->tracks[1].next_writable_valid);
}

// TU-09-200
TEST(ImageOpticalDeviceTest, ReserveTrackAtTheNwaClosesTheEarlierTrack) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  ASSERT_EQ(write_blocks(device, 0, 32, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(reserve_track(device, 32).status, kScsiStatusGood);

  // When
  const TrackInformation first = track_info(device, 1);

  // Then
  EXPECT_FALSE(first.next_writable_valid);
}

// TU-09-201
TEST(ImageOpticalDeviceTest, AppendsToTheLaterTrackAfterReservingAtTheNwa) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  ASSERT_EQ(write_blocks(device, 0, 32, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(reserve_track(device, 32).status, kScsiStatusGood);

  // When
  const CommandOutcome outcome = write_blocks(device, 32, 32, std::byte{0x7C});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
}

// TU-09-144
TEST(ImageOpticalDeviceTest, ReserveTrackDividesTheFreeBlocks) {
  // Given
  SinkLog log;
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));
  ASSERT_EQ(write_blocks(device, 0, 32, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const CommandOutcome outcome = reserve_track(device, 64);

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  ASSERT_TRUE(log.media.has_value());
  ASSERT_EQ(log.media->tracks.size(), 2U);
  EXPECT_EQ(log.media->tracks[0].free_blocks, 32U);
  EXPECT_EQ(log.media->tracks[1].free_blocks, 64U);
}

// TU-09-145
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsAnLbaBeyondTheDisc) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));

  // When
  const CommandOutcome outcome = reserve_track(device, 128);

  // Then
  ASSERT_EQ(outcome.status, kScsiStatusCheckCondition);
  ASSERT_TRUE(outcome.sense.has_value());
  EXPECT_EQ(outcome.sense->asc, kAscLbaOutOfRange);
}

// TU-09-146
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsAnLbaOffTheClusterBoundary) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));

  // When / Then
  expect_invalid_field(reserve_track(device, 33));
}

// TU-09-147
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsAClosedTrack) {
  // Given
  TrackProfile closed = blank_track(0, 128);
  closed.next_writable_valid = false;
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({closed})));

  // When / Then
  expect_invalid_field(reserve_track(device, 64));
}

// TU-09-148
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsAnLbaBeforeTheNextWritableAddress) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  ASSERT_EQ(write_blocks(device, 0, 96, std::byte{0x5A}).status, kScsiStatusGood);

  // When / Then
  expect_invalid_field(reserve_track(device, 64));
}

// TU-09-149
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsTheStartOfATrack) {
  // Given
  ImageOpticalDevice device(make_image(128),
                            make_config(bd_r_media({blank_track(0, 64), blank_track(64, 64)})));

  // When / Then
  expect_invalid_field(reserve_track(device, 64));
}

// TU-09-150
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsATrackShorterThanACluster) {
  // Given
  ImageOpticalDevice device(make_image(100), make_config(bd_r_media({blank_track(0, 100)})));

  // When / Then
  expect_invalid_field(reserve_track(device, 96));
}

// TU-09-151
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsABdRe) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_re_media()));

  // When / Then
  expect_invalid_field(reserve_track(device, 64));
}

// TU-09-152
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsTheSizeForm) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  std::array<std::byte, kReserveTrackCdbSize> cdb = reserve_track_cdb(64);
  cdb[1] = std::byte{0};

  // When / Then
  expect_invalid_field(reserve_track(device, cdb));
}

// TU-09-153
TEST(ImageOpticalDeviceTest, ReportsAWriteErrorWhenTheRecordSinkFailsOnReserveTrack) {
  // Given
  SinkLog log;
  log.fail = true;
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));

  // When
  const CommandOutcome outcome = reserve_track(device, 64);

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusCheckCondition);
}

// TU-09-154
TEST(ImageOpticalDeviceTest, WritesToATrackMadeByReserveTrack) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  ASSERT_EQ(reserve_track(device, 64).status, kScsiStatusGood);

  // When
  const CommandOutcome outcome = write_blocks(device, 64, 32, std::byte{0x5A});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
}

// TU-09-155
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsAShortCdb) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({blank_track(0, 128)})));
  const std::array<std::byte, kReserveTrackCdbSize> cdb = reserve_track_cdb(64);

  // When / Then
  expect_invalid_field(reserve_track(device, std::span<const std::byte>{cdb}.first(1)));
}

// TU-09-156
TEST(ImageOpticalDeviceTest, ReserveTrackRejectsADiscWithoutTracks) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(bd_r_media({})));

  // When / Then
  expect_invalid_field(reserve_track(device, 64));
}

// TU-09-157
TEST(ImageOpticalDeviceTest, ReducesTheFreeBlocksAsTheNwaAdvances) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x5A}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);

  // When
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_EQ(track.free_blocks, 32U);
}

// TU-09-158
TEST(ImageOpticalDeviceTest, ReportsNoFreeBlocksInAFilledTrack) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(bd_r_media()));
  ASSERT_EQ(write_blocks(device, 0, 64, std::byte{0x5A}).status, kScsiStatusGood);

  // When
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_EQ(track.free_blocks, 0U);
}

std::array<std::byte, 16> feature_response(const MediaProfile& media, std::uint16_t feature,
                                           std::size_t& transferred) {
  ImageOpticalDevice device(make_image(8), make_config(media));
  Sink sink(16);
  DataBuffer data = sink.data();
  const auto result = device.execute(make_feature_cdb(feature), data, kTimeout);
  std::array<std::byte, 16> response{};
  transferred = result.value_or_null() == nullptr ? 0 : result.value_or_null()->transferred;
  for (std::size_t index = 0; index < response.size(); ++index) {
    response[index] = sink.at(index);
  }
  return response;
}

constexpr std::size_t kFeatureDescriptorEnd = 16;
constexpr std::size_t kFeatureCurrentByte = 10;
constexpr std::size_t kFeatureFlagsByte = 12;

MediaProfile formatted_bd_re() {
  MediaProfile media;
  media.current_profile = kProfileBdRe;
  media.disc_status = 2;
  return media;
}

// TU-09-159
TEST(ImageOpticalDeviceTest, ReportsTheBdWriteFeatureCurrentOnAFormattedBdRe) {
  // Given
  const MediaProfile media = formatted_bd_re();

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[8], std::byte{0x00});
  EXPECT_EQ(response[9], std::byte{0x41});
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x01});
}

// TU-09-160
TEST(ImageOpticalDeviceTest, ReportsTheDeclaredBdWriteFeature) {
  // Given
  MediaProfile media = formatted_bd_re();
  media.bd_write_feature = false;

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x00});
}

// TU-09-161
TEST(ImageOpticalDeviceTest, ReportsTheBdWriteFeatureNotCurrentOnAnUnformattedBdRe) {
  // Given
  MediaProfile media = formatted_bd_re();
  media.disc_status = 0;

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x00});
}

// TU-09-162
TEST(ImageOpticalDeviceTest, ReportsTheBdWriteFeatureNotCurrentOnABdR) {
  // Given
  const MediaProfile media = bd_r_media_with_status(1);

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x00});
}

MediaProfile streaming_bd_re(bool current, bool stream_writing) {
  MediaProfile media = formatted_bd_re();
  media.real_time_streaming =
      RealTimeStreaming{.current = current, .stream_writing = stream_writing};
  return media;
}

// TU-09-163
TEST(ImageOpticalDeviceTest, ReportsTheDeclaredRealTimeStreamingFeature) {
  // Given
  const MediaProfile media = streaming_bd_re(true, true);

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response =
      feature_response(media, kFeatureRealTimeStreaming, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[8], std::byte{0x01});
  EXPECT_EQ(response[9], std::byte{0x07});
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x01});
  EXPECT_EQ(response[kFeatureFlagsByte], std::byte{0x01});
}

// TU-09-164
TEST(ImageOpticalDeviceTest, ReturnsOnlyTheHeaderWithoutTheRealTimeStreamingFeature) {
  // Given
  const MediaProfile media = formatted_bd_re();

  // When
  std::size_t transferred = 0;
  static_cast<void>(feature_response(media, kFeatureRealTimeStreaming, transferred));

  // Then
  EXPECT_EQ(transferred, kConfigurationHeaderSize);
}

constexpr std::size_t kStreamingByte = 10;

CommandOutcome write_streaming(ImageOpticalDevice& device, std::uint32_t lba, std::byte flags,
                               std::byte byte1) {
  std::vector<std::byte> payload(kLogicalBlockSize, std::byte{0x5A});
  DataBuffer data{DataBuffer::Direction::kToDevice, std::span{payload}};
  std::array<std::byte, kWrite12CdbSize> cdb = make_write12_cdb(lba, 1);
  cdb[1] = byte1;
  cdb[kStreamingByte] = flags;
  return outcome_of(device.execute(cdb, data, kTimeout));
}

constexpr std::byte kStreamingFlag{0x80};
constexpr std::byte kForceUnitAccessFlag{0x08};

// TU-09-165
TEST(ImageOpticalDeviceTest, AcceptsAStreamingWriteWhenTheDriveStreams) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(streaming_bd_re(true, true)));

  // When
  const CommandOutcome outcome = write_streaming(device, 32, kStreamingFlag, std::byte{0});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  ASSERT_EQ(device.streamed_writes().size(), 1U);
  EXPECT_EQ(device.streamed_writes()[0], 32U);
}

// TU-09-166
TEST(ImageOpticalDeviceTest, RejectsAStreamingWriteWithoutTheRealTimeStreamingFeature) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(formatted_bd_re()));

  // When
  const CommandOutcome outcome = write_streaming(device, 32, kStreamingFlag, std::byte{0});

  // Then
  expect_invalid_field(outcome);
}

// TU-09-167
TEST(ImageOpticalDeviceTest, RejectsAStreamingWriteWhenTheFeatureIsNotCurrent) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(streaming_bd_re(false, true)));

  // When
  const CommandOutcome outcome = write_streaming(device, 32, kStreamingFlag, std::byte{0});

  // Then
  expect_invalid_field(outcome);
}

// TU-09-168
TEST(ImageOpticalDeviceTest, RejectsAStreamingWriteWithoutStreamWriting) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(streaming_bd_re(true, false)));

  // When
  const CommandOutcome outcome = write_streaming(device, 32, kStreamingFlag, std::byte{0});

  // Then
  expect_invalid_field(outcome);
}

// TU-09-169
TEST(ImageOpticalDeviceTest, RejectsAStreamingWriteWithForceUnitAccess) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(streaming_bd_re(true, true)));

  // When
  const CommandOutcome outcome = write_streaming(device, 32, kStreamingFlag, kForceUnitAccessFlag);

  // Then
  expect_invalid_field(outcome);
}

// TU-09-170
TEST(ImageOpticalDeviceTest, DoesNotRecordAWriteWithoutStreaming) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(streaming_bd_re(true, true)));

  // When
  const CommandOutcome outcome = write_streaming(device, 32, std::byte{0}, std::byte{0});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  EXPECT_TRUE(device.streamed_writes().empty());
}

// TU-09-171
TEST(ImageOpticalDeviceTest, ReportsTheRealTimeStreamingFeatureWithoutStreamWriting) {
  // Given
  const MediaProfile media = streaming_bd_re(true, false);

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response =
      feature_response(media, kFeatureRealTimeStreaming, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x01});
  EXPECT_EQ(response[kFeatureFlagsByte], std::byte{0x00});
}

MediaProfile vnr_bd_r(bool bd_write_current, bool svnr) {
  MediaProfile media = bd_r_media();
  media.bd_write_feature = bd_write_current;
  media.bd_write_svnr = svnr;
  return media;
}

constexpr std::byte kVnrFlag{0x40};

// TU-09-189
TEST(ImageOpticalDeviceTest, ReportsSvnrInTheBdWriteFeature) {
  // Given
  const MediaProfile media = vnr_bd_r(true, true);

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[8], std::byte{0x00});
  EXPECT_EQ(response[9], std::byte{0x41});
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x01});
  EXPECT_EQ(response[kFeatureFlagsByte], std::byte{0x01});
}

// TU-09-190
TEST(ImageOpticalDeviceTest, ReportsTheBdWriteFeatureWithoutSvnr) {
  // Given
  const MediaProfile media = vnr_bd_r(true, false);

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureFlagsByte], std::byte{0x00});
}

// TU-09-191
TEST(ImageOpticalDeviceTest, AcceptsAVnrWriteWhenTheDriveSupportsVnr) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(vnr_bd_r(true, true)));

  // When
  const CommandOutcome outcome = write_streaming(device, 0, kVnrFlag, std::byte{0});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  ASSERT_EQ(device.vnr_writes().size(), 1U);
  EXPECT_EQ(device.vnr_writes()[0], 0U);
  EXPECT_TRUE(device.streamed_writes().empty());
}

// TU-09-192
TEST(ImageOpticalDeviceTest, RejectsAVnrWriteWithoutSvnr) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(vnr_bd_r(true, false)));

  // When
  const CommandOutcome outcome = write_streaming(device, 0, kVnrFlag, std::byte{0});

  // Then
  expect_invalid_field(outcome);
}

// TU-09-193
TEST(ImageOpticalDeviceTest, RejectsAVnrWriteWhenTheBdWriteFeatureIsNotCurrent) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(vnr_bd_r(false, true)));

  // When
  const CommandOutcome outcome = write_streaming(device, 0, kVnrFlag, std::byte{0});

  // Then
  expect_invalid_field(outcome);
}

// TU-09-194
TEST(ImageOpticalDeviceTest, DoesNotRecordAWriteWithoutVnr) {
  // Given
  ImageOpticalDevice device(make_image(64), make_config(vnr_bd_r(true, true)));

  // When
  const CommandOutcome outcome = write_streaming(device, 0, std::byte{0}, std::byte{0});

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  EXPECT_TRUE(device.vnr_writes().empty());
}

// TU-09-195
TEST(ImageOpticalDeviceTest, ReportsTheBdWriteFeatureCurrentOnAPseudoOverwriteBdR) {
  // Given
  MediaProfile media = bd_r_media_with_status(1);
  media.pow_feature = true;

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x01});
}

// TU-09-172
TEST(ImageOpticalDeviceTest, StartsWithZerosWhenOnlyTheSizeIsGiven) {
  // Given
  constexpr std::uint64_t kBlocks = 64;
  ImageOpticalDevice device(kBlocks, ImageOpticalDevice::Config{});
  Sink capacity(kReadCapacity10DataSize);
  DataBuffer capacity_data = capacity.data();
  Sink block(kLogicalBlockSize);
  DataBuffer block_data = block.data();

  // When
  const auto capacity_result =
      device.execute(make_simple_cdb(kOpcodeReadCapacity10), capacity_data, kTimeout);
  const auto read_result = device.execute(make_read10_cdb(0, 1), block_data, kTimeout);

  // Then
  ASSERT_NE(capacity_result.value_or_null(), nullptr);
  EXPECT_EQ(capacity.at(3), std::byte{kBlocks - 1});
  const CommandOutcome* read = read_result.value_or_null();
  ASSERT_NE(read, nullptr);
  EXPECT_EQ(read->status, kScsiStatusGood);
  for (std::size_t index = 0; index < kLogicalBlockSize; ++index) {
    EXPECT_EQ(block.at(index), std::byte{0});
  }
}

// 記録の待ち時間 20 ms の BD-RE の仮想ディスクの構成。
ImageOpticalDevice::Config delayed_bd_re_config() {
  ImageOpticalDevice::Config config = make_config(bd_re_media());
  config.write_delay = std::chrono::milliseconds{20};
  return config;
}

// TU-09-174
TEST(ImageOpticalDeviceTest, WaitsTheWriteDelayBeforeWrite12) {
  // Given
  ImageOpticalDevice device(make_image(64), delayed_bd_re_config());
  const auto started = std::chrono::steady_clock::now();

  // When
  const CommandOutcome written = write_blocks(device, 0, 1, std::byte{0x61});

  // Then
  EXPECT_EQ(written.status, kScsiStatusGood);
  EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::milliseconds{20});
}

// TU-09-175
TEST(ImageOpticalDeviceTest, WaitsTheWriteDelayBeforeSynchronizeCache) {
  // Given
  ImageOpticalDevice device(make_image(64), delayed_bd_re_config());
  const auto started = std::chrono::steady_clock::now();

  // When
  const CommandOutcome synchronized = synchronize(device);

  // Then
  EXPECT_EQ(synchronized.status, kScsiStatusGood);
  EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::milliseconds{20});
}

MediaProfile pow_media(std::vector<TrackProfile> tracks, Lba unrecorded_start) {
  MediaProfile media = bd_r_media(std::move(tracks));
  media.pow_feature = true;
  media.unrecorded_start = unrecorded_start;
  return media;
}

// POW 機能が current で、LBA 0〜31 を記録済み（NWA 32）にした BD-R のイメージを作る。
ImageOpticalDevice make_recorded_pow_device() {
  ImageOpticalDevice device(make_image(128), make_config(pow_media({blank_track(0, 128)}, 0)));
  EXPECT_EQ(write_blocks(device, 0, 32, std::byte{0x5A}).status, kScsiStatusGood);
  return device;
}

void expect_write_rejected(ImageOpticalDevice& device, std::uint32_t lba,
                           std::uint32_t block_count) {
  expect_sense(write_blocks(device, lba, block_count, std::byte{0x7C}), kSenseKeyIllegalRequest,
               kAscLbaOutOfRange, kAscqInvalidAddressForWrite);
}

// POW 機能が current で、トラックごとに記録済みの範囲を持つ BD-R のイメージを作る。
// recorded の各範囲は、そのトラックの先頭から追記して SYNCHRONIZE CACHE で記録する。
ImageOpticalDevice make_pow_device_with_tracks(std::uint64_t blocks,
                                               std::vector<TrackProfile> tracks,
                                               const std::vector<std::pair<Lba, Lba>>& recorded) {
  MediaProfile media = pow_media(std::move(tracks), 0);
  media.unrecorded_from_tracks = true;
  ImageOpticalDevice device(make_image(blocks), make_config(media));
  for (const auto& [start, count] : recorded) {
    EXPECT_EQ(write_blocks(device, static_cast<std::uint32_t>(start),
                           static_cast<std::uint32_t>(count), std::byte{0x5A})
                  .status,
              kScsiStatusGood);
  }
  EXPECT_EQ(synchronize(device).status, kScsiStatusGood);
  return device;
}

// fail_at 回目（0 から数える）の記録だけを失敗させる。
class CountdownRecordSink final : public RecordSink {
 public:
  explicit CountdownRecordSink(std::size_t fail_at) : remaining_(fail_at) {}

  Result<void> recorded(Lba /*start*/, std::span<const std::byte> /*data*/,
                        const MediaProfile& /*media*/) override {
    if (remaining_-- == 0) {
      return Error{.code = ErrorCode::kDeviceIo,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "sink failed"};
    }
    return {};
  }

 private:
  std::size_t remaining_;
};

// TU-09-176
TEST(ImageOpticalDeviceTest, ReplacesTheContentWhenARecordedPositionIsOverwritten) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();

  // When
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x7C}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);
  const ReadBack read = read_blocks(device, 0, 32);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0x7C});
  EXPECT_EQ(block_head(read, 1), std::byte{0x5A});
  EXPECT_EQ(block_head(read, 31), std::byte{0x5A});
}

// TU-09-177
TEST(ImageOpticalDeviceTest, ConsumesAnEccBlockOfTheTrackWhenARecordedPositionIsOverwritten) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x7C}).status, kScsiStatusGood);

  // When
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_EQ(track.next_writable_address, 64U);
  EXPECT_EQ(track.last_recorded_address, 63U);
  EXPECT_EQ(track.free_blocks, 64U);
}

// TU-09-178
TEST(ImageOpticalDeviceTest, TreatsAWriteAtTheOldNwaAsAnOverwriteAfterAnOverwrite) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x7C}).status, kScsiStatusGood);

  // When
  const CommandOutcome outcome = write_blocks(device, 32, 1, std::byte{0x6B});
  const TrackInformation track = track_info(device, 1);

  // Then
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  EXPECT_EQ(track.next_writable_address, 96U);
}

// TU-09-179
TEST(ImageOpticalDeviceTest, RecordsACopyOfTheOverwrittenClusterAtTheNwa) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x7C}).status, kScsiStatusGood);

  // When
  const ReadBack read = read_blocks(device, 32, 32);

  // Then
  EXPECT_EQ(read.outcome.status, kScsiStatusGood);
  EXPECT_EQ(block_head(read, 0), std::byte{0x7C});
  EXPECT_EQ(block_head(read, 1), std::byte{0x5A});
  EXPECT_EQ(block_head(read, 31), std::byte{0x5A});
}

// TU-09-180
TEST(ImageOpticalDeviceTest, PadsTheAppendedTailBeforeRecordingTheCopy) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();
  ASSERT_EQ(write_blocks(device, 32, 1, std::byte{0x6B}).status, kScsiStatusGood);

  // When
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x7C}).status, kScsiStatusGood);
  ASSERT_EQ(synchronize(device).status, kScsiStatusGood);
  const TrackInformation track = track_info(device, 1);
  const ReadBack read = read_blocks(device, 32, 64);

  // Then
  EXPECT_EQ(track.next_writable_address, 96U);
  EXPECT_EQ(block_head(read, 0), std::byte{0x6B});
  EXPECT_EQ(block_head(read, 1), std::byte{0});
  EXPECT_EQ(block_head(read, 31), std::byte{0});
  EXPECT_EQ(block_head(read, 32), std::byte{0x7C});
  EXPECT_EQ(block_head(read, 33), std::byte{0x5A});
}

// TU-09-181
TEST(ImageOpticalDeviceTest, RejectsAWriteSpanningRecordedAndUnrecordedBlocks) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();

  // When / Then
  expect_write_rejected(device, 31, 2);
}

// TU-09-182
TEST(ImageOpticalDeviceTest, RejectsAnOverwriteWithoutThePowFeature) {
  // Given
  TrackProfile track = blank_track(0, 128);
  track.next_writable_address = 32;
  MediaProfile media = pow_media({track}, 32);
  media.pow_feature = std::nullopt;
  ImageOpticalDevice device(make_image(128), make_config(media));

  // When / Then
  expect_write_rejected(device, 0, 1);
}

// TU-09-183
TEST(ImageOpticalDeviceTest, RejectsAnOverwriteOutsideEveryTrack) {
  // Given
  ImageOpticalDevice device(make_image(128), make_config(pow_media({blank_track(0, 32)}, 128)));

  // When / Then
  expect_write_rejected(device, 64, 1);
}

// TU-09-184
TEST(ImageOpticalDeviceTest, RejectsAnOverwriteWhenTheTrackHasNoNwa) {
  // Given
  TrackProfile track = blank_track(0, 128);
  track.next_writable_valid = false;
  ImageOpticalDevice device(make_image(128), make_config(pow_media({track}, 32)));

  // When / Then
  expect_write_rejected(device, 0, 1);
}

// TU-09-185
TEST(ImageOpticalDeviceTest, RejectsAnOverwriteWhenOpenTracksHaveNoRoomForEveryCopy) {
  // Given
  TrackProfile track = blank_track(0, 64);
  track.next_writable_address = 32;
  ImageOpticalDevice device(make_image(64), make_config(pow_media({track}, 64)));

  // When / Then
  expect_write_rejected(device, 0, 64);
}

// TU-09-197
TEST(ImageOpticalDeviceTest, MovesTheNextCopyToTheNextOpenTrackWhenACopyFillsTheTrack) {
  // Given
  ImageOpticalDevice device =
      make_pow_device_with_tracks(160, {blank_track(0, 96), blank_track(96, 64)}, {{0, 64}});

  // When
  ASSERT_EQ(write_blocks(device, 0, 64, std::byte{0x7C}).status, kScsiStatusGood);
  const TrackInformation first = track_info(device, 1);
  const TrackInformation second = track_info(device, 2);

  // Then
  EXPECT_FALSE(first.next_writable_valid);
  EXPECT_EQ(second.next_writable_address, 128U);
}

// TU-09-198
TEST(ImageOpticalDeviceTest, RecordsTheCopyOfAClosedTrackInTheNextOpenTrackAfterIt) {
  // Given
  ImageOpticalDevice device = make_pow_device_with_tracks(
      160, {blank_track(0, 64), blank_track(64, 32), blank_track(96, 64)}, {{0, 32}, {64, 32}});

  // When
  ASSERT_EQ(write_blocks(device, 64, 1, std::byte{0x7C}).status, kScsiStatusGood);
  const TrackInformation first = track_info(device, 1);
  const TrackInformation third = track_info(device, 3);

  // Then
  EXPECT_EQ(third.next_writable_address, 128U);
  EXPECT_EQ(first.next_writable_address, 32U);
}

// TU-09-199
TEST(ImageOpticalDeviceTest, RecordsTheCopyInTheFirstOpenTrackWhenNoOpenTrackFollows) {
  // Given
  ImageOpticalDevice device = make_pow_device_with_tracks(
      128, {blank_track(0, 96), blank_track(96, 32)}, {{0, 32}, {96, 32}});

  // When
  ASSERT_EQ(write_blocks(device, 96, 1, std::byte{0x7C}).status, kScsiStatusGood);
  const TrackInformation first = track_info(device, 1);

  // Then
  EXPECT_EQ(first.next_writable_address, 64U);
  EXPECT_TRUE(first.next_writable_valid);
}

// TU-09-186
TEST(ImageOpticalDeviceTest, PassesTheCopyAndTheAdvancedNwaToTheRecordSinkOnOverwrite) {
  // Given
  SinkLog log;
  ImageOpticalDevice device = make_recorded_pow_device();
  device.attach_record_sink(std::make_unique<LoggingRecordSink>(log));

  // When
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x7C}).status, kScsiStatusGood);

  // Then
  ASSERT_TRUE(log.start.has_value());
  EXPECT_EQ(*log.start, 32U);
  EXPECT_EQ(log.blocks, 32U);
  ASSERT_TRUE(log.media.has_value());
  EXPECT_EQ(log.media->tracks[0].next_writable_address, 64U);
}

// TU-09-188
TEST(ImageOpticalDeviceTest, PassesTheOverwrittenRangeToTheRecordSink) {
  // Given
  SinkLog log;
  ImageOpticalDevice device = make_recorded_pow_device();
  device.attach_record_sink(std::make_unique<FirstRecordLog>(log));
  log.start.reset();

  // When
  ASSERT_EQ(write_blocks(device, 0, 1, std::byte{0x7C}).status, kScsiStatusGood);

  // Then
  ASSERT_TRUE(log.start.has_value());
  EXPECT_EQ(*log.start, 0U);
  EXPECT_EQ(log.blocks, 1U);
}

// TU-09-187
TEST(ImageOpticalDeviceTest, ReportsAWriteErrorWhenTheRecordSinkFailsOnTheOverwrittenRange) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();
  device.attach_record_sink(std::make_unique<CountdownRecordSink>(0));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 1, std::byte{0x7C});

  // Then
  expect_sense(outcome, kSenseKeyMediumError, kAscWriteError, 0);
}

// TU-09-187
TEST(ImageOpticalDeviceTest, ReportsAWriteErrorWhenTheRecordSinkFailsOnTheCopy) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();
  device.attach_record_sink(std::make_unique<CountdownRecordSink>(1));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 1, std::byte{0x7C});

  // Then
  expect_sense(outcome, kSenseKeyMediumError, kAscWriteError, 0);
}

// TU-09-187
TEST(ImageOpticalDeviceTest, ReportsAWriteErrorWhenTheRecordSinkFailsOnTheAppendedTail) {
  // Given
  ImageOpticalDevice device = make_recorded_pow_device();
  ASSERT_EQ(write_blocks(device, 32, 1, std::byte{0x6B}).status, kScsiStatusGood);
  device.attach_record_sink(std::make_unique<CountdownRecordSink>(0));

  // When
  const CommandOutcome outcome = write_blocks(device, 0, 1, std::byte{0x7C});

  // Then
  expect_sense(outcome, kSenseKeyMediumError, kAscWriteError, 0);
}

// TU-09-212
TEST(ImageOpticalDeviceTest, ReportsTheBdWriteFeatureNotCurrentOnAFinalizedBdR) {
  // Given
  MediaProfile media = bd_r_media_with_status(2);
  media.pow_feature = true;

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x00});
}

// TU-09-213
TEST(ImageOpticalDeviceTest, KeepsTheDeclaredBdWriteFeatureOnAFinalizedBdR) {
  // Given
  MediaProfile media = bd_r_media_with_status(2);
  media.pow_feature = true;
  media.bd_write_feature = true;

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x01});
}

// TU-09-196
TEST(ImageOpticalDeviceTest, ReportsTheBdWriteFeatureNotCurrentOnARandomRecordingBdR) {
  // Given
  MediaProfile media = bd_r_media_with_status(1);
  constexpr std::uint16_t kProfileBdRRandom = 0x0042;
  media.current_profile = kProfileBdRRandom;
  media.pow_feature = true;

  // When
  std::size_t transferred = 0;
  const std::array<std::byte, 16> response = feature_response(media, kFeatureBdWrite, transferred);

  // Then
  ASSERT_EQ(transferred, kFeatureDescriptorEnd);
  EXPECT_EQ(response[kFeatureCurrentByte], std::byte{0x00});
}

// 仮想ディスクが範囲を記録したことと、シグナルを送ったことを、起きた順に書き留める。
std::vector<std::string>* g_stop_events = nullptr;

int record_signal(int signal) {
  g_stop_events->push_back("signal " + std::to_string(signal));
  return 0;
}

class StopEventSink final : public RecordSink {
 public:
  Result<void> recorded(Lba start, std::span<const std::byte> data,
                        const MediaProfile& /*media*/) override {
    g_stop_events->push_back("record " + std::to_string(start) + "+" +
                             std::to_string(data.size() / kLogicalBlockSize));
    return {};
  }
};

ImageOpticalDevice make_stopping_device(std::uint64_t kill_after_writes) {
  ImageOpticalDevice::Config config = make_config(bd_re_media());
  config.kill_after_writes = kill_after_writes;
  config.raise_signal = &record_signal;
  return {make_image(64), config};
}

// TU-09-202
TEST(ImageOpticalDeviceTest, SendsSigkillAfterTheGivenNumberOfWrites) {
  // Given
  std::vector<std::string> events;
  g_stop_events = &events;
  ImageOpticalDevice device = make_stopping_device(2);

  // When
  static_cast<void>(write_blocks(device, 0, 1, std::byte{0x5A}));
  static_cast<void>(write_blocks(device, 0, 1, std::byte{0x5A}));

  // Then
  EXPECT_EQ(events, std::vector<std::string>{"signal " + std::to_string(SIGKILL)});
}

// TU-09-203
TEST(ImageOpticalDeviceTest, DoesNotSendASignalBeforeTheGivenNumberOfWrites) {
  // Given
  std::vector<std::string> events;
  g_stop_events = &events;
  ImageOpticalDevice device = make_stopping_device(2);

  // When
  static_cast<void>(write_blocks(device, 0, 1, std::byte{0x5A}));

  // Then
  EXPECT_TRUE(events.empty());
}

// TU-09-204
TEST(ImageOpticalDeviceTest, RecordsTheBufferedBlocksBeforeSendingTheSignal) {
  // Given
  std::vector<std::string> events;
  g_stop_events = &events;
  ImageOpticalDevice device = make_stopping_device(1);
  device.attach_record_sink(std::make_unique<StopEventSink>());

  // When
  static_cast<void>(write_blocks(device, 0, 1, std::byte{0x5A}));

  // Then
  const std::vector<std::string> expected{"record 0+1", "signal " + std::to_string(SIGKILL)};
  EXPECT_EQ(events, expected);
}

// 記録した ECC ブロックごとの、最後の中身の先頭のバイト
class LastBytesSink final : public RecordSink {
 public:
  explicit LastBytesSink(std::map<Lba, std::byte>& bytes) : bytes_(bytes) {}
  Result<void> recorded(Lba start, std::span<const std::byte> data,
                        const MediaProfile& /*media*/) override {
    for (std::size_t offset = 0; offset < data.size(); offset += kEccBlockSize) {
      bytes_.insert_or_assign((start + (offset / kLogicalBlockSize)) / kLogicalBlocksPerEccBlock,
                              data[offset]);
    }
    return {};
  }

 private:
  std::map<Lba, std::byte>& bytes_;
};

// TU-09-211
TEST(ImageOpticalDeviceTest, LosesTheUnsynchronizedEccBlocksWhenStopped) {
  // Given
  constexpr std::byte kOld{0x11};
  constexpr std::byte kNew{0x5A};
  std::vector<std::string> events;
  g_stop_events = &events;
  ImageOpticalDevice::Config config = make_config(bd_re_media());
  config.kill_after_writes = 3;
  config.raise_signal = &record_signal;
  ImageOpticalDevice device(std::vector<std::byte>(std::size_t{6} * kEccBlockSize, kOld), config);
  std::map<Lba, std::byte> last;
  device.attach_record_sink(std::make_unique<LastBytesSink>(last));
  device.set_unsynced_loss(UnsyncedLoss::kOdd);
  static_cast<void>(write_blocks(device, 32, 32, kNew));
  static_cast<void>(synchronize(device));

  // When
  static_cast<void>(write_blocks(device, 64, 64, kNew));
  static_cast<void>(write_blocks(device, 160, 32, kNew));

  // Then
  EXPECT_EQ(last, (std::map<Lba, std::byte>{{1, kNew}, {2, kNew}, {3, kOld}, {5, kOld}}));
}

// TU-09-205
TEST(ImageOpticalDeviceTest, SendsTheSignalWithoutRecordingAgainWhenTheBufferIsEmpty) {
  // Given
  std::vector<std::string> events;
  g_stop_events = &events;
  ImageOpticalDevice device = make_stopping_device(1);
  device.attach_record_sink(std::make_unique<StopEventSink>());

  // When
  static_cast<void>(write_blocks(device, 0, kEccBlocks, std::byte{0x5A}));

  // Then
  const std::vector<std::string> expected{"record 0+32", "signal " + std::to_string(SIGKILL)};
  EXPECT_EQ(events, expected);
}

InjectionRule losing_a_write(std::optional<std::uint8_t> reported_by = std::nullopt) {
  return InjectionRule{.opcode = kOpcodeWrite12,
                       .lba = std::nullopt,
                       .skip_count = 0,
                       .fire_count = 1,
                       .sense = SenseData{.sense_key = kSenseKeyMediumError,
                                          .asc = kAscWriteError,
                                          .ascq = 0,
                                          .is_deferred = true},
                       .loses_write = true,
                       .reported_by = reported_by};
}

ImageOpticalDevice losing_bd_re(std::optional<std::uint8_t> reported_by = std::nullopt) {
  ImageOpticalDevice::Config config;
  config.media = bd_re_media();
  ImageOpticalDevice device(std::uint64_t{64}, config);
  device.add_injection_rule(losing_a_write(reported_by));
  return device;
}

CommandOutcome test_unit_ready(ImageOpticalDevice& device) {
  const std::array<std::byte, 6> cdb{};
  DataBuffer none{};
  return outcome_of(device.execute(cdb, none, kTimeout));
}

// TU-09-206
TEST(ImageOpticalDeviceTest, DoesNotRecordALostWrite) {
  // Given
  ImageOpticalDevice device = losing_bd_re(kOpcodeSynchronizeCache);

  // When
  const CommandOutcome written = write_blocks(device, 0, 1, std::byte{0x5A});

  // Then
  EXPECT_EQ(written.status, kScsiStatusGood);
  static_cast<void>(synchronize(device));
  EXPECT_EQ(read_blocks(device, 0, 1).bytes, std::vector<std::byte>(kLogicalBlockSize));
}

// TU-09-207
TEST(ImageOpticalDeviceTest, ReportsALostWriteOnTheNextCommand) {
  // Given
  ImageOpticalDevice device = losing_bd_re();
  static_cast<void>(write_blocks(device, 0, 1, std::byte{0x5A}));

  // When
  const CommandOutcome next = test_unit_ready(device);

  // Then
  EXPECT_EQ(next.status, kScsiStatusCheckCondition);
  ASSERT_TRUE(next.sense.has_value());
  EXPECT_TRUE(next.sense->is_deferred);
  EXPECT_EQ(next.sense->asc, kAscWriteError);
}

// TU-09-208
TEST(ImageOpticalDeviceTest, WaitsForTheGivenCommandToReportALostWrite) {
  // Given
  ImageOpticalDevice device = losing_bd_re(kOpcodeSynchronizeCache);
  static_cast<void>(write_blocks(device, 0, 1, std::byte{0x5A}));

  // When
  const CommandOutcome next = test_unit_ready(device);

  // Then
  EXPECT_EQ(next.status, kScsiStatusGood);
}

// TU-09-209
TEST(ImageOpticalDeviceTest, ReportsALostWriteOnlyOnce) {
  // Given
  ImageOpticalDevice device = losing_bd_re();
  static_cast<void>(write_blocks(device, 0, 1, std::byte{0x5A}));
  static_cast<void>(test_unit_ready(device));

  // When
  const CommandOutcome second = test_unit_ready(device);

  // Then
  EXPECT_EQ(second.status, kScsiStatusGood);
}

// TU-09-210
TEST(ImageOpticalDeviceTest, DoesNotAdvanceTheNextWritableAddressForALostWrite) {
  // Given
  ImageOpticalDevice::Config config;
  config.media = bd_r_media();
  ImageOpticalDevice device(std::uint64_t{64}, config);
  device.add_injection_rule(losing_a_write());

  // When
  static_cast<void>(write_blocks(device, 0, kEccBlocks, std::byte{0x5A}));

  // Then
  static_cast<void>(track_info(device, 1));
  const TrackInformation info = track_info(device, 1);
  EXPECT_TRUE(info.next_writable_valid);
  EXPECT_EQ(info.next_writable_address, 0U);
}

}  // namespace
}  // namespace rurifs
