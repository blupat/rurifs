#include "rurifs/device/sense_data.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "rurifs/device/optical_device.hpp"

namespace rurifs {
namespace {

std::vector<std::byte> make_fixed_sense(std::uint8_t response_code, std::uint8_t sense_key,
                                        std::uint8_t asc, std::uint8_t ascq) {
  std::vector<std::byte> buffer(18, std::byte{0});
  buffer[0] = std::byte{response_code};
  buffer[2] = std::byte{sense_key};
  buffer[7] = std::byte{10};  // additional sense length
  buffer[12] = std::byte{asc};
  buffer[13] = std::byte{ascq};
  return buffer;
}

// TU-07-01
TEST(SenseDataTest, UnitAttentionIsRecognisedByKeyAlone) {
  const SenseData sense{kSenseKeyUnitAttention, 0x28, 0x00};
  EXPECT_TRUE(is_unit_attention(sense));
  EXPECT_FALSE(is_not_ready(sense));
  EXPECT_FALSE(is_blank_check(sense));
  EXPECT_FALSE(is_no_medium(sense));
}

// TU-07-02
TEST(SenseDataTest, NotReadyWithMediumNotPresentIsNoMedium) {
  const SenseData sense{kSenseKeyNotReady, kAscMediumNotPresent, 0x00};
  EXPECT_TRUE(is_not_ready(sense));
  EXPECT_TRUE(is_no_medium(sense));
}

// TU-07-03
TEST(SenseDataTest, NotReadyWithOtherAscIsNotNoMedium) {
  const SenseData sense{kSenseKeyNotReady, 0x04, 0x01};
  EXPECT_TRUE(is_not_ready(sense));
  EXPECT_FALSE(is_no_medium(sense));
}

// TU-07-04
TEST(SenseDataTest, BlankCheckIsRecognised) {
  const SenseData sense{kSenseKeyBlankCheck, 0x00, 0x00};
  EXPECT_TRUE(is_blank_check(sense));
}

// TU-07-07
TEST(SenseDataTest, NoSenseSatisfiesNoPredicate) {
  const SenseData sense{kSenseKeyNoSense, 0x00, 0x00};
  EXPECT_FALSE(is_unit_attention(sense));
  EXPECT_FALSE(is_not_ready(sense));
  EXPECT_FALSE(is_blank_check(sense));
  EXPECT_FALSE(is_no_medium(sense));
  EXPECT_FALSE(is_unreadable_block(sense));
  EXPECT_FALSE(is_medium_change(sense));
  EXPECT_FALSE(is_power_on_or_reset(sense));
}

// TU-07-08
TEST(ParseSenseTest, ExtractsKeyAscAndAscqFromFixedFormat) {
  const std::vector<std::byte> buffer = make_fixed_sense(0x70, kSenseKeyMediumError, 0x11, 0x04);

  const auto sense = parse_sense(buffer);
  ASSERT_TRUE(sense.has_value());
  EXPECT_EQ(sense->sense_key, kSenseKeyMediumError);
  EXPECT_EQ(sense->asc, 0x11U);
  EXPECT_EQ(sense->ascq, 0x04U);
}

// Deferred Error (71h) も固定形式として解釈する。
// TU-07-12
TEST(ParseSenseTest, AcceptsDeferredResponseCode) {
  const std::vector<std::byte> buffer = make_fixed_sense(0x71, kSenseKeyUnitAttention, 0x28, 0x00);

  const auto sense = parse_sense(buffer);
  ASSERT_TRUE(sense.has_value());
  EXPECT_EQ(sense->sense_key, kSenseKeyUnitAttention);
}

// TU-07-34
TEST(ParseSenseTest, DoesNotMarkACurrentErrorAsDeferred) {
  // Given
  const std::vector<std::byte> buffer = make_fixed_sense(0x70, kSenseKeyMediumError, 0x0C, 0x00);

  // When
  const std::optional<SenseData> sense = parse_sense(buffer);

  // Then
  ASSERT_TRUE(sense.has_value());
  EXPECT_FALSE(sense->is_deferred);
}

// TU-07-35
TEST(ParseSenseTest, MarksADeferredError) {
  // Given
  const std::vector<std::byte> buffer = make_fixed_sense(0x71, kSenseKeyMediumError, 0x0C, 0x00);

  // When
  const std::optional<SenseData> sense = parse_sense(buffer);

  // Then
  ASSERT_TRUE(sense.has_value());
  EXPECT_TRUE(sense->is_deferred);
}

// 上位ビット (VALID) と Sense Key 上位 4 bit を落とす。
// TU-07-13
TEST(ParseSenseTest, MasksValidBitAndUpperSenseKeyBits) {
  const std::vector<std::byte> buffer =
      make_fixed_sense(0xF0, static_cast<std::uint8_t>(0xE0U | kSenseKeyBlankCheck), 0x00, 0x00);

  const auto sense = parse_sense(buffer);
  ASSERT_TRUE(sense.has_value());
  EXPECT_EQ(sense->sense_key, kSenseKeyBlankCheck);
}

// TU-07-09
TEST(ParseSenseTest, RejectsBufferShorterThanFixedFormat) {
  const std::array<std::byte, 13> buffer{};
  EXPECT_FALSE(parse_sense(buffer).has_value());
}

// 14 バイトちょうどは解釈できる。
// TU-07-14
TEST(ParseSenseTest, AcceptsExactlyFourteenBytes) {
  std::array<std::byte, 14> buffer{};
  buffer[0] = std::byte{0x70};
  buffer[2] = std::byte{kSenseKeyNotReady};
  buffer[12] = std::byte{kAscMediumNotPresent};

  const auto sense = parse_sense(buffer);
  ASSERT_TRUE(sense.has_value());
  EXPECT_TRUE(is_no_medium(*sense));
}

// TU-07-10
TEST(ParseSenseTest, RejectsDescriptorFormat) {
  const std::vector<std::byte> buffer = make_fixed_sense(0x72, kSenseKeyMediumError, 0x11, 0x00);
  EXPECT_FALSE(parse_sense(buffer).has_value());
}

// TU-07-11
TEST(SenseDataTest, OnlyMediumErrorsOfASingleBlockAreUnreadableBlocks) {
  EXPECT_TRUE(is_unreadable_block(SenseData{kSenseKeyMediumError, kAscUnrecoveredReadError, 0x05}));
  EXPECT_TRUE(is_unreadable_block(SenseData{kSenseKeyMediumError, kAscPositioningError, 0x01}));
  EXPECT_FALSE(is_unreadable_block(SenseData{kSenseKeyMediumError, 0x31, 0x00}));
  EXPECT_FALSE(is_unreadable_block(SenseData{0x4, kAscUnrecoveredReadError, 0x00}));
}

// TU-07-24
TEST(SenseDataTest, NotReadyToReadyChangeIsAMediumChange) {
  const SenseData sense{kSenseKeyUnitAttention, kAscNotReadyToReadyChange, 0x00};
  EXPECT_TRUE(is_medium_change(sense));
  EXPECT_FALSE(is_power_on_or_reset(sense));
}

// TU-07-25
TEST(SenseDataTest, PowerOnOrResetIsNotAMediumChange) {
  const SenseData sense{kSenseKeyUnitAttention, kAscPowerOnOrReset, 0x00};
  EXPECT_TRUE(is_power_on_or_reset(sense));
  EXPECT_FALSE(is_medium_change(sense));
}

// TU-07-15
TEST(SenseDataTest, MediumNotPresentWithTheTrayOpenIsTrayOpenAndNoMedium) {
  const SenseData sense{kSenseKeyNotReady, kAscMediumNotPresent, kAscqTrayOpen};
  EXPECT_TRUE(is_tray_open(sense));
  EXPECT_TRUE(is_no_medium(sense));
}

// TU-07-16
TEST(SenseDataTest, MediumNotPresentWithTheTrayClosedIsNotTrayOpen) {
  EXPECT_FALSE(is_tray_open(SenseData{kSenseKeyNotReady, kAscMediumNotPresent, 0x01}));
}

// TU-07-17
TEST(SenseDataTest, CauseNotReportableAndInitializingCommandRequiredNeedAStart) {
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscLogicalUnitNotReady, 0x00}),
            NotReadyReason::kStartRequired);
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscLogicalUnitNotReady, 0x02}),
            NotReadyReason::kStartRequired);
}

// TU-07-18
TEST(SenseDataTest, InProcessOfBecomingReadyIsBecomingReady) {
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscLogicalUnitNotReady, 0x01}),
            NotReadyReason::kBecomingReady);
}

// TU-07-19
TEST(SenseDataTest, OperationInProgressAndNotSelfConfiguredAreBusy) {
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscLogicalUnitNotReady, 0x07}),
            NotReadyReason::kBusy);
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscNotSelfConfigured, 0x00}),
            NotReadyReason::kBusy);
}

// TU-07-20
TEST(SenseDataTest, MediumNotPresentWithoutTheTrayOpenIsNoMedium) {
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscMediumNotPresent, 0x00}),
            NotReadyReason::kNoMedium);
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscMediumNotPresent, 0x01}),
            NotReadyReason::kNoMedium);
}

// TU-07-21
TEST(SenseDataTest, MediumNotPresentWithTheTrayOpenIsTrayOpenReason) {
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscMediumNotPresent, kAscqTrayOpen}),
            NotReadyReason::kTrayOpen);
}

// TU-07-22
TEST(SenseDataTest, OtherNotReadySensesAreOther) {
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscLogicalUnitNotReady, 0x04}),
            NotReadyReason::kOther);
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscLogicalUnitNotReady, 0x08}),
            NotReadyReason::kOther);
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, kAscNotSelfConfigured, 0x01}),
            NotReadyReason::kOther);
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyNotReady, 0x30, 0x00}), NotReadyReason::kOther);
}

// TU-07-23
TEST(SenseDataTest, SensesOtherThanNotReadyHaveNoNotReadyReason) {
  EXPECT_EQ(not_ready_reason(SenseData{kSenseKeyMediumError, kAscLogicalUnitNotReady, 0x01}),
            NotReadyReason::kOther);
}

// TU-07-26
TEST(SenseDataTest, FormatInProgressIsRecognised) {
  EXPECT_TRUE(is_format_in_progress(
      SenseData{kSenseKeyNotReady, kAscLogicalUnitNotReady, kAscqFormatInProgress}));
}

// TU-07-27
TEST(SenseDataTest, FormatInProgressNeedsNotReady) {
  EXPECT_FALSE(is_format_in_progress(
      SenseData{kSenseKeyNoSense, kAscLogicalUnitNotReady, kAscqFormatInProgress}));
}

// TU-07-28
TEST(SenseDataTest, FormatInProgressNeedsLogicalUnitNotReady) {
  EXPECT_FALSE(is_format_in_progress(
      SenseData{kSenseKeyNotReady, kAscMediumNotPresent, kAscqFormatInProgress}));
}

// TU-07-29
TEST(SenseDataTest, FormatInProgressNeedsTheFormatAscq) {
  EXPECT_FALSE(is_format_in_progress(
      SenseData{kSenseKeyNotReady, kAscLogicalUnitNotReady, kAscqBecomingReady}));
}

std::vector<std::byte> fixed_sense_with_progress(std::uint8_t sense_key_specific) {
  std::vector<std::byte> buffer(kRequestSenseDataSize, std::byte{0});
  buffer[0] = std::byte{0x70};
  buffer[15] = std::byte{sense_key_specific};
  buffer[16] = std::byte{0x80};
  buffer[17] = std::byte{0x00};
  return buffer;
}

// TU-07-30
TEST(ParseSenseTest, ReadsTheProgressIndicationWhenSksvIsSet) {
  EXPECT_EQ(parse_progress_indication(fixed_sense_with_progress(0x80)),
            std::optional<std::uint16_t>{0x8000});
}

// TU-07-31
TEST(ParseSenseTest, IgnoresTheProgressIndicationWhenSksvIsClear) {
  EXPECT_FALSE(parse_progress_indication(fixed_sense_with_progress(0x00)).has_value());
}

// TU-07-32
TEST(ParseSenseTest, IgnoresTheProgressIndicationOfAShortSense) {
  std::vector<std::byte> buffer = fixed_sense_with_progress(0x80);
  buffer.resize(kRequestSenseDataSize - 1);
  EXPECT_FALSE(parse_progress_indication(buffer).has_value());
}

// TU-07-33
TEST(SenseDataTest, RecognisesAMediumFormatCorrupted) {
  EXPECT_TRUE(
      is_medium_format_corrupted(SenseData{kSenseKeyMediumError, kAscFormatCorrupted, 0x00}));
  EXPECT_FALSE(
      is_medium_format_corrupted(SenseData{kSenseKeyNotReady, kAscMediumNotPresent, 0x00}));
}

}  // namespace
}  // namespace rurifs
