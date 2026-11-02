#include "blurayfs/block/read_order.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <type_traits>

namespace blurayfs {
namespace {

static_assert(!std::is_copy_constructible_v<ReadOrder::Turn>);
static_assert(!std::is_move_constructible_v<ReadOrder::Turn>);
static_assert(!std::is_copy_assignable_v<ReadOrder::Turn>);
static_assert(!std::is_move_assignable_v<ReadOrder::Turn>);

}  // namespace

ReadOrder::Turn::Turn(ReadOrder& order, std::uint64_t ticket) noexcept
    : order_(order), ticket_(ticket) {}

ReadOrder::Turn::~Turn() { order_.finish(ticket_); }

void ReadOrder::Turn::wait() { order_.wait_for(ticket_); }

ReadOrder::Turn ReadOrder::begin() {
  const std::lock_guard<std::mutex> guard(mutex_);
  const std::uint64_t ticket = next_ticket_;
  next_ticket_ += 1;
  unfinished_.insert(ticket);
  return Turn{*this, ticket};
}

std::size_t ReadOrder::active() const {
  const std::lock_guard<std::mutex> guard(mutex_);
  return unfinished_.size();
}

void ReadOrder::wait_for(std::uint64_t ticket) {
  std::unique_lock<std::mutex> guard(mutex_);
  changed_.wait(guard, [this, ticket] { return *unfinished_.begin() == ticket; });
}

void ReadOrder::finish(std::uint64_t ticket) {
  {
    const std::lock_guard<std::mutex> guard(mutex_);
    unfinished_.erase(ticket);
  }
  changed_.notify_all();
}

}  // namespace blurayfs
