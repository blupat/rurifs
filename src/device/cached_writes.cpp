#include "rurifs/device/cached_writes.hpp"

#include <utility>

namespace rurifs {

void CachedWrites::add() noexcept { has_writes_ = true; }

bool CachedWrites::lose() noexcept {
  has_lost_ = has_writes_;
  return has_writes_;
}

bool CachedWrites::settle() noexcept {
  has_writes_ = false;
  return std::exchange(has_lost_, false);
}

}  // namespace rurifs
