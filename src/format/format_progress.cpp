#include "rurifs/format/format_progress.hpp"

#include <cstdint>
#include <optional>
#include <ostream>
#include <source_location>
#include <string_view>

#include "rurifs/common/logger.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kPercent = 100;
constexpr std::uint32_t kProgressRange = 65536;

}  // namespace

FormatProgress::FormatProgress(std::ostream& out, Logger& logger, bool is_interactive) noexcept
    : out_(out), logger_(logger), is_interactive_(is_interactive) {}

void FormatProgress::begin_physical() { announce("physical format: in progress"); }

void FormatProgress::report_physical(std::optional<std::uint16_t> progress) {
  if (!is_interactive_ || !progress.has_value()) {
    return;
  }
  const std::uint32_t percent = std::uint32_t{*progress} * kPercent / kProgressRange;
  if (last_percent_ == percent) {
    return;
  }
  last_percent_ = percent;
  out_ << "physical format: " << percent << "%\n" << std::flush;
}

void FormatProgress::begin_logical() { announce("logical format: in progress"); }

void FormatProgress::finish() { announce("format completed"); }

void FormatProgress::announce(std::string_view message) {
  if (is_interactive_) {
    out_ << message << '\n' << std::flush;
    return;
  }
  logger_.log(LogLevel::kInfo, std::source_location::current(), message);
}

}  // namespace rurifs
