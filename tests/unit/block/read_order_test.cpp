#include "blurayfs/block/read_order.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

namespace blurayfs {
namespace {

void hold_turn(ReadOrder& order, std::atomic<bool>& taken, const std::atomic<bool>& release) {
  const ReadOrder::Turn turn = order.begin();
  taken.store(true);
  while (!release.load()) {
    std::this_thread::yield();
  }
}

void wait_until(const std::atomic<bool>& flag) {
  while (!flag.load()) {
    std::this_thread::yield();
  }
}

// TU-58-01
TEST(ReadOrderTest, TheOnlyTurnDoesNotWait) {
  ReadOrder order;
  ReadOrder::Turn turn = order.begin();

  turn.wait();

  EXPECT_EQ(order.active(), 1U);
}

// TU-58-02
TEST(ReadOrderTest, ALaterTurnWaitsUntilTheEarlierOneFinishes) {
  ReadOrder order;
  std::atomic<bool> first_taken{false};
  std::atomic<bool> release_first{false};
  std::thread first(hold_turn, std::ref(order), std::ref(first_taken), std::cref(release_first));
  wait_until(first_taken);

  std::atomic<bool> second_passed{false};
  std::thread second([&order, &second_passed] {
    ReadOrder::Turn turn = order.begin();
    turn.wait();
    second_passed.store(true);
  });
  while (order.active() < 2U) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds{20});
  EXPECT_FALSE(second_passed.load());

  release_first.store(true);
  first.join();
  second.join();

  EXPECT_TRUE(second_passed.load());
  EXPECT_EQ(order.active(), 0U);
}

// TU-58-03
TEST(ReadOrderTest, ATurnThatFinishedEarlyDoesNotBlockAnEarlierOne) {
  ReadOrder order;
  std::atomic<bool> first_taken{false};
  std::atomic<bool> release_first{false};
  std::thread first(hold_turn, std::ref(order), std::ref(first_taken), std::cref(release_first));
  wait_until(first_taken);

  std::atomic<bool> second_passed{false};
  std::atomic<bool> second_taken{false};
  std::atomic<bool> third_done{false};
  std::thread second([&order, &second_passed, &second_taken, &third_done] {
    ReadOrder::Turn turn = order.begin();
    second_taken.store(true);
    wait_until(third_done);
    turn.wait();
    second_passed.store(true);
  });
  wait_until(second_taken);
  {
    const ReadOrder::Turn third = order.begin();
  }
  third_done.store(true);
  std::this_thread::sleep_for(std::chrono::milliseconds{20});
  EXPECT_FALSE(second_passed.load());

  release_first.store(true);
  first.join();
  second.join();

  EXPECT_TRUE(second_passed.load());
}

// TU-58-04
TEST(ReadOrderTest, CountsTheTurnsThatHaveNotFinished) {
  ReadOrder order;
  const ReadOrder::Turn kept = order.begin();
  {
    const ReadOrder::Turn finished = order.begin();
    EXPECT_EQ(order.active(), 2U);
  }

  EXPECT_EQ(order.active(), 1U);
}

}  // namespace
}  // namespace blurayfs
