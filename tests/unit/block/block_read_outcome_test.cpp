#include "blurayfs/block/block_read_outcome.hpp"

#include <gtest/gtest.h>

namespace blurayfs {
namespace {

// TU-26-01
TEST(BlockReadOutcomeTest, RecordedCarriesTheTransferredByteCount) {
  const BlockReadOutcome outcome = BlockReadOutcome::recorded(2048);

  EXPECT_FALSE(outcome.is_unrecorded());
  EXPECT_EQ(outcome.transferred(), 2048U);
}

// TU-26-02
TEST(BlockReadOutcomeTest, UnrecordedTransfersNothing) {
  const BlockReadOutcome outcome = BlockReadOutcome::unrecorded();

  EXPECT_TRUE(outcome.is_unrecorded());
  EXPECT_EQ(outcome.transferred(), 0U);
}

// 長さ 0 の転送と未記録は別物である。前者は記録済み領域を 0 バイト
// 読んだ結果であり、後者はそもそも読む対象が無い。
// TU-26-03
TEST(BlockReadOutcomeTest, ZeroLengthRecordedIsNotUnrecorded) {
  const BlockReadOutcome outcome = BlockReadOutcome::recorded(0);

  EXPECT_FALSE(outcome.is_unrecorded());
  EXPECT_EQ(outcome.transferred(), 0U);
}

}  // namespace
}  // namespace blurayfs
