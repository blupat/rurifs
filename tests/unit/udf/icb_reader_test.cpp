#include "rurifs/udf/icb_reader.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "rurifs/common/types.hpp"

namespace rurifs {
namespace {

using std::chrono::days;
using std::chrono::hours;
using std::chrono::microseconds;
using std::chrono::minutes;
using std::chrono::seconds;
using std::chrono::sys_days;

constexpr std::uint16_t kTypeUtc = 0x0000;
constexpr std::uint16_t kTypeLocal = 0x1000;
constexpr std::uint16_t kTypeAgreement = 0x2000;

// TimeZone（12 ビットの 2 の補数）と Type を TypeAndTimezone へ詰める。
std::uint16_t type_and_timezone(std::uint16_t type, int minutes) {
  return static_cast<std::uint16_t>(type | (static_cast<unsigned>(minutes) & 0x0FFFU));
}

Timestamp stamp_of(std::uint16_t type_and_zone, std::int16_t year, std::uint8_t month,
                   std::uint8_t day, std::uint8_t hour, std::uint8_t minute, std::uint8_t second) {
  return Timestamp{.type_and_timezone = type_and_zone,
                   .year = year,
                   .month = month,
                   .day = day,
                   .hour = hour,
                   .minute = minute,
                   .second = second};
}

FileTime utc(int year, unsigned month, unsigned day, int hour, int minute, int second) {
  const sys_days date{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}};
  return FileTime{date} + hours{hour} + minutes{minute} + seconds{second};
}

// TU-57-01
TEST(IcbReaderTest, SubtractsTheRecordedOffsetFromLocalTime) {
  const Timestamp stamp = stamp_of(0x121C, 2026, 9, 26, 18, 10, 19);

  EXPECT_EQ(to_time_point(stamp), utc(2026, 9, 26, 9, 10, 19));
}

// TU-57-02
TEST(IcbReaderTest, AddsANegativeOffset) {
  const Timestamp stamp = stamp_of(type_and_timezone(kTypeLocal, -300), 2026, 9, 26, 10, 0, 0);

  EXPECT_EQ(to_time_point(stamp), utc(2026, 9, 26, 15, 0, 0));
}

// TU-57-03
TEST(IcbReaderTest, TreatsAnUnspecifiedOffsetAsUtc) {
  const Timestamp stamp = stamp_of(type_and_timezone(kTypeLocal, -2047), 2026, 9, 26, 10, 0, 0);

  EXPECT_EQ(to_time_point(stamp), utc(2026, 9, 26, 10, 0, 0));
}

// TU-57-04
TEST(IcbReaderTest, IgnoresTheOffsetOfTypeZero) {
  const Timestamp stamp = stamp_of(type_and_timezone(kTypeUtc, 540), 2026, 9, 26, 10, 0, 0);

  EXPECT_EQ(to_time_point(stamp), utc(2026, 9, 26, 10, 0, 0));
}

// TU-57-05
TEST(IcbReaderTest, IgnoresTheOffsetOfTypeTwo) {
  const Timestamp stamp = stamp_of(type_and_timezone(kTypeAgreement, 540), 2026, 9, 26, 10, 0, 0);

  EXPECT_EQ(to_time_point(stamp), utc(2026, 9, 26, 10, 0, 0));
}

// TU-57-06
TEST(IcbReaderTest, TreatsAnOutOfRangeOffsetAsUtc) {
  for (const int offset : {1441, -1441}) {
    const Timestamp stamp = stamp_of(type_and_timezone(kTypeLocal, offset), 2026, 9, 26, 10, 0, 0);

    EXPECT_EQ(to_time_point(stamp), utc(2026, 9, 26, 10, 0, 0)) << offset;
  }
}

// TU-57-07
TEST(IcbReaderTest, AppliesOffsetsAtTheEndsOfTheRange) {
  const Timestamp ahead = stamp_of(type_and_timezone(kTypeLocal, 1440), 2026, 9, 26, 10, 0, 0);
  const Timestamp behind = stamp_of(type_and_timezone(kTypeLocal, -1440), 2026, 9, 26, 10, 0, 0);

  EXPECT_EQ(to_time_point(ahead), utc(2026, 9, 25, 10, 0, 0));
  EXPECT_EQ(to_time_point(behind), utc(2026, 9, 27, 10, 0, 0));
}

// TU-57-08
TEST(IcbReaderTest, CarriesTheDateAcrossMidnight) {
  const Timestamp previous_day = stamp_of(type_and_timezone(kTypeLocal, 540), 2026, 9, 27, 3, 0, 0);
  const Timestamp next_day = stamp_of(type_and_timezone(kTypeLocal, -300), 2026, 9, 26, 22, 0, 0);

  EXPECT_EQ(to_time_point(previous_day), utc(2026, 9, 26, 18, 0, 0));
  EXPECT_EQ(to_time_point(next_day), utc(2026, 9, 27, 3, 0, 0));
}

// TU-57-09
TEST(IcbReaderTest, KeepsTheSubsecondPartDownToMicroseconds) {
  Timestamp stamp = stamp_of(0x121C, 2026, 9, 26, 18, 10, 19);
  stamp.centiseconds = 1;
  stamp.hundreds_of_microseconds = 32;
  stamp.microseconds = 85;

  EXPECT_EQ(to_time_point(stamp), utc(2026, 9, 26, 9, 10, 19) + microseconds{13285});
}

// TU-57-10
TEST(IcbReaderTest, DropsTheSubsecondPartWhenAFieldIsOutOfRange) {
  const Timestamp base = stamp_of(kTypeLocal, 2026, 9, 26, 10, 0, 0);
  Timestamp centi = base;
  centi.centiseconds = 100;
  centi.hundreds_of_microseconds = 1;
  centi.microseconds = 1;
  Timestamp hundreds = base;
  hundreds.centiseconds = 1;
  hundreds.hundreds_of_microseconds = 100;
  hundreds.microseconds = 1;
  Timestamp micro = base;
  micro.centiseconds = 1;
  micro.hundreds_of_microseconds = 1;
  micro.microseconds = 100;

  EXPECT_EQ(to_time_point(centi), utc(2026, 9, 26, 10, 0, 0));
  EXPECT_EQ(to_time_point(hundreds), utc(2026, 9, 26, 10, 0, 0));
  EXPECT_EQ(to_time_point(micro), utc(2026, 9, 26, 10, 0, 0));
}

// TU-57-11
TEST(IcbReaderTest, ReportsAnOutOfRangeOffset) {
  for (const int offset : {1441, -1441}) {
    const Timestamp stamp = stamp_of(type_and_timezone(kTypeLocal, offset), 2026, 9, 26, 10, 0, 0);

    EXPECT_TRUE(has_out_of_range_timezone(stamp)) << offset;
  }
}

// TU-57-12
TEST(IcbReaderTest, DoesNotReportOffsetsWithinTheRangeOrUnspecified) {
  for (const int offset : {1440, -1440, 0, -2047}) {
    const Timestamp stamp = stamp_of(type_and_timezone(kTypeLocal, offset), 2026, 9, 26, 10, 0, 0);

    EXPECT_FALSE(has_out_of_range_timezone(stamp)) << offset;
  }
}

// TU-57-13
TEST(IcbReaderTest, DoesNotReportOffsetsOfOtherTypes) {
  for (const std::uint16_t type : {kTypeUtc, kTypeAgreement}) {
    const Timestamp stamp = stamp_of(type_and_timezone(type, 1441), 2026, 9, 26, 10, 0, 0);

    EXPECT_FALSE(has_out_of_range_timezone(stamp)) << type;
  }
}

// TU-57-14
TEST(IcbReaderTest, CarriesAMonthOutsideTheYearIntoTheNeighbouringYear) {
  const Timestamp zero = stamp_of(kTypeLocal, 2026, 0, 15, 10, 0, 0);
  const Timestamp thirteen = stamp_of(kTypeLocal, 2026, 13, 15, 10, 0, 0);

  EXPECT_EQ(to_time_point(zero), utc(2025, 12, 15, 10, 0, 0));
  EXPECT_EQ(to_time_point(thirteen), utc(2027, 1, 15, 10, 0, 0));
  EXPECT_EQ(to_time_point(stamp_of(kTypeLocal, 0, 0, 15, 10, 0, 0)), utc(-1, 12, 15, 10, 0, 0));
  EXPECT_EQ(to_time_point(stamp_of(kTypeLocal, -401, 3, 1, 0, 0, 0)), utc(-401, 3, 1, 0, 0, 0));
}

// TU-57-15
TEST(IcbReaderTest, CarriesOverflowingDayAndClockFieldsIntoTheNextUnit) {
  const Timestamp day = stamp_of(kTypeLocal, 2026, 1, 32, 10, 0, 0);
  const Timestamp clock = stamp_of(kTypeLocal, 2026, 9, 26, 24, 60, 60);

  EXPECT_EQ(to_time_point(day), utc(2026, 2, 1, 10, 0, 0));
  EXPECT_EQ(to_time_point(clock), utc(2026, 9, 27, 1, 1, 0));
}

// TU-57-16
TEST(IcbReaderTest, ConvertsTheExtremesOfEveryFieldWithoutOverflow) {
  const Timestamp earliest = stamp_of(type_and_timezone(kTypeLocal, 1440), -32768, 0, 0, 0, 0, 0);
  const Timestamp latest =
      stamp_of(type_and_timezone(kTypeLocal, -1440), 32767, 255, 255, 255, 255, 255);

  EXPECT_LT(to_time_point(earliest), to_time_point(latest));
  EXPECT_LT(to_time_point(earliest), FileTime{});
  EXPECT_GT(to_time_point(latest), FileTime{});
}

// TU-57-17
TEST(IcbReaderTest, AcceptsFieldsAtTheEndsOfTheirRanges) {
  EXPECT_FALSE(has_out_of_range_fields(stamp_of(kTypeLocal, 1, 1, 1, 0, 0, 0)));
  EXPECT_FALSE(has_out_of_range_fields(stamp_of(kTypeLocal, 9999, 12, 31, 23, 59, 59)));
}

// TU-57-18
TEST(IcbReaderTest, ReportsEachFieldOutsideItsRange) {
  const Timestamp base = stamp_of(kTypeLocal, 2026, 9, 26, 10, 0, 0);
  const auto with = [&base](auto change) {
    Timestamp stamp = base;
    change(stamp);
    return has_out_of_range_fields(stamp);
  };

  EXPECT_TRUE(with([](Timestamp& s) { s.year = 0; }));
  EXPECT_TRUE(with([](Timestamp& s) { s.year = 10000; }));
  EXPECT_TRUE(with([](Timestamp& s) { s.month = 0; }));
  EXPECT_TRUE(with([](Timestamp& s) { s.month = 13; }));
  EXPECT_TRUE(with([](Timestamp& s) { s.day = 0; }));
  EXPECT_TRUE(with([](Timestamp& s) { s.day = 32; }));
  EXPECT_TRUE(with([](Timestamp& s) { s.hour = 24; }));
  EXPECT_TRUE(with([](Timestamp& s) { s.minute = 60; }));
  EXPECT_TRUE(with([](Timestamp& s) { s.second = 60; }));
}

// TU-57-19
TEST(IcbReaderTest, AllowsALeapSecondOnlyForTypeTwo) {
  EXPECT_FALSE(has_out_of_range_fields(stamp_of(kTypeAgreement, 2026, 9, 26, 10, 0, 60)));
  EXPECT_TRUE(has_out_of_range_fields(stamp_of(kTypeAgreement, 2026, 9, 26, 10, 0, 61)));
}

// TU-57-20
TEST(IcbReaderTest, DoesNotJudgeTheSubsecondFields) {
  Timestamp stamp = stamp_of(kTypeLocal, 2026, 9, 26, 10, 0, 0);
  stamp.centiseconds = 100;

  EXPECT_FALSE(has_out_of_range_fields(stamp));
}

FileTime utc_time(int year, unsigned month, unsigned day, std::chrono::microseconds clock) {
  return FileTime{std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} /
                                        std::chrono::day{day}}} +
         clock;
}

// TU-57-21
TEST(IcbReaderTest, ConvertsAPointIntoALocalTimestamp) {
  // Given
  const FileTime point = utc_time(2026, 11, 23,
                                  std::chrono::hours{8} + std::chrono::minutes{30} +
                                      std::chrono::seconds{15} + std::chrono::microseconds{123456});

  // When
  const Timestamp stamp = to_timestamp(point, 540);

  // Then
  EXPECT_EQ(stamp.type_and_timezone, 0x1000U | 540U);
  EXPECT_EQ(stamp.year, 2026);
  EXPECT_EQ(stamp.month, 11U);
  EXPECT_EQ(stamp.day, 23U);
  EXPECT_EQ(stamp.hour, 17U);
  EXPECT_EQ(stamp.minute, 30U);
  EXPECT_EQ(stamp.second, 15U);
  EXPECT_EQ(stamp.centiseconds, 12U);
  EXPECT_EQ(stamp.hundreds_of_microseconds, 34U);
  EXPECT_EQ(stamp.microseconds, 56U);
}

// TU-57-22
TEST(IcbReaderTest, ConvertsAPointIntoThePreviousDayWithANegativeOffset) {
  // Given
  const FileTime point = utc_time(2026, 1, 1, std::chrono::hours{2});

  // When
  const Timestamp stamp = to_timestamp(point, -300);

  // Then
  EXPECT_EQ(stamp.type_and_timezone, 0x1000U | (0x1000U - 300U));
  EXPECT_EQ(stamp.year, 2025);
  EXPECT_EQ(stamp.month, 12U);
  EXPECT_EQ(stamp.day, 31U);
  EXPECT_EQ(stamp.hour, 21U);
}

// TU-57-23
TEST(IcbReaderTest, ConvertsATimestampBackToThePoint) {
  // Given
  const FileTime point = utc_time(2026, 11, 23,
                                  std::chrono::hours{8} + std::chrono::minutes{30} +
                                      std::chrono::seconds{15} + std::chrono::microseconds{123456});

  // When
  const FileTime back = to_time_point(to_timestamp(point, -90));

  // Then
  EXPECT_EQ(back, point);
}

}  // namespace
}  // namespace rurifs
