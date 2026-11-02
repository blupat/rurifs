#include "blurayfs/fs/read_ahead.hpp"

#include <gtest/gtest.h>

#include <cstdint>

namespace blurayfs {
namespace {

constexpr std::uint64_t kRequest = std::uint64_t{128} * 1024;
constexpr std::uint64_t kInitial = ReadAhead::kInitialWindow;
constexpr std::uint64_t kMax = ReadAhead::kMaxWindow;

// TU-59-01
TEST(ReadAheadTest, DoesNotReadAheadOnTheFirstRead) {
  ReadAhead ahead;

  const ReadAheadRange range = ahead.on_read(0, kRequest);

  EXPECT_EQ(range.length, 0U);
}

// TU-59-02
TEST(ReadAheadTest, StartsWithTheInitialWindowAfterTheSecondSequentialRead) {
  ReadAhead ahead;
  static_cast<void>(ahead.on_read(0, kRequest));

  const ReadAheadRange range = ahead.on_read(kRequest, kRequest);

  EXPECT_EQ(range.offset, 2 * kRequest);
  EXPECT_EQ(range.length, kInitial);
}

// TU-59-03
TEST(ReadAheadTest, DoublesTheWindowUpToTheMaximum) {
  ReadAhead ahead;
  std::uint64_t offset = 0;
  std::uint64_t largest = 0;
  for (int index = 0; index < 64; ++index) {
    const ReadAheadRange range = ahead.on_read(offset, kRequest);
    if (range.length > largest) {
      EXPECT_TRUE(largest == 0 || range.length == largest * 2) << range.length;
      largest = range.length;
    }
    offset += kRequest;
  }

  EXPECT_EQ(largest, kMax);
}

// TU-59-04
TEST(ReadAheadTest, DoesNotReadAheadWhileMoreThanHalfOfTheWindowRemains) {
  ReadAhead ahead;
  std::uint64_t offset = 0;
  ReadAheadRange last{};
  while (last.length != kMax) {
    last = ahead.on_read(offset, kRequest);
    offset += kRequest;
  }

  const ReadAheadRange range = ahead.on_read(offset, kRequest);

  EXPECT_EQ(range.length, 0U);
}

// TU-59-05
TEST(ReadAheadTest, ContinuesFromTheEndOfTheReadAheadWhenHalfOrLessRemains) {
  ReadAhead ahead;
  std::uint64_t offset = 0;
  ReadAheadRange last{};
  while (last.length != kMax) {
    last = ahead.on_read(offset, kRequest);
    offset += kRequest;
  }
  const std::uint64_t ahead_until = last.offset + last.length;

  const ReadAheadRange range = ahead.on_read(ahead_until - (kMax / 2) - kRequest, kRequest);

  EXPECT_EQ(range.offset, ahead_until);
  EXPECT_EQ(range.length, kMax);
}

// TU-59-06
TEST(ReadAheadTest, StartsOverAfterAFarJumpInEitherDirection) {
  const std::uint64_t base = std::uint64_t{64} * 1024 * 1024;
  for (const std::uint64_t target : {base + kRequest + kMax + 1, base + kRequest - kMax - 1}) {
    ReadAhead ahead;
    static_cast<void>(ahead.on_read(base, kRequest));
    static_cast<void>(ahead.on_read(base + kRequest, kRequest));

    const ReadAheadRange jumped = ahead.on_read(target + kRequest, kRequest);
    const ReadAheadRange resumed = ahead.on_read(target + (2 * kRequest), kRequest);

    EXPECT_EQ(jumped.length, 0U) << target;
    EXPECT_EQ(resumed.length, kInitial) << target;
  }
}

// TU-59-07
TEST(ReadAheadTest, TreatsANearbyReadAsSequential) {
  ReadAhead ahead;
  static_cast<void>(ahead.on_read(0, kRequest));

  const ReadAheadRange range = ahead.on_read(kRequest + kMax, kRequest);

  EXPECT_EQ(range.length, kInitial);
}

// TU-59-08
TEST(ReadAheadTest, IgnoresAnEmptyRead) {
  ReadAhead ahead;
  static_cast<void>(ahead.on_read(0, kRequest));

  const ReadAheadRange empty = ahead.on_read(kRequest, 0);
  const ReadAheadRange next = ahead.on_read(kRequest, kRequest);

  EXPECT_EQ(empty.length, 0U);
  EXPECT_EQ(next.length, kInitial);
}

// TU-59-09
TEST(ReadAheadTest, WaitsWhileMoreThanHalfOfTheCurrentWindowRemainsDuringGrowth) {
  ReadAhead ahead;
  static_cast<void>(ahead.on_read(0, kRequest));
  const ReadAheadRange first = ahead.on_read(kRequest, kRequest);

  const ReadAheadRange range = ahead.on_read(first.offset, kRequest / 2);

  EXPECT_EQ(first.length, kInitial);
  EXPECT_EQ(range.length, 0U);
}

// TU-59-10
TEST(ReadAheadTest, KeepsTheWindowWhenARequestArrivesSlightlyBehind) {
  ReadAhead ahead;
  static_cast<void>(ahead.on_read(0, kRequest));
  static_cast<void>(ahead.on_read(kRequest, kRequest));

  const ReadAheadRange back = ahead.on_read(0, kRequest);
  const ReadAheadRange next = ahead.on_read(2 * kRequest, kRequest);

  EXPECT_EQ(back.length, 0U);
  EXPECT_EQ(next.offset, (2 * kRequest) + kInitial);
  EXPECT_EQ(next.length, 2 * kInitial);
}

}  // namespace
}  // namespace blurayfs
