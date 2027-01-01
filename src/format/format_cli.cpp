#include "rurifs/format/format_cli.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "rurifs/common/error.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/version.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/format/disc_formatter.hpp"
#include "rurifs/format/format_progress.hpp"

namespace rurifs {
namespace {

Error invalid_option(std::string detail) {
  return Error{.code = ErrorCode::kInvalidOption,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

}  // namespace

FormatCli::FormatCli(DeviceOpener& opener, WaitClock& clock, Logger& logger) noexcept
    : opener_(opener), clock_(clock), logger_(logger) {}

Result<ParsedFormatCommand> FormatCli::parse(int argc, const char* const* argv) {
  ParsedFormatCommand command;
  const std::span<const char* const> arguments{argv, static_cast<std::size_t>(argc)};
  for (std::size_t index = 1; index < arguments.size(); ++index) {
    const std::string_view argument = arguments[index];
    if (argument == "-h" || argument == "--help") {
      command.help_requested = true;
      return command;
    }
    if (argument == "-V" || argument == "--version") {
      command.version_requested = true;
      return command;
    }
    if (argument == "--force") {
      command.options.force = true;
    } else if (argument.starts_with('-')) {
      return invalid_option("unknown option: " + std::string{argument});
    } else if (command.options.target.empty()) {
      command.options.target = argument;
    } else {
      return invalid_option("more than one target: " + std::string{argument});
    }
  }
  if (command.options.target.empty()) {
    return invalid_option("no device given");
  }
  return command;
}

void FormatCli::write_usage(std::ostream& out) {
  out << "usage: rurifs-format [--force] <device>\n"
         "       rurifs-format -h | --help | -V | --version\n"
         "\n"
         "  --force  format a medium that is not blank: a BD-RE is discarded and formatted from "
         "the\n"
         "           physical format, a physically formatted BD-R gets the logical format\n";
}

void FormatCli::write_version(std::ostream& out) { out << "rurifs-format " << kVersion << '\n'; }

int FormatCli::run(const FormatOptions& options, std::ostream& out, std::ostream& err,
                   bool is_interactive) {
  Result<std::unique_ptr<OpticalDevice>> target = opener_.open(options.target, /*exclusive=*/true);
  std::unique_ptr<OpticalDevice>* device = target.value_or_null();
  if (device == nullptr) {
    const Error& error = *target.error_if_failed();
    err << "rurifs-format: " << to_string(error.code) << ": " << error.detail << '\n';
    return kFormatExitFailure;
  }
  Statistics statistics;
  DeviceIoLock lock(**device, statistics, logger_);
  FormatProgress progress(out, logger_, is_interactive);
  DiscFormatter formatter(lock, clock_, progress, logger_,
                          DiscFormatter::Config{.force = options.force});
  const Result<void> formatted = formatter.format();
  const Error* failure = formatted.error_if_failed();
  if (failure != nullptr) {
    err << "rurifs-format: " << to_string(failure->code) << ": " << failure->detail << '\n';
    return kFormatExitFailure;
  }
  return kFormatExitSuccess;
}

}  // namespace rurifs
