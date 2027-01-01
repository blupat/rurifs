#include "rurifs/device/media_probe.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

struct Harness {
  explicit Harness(ImageOpticalDevice::Config config)
      : device(std::vector<std::byte>(std::size_t{8} * kLogicalBlockSize, std::byte{0}),
               std::move(config)),
        lock(device, statistics, logger) {}

  void fail_once(std::uint8_t opcode) {
    device.add_injection_rule(
        InjectionRule{.opcode = opcode,
                      .lba = std::nullopt,
                      .skip_count = 0,
                      .fire_count = 0,
                      .sense = SenseData{.sense_key = kSenseKeyMediumError,
                                         .asc = kAscNoAdditionalSenseInformation,
                                         .ascq = 0}});
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
};

ImageOpticalDevice::Config make_config(std::uint16_t current_profile, std::uint8_t disc_status) {
  ImageOpticalDevice::Config config;
  config.media.current_profile = current_profile;
  config.media.disc_status = disc_status;
  return config;
}

MemorySink& attach_sink(Logger& logger) {
  auto sink = std::make_unique<MemorySink>(8);
  MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  return records;
}

// TU-25-01
TEST(MediaProbeTest, ReportsTypeStatusAndTotalBlocks) {
  Harness harness(make_config(0x0041, 1));

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_EQ(media->type, MediaType::kBdR);
  EXPECT_EQ(media->status, DiscStatus::kIncomplete);
  EXPECT_EQ(media->total_blocks, 8U);
}

// TU-25-02
TEST(MediaProbeTest, ContinuesWithUnknownTypeWhenGetConfigurationFails) {
  Harness harness(make_config(0x0040, 2));
  MemorySink& records = attach_sink(harness.logger);
  harness.logger.set_level(LogLevel::kWarn);
  harness.fail_once(kOpcodeGetConfiguration);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_EQ(media->type, MediaType::kUnknown);
  EXPECT_EQ(media->status, DiscStatus::kFinalized);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_NE(records.records()[0].find("GET CONFIGURATION"), std::string::npos);
}

// TU-25-03
TEST(MediaProbeTest, ContinuesWithOtherStatusWhenReadDiscInformationFails) {
  Harness harness(make_config(0x0040, 2));
  MemorySink& records = attach_sink(harness.logger);
  harness.logger.set_level(LogLevel::kWarn);
  harness.fail_once(kOpcodeReadDiscInformation);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_EQ(media->type, MediaType::kBdRom);
  EXPECT_EQ(media->status, DiscStatus::kOther);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_NE(records.records()[0].find("READ DISC INFORMATION"), std::string::npos);
}

// TU-25-04
TEST(MediaProbeTest, FailedReadCapacityStopsIdentification) {
  Harness harness(make_config(0x0040, 2));
  harness.fail_once(kOpcodeReadCapacity10);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-25-05
TEST(MediaProbeTest, IssuesEachCommandOnce) {
  Harness harness(make_config(0x0043, 2));

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(harness.statistics.commands_issued.load(), 3U);
}

// TU-25-07
TEST(MediaProbeTest, KeepsTheLogEmptyWhenWarningsAreDisabled) {
  Harness harness(make_config(0x0040, 2));
  MemorySink& records = attach_sink(harness.logger);
  harness.logger.set_level(LogLevel::kError);
  harness.fail_once(kOpcodeGetConfiguration);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_EQ(media->type, MediaType::kUnknown);
  EXPECT_TRUE(records.records().empty());
}

// TU-25-11
TEST(MediaProbeTest, SequentialRecordingWithoutPseudoOverwriteIsDetected) {
  ImageOpticalDevice::Config config = make_config(kProfileBdRSequential, 1);
  config.media.pow_feature = false;
  Harness harness(config);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_TRUE(media->sequential_without_pow);
}

// TU-25-12
TEST(MediaProbeTest, PseudoOverwriteOrRewritableMediaIsNotSequentialWithoutPseudoOverwrite) {
  ImageOpticalDevice::Config pow = make_config(kProfileBdRSequential, 1);
  pow.media.pow_feature = true;
  Harness pow_harness(pow);
  {
    DeviceSession session = pow_harness.lock.begin_session("identify");
    const auto result = identify_media(session, pow_harness.logger);
    ASSERT_NE(result.value_or_null(), nullptr);
    EXPECT_FALSE(result.value_or_null()->sequential_without_pow);
  }

  Harness rewritable(make_config(0x0043, 2));
  DeviceSession session = rewritable.lock.begin_session("identify");
  const auto result = identify_media(session, rewritable.logger);
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_FALSE(result.value_or_null()->sequential_without_pow);
  EXPECT_EQ(rewritable.statistics.commands_issued.load(), 3U);
}

// TU-25-13
TEST(MediaProbeTest, FailedPseudoOverwriteQueryIsTreatedAsWithoutPseudoOverwrite) {
  Harness harness(make_config(kProfileBdRSequential, 1));
  MemorySink& records = attach_sink(harness.logger);
  harness.logger.set_level(LogLevel::kWarn);
  harness.device.add_injection_rule(InjectionRule{
      .opcode = kOpcodeGetConfiguration,
      .lba = std::nullopt,
      .skip_count = 1,
      .fire_count = 1,
      .sense = SenseData{
          .sense_key = kSenseKeyMediumError, .asc = kAscNoAdditionalSenseInformation, .ascq = 0}});

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_TRUE(media->sequential_without_pow);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_NE(records.records()[0].find("Pseudo-Overwrite"), std::string::npos);
}

// TU-25-14
TEST(MediaProbeTest, TreatsAnUnformattedDiscThatRejectsReadCapacityAsEmpty) {
  Harness harness(make_config(0x0043, 0));
  harness.fail_once(kOpcodeReadCapacity10);

  DeviceSession session = harness.lock.begin_session("identify");
  const auto result = identify_media(session, harness.logger);

  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_EQ(media->status, DiscStatus::kEmpty);
  EXPECT_EQ(media->total_blocks, 0U);
}

// TU-25-15
TEST(MediaProbeTest, IdentifiesTheMediaWithItsOwnSessionFromTheLock) {
  Harness harness(make_config(0x0041, 1));

  const auto result = identify_media(harness.lock, harness.logger);

  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_EQ(media->type, MediaType::kBdR);
  EXPECT_EQ(media->status, DiscStatus::kIncomplete);
  EXPECT_EQ(media->total_blocks, 8U);
  EXPECT_EQ(harness.lock.wait_statistics().acquisitions, 1U);
}

// TU-25-16
TEST(MediaProbeTest, CountsTheFreeBlocksOfEveryTrack) {
  // Given
  ImageOpticalDevice::Config config = make_config(kProfileBdRSequential, 1);
  config.media.tracks = {TrackProfile{.session = 1, .start = 0, .size = 2, .free_blocks = 3},
                         TrackProfile{.session = 1, .start = 2, .size = 2, .free_blocks = 5}};
  Harness harness(config);
  DeviceSession session = harness.lock.begin_session("free-blocks");

  // When
  const auto result = count_free_blocks(session);

  // Then
  const std::uint64_t* free_blocks = result.value_or_null();
  ASSERT_NE(free_blocks, nullptr);
  EXPECT_EQ(*free_blocks, 8U);
}

// TU-25-17
TEST(MediaProbeTest, CountingFreeBlocksFailsWhenReadDiscInformationFails) {
  // Given
  Harness harness(make_config(kProfileBdRSequential, 1));
  harness.fail_once(kOpcodeReadDiscInformation);
  DeviceSession session = harness.lock.begin_session("free-blocks");

  // When
  const auto result = count_free_blocks(session);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-25-18
TEST(MediaProbeTest, CountingFreeBlocksFailsWhenReadTrackInformationFails) {
  // Given
  Harness harness(make_config(kProfileBdRSequential, 1));
  harness.fail_once(kOpcodeReadTrackInformation);
  DeviceSession session = harness.lock.begin_session("free-blocks");

  // When
  const auto result = count_free_blocks(session);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-25-19
TEST(MediaProbeTest, IdentifyingTheProfileDoesNotReadTheCapacity) {
  // Given
  Harness harness(make_config(kProfileBdRe, 2));
  harness.fail_once(kOpcodeReadCapacity10);

  // When
  const MediaInfo media = identify_profile(harness.lock, harness.logger);

  // Then
  EXPECT_EQ(media.type, MediaType::kBdRe);
  DeviceSession session = harness.lock.begin_session("capacity");
  const Result<Capacity> capacity = session.read_capacity();
  EXPECT_NE(capacity.error_if_failed(), nullptr);
}

ImageOpticalDevice::Config streaming_config() {
  ImageOpticalDevice::Config config = make_config(kProfileBdRe, 2);
  config.media.real_time_streaming = RealTimeStreaming{};
  return config;
}

InjectionRule fail_get_configuration(std::uint32_t skip_count) {
  return InjectionRule{
      .opcode = kOpcodeGetConfiguration,
      .lba = std::nullopt,
      .skip_count = skip_count,
      .fire_count = 1,
      .sense = SenseData{
          .sense_key = kSenseKeyMediumError, .asc = kAscNoAdditionalSenseInformation, .ascq = 0}};
}

// TU-25-20
TEST(MediaProbeTest, IdentifiesAWritableStreamingDrive) {
  // Given
  Harness harness(streaming_config());
  DeviceSession session = harness.lock.begin_session("write-features");

  // When
  const WriteFeatures features = identify_write_features(session, harness.logger);

  // Then
  EXPECT_TRUE(features.can_write);
  EXPECT_TRUE(features.can_stream);
}

// TU-25-21
TEST(MediaProbeTest, IdentifiesADriveThatCannotWrite) {
  // Given
  ImageOpticalDevice::Config config = make_config(kProfileBdRe, 2);
  config.media.bd_write_feature = false;
  Harness harness(config);
  DeviceSession session = harness.lock.begin_session("write-features");

  // When
  const WriteFeatures features = identify_write_features(session, harness.logger);

  // Then
  EXPECT_FALSE(features.can_write);
}

// TU-25-22
TEST(MediaProbeTest, IdentifiesADriveWithoutRealTimeStreaming) {
  // Given
  Harness harness(make_config(kProfileBdRe, 2));
  DeviceSession session = harness.lock.begin_session("write-features");

  // When
  const WriteFeatures features = identify_write_features(session, harness.logger);

  // Then
  EXPECT_FALSE(features.can_stream);
}

// TU-25-23
TEST(MediaProbeTest, TreatsAFailedBdWriteQueryAsNotWritable) {
  // Given
  Harness harness(streaming_config());
  MemorySink& records = attach_sink(harness.logger);
  harness.logger.set_level(LogLevel::kWarn);
  harness.device.add_injection_rule(fail_get_configuration(0));
  DeviceSession session = harness.lock.begin_session("write-features");

  // When
  const WriteFeatures features = identify_write_features(session, harness.logger);

  // Then
  EXPECT_FALSE(features.can_write);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_NE(records.records()[0].find("BD Write"), std::string::npos);
}

// TU-25-24
TEST(MediaProbeTest, TreatsAFailedStreamingQueryAsNotStreaming) {
  // Given
  Harness harness(streaming_config());
  MemorySink& records = attach_sink(harness.logger);
  harness.logger.set_level(LogLevel::kWarn);
  harness.device.add_injection_rule(fail_get_configuration(1));
  DeviceSession session = harness.lock.begin_session("write-features");

  // When
  const WriteFeatures features = identify_write_features(session, harness.logger);

  // Then
  EXPECT_TRUE(features.can_write);
  EXPECT_FALSE(features.can_stream);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_NE(records.records()[0].find("Real Time Streaming"), std::string::npos);
}

ImageOpticalDevice::Config vnr_config(bool svnr) {
  ImageOpticalDevice::Config config = make_config(kProfileBdRSequential, 2);
  config.media.bd_write_feature = true;
  config.media.bd_write_svnr = svnr;
  return config;
}

// TU-25-25
TEST(MediaProbeTest, IdentifiesADriveThatSupportsVnr) {
  // Given
  Harness harness(vnr_config(true));
  DeviceSession session = harness.lock.begin_session("write-features");

  // When
  const WriteFeatures features = identify_write_features(session, harness.logger);

  // Then
  EXPECT_TRUE(features.can_vnr);
}

// TU-25-26
TEST(MediaProbeTest, IdentifiesADriveWithoutSvnr) {
  // Given
  Harness harness(vnr_config(false));
  DeviceSession session = harness.lock.begin_session("write-features");

  // When
  const WriteFeatures features = identify_write_features(session, harness.logger);

  // Then
  EXPECT_FALSE(features.can_vnr);
}

// TU-25-27
TEST(MediaProbeTest, TreatsAFailedVnrQueryAsNotSupportingVnr) {
  // Given
  Harness harness(vnr_config(true));
  MemorySink& records = attach_sink(harness.logger);
  harness.logger.set_level(LogLevel::kWarn);
  harness.device.add_injection_rule(fail_get_configuration(2));
  DeviceSession session = harness.lock.begin_session("write-features");

  // When
  const WriteFeatures features = identify_write_features(session, harness.logger);

  // Then
  EXPECT_TRUE(features.can_write);
  EXPECT_FALSE(features.can_vnr);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_NE(records.records()[0].find("SVNR"), std::string::npos);
}

// TU-25-28
TEST(MediaProbeTest, IdentifiesABdRFormattedForPseudoOverwrite) {
  // Given
  ImageOpticalDevice::Config config = make_config(kProfileBdRSequential, 1);
  config.media.pow_feature = true;
  Harness harness(config);
  DeviceSession session = harness.lock.begin_session("identify");

  // When
  const auto result = identify_media(session, harness.logger);

  // Then
  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_TRUE(media->has_pseudo_overwrite);
}

// TU-25-29
TEST(MediaProbeTest, DoesNotAssumePseudoOverwriteWhenTheQueryFails) {
  // Given
  ImageOpticalDevice::Config config = make_config(kProfileBdRSequential, 1);
  config.media.pow_feature = true;
  Harness harness(config);
  harness.device.add_injection_rule(fail_get_configuration(1));
  DeviceSession session = harness.lock.begin_session("identify");

  // When
  const auto result = identify_media(session, harness.logger);

  // Then
  const MediaInfo* media = result.value_or_null();
  ASSERT_NE(media, nullptr);
  EXPECT_FALSE(media->has_pseudo_overwrite);
}

}  // namespace
}  // namespace rurifs
