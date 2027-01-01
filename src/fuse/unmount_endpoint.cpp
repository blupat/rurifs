#include "rurifs/fuse/unmount_endpoint.hpp"

#include <optional>
#include <source_location>
#include <string>
#include <system_error>
#include <utility>

#include "rurifs/common/error.hpp"

namespace rurifs {

namespace {

Error host_failure(std::string detail) {
  return Error{.code = ErrorCode::kHostIo,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

}  // namespace

UnmountEndpoint::UnmountEndpoint(SocketCalls& calls) noexcept : calls_(calls) {}

UnmountEndpoint::~UnmountEndpoint() {
  if (!outcome_.has_value()) {
    return;
  }
  for (const ScopedFd& waiter : waiters_) {
    calls_.send_text(waiter.get(), message_of(*outcome_));
  }
}

Result<void> UnmountEndpoint::open(std::string_view source) {
  ScopedFd socket(calls_, calls_.open_socket(/*is_blocking=*/false));
  if (socket.get() < 0) {
    return host_failure("cannot create a socket");
  }
  if (calls_.bind_name(socket.get(), unmount_endpoint_name(source)) != 0) {
    return host_failure("cannot name the socket: " +
                        std::generic_category().message(calls_.last_errno()));
  }
  if (calls_.listen_on(socket.get()) != 0) {
    return host_failure("cannot listen on the socket");
  }
  listener_.emplace(std::move(socket));
  return {};
}

void UnmountEndpoint::stop_accepting() {
  if (!listener_.has_value()) {
    return;
  }
  int waiter = calls_.accept_waiting(listener_->get());
  while (waiter >= 0) {
    waiters_.emplace_back(calls_, waiter);
    waiter = calls_.accept_waiting(listener_->get());
  }
  listener_.reset();
}

void UnmountEndpoint::set_outcome(UnmountOutcome outcome) noexcept { outcome_ = outcome; }

void open_unmount_endpoint(UnmountEndpoint& endpoint, std::string_view source, Logger& logger) {
  const Result<void> opened = endpoint.open(source);
  const Error* failure = opened.error_if_failed();
  if (failure != nullptr && logger.enabled(LogLevel::kWarn)) {
    logger.log(LogLevel::kWarn, std::source_location::current(),
               "rurifs-umount cannot be used for this mount: " + failure->detail);
  }
}

UnmountOutcome unmount_outcome_of(int loop_result, bool has_medium_changed,
                                  bool is_flushed) noexcept {
  if (!is_flushed) {
    return UnmountOutcome::kNotFlushed;
  }
  if (has_medium_changed) {
    return UnmountOutcome::kMediumChanged;
  }
  return loop_result < 0 ? UnmountOutcome::kSessionFailed : UnmountOutcome::kSucceeded;
}

}  // namespace rurifs
