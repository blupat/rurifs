#include "rurifs/udf/block_set.hpp"

#include <gtest/gtest.h>

#include <initializer_list>
#include <vector>

namespace rurifs {
namespace {

using Ranges = std::vector<BlockRange>;

BlockSet set_of(std::initializer_list<BlockRange> ranges) {
  BlockSet set;
  for (const BlockRange& range : ranges) {
    set.add(range);
  }
  return set;
}

// TU-110-01
TEST(BlockSetTest, HoldsAnAddedRange) {
  // Given
  BlockSet set = set_of({});

  // When
  set.add({10, 5});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 5}}));
}

// TU-110-02
TEST(BlockSetTest, JoinsARangeThatFollows) {
  // Given
  BlockSet set = set_of({{10, 5}});

  // When
  set.add({15, 5});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 10}}));
}

// TU-110-03
TEST(BlockSetTest, JoinsARangeThatPrecedes) {
  // Given
  BlockSet set = set_of({{15, 5}});

  // When
  set.add({10, 5});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 10}}));
}

// TU-110-04
TEST(BlockSetTest, KeepsSeparateRangesApart) {
  // Given
  BlockSet set = set_of({{10, 5}});

  // When
  set.add({20, 5});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 5}, {20, 5}}));
}

// TU-110-05
TEST(BlockSetTest, JoinsOverlappingRanges) {
  // Given
  BlockSet set = set_of({{10, 5}, {20, 5}});

  // When
  set.add({12, 10});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 15}}));
}

// TU-110-06
TEST(BlockSetTest, IgnoresARangeItAlreadyHolds) {
  // Given
  BlockSet set = set_of({{10, 10}});

  // When
  set.add({12, 2});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 10}}));
}

// TU-110-07
TEST(BlockSetTest, IgnoresAnEmptyRange) {
  // Given
  BlockSet set = set_of({});

  // When
  set.add({10, 0});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{}));
}

// TU-110-08
TEST(BlockSetTest, SplitsARangeWhenItsMiddleIsRemoved) {
  // Given
  BlockSet set = set_of({{10, 10}});

  // When
  set.remove({13, 4});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 3}, {17, 3}}));
}

// TU-110-09
TEST(BlockSetTest, CutsTheFrontOfARange) {
  // Given
  BlockSet set = set_of({{10, 10}});

  // When
  set.remove({5, 8});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{13, 7}}));
}

// TU-110-10
TEST(BlockSetTest, CutsTheBackOfARange) {
  // Given
  BlockSet set = set_of({{10, 10}});

  // When
  set.remove({15, 10});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 5}}));
}

// TU-110-11
TEST(BlockSetTest, RemovesAcrossSeveralRanges) {
  // Given
  BlockSet set = set_of({{10, 5}, {20, 5}, {30, 5}});

  // When
  set.remove({12, 20});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 2}, {32, 3}}));
}

// TU-110-12
TEST(BlockSetTest, KeepsRangesOutsideTheRemovedOne) {
  // Given
  BlockSet set = set_of({{10, 5}, {20, 5}});

  // When
  set.remove({15, 5});

  // Then
  EXPECT_EQ(set.ranges(), (Ranges{{10, 5}, {20, 5}}));
}

}  // namespace
}  // namespace rurifs
