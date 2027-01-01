#include "rurifs/fs/flush_failures.hpp"

#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/flush_plan.hpp"

namespace rurifs {

namespace {

// `failed_at` までの変更が、すべて記録済みか
bool is_recorded(const std::map<Ino, FlushFailures::Clock::time_point>& unrecorded, Ino ino,
                 FlushFailures::Clock::time_point failed_at) {
  const auto left = unrecorded.find(ino);
  return left == unrecorded.end() || left->second > failed_at;
}

}  // namespace

FlushFailures::FlushFailures(std::chrono::seconds interval) noexcept : interval_(interval) {}

bool FlushFailures::has_failed() const noexcept { return has_failed_.load(); }

bool FlushFailures::refuses_changes() const noexcept { return refuses_changes_.load(); }

bool FlushFailures::refuses_waiting() const noexcept {
  return refuses_changes_.load() || is_metadata_unreadable_ || is_postponed_over_limit_;
}

void FlushFailures::begin_round() noexcept { retry_.reset(); }

void FlushFailures::on_write_failure(FlushTrigger trigger) noexcept {
  if (has_write_failure_) {
    give_up();
    return;
  }
  has_write_failure_ = true;
  retry_ = trigger;
}

void FlushFailures::give_up() noexcept {
  retry_.reset();
  retry_after_.reset();
  has_failed_.store(true);
  refuses_changes_.store(true);
}

void FlushFailures::on_no_space(Clock::time_point now) noexcept {
  if (!refuses_changes_.load()) {
    retry_after_ = now + interval_;
  }
}

void FlushFailures::on_unreadable_metadata(Clock::time_point now) noexcept {
  is_metadata_unreadable_ = true;
  on_no_space(now);
}

void FlushFailures::on_recorded() noexcept {
  has_write_failure_ = false;
  is_metadata_unreadable_ = false;
  retry_after_.reset();
}

void FlushFailures::add_failed(std::span<const Ino> inos, Clock::time_point now) {
  for (const Ino ino : inos) {
    failed_.insert_or_assign(ino, now);
  }
  has_failed_.store(true);
}

void FlushFailures::postpone(Ino ino, Clock::time_point now) {
  postponed_.insert_or_assign(ino, now + interval_);
}

void FlushFailures::settle(const std::map<Ino, Clock::time_point>& unrecorded) {
  std::erase_if(failed_, [&unrecorded](const auto& failure) {
    return is_recorded(unrecorded, failure.first, failure.second);
  });
  std::erase_if(postponed_,
                [&unrecorded](const auto& one) { return !unrecorded.contains(one.first); });
  has_failed_.store(refuses_changes_.load() || !failed_.empty());
}

void FlushFailures::set_postponed_over_limit(bool is_over) noexcept {
  is_postponed_over_limit_ = is_over;
}

std::optional<FlushTrigger> FlushFailures::retry() const noexcept { return retry_; }

bool FlushFailures::may_flush(Clock::time_point now) const noexcept {
  return !refuses_changes_.load() && (!retry_after_.has_value() || now >= *retry_after_);
}

std::optional<FlushFailures::Clock::time_point> FlushFailures::retry_after() const noexcept {
  return retry_after_;
}

bool FlushFailures::expire_postponed(Clock::time_point now) {
  return std::erase_if(postponed_, [now](const auto& one) { return one.second <= now; }) != 0;
}

std::set<Ino> FlushFailures::postponed() const {
  const auto inos = std::views::keys(postponed_);
  return {inos.begin(), inos.end()};
}

std::optional<FlushFailures::Clock::time_point> FlushFailures::next_postponed() const {
  if (postponed_.empty()) {
    return std::nullopt;
  }
  return std::ranges::min(std::views::values(postponed_));
}

}  // namespace rurifs
