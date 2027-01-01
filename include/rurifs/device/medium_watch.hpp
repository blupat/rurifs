#ifndef RURIFS_DEVICE_MEDIUM_WATCH_HPP
#define RURIFS_DEVICE_MEDIUM_WATCH_HPP

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stop_token>

namespace rurifs {

class MediumWatch {
 public:
  void set_removal_prevented(bool prevented) noexcept;

  [[nodiscard]] bool is_removal_prevented() const noexcept;

  void start_watching() noexcept;

  [[nodiscard]] bool is_watching() const noexcept;

  void report_change();

  [[nodiscard]] bool has_changed() const noexcept;

  [[nodiscard]] bool wait_for_change(std::stop_token token);

 private:
  std::atomic<bool> removal_prevented_{false};
  std::atomic<bool> watching_{false};
  std::atomic<bool> changed_{false};
  std::mutex mutex_;
  std::condition_variable_any changed_signal_;
};

}  // namespace rurifs

#endif  // RURIFS_DEVICE_MEDIUM_WATCH_HPP
