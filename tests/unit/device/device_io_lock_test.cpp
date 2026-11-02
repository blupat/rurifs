#include "blurayfs/device/device_io_lock.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/image_optical_device.hpp"
#include "blurayfs/device/media_info.hpp"
#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

constexpr std::size_t kBlock = kLogicalBlockSize;

std::vector<std::byte> make_image(std::size_t block_count) {
  std::vector<std::byte> image(block_count * kBlock);
  for (std::size_t index = 0; index < block_count; ++index) {
    image[index * kBlock] = static_cast<std::byte>(index + 1);
  }
  return image;
}

SenseData make_sense(std::uint8_t sense_key, std::uint8_t asc) {
  return SenseData{.sense_key = sense_key, .asc = asc, .ascq = 0};
}

// `ImageOpticalDevice` は正しい振る舞いしかしないため、その前提が崩れた場合を
// このスタブで作る。
class StubDevice final : public OpticalDevice {
 public:
  enum class Behavior : std::uint8_t {
    kCheckConditionWithoutSense,
    kShortGoodTransfer,
    kNotIssued
  };

  explicit StubDevice(Behavior behavior) : behavior_(behavior) {}

  Result<CommandOutcome> execute(std::span<const std::byte> /*cdb*/, DataBuffer& /*data*/,
                                 std::chrono::milliseconds /*timeout*/) override {
    switch (behavior_) {
      case Behavior::kCheckConditionWithoutSense:
        return CommandOutcome{
            .status = kScsiStatusCheckCondition, .sense = std::nullopt, .transferred = 0};
      case Behavior::kShortGoodTransfer:
        return CommandOutcome{.status = kScsiStatusGood, .sense = std::nullopt, .transferred = 0};
      case Behavior::kNotIssued:
        break;
    }
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "stub cannot issue"};
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override {
    return DeviceCapabilities{.max_transfer_blocks = 128};
  }

 private:
  Behavior behavior_;
};

struct Harness {
  explicit Harness(std::vector<std::byte> image)
      : device(std::move(image)), lock(device, statistics, logger) {}

  Harness(std::vector<std::byte> image, ImageOpticalDevice::Config device_config)
      : device(std::move(image), std::move(device_config)), lock(device, statistics, logger) {}

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
};

// TU-10-01
TEST(DeviceIoLockTest, BeginSessionReturnsUsableSession) {
  Harness harness(make_image(4));

  DeviceSession session = harness.lock.begin_session("test");

  EXPECT_EQ(session.max_transfer_blocks(), 128U);
  EXPECT_EQ(harness.lock.wait_statistics().acquisitions, 1U);
}

// TU-10-02
TEST(DeviceIoLockTest, SecondSessionWaitsAndWaitTimeIsRecorded) {
  Harness harness(make_image(4));

  std::atomic<bool> second_started{false};
  std::thread waiter;

  {
    DeviceSession first = harness.lock.begin_session("first");
    waiter = std::thread([&harness, &second_started]() {
      second_started.store(true);
      DeviceSession second = harness.lock.begin_session("second");
      EXPECT_EQ(second.max_transfer_blocks(), 128U);
    });

    while (!second_started.load()) {
      std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(first.max_transfer_blocks(), 128U);
  }

  waiter.join();

  const LockWaitStats stats = harness.lock.wait_statistics();
  EXPECT_EQ(stats.acquisitions, 2U);
  EXPECT_GT(stats.max_wait_us, 0U);
  EXPECT_GE(stats.total_wait_us, stats.max_wait_us);
}

// TU-10-03
TEST(DeviceIoLockTest, TestUnitReadySucceeds) {
  Harness harness(make_image(4));
  DeviceSession session = harness.lock.begin_session("tur");
  const Result<void> result = session.test_unit_ready();
  EXPECT_TRUE(result.has_value());
}

// TU-10-04
TEST(DeviceIoLockTest, TestUnitReadyReportsNoMedium) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeTestUnitReady,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = make_sense(kSenseKeyNotReady, kAscMediumNotPresent)});
  DeviceSession session = harness.lock.begin_session("tur");

  const Result<void> result = session.test_unit_ready();

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoMedium);
}

// TU-10-05
TEST(DeviceIoLockTest, ReadCapacityReturnsLastLbaAndBlockLength) {
  Harness harness(make_image(10));
  DeviceSession session = harness.lock.begin_session("capacity");

  const Result<Capacity> result = session.read_capacity();

  const Capacity* capacity = result.value_or_null();
  ASSERT_NE(capacity, nullptr);
  EXPECT_EQ(capacity->last_lba, 9U);
  EXPECT_EQ(capacity->block_length, kLogicalBlockSize);
}

// TU-10-06
TEST(DeviceIoLockTest, Read10TransfersOneBlockAndCountsCommand) {
  Harness harness(make_image(4));
  std::vector<std::byte> out(kBlock);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(0, 1, out);

  const std::size_t* transferred = result.value_or_null();
  ASSERT_NE(transferred, nullptr);
  EXPECT_EQ(*transferred, kBlock);
  EXPECT_EQ(out[0], std::byte{1});

  const StatisticsView view = harness.statistics.snapshot();
  EXPECT_EQ(view.commands_issued, 1U);
}

// TU-10-15
TEST(DeviceIoLockTest, Read10CountsBytesReadInStatistics) {
  Harness harness(make_image(4));
  std::vector<std::byte> out(kBlock);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(0, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  const StatisticsView view = harness.statistics.snapshot();
  EXPECT_EQ(view.bytes_read, kBlock);
}

// TU-10-07
TEST(DeviceIoLockTest, Read10RejectsRequestAboveMaxTransferBlocks) {
  Harness harness(make_image(4), ImageOpticalDevice::Config{.max_transfer_blocks = 1, .media = {}});
  std::vector<std::byte> out(2 * kBlock);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(0, 2, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, 0U);
}

// TU-10-08
TEST(DeviceIoLockTest, Read10AcceptsExactlyMaxTransferBlocks) {
  Harness harness(make_image(128),
                  ImageOpticalDevice::Config{.max_transfer_blocks = 128, .media = {}});
  std::vector<std::byte> out(128 * kBlock);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(0, 128, out);

  const std::size_t* transferred = result.value_or_null();
  ASSERT_NE(transferred, nullptr);
  EXPECT_EQ(*transferred, 128 * kBlock);
  EXPECT_EQ(out[127 * kBlock], std::byte{128});
}

// TU-10-09
TEST(DeviceIoLockTest, Read10RejectsUndersizedDestination) {
  Harness harness(make_image(4));
  std::vector<std::byte> out(kBlock - 1);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, 0U);
}

// TU-10-10
TEST(DeviceIoLockTest, UnitAttentionIsRetriedAutomatically) {
  Harness harness(make_image(4));
  harness.device.inject_read_error(0, make_sense(kSenseKeyUnitAttention, 0x28));
  std::vector<std::byte> out(kBlock);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(0, 1, out);

  const std::size_t* transferred = result.value_or_null();
  ASSERT_NE(transferred, nullptr);
  EXPECT_EQ(*transferred, kBlock);

  const StatisticsView view = harness.statistics.snapshot();
  EXPECT_EQ(view.commands_issued, 2U);
  EXPECT_EQ(view.unit_attention_retries, 1U);
}

// TU-10-11
TEST(DeviceIoLockTest, EndlessUnitAttentionExhaustsTheBudget) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = make_sense(kSenseKeyUnitAttention, 0x28)});
  std::vector<std::byte> out(kBlock);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnitAttentionExhausted);
  ASSERT_TRUE(error->sense.has_value());
  EXPECT_EQ(error->sense->sense_key, kSenseKeyUnitAttention);
}

// TU-10-12
TEST(DeviceIoLockTest, BudgetIsResetAfterASuccessfulCommand) {
  Harness harness(make_image(4));
  DeviceSession session = harness.lock.begin_session("read");
  std::vector<std::byte> out(kBlock);

  // 既定の再実行上限は 4。上限ぎりぎりまで使ってから成功させる。
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 4,
                    .sense = make_sense(kSenseKeyUnitAttention, 0x28)});
  ASSERT_TRUE(session.read10(0, 1, out).has_value());

  // 予算が戻っていなければ、次の 1 回で使い果たして失敗する。
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 4,
                    .sense = make_sense(kSenseKeyUnitAttention, 0x28)});
  EXPECT_TRUE(session.read10(0, 1, out).has_value());
}

// TU-10-13
TEST(DeviceIoLockTest, MediumErrorIsReportedAsDeviceIoWithSense) {
  Harness harness(make_image(4));
  harness.device.inject_read_error(1, make_sense(kSenseKeyMediumError, 0x11));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(1, 1, out);
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  ASSERT_TRUE(error->sense.has_value());
  EXPECT_EQ(error->sense->sense_key, kSenseKeyMediumError);
  ASSERT_TRUE(error->lba.has_value());
  EXPECT_EQ(*error->lba, 1U);
}

// TU-10-17
TEST(DeviceIoLockTest, CheckConditionWithoutSenseBecomesDeviceIo) {
  StubDevice device(StubDevice::Behavior::kCheckConditionWithoutSense);
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  std::vector<std::byte> out(kBlock);
  DeviceSession session = lock.begin_session("stub");
  const Result<std::size_t> result = session.read10(0, 1, out);
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_FALSE(error->sense.has_value());
}

// TU-10-18
TEST(DeviceIoLockTest, ShortReadCapacityTransferIsRejected) {
  StubDevice device(StubDevice::Behavior::kShortGoodTransfer);
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("stub");
  const Result<Capacity> result = session.read_capacity();
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-10-21
TEST(DeviceIoLockTest, BackendErrorIsPropagated) {
  StubDevice device(StubDevice::Behavior::kNotIssued);
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);

  DeviceSession session = lock.begin_session("stub");
  const Result<void> result = session.test_unit_ready();

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->detail, "stub cannot issue");
}

// TU-10-19
TEST(DeviceIoLockTest, SessionAcquisitionIsLoggedAtTraceLevel) {
  Harness harness(make_image(4));
  auto sink = std::make_unique<MemorySink>(8);
  MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  harness.logger.set_level(LogLevel::kTrace);
  DeviceSession session = harness.lock.begin_session("scan");
  EXPECT_EQ(session.max_transfer_blocks(), 128U);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_NE(records.records()[0].find("scan"), std::string::npos);
}

// TU-10-20
TEST(DeviceIoLockTest, SessionAcquisitionIsNotLoggedAtDefaultLevel) {
  Harness harness(make_image(4));
  auto sink = std::make_unique<MemorySink>(8);
  MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));

  DeviceSession session = harness.lock.begin_session("scan");
  EXPECT_EQ(session.max_transfer_blocks(), 128U);

  EXPECT_TRUE(records.records().empty());
}

// TU-10-22
TEST(DeviceIoLockTest, GetConfigurationReportsCurrentProfile) {
  ImageOpticalDevice::Config config;
  config.media.current_profile = 0x0040;
  Harness harness(make_image(4), config);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = session.get_configuration();

  const Configuration* configuration = result.value_or_null();
  ASSERT_NE(configuration, nullptr);
  EXPECT_EQ(configuration->current_profile, 0x0040U);
  EXPECT_EQ(harness.statistics.commands_issued.load(), 1U);
}

// TU-10-23
TEST(DeviceIoLockTest, ReadDiscInformationReportsStatusAndLastTrack) {
  ImageOpticalDevice::Config config;
  config.media.disc_status = 1;
  config.media.last_track = 3;
  Harness harness(make_image(4), config);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = session.read_disc_information();

  const DiscInformation* disc = result.value_or_null();
  ASSERT_NE(disc, nullptr);
  EXPECT_EQ(disc->status, DiscStatus::kIncomplete);
  EXPECT_EQ(disc->last_track, 3U);
}

// TU-10-24
TEST(DeviceIoLockTest, ReadTrackInformationReportsTrackLayout) {
  ImageOpticalDevice::Config config;
  config.media.track_start = 16;
  config.media.track_size = 1024;
  config.media.next_writable_address = 512;
  config.media.last_recorded_address = 511;
  config.media.next_writable_valid = true;
  config.media.last_recorded_valid = true;
  Harness harness(make_image(4), config);

  DeviceSession session = harness.lock.begin_session("recorded-range");
  const auto result = session.read_track_information(1);

  const TrackInformation* track = result.value_or_null();
  ASSERT_NE(track, nullptr);
  EXPECT_EQ(track->track_start, 16U);
  EXPECT_EQ(track->track_size, 1024U);
  EXPECT_EQ(track->next_writable_address, 512U);
  EXPECT_EQ(track->last_recorded_address, 511U);
  EXPECT_TRUE(track->next_writable_valid);
  EXPECT_TRUE(track->last_recorded_valid);
}

// TU-10-25
TEST(DeviceIoLockTest, ShortGetConfigurationTransferIsRejected) {
  StubDevice device(StubDevice::Behavior::kShortGoodTransfer);
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);

  DeviceSession session = lock.begin_session("identify");
  const auto result = session.get_configuration();

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-10-26
TEST(DeviceIoLockTest, FailedReadDiscInformationIsReportedAsDeviceIo) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeReadDiscInformation,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 1,
                    .sense = make_sense(kSenseKeyMediumError, kAscNoAdditionalSenseInformation)});

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = session.read_disc_information();

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-10-27
TEST(DeviceIoLockTest, FailedReadTrackInformationIsReportedAsDeviceIo) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeReadTrackInformation,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 1,
                    .sense = make_sense(kSenseKeyMediumError, kAscNoAdditionalSenseInformation)});

  DeviceSession session = harness.lock.begin_session("recorded-range");
  const auto result = session.read_track_information(1);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-10-28
TEST(DeviceIoLockTest, UnitAttentionRetriesAreCountedSeparatelyFromReadRetries) {
  Harness harness(make_image(4));
  harness.device.inject_read_error(0, make_sense(kSenseKeyUnitAttention, 0x28));
  std::vector<std::byte> out(kBlock);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<std::size_t> result = session.read10(0, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  const StatisticsView view = harness.statistics.snapshot();
  EXPECT_EQ(view.unit_attention_retries, 1U);
  EXPECT_EQ(view.retries, 0U);
}

// TU-10-31
TEST(DeviceIoLockTest, GetFeatureCurrentReportsThePseudoOverwriteFeature) {
  ImageOpticalDevice::Config config;
  config.media.current_profile = kProfileBdRSequential;
  config.media.pow_feature = true;
  Harness harness(make_image(4), config);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = session.get_feature_current(kFeatureBdRPseudoOverwrite);

  const bool* current = result.value_or_null();
  ASSERT_NE(current, nullptr);
  EXPECT_TRUE(*current);
  EXPECT_EQ(harness.statistics.commands_issued.load(), 1U);
}

// TU-10-32
TEST(DeviceIoLockTest, FailedGetFeatureCurrentIsReportedAsDeviceIo) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeGetConfiguration,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 1,
                    .sense = make_sense(kSenseKeyMediumError, kAscNoAdditionalSenseInformation)});

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = session.get_feature_current(kFeatureBdRPseudoOverwrite);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// 発行された CDB と、渡されたタイムアウトを覚える。`ImageOpticalDevice` はどちらも外へ見せない。
class RecordingDevice final : public OpticalDevice {
 public:
  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& /*data*/,
                                 std::chrono::milliseconds timeout) override {
    last_cdb.assign(cdb.begin(), cdb.end());
    timeouts.push_back(timeout);
    return CommandOutcome{.status = kScsiStatusGood, .sense = std::nullopt, .transferred = 0};
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override {
    return DeviceCapabilities{.max_transfer_blocks = 128};
  }

  std::vector<std::byte> last_cdb;
  std::vector<std::chrono::milliseconds> timeouts;
};

InjectionRule fail_every(std::uint8_t opcode) {
  return InjectionRule{.opcode = opcode,
                       .lba = std::nullopt,
                       .skip_count = 0,
                       .fire_count = 0,
                       .sense = make_sense(kSenseKeyMediumError, kAscUnrecoveredReadError)};
}

// TU-10-33
TEST(DeviceIoLockTest, StartUnitIssuesStartStopUnitWithStartAndWithoutImmed) {
  RecordingDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("ready");

  const Result<void> started = session.start_unit(false);

  ASSERT_EQ(started.error_if_failed(), nullptr);
  ASSERT_EQ(device.last_cdb.size(), kStartStopUnitCdbSize);
  EXPECT_EQ(device.last_cdb[0], std::byte{kOpcodeStartStopUnit});
  EXPECT_EQ(device.last_cdb[1], std::byte{0x00});
  EXPECT_EQ(device.last_cdb[4], std::byte{0x01});
}

// TU-10-34
TEST(DeviceIoLockTest, StartUnitAlsoLoadsTheMediumWhenAsked) {
  RecordingDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("ready");

  const Result<void> started = session.start_unit(true);

  ASSERT_EQ(started.error_if_failed(), nullptr);
  ASSERT_EQ(device.last_cdb.size(), kStartStopUnitCdbSize);
  EXPECT_EQ(device.last_cdb[4], std::byte{0x03});
}

// TU-10-35
TEST(DeviceIoLockTest, StartUnitAloneUsesTheLongerTimeout) {
  RecordingDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger,
                    DeviceIoLock::Config{.unit_attention_retry_limit = 4,
                                         .timeout = std::chrono::seconds{30},
                                         .start_stop_unit_timeout = std::chrono::seconds{120}});
  DeviceSession session = lock.begin_session("ready");

  const Result<void> started = session.start_unit(false);
  const Result<void> ready = session.test_unit_ready();

  ASSERT_EQ(started.error_if_failed(), nullptr);
  ASSERT_EQ(ready.error_if_failed(), nullptr);
  ASSERT_EQ(device.timeouts.size(), 2U);
  EXPECT_EQ(device.timeouts[0], std::chrono::seconds{120});
  EXPECT_EQ(device.timeouts[1], std::chrono::seconds{30});
}

// TU-10-36
TEST(DeviceIoLockTest, StartUnitReportsAFailedCommand) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(fail_every(kOpcodeStartStopUnit));
  DeviceSession session = harness.lock.begin_session("ready");

  const Result<void> result = session.start_unit(false);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-10-37
TEST(DeviceIoLockTest, CanLoadMediumReportsTheLoadBit) {
  ImageOpticalDevice::Config config;
  config.media.removable_medium_load = true;
  Harness harness(make_image(4), config);
  DeviceSession session = harness.lock.begin_session("ready");

  const Result<bool> result = session.can_load_medium();

  const bool* loadable = result.value_or_null();
  ASSERT_NE(loadable, nullptr);
  EXPECT_TRUE(*loadable);
  EXPECT_EQ(harness.statistics.commands_issued.load(), 1U);
}

// TU-10-38
TEST(DeviceIoLockTest, CanLoadMediumReportsAFailedCommand) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(fail_every(kOpcodeGetConfiguration));
  DeviceSession session = harness.lock.begin_session("ready");

  const Result<bool> result = session.can_load_medium();

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-10-39
TEST(DeviceIoLockTest, TestUnitReadyReportsTrayOpen) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeTestUnitReady,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{kSenseKeyNotReady, kAscMediumNotPresent, kAscqTrayOpen}});
  DeviceSession session = harness.lock.begin_session("tur");

  const Result<void> result = session.test_unit_ready();

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTrayOpen);
}

class RecordingImageDevice final : public OpticalDevice {
 public:
  explicit RecordingImageDevice(std::vector<std::byte> image) : inner_(std::move(image)) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    cdbs.emplace_back(cdb.begin(), cdb.end());
    return inner_.execute(cdb, data, timeout);
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override { return inner_.capabilities(); }

  void inject_once(std::uint8_t opcode, SenseData sense) {
    inner_.add_injection_rule(InjectionRule{
        .opcode = opcode, .lba = std::nullopt, .skip_count = 0, .fire_count = 1, .sense = sense});
  }

  void inject_every(std::uint8_t opcode, SenseData sense) {
    inner_.add_injection_rule(InjectionRule{
        .opcode = opcode, .lba = std::nullopt, .skip_count = 0, .fire_count = 0, .sense = sense});
  }

  std::vector<std::vector<std::byte>> cdbs;

 private:
  ImageOpticalDevice inner_;
};

std::size_t count_opcode(const std::vector<std::vector<std::byte>>& cdbs, std::uint8_t opcode) {
  std::size_t count = 0;
  for (const std::vector<std::byte>& cdb : cdbs) {
    if (cdb.front() == std::byte{opcode}) {
      ++count;
    }
  }
  return count;
}

struct RecordingHarness {
  RecordingHarness() : device(make_image(4)), lock(device, statistics, logger) {}

  void prevent() {
    DeviceSession session = lock.begin_session("prevent");
    static_cast<void>(session.prevent_medium_removal());
    device.cdbs.clear();
  }

  void prevent_and_watch() {
    prevent();
    lock.medium().start_watching();
  }

  RecordingImageDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
};

// TU-10-40
TEST(DeviceIoLockTest, PreventMediumRemovalIssuesThePreventCommand) {
  RecordingDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("prevent");

  const Result<void> prevented = session.prevent_medium_removal();

  ASSERT_EQ(prevented.error_if_failed(), nullptr);
  ASSERT_EQ(device.last_cdb.size(), kPreventAllowCdbSize);
  EXPECT_EQ(device.last_cdb[0], std::byte{kOpcodePreventAllowMediumRemoval});
  EXPECT_EQ(device.last_cdb[4], std::byte{0x01});
  EXPECT_TRUE(lock.medium().is_removal_prevented());
}

// TU-10-41
TEST(DeviceIoLockTest, AllowMediumRemovalIssuesTheAllowCommand) {
  RecordingDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("release");
  static_cast<void>(session.prevent_medium_removal());

  const Result<void> allowed = session.allow_medium_removal();

  ASSERT_EQ(allowed.error_if_failed(), nullptr);
  ASSERT_EQ(device.last_cdb.size(), kPreventAllowCdbSize);
  EXPECT_EQ(device.last_cdb[0], std::byte{kOpcodePreventAllowMediumRemoval});
  EXPECT_EQ(device.last_cdb[4], std::byte{0x00});
  EXPECT_FALSE(lock.medium().is_removal_prevented());
}

// TU-10-42
TEST(DeviceIoLockTest, FailedPreventMediumRemovalLeavesRemovalAllowed) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(fail_every(kOpcodePreventAllowMediumRemoval));
  DeviceSession session = harness.lock.begin_session("prevent");

  const Result<void> prevented = session.prevent_medium_removal();

  const Error* error = prevented.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_FALSE(harness.lock.medium().is_removal_prevented());
}

// TU-10-43
TEST(DeviceIoLockTest, MediumChangeWhileWatchedFailsWithoutRetrying) {
  RecordingHarness harness;
  harness.prevent_and_watch();
  harness.device.inject_once(kOpcodeRead10,
                             make_sense(kSenseKeyUnitAttention, kAscNotReadyToReadyChange));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kMediaChanged);
  EXPECT_EQ(harness.device.cdbs.size(), 1U);
  EXPECT_TRUE(harness.lock.medium().has_changed());
}

// TU-10-44
TEST(DeviceIoLockTest, MediumChangeBeforePreventionIsRetried) {
  RecordingHarness harness;
  harness.device.inject_once(kOpcodeRead10,
                             make_sense(kSenseKeyUnitAttention, kAscNotReadyToReadyChange));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(harness.device.cdbs.size(), 2U);
  EXPECT_FALSE(harness.lock.medium().has_changed());
}

// TU-10-45
TEST(DeviceIoLockTest, CommandsAreNotSentAfterAMediumChange) {
  RecordingHarness harness;
  harness.lock.medium().report_change();
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kMediaChanged);
  EXPECT_TRUE(harness.device.cdbs.empty());
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, 0U);
}

// TU-10-46
TEST(DeviceIoLockTest, AllowMediumRemovalIsSentAfterAMediumChange) {
  RecordingHarness harness;
  harness.lock.medium().report_change();
  DeviceSession session = harness.lock.begin_session("release");

  const Result<void> allowed = session.allow_medium_removal();

  ASSERT_EQ(allowed.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.cdbs.size(), 1U);
}

// TU-10-47
TEST(DeviceIoLockTest, MediumRemovalWhileWatchedIsAMediumChange) {
  RecordingHarness harness;
  harness.prevent_and_watch();
  harness.device.inject_once(kOpcodeRead10,
                             SenseData{kSenseKeyNotReady, kAscMediumNotPresent, 0x01});
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kMediaChanged);
  EXPECT_TRUE(harness.lock.medium().has_changed());
}

// TU-10-48
TEST(DeviceIoLockTest, MediumRemovalBeforeWatchingIsNoMedium) {
  RecordingHarness harness;
  harness.prevent();
  harness.device.inject_once(kOpcodeRead10,
                             SenseData{kSenseKeyNotReady, kAscMediumNotPresent, 0x01});
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoMedium);
  EXPECT_FALSE(harness.lock.medium().has_changed());
}

// TU-10-49
TEST(DeviceIoLockTest, ResetWhilePreventedSendsPreventBeforeRetrying) {
  RecordingHarness harness;
  harness.prevent();
  harness.device.inject_once(kOpcodeRead10, make_sense(kSenseKeyUnitAttention, kAscPowerOnOrReset));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_EQ(harness.device.cdbs.size(), 3U);
  EXPECT_EQ(harness.device.cdbs[1][0], std::byte{kOpcodePreventAllowMediumRemoval});
  EXPECT_EQ(harness.device.cdbs[1][4], std::byte{0x01});
  EXPECT_EQ(harness.device.cdbs[2][0], std::byte{kOpcodeRead10});
}

// TU-10-50
TEST(DeviceIoLockTest, ResetBeforePreventionDoesNotSendPrevent) {
  RecordingHarness harness;
  harness.device.inject_once(kOpcodeRead10, make_sense(kSenseKeyUnitAttention, kAscPowerOnOrReset));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_EQ(harness.device.cdbs.size(), 2U);
  EXPECT_EQ(harness.device.cdbs[1][0], std::byte{kOpcodeRead10});
}

// TU-10-51
TEST(DeviceIoLockTest, MediumReturnsTheWatchTheSessionsWrite) {
  RecordingHarness harness;

  harness.prevent();

  EXPECT_EQ(&harness.lock.medium(), &harness.lock.medium());
  EXPECT_TRUE(harness.lock.medium().is_removal_prevented());
}

// TU-10-52
TEST(DeviceIoLockTest, OtherUnitAttentionWhilePreventedIsRetriedWithoutPrevent) {
  RecordingHarness harness;
  harness.prevent_and_watch();
  harness.device.inject_once(kOpcodeRead10, make_sense(kSenseKeyUnitAttention, 0x2A));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_EQ(harness.device.cdbs.size(), 2U);
  EXPECT_EQ(harness.device.cdbs[1][0], std::byte{kOpcodeRead10});
  EXPECT_FALSE(harness.lock.medium().has_changed());
}

// TU-10-53
TEST(DeviceIoLockTest, MediumErrorWhileWatchedIsNotAMediumChange) {
  RecordingHarness harness;
  harness.prevent_and_watch();
  harness.device.inject_once(kOpcodeRead10,
                             make_sense(kSenseKeyMediumError, kAscUnrecoveredReadError));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_FALSE(harness.lock.medium().has_changed());
}

// TU-10-54
TEST(DeviceIoLockTest, MediumChangeAfterAResetIsDetectedByTheResentPrevent) {
  RecordingHarness harness;
  harness.prevent_and_watch();
  harness.device.inject_once(kOpcodeRead10, make_sense(kSenseKeyUnitAttention, kAscPowerOnOrReset));
  harness.device.inject_once(kOpcodePreventAllowMediumRemoval,
                             make_sense(kSenseKeyUnitAttention, kAscNotReadyToReadyChange));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kMediaChanged);
  EXPECT_TRUE(harness.lock.medium().has_changed());
  EXPECT_EQ(harness.device.cdbs.size(), 2U);
}

// TU-10-55
TEST(DeviceIoLockTest, FailedAllowMediumRemovalIsReported) {
  Harness harness(make_image(4));
  harness.lock.medium().set_removal_prevented(true);
  harness.device.add_injection_rule(fail_every(kOpcodePreventAllowMediumRemoval));
  DeviceSession session = harness.lock.begin_session("release");

  const Result<void> allowed = session.allow_medium_removal();

  const Error* error = allowed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_FALSE(harness.lock.medium().is_removal_prevented());
}

// TU-10-56
TEST(DeviceIoLockTest, RepeatedResetWhilePreventedExhaustsTheBudget) {
  RecordingHarness harness;
  harness.prevent();
  harness.device.inject_every(kOpcodeRead10,
                              make_sense(kSenseKeyUnitAttention, kAscPowerOnOrReset));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnitAttentionExhausted);
  EXPECT_EQ(count_opcode(harness.device.cdbs, kOpcodeRead10), 5U);
  EXPECT_EQ(count_opcode(harness.device.cdbs, kOpcodePreventAllowMediumRemoval), 4U);
}

// TU-10-57
TEST(DeviceIoLockTest, MediumChangeAfterPreventionFailsBeforeWatching) {
  RecordingHarness harness;
  harness.prevent();
  harness.device.inject_once(kOpcodeRead10,
                             make_sense(kSenseKeyUnitAttention, kAscNotReadyToReadyChange));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kMediaChanged);
  EXPECT_EQ(harness.device.cdbs.size(), 1U);
  EXPECT_TRUE(harness.lock.medium().has_changed());
}

// TU-10-58
TEST(DeviceIoLockTest, ResetOnTheResentPreventDoesNotResendAgain) {
  RecordingHarness harness;
  harness.prevent();
  harness.device.inject_once(kOpcodeRead10, make_sense(kSenseKeyUnitAttention, kAscPowerOnOrReset));
  harness.device.inject_once(kOpcodePreventAllowMediumRemoval,
                             make_sense(kSenseKeyUnitAttention, kAscPowerOnOrReset));
  std::vector<std::byte> out(kBlock);
  DeviceSession session = harness.lock.begin_session("read");

  const Result<std::size_t> result = session.read10(0, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(count_opcode(harness.device.cdbs, kOpcodePreventAllowMediumRemoval), 2U);
}

// TU-10-59
TEST(DeviceIoLockTest, EjectMediumIssuesStartStopUnitWithLoadEjectAndWithoutStart) {
  RecordingDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("release");

  const Result<void> ejected = session.eject_medium();

  ASSERT_EQ(ejected.error_if_failed(), nullptr);
  ASSERT_EQ(device.last_cdb.size(), kStartStopUnitCdbSize);
  EXPECT_EQ(device.last_cdb[0], std::byte{kOpcodeStartStopUnit});
  EXPECT_EQ(device.last_cdb[1], std::byte{0x00});
  EXPECT_EQ(device.last_cdb[4], std::byte{0x02});
}

// TU-10-60
TEST(DeviceIoLockTest, EjectMediumUsesTheCommandTimeout) {
  RecordingDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger,
                    DeviceIoLock::Config{.unit_attention_retry_limit = 4,
                                         .timeout = std::chrono::seconds{30},
                                         .start_stop_unit_timeout = std::chrono::seconds{120}});
  DeviceSession session = lock.begin_session("release");

  const Result<void> ejected = session.eject_medium();

  ASSERT_EQ(ejected.error_if_failed(), nullptr);
  ASSERT_EQ(device.timeouts.size(), 1U);
  EXPECT_EQ(device.timeouts[0], std::chrono::seconds{30});
}

// TU-10-61
TEST(DeviceIoLockTest, EjectMediumReachesTheVirtualDisc) {
  RecordingHarness harness;
  DeviceSession session = harness.lock.begin_session("release");

  const Result<void> ejected = session.eject_medium();

  ASSERT_EQ(ejected.error_if_failed(), nullptr);
  ASSERT_EQ(harness.device.cdbs.size(), 1U);
  EXPECT_EQ(harness.device.cdbs[0][0], std::byte{kOpcodeStartStopUnit});
  EXPECT_EQ(harness.device.cdbs[0][4], std::byte{0x02});
}

// TU-10-62
TEST(DeviceIoLockTest, EjectMediumReportsAFailedCommand) {
  Harness harness(make_image(4));
  harness.device.add_injection_rule(fail_every(kOpcodeStartStopUnit));
  DeviceSession session = harness.lock.begin_session("release");

  const Result<void> result = session.eject_medium();

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

}  // namespace
}  // namespace blurayfs
