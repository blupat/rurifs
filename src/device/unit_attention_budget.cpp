#include "blurayfs/device/unit_attention_budget.hpp"

namespace blurayfs {

UnitAttentionBudget::UnitAttentionBudget(std::uint32_t limit) noexcept : limit_(limit) {}

bool UnitAttentionBudget::consume() noexcept {
  if (used_ == limit_) {
    return false;
  }
  ++used_;
  return true;
}

void UnitAttentionBudget::reset() noexcept { used_ = 0; }

}  // namespace blurayfs
