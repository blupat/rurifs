#include "blurayfs/device/unit_attention_budget.hpp"

#include <gtest/gtest.h>

namespace blurayfs {
namespace {

// TU-08-01
TEST(UnitAttentionBudgetTest, ConsumesUpToLimit) {
  UnitAttentionBudget budget(3);
  EXPECT_TRUE(budget.consume());
  EXPECT_TRUE(budget.consume());
  EXPECT_TRUE(budget.consume());
}

// TU-08-02
TEST(UnitAttentionBudgetTest, RefusesBeyondLimit) {
  UnitAttentionBudget budget(3);
  EXPECT_TRUE(budget.consume());
  EXPECT_TRUE(budget.consume());
  EXPECT_TRUE(budget.consume());
  EXPECT_FALSE(budget.consume());
}

// 上限 0 は「再実行を一切許さない」を意味する。
// TU-08-03
TEST(UnitAttentionBudgetTest, ZeroLimitRefusesImmediately) {
  UnitAttentionBudget budget(0);
  EXPECT_FALSE(budget.consume());
}

// TU-08-04
TEST(UnitAttentionBudgetTest, ResetRestoresFullBudget) {
  UnitAttentionBudget budget(1);
  EXPECT_TRUE(budget.consume());
  EXPECT_FALSE(budget.consume());

  budget.reset();
  EXPECT_TRUE(budget.consume());
}

}  // namespace
}  // namespace blurayfs
