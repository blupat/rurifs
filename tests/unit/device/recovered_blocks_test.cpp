#include "rurifs/device/recovered_blocks.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"

namespace rurifs {
namespace {

// 1 ブロックごとに `first` から 1 ずつ増える値で埋めた ECC ブロック
std::vector<std::byte> image_from(std::uint8_t first) {
  std::vector<std::byte> image(kEccBlockSize);
  for (std::size_t block = 0; block < kLogicalBlocksPerEccBlock; ++block) {
    std::ranges::fill(std::span{image}.subspan(block * kLogicalBlockSize, kLogicalBlockSize),
                      static_cast<std::byte>(first + block));
  }
  return image;
}

RecoveredBlocks holding(const std::vector<Lba>& lbas) {
  RecoveredBlocks blocks;
  for (const Lba lba : lbas) {
    blocks.put(lba, image_from(1));
  }
  return blocks;
}

std::vector<Lba> lbas_of(const RecoveredBlocks& blocks) {
  std::vector<Lba> lbas;
  for (const RecoveredBlock& block : blocks.in_order()) {
    lbas.push_back(block.lba);
  }
  return lbas;
}

// TU-112-01
TEST(RecoveredBlocksTest, StartsEmpty) {
  const RecoveredBlocks blocks;

  EXPECT_TRUE(blocks.empty());
  EXPECT_TRUE(blocks.in_order().empty());
}

// TU-112-02
TEST(RecoveredBlocksTest, KeepsTheOrderOfInsertion) {
  EXPECT_EQ(lbas_of(holding({64, 32})), (std::vector<Lba>{64, 32}));
}

// TU-112-03
TEST(RecoveredBlocksTest, MovesAReplacedBlockToTheEnd) {
  RecoveredBlocks blocks = holding({64, 32});

  blocks.put(64, image_from(9));

  EXPECT_EQ(lbas_of(blocks), (std::vector<Lba>{32, 64}));
  EXPECT_EQ(blocks.in_order().back().image, image_from(9));
}

// TU-112-04
TEST(RecoveredBlocksTest, ForgetsTheBlocksInARange) {
  RecoveredBlocks blocks = holding({32, 64, 96});

  blocks.forget(64, 32);

  EXPECT_EQ(lbas_of(blocks), (std::vector<Lba>{32, 96}));
}

// TU-112-05
TEST(RecoveredBlocksTest, ClearsEveryBlock) {
  RecoveredBlocks blocks = holding({32});

  blocks.clear();

  EXPECT_TRUE(blocks.empty());
}

// TU-112-06
TEST(RecoveredBlocksTest, ReturnsThePartOfABlock) {
  const RecoveredBlocks blocks = holding({32});

  const std::span<const std::byte> part = blocks.part_at(34, 36);

  ASSERT_EQ(part.size(), 2 * kLogicalBlockSize);
  EXPECT_EQ(part.front(), std::byte{3});
  EXPECT_EQ(part.back(), std::byte{4});
}

// TU-112-07
TEST(RecoveredBlocksTest, EndsThePartAtTheEndOfTheBlock) {
  const RecoveredBlocks blocks = holding({32});

  EXPECT_EQ(blocks.part_at(60, 70).size(), 4 * kLogicalBlockSize);
}

// TU-112-08
TEST(RecoveredBlocksTest, ReturnsNothingOutsideTheBlocks) {
  EXPECT_TRUE(holding({32}).part_at(64, 70).empty());
}

// TU-112-09
TEST(RecoveredBlocksTest, FindsTheNearestNextBlock) {
  EXPECT_EQ(holding({96, 64}).next_from(32, 200), 64U);
}

// TU-112-10
TEST(RecoveredBlocksTest, EndsAtTheLimitWithoutANextBlock) {
  EXPECT_EQ(holding({32}).next_from(64, 80), 80U);
}

}  // namespace
}  // namespace rurifs
