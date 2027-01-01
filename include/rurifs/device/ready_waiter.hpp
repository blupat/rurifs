#ifndef RURIFS_DEVICE_READY_WAITER_HPP
#define RURIFS_DEVICE_READY_WAITER_HPP

#include <chrono>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/device/device_io_lock.hpp"

namespace rurifs {

class WaitClock {
 public:
  virtual ~WaitClock() = default;

  [[nodiscard]] virtual std::chrono::steady_clock::time_point now() const = 0;

  virtual void sleep_for(std::chrono::milliseconds duration) = 0;
};

class SteadyWaitClock final : public WaitClock {
 public:
  [[nodiscard]] std::chrono::steady_clock::time_point now() const override;

  void sleep_for(std::chrono::milliseconds duration) override;
};

class ReadyWaiter {
 public:
  struct Config {
    std::chrono::milliseconds ready_timeout{90000};

    bool load_medium = false;
  };

  static constexpr std::chrono::milliseconds kPollInterval{1000};

  ReadyWaiter(WaitClock& clock, Logger& logger, Config config) noexcept;

  [[nodiscard]] Result<void> wait(DeviceSession& session);

 private:
  [[nodiscard]] bool timed_out(std::chrono::steady_clock::time_point started) const;

  [[nodiscard]] Error timeout_error(const SenseData& last) const;

  WaitClock& clock_;
  Logger& logger_;
  Config config_;
};

}  // namespace rurifs

#endif  // RURIFS_DEVICE_READY_WAITER_HPP
