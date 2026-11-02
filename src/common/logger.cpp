#include "blurayfs/common/logger.hpp"

#include <syslog.h>

#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace blurayfs {
namespace {

int syslog_priority(LogLevel level) noexcept {
  switch (level) {
    case LogLevel::kError:
      return LOG_ERR;
    case LogLevel::kWarn:
      return LOG_WARNING;
    case LogLevel::kInfo:
      return LOG_INFO;
    case LogLevel::kDebug:
    case LogLevel::kTrace:
      return LOG_DEBUG;
  }
  return LOG_DEBUG;
}

}  // namespace

std::string_view to_string(LogLevel level) noexcept {
  switch (level) {
    case LogLevel::kError:
      return "ERROR";
    case LogLevel::kWarn:
      return "WARN";
    case LogLevel::kInfo:
      return "INFO";
    case LogLevel::kDebug:
      return "DEBUG";
    case LogLevel::kTrace:
      return "TRACE";
  }
  return "UNKNOWN";
}

void StderrSink::write(LogLevel level, std::string_view message) {
  // std::fwrite は書式解釈を行わないため、メッセージ中の '%' に影響されない。
  const std::string line = std::string{to_string(level)} + " " + std::string{message} + "\n";
  static_cast<void>(std::fwrite(line.data(), 1, line.size(), stderr));
}

SyslogSink::SyslogSink(Writer writer) noexcept : writer_(writer) {}

void SyslogSink::write(LogLevel level, std::string_view message) {
  const std::string line = std::string{to_string(level)} + " " + std::string{message};
  writer_(syslog_priority(level), line.c_str());
}

void SyslogSink::to_syslog(int priority, const char* line) noexcept {
  // 書式に "%s" を渡し、メッセージ中の '%' を書式として解釈させない。
  syslog(priority, "%s", line);
}

std::unique_ptr<Sink> make_default_sink(bool foreground) {
  if (foreground) {
    return std::make_unique<StderrSink>();
  }
  return std::make_unique<SyslogSink>();
}

MemorySink::MemorySink(std::size_t capacity) : capacity_(capacity) {}

void MemorySink::write(LogLevel level, std::string_view message) {
  if (capacity_ == 0) {
    return;
  }
  if (records_.size() == capacity_) {
    records_.erase(records_.begin());
  }
  records_.emplace_back(std::string{to_string(level)} + " " + std::string{message});
}

std::span<const std::string> MemorySink::records() const { return records_; }

void Logger::set_level(LogLevel level) noexcept { level_.store(level, std::memory_order_relaxed); }

void Logger::add_sink(std::unique_ptr<Sink> sink) {
  const std::lock_guard<std::mutex> guard(mutex_);
  sinks_.push_back(std::move(sink));
}

bool Logger::enabled(LogLevel level) const noexcept {
  const LogLevel current = level_.load(std::memory_order_relaxed);
  return static_cast<std::uint8_t>(level) <= static_cast<std::uint8_t>(current);
}

void Logger::log(LogLevel level, const std::source_location& location, std::string_view message) {
  if (!enabled(level)) {
    return;
  }

  const std::string_view path{location.file_name()};
  std::string line{path.substr(path.rfind('/') + 1)};
  line += ":";
  line += std::to_string(location.line());
  line += " ";
  line += message;

  const std::lock_guard<std::mutex> guard(mutex_);
  for (const std::unique_ptr<Sink>& sink : sinks_) {
    sink->write(level, line);
  }
}

}  // namespace blurayfs
