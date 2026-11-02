#include "blurayfs/fs/read_ahead.hpp"

#include <algorithm>
#include <cstdint>
#include <mutex>

namespace blurayfs {

bool ReadAhead::follows(std::uint64_t offset) const noexcept {
  if (!seen_) {
    return false;
  }
  if (offset >= last_end_) {
    return offset - last_end_ <= kMaxWindow;
  }
  return last_end_ - offset <= kMaxWindow;
}

ReadAheadRange ReadAhead::on_read(std::uint64_t offset, std::uint64_t length) {
  const std::lock_guard<std::mutex> guard(mutex_);
  if (length == 0) {
    return {};
  }
  const std::uint64_t end = offset + length;
  if (!follows(offset)) {
    seen_ = true;
    last_end_ = end;
    window_ = 0;
    ahead_until_ = 0;
    return {};
  }

  last_end_ = std::max(last_end_, end);
  const std::uint64_t next = (window_ == 0) ? kInitialWindow : std::min(window_ * 2, kMaxWindow);
  const std::uint64_t start = std::max(last_end_, ahead_until_);
  if (start - last_end_ > window_ / 2) {
    return {};
  }
  window_ = next;
  ahead_until_ = start + next;
  return ReadAheadRange{.offset = start, .length = next};
}

}  // namespace blurayfs
