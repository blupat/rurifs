#include "blurayfs/fs/inode_allocator.hpp"

#include <gtest/gtest.h>

namespace blurayfs {
namespace {

LogicalBlockAddress make_addr(std::uint32_t block, PartitionRef partition) {
  LogicalBlockAddress address;
  address.logical_block_number = block;
  address.partition_reference_number = partition;
  return address;
}

// TU-33-01
TEST(InodeAllocatorTest, RootAddressMapsToRootIno) {
  const LogicalBlockAddress root_addr = make_addr(10, 0);
  const InodeAllocator allocator(root_addr);

  EXPECT_EQ(allocator.from_icb(root_addr), kRootIno);
}

// TU-33-02
TEST(InodeAllocatorTest, SameIcbYieldsSameInoAcrossCalls) {
  const InodeAllocator allocator(make_addr(0, 0));
  const LogicalBlockAddress addr = make_addr(42, 1);

  EXPECT_EQ(allocator.from_icb(addr), allocator.from_icb(addr));
}

// TU-33-03
TEST(InodeAllocatorTest, DifferentBlockNumbersYieldDifferentInos) {
  const InodeAllocator allocator(make_addr(0, 0));

  EXPECT_NE(allocator.from_icb(make_addr(1, 1)), allocator.from_icb(make_addr(2, 1)));
}

// TU-33-04
TEST(InodeAllocatorTest, DifferentPartitionReferencesYieldDifferentInos) {
  const InodeAllocator allocator(make_addr(0, 0));

  EXPECT_NE(allocator.from_icb(make_addr(5, 0)), allocator.from_icb(make_addr(5, 1)));
}

// TU-33-05
TEST(InodeAllocatorTest, NonRootIcbNeverMapsToRootIno) {
  const InodeAllocator allocator(make_addr(0, 0));

  EXPECT_NE(allocator.from_icb(make_addr(1, 0)), kRootIno);
}

// TU-33-06
TEST(InodeAllocatorTest, SameIcbYieldsSameInoAcrossSeparatelyConstructedAllocators) {
  const LogicalBlockAddress root_addr = make_addr(0, 0);
  const InodeAllocator first(root_addr);
  const InodeAllocator second(root_addr);
  const LogicalBlockAddress addr = make_addr(42, 1);
  static_cast<void>(second.from_icb(make_addr(7, 1)));

  EXPECT_EQ(first.from_icb(addr), second.from_icb(addr));
}

}  // namespace
}  // namespace blurayfs
