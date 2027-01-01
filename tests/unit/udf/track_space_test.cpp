#include "rurifs/udf/track_space.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kDiscBlocks = 1024;
constexpr Lba kMetadataLba = 128;
const SenseData kMediumFailure{kSenseKeyMediumError, 0x0C, 0x00};

// next_writable まで記録済みで、終わりまで空きのトラック。
TrackProfile open_track(Lba start, std::uint64_t size, Lba next_writable) {
  return TrackProfile{.session = 1,
                      .start = start,
                      .size = size,
                      .next_writable_address = next_writable,
                      .last_recorded_address = 0,
                      .next_writable_valid = true,
                      .last_recorded_valid = false,
                      .free_blocks = start + size - next_writable};
}

TrackProfile closed_track(Lba start, std::uint64_t size) {
  return TrackProfile{.session = 1,
                      .start = start,
                      .size = size,
                      .next_writable_address = start + size,
                      .last_recorded_address = start + size - 1,
                      .next_writable_valid = false,
                      .last_recorded_valid = true,
                      .free_blocks = 0};
}

// 標準の BD-R。Track 2 と Track 3 の NWA を引数で変える。
std::vector<TrackProfile> standard_tracks(Lba track2_nwa = 128, Lba track3_nwa = 640) {
  return {open_track(0, 128, 32), open_track(128, 512, track2_nwa),
          open_track(640, 128, track3_nwa), closed_track(768, 256)};
}

ImageOpticalDevice::Config config_of(std::vector<TrackProfile> tracks) {
  ImageOpticalDevice::Config config;
  config.media.current_profile = kProfileBdRSequential;
  config.media.tracks = std::move(tracks);
  config.media.pow_feature = true;
  return config;
}

struct Harness {
  explicit Harness(std::vector<TrackProfile> tracks = standard_tracks())
      : device(kDiscBlocks, config_of(std::move(tracks))), lock(device, statistics, logger) {}

  std::optional<TrackSpace> load(Lba metadata_lba = kMetadataLba) {
    Result<TrackSpace> loaded = TrackSpace::load(session, metadata_lba);
    TrackSpace* space = loaded.value_or_null();
    if (space == nullptr) {
      return std::nullopt;
    }
    return std::move(*space);
  }

  [[nodiscard]] TrackInformation track(std::uint16_t number) {
    Result<TrackInformation> info = session.read_track_information(number);
    const TrackInformation* value = info.value_or_null();
    EXPECT_NE(value, nullptr);
    return value == nullptr ? TrackInformation{} : *value;
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  DeviceSession session = lock.begin_session("track-space-test");
};

TrackRun allocated(Harness& harness, TrackSpace& space, TrackRole role, std::uint32_t ecc_blocks) {
  Result<TrackRun> run = space.allocate(harness.session, role, ecc_blocks);
  const TrackRun* value = run.value_or_null();
  EXPECT_NE(value, nullptr);
  return value == nullptr ? TrackRun{} : *value;
}

ErrorCode allocate_failure(Harness& harness, TrackSpace& space, TrackRole role) {
  Result<TrackRun> run = space.allocate(harness.session, role, 1);
  const Error* error = run.error_if_failed();
  EXPECT_NE(error, nullptr);
  return error == nullptr ? ErrorCode::kInvalidOption : error->code;
}

InjectionRule always_fail(std::uint8_t opcode) {
  return InjectionRule{.opcode = opcode,
                       .lba = std::nullopt,
                       .skip_count = 0,
                       .fire_count = 100,
                       .sense = kMediumFailure};
}

// lba から block_count ブロックを書く。
void write_blocks(Harness& harness, Lba lba, std::uint32_t block_count) {
  std::vector<std::byte> cdb(kWrite12CdbSize);
  cdb[0] = std::byte{kOpcodeWrite12};
  scsi_put_be32(cdb, 2, static_cast<std::uint32_t>(lba));
  scsi_put_be32(cdb, 6, block_count);
  std::vector<std::byte> payload(static_cast<std::size_t>(block_count) * kLogicalBlockSize);
  DataBuffer data{DataBuffer::Direction::kToDevice, payload};
  const Result<CommandOutcome> outcome =
      harness.device.execute(cdb, data, std::chrono::milliseconds{1000});
  ASSERT_NE(outcome.value_or_null(), nullptr);
  ASSERT_EQ(outcome.value_or_null()->status, kScsiStatusGood);
}

// TU-93-01
TEST(TrackSpaceTest, SumsTheFreeBlocksOfTheMetadataAndDataTracks) {
  // Given
  Harness harness;

  // When
  std::optional<TrackSpace> space = harness.load();

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->free_blocks(), 640U);
}

// TU-93-02
TEST(TrackSpaceTest, AllocatesMetadataFromTheNextWritableAddressOfTheMetadataTrack) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const TrackRun run = allocated(harness, *space, TrackRole::kMetadata, 3);

  // Then
  EXPECT_EQ(run.lba, 128U);
  EXPECT_EQ(run.ecc_blocks, 3U);
}

// TU-93-03
TEST(TrackSpaceTest, ContinuesFromTheEndOfThePreviousAllocation) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const TrackRun first = allocated(harness, *space, TrackRole::kData, 2);
  const TrackRun second = allocated(harness, *space, TrackRole::kData, 1);

  // Then
  EXPECT_EQ(first.lba, 640U);
  EXPECT_EQ(second.lba, 704U);
}

// TU-93-04
TEST(TrackSpaceTest, ReturnsOnlyTheFreeEccBlocksWhenMoreAreRequested) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const TrackRun run = allocated(harness, *space, TrackRole::kData, 9);

  // Then
  EXPECT_EQ(run.lba, 640U);
  EXPECT_EQ(run.ecc_blocks, 4U);
}

// TU-93-05
TEST(TrackSpaceTest, ReducesTheFreeBlocksByTheAllocation) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  static_cast<void>(allocated(harness, *space, TrackRole::kMetadata, 3));

  // Then
  EXPECT_EQ(space->free_blocks(), 544U);
}

// TU-93-06
TEST(TrackSpaceTest, AdvancesPastTheBlocksTheDriveConsumedForAnOverwriteWhenRefreshed) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  const TrackRun run = allocated(harness, *space, TrackRole::kMetadata, 1);
  write_blocks(harness, run.lba, kLogicalBlocksPerEccBlock);
  write_blocks(harness, run.lba, 1);

  // When
  const Result<void> refreshed = space->refresh(harness.session);
  const TrackRun next = allocated(harness, *space, TrackRole::kMetadata, 1);

  // Then
  EXPECT_EQ(refreshed.error_if_failed(), nullptr);
  EXPECT_EQ(next.lba, 192U);
}

// TU-93-07
TEST(TrackSpaceTest, SplitsTheBackOfTheMetadataTrackWhenTheDataTrackIsUsedUp) {
  // Given
  Harness harness(standard_tracks(128, 768));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const TrackRun run = allocated(harness, *space, TrackRole::kData, 1);

  // Then
  EXPECT_EQ(run.lba, 384U);
  EXPECT_EQ(run.ecc_blocks, 1U);
  EXPECT_EQ(harness.track(3).track_start, 384U);
  EXPECT_EQ(harness.track(3).track_size, 256U);
}

// TU-93-08
TEST(TrackSpaceTest, SplitsTheFrontOfTheDataTrackWhenTheMetadataTrackIsUsedUp) {
  // Given
  Harness harness(standard_tracks(640, 640));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const TrackRun run = allocated(harness, *space, TrackRole::kMetadata, 1);

  // Then
  EXPECT_EQ(run.lba, 640U);
  EXPECT_EQ(run.ecc_blocks, 1U);
  EXPECT_EQ(harness.track(3).track_size, 64U);
  EXPECT_EQ(harness.track(4).track_start, 704U);
}

// TU-93-09
TEST(TrackSpaceTest, SplitsTheRecordedPartOffTheDataTrackBeforeTakingTheMetadataTrack) {
  // Given
  Harness harness(standard_tracks(640, 672));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const TrackRun run = allocated(harness, *space, TrackRole::kMetadata, 1);

  // Then
  EXPECT_EQ(run.lba, 672U);
  EXPECT_EQ(harness.track(3).track_size, 32U);
  EXPECT_EQ(harness.track(4).track_start, 672U);
  EXPECT_EQ(harness.track(5).track_start, 704U);
}

// TU-93-10
TEST(TrackSpaceTest, DoesNotSplitWhenFourTracksAreOpen) {
  // Given
  Harness harness({open_track(0, 64, 32), open_track(64, 64, 64), open_track(128, 64, 128),
                   open_track(192, 448, 192), closed_track(640, 384)});
  std::optional<TrackSpace> space = harness.load(192);
  ASSERT_TRUE(space.has_value());

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kData);

  // Then
  EXPECT_EQ(code, ErrorCode::kNoSpace);
  Result<DiscInformation> disc = harness.session.read_disc_information();
  ASSERT_NE(disc.value_or_null(), nullptr);
  EXPECT_EQ(disc.value_or_null()->last_track, 5U);
}

// TU-93-11
TEST(TrackSpaceTest, FailsWhenNoMetadataTrackIsLeftToSplitForData) {
  // Given
  Harness harness(standard_tracks(640, 768));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kData);

  // Then
  EXPECT_EQ(code, ErrorCode::kNoSpace);
}

// TU-93-12
TEST(TrackSpaceTest, FailsWhenTheMetadataTrackIsTooSmallToSplitForData) {
  // Given
  Harness harness(standard_tracks(608, 768));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kData);

  // Then
  EXPECT_EQ(code, ErrorCode::kNoSpace);
}

// TU-93-13
TEST(TrackSpaceTest, FailsWhenTheDataTrackIsTooSmallToSplitForMetadata) {
  // Given
  Harness harness(standard_tracks(640, 736));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kMetadata);

  // Then
  EXPECT_EQ(code, ErrorCode::kNoSpace);
}

// TU-93-14
TEST(TrackSpaceTest, UsesTheNextOpenTracksWhenTheAnchorTrackIsUsedUp) {
  // Given
  Harness harness({open_track(0, 128, 32), open_track(128, 512, 640), open_track(640, 64, 640),
                   open_track(704, 64, 704), closed_track(768, 256)});
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const TrackRun metadata = allocated(harness, *space, TrackRole::kMetadata, 1);
  const TrackRun data = allocated(harness, *space, TrackRole::kData, 1);

  // Then
  EXPECT_EQ(metadata.lba, 640U);
  EXPECT_EQ(data.lba, 704U);
}

// TU-93-15
TEST(TrackSpaceTest, FailsWhenTheMetadataPositionIsOutsideEveryTrack) {
  // Given
  Harness harness;

  // When
  Result<TrackSpace> loaded = TrackSpace::load(harness.session, 5000);

  // Then
  const Error* error = loaded.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-93-16
TEST(TrackSpaceTest, FailsWhenTheDiscInformationCannotBeRead) {
  // Given
  Harness harness;
  harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeReadDiscInformation,
                                                  .lba = std::nullopt,
                                                  .skip_count = 0,
                                                  .fire_count = 100,
                                                  .sense = kMediumFailure});

  // When
  Result<TrackSpace> loaded = TrackSpace::load(harness.session, kMetadataLba);

  // Then
  EXPECT_NE(loaded.error_if_failed(), nullptr);
}

// TU-93-17
TEST(TrackSpaceTest, KeepsTheMetadataTrackWhenTheSplitFails) {
  // Given
  Harness harness(standard_tracks(128, 768));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeReserveTrack,
                                                  .lba = std::nullopt,
                                                  .skip_count = 0,
                                                  .fire_count = 100,
                                                  .sense = kMediumFailure});
  Result<TrackRun> failed = space->allocate(harness.session, TrackRole::kData, 1);
  ASSERT_NE(failed.error_if_failed(), nullptr);

  // When
  const TrackRun run = allocated(harness, *space, TrackRole::kMetadata, 16);

  // Then
  EXPECT_EQ(run.lba, 128U);
  EXPECT_EQ(run.ecc_blocks, 16U);
}

// TU-93-18
TEST(TrackSpaceTest, KeepsTheTrackCreatedForMetadataAsTheMetadataTrack) {
  // Given
  Harness harness(standard_tracks(640, 640));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  static_cast<void>(allocated(harness, *space, TrackRole::kMetadata, 1));
  static_cast<void>(allocated(harness, *space, TrackRole::kData, 2));

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kData);
  const TrackRun run = allocated(harness, *space, TrackRole::kMetadata, 1);

  // Then
  EXPECT_EQ(code, ErrorCode::kNoSpace);
  EXPECT_EQ(run.lba, 672U);
}

// TU-93-19
TEST(TrackSpaceTest, FailsWhenATrackInformationCannotBeRead) {
  // Given
  Harness harness;
  harness.device.add_injection_rule(always_fail(kOpcodeReadTrackInformation));

  // When
  Result<TrackSpace> loaded = TrackSpace::load(harness.session, kMetadataLba);

  // Then
  EXPECT_NE(loaded.error_if_failed(), nullptr);
}

// TU-93-20
TEST(TrackSpaceTest, FailsWhenTheMetadataPositionIsBeforeTheFirstTrack) {
  // Given
  Harness harness({open_track(64, 64, 64), open_track(128, 512, 128), closed_track(640, 384)});

  // When
  Result<TrackSpace> loaded = TrackSpace::load(harness.session, 32);

  // Then
  const Error* error = loaded.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-93-21
TEST(TrackSpaceTest, FailsWhenNoDataTrackIsLeftToSplitForMetadata) {
  // Given
  Harness harness(standard_tracks(640, 768));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kMetadata);

  // Then
  EXPECT_EQ(code, ErrorCode::kNoSpace);
}

// TU-93-22
TEST(TrackSpaceTest, DoesNotSplitTheDataTrackForMetadataWhenFourTracksAreOpen) {
  // Given
  Harness harness({open_track(0, 64, 32), open_track(64, 64, 64), open_track(128, 64, 128),
                   open_track(192, 448, 640), open_track(640, 128, 640), closed_track(768, 256)});
  std::optional<TrackSpace> space = harness.load(192);
  ASSERT_TRUE(space.has_value());

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kMetadata);

  // Then
  EXPECT_EQ(code, ErrorCode::kNoSpace);
}

// TU-93-23
TEST(TrackSpaceTest, FailsWhenTheRecordedPartCannotBeSplitOffTheDataTrack) {
  // Given
  Harness harness(standard_tracks(640, 672));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  harness.device.add_injection_rule(always_fail(kOpcodeReserveTrack));

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kMetadata);

  // Then
  EXPECT_NE(code, ErrorCode::kNoSpace);
}

// TU-93-24
TEST(TrackSpaceTest, FailsWhenTheUnrecordedPartCannotBeSplitForMetadata) {
  // Given
  Harness harness(standard_tracks(640, 640));
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  harness.device.add_injection_rule(always_fail(kOpcodeReserveTrack));

  // When
  const ErrorCode code = allocate_failure(harness, *space, TrackRole::kMetadata);

  // Then
  EXPECT_NE(code, ErrorCode::kNoSpace);
}

// TU-93-25
TEST(TrackSpaceTest, HasNoFreeBlocksWhenNoTrackHasARole) {
  // Given
  Harness harness(standard_tracks(640, 768));

  // When
  std::optional<TrackSpace> space = harness.load();

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->free_blocks(), 0U);
}

// TU-93-26
TEST(TrackSpaceTest, CountsTheRecordedBlocksOfEveryTrack) {
  // Given
  Harness harness(standard_tracks(200, 700));

  // When
  std::optional<TrackSpace> space = harness.load();

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->recorded_blocks(), 32U + (200U - 128U) + (700U - 640U) + 256U);
}

// TU-93-27
TEST(TrackSpaceTest, HasTheDataRoleWhileTheDataTrackHasRoom) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const bool has_data = space->has_role(TrackRole::kData);

  // Then
  EXPECT_TRUE(has_data);
}

// TU-93-28
TEST(TrackSpaceTest, LacksTheDataRoleAfterTheDataTrackIsUsedUp) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  const TrackRun run = allocated(harness, *space, TrackRole::kData, 4);
  ASSERT_EQ(run.ecc_blocks, 4U);

  // When
  const bool has_data = space->has_role(TrackRole::kData);

  // Then
  EXPECT_FALSE(has_data);
}

// ドライブだけを進める（TrackSpace は知らない）。blocks を lba から書いて記録させる
bool written_by_drive(Harness& harness, Lba lba, std::size_t blocks) {
  const std::vector<std::byte> data(blocks * kLogicalBlockSize);
  const Result<void> written = harness.session.write12(lba, data);
  if (written.error_if_failed() != nullptr) {
    return false;
  }
  const Result<void> synchronized = harness.session.synchronize_cache();
  return synchronized.error_if_failed() == nullptr;
}

// TU-93-29
TEST(TrackSpaceTest, ConfirmsAnUnchangedNwa) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());

  // When
  const Result<bool> confirmed = space->confirm(harness.session, TrackRole::kData);

  // Then
  ASSERT_NE(confirmed.value_or_null(), nullptr);
  EXPECT_FALSE(*confirmed.value_or_null());
  EXPECT_EQ(allocated(harness, *space, TrackRole::kData, 1).lba, 640U);
}

// TU-93-30
TEST(TrackSpaceTest, TakesTheNwaThatTheDriveMoved) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  ASSERT_TRUE(written_by_drive(harness, 640, 32));

  // When
  const Result<bool> confirmed = space->confirm(harness.session, TrackRole::kData);

  // Then
  ASSERT_NE(confirmed.value_or_null(), nullptr);
  EXPECT_TRUE(*confirmed.value_or_null());
  EXPECT_EQ(allocated(harness, *space, TrackRole::kData, 1).lba, 672U);
}

// TU-93-31
TEST(TrackSpaceTest, MovesTheDataRoleWhenTheDriveFilledTheTrack) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  ASSERT_TRUE(written_by_drive(harness, 640, 128));

  // When
  const Result<bool> confirmed = space->confirm(harness.session, TrackRole::kData);

  // Then
  ASSERT_NE(confirmed.value_or_null(), nullptr);
  EXPECT_TRUE(*confirmed.value_or_null());
  EXPECT_LT(allocated(harness, *space, TrackRole::kData, 1).lba, 640U);
}

// TU-93-32
TEST(TrackSpaceTest, KeepsTheNwaOfAnAllocationNotYetWritten) {
  // Given
  Harness harness;
  std::optional<TrackSpace> space = harness.load();
  ASSERT_TRUE(space.has_value());
  ASSERT_EQ(allocated(harness, *space, TrackRole::kData, 1).lba, 640U);

  // When
  const Result<bool> confirmed = space->confirm(harness.session, TrackRole::kData);

  // Then
  ASSERT_NE(confirmed.value_or_null(), nullptr);
  EXPECT_FALSE(*confirmed.value_or_null());
  EXPECT_EQ(allocated(harness, *space, TrackRole::kData, 1).lba, 672U);
}

}  // namespace
}  // namespace rurifs
