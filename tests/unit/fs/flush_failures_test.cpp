#include "rurifs/fs/flush_failures.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <map>
#include <optional>
#include <set>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/flush_plan.hpp"

namespace rurifs {
namespace {

using Clock = FlushFailures::Clock;

constexpr std::chrono::seconds kWait{300};
constexpr Ino kFirst = 10;
constexpr Ino kSecond = 11;

Clock::time_point at(int seconds) { return Clock::time_point{} + std::chrono::seconds{seconds}; }

// TU-116-01
TEST(FlushFailuresTest, RetriesAtOnceAfterTheFirstWriteFailure) {
  FlushFailures failures(kWait);

  failures.on_write_failure(FlushTrigger::kInterval);

  EXPECT_EQ(failures.retry(), FlushTrigger::kInterval);
  EXPECT_FALSE(failures.refuses_changes());
  EXPECT_FALSE(failures.refuses_waiting());
}

// TU-116-02
TEST(FlushFailuresTest, RefusesChangesAfterTheSecondWriteFailure) {
  // Given
  FlushFailures failures(kWait);
  failures.on_write_failure(FlushTrigger::kInterval);

  // When
  failures.on_write_failure(FlushTrigger::kInterval);

  // Then
  EXPECT_TRUE(failures.refuses_changes());
  EXPECT_TRUE(failures.refuses_waiting());
  EXPECT_TRUE(failures.has_failed());
  EXPECT_EQ(failures.retry(), std::nullopt);
  EXPECT_EQ(failures.retry_after(), std::nullopt);
  EXPECT_FALSE(failures.may_flush(at(100000)));
}

// TU-116-03
TEST(FlushFailuresTest, CountsFromOneAgainAfterRecording) {
  // Given
  FlushFailures failures(kWait);
  failures.on_write_failure(FlushTrigger::kInterval);
  failures.on_recorded();

  // When
  failures.on_write_failure(FlushTrigger::kDirtyLimit);

  // Then
  EXPECT_FALSE(failures.refuses_changes());
  EXPECT_EQ(failures.retry(), FlushTrigger::kDirtyLimit);
}

// TU-116-04
TEST(FlushFailuresTest, WaitsForTheIntervalWithoutSpace) {
  FlushFailures failures(kWait);

  failures.on_no_space(at(0));

  EXPECT_FALSE(failures.may_flush(at(299)));
  EXPECT_TRUE(failures.may_flush(at(300)));
  EXPECT_EQ(failures.retry_after(), at(300));
  EXPECT_FALSE(failures.refuses_changes());
  EXPECT_FALSE(failures.refuses_waiting());
}

// TU-116-05
TEST(FlushFailuresTest, RefusesOnlyWaitingWritesWhileMetadataIsUnreadable) {
  // Given
  FlushFailures failures(kWait);

  // When
  failures.on_unreadable_metadata(at(0));

  // Then
  EXPECT_TRUE(failures.refuses_waiting());
  EXPECT_FALSE(failures.refuses_changes());
  EXPECT_FALSE(failures.may_flush(at(299)));
  failures.on_recorded();
  EXPECT_FALSE(failures.refuses_waiting());
  EXPECT_TRUE(failures.may_flush(at(0)));
}

// TU-116-06
TEST(FlushFailuresTest, StaysFailedUntilEveryFailedFileIsRecorded) {
  // Given
  FlushFailures failures(kWait);
  failures.add_failed(std::array{kFirst, kSecond}, at(10));

  // When
  failures.settle({{kSecond, at(5)}});
  const bool is_failed_with_one_left = failures.has_failed();
  failures.settle({});

  // Then
  EXPECT_TRUE(is_failed_with_one_left);
  EXPECT_FALSE(failures.has_failed());
}

// TU-116-07
TEST(FlushFailuresTest, IgnoresChangesMadeAfterTheFailure) {
  // Given
  FlushFailures failures(kWait);
  failures.add_failed(std::array{kFirst}, at(10));

  // When
  failures.settle({{kFirst, at(11)}});

  // Then
  EXPECT_FALSE(failures.has_failed());
}

// TU-116-08
TEST(FlushFailuresTest, KeepsRefusingAfterGivingUp) {
  // Given
  FlushFailures failures(kWait);
  failures.give_up();

  // When
  failures.on_recorded();
  failures.on_no_space(at(0));
  failures.settle({});

  // Then
  EXPECT_TRUE(failures.refuses_changes());
  EXPECT_TRUE(failures.has_failed());
  EXPECT_FALSE(failures.may_flush(at(100000)));
}

// TU-116-09
TEST(FlushFailuresTest, PostponesEachFileUntilItsTime) {
  // Given
  FlushFailures failures(kWait);

  // When
  failures.postpone(kSecond, at(100));
  failures.postpone(kFirst, at(0));

  // Then
  EXPECT_FALSE(failures.expire_postponed(at(299)));
  EXPECT_EQ(failures.postponed(), (std::set<Ino>{kFirst, kSecond}));
  EXPECT_EQ(failures.next_postponed(), at(300));
  EXPECT_TRUE(failures.expire_postponed(at(300)));
  EXPECT_EQ(failures.postponed(), std::set<Ino>{kSecond});
  EXPECT_EQ(failures.next_postponed(), at(400));
  EXPECT_TRUE(failures.expire_postponed(at(400)));
  EXPECT_TRUE(failures.postponed().empty());
  EXPECT_EQ(failures.next_postponed(), std::nullopt);
}

// TU-116-10
TEST(FlushFailuresTest, RetriesOnlyOnce) {
  // Given
  FlushFailures failures(kWait);
  failures.on_write_failure(FlushTrigger::kInterval);

  // When
  failures.begin_round();

  // Then
  EXPECT_EQ(failures.retry(), std::nullopt);
}

// TU-116-11
TEST(FlushFailuresTest, RefusesWaitingWritesWhilePostponedDataIsOverTheLimit) {
  // Given
  FlushFailures failures(kWait);

  // When
  failures.set_postponed_over_limit(true);

  // Then
  EXPECT_TRUE(failures.refuses_waiting());
  failures.set_postponed_over_limit(false);
  EXPECT_FALSE(failures.refuses_waiting());
}

// TU-116-12
TEST(FlushFailuresTest, ForgetsAPostponedFileWithoutUnrecordedChanges) {
  // Given
  FlushFailures failures(kWait);
  failures.postpone(kFirst, at(0));

  // When
  failures.settle({});

  // Then
  EXPECT_TRUE(failures.postponed().empty());
}

}  // namespace
}  // namespace rurifs
