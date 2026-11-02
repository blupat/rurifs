#include "blurayfs/common/logger.hpp"

#include <gtest/gtest.h>
#include <syslog.h>

#include <array>
#include <cstddef>
#include <memory>
#include <set>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace blurayfs {
namespace {

constexpr std::array kAllLevels = {LogLevel::kError, LogLevel::kWarn, LogLevel::kInfo,
                                   LogLevel::kDebug, LogLevel::kTrace};

bool is_ascii_text(std::string_view text) {
  for (const char character : text) {
    const auto value = static_cast<unsigned char>(character);
    if (value == '\n') {
      continue;
    }
    if (value < 0x20U) {
      return false;
    }
    if (value > 0x7EU) {
      return false;
    }
  }
  return true;
}

MemorySink& make_logger_with_sink(Logger& logger, std::size_t capacity) {
  auto sink = std::make_unique<MemorySink>(capacity);
  MemorySink& reference = *sink;
  logger.add_sink(std::move(sink));
  return reference;
}

// TU-03-01
TEST(LoggerTest, DefaultLevelEnablesError) {
  const Logger logger;
  EXPECT_TRUE(logger.enabled(LogLevel::kError));
  EXPECT_TRUE(logger.enabled(LogLevel::kWarn));
  EXPECT_TRUE(logger.enabled(LogLevel::kInfo));
  EXPECT_FALSE(logger.enabled(LogLevel::kDebug));
}

// TU-03-02
TEST(LoggerTest, WarnLevelDisablesLessSevereLevels) {
  Logger logger;
  logger.set_level(LogLevel::kWarn);
  EXPECT_FALSE(logger.enabled(LogLevel::kInfo));
  EXPECT_FALSE(logger.enabled(LogLevel::kDebug));
  EXPECT_FALSE(logger.enabled(LogLevel::kTrace));
  EXPECT_TRUE(logger.enabled(LogLevel::kError));
  EXPECT_TRUE(logger.enabled(LogLevel::kWarn));
}

// TU-03-03
TEST(LoggerTest, TraceLevelEnablesEveryLevel) {
  Logger logger;
  logger.set_level(LogLevel::kTrace);
  for (const LogLevel level : kAllLevels) {
    EXPECT_TRUE(logger.enabled(level)) << to_string(level);
  }
}

// TU-03-04
TEST(LoggerTest, LogDeliversMessageToSink) {
  Logger logger;
  MemorySink& sink = make_logger_with_sink(logger, 4);

  logger.log(LogLevel::kError, std::source_location::current(), "boom");

  ASSERT_EQ(sink.records().size(), 1U);
  EXPECT_NE(sink.records().front().find("boom"), std::string::npos) << sink.records().front();
  EXPECT_NE(sink.records().front().find("ERROR"), std::string::npos) << sink.records().front();
}

// TU-03-05
TEST(LoggerTest, LogDeliversToEverySink) {
  Logger logger;
  MemorySink& first = make_logger_with_sink(logger, 4);
  MemorySink& second = make_logger_with_sink(logger, 4);

  logger.log(LogLevel::kError, std::source_location::current(), "fanout");

  ASSERT_EQ(first.records().size(), 1U);
  ASSERT_EQ(second.records().size(), 1U);
  EXPECT_NE(first.records().front().find("fanout"), std::string::npos);
  EXPECT_NE(second.records().front().find("fanout"), std::string::npos);
}

// TU-03-06
TEST(LoggerTest, LogDropsMessageBelowConfiguredLevel) {
  Logger logger;
  MemorySink& sink = make_logger_with_sink(logger, 4);
  logger.set_level(LogLevel::kWarn);

  logger.log(LogLevel::kDebug, std::source_location::current(), "x");

  EXPECT_TRUE(sink.records().empty());
}

// TU-03-07
TEST(MemorySinkTest, DropsOldestRecordWhenCapacityIsReached) {
  MemorySink sink(2);
  sink.write(LogLevel::kInfo, "first");
  sink.write(LogLevel::kInfo, "second");
  sink.write(LogLevel::kInfo, "third");

  ASSERT_EQ(sink.records().size(), 2U);
  EXPECT_NE(sink.records().front().find("second"), std::string::npos);
  EXPECT_NE(sink.records().back().find("third"), std::string::npos);
}

// TU-03-19
TEST(MemorySinkTest, ZeroCapacityKeepsNothing) {
  MemorySink sink(0);
  sink.write(LogLevel::kInfo, "dropped");
  EXPECT_TRUE(sink.records().empty());
}

// TU-03-08
TEST(MemorySinkTest, StoredMessagesAreAscii) {
  MemorySink sink(8);
  for (const LogLevel level : kAllLevels) {
    sink.write(level, "message body");
  }

  ASSERT_EQ(sink.records().size(), kAllLevels.size());
  for (const std::string& record : sink.records()) {
    EXPECT_TRUE(is_ascii_text(record)) << record;
  }
}

// TU-03-09
TEST(StderrSinkTest, WritesLevelNameAndMessageToStandardError) {
  testing::internal::CaptureStderr();
  StderrSink sink;
  sink.write(LogLevel::kError, "msg");
  const std::string captured = testing::internal::GetCapturedStderr();

  EXPECT_NE(captured.find("ERROR"), std::string::npos) << captured;
  EXPECT_NE(captured.find("msg"), std::string::npos) << captured;
  EXPECT_EQ(captured.back(), '\n');
}

// TU-03-10
TEST(LoggerTest, LogWithoutSinkDoesNothing) {
  Logger logger;
  logger.log(LogLevel::kError, std::source_location::current(), "no sink");
  SUCCEED();
}

// TU-03-11
TEST(LoggerTest, RecordCarriesCallerFileAndLine) {
  Logger logger;
  MemorySink& sink = make_logger_with_sink(logger, 4);

  const std::source_location location = std::source_location::current();
  logger.log(LogLevel::kError, location, "located");

  ASSERT_EQ(sink.records().size(), 1U);
  const std::string& record = sink.records().front();
  EXPECT_NE(record.find("logger_test.cpp"), std::string::npos) << record;
  EXPECT_NE(record.find(":" + std::to_string(location.line())), std::string::npos) << record;
}

// TU-03-12
TEST(LogLevelTest, ToStringReturnsDistinctNonEmptyAsciiNames) {
  std::set<std::string_view> names;
  for (const LogLevel level : kAllLevels) {
    const std::string_view name = to_string(level);
    EXPECT_FALSE(name.empty());
    EXPECT_TRUE(is_ascii_text(name)) << name;
    EXPECT_TRUE(names.insert(name).second) << "duplicated name: " << name;
  }
  EXPECT_EQ(names.size(), kAllLevels.size());
}

// LogLevel の基底型は std::uint8_t なので、任意の 8 bit 値が有効な値である。
// TU-03-13
TEST(LogLevelTest, ToStringReturnsFallbackForUnlistedValue) {
  EXPECT_EQ(to_string(static_cast<LogLevel>(0xFFU)), "UNKNOWN");
}

// TU-03-14
TEST(LoggerTest, RecordDropsDirectoryPartOfSourceFile) {
  Logger logger;
  MemorySink& sink = make_logger_with_sink(logger, 4);

  logger.log(LogLevel::kError, std::source_location::current(), "basename");

  ASSERT_EQ(sink.records().size(), 1U);
  const std::string& record = sink.records().front();
  // "ERROR <file>:<line> basename" の <file> 部分に区切り文字が残らないこと。
  const std::size_t file_begin = record.find(' ') + 1;
  const std::size_t file_end = record.find(':', file_begin);
  ASSERT_NE(file_end, std::string::npos) << record;
  const std::string file_part = record.substr(file_begin, file_end - file_begin);
  EXPECT_EQ(file_part.find('/'), std::string::npos) << record;
  EXPECT_FALSE(file_part.empty()) << record;
}

// SyslogSink の書き手は関数ポインタのため、記録先を関数の外に置く。
struct SyslogRecord {
  int priority;
  std::string line;
};

std::vector<SyslogRecord>& syslog_records() {
  static std::vector<SyslogRecord> records;
  return records;
}

void record_syslog(int priority, const char* line) {
  syslog_records().push_back(SyslogRecord{.priority = priority, .line = line});
}

// TU-03-15
TEST(SyslogSinkTest, MapsEachLevelToItsPriority) {
  syslog_records().clear();
  SyslogSink sink(&record_syslog);
  for (const LogLevel level : kAllLevels) {
    sink.write(level, "body");
  }

  const std::array expected = {LOG_ERR, LOG_WARNING, LOG_INFO, LOG_DEBUG, LOG_DEBUG};
  ASSERT_EQ(syslog_records().size(), expected.size());
  for (std::size_t index = 0; index < expected.size(); ++index) {
    EXPECT_EQ(syslog_records()[index].priority, expected[index]);
    EXPECT_EQ(syslog_records()[index].line, std::string{to_string(kAllLevels[index])} + " body");
  }
}

// TU-03-16
TEST(SyslogSinkTest, DefaultWriterReturns) {
  SyslogSink::to_syslog(LOG_DEBUG, "blurayfs unit test");
  SUCCEED();
}

// TU-03-17
TEST(MakeDefaultSinkTest, ChoosesStderrOnlyInForeground) {
  const std::unique_ptr<Sink> foreground = make_default_sink(true);
  const std::unique_ptr<Sink> background = make_default_sink(false);
  EXPECT_NE(dynamic_cast<StderrSink*>(foreground.get()), nullptr);
  EXPECT_NE(dynamic_cast<SyslogSink*>(background.get()), nullptr);
}

// TU-03-18
TEST(SyslogSinkTest, MapsUnlistedLevelToDebug) {
  syslog_records().clear();
  SyslogSink sink(&record_syslog);
  sink.write(static_cast<LogLevel>(0xFFU), "body");
  ASSERT_EQ(syslog_records().size(), 1U);
  EXPECT_EQ(syslog_records().front().priority, LOG_DEBUG);
}

}  // namespace
}  // namespace blurayfs
