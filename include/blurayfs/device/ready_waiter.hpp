#ifndef BLURAYFS_DEVICE_READY_WAITER_HPP
#define BLURAYFS_DEVICE_READY_WAITER_HPP

#include <chrono>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/device/device_io_lock.hpp"

namespace blurayfs {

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

}  // namespace blurayfs

#endif  // BLURAYFS_DEVICE_READY_WAITER_HPP
