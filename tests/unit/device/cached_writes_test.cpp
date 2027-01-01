#include "rurifs/device/cached_writes.hpp"

#include <gtest/gtest.h>

namespace rurifs {
namespace {

// TU-114-01
TEST(CachedWritesTest, LosesNothingBeforeAnyWrite) {
  // Given
  CachedWrites writes;

  // When
  const bool result = writes.lose();

  // Then
  EXPECT_FALSE(result);
}

// TU-114-02
TEST(CachedWritesTest, LosesAWrite) {
  // Given
  CachedWrites writes;
  writes.add();

  // When
  const bool result = writes.lose();

  // Then
  EXPECT_TRUE(result);
}

// TU-114-03
TEST(CachedWritesTest, SettlesWithALostWrite) {
  // Given
  CachedWrites writes;
  writes.add();
  ASSERT_TRUE(writes.lose());

  // When
  const bool result = writes.settle();

  // Then
  EXPECT_TRUE(result);
}

// TU-114-04
TEST(CachedWritesTest, ForgetsTheLostWriteOnceSettled) {
  // Given
  CachedWrites writes;
  writes.add();
  ASSERT_TRUE(writes.lose());
  ASSERT_TRUE(writes.settle());

  // When
  const bool result = writes.settle();

  // Then
  EXPECT_FALSE(result);
}

// TU-114-05
TEST(CachedWritesTest, SettlesWithoutALostWrite) {
  // Given
  CachedWrites writes;
  writes.add();

  // When
  const bool result = writes.settle();

  // Then
  EXPECT_FALSE(result);
}

// TU-114-06
TEST(CachedWritesTest, LosesNothingAfterSettling) {
  // Given
  CachedWrites writes;
  writes.add();
  ASSERT_FALSE(writes.settle());

  // When
  const bool result = writes.lose();

  // Then
  EXPECT_FALSE(result);
}

}  // namespace
}  // namespace rurifs
