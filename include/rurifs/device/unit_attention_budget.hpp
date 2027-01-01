#ifndef RURIFS_DEVICE_UNIT_ATTENTION_BUDGET_HPP
#define RURIFS_DEVICE_UNIT_ATTENTION_BUDGET_HPP

#include <cstdint>

namespace rurifs {

class UnitAttentionBudget {
 public:
  explicit UnitAttentionBudget(std::uint32_t limit) noexcept;

  [[nodiscard]] bool consume() noexcept;

  void reset() noexcept;

 private:
  std::uint32_t limit_;
  std::uint32_t used_ = 0;
};

}  // namespace rurifs

#endif  // RURIFS_DEVICE_UNIT_ATTENTION_BUDGET_HPP
