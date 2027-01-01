#include "rurifs/fs/inode_allocator.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

namespace rurifs {
namespace {

// TU-33-01
TEST(InodeAllocatorTest, AssignsUniqueIdPlusTwo) {
  // Given
  InodeAllocator allocator;

  // When
  const InodeAssignment assigned = allocator.assign(16);

  // Then
  EXPECT_EQ(assigned.ino, 18U);
  EXPECT_EQ(assigned.issue, UniqueIdIssue::kNone);
}

// TU-33-02
TEST(InodeAllocatorTest, AssignsSubstituteWhenUniqueIdIsAlreadyUsed) {
  // Given
  InodeAllocator allocator;
  static_cast<void>(allocator.assign(16));

  // When
  const InodeAssignment assigned = allocator.assign(16);

  // Then
  EXPECT_NE(assigned.ino & kSubstituteBit, 0U);
  EXPECT_EQ(assigned.issue, UniqueIdIssue::kDuplicate);
}

// TU-33-03
TEST(InodeAllocatorTest, AssignsSubstituteWhenUniqueIdIsZero) {
  // Given
  InodeAllocator allocator;

  // When
  const InodeAssignment assigned = allocator.assign(0);

  // Then
  EXPECT_NE(assigned.ino & kSubstituteBit, 0U);
  EXPECT_EQ(assigned.issue, UniqueIdIssue::kZero);
}

// TU-33-04
TEST(InodeAllocatorTest, AssignsSubstituteWhenUniqueIdIsOutOfRange) {
  // Given
  InodeAllocator allocator;

  // When
  const InodeAssignment assigned = allocator.assign(kSubstituteBit - 2);

  // Then
  EXPECT_NE(assigned.ino & kSubstituteBit, 0U);
  EXPECT_EQ(assigned.issue, UniqueIdIssue::kOutOfRange);
}

// TU-33-05
TEST(InodeAllocatorTest, AssignsLargestUniqueIdBelowTheSubstituteRange) {
  // Given
  InodeAllocator allocator;

  // When
  const InodeAssignment assigned = allocator.assign(kSubstituteBit - 3);

  // Then
  EXPECT_EQ(assigned.ino, kSubstituteBit - 1);
  EXPECT_EQ(assigned.issue, UniqueIdIssue::kNone);
}

// TU-33-06
TEST(InodeAllocatorTest, AssignsDistinctSubstitutes) {
  // Given
  InodeAllocator allocator;

  // When
  const InodeAssignment first = allocator.assign(0);
  const InodeAssignment second = allocator.assign(0);

  // Then
  EXPECT_NE(first.ino, second.ino);
}

// TU-33-07
TEST(InodeAllocatorTest, ReportsLargestUniqueIdSeen) {
  // Given
  InodeAllocator allocator;
  static_cast<void>(allocator.assign(20));
  static_cast<void>(allocator.assign(0));
  static_cast<void>(allocator.assign(18));

  // When
  const std::uint64_t largest = allocator.max_unique_id();

  // Then
  EXPECT_EQ(largest, 20U);
}

// TU-33-08
TEST(InodeAllocatorTest, AssignsSameNumbersForSameSequence) {
  // Given
  InodeAllocator first;
  InodeAllocator second;
  const std::array<std::uint64_t, 3> sequence{16, 16, 0};

  // When / Then
  for (const std::uint64_t unique_id : sequence) {
    EXPECT_EQ(first.assign(unique_id).ino, second.assign(unique_id).ino);
  }
}

// TU-33-09
TEST(InodeAllocatorTest, ReportsZeroBeforeAnyAssignment) {
  // Given
  const InodeAllocator allocator;

  // When
  const std::uint64_t largest = allocator.max_unique_id();

  // Then
  EXPECT_EQ(largest, 0U);
}

// TU-33-10
TEST(InodeAllocatorTest, MapsTheRootBackToUniqueIdZero) {
  EXPECT_EQ(InodeAllocator::unique_id_of(kRootIno), 0U);
}

// TU-33-11
TEST(InodeAllocatorTest, MapsANumberBackToItsUniqueId) {
  EXPECT_EQ(InodeAllocator::unique_id_of(18), 16U);
}

}  // namespace
}  // namespace rurifs
