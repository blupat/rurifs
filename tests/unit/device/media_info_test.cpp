#include "rurifs/device/media_info.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"

namespace rurifs {
namespace {

std::vector<std::byte> make_configuration(std::uint16_t profile) {
  std::vector<std::byte> response(kConfigurationHeaderSize, std::byte{0});
  response[6] = static_cast<std::byte>(profile >> 8U);
  response[7] = static_cast<std::byte>(profile & 0xFFU);
  return response;
}

std::vector<std::byte> make_disc_information(std::uint8_t status_bits, std::uint16_t last_track) {
  std::vector<std::byte> response(34, std::byte{0});
  response[2] = std::byte{status_bits};
  response[6] = static_cast<std::byte>(last_track & 0xFFU);
  response[11] = static_cast<std::byte>(last_track >> 8U);
  return response;
}

void put_be32(std::vector<std::byte>& response, std::size_t offset, std::uint32_t value) {
  response[offset] = static_cast<std::byte>(value >> 24U);
  response[offset + 1] = static_cast<std::byte>((value >> 16U) & 0xFFU);
  response[offset + 2] = static_cast<std::byte>((value >> 8U) & 0xFFU);
  response[offset + 3] = static_cast<std::byte>(value & 0xFFU);
}

std::vector<std::byte> make_track_information(std::uint8_t valid_bits, std::uint32_t track_start,
                                              std::uint32_t track_size, std::uint32_t next_writable,
                                              std::uint32_t last_recorded) {
  std::vector<std::byte> response(kTrackInformationMinSize, std::byte{0});
  response[7] = std::byte{valid_bits};
  put_be32(response, 8, track_start);
  put_be32(response, 12, next_writable);
  put_be32(response, 24, track_size);
  put_be32(response, 28, last_recorded);
  return response;
}

MediaType parse_profile(std::uint16_t profile) {
  const std::vector<std::byte> response = make_configuration(profile);
  const Result<Configuration> parsed = parse_configuration(response);
  const Configuration* value = parsed.value_or_null();
  EXPECT_NE(value, nullptr);
  return value == nullptr ? MediaType::kUnknown : media_type_of(value->current_profile);
}

DiscStatus parse_status(std::uint8_t status_bits) {
  const std::vector<std::byte> response = make_disc_information(status_bits, 1);
  const Result<DiscInformation> parsed = parse_disc_information(response);
  const DiscInformation* value = parsed.value_or_null();
  EXPECT_NE(value, nullptr);
  return value == nullptr ? DiscStatus::kOther : value->status;
}

// TU-24-01
TEST(MediaInfoTest, ProfileBdRomIsRecognised) {
  EXPECT_EQ(parse_profile(0x0040), MediaType::kBdRom);
}

// TU-24-02
TEST(MediaInfoTest, ProfileBdRSequentialIsRecognisedAsBdR) {
  EXPECT_EQ(parse_profile(0x0041), MediaType::kBdR);
}

// TU-24-03
TEST(MediaInfoTest, ProfileBdRRandomIsRecognisedAsBdR) {
  EXPECT_EQ(parse_profile(0x0042), MediaType::kBdR);
}

// TU-24-04
TEST(MediaInfoTest, ProfileBdReIsRecognised) { EXPECT_EQ(parse_profile(0x0043), MediaType::kBdRe); }

// TU-24-05
TEST(MediaInfoTest, UnknownProfileFallsBackToUnknown) {
  EXPECT_EQ(parse_profile(0x0000), MediaType::kUnknown);
}

// TU-24-06
TEST(MediaInfoTest, ShortConfigurationResponseIsDeviceIo) {
  const std::array<std::byte, 7> response{};
  const Result<Configuration> parsed = parse_configuration(response);
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_NE(error->detail.find("GET CONFIGURATION"), std::string::npos);
}

// TU-24-07
TEST(MediaInfoTest, DiscStatusZeroIsEmpty) { EXPECT_EQ(parse_status(0x00), DiscStatus::kEmpty); }

// TU-24-08
TEST(MediaInfoTest, DiscStatusOneIsIncomplete) {
  EXPECT_EQ(parse_status(0x01), DiscStatus::kIncomplete);
}

// TU-24-09
TEST(MediaInfoTest, DiscStatusTwoIsFinalized) {
  EXPECT_EQ(parse_status(0x02), DiscStatus::kFinalized);
}

// TU-24-10
TEST(MediaInfoTest, DiscStatusThreeIsOther) { EXPECT_EQ(parse_status(0x03), DiscStatus::kOther); }

// TU-24-11
TEST(MediaInfoTest, LastTrackNumberCombinesBothBytes) {
  const std::vector<std::byte> response = make_disc_information(0x02, 0x0102);
  const Result<DiscInformation> parsed = parse_disc_information(response);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  EXPECT_EQ(parsed.value_or_null()->last_track, 0x0102);
}

// TU-24-12
TEST(MediaInfoTest, ShortDiscInformationResponseIsDeviceIo) {
  const std::array<std::byte, 11> response{};
  const Result<DiscInformation> parsed = parse_disc_information(response);
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-24-13
TEST(MediaInfoTest, BothAddressValidBitsAreHonoured) {
  const std::vector<std::byte> response = make_track_information(0x03, 100, 200, 300, 400);
  const Result<TrackInformation> parsed = parse_track_information(response);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  EXPECT_TRUE(parsed.value_or_null()->next_writable_valid);
  EXPECT_TRUE(parsed.value_or_null()->last_recorded_valid);
}

// TU-24-14
TEST(MediaInfoTest, ClearedNextWritableValidBitIsReported) {
  const std::vector<std::byte> response = make_track_information(0x02, 100, 200, 300, 400);
  const Result<TrackInformation> parsed = parse_track_information(response);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  EXPECT_FALSE(parsed.value_or_null()->next_writable_valid);
  EXPECT_TRUE(parsed.value_or_null()->last_recorded_valid);
}

// TU-24-15
TEST(MediaInfoTest, ClearedLastRecordedValidBitIsReported) {
  const std::vector<std::byte> response = make_track_information(0x01, 100, 200, 300, 400);
  const Result<TrackInformation> parsed = parse_track_information(response);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  EXPECT_TRUE(parsed.value_or_null()->next_writable_valid);
  EXPECT_FALSE(parsed.value_or_null()->last_recorded_valid);
}

// TU-24-16
TEST(MediaInfoTest, TrackGeometryIsReadFromTheResponse) {
  const std::vector<std::byte> response = make_track_information(0x03, 100, 200, 300, 400);
  const Result<TrackInformation> parsed = parse_track_information(response);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  EXPECT_EQ(parsed.value_or_null()->track_start, 100U);
  EXPECT_EQ(parsed.value_or_null()->track_size, 200U);
  EXPECT_EQ(parsed.value_or_null()->next_writable_address, 300U);
  EXPECT_EQ(parsed.value_or_null()->last_recorded_address, 400U);
}

// TU-24-17
TEST(MediaInfoTest, ShortTrackInformationResponseIsDeviceIo) {
  const std::array<std::byte, 31> response{};
  const Result<TrackInformation> parsed = parse_track_information(response);
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-24-18
TEST(MediaInfoTest, EveryEnumeratorHasADistinctName) {
  const std::array<MediaType, 8> types{
      MediaType::kBdRom, MediaType::kBdR,   MediaType::kBdRe,          MediaType::kCd,
      MediaType::kDvd,   MediaType::kHdDvd, MediaType::kRemovableDisk, MediaType::kUnknown};
  for (std::size_t left = 0; left < types.size(); ++left) {
    EXPECT_FALSE(to_string(types[left]).empty());
    for (std::size_t right = left + 1; right < types.size(); ++right) {
      EXPECT_NE(to_string(types[left]), to_string(types[right]));
    }
  }

  const std::array<DiscStatus, 4> statuses{DiscStatus::kEmpty, DiscStatus::kIncomplete,
                                           DiscStatus::kFinalized, DiscStatus::kOther};
  for (std::size_t left = 0; left < statuses.size(); ++left) {
    EXPECT_FALSE(to_string(statuses[left]).empty());
    for (std::size_t right = left + 1; right < statuses.size(); ++right) {
      EXPECT_NE(to_string(statuses[left]), to_string(statuses[right]));
    }
  }
}

// TU-24-19
TEST(MediaInfoTest, OutOfRangeEnumeratorsFallBackToTheDefaultName) {
  EXPECT_EQ(to_string(static_cast<MediaType>(0xFF)), "unknown");
  EXPECT_EQ(to_string(static_cast<DiscStatus>(0xFF)), "other");
}

// TU-24-31
TEST(MediaInfoTest, UnrecordedAreaIsPossibleOnlyForSequentialRecordingWithoutPseudoOverwrite) {
  EXPECT_TRUE(may_have_unrecorded_area(MediaInfo{.type = MediaType::kBdR,
                                                 .status = DiscStatus::kIncomplete,
                                                 .total_blocks = 1,
                                                 .sequential_without_pow = true}));
  EXPECT_FALSE(may_have_unrecorded_area(
      MediaInfo{.type = MediaType::kBdR, .status = DiscStatus::kIncomplete, .total_blocks = 1}));
  EXPECT_FALSE(may_have_unrecorded_area(
      MediaInfo{.type = MediaType::kBdRe, .status = DiscStatus::kIncomplete, .total_blocks = 1}));
  EXPECT_FALSE(may_have_unrecorded_area(
      MediaInfo{.type = MediaType::kBdRom, .status = DiscStatus::kFinalized, .total_blocks = 1}));
}

std::vector<std::byte> make_feature_response(std::uint16_t code, std::uint8_t flags) {
  std::vector<std::byte> response(kConfigurationHeaderSize + 8, std::byte{0});
  response[kConfigurationHeaderSize] = static_cast<std::byte>((code >> 8U) & 0xFFU);
  response[kConfigurationHeaderSize + 1] = static_cast<std::byte>(code & 0xFFU);
  response[kConfigurationHeaderSize + 2] = std::byte{flags};
  response[kConfigurationHeaderSize + 3] = std::byte{4};
  return response;
}

bool feature_current(std::span<const std::byte> response) {
  const Result<bool> parsed = parse_feature_current(response, kFeatureBdRPseudoOverwrite);
  const bool* value = parsed.value_or_null();
  EXPECT_NE(value, nullptr);
  return value != nullptr && *value;
}

// TU-24-32
TEST(MediaInfoTest, CurrentFeatureDescriptorIsCurrent) {
  EXPECT_TRUE(feature_current(make_feature_response(kFeatureBdRPseudoOverwrite, 0x01)));
}

// TU-24-33
TEST(MediaInfoTest, FeatureIsNotCurrentWithoutAMatchingCurrentDescriptor) {
  EXPECT_FALSE(feature_current(make_feature_response(kFeatureBdRPseudoOverwrite, 0x02)));
  const std::vector<std::byte> header_only(kConfigurationHeaderSize, std::byte{0});
  EXPECT_FALSE(feature_current(header_only));
  EXPECT_FALSE(feature_current(make_feature_response(0x0040, 0x01)));
}

// TU-24-34
TEST(MediaInfoTest, FeatureResponseShorterThanTheHeaderIsDeviceIo) {
  const std::vector<std::byte> response(kConfigurationHeaderSize - 1, std::byte{0});
  const Result<bool> parsed = parse_feature_current(response, kFeatureBdRPseudoOverwrite);
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-24-35
TEST(MediaInfoTest, SessionNumberCombinesTheLeastAndMostSignificantBytes) {
  std::vector<std::byte> full(kTrackInformationResponseSize, std::byte{0});
  full[3] = std::byte{0x02};
  full[33] = std::byte{0x01};
  const Result<TrackInformation> parsed_full = parse_track_information(full);
  ASSERT_NE(parsed_full.value_or_null(), nullptr);
  EXPECT_EQ(parsed_full.value_or_null()->session, 0x0102U);

  std::vector<std::byte> short_response = make_track_information(0x02, 0, 1, 0, 0);
  short_response[3] = std::byte{0x05};
  const Result<TrackInformation> parsed_short = parse_track_information(short_response);
  ASSERT_NE(parsed_short.value_or_null(), nullptr);
  EXPECT_EQ(parsed_short.value_or_null()->session, 0x05U);
}

// TU-24-36
TEST(MediaInfoTest, OnlyACompleteLastSessionIsReportedAsComplete) {
  const auto complete_of = [](std::uint8_t status_bits) {
    const std::vector<std::byte> response = make_disc_information(status_bits, 1);
    const Result<DiscInformation> parsed = parse_disc_information(response);
    return parsed.value_or_null()->last_session_complete;
  };
  // State of Last Session は bit 3-2。Disc Status (bit 1-0) は 01b にしておく。
  EXPECT_TRUE(complete_of(0x0D));
  EXPECT_FALSE(complete_of(0x01));
  EXPECT_FALSE(complete_of(0x05));
  EXPECT_FALSE(complete_of(0x09));
}

std::vector<std::byte> make_removable_medium_response(std::uint16_t code, std::uint8_t flags) {
  std::vector<std::byte> response = make_feature_response(code, 0x01);
  response[kConfigurationHeaderSize + 4] = std::byte{flags};
  return response;
}

bool removable_medium_load(std::span<const std::byte> response) {
  const Result<bool> parsed = parse_removable_medium_load(response);
  const bool* value = parsed.value_or_null();
  EXPECT_NE(value, nullptr);
  return value != nullptr && *value;
}

// TU-24-37
TEST(MediaInfoTest, RemovableMediumDescriptorWithTheLoadBitCanLoad) {
  EXPECT_TRUE(removable_medium_load(make_removable_medium_response(kFeatureRemovableMedium, 0x39)));
}

// TU-24-38
TEST(MediaInfoTest, RemovableMediumDescriptorWithoutTheLoadBitCannotLoad) {
  EXPECT_FALSE(
      removable_medium_load(make_removable_medium_response(kFeatureRemovableMedium, 0x29)));
}

// TU-24-39
TEST(MediaInfoTest, HeaderOnlyResponseCannotLoad) {
  const std::vector<std::byte> header_only(kConfigurationHeaderSize, std::byte{0});
  EXPECT_FALSE(removable_medium_load(header_only));
}

// TU-24-40
TEST(MediaInfoTest, DescriptorOfAnotherFeatureCannotLoad) {
  EXPECT_FALSE(removable_medium_load(make_removable_medium_response(0x0040, 0x10)));
}

// TU-24-41
TEST(MediaInfoTest, RemovableMediumDescriptorCutBeforeItsFlagsCannotLoad) {
  std::vector<std::byte> response = make_removable_medium_response(kFeatureRemovableMedium, 0x10);
  response.resize(kConfigurationHeaderSize + 4);
  EXPECT_FALSE(removable_medium_load(response));
}

// TU-24-42
TEST(MediaInfoTest, RemovableMediumResponseShorterThanTheHeaderIsDeviceIo) {
  const std::vector<std::byte> response(kConfigurationHeaderSize - 1, std::byte{0});
  const Result<bool> parsed = parse_removable_medium_load(response);
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-24-43
TEST(MediaInfoTest, CdProfilesAreRecognisedAsCd) {
  for (const std::uint16_t profile : {0x0008, 0x0009, 0x000A}) {
    EXPECT_EQ(parse_profile(profile), MediaType::kCd) << profile;
  }
}

// TU-24-44
TEST(MediaInfoTest, DvdProfilesAreRecognisedAsDvd) {
  for (const std::uint16_t profile : {0x0010, 0x0011, 0x0012, 0x0013, 0x0014, 0x0015, 0x0016,
                                      0x0017, 0x0018, 0x001A, 0x001B, 0x002A, 0x002B}) {
    EXPECT_EQ(parse_profile(profile), MediaType::kDvd) << profile;
  }
}

// TU-24-45
TEST(MediaInfoTest, HdDvdProfilesAreRecognisedAsHdDvd) {
  for (const std::uint16_t profile : {0x0050, 0x0051, 0x0052, 0x0053, 0x0058, 0x005A}) {
    EXPECT_EQ(parse_profile(profile), MediaType::kHdDvd) << profile;
  }
}

// TU-24-46
TEST(MediaInfoTest, RemovableDiskAndMoProfilesAreRecognisedAsRemovableDisk) {
  for (const std::uint16_t profile : {0x0002, 0x0003, 0x0004, 0x0005}) {
    EXPECT_EQ(parse_profile(profile), MediaType::kRemovableDisk) << profile;
  }
}

// TU-24-47
TEST(MediaInfoTest, ObsoleteLegacyReservedAndNonConformingProfilesAreUnknown) {
  for (const std::uint16_t profile : {0x0001, 0x0020, 0x0044, 0xFFFF}) {
    EXPECT_EQ(parse_profile(profile), MediaType::kUnknown) << profile;
  }
}

// TU-24-48
TEST(MediaInfoTest, NonBluRayMediaAreUnsupported) {
  for (const MediaType type :
       {MediaType::kCd, MediaType::kDvd, MediaType::kHdDvd, MediaType::kRemovableDisk}) {
    EXPECT_TRUE(is_unsupported_media(type)) << to_string(type);
  }
}

// TU-24-49
TEST(MediaInfoTest, BluRayAndUnknownMediaAreNotUnsupported) {
  for (const MediaType type :
       {MediaType::kBdRom, MediaType::kBdR, MediaType::kBdRe, MediaType::kUnknown}) {
    EXPECT_FALSE(is_unsupported_media(type)) << to_string(type);
  }
}

// TU-24-50
TEST(MediaInfoTest, ReadsTheFreeBlocksOfATrack) {
  // Given
  std::vector<std::byte> response(kTrackInformationResponseSize, std::byte{0});
  response[16] = std::byte{0x00};
  response[17] = std::byte{0x73};
  response[18] = std::byte{0x8A};
  response[19] = std::byte{0xE0};

  // When
  const Result<TrackInformation> parsed = parse_track_information(response);

  // Then
  const TrackInformation* track = parsed.value_or_null();
  ASSERT_NE(track, nullptr);
  EXPECT_EQ(track->free_blocks, 0x00738AE0U);
}

std::vector<std::byte> format_capacities(std::uint8_t list_length, std::uint8_t descriptor_type) {
  std::vector<std::byte> response(kFormatCapacitiesResponseSize, std::byte{0});
  response[3] = std::byte{list_length};
  response[4] = std::byte{0x00};
  response[5] = std::byte{0xBA};
  response[6] = std::byte{0x73};
  response[7] = std::byte{0x00};
  response[8] = std::byte{descriptor_type};
  return response;
}

// TU-24-51
TEST(MediaInfoTest, ReadsAnUnformattedCapacityDescriptor) {
  // When
  const Result<FormatCapacity> parsed = parse_format_capacity(format_capacities(8, 0x01));

  // Then
  const FormatCapacity* capacity = parsed.value_or_null();
  ASSERT_NE(capacity, nullptr);
  EXPECT_EQ(capacity->type, CapacityDescriptorType::kUnformatted);
  EXPECT_EQ(capacity->blocks, 12219136U);
}

// TU-24-52
TEST(MediaInfoTest, ReadsAFormattedCapacityDescriptor) {
  const Result<FormatCapacity> parsed = parse_format_capacity(format_capacities(8, 0x02));

  const FormatCapacity* capacity = parsed.value_or_null();
  ASSERT_NE(capacity, nullptr);
  EXPECT_EQ(capacity->type, CapacityDescriptorType::kFormatted);
}

// TU-24-53
TEST(MediaInfoTest, ReadsAnUnknownCapacityDescriptor) {
  const Result<FormatCapacity> parsed = parse_format_capacity(format_capacities(8, 0x03));

  const FormatCapacity* capacity = parsed.value_or_null();
  ASSERT_NE(capacity, nullptr);
  EXPECT_EQ(capacity->type, CapacityDescriptorType::kUnknownCapacity);
}

void expect_device_io(const Result<FormatCapacity>& parsed) {
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-24-54
TEST(MediaInfoTest, RejectsAReservedCapacityDescriptorType) {
  expect_device_io(parse_format_capacity(format_capacities(8, 0x00)));
}

// TU-24-55
TEST(MediaInfoTest, RejectsAShortFormatCapacitiesResponse) {
  std::vector<std::byte> response = format_capacities(8, 0x01);
  response.resize(kFormatCapacitiesResponseSize - 1);
  expect_device_io(parse_format_capacity(response));
}

// TU-24-56
TEST(MediaInfoTest, RejectsAnEmptyCapacityList) {
  expect_device_io(parse_format_capacity(format_capacities(0, 0x01)));
}

std::vector<std::byte> make_streaming_response(std::uint16_t code, std::uint8_t current,
                                               std::uint8_t flags) {
  std::vector<std::byte> response = make_feature_response(code, current);
  response[kConfigurationHeaderSize + 4] = std::byte{flags};
  return response;
}

bool stream_writing(std::span<const std::byte> response) {
  const Result<bool> parsed = parse_stream_writing(response);
  const bool* value = parsed.value_or_null();
  EXPECT_NE(value, nullptr);
  return value != nullptr && *value;
}

// TU-24-57
TEST(MediaInfoTest, StreamWritingIsTrueWhenCurrentAndSwAreSet) {
  EXPECT_TRUE(stream_writing(make_streaming_response(kFeatureRealTimeStreaming, 0x01, 0x01)));
}

// TU-24-58
TEST(MediaInfoTest, StreamWritingIsFalseWithoutSw) {
  EXPECT_FALSE(stream_writing(make_streaming_response(kFeatureRealTimeStreaming, 0x01, 0x00)));
}

// TU-24-59
TEST(MediaInfoTest, StreamWritingIsFalseWhenTheFeatureIsNotCurrent) {
  EXPECT_FALSE(stream_writing(make_streaming_response(kFeatureRealTimeStreaming, 0x00, 0x01)));
}

// TU-24-60
TEST(MediaInfoTest, StreamWritingIsFalseForAHeaderOnlyResponse) {
  const std::vector<std::byte> response(kConfigurationHeaderSize, std::byte{0});
  EXPECT_FALSE(stream_writing(response));
}

// TU-24-61
TEST(MediaInfoTest, StreamWritingIsFalseForAnotherFeature) {
  EXPECT_FALSE(stream_writing(make_streaming_response(kFeatureBdWrite, 0x01, 0x01)));
}

// TU-24-62
TEST(MediaInfoTest, StreamWritingIsFalseWithoutTheFlagsByte) {
  std::vector<std::byte> response = make_streaming_response(kFeatureRealTimeStreaming, 0x01, 0x01);
  response.resize(kConfigurationHeaderSize + kFeatureDescriptorHeaderSize);
  EXPECT_FALSE(stream_writing(response));
}

// TU-24-63
TEST(MediaInfoTest, StreamWritingRejectsAResponseShorterThanTheHeader) {
  const std::vector<std::byte> response(kConfigurationHeaderSize - 1, std::byte{0});
  const Result<bool> parsed = parse_stream_writing(response);
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

bool vnr_writing(std::span<const std::byte> response) {
  const Result<bool> parsed = parse_vnr_writing(response);
  const bool* value = parsed.value_or_null();
  EXPECT_NE(value, nullptr);
  return value != nullptr && *value;
}

// TU-24-64
TEST(MediaInfoTest, VnrWritingIsTrueWhenCurrentAndSvnrAreSet) {
  EXPECT_TRUE(vnr_writing(make_streaming_response(kFeatureBdWrite, 0x01, 0x01)));
}

// TU-24-65
TEST(MediaInfoTest, VnrWritingIsFalseWithoutSvnr) {
  EXPECT_FALSE(vnr_writing(make_streaming_response(kFeatureBdWrite, 0x01, 0x00)));
}

// TU-24-66
TEST(MediaInfoTest, VnrWritingIsFalseWhenTheFeatureIsNotCurrent) {
  EXPECT_FALSE(vnr_writing(make_streaming_response(kFeatureBdWrite, 0x00, 0x01)));
}

// TU-24-67
TEST(MediaInfoTest, VnrWritingIsFalseForAnotherFeature) {
  EXPECT_FALSE(vnr_writing(make_streaming_response(kFeatureRealTimeStreaming, 0x01, 0x01)));
}

// TU-24-68
TEST(MediaInfoTest, VnrWritingIsFalseWithoutTheFlagsByte) {
  std::vector<std::byte> response = make_streaming_response(kFeatureBdWrite, 0x01, 0x01);
  response.resize(kConfigurationHeaderSize + kFeatureDescriptorHeaderSize);
  EXPECT_FALSE(vnr_writing(response));
}

// TU-24-69
TEST(MediaInfoTest, VnrWritingRejectsAResponseShorterThanTheHeader) {
  const std::vector<std::byte> response(kConfigurationHeaderSize - 1, std::byte{0});
  const Result<bool> parsed = parse_vnr_writing(response);
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

}  // namespace
}  // namespace rurifs
