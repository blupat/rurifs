#include "blurayfs/common/parse_failure.hpp"

#include <utility>

namespace blurayfs {

std::string_view to_string(FailureAction action) noexcept {
  switch (action) {
    case FailureAction::kSkipped:
      return "skipped";
    case FailureAction::kExcluded:
      return "excluded";
    case FailureAction::kTruncated:
      return "truncated";
    case FailureAction::kContinued:
      return "continued";
  }
  return "unknown";
}

ParseFailureLog::ParseFailureLog(std::size_t max_entries) : max_entries_(max_entries) {}

void ParseFailureLog::record(ParseFailure failure) {
  ++total_;
  if (entries_.size() == max_entries_) {
    return;
  }
  entries_.push_back(std::move(failure));
}

std::span<const ParseFailure> ParseFailureLog::entries() const noexcept { return entries_; }

std::size_t ParseFailureLog::total() const noexcept { return total_; }

bool ParseFailureLog::empty() const noexcept { return total_ == 0; }

bool ParseFailureLog::truncated() const noexcept { return total_ > entries_.size(); }

}  // namespace blurayfs
