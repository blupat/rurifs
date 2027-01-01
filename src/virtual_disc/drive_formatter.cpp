#include "rurifs/virtual_disc/drive_formatter.hpp"

#include <cstdint>
#include <optional>

namespace rurifs {
namespace {

constexpr std::uint64_t kProgressScale = 65536;

}  // namespace

void DriveFormatter::start(std::uint32_t polls, std::optional<SenseData> failure) {
  polls_ = polls;
  remaining_ = polls;
  running_ = true;
  failure_ = failure;
}

bool DriveFormatter::in_progress() const noexcept { return running_; }

FormatPoll DriveFormatter::poll() {
  if (!running_) {
    return FormatPoll{};
  }
  if (remaining_ > 0) {
    const std::uint64_t done = polls_ - remaining_;
    --remaining_;
    return FormatPoll{.state = FormatPoll::State::kInProgress,
                      .progress = static_cast<std::uint16_t>(done * kProgressScale / polls_),
                      .failure = {}};
  }
  running_ = false;
  if (failure_.has_value()) {
    return FormatPoll{.state = FormatPoll::State::kFailed, .progress = 0, .failure = *failure_};
  }
  return FormatPoll{.state = FormatPoll::State::kCompleted, .progress = 0, .failure = {}};
}

}  // namespace rurifs
