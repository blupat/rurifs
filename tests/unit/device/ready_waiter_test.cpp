#include "blurayfs/device/ready_waiter.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/image_optical_device.hpp"
#include "blurayfs/device/optical_device.hpp"
#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

// 待つたびに待った長さだけ進む時計。`jumps` の n 番目は、n 回目の `now()` が返る前に足す。
class FakeClock final : public WaitClock {
 public:
  [[nodiscard]] std::chrono::steady_clock::time_point now() const override {
    if (now_calls_ < jumps.size()) {
      current_ += jumps[now_calls_];
    }
    ++now_calls_;
    return current_;
  }

  void sleep_for(milliseconds duration) override {
    sleeps.push_back(duration);
    current_ += duration;
  }

  std::vector<milliseconds> jumps;
  std::vector<milliseconds> sleeps;

 private:
  mutable std::chrono::steady_clock::time_point current_{};
  mutable std::size_t now_calls_ = 0;
};

SenseData not_ready(std::uint8_t asc, std::uint8_t ascq) {
  return SenseData{.sense_key = kSenseKeyNotReady, .asc = asc, .ascq = ascq};
}

InjectionRule once(std::uint8_t opcode, SenseData sense) {
  return InjectionRule{
      .opcode = opcode, .lba = std::nullopt, .skip_count = 0, .fire_count = 1, .sense = sense};
}

InjectionRule always(std::uint8_t opcode, SenseData sense) {
  return InjectionRule{
      .opcode = opcode, .lba = std::nullopt, .skip_count = 0, .fire_count = 0, .sense = sense};
}

const SenseData kMediumError{
    .sense_key = kSenseKeyMediumError, .asc = kAscUnrecoveredReadError, .ascq = 0};

struct Harness {
  explicit Harness(std::optional<bool> removable_medium_load = std::nullopt)
      : device(std::vector<std::byte>(std::size_t{4} * kLogicalBlockSize),
               config_for(removable_medium_load)),
        lock(device, statistics, logger) {}

  static ImageOpticalDevice::Config config_for(std::optional<bool> removable_medium_load) {
    ImageOpticalDevice::Config config;
    config.media.removable_medium_load = removable_medium_load;
    return config;
  }

  // TEST UNIT READY が、並べた順にこのセンスを返し、その後は GOOD を返す。
  void respond(const std::vector<SenseData>& senses) {
    for (const SenseData& sense : senses) {
      device.add_injection_rule(once(kOpcodeTestUnitReady, sense));
    }
  }

  Result<void> wait(ReadyWaiter::Config config) {
    ReadyWaiter waiter(clock, logger, config);
    DeviceSession session = lock.begin_session("ready");
    return waiter.wait(session);
  }

  [[nodiscard]] std::uint64_t commands() const { return statistics.commands_issued.load(); }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  FakeClock clock;
};

const ReadyWaiter::Config kDefault{};
const ReadyWaiter::Config kLoadMedium{.ready_timeout = seconds{90}, .load_medium = true};

ErrorCode code_of(const Result<void>& result) {
  const Error* error = result.error_if_failed();
  EXPECT_NE(error, nullptr);
  return error == nullptr ? ErrorCode::kDeviceIo : error->code;
}

// TU-65-01
TEST(ReadyWaiterTest, SucceedsAtOnceWhenTheDriveIsReady) {
  Harness harness;

  const Result<void> result = harness.wait(kDefault);

  EXPECT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.commands(), 1U);
  EXPECT_TRUE(harness.clock.sleeps.empty());
}

// TU-65-02
TEST(ReadyWaiterTest, StartsTheDriveWhenAnInitializingCommandIsRequired) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqInitializingCommandRequired)});

  const Result<void> result = harness.wait(kDefault);

  EXPECT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.commands(), 3U);
  EXPECT_TRUE(harness.clock.sleeps.empty());
}

// TU-65-03
TEST(ReadyWaiterTest, StartsTheDriveWhenTheCauseIsNotReportable) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqCauseNotReportable)});

  const Result<void> result = harness.wait(kDefault);

  EXPECT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.commands(), 3U);
}

// TU-65-04
TEST(ReadyWaiterTest, WaitsWithoutStartingWhenTheDriveIsBecomingReady) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqBecomingReady)});

  const Result<void> result = harness.wait(kDefault);

  EXPECT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.commands(), 2U);
  EXPECT_EQ(harness.clock.sleeps, std::vector<milliseconds>{ReadyWaiter::kPollInterval});
}

// TU-65-05
TEST(ReadyWaiterTest, ChecksAgainAfterAnIntervalWhileAnOperationIsInProgress) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqOperationInProgress)});

  const Result<void> result = harness.wait(kDefault);

  EXPECT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.commands(), 2U);
  EXPECT_EQ(harness.clock.sleeps, std::vector<milliseconds>{ReadyWaiter::kPollInterval});
}

// TU-65-06
TEST(ReadyWaiterTest, DecidesAgainFromTheResponseAfterTheDriveFinishesConfiguring) {
  Harness harness;
  harness.respond({not_ready(kAscNotSelfConfigured, 0x00),
                   not_ready(kAscLogicalUnitNotReady, kAscqInitializingCommandRequired)});

  const Result<void> result = harness.wait(kDefault);

  EXPECT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.commands(), 4U);
}

// TU-65-07
TEST(ReadyWaiterTest, FailsWithNoMediumWhenTheMediumIsNotPresent) {
  Harness harness;
  harness.respond({not_ready(kAscMediumNotPresent, 0x00)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kNoMedium);
}

// TU-65-08
TEST(ReadyWaiterTest, FailsWithNoMediumWhenTheTrayIsClosedWithoutAMedium) {
  Harness harness;
  harness.respond({not_ready(kAscMediumNotPresent, 0x01)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kNoMedium);
}

// TU-65-09
TEST(ReadyWaiterTest, FailsWithTrayOpenWithoutLoadMedium) {
  Harness harness(true);
  harness.respond({not_ready(kAscMediumNotPresent, kAscqTrayOpen)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kTrayOpen);
  EXPECT_EQ(harness.commands(), 1U);
}

// TU-65-10
TEST(ReadyWaiterTest, ClosesTheTrayWithLoadMedium) {
  Harness harness(true);
  harness.respond({not_ready(kAscMediumNotPresent, kAscqTrayOpen)});

  const Result<void> result = harness.wait(kLoadMedium);

  EXPECT_EQ(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.commands(), 4U);
}

// TU-65-11
TEST(ReadyWaiterTest, FailsWithTrayOpenWhenTheDriveCannotLoad) {
  Harness harness(false);
  harness.respond({not_ready(kAscMediumNotPresent, kAscqTrayOpen)});

  EXPECT_EQ(code_of(harness.wait(kLoadMedium)), ErrorCode::kTrayOpen);
  EXPECT_EQ(harness.commands(), 2U);
}

// TU-65-12
TEST(ReadyWaiterTest, FailsWithTrayOpenWhenTheDriveHasNoRemovableMediumFeature) {
  Harness harness;
  harness.respond({not_ready(kAscMediumNotPresent, kAscqTrayOpen)});

  EXPECT_EQ(code_of(harness.wait(kLoadMedium)), ErrorCode::kTrayOpen);
}

// TU-65-13
TEST(ReadyWaiterTest, FailsWithDeviceIoWhenTheLoadBitCannotBeRead) {
  Harness harness(true);
  harness.respond({not_ready(kAscMediumNotPresent, kAscqTrayOpen)});
  harness.device.add_injection_rule(
      always(kOpcodeGetConfiguration, not_ready(kAscMediumNotPresent, kAscqTrayOpen)));

  EXPECT_EQ(code_of(harness.wait(kLoadMedium)), ErrorCode::kDeviceIo);
}

// TU-65-14
TEST(ReadyWaiterTest, FailsWithDeviceIoWhenTheTrayCannotBeClosed) {
  Harness harness(true);
  harness.respond({not_ready(kAscMediumNotPresent, kAscqTrayOpen)});
  harness.device.add_injection_rule(
      always(kOpcodeStartStopUnit, not_ready(kAscMediumNotPresent, 0x01)));

  EXPECT_EQ(code_of(harness.wait(kLoadMedium)), ErrorCode::kDeviceIo);
}

// TU-65-15
TEST(ReadyWaiterTest, ClosesTheTrayOnlyOnce) {
  Harness harness(true);
  harness.device.add_injection_rule(
      always(kOpcodeTestUnitReady, not_ready(kAscMediumNotPresent, kAscqTrayOpen)));

  EXPECT_EQ(code_of(harness.wait(kLoadMedium)), ErrorCode::kTrayOpen);
  EXPECT_EQ(harness.commands(), 4U);
}

// TU-65-16
TEST(ReadyWaiterTest, FailsWithDeviceIoWhileAFormatIsInProgress) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, 0x04)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kDeviceIo);
}

// TU-65-17
TEST(ReadyWaiterTest, FailsWithDeviceIoWhileALongWriteIsInProgress) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, 0x08)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kDeviceIo);
}

// TU-65-18
TEST(ReadyWaiterTest, FailsWithDeviceIoAndKeepsTheSenseOtherThanNotReady) {
  Harness harness;
  harness.respond({kMediumError});

  const Result<void> result = harness.wait(kDefault);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  ASSERT_TRUE(error->sense.has_value());
  EXPECT_EQ(error->sense->sense_key, kSenseKeyMediumError);
}

// コマンドを発行できず、センスの無い失敗を返すバックエンド。`ImageOpticalDevice`
// はこの失敗を作れない。
class SenselessDevice final : public OpticalDevice {
 public:
  Result<CommandOutcome> execute(std::span<const std::byte> /*cdb*/, DataBuffer& /*data*/,
                                 milliseconds /*timeout*/) override {
    return Error{.code = ErrorCode::kDeviceNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the device went away"};
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override {
    return DeviceCapabilities{.max_transfer_blocks = 128};
  }
};

// TU-65-19
TEST(ReadyWaiterTest, FailsWithDeviceIoWhenTheFailureHasNoSense) {
  SenselessDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  FakeClock clock;
  ReadyWaiter waiter(clock, logger, kDefault);
  DeviceSession session = lock.begin_session("ready");

  EXPECT_EQ(code_of(waiter.wait(session)), ErrorCode::kDeviceIo);
}

// TU-65-20
TEST(ReadyWaiterTest, FailsWithDeviceIoWhenTheDriveCannotBeStarted) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqInitializingCommandRequired)});
  harness.device.add_injection_rule(
      always(kOpcodeStartStopUnit, not_ready(kAscMediumNotPresent, 0x01)));

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kDeviceIo);
}

// TU-65-21
TEST(ReadyWaiterTest, DoesNotStartAgainWhenTheDriveStillNeedsAStart) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqInitializingCommandRequired),
                   not_ready(kAscLogicalUnitNotReady, kAscqInitializingCommandRequired)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kDeviceIo);
  EXPECT_EQ(harness.commands(), 3U);
}

// TU-65-22
TEST(ReadyWaiterTest, FailsWithNoMediumWhileWaiting) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqBecomingReady),
                   not_ready(kAscMediumNotPresent, 0x01)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kNoMedium);
}

// TU-65-23
TEST(ReadyWaiterTest, FailsWithTrayOpenWhileWaiting) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqBecomingReady),
                   not_ready(kAscMediumNotPresent, kAscqTrayOpen)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kTrayOpen);
}

// TU-65-24
TEST(ReadyWaiterTest, FailsWithDeviceIoForAnUnexpectedResponseWhileWaiting) {
  Harness harness;
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqBecomingReady),
                   not_ready(kAscLogicalUnitNotReady, 0x04)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kDeviceIo);
}

// TU-65-25
TEST(ReadyWaiterTest, TimesOutWithTheLastSenseWhileBecomingReady) {
  Harness harness;
  harness.device.add_injection_rule(
      always(kOpcodeTestUnitReady, not_ready(kAscLogicalUnitNotReady, kAscqBecomingReady)));

  const Result<void> result =
      harness.wait(ReadyWaiter::Config{.ready_timeout = seconds{3}, .load_medium = false});

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kReadyTimeout);
  EXPECT_EQ(harness.clock.sleeps, std::vector<milliseconds>(3, ReadyWaiter::kPollInterval));
  ASSERT_TRUE(error->sense.has_value());
  EXPECT_EQ(error->sense->sense_key, kSenseKeyNotReady);
  EXPECT_EQ(error->sense->asc, kAscLogicalUnitNotReady);
  EXPECT_EQ(error->sense->ascq, kAscqBecomingReady);
  EXPECT_NE(error->detail.find("2/04/01"), std::string::npos);
}

// TU-65-26
TEST(ReadyWaiterTest, TimesOutWhileAnOperationStaysInProgress) {
  Harness harness;
  harness.device.add_injection_rule(
      always(kOpcodeTestUnitReady, not_ready(kAscLogicalUnitNotReady, kAscqOperationInProgress)));

  EXPECT_EQ(
      code_of(harness.wait(ReadyWaiter::Config{.ready_timeout = seconds{3}, .load_medium = false})),
      ErrorCode::kReadyTimeout);
}

// TU-65-27
TEST(ReadyWaiterTest, ReportsNoMediumRatherThanATimeout) {
  Harness harness;
  harness.clock.jumps = {milliseconds{0}, seconds{100}};
  harness.respond({not_ready(kAscMediumNotPresent, 0x01)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kNoMedium);
}

// TU-65-28
TEST(ReadyWaiterTest, TimesOutBeforeStartingTheDrive) {
  Harness harness;
  harness.clock.jumps = {milliseconds{0}, seconds{100}};
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqInitializingCommandRequired)});

  EXPECT_EQ(code_of(harness.wait(kDefault)), ErrorCode::kReadyTimeout);
  EXPECT_EQ(harness.commands(), 1U);
}

// TU-65-29
TEST(ReadyWaiterTest, TimesOutBeforeClosingTheTray) {
  Harness harness(true);
  harness.clock.jumps = {milliseconds{0}, seconds{100}};
  harness.respond({not_ready(kAscMediumNotPresent, kAscqTrayOpen)});

  EXPECT_EQ(code_of(harness.wait(kLoadMedium)), ErrorCode::kReadyTimeout);
  EXPECT_EQ(harness.commands(), 1U);
}

// TU-65-30
TEST(ReadyWaiterTest, SucceedsWhenTheDriveIsReadyAfterALongStart) {
  Harness harness;
  harness.clock.jumps = {milliseconds{0}, milliseconds{0}, seconds{100}};
  harness.respond({not_ready(kAscLogicalUnitNotReady, kAscqInitializingCommandRequired)});

  const Result<void> result =
      harness.wait(ReadyWaiter::Config{.ready_timeout = seconds{1}, .load_medium = false});

  EXPECT_EQ(result.error_if_failed(), nullptr);
}

// TU-65-31
TEST(ReadyWaiterTest, LogsTheTimeoutWithTheLastSense) {
  Harness harness;
  auto sink = std::make_unique<MemorySink>(8);
  const MemorySink* records = sink.get();
  harness.logger.add_sink(std::move(sink));
  harness.device.add_injection_rule(
      always(kOpcodeTestUnitReady, not_ready(kAscLogicalUnitNotReady, kAscqBecomingReady)));

  static_cast<void>(
      harness.wait(ReadyWaiter::Config{.ready_timeout = seconds{1}, .load_medium = false}));

  ASSERT_EQ(records->records().size(), 1U);
  EXPECT_TRUE(records->records()[0].starts_with("ERROR"));
  EXPECT_NE(records->records()[0].find("2/04/01"), std::string::npos);
}

// TU-65-32
TEST(SteadyWaitClockTest, AdvancesAtLeastTheSleptDuration) {
  SteadyWaitClock clock;
  const std::chrono::steady_clock::time_point before = clock.now();

  clock.sleep_for(milliseconds{1});

  EXPECT_GE(clock.now() - before, milliseconds{1});
}

}  // namespace
}  // namespace blurayfs
