#ifndef RURIFS_FS_FLUSH_FAILURES_HPP
#define RURIFS_FS_FLUSH_FAILURES_HPP

#include <atomic>
#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <span>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/flush_plan.hpp"

namespace rurifs {

class FlushFailures {
 public:
  using Clock = std::chrono::steady_clock;

  explicit FlushFailures(std::chrono::seconds interval) noexcept;

  // どのスレッドからも読んでよい
  [[nodiscard]] bool has_failed() const noexcept;
  [[nodiscard]] bool refuses_changes() const noexcept;

  // 以下は書き出しのスレッドだけが呼ぶ
  [[nodiscard]] bool refuses_waiting() const noexcept;
  void begin_round() noexcept;
  void on_write_failure(FlushTrigger trigger) noexcept;
  void give_up() noexcept;
  void on_no_space(Clock::time_point now) noexcept;
  void on_unreadable_metadata(Clock::time_point now) noexcept;
  void on_recorded() noexcept;
  void add_failed(std::span<const Ino> inos, Clock::time_point now);
  void postpone(Ino ino, Clock::time_point now);
  void settle(const std::map<Ino, Clock::time_point>& unrecorded);
  void set_postponed_over_limit(bool is_over) noexcept;
  [[nodiscard]] std::optional<FlushTrigger> retry() const noexcept;
  [[nodiscard]] bool may_flush(Clock::time_point now) const noexcept;
  [[nodiscard]] std::optional<Clock::time_point> retry_after() const noexcept;
  [[nodiscard]] bool expire_postponed(Clock::time_point now);
  [[nodiscard]] std::set<Ino> postponed() const;
  [[nodiscard]] std::optional<Clock::time_point> next_postponed() const;

 private:
  std::chrono::seconds interval_;
  std::atomic<bool> has_failed_{false};
  std::atomic<bool> refuses_changes_{false};
  bool has_write_failure_ = false;
  bool is_metadata_unreadable_ = false;
  bool is_postponed_over_limit_ = false;
  std::optional<FlushTrigger> retry_;
  std::optional<Clock::time_point> retry_after_;
  std::map<Ino, Clock::time_point> failed_;
  std::map<Ino, Clock::time_point> postponed_;
};

}  // namespace rurifs

#endif  // RURIFS_FS_FLUSH_FAILURES_HPP
