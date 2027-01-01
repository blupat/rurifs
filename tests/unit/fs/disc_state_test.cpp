#include "rurifs/fs/disc_state.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "rurifs/common/checksum.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kImageBlocks = 256;

std::vector<std::byte> image_of(std::byte fill) {
  return std::vector<std::byte>(kEccBlockSize, fill);
}

StateRecord base_state() {
  return StateRecord{.blocks = {WatchedBlock{.lba = 64, .crc = crc64(image_of(std::byte{1}))},
                                WatchedBlock{.lba = 96, .crc = crc64(image_of(std::byte{2}))}},
                     .recorded_blocks = std::nullopt,
                     .is_applicable = true};
}

CapturedState current_with(std::byte at64, std::byte at96) {
  return CapturedState{
      .state = StateRecord{.blocks = {WatchedBlock{.lba = 64, .crc = crc64(image_of(at64))},
                                      WatchedBlock{.lba = 96, .crc = crc64(image_of(at96))}},
                           .recorded_blocks = std::nullopt,
                           .is_applicable = true},
      .unreadable = {}};
}

OverwriteRecord overwrite_of(Lba lba, std::byte fill) {
  return OverwriteRecord{.images = {OverwriteImage{.lba = lba, .bytes = image_of(fill)}}};
}

StateRecord recorded(std::optional<std::uint64_t> blocks) {
  return StateRecord{.blocks = {}, .recorded_blocks = blocks, .is_applicable = true};
}

CapturedState current_recorded(std::optional<std::uint64_t> blocks) {
  return CapturedState{.state = recorded(blocks), .unreadable = {}};
}

// TU-102-01
TEST(DiscStateTest, WatchesTheIntegrityBlockAndTheBitmapBlocks) {
  const DiscStateSource source{
      .integrity_lba = 64, .bitmaps = {{300, 40}, {360, 2}}, .recorded_blocks = std::nullopt};
  EXPECT_EQ(watched_ecc_blocks(source), (std::vector<Lba>{64, 288, 320, 352}));
}

// TU-102-02
TEST(DiscStateTest, CapturesTheCrcOfEachWatchedBlock) {
  std::vector<std::byte> image(kImageBlocks * kLogicalBlockSize);
  std::fill(image.begin() + std::ptrdiff_t{64} * kLogicalBlockSize,
            image.begin() + std::ptrdiff_t{96} * kLogicalBlockSize, std::byte{5});
  ImageOpticalDevice device(image);
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("capture");
  const CapturedState captured = capture_disc_state(
      session,
      DiscStateSource{
          .integrity_lba = 64, .bitmaps = {}, .recorded_blocks = std::optional<std::uint64_t>{7}});
  ASSERT_EQ(captured.state.blocks.size(), 1U);
  EXPECT_EQ(captured.state.blocks[0].crc, crc64(image_of(std::byte{5})));
  EXPECT_EQ(captured.state.recorded_blocks, std::optional<std::uint64_t>{7});
  EXPECT_TRUE(captured.unreadable.empty());
}

// TU-102-03
TEST(DiscStateTest, ReportsAWatchedBlockThatCannotBeRead) {
  ImageOpticalDevice device(std::vector<std::byte>(kImageBlocks * kLogicalBlockSize));
  device.inject_read_error(64, SenseData{3, 0x11, 0});
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("capture");
  const CapturedState captured = capture_disc_state(
      session,
      DiscStateSource{.integrity_lba = 64, .bitmaps = {}, .recorded_blocks = std::nullopt});
  EXPECT_TRUE(captured.state.blocks.empty());
  EXPECT_EQ(captured.unreadable, std::vector<Lba>{64});
}

// TU-102-04
TEST(DiscStateTest, ReplacesTheCrcOfAWatchedBlockWithItsImage) {
  const std::vector<std::byte> image = image_of(std::byte{9});
  const std::vector<EccImage> images{EccImage{.lba = 96, .bytes = image},
                                     EccImage{.lba = 512, .bytes = image}};
  const StateRecord next = with_images(base_state(), images);
  EXPECT_EQ(next.blocks[0].crc, base_state().blocks[0].crc);
  EXPECT_EQ(next.blocks[1].crc, crc64(image_of(std::byte{9})));
  EXPECT_EQ(next.blocks.size(), 2U);
}

// TU-102-05
TEST(DiscStateTest, AcceptsAnUnchangedDisc) {
  EXPECT_TRUE(check_disc_state(base_state(), {}, current_with(std::byte{1}, std::byte{2})).empty());
}

// TU-102-06
TEST(DiscStateTest, RejectsAChangedBlock) {
  EXPECT_EQ(check_disc_state(base_state(), {}, current_with(std::byte{1}, std::byte{7})).size(),
            1U);
}

// TU-102-07
TEST(DiscStateTest, AcceptsABlockThatTheTailOverwrote) {
  const std::vector<DiscRecord> tail{DiscRecord{overwrite_of(96, std::byte{7})}};
  EXPECT_TRUE(
      check_disc_state(base_state(), tail, current_with(std::byte{1}, std::byte{7})).empty());
}

// TU-102-08
TEST(DiscStateTest, AcceptsAnUnreadableBlockOfTheLastImage) {
  const std::vector<DiscRecord> tail{DiscRecord{overwrite_of(64, std::byte{7})},
                                     DiscRecord{overwrite_of(96, std::byte{8})}};
  CapturedState current = current_with(std::byte{7}, std::byte{2});
  current.state.blocks.pop_back();
  current.unreadable = {96};
  EXPECT_TRUE(check_disc_state(base_state(), tail, current).empty());
}

// TU-102-09
TEST(DiscStateTest, AcceptsAnUnreadableBlockOfAnEarlierOverwrite) {
  const std::vector<DiscRecord> tail{DiscRecord{overwrite_of(96, std::byte{8})},
                                     DiscRecord{overwrite_of(64, std::byte{7})}};
  CapturedState current = current_with(std::byte{7}, std::byte{2});
  current.state.blocks.pop_back();
  current.unreadable = {96};
  EXPECT_TRUE(check_disc_state(base_state(), tail, current).empty());
}

// TU-102-11
TEST(DiscStateTest, AcceptsManyMoreRecordedBlocks) {
  EXPECT_TRUE(check_disc_state(recorded(1000), {}, current_recorded(5000)).empty());
}

// TU-102-12
TEST(DiscStateTest, AcceptsTheSameRecordedBlocks) {
  EXPECT_TRUE(check_disc_state(recorded(1000), {}, current_recorded(1000)).empty());
}

// TU-102-13
TEST(DiscStateTest, RejectsFewerRecordedBlocks) {
  EXPECT_EQ(check_disc_state(recorded(1000), {}, current_recorded(999)).size(), 1U);
}

// TU-102-14
TEST(DiscStateTest, RejectsRecordedBlocksThatTheBaseDoesNotHave) {
  EXPECT_EQ(check_disc_state(recorded(std::nullopt), {}, current_recorded(5)).size(), 1U);
}

// TU-102-15
TEST(DiscStateTest, RejectsMissingRecordedBlocks) {
  EXPECT_EQ(check_disc_state(recorded(5), {}, current_recorded(std::nullopt)).size(), 1U);
}

// TU-102-16
TEST(DiscStateTest, IgnoresAStateRecordInTheTail) {
  const std::vector<DiscRecord> tail{DiscRecord{recorded(9)}};
  EXPECT_TRUE(check_disc_state(recorded(5), tail, current_recorded(5)).empty());
}

// TU-102-17
TEST(DiscStateTest, RejectsAnUnreadableBlockThatNoOverwriteHas) {
  const std::vector<DiscRecord> tail{DiscRecord{overwrite_of(64, std::byte{7})}};
  CapturedState current = current_with(std::byte{7}, std::byte{2});
  current.state.blocks.pop_back();
  current.unreadable = {96};
  EXPECT_EQ(check_disc_state(base_state(), tail, current).size(), 1U);
}

// TU-102-18
TEST(DiscStateTest, IgnoresAnAppendNoticeLeftByAnEarlierVersion) {
  const std::vector<DiscRecord> tail{DiscRecord{AppendNotice{.first = 1000, .blocks = 64}}};
  EXPECT_TRUE(check_disc_state(recorded(1000), tail, current_recorded(1000)).empty());
}

// TU-102-19
TEST(DiscStateTest, IgnoresCandidatesInTheTail) {
  const std::vector<DiscRecord> tail{
      DiscRecord{CandidateRecord{.added = {.physical = {{1, 2}}, .metadata = {}}}}};
  EXPECT_TRUE(check_disc_state(recorded(1000), tail, current_recorded(1000)).empty());
}

// TU-102-20
TEST(DiscStateTest, CapturesTheMediumBehindARecoveredBlock) {
  ImageOpticalDevice device(std::vector<std::byte>(kImageBlocks * kLogicalBlockSize));
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("capture");
  session.recovered().put(64, image_of(std::byte{9}));

  const CapturedState captured =
      capture_blocks(session, std::vector<Lba>{64}, std::optional<std::uint64_t>{});

  ASSERT_EQ(captured.state.blocks.size(), 1U);
  EXPECT_EQ(captured.state.blocks[0].crc, crc64(image_of(std::byte{0})));
}

}  // namespace
}  // namespace rurifs
