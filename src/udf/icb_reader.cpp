#include "rurifs/udf/icb_reader.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rurifs {

Result<std::unique_ptr<Descriptor>> read_icb_descriptor(Lba physical_lba,
                                                        std::uint32_t expected_lbn,
                                                        MetadataPrefetcher& prefetcher) {
  const std::array<PhysicalExtent, 1> extent{
      PhysicalExtent{.start_lba = physical_lba, .block_count = 1}};
  const std::vector<Chunk> chunks = prefetcher.plan(extent);
  Result<ChunkStore> store = prefetcher.load(chunks);
  const ChunkStore* store_ptr = store.value_or_null();
  if (store_ptr == nullptr) {
    return *store.error_if_failed();
  }
  const std::span<const std::byte> block_bytes = store_ptr->bytes(physical_lba, 1);
  if (block_bytes.empty()) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = physical_lba,
                 .detail = "ICB location is not recorded"};
  }
  return DescriptorFactory::parse(block_bytes, expected_lbn);
}

namespace {

constexpr unsigned kTypeLocalTime = 1;
constexpr unsigned kTypeAgreement = 2;
constexpr int kTimezoneUnspecified = -2047;
constexpr int kTimezoneLimitMinutes = 1440;
constexpr unsigned kSubsecondFieldLimit = 100;
constexpr std::int64_t kMonthsPerYear = 12;

unsigned type_of(const Timestamp& stamp) noexcept { return stamp.type_and_timezone >> 12U; }

int timezone_minutes_of(const Timestamp& stamp) noexcept {
  constexpr unsigned kTimezoneMask = 0x0FFFU;
  constexpr unsigned kSignBit = 0x0800U;
  constexpr int kTimezoneModulus = 0x1000;
  const unsigned raw = stamp.type_and_timezone & kTimezoneMask;
  if ((raw & kSignBit) != 0U) {
    return static_cast<int>(raw) - kTimezoneModulus;
  }
  return static_cast<int>(raw);
}

bool is_within_timezone_range(int minutes) noexcept {
  return minutes >= -kTimezoneLimitMinutes && minutes <= kTimezoneLimitMinutes;
}

std::chrono::minutes utc_offset_of(const Timestamp& stamp) noexcept {
  if (type_of(stamp) != kTypeLocalTime) {
    return std::chrono::minutes{0};
  }
  const int minutes = timezone_minutes_of(stamp);
  if (!is_within_timezone_range(minutes)) {
    return std::chrono::minutes{0};
  }
  return std::chrono::minutes{minutes};
}

std::chrono::microseconds subsecond_of(const Timestamp& stamp) noexcept {
  if (stamp.centiseconds >= kSubsecondFieldLimit) {
    return std::chrono::microseconds{0};
  }
  if (stamp.hundreds_of_microseconds >= kSubsecondFieldLimit) {
    return std::chrono::microseconds{0};
  }
  if (stamp.microseconds >= kSubsecondFieldLimit) {
    return std::chrono::microseconds{0};
  }
  constexpr int kMicrosecondsPerCentisecond = 10000;
  constexpr int kMicrosecondsPerHundred = 100;
  return std::chrono::microseconds{(stamp.centiseconds * kMicrosecondsPerCentisecond) +
                                   (stamp.hundreds_of_microseconds * kMicrosecondsPerHundred) +
                                   stamp.microseconds};
}

std::int64_t floor_div(std::int64_t value, std::int64_t divisor) noexcept {
  if (value >= 0) {
    return value / divisor;
  }
  return -((-value + divisor - 1) / divisor);
}

std::int64_t days_from_civil(std::int64_t year, std::int64_t month, std::int64_t day) noexcept {
  constexpr std::int64_t kYearsPerEra = 400;
  constexpr std::int64_t kDaysPerEra = 146097;
  constexpr std::int64_t kDaysFromEpochToEra0 = 719468;
  constexpr std::int64_t kFebruary = 2;
  constexpr std::int64_t kDaysPerYear = 365;
  if (month <= kFebruary) {
    --year;
    month += kMonthsPerYear;
  }
  const std::int64_t era = floor_div(year, kYearsPerEra);
  const std::int64_t year_of_era = year - (era * kYearsPerEra);
  const std::int64_t day_of_year = (((153 * (month - 3)) + 2) / 5) + day - 1;
  const std::int64_t day_of_era =
      (year_of_era * kDaysPerYear) + (year_of_era / 4) - (year_of_era / 100) + day_of_year;
  return (era * kDaysPerEra) + day_of_era - kDaysFromEpochToEra0;
}

unsigned max_second_of(const Timestamp& stamp) noexcept {
  constexpr unsigned kLastSecond = 59;
  if (type_of(stamp) == kTypeAgreement) {
    return kLastSecond + 1;
  }
  return kLastSecond;
}

std::string fields_of(const Timestamp& stamp) {
  std::string text = "year=" + std::to_string(stamp.year);
  text += " month=" + std::to_string(stamp.month);
  text += " day=" + std::to_string(stamp.day);
  text += " hour=" + std::to_string(stamp.hour);
  text += " minute=" + std::to_string(stamp.minute);
  text += " second=" + std::to_string(stamp.second);
  return text;
}

}  // namespace

FileTime to_time_point(const Timestamp& stamp) noexcept {
  const std::int64_t months = (std::int64_t{stamp.year} * kMonthsPerYear) + stamp.month - 1;
  const std::int64_t year = floor_div(months, kMonthsPerYear);
  const std::int64_t month = months - (year * kMonthsPerYear) + 1;
  const std::int64_t days = days_from_civil(year, month, 1) + stamp.day - 1;

  FileTime point{std::chrono::days{days}};
  point += std::chrono::hours{stamp.hour};
  point += std::chrono::minutes{stamp.minute};
  point += std::chrono::seconds{stamp.second};
  point += subsecond_of(stamp);
  point -= utc_offset_of(stamp);
  return point;
}

Timestamp to_timestamp(FileTime time, std::int16_t utc_offset_minutes) noexcept {
  constexpr unsigned kTypeShift = 12;
  constexpr unsigned kTimezoneMask = 0x0FFFU;
  constexpr std::int64_t kMicrosecondsPerCentisecond = 10000;
  constexpr std::int64_t kMicrosecondsPerHundred = 100;
  const FileTime local = time + std::chrono::minutes{utc_offset_minutes};
  const std::chrono::sys_days day = std::chrono::floor<std::chrono::days>(local);
  const std::chrono::year_month_day date{day};
  const std::chrono::hh_mm_ss<std::chrono::microseconds> clock{local - day};
  const std::int64_t micros = clock.subseconds().count();
  return Timestamp{.type_and_timezone = static_cast<std::uint16_t>(
                       (kTypeLocalTime << kTypeShift) |
                       (static_cast<unsigned>(utc_offset_minutes) & kTimezoneMask)),
                   .year = static_cast<std::int16_t>(static_cast<int>(date.year())),
                   .month = static_cast<std::uint8_t>(static_cast<unsigned>(date.month())),
                   .day = static_cast<std::uint8_t>(static_cast<unsigned>(date.day())),
                   .hour = static_cast<std::uint8_t>(clock.hours().count()),
                   .minute = static_cast<std::uint8_t>(clock.minutes().count()),
                   .second = static_cast<std::uint8_t>(clock.seconds().count()),
                   .centiseconds = static_cast<std::uint8_t>(micros / kMicrosecondsPerCentisecond),
                   .hundreds_of_microseconds = static_cast<std::uint8_t>(
                       (micros % kMicrosecondsPerCentisecond) / kMicrosecondsPerHundred),
                   .microseconds = static_cast<std::uint8_t>(micros % kMicrosecondsPerHundred)};
}

bool has_out_of_range_timezone(const Timestamp& stamp) noexcept {
  if (type_of(stamp) != kTypeLocalTime) {
    return false;
  }
  const int minutes = timezone_minutes_of(stamp);
  if (minutes == kTimezoneUnspecified) {
    return false;
  }
  return !is_within_timezone_range(minutes);
}

bool has_out_of_range_fields(const Timestamp& stamp) noexcept {
  constexpr int kLastYear = 9999;
  constexpr unsigned kLastMonth = 12;
  constexpr unsigned kLastDay = 31;
  constexpr unsigned kLastHour = 23;
  constexpr unsigned kLastMinute = 59;
  if (stamp.year < 1 || stamp.year > kLastYear) {
    return true;
  }
  if (stamp.month < 1 || stamp.month > kLastMonth) {
    return true;
  }
  if (stamp.day < 1 || stamp.day > kLastDay) {
    return true;
  }
  if (stamp.hour > kLastHour || stamp.minute > kLastMinute) {
    return true;
  }
  return stamp.second > max_second_of(stamp);
}

void collect_timestamp_issues(std::vector<TimestampIssue>& found, std::string_view field,
                              const Timestamp& stamp) {
  if (has_out_of_range_timezone(stamp)) {
    found.push_back(TimestampIssue{
        .field = field, .description = "time zone=" + std::to_string(timezone_minutes_of(stamp))});
  }
  if (has_out_of_range_fields(stamp)) {
    found.push_back(TimestampIssue{.field = field, .description = fields_of(stamp)});
  }
}

std::optional<CommonIcbFields> icb_fields_of(const Descriptor& descriptor) {
  const auto* extended_entry = dynamic_cast<const ExtendedFileEntry*>(&descriptor);
  if (extended_entry != nullptr) {
    CommonIcbFields fields = common_fields_of(*extended_entry);
    fields.times.create = to_time_point(extended_entry->creation_time);
    fields.times.create_invalid = has_out_of_range_fields(extended_entry->creation_time);
    collect_timestamp_issues(fields.timestamp_issues, "creation", extended_entry->creation_time);
    // Named Stream 用ディレクトリの有無だけを記録する (P0 は辿らない)。
    fields.has_named_streams = extended_entry->stream_directory_icb.logical_block_number != 0 ||
                               extended_entry->stream_directory_icb.partition_reference_number != 0;
    return fields;
  }
  const auto* file_entry = dynamic_cast<const FileEntry*>(&descriptor);
  if (file_entry != nullptr) {
    return common_fields_of(*file_entry);
  }
  return std::nullopt;
}

}  // namespace rurifs
