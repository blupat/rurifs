#ifndef BLURAYFS_COMMON_LOGGER_HPP
#define BLURAYFS_COMMON_LOGGER_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blurayfs {

enum class LogLevel : std::uint8_t { kError, kWarn, kInfo, kDebug, kTrace };

[[nodiscard]] std::string_view to_string(LogLevel level) noexcept;

class Sink {
 public:
  virtual ~Sink() = default;

  virtual void write(LogLevel level, std::string_view message) = 0;
};

class StderrSink final : public Sink {
 public:
  void write(LogLevel level, std::string_view message) override;
};

class SyslogSink final : public Sink {
 public:
  using Writer = void (*)(int priority, const char* line);

  explicit SyslogSink(Writer writer = &SyslogSink::to_syslog) noexcept;

  void write(LogLevel level, std::string_view message) override;

  static void to_syslog(int priority, const char* line) noexcept;

 private:
  Writer writer_;
};

class MemorySink final : public Sink {
 public:
  explicit MemorySink(std::size_t capacity);

  void write(LogLevel level, std::string_view message) override;

  [[nodiscard]] std::span<const std::string> records() const;

 private:
  std::vector<std::string> records_;
  std::size_t capacity_;
};

[[nodiscard]] std::unique_ptr<Sink> make_default_sink(bool foreground);

class Logger {
 public:
  Logger() = default;

  void set_level(LogLevel level) noexcept;

  void add_sink(std::unique_ptr<Sink> sink);

  [[nodiscard]] bool enabled(LogLevel level) const noexcept;

  void log(LogLevel level, const std::source_location& location, std::string_view message);

 private:
  std::atomic<LogLevel> level_{LogLevel::kInfo};
  mutable std::mutex mutex_;
  std::vector<std::unique_ptr<Sink>> sinks_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_COMMON_LOGGER_HPP
