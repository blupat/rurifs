#include "rurifs/block/retrying_block_reader.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kTotalBlocks = 1024;

// `Sleeper` は関数ポインタであり、状態を捕捉できない。待ち時間はここへ記録する。
// gtest はテストを 1 スレッドで順に実行するため、共有しても混ざらない。
std::vector<std::chrono::milliseconds>& sleep_log() {
  static std::vector<std::chrono::milliseconds> log;
  return log;
}

void record_sleep(std::chrono::milliseconds duration) { sleep_log().push_back(duration); }

std::vector<std::byte> make_image() {
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  for (std::uint64_t block = 0; block < kTotalBlocks; ++block) {
    image[block * kLogicalBlockSize] = static_cast<std::byte>(block & 0xFFU);
  }
  return image;
}

SenseData medium_error() {
  return SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0x00};
}

struct Harness {
  Harness() : Harness(ImageOpticalDevice::Config{}) {}

  explicit Harness(ImageOpticalDevice::Config config)
      : device(make_image(), std::move(config)), lock(device, statistics, logger) {
    sleep_log().clear();
  }

  RetryingBlockReader make_reader(RetryingBlockReader::Config config) {
    return {statistics, logger, config, record_sleep};
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
};

void inject_always(ImageOpticalDevice& device, SenseData sense) {
  device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                          .lba = std::nullopt,
                                          .skip_count = 0,
                                          .fire_count = 0,
                                          .sense = sense});
}

// TU-28-01
TEST(RetryingBlockReaderTest, SucceedsOnTheFirstAttempt) {
  Harness harness;
  RetryingBlockReader reader = harness.make_reader(RetryingBlockReader::Config{});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  const BlockReadOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_FALSE(outcome->is_unrecorded());
  EXPECT_EQ(outcome->transferred(), kLogicalBlockSize);
  EXPECT_EQ(out[0], std::byte{5});
  EXPECT_EQ(harness.statistics.snapshot().retries, 0U);
}

// TU-28-02
TEST(RetryingBlockReaderTest, RecoversAfterASingleMediumError) {
  Harness harness;
  harness.device.inject_read_error(5, medium_error());
  RetryingBlockReader reader = harness.make_reader(RetryingBlockReader::Config{});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  const BlockReadOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_EQ(outcome->transferred(), kLogicalBlockSize);
  EXPECT_EQ(harness.statistics.snapshot().retries, 1U);
}

// TU-28-03
TEST(RetryingBlockReaderTest, GivesUpAfterTheRetryLimit) {
  Harness harness;
  inject_always(harness.device, medium_error());
  RetryingBlockReader reader = harness.make_reader(
      RetryingBlockReader::Config{.retry_limit = 3,
                                  .initial_backoff = std::chrono::milliseconds{1},
                                  .max_backoff = std::chrono::milliseconds{100}});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(harness.statistics.snapshot().retries, 3U);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, 4U);
}

// TU-28-04
TEST(RetryingBlockReaderTest, BackoffDoublesBetweenAttempts) {
  Harness harness;
  inject_always(harness.device, medium_error());
  RetryingBlockReader reader = harness.make_reader(
      RetryingBlockReader::Config{.retry_limit = 3,
                                  .initial_backoff = std::chrono::milliseconds{10},
                                  .max_backoff = std::chrono::milliseconds{2000}});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  const std::vector<std::chrono::milliseconds> expected{
      std::chrono::milliseconds{10}, std::chrono::milliseconds{20}, std::chrono::milliseconds{40}};
  EXPECT_EQ(sleep_log(), expected);
}

// TU-28-20
TEST(RetryingBlockReaderTest, WaitsAccordingToTheDefaultConfig) {
  Harness harness;
  inject_always(harness.device, medium_error());
  RetryingBlockReader reader = harness.make_reader(RetryingBlockReader::Config{});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  const std::vector<std::chrono::milliseconds> expected{std::chrono::milliseconds{100},
                                                        std::chrono::milliseconds{200},
                                                        std::chrono::milliseconds{400}};
  EXPECT_EQ(sleep_log(), expected);
}

// TU-28-05
TEST(RetryingBlockReaderTest, BackoffStopsAtTheConfiguredMaximum) {
  Harness harness;
  inject_always(harness.device, medium_error());
  RetryingBlockReader reader = harness.make_reader(
      RetryingBlockReader::Config{.retry_limit = 3,
                                  .initial_backoff = std::chrono::milliseconds{60},
                                  .max_backoff = std::chrono::milliseconds{100}});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  const std::vector<std::chrono::milliseconds> expected{std::chrono::milliseconds{60},
                                                        std::chrono::milliseconds{100},
                                                        std::chrono::milliseconds{100}};
  EXPECT_EQ(sleep_log(), expected);
}

// TU-28-06
TEST(RetryingBlockReaderTest, DoesNotWaitAfterTheLastFailure) {
  Harness harness;
  inject_always(harness.device, medium_error());
  RetryingBlockReader reader = harness.make_reader(
      RetryingBlockReader::Config{.retry_limit = 2,
                                  .initial_backoff = std::chrono::milliseconds{1},
                                  .max_backoff = std::chrono::milliseconds{100}});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(sleep_log().size(), 2U);
}

// TU-28-07
TEST(RetryingBlockReaderTest, BlankCheckIsReportedAsUnrecordedWithoutRetrying) {
  ImageOpticalDevice::Config config;
  config.media.unrecorded_start = 5;
  config.media.unrecorded_read = MediaProfile::UnrecordedRead::kBlankCheck;
  Harness harness(config);
  RetryingBlockReader reader = harness.make_reader(RetryingBlockReader::Config{});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  const BlockReadOutcome* outcome = result.value_or_null();
  ASSERT_NE(outcome, nullptr);
  EXPECT_TRUE(outcome->is_unrecorded());
  EXPECT_EQ(outcome->transferred(), 0U);
  EXPECT_EQ(harness.statistics.snapshot().retries, 0U);
  EXPECT_TRUE(sleep_log().empty());
}

// TU-28-19
TEST(RetryingBlockReaderTest, RetriesTheCopyProtectionSenseLikeAnyOtherSense) {
  Harness harness;
  inject_always(harness.device,
                SenseData{.sense_key = kSenseKeyIllegalRequest, .asc = 0x6F, .ascq = 0x03});
  RetryingBlockReader reader = harness.make_reader(
      RetryingBlockReader::Config{.retry_limit = 3,
                                  .initial_backoff = std::chrono::milliseconds{1},
                                  .max_backoff = std::chrono::milliseconds{100}});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(harness.statistics.snapshot().retries, 3U);
}

// TU-28-10
TEST(RetryingBlockReaderTest, LogsTheAddressAndSenseOnEveryFailure) {
  Harness harness;
  auto sink = std::make_unique<MemorySink>(8);
  const MemorySink* records = sink.get();
  harness.logger.set_level(LogLevel::kError);
  harness.logger.add_sink(std::move(sink));
  harness.device.inject_read_error(5, medium_error());
  RetryingBlockReader reader = harness.make_reader(
      RetryingBlockReader::Config{.retry_limit = 1,
                                  .initial_backoff = std::chrono::milliseconds{1},
                                  .max_backoff = std::chrono::milliseconds{1}});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_EQ(records->records().size(), 1U);
  const std::string& line = records->records()[0];
  EXPECT_NE(line.find("lba 5"), std::string::npos);
  EXPECT_NE(line.find("sk=0x03"), std::string::npos);
  EXPECT_NE(line.find("asc=0x11"), std::string::npos);
  EXPECT_NE(line.find("ascq=0x00"), std::string::npos);
}

// TU-28-11
TEST(RetryingBlockReaderTest, ZeroRetryLimitIssuesTheCommandOnce) {
  Harness harness;
  inject_always(harness.device, medium_error());
  RetryingBlockReader reader = harness.make_reader(
      RetryingBlockReader::Config{.retry_limit = 0,
                                  .initial_backoff = std::chrono::milliseconds{1},
                                  .max_backoff = std::chrono::milliseconds{1}});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.statistics.snapshot().retries, 0U);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, 1U);
  EXPECT_TRUE(sleep_log().empty());
}

// UNIT ATTENTION の再実行は DeviceSession が処理する。ここまで届かない
// ため、F-13 のリトライは消費されない。
// TU-28-12
TEST(RetryingBlockReaderTest, UnitAttentionIsHandledBelowTheReader) {
  Harness harness;
  harness.device.inject_read_error(
      5, SenseData{.sense_key = kSenseKeyUnitAttention, .asc = 0x28, .ascq = 0});
  RetryingBlockReader reader = harness.make_reader(RetryingBlockReader::Config{});
  std::vector<std::byte> out(kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 1, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  const StatisticsView view = harness.statistics.snapshot();
  EXPECT_EQ(view.retries, 0U);
  EXPECT_EQ(view.unit_attention_retries, 1U);
  EXPECT_TRUE(sleep_log().empty());
}

// 転送上限を超える要求は、デバイスへ出す前に `DeviceSession` が弾く。
// センスを伴わない失敗であり、Blank Check に当たらない。
// TU-28-13
TEST(RetryingBlockReaderTest, FailureWithoutSenseIsRetriedAndReported) {
  ImageOpticalDevice::Config config;
  config.max_transfer_blocks = 2;
  Harness harness(config);
  RetryingBlockReader reader = harness.make_reader(
      RetryingBlockReader::Config{.retry_limit = 2,
                                  .initial_backoff = std::chrono::milliseconds{1},
                                  .max_backoff = std::chrono::milliseconds{1}});
  std::vector<std::byte> out(std::size_t{4} * kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 5, 4, out);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_FALSE(error->sense.has_value());
  EXPECT_EQ(harness.statistics.snapshot().retries, 2U);
}

// TU-28-14
TEST(RetryingBlockReaderTest, DefaultSleeperWaitsForTheGivenDuration) {
  const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();

  RetryingBlockReader::sleep_for(std::chrono::milliseconds{1});

  EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::milliseconds{1});
}

// TU-28-17
TEST(RetryingBlockReaderTest, ReadsSeveralEccBlocksWithOneCommand) {
  Harness harness;
  RetryingBlockReader reader = harness.make_reader(RetryingBlockReader::Config{});
  std::vector<std::byte> out(std::size_t{96} * kLogicalBlockSize);

  DeviceSession session = harness.lock.begin_session("read");
  const Result<BlockReadOutcome> result = reader.read(session, 32, 96, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(out[0], std::byte{32});
  EXPECT_EQ(out[std::size_t{95} * kLogicalBlockSize], std::byte{127});
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, 1U);
}

}  // namespace
}  // namespace rurifs
