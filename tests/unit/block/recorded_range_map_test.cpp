#include "blurayfs/block/recorded_range_map.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/image_optical_device.hpp"
#include "blurayfs/device/optical_device.hpp"
#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

constexpr std::uint64_t kTotalBlocks = 1024;

struct Harness {
  explicit Harness(ImageOpticalDevice::Config config)
      : device(std::vector<std::byte>(kTotalBlocks * kLogicalBlockSize, std::byte{0}),
               std::move(config)),
        lock(device, statistics, logger) {}

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
};

ImageOpticalDevice::Config make_track_config(std::optional<Lba> last_recorded,
                                             std::optional<Lba> next_writable) {
  ImageOpticalDevice::Config config;
  config.media.last_recorded_valid = last_recorded.has_value();
  config.media.last_recorded_address = last_recorded.value_or(0);
  config.media.next_writable_valid = next_writable.has_value();
  config.media.next_writable_address = next_writable.value_or(0);
  return config;
}

// BD-R は SRM で POW でない（SRM-POW）として作る。トラックの LRA で判定する媒体である。
MediaInfo make_media(MediaType type, DiscStatus status) {
  return MediaInfo{.type = type,
                   .status = status,
                   .total_blocks = kTotalBlocks,
                   .sequential_without_pow = type == MediaType::kBdR};
}

struct RefreshedMap {
  explicit RefreshedMap(ImageOpticalDevice::Config config)
      : harness(std::move(config)), map(make_media(MediaType::kBdR, DiscStatus::kIncomplete)) {
    DeviceSession session = harness.lock.begin_session("recorded-range");
    result = map.refresh(session);
  }

  Harness harness;
  RecordedRangeMap map;
  Result<void> result;
};

// TU-29-01
TEST(RecordedRangeMapTest, ReadOnlyMediaIsFullyRecordedWithoutIo) {
  Harness harness(ImageOpticalDevice::Config{});
  RecordedRangeMap map(make_media(MediaType::kBdRom, DiscStatus::kFinalized));

  {
    DeviceSession session = harness.lock.begin_session("recorded-range");
    EXPECT_TRUE(map.refresh(session).has_value());
  }

  EXPECT_EQ(harness.statistics.commands_issued.load(), 0U);
  ASSERT_TRUE(map.recorded_end().has_value());
  EXPECT_EQ(*map.recorded_end(), kTotalBlocks);
}

// TU-29-02
TEST(RecordedRangeMapTest, RewritableMediaIsFullyRecordedWithoutIo) {
  Harness harness(ImageOpticalDevice::Config{});
  RecordedRangeMap map(make_media(MediaType::kBdRe, DiscStatus::kFinalized));

  {
    DeviceSession session = harness.lock.begin_session("recorded-range");
    EXPECT_TRUE(map.refresh(session).has_value());
  }

  EXPECT_EQ(harness.statistics.commands_issued.load(), 0U);
  ASSERT_TRUE(map.recorded_end().has_value());
  EXPECT_EQ(*map.recorded_end(), kTotalBlocks);
}

// TU-29-03
TEST(RecordedRangeMapTest, LastRecordedJustBelowTheBoundaryEndsAtThatBoundary) {
  RefreshedMap fixture(make_track_config(kLogicalBlocksPerEccBlock - 1, std::nullopt));

  ASSERT_TRUE(fixture.result.has_value());
  ASSERT_TRUE(fixture.map.recorded_end().has_value());
  EXPECT_EQ(*fixture.map.recorded_end(), kLogicalBlocksPerEccBlock);
}

// TU-29-04
TEST(RecordedRangeMapTest, LastRecordedOnTheBoundaryEndsAtTheNextBoundary) {
  RefreshedMap fixture(make_track_config(kLogicalBlocksPerEccBlock, std::nullopt));

  ASSERT_TRUE(fixture.result.has_value());
  ASSERT_TRUE(fixture.map.recorded_end().has_value());
  EXPECT_EQ(*fixture.map.recorded_end(), 2 * kLogicalBlocksPerEccBlock);
}

// TU-29-05
TEST(RecordedRangeMapTest, LastRecordedJustAboveTheBoundaryEndsAtTheNextBoundary) {
  RefreshedMap fixture(make_track_config(kLogicalBlocksPerEccBlock + 1, std::nullopt));

  ASSERT_TRUE(fixture.result.has_value());
  ASSERT_TRUE(fixture.map.recorded_end().has_value());
  EXPECT_EQ(*fixture.map.recorded_end(), 2 * kLogicalBlocksPerEccBlock);
}

// TU-29-06
TEST(RecordedRangeMapTest, NextWritableAddressIsUsedWhenLastRecordedIsInvalid) {
  RefreshedMap fixture(make_track_config(std::nullopt, 96));

  ASSERT_TRUE(fixture.result.has_value());
  ASSERT_TRUE(fixture.map.recorded_end().has_value());
  EXPECT_EQ(*fixture.map.recorded_end(), 96U);
}

// TU-29-07
TEST(RecordedRangeMapTest, RangeStaysUnknownWhenNeitherAddressIsValid) {
  RefreshedMap fixture(make_track_config(std::nullopt, std::nullopt));

  ASSERT_TRUE(fixture.result.has_value());
  EXPECT_FALSE(fixture.map.recorded_end().has_value());
  EXPECT_TRUE(fixture.map.is_recorded(0, kTotalBlocks));
}

// TU-29-08
TEST(RecordedRangeMapTest, FailedTrackInformationIsReported) {
  Harness harness(ImageOpticalDevice::Config{});
  harness.device.add_injection_rule(InjectionRule{
      .opcode = kOpcodeReadTrackInformation,
      .lba = std::nullopt,
      .skip_count = 0,
      .fire_count = 1,
      .sense = SenseData{
          .sense_key = kSenseKeyMediumError, .asc = kAscNoAdditionalSenseInformation, .ascq = 0}});
  RecordedRangeMap map(make_media(MediaType::kBdR, DiscStatus::kIncomplete));

  DeviceSession session = harness.lock.begin_session("recorded-range");
  const Result<void> result = map.refresh(session);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-29-09
TEST(RecordedRangeMapTest, ChunkInsideTheRangeIsKept) {
  RefreshedMap fixture(make_track_config(kLogicalBlocksPerEccBlock - 1, std::nullopt));

  const std::vector<Chunk> parts =
      fixture.map.recorded_parts(Chunk{.start_lba = 0, .block_count = 8});

  ASSERT_EQ(parts.size(), 1U);
  EXPECT_EQ(parts[0].start_lba, 0U);
  EXPECT_EQ(parts[0].block_count, 8U);
}

// TU-29-10
TEST(RecordedRangeMapTest, ChunkCrossingTheEndIsSplit) {
  RefreshedMap fixture(make_track_config(kLogicalBlocksPerEccBlock - 1, std::nullopt));

  const std::vector<Chunk> parts = fixture.map.recorded_parts(
      Chunk{.start_lba = kLogicalBlocksPerEccBlock - 4, .block_count = 8});

  ASSERT_EQ(parts.size(), 1U);
  EXPECT_EQ(parts[0].start_lba, kLogicalBlocksPerEccBlock - 4);
  EXPECT_EQ(parts[0].block_count, 4U);
}

// TU-29-11
TEST(RecordedRangeMapTest, ChunkBeyondTheEndIssuesNoIo) {
  RefreshedMap fixture(make_track_config(kLogicalBlocksPerEccBlock - 1, std::nullopt));

  const std::vector<Chunk> parts =
      fixture.map.recorded_parts(Chunk{.start_lba = kLogicalBlocksPerEccBlock, .block_count = 8});

  EXPECT_TRUE(parts.empty());
}

// TU-29-12
TEST(RecordedRangeMapTest, IsRecordedIsExclusiveAtTheEnd) {
  RefreshedMap fixture(make_track_config(kLogicalBlocksPerEccBlock - 1, std::nullopt));

  EXPECT_TRUE(fixture.map.is_recorded(kLogicalBlocksPerEccBlock - 1, 1));
  EXPECT_FALSE(fixture.map.is_recorded(kLogicalBlocksPerEccBlock, 1));
}

// TU-29-13
TEST(RecordedRangeMapTest, LastRecordedAddressIsReportedUnrounded) {
  RefreshedMap fixture(make_track_config(37, std::nullopt));

  ASSERT_TRUE(fixture.map.last_recorded_address().has_value());
  EXPECT_EQ(*fixture.map.last_recorded_address(), 37U);
  ASSERT_TRUE(fixture.map.recorded_end().has_value());
  EXPECT_EQ(*fixture.map.recorded_end(), 2 * kLogicalBlocksPerEccBlock);
}

// TU-29-14
TEST(RecordedRangeMapTest, RangeIsUnknownBeforeRefresh) {
  RecordedRangeMap map(make_media(MediaType::kBdR, DiscStatus::kIncomplete));

  EXPECT_FALSE(map.recorded_end().has_value());
  EXPECT_FALSE(map.last_recorded_address().has_value());
  EXPECT_TRUE(map.is_recorded(0, kTotalBlocks));
}

// TU-29-15
TEST(RecordedRangeMapTest, RecordedPartsKeepTheChunkWhenTheEndIsUnknown) {
  // LRA_V も NWA_V も無効なら終端が決まらない。切り詰める根拠がないため、
  // チャンクをそのまま通す。
  RefreshedMap fixture(make_track_config(std::nullopt, std::nullopt));

  ASSERT_TRUE(fixture.result.has_value());
  ASSERT_FALSE(fixture.map.recorded_end().has_value());
  const std::vector<Chunk> parts =
      fixture.map.recorded_parts(Chunk{.start_lba = 10, .block_count = 32});
  ASSERT_EQ(parts.size(), 1U);
  EXPECT_EQ(parts[0].start_lba, 10U);
  EXPECT_EQ(parts[0].block_count, 32U);
}

// 2 トラックの SRM-POW の BD-R。トラック 1 は [0, 512)、LRA 99（記録済みの終わり 128）。
// トラック 2 は [512, 1024)、LRA 599（記録済みの終わり 608）。
ImageOpticalDevice::Config make_two_track_config() {
  ImageOpticalDevice::Config config;
  config.media.current_profile = 0x0041;
  config.media.tracks = {
      TrackProfile{.session = 1,
                   .start = 0,
                   .size = 512,
                   .next_writable_address = 0,
                   .last_recorded_address = 99,
                   .next_writable_valid = false,
                   .last_recorded_valid = true},
      TrackProfile{.session = 2,
                   .start = 512,
                   .size = 512,
                   .next_writable_address = 600,
                   .last_recorded_address = 599,
                   .next_writable_valid = true,
                   .last_recorded_valid = true},
  };
  return config;
}

// TU-29-16
TEST(RecordedRangeMapTest, PseudoOverwriteAndRewritableMediaAreFullyRecordedWithoutIo) {
  for (const MediaType type : {MediaType::kBdR, MediaType::kBdRe}) {
    Harness harness(make_two_track_config());
    RecordedRangeMap map(MediaInfo{.type = type,
                                   .status = DiscStatus::kIncomplete,
                                   .total_blocks = kTotalBlocks,
                                   .sequential_without_pow = false});
    DeviceSession session = harness.lock.begin_session("recorded-range");

    ASSERT_TRUE(map.refresh(session).has_value());

    EXPECT_EQ(harness.statistics.snapshot().commands_issued, 0U);
    EXPECT_TRUE(map.is_recorded(0, kTotalBlocks));
  }
}

// TU-29-17
TEST(RecordedRangeMapTest, JudgesBlocksByTheLastRecordedAddressOfTheirTrack) {
  RefreshedMap fixture(make_two_track_config());
  ASSERT_TRUE(fixture.result.has_value());

  EXPECT_TRUE(fixture.map.is_recorded(600, 8));
  EXPECT_FALSE(fixture.map.is_recorded(608, 1));
}

// TU-29-18
TEST(RecordedRangeMapTest, TreatsTheGapAfterATrackLastRecordedAddressAsUnrecorded) {
  RefreshedMap fixture(make_two_track_config());
  ASSERT_TRUE(fixture.result.has_value());

  EXPECT_TRUE(fixture.map.is_recorded(127, 1));
  EXPECT_FALSE(fixture.map.is_recorded(128, 1));
  EXPECT_FALSE(fixture.map.is_recorded(511, 1));
  EXPECT_TRUE(fixture.map.is_recorded(512, 1));
}

// TU-29-19
TEST(RecordedRangeMapTest, SplitsAChunkIntoTheRecordedPartsOfEachTrack) {
  RefreshedMap fixture(make_two_track_config());
  ASSERT_TRUE(fixture.result.has_value());

  const std::vector<Chunk> parts =
      fixture.map.recorded_parts(Chunk{.start_lba = 96, .block_count = 448});

  ASSERT_EQ(parts.size(), 2U);
  EXPECT_EQ(parts[0].start_lba, 96U);
  EXPECT_EQ(parts[0].block_count, 32U);
  EXPECT_EQ(parts[1].start_lba, 512U);
  EXPECT_EQ(parts[1].block_count, 32U);
}

// TU-29-20
TEST(RecordedRangeMapTest, UsesTheNextWritableAddressOrTheWholeTrackPerTrack) {
  ImageOpticalDevice::Config config;
  config.media.current_profile = 0x0041;
  config.media.tracks = {
      TrackProfile{.session = 1,
                   .start = 0,
                   .size = 256,
                   .next_writable_address = 64,
                   .last_recorded_address = 0,
                   .next_writable_valid = true,
                   .last_recorded_valid = false},
      TrackProfile{.session = 2,
                   .start = 256,
                   .size = 256,
                   .next_writable_address = 0,
                   .last_recorded_address = 0,
                   .next_writable_valid = false,
                   .last_recorded_valid = false},
      TrackProfile{.session = 3,
                   .start = 512,
                   .size = 512,
                   .next_writable_address = 0,
                   .last_recorded_address = 543,
                   .next_writable_valid = false,
                   .last_recorded_valid = true},
  };
  RefreshedMap fixture(config);
  ASSERT_TRUE(fixture.result.has_value());

  EXPECT_TRUE(fixture.map.is_recorded(63, 1));
  EXPECT_FALSE(fixture.map.is_recorded(64, 1));
  EXPECT_TRUE(fixture.map.is_recorded(256, 256));
  EXPECT_TRUE(fixture.map.is_recorded(543, 1));
  EXPECT_FALSE(fixture.map.is_recorded(544, 1));
}

// TU-29-21
TEST(RecordedRangeMapTest, ReportsEveryTrackAndTheLastTrackAsTheRecordedEnd) {
  RefreshedMap fixture(make_two_track_config());
  ASSERT_TRUE(fixture.result.has_value());

  const std::span<const RecordedTrack> tracks = fixture.map.tracks();
  ASSERT_EQ(tracks.size(), 2U);
  EXPECT_EQ(tracks[0].session, 1U);
  EXPECT_EQ(tracks[0].start, 0U);
  EXPECT_EQ(tracks[0].size, 512U);
  EXPECT_EQ(tracks[0].last_recorded, std::optional<Lba>{99});
  EXPECT_EQ(tracks[0].recorded_end, std::optional<Lba>{128});
  EXPECT_EQ(tracks[1].session, 2U);
  EXPECT_EQ(tracks[1].start, 512U);
  EXPECT_EQ(fixture.map.last_recorded_address(), std::optional<Lba>{599});
  EXPECT_EQ(fixture.map.recorded_end(), std::optional<Lba>{608});
}

// TU-29-22
TEST(RecordedRangeMapTest, FailedDiscInformationIsReported) {
  Harness harness(make_two_track_config());
  harness.device.add_injection_rule(InjectionRule{
      .opcode = kOpcodeReadDiscInformation,
      .lba = std::nullopt,
      .skip_count = 0,
      .fire_count = 1,
      .sense = SenseData{
          .sense_key = kSenseKeyMediumError, .asc = kAscNoAdditionalSenseInformation, .ascq = 0}});
  RecordedRangeMap map(make_media(MediaType::kBdR, DiscStatus::kIncomplete));

  DeviceSession session = harness.lock.begin_session("recorded-range");
  const Result<void> result = map.refresh(session);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-29-23
TEST(RecordedRangeMapTest, UnknownEndWhenTheDriveReportsNoTracks) {
  ImageOpticalDevice::Config config;
  config.media.last_track = 0;
  RefreshedMap fixture(config);
  ASSERT_TRUE(fixture.result.has_value());

  EXPECT_EQ(fixture.map.recorded_end(), std::nullopt);
  EXPECT_TRUE(fixture.map.tracks().empty());
  const std::vector<Chunk> parts =
      fixture.map.recorded_parts(Chunk{.start_lba = 2000, .block_count = 64});
  ASSERT_EQ(parts.size(), 1U);
  EXPECT_EQ(parts[0].start_lba, 2000U);
  EXPECT_EQ(parts[0].block_count, 64U);
}

// TU-29-24
TEST(RecordedRangeMapTest, FullyRecordedMediaClipsPartsAtTheTotalBlocks) {
  Harness harness(ImageOpticalDevice::Config{});
  RecordedRangeMap map(make_media(MediaType::kBdRe, DiscStatus::kFinalized));
  {
    DeviceSession session = harness.lock.begin_session("recorded-range");
    ASSERT_TRUE(map.refresh(session).has_value());
  }

  const std::vector<Chunk> parts =
      map.recorded_parts(Chunk{.start_lba = kTotalBlocks - 32, .block_count = 64});
  ASSERT_EQ(parts.size(), 1U);
  EXPECT_EQ(parts[0].start_lba, kTotalBlocks - 32);
  EXPECT_EQ(parts[0].block_count, 32U);
  EXPECT_TRUE(map.recorded_parts(Chunk{.start_lba = kTotalBlocks, .block_count = 32}).empty());
}

// TU-29-25
TEST(RecordedRangeMapTest, StopsAfterTheLastTrackNumberThatFitsInSixteenBits) {
  ImageOpticalDevice::Config config;
  config.media.last_track = 65535;
  RefreshedMap fixture(config);

  ASSERT_TRUE(fixture.result.has_value());
  EXPECT_EQ(fixture.map.tracks().size(), 65535U);
  // READ DISC INFORMATION 1 回と READ TRACK INFORMATION 65535 回。
  EXPECT_EQ(fixture.harness.statistics.snapshot().commands_issued, 65536U);
}

// TU-29-26
TEST(RecordedRangeMapTest, GroupsTracksIntoClosedSessions) {
  RefreshedMap fixture(make_two_track_config());
  ASSERT_TRUE(fixture.result.has_value());

  const std::span<const SessionExtent> sessions = fixture.map.sessions();
  ASSERT_EQ(sessions.size(), 2U);
  EXPECT_EQ(sessions[0].number, 1U);
  EXPECT_EQ(sessions[0].start, 0U);
  EXPECT_EQ(sessions[0].end, 512U);
  EXPECT_TRUE(sessions[0].closed);
  EXPECT_EQ(sessions[1].number, 2U);
  EXPECT_EQ(sessions[1].start, 512U);
  EXPECT_EQ(sessions[1].end, 1024U);
  EXPECT_TRUE(sessions[1].closed);
}

// TU-29-27
TEST(RecordedRangeMapTest, LeavesTheLastSessionOpenWhenItIsIncomplete) {
  ImageOpticalDevice::Config config = make_two_track_config();
  config.media.last_session_state = 1;
  RefreshedMap fixture(config);
  ASSERT_TRUE(fixture.result.has_value());

  const std::span<const SessionExtent> sessions = fixture.map.sessions();
  ASSERT_EQ(sessions.size(), 2U);
  EXPECT_TRUE(sessions[0].closed);
  EXPECT_FALSE(sessions[1].closed);
}

// TU-29-28
TEST(RecordedRangeMapTest, SpansASessionFromItsFirstTrackToTheEndOfItsLastTrack) {
  ImageOpticalDevice::Config config = make_two_track_config();
  config.media.tracks[1].session = 1;
  RefreshedMap fixture(config);
  ASSERT_TRUE(fixture.result.has_value());

  const std::span<const SessionExtent> sessions = fixture.map.sessions();
  ASSERT_EQ(sessions.size(), 1U);
  EXPECT_EQ(sessions[0].start, 0U);
  EXPECT_EQ(sessions[0].end, 1024U);
}

// TU-29-29
TEST(RecordedRangeMapTest, HasNoSessionsOnMediaWithoutTracks) {
  Harness harness(make_two_track_config());
  RecordedRangeMap map(make_media(MediaType::kBdRe, DiscStatus::kFinalized));
  {
    DeviceSession session = harness.lock.begin_session("recorded-range");
    ASSERT_TRUE(map.refresh(session).has_value());
  }

  EXPECT_TRUE(map.sessions().empty());
}

// TU-29-30
TEST(RecordedRangeMapTest, AnswersWhetherASessionExists) {
  RefreshedMap fixture(make_two_track_config());
  ASSERT_TRUE(fixture.result.has_value());
  EXPECT_TRUE(fixture.map.has_session(1));
  EXPECT_TRUE(fixture.map.has_session(2));
  EXPECT_FALSE(fixture.map.has_session(3));

  const RecordedRangeMap without_sessions(make_media(MediaType::kBdRe, DiscStatus::kFinalized));
  EXPECT_TRUE(without_sessions.has_session(1));
  EXPECT_FALSE(without_sessions.has_session(2));
}

}  // namespace
}  // namespace blurayfs
