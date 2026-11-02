#include "blurayfs/device/ready_waiter.hpp"

#include <cstdint>
#include <source_location>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

enum class Step : std::uint8_t { kCheck, kWait };

enum class Move : std::uint8_t { kFail, kPoll, kStart, kCloseTray };

struct Progress {
  Step step;
  bool tray_closed;
};

struct Decision {
  Move move;
  ErrorCode failure;
  Step next;
};

Decision fail_with(ErrorCode code) noexcept {
  return Decision{.move = Move::kFail, .failure = code, .next = Step::kCheck};
}

Decision poll_into(Step next) noexcept {
  return Decision{.move = Move::kPoll, .failure = ErrorCode::kDeviceIo, .next = next};
}

Decision decide_in_check(const SenseData& sense, bool can_close_tray) noexcept {
  const NotReadyReason reason = not_ready_reason(sense);
  if (reason == NotReadyReason::kStartRequired) {
    return Decision{.move = Move::kStart, .failure = ErrorCode::kDeviceIo, .next = Step::kWait};
  }
  if (reason == NotReadyReason::kBecomingReady) {
    return poll_into(Step::kWait);
  }
  if (reason == NotReadyReason::kBusy) {
    return poll_into(Step::kCheck);
  }
  if (reason == NotReadyReason::kNoMedium) {
    return fail_with(ErrorCode::kNoMedium);
  }
  if (reason != NotReadyReason::kTrayOpen) {
    return fail_with(ErrorCode::kDeviceIo);
  }
  if (can_close_tray) {
    return Decision{
        .move = Move::kCloseTray, .failure = ErrorCode::kDeviceIo, .next = Step::kCheck};
  }
  return fail_with(ErrorCode::kTrayOpen);
}

Decision decide_in_wait(const SenseData& sense) noexcept {
  const NotReadyReason reason = not_ready_reason(sense);
  if (reason == NotReadyReason::kBecomingReady) {
    return poll_into(Step::kWait);
  }
  if (reason == NotReadyReason::kNoMedium) {
    return fail_with(ErrorCode::kNoMedium);
  }
  if (reason == NotReadyReason::kTrayOpen) {
    return fail_with(ErrorCode::kTrayOpen);
  }
  return fail_with(ErrorCode::kDeviceIo);
}

Decision decide(const Progress& progress, const SenseData& sense, bool load_medium) noexcept {
  if (progress.step == Step::kWait) {
    return decide_in_wait(sense);
  }
  return decide_in_check(sense, load_medium && !progress.tray_closed);
}

Error with_code(Error error, ErrorCode code) {
  error.code = code;
  return error;
}

Result<void> close_tray(DeviceSession& session) {
  Result<bool> loadable = session.can_load_medium();
  const bool* can_load = loadable.value_or_null();
  if (can_load == nullptr) {
    return with_code(*loadable.error_if_failed(), ErrorCode::kDeviceIo);
  }
  if (!*can_load) {
    return Error{.code = ErrorCode::kTrayOpen,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the drive cannot close the tray"};
  }
  const Result<void> loaded = session.start_unit(true);
  const Error* failure = loaded.error_if_failed();
  if (failure != nullptr) {
    return with_code(*failure, ErrorCode::kDeviceIo);
  }
  return {};
}

Result<Progress> carry_out(DeviceSession& session, WaitClock& clock, const Progress& progress,
                           const Decision& decision) {
  if (decision.move == Move::kStart) {
    const Result<void> started = session.start_unit(false);
    const Error* failure = started.error_if_failed();
    if (failure != nullptr) {
      return with_code(*failure, ErrorCode::kDeviceIo);
    }
    return Progress{.step = decision.next, .tray_closed = progress.tray_closed};
  }
  if (decision.move == Move::kCloseTray) {
    const Result<void> closed = close_tray(session);
    const Error* failure = closed.error_if_failed();
    if (failure != nullptr) {
      return *failure;
    }
    return Progress{.step = decision.next, .tray_closed = true};
  }
  clock.sleep_for(ReadyWaiter::kPollInterval);
  return Progress{.step = decision.next, .tray_closed = progress.tray_closed};
}

std::string describe_sense(const SenseData& sense) {
  constexpr std::string_view kDigits = "0123456789ABCDEF";
  std::string text;
  text.push_back(kDigits[sense.sense_key & 0x0FU]);
  text.push_back('/');
  text.push_back(kDigits[(sense.asc >> 4U) & 0x0FU]);
  text.push_back(kDigits[sense.asc & 0x0FU]);
  text.push_back('/');
  text.push_back(kDigits[(sense.ascq >> 4U) & 0x0FU]);
  text.push_back(kDigits[sense.ascq & 0x0FU]);
  return text;
}

}  // namespace

std::chrono::steady_clock::time_point SteadyWaitClock::now() const {
  return std::chrono::steady_clock::now();
}

void SteadyWaitClock::sleep_for(std::chrono::milliseconds duration) {
  std::this_thread::sleep_for(duration);
}

ReadyWaiter::ReadyWaiter(WaitClock& clock, Logger& logger, Config config) noexcept
    : clock_(clock), logger_(logger), config_(config) {}

Result<void> ReadyWaiter::wait(DeviceSession& session) {
  const std::chrono::steady_clock::time_point started = clock_.now();
  Progress progress{.step = Step::kCheck, .tray_closed = false};
  for (;;) {
    const Result<void> ready = session.test_unit_ready();
    const Error* not_ready = ready.error_if_failed();
    if (not_ready == nullptr) {
      return {};
    }
    if (!not_ready->sense.has_value()) {
      return with_code(*not_ready, ErrorCode::kDeviceIo);
    }
    const Decision decision = decide(progress, *not_ready->sense, config_.load_medium);
    if (decision.move == Move::kFail) {
      return with_code(*not_ready, decision.failure);
    }
    if (timed_out(started)) {
      return timeout_error(*not_ready->sense);
    }
    Result<Progress> next = carry_out(session, clock_, progress, decision);
    const Progress* advanced = next.value_or_null();
    if (advanced == nullptr) {
      return *next.error_if_failed();
    }
    progress = *advanced;
  }
}

bool ReadyWaiter::timed_out(std::chrono::steady_clock::time_point started) const {
  return clock_.now() - started >= config_.ready_timeout;
}

Error ReadyWaiter::timeout_error(const SenseData& last) const {
  std::string detail = "not ready within ";
  detail.append(std::to_string(
      std::chrono::duration_cast<std::chrono::seconds>(config_.ready_timeout).count()));
  detail.append(" s (last sense ");
  detail.append(describe_sense(last));
  detail.append(")");
  logger_.log(LogLevel::kError, std::source_location::current(), detail);
  return Error{
      .code = ErrorCode::kReadyTimeout, .sense = last, .lba = std::nullopt, .detail = detail};
}

}  // namespace blurayfs
