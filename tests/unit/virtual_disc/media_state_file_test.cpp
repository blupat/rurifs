#include "rurifs/virtual_disc/media_state_file.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

void expect_same_track(const TrackProfile& actual, const TrackProfile& expected) {
  EXPECT_EQ(actual.session, expected.session);
  EXPECT_EQ(actual.start, expected.start);
  EXPECT_EQ(actual.size, expected.size);
  EXPECT_EQ(actual.next_writable_address, expected.next_writable_address);
  EXPECT_EQ(actual.last_recorded_address, expected.last_recorded_address);
  EXPECT_EQ(actual.next_writable_valid, expected.next_writable_valid);
  EXPECT_EQ(actual.last_recorded_valid, expected.last_recorded_valid);
  EXPECT_EQ(actual.free_blocks, expected.free_blocks);
}

void expect_same_media(const MediaProfile& actual, const MediaProfile& expected) {
  EXPECT_EQ(actual.current_profile, expected.current_profile);
  EXPECT_EQ(actual.disc_status, expected.disc_status);
  EXPECT_EQ(actual.last_track, expected.last_track);
  EXPECT_EQ(actual.track_start, expected.track_start);
  EXPECT_EQ(actual.track_size, expected.track_size);
  EXPECT_EQ(actual.next_writable_address, expected.next_writable_address);
  EXPECT_EQ(actual.last_recorded_address, expected.last_recorded_address);
  EXPECT_EQ(actual.next_writable_valid, expected.next_writable_valid);
  EXPECT_EQ(actual.last_recorded_valid, expected.last_recorded_valid);
  EXPECT_EQ(actual.unrecorded_start, expected.unrecorded_start);
  EXPECT_EQ(actual.unrecorded_read, expected.unrecorded_read);
  EXPECT_EQ(actual.unrecorded_from_tracks, expected.unrecorded_from_tracks);
  EXPECT_EQ(actual.pow_feature, expected.pow_feature);
  EXPECT_EQ(actual.last_session_state, expected.last_session_state);
  EXPECT_EQ(actual.capacity_blocks, expected.capacity_blocks);
  EXPECT_EQ(actual.removable_medium_load, expected.removable_medium_load);
  ASSERT_EQ(actual.tracks.size(), expected.tracks.size());
  for (std::size_t index = 0; index < expected.tracks.size(); ++index) {
    expect_same_track(actual.tracks[index], expected.tracks[index]);
  }
}

MediaProfile filled_media() {
  MediaProfile media;
  media.current_profile = 0x0041;
  media.disc_status = 1;
  media.last_track = 2;
  media.track_start = 5;
  media.track_size = 6;
  media.next_writable_address = 7;
  media.last_recorded_address = 8;
  media.next_writable_valid = true;
  media.last_recorded_valid = true;
  media.unrecorded_start = 9;
  media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  media.unrecorded_from_tracks = true;
  media.pow_feature = true;
  media.last_session_state = 1;
  media.capacity_blocks = 12'219'392;
  media.removable_medium_load = false;
  media.tracks = {TrackProfile{.session = 1,
                               .start = 0,
                               .size = 32,
                               .next_writable_address = 0,
                               .last_recorded_address = 31,
                               .next_writable_valid = false,
                               .last_recorded_valid = true,
                               .free_blocks = 0},
                  TrackProfile{.session = 2,
                               .start = 32,
                               .size = 6'000'000'000,
                               .next_writable_address = 64,
                               .last_recorded_address = 0,
                               .next_writable_valid = true,
                               .last_recorded_valid = false,
                               .free_blocks = 5'999'999'968}};
  return media;
}

// 書いた状態の 1 行を置き換えた文字列。行の先頭からキーまでを key で探す。
std::string with_line(const MediaProfile& media, std::string_view key, std::string_view line) {
  std::string text = format_media_state(media);
  const std::size_t start = text.find(std::string{key} + " ");
  const std::size_t end = text.find('\n', start);
  text.replace(start, end - start, line);
  return text;
}

std::string with_track(std::string_view values) {
  MediaProfile media;
  return format_media_state(media) + "track " + std::string{values} + "\n";
}

void expect_device_io(const Result<MediaProfile>& result) {
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-68-01
TEST(MediaStateFileTest, ReadsBackEveryField) {
  // Given
  const MediaProfile media = filled_media();

  // When
  const Result<MediaProfile> result = parse_media_state(format_media_state(media));

  // Then
  const MediaProfile* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  expect_same_media(*parsed, media);
}

// TU-68-02
TEST(MediaStateFileTest, ReadsBackFieldsWithoutValues) {
  // Given
  const MediaProfile media;

  // When
  const Result<MediaProfile> result = parse_media_state(format_media_state(media));

  // Then
  const MediaProfile* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  expect_same_media(*parsed, media);
}

// TU-68-03
TEST(MediaStateFileTest, SkipsBlankAndCommentLines) {
  // Given
  const MediaProfile media = filled_media();
  std::string text = format_media_state(media);
  text.insert(text.find("disc_status"), "\n# comment\n   \n");

  // When
  const Result<MediaProfile> result = parse_media_state(text);

  // Then
  const MediaProfile* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  expect_same_media(*parsed, media);
}

// TU-68-04
TEST(MediaStateFileTest, RejectsAnotherVersion) {
  expect_device_io(
      parse_media_state(with_line(MediaProfile{}, "rurifs-media-state", "rurifs-media-state 2")));
}

// TU-68-05
TEST(MediaStateFileTest, RejectsKeysOutOfOrder) {
  // Given
  std::string text = format_media_state(MediaProfile{});
  const std::size_t disc = text.find("disc_status");
  const std::size_t disc_end = text.find('\n', disc) + 1;
  const std::string disc_line = text.substr(disc, disc_end - disc);
  text.erase(disc, disc_end - disc);
  text.insert(text.find("current_profile"), disc_line);

  // When / Then
  expect_device_io(parse_media_state(text));
}

// TU-68-06
TEST(MediaStateFileTest, RejectsTextThatEndsEarly) {
  // Given
  const std::string text = format_media_state(MediaProfile{});
  const std::size_t end = text.find('\n', text.find("last_session_state")) + 1;

  // When / Then
  expect_device_io(parse_media_state(text.substr(0, end)));
}

// TU-68-07
TEST(MediaStateFileTest, RejectsANumberFieldThatIsNotANumber) {
  expect_device_io(parse_media_state(with_line(MediaProfile{}, "disc_status", "disc_status x")));
}

// TU-68-08
TEST(MediaStateFileTest, RejectsANumberThatDoesNotFitTheField) {
  expect_device_io(
      parse_media_state(with_line(MediaProfile{}, "current_profile", "current_profile 65536")));
}

// TU-68-09
TEST(MediaStateFileTest, RejectsAFlagThatIsNeitherZeroNorOne) {
  expect_device_io(
      parse_media_state(with_line(MediaProfile{}, "next_writable_valid", "next_writable_valid 2")));
}

// TU-68-10
TEST(MediaStateFileTest, RejectsAnUnknownUnrecordedRead) {
  expect_device_io(
      parse_media_state(with_line(MediaProfile{}, "unrecorded_read", "unrecorded_read sometimes")));
}

// TU-68-11
TEST(MediaStateFileTest, RejectsATrackWithSevenValues) {
  expect_device_io(parse_media_state(with_track("1 0 32 0 0 1 0")));
}

// TU-68-12
TEST(MediaStateFileTest, RejectsATrackValueThatIsNotANumber) {
  expect_device_io(parse_media_state(with_track("1 0 x 0 0 1 0 32")));
}

// TU-68-13
TEST(MediaStateFileTest, RejectsALineAfterTheTracksThatIsNotATrack) {
  expect_device_io(parse_media_state(with_track("1 0 32 0 0 1 0 32") + "disc_status 1\n"));
}

// TU-68-14
TEST(MediaStateFileTest, PlacesTheStateFileNextToTheImage) {
  EXPECT_EQ(media_state_path("a/disc.img"), std::filesystem::path{"a/disc.img.media"});
}

// TU-68-15
TEST(MediaStateFileTest, RejectsATrackSessionThatDoesNotFit) {
  expect_device_io(parse_media_state(with_track("65536 0 32 0 0 1 0 32")));
}

// TU-68-16
TEST(MediaStateFileTest, RejectsATrackNwaValidThatIsNotAFlag) {
  expect_device_io(parse_media_state(with_track("1 0 32 0 0 2 0 32")));
}

// TU-68-17
TEST(MediaStateFileTest, RejectsATrackLraValidThatIsNotAFlag) {
  expect_device_io(parse_media_state(with_track("1 0 32 0 0 1 2 32")));
}

// TU-68-18
TEST(MediaStateFileTest, RejectsAnEmptyText) { expect_device_io(parse_media_state("")); }

// TU-68-19
TEST(MediaStateFileTest, RejectsAnOptionalNumberThatIsNotANumber) {
  expect_device_io(
      parse_media_state(with_line(MediaProfile{}, "capacity_blocks", "capacity_blocks x")));
}

// TU-68-20
TEST(MediaStateFileTest, RejectsAnOptionalFlagThatIsNeitherZeroNorOne) {
  expect_device_io(parse_media_state(with_line(MediaProfile{}, "pow_feature", "pow_feature 2")));
}

// TU-68-21
TEST(MediaStateFileTest, RejectsAnEightBitNumberFollowedByOtherCharacters) {
  expect_device_io(parse_media_state(with_line(MediaProfile{}, "disc_status", "disc_status 1x")));
}

// TU-68-21
TEST(MediaStateFileTest, RejectsASixteenBitNumberFollowedByOtherCharacters) {
  expect_device_io(
      parse_media_state(with_line(MediaProfile{}, "current_profile", "current_profile 65x")));
}

// TU-68-21
TEST(MediaStateFileTest, RejectsASixtyFourBitNumberFollowedByOtherCharacters) {
  expect_device_io(parse_media_state(with_line(MediaProfile{}, "track_start", "track_start 0x")));
}

}  // namespace
}  // namespace rurifs
