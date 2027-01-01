#include "rurifs/virtual_disc/drive_formatter.hpp"

#include <gtest/gtest.h>

#include <optional>

#include "rurifs/common/error.hpp"
#include "rurifs/device/sense_data.hpp"

namespace rurifs {
namespace {

// TU-70-01
TEST(DriveFormatterTest, IsIdleBeforeStarting) {
  // Given
  DriveFormatter formatter;

  // When
  const FormatPoll poll = formatter.poll();

  // Then
  EXPECT_FALSE(formatter.in_progress());
  EXPECT_EQ(poll.state, FormatPoll::State::kIdle);
}

// TU-70-02
TEST(DriveFormatterTest, IsInProgressAfterStarting) {
  // Given
  DriveFormatter formatter;

  // When
  formatter.start(2, std::nullopt);

  // Then
  EXPECT_TRUE(formatter.in_progress());
}

// TU-70-03
TEST(DriveFormatterTest, ReportsProgressAndThenCompletes) {
  // Given
  DriveFormatter formatter;
  formatter.start(2, std::nullopt);

  // When
  const FormatPoll first = formatter.poll();
  const FormatPoll second = formatter.poll();
  const FormatPoll third = formatter.poll();

  // Then
  EXPECT_EQ(first.state, FormatPoll::State::kInProgress);
  EXPECT_EQ(first.progress, 0U);
  EXPECT_EQ(second.state, FormatPoll::State::kInProgress);
  EXPECT_EQ(second.progress, 0x8000U);
  EXPECT_EQ(third.state, FormatPoll::State::kCompleted);
  EXPECT_FALSE(formatter.in_progress());
}

// TU-70-04
TEST(DriveFormatterTest, EndsWithTheGivenFailure) {
  // Given
  DriveFormatter formatter;
  formatter.start(1, SenseData{.sense_key = kSenseKeyMediumError,
                               .asc = kAscFormatCorrupted,
                               .ascq = kAscqFormatCommandFailed});

  // When
  const FormatPoll first = formatter.poll();
  const FormatPoll second = formatter.poll();

  // Then
  EXPECT_EQ(first.state, FormatPoll::State::kInProgress);
  EXPECT_EQ(second.state, FormatPoll::State::kFailed);
  EXPECT_EQ(second.failure.sense_key, kSenseKeyMediumError);
  EXPECT_EQ(second.failure.asc, kAscFormatCorrupted);
  EXPECT_EQ(second.failure.ascq, kAscqFormatCommandFailed);
}

// TU-70-05
TEST(DriveFormatterTest, CompletesAtOnceWithZeroPolls) {
  // Given
  DriveFormatter formatter;
  formatter.start(0, std::nullopt);

  // When
  const FormatPoll poll = formatter.poll();

  // Then
  EXPECT_EQ(poll.state, FormatPoll::State::kCompleted);
}

}  // namespace
}  // namespace rurifs
