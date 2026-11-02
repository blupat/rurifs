#include "blurayfs/device/medium_watch.hpp"

#include <utility>

namespace blurayfs {

void MediumWatch::set_removal_prevented(bool prevented) noexcept {
  removal_prevented_.store(prevented, std::memory_order_release);
}

bool MediumWatch::is_removal_prevented() const noexcept {
  return removal_prevented_.load(std::memory_order_acquire);
}

void MediumWatch::start_watching() noexcept { watching_.store(true, std::memory_order_release); }

bool MediumWatch::is_watching() const noexcept { return watching_.load(std::memory_order_acquire); }

void MediumWatch::report_change() {
  {
    const std::lock_guard<std::mutex> guard(mutex_);
    changed_.store(true, std::memory_order_release);
  }
  changed_signal_.notify_all();
}

bool MediumWatch::has_changed() const noexcept { return changed_.load(std::memory_order_acquire); }

bool MediumWatch::wait_for_change(std::stop_token token) {
  std::unique_lock<std::mutex> guard(mutex_);
  return changed_signal_.wait(guard, std::move(token), [this] { return has_changed(); });
}

}  // namespace blurayfs
