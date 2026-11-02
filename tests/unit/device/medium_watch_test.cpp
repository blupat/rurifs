#include "blurayfs/device/medium_watch.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <stop_token>
#include <thread>
#include <utility>

namespace blurayfs {
namespace {

enum class WaitOutcome : std::uint8_t { kPending, kChanged, kStopped };

void wait_into(std::stop_token token, MediumWatch& watch, std::atomic<bool>& started,
               std::atomic<WaitOutcome>& outcome) {
  started.store(true);
  outcome.store(watch.wait_for_change(std::move(token)) ? WaitOutcome::kChanged
                                                        : WaitOutcome::kStopped);
}

WaitOutcome outcome_within(const std::atomic<WaitOutcome>& outcome,
                           std::chrono::milliseconds limit) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (outcome.load() == WaitOutcome::kPending && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{1});
  }
  return outcome.load();
}

// TU-66-01
TEST(MediumWatchTest, StartsWithoutPreventionOrChange) {
  const MediumWatch watch;

  EXPECT_FALSE(watch.is_removal_prevented());
  EXPECT_FALSE(watch.has_changed());
}

// TU-66-02
TEST(MediumWatchTest, FollowsTheRemovalPreventionThatWasSet) {
  MediumWatch watch;

  watch.set_removal_prevented(true);
  EXPECT_TRUE(watch.is_removal_prevented());

  watch.set_removal_prevented(false);
  EXPECT_FALSE(watch.is_removal_prevented());
}

// TU-66-03
TEST(MediumWatchTest, ReportsAChangeWithoutWaitingAfterItWasReported) {
  MediumWatch watch;

  watch.report_change();

  EXPECT_TRUE(watch.has_changed());
  EXPECT_TRUE(watch.wait_for_change(std::stop_token{}));
}

// TU-66-04
TEST(MediumWatchTest, StopsWaitingWithoutAChangeWhenStopIsRequested) {
  MediumWatch watch;
  std::stop_source source;
  source.request_stop();

  EXPECT_FALSE(watch.wait_for_change(source.get_token()));
}

// TU-66-05
TEST(MediumWatchTest, WakesAWaitingThreadWhenAChangeIsReported) {
  // Given
  MediumWatch watch;
  std::atomic<bool> started{false};
  std::atomic<WaitOutcome> outcome{WaitOutcome::kPending};
  const std::jthread waiter(wait_into, std::ref(watch), std::ref(started), std::ref(outcome));
  while (!started.load()) {
    std::this_thread::yield();
  }
  // 待ちに入る前に report_change() を呼ぶと、起こす処理が無くても待たずに通ってしまう。
  std::this_thread::sleep_for(std::chrono::milliseconds{50});

  // When
  watch.report_change();

  // Then
  EXPECT_EQ(outcome_within(outcome, std::chrono::seconds{5}), WaitOutcome::kChanged);
}

// TU-66-06
TEST(MediumWatchTest, StartsWatchingWhenAsked) {
  MediumWatch watch;
  EXPECT_FALSE(watch.is_watching());

  watch.start_watching();

  EXPECT_TRUE(watch.is_watching());
}

}  // namespace
}  // namespace blurayfs
