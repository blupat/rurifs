#include "rurifs/virtual_disc/drive_write_buffer.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <vector>

#include "rurifs/common/types.hpp"

namespace rurifs {
namespace {

std::vector<std::byte> blocks(std::size_t count, std::byte fill) {
  return std::vector<std::byte>(count * kLogicalBlockSize, fill);
}

// TU-67-01
TEST(DriveWriteBufferTest, ReturnsNothingBeforeAnEccBlockIsComplete) {
  // Given
  DriveWriteBuffer buffer;

  // When
  const std::vector<BufferedExtent> ready = buffer.accept(0, blocks(31, std::byte{1}));

  // Then
  EXPECT_TRUE(ready.empty());
}

// TU-67-02
TEST(DriveWriteBufferTest, ReturnsTheCompletedEccBlockAndKeepsTheRest) {
  // Given
  DriveWriteBuffer buffer;
  static_cast<void>(buffer.accept(0, blocks(31, std::byte{1})));

  // When
  const std::vector<BufferedExtent> ready = buffer.accept(31, blocks(2, std::byte{2}));

  // Then
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].start, 0U);
  std::vector<std::byte> expected = blocks(31, std::byte{1});
  const std::vector<std::byte> tail = blocks(1, std::byte{2});
  expected.insert(expected.end(), tail.begin(), tail.end());
  EXPECT_EQ(ready[0].data, expected);
  const std::optional<BufferedExtent> rest = buffer.drain();
  ASSERT_TRUE(rest.has_value());
  EXPECT_EQ(rest->start, 32U);
  EXPECT_EQ(rest->data, blocks(1, std::byte{2}));
}

// TU-67-03
TEST(DriveWriteBufferTest, ReturnsAllCompletedEccBlocksAsOneExtent) {
  // Given
  DriveWriteBuffer buffer;

  // When
  const std::vector<BufferedExtent> ready = buffer.accept(0, blocks(70, std::byte{1}));

  // Then
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].start, 0U);
  EXPECT_EQ(ready[0].data, blocks(64, std::byte{1}));
}

// TU-67-04
TEST(DriveWriteBufferTest, EvictsPendingDataWhenTheNextWriteIsNotContiguous) {
  // Given
  DriveWriteBuffer buffer;
  static_cast<void>(buffer.accept(0, blocks(1, std::byte{1})));

  // When
  const std::vector<BufferedExtent> ready = buffer.accept(64, blocks(1, std::byte{2}));

  // Then
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].start, 0U);
  EXPECT_EQ(ready[0].data, blocks(1, std::byte{1}));
}

// TU-67-05
TEST(DriveWriteBufferTest, ReturnsEvictedDataBeforeTheCompletedEccBlock) {
  // Given
  DriveWriteBuffer buffer;
  static_cast<void>(buffer.accept(0, blocks(1, std::byte{1})));

  // When
  const std::vector<BufferedExtent> ready = buffer.accept(64, blocks(32, std::byte{2}));

  // Then
  ASSERT_EQ(ready.size(), 2U);
  EXPECT_EQ(ready[0].start, 0U);
  EXPECT_EQ(ready[0].data, blocks(1, std::byte{1}));
  EXPECT_EQ(ready[1].start, 64U);
  EXPECT_EQ(ready[1].data, blocks(32, std::byte{2}));
}

// TU-67-06
TEST(DriveWriteBufferTest, ReturnsDataFromTheMiddleOfAnEccBlockUpToItsBoundary) {
  // Given
  DriveWriteBuffer buffer;

  // When
  const std::vector<BufferedExtent> ready = buffer.accept(20, blocks(12, std::byte{1}));

  // Then
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].start, 20U);
  EXPECT_EQ(ready[0].data, blocks(12, std::byte{1}));
}

// TU-67-07
TEST(DriveWriteBufferTest, DrainReturnsThePendingData) {
  // Given
  DriveWriteBuffer buffer;
  static_cast<void>(buffer.accept(32, blocks(1, std::byte{3})));

  // When
  const std::optional<BufferedExtent> drained = buffer.drain();

  // Then
  ASSERT_TRUE(drained.has_value());
  EXPECT_EQ(drained->start, 32U);
  EXPECT_EQ(drained->data, blocks(1, std::byte{3}));
}

// TU-67-08
TEST(DriveWriteBufferTest, DrainReturnsNothingWhenEmpty) {
  // Given
  DriveWriteBuffer buffer;

  // When
  const std::optional<BufferedExtent> drained = buffer.drain();

  // Then
  EXPECT_FALSE(drained.has_value());
}

// TU-67-09
TEST(DriveWriteBufferTest, StartsAFreshExtentAfterDrain) {
  // Given
  DriveWriteBuffer buffer;
  static_cast<void>(buffer.accept(0, blocks(1, std::byte{1})));
  static_cast<void>(buffer.drain());
  static_cast<void>(buffer.accept(100, blocks(1, std::byte{2})));

  // When
  const std::optional<BufferedExtent> drained = buffer.drain();

  // Then
  ASSERT_TRUE(drained.has_value());
  EXPECT_EQ(drained->start, 100U);
  EXPECT_EQ(drained->data.size(), kLogicalBlockSize);
}

// TU-67-10
TEST(DriveWriteBufferTest, ReportsWherePendingDataStarts) {
  // Given
  DriveWriteBuffer buffer;
  ASSERT_TRUE(buffer.accept(32, blocks(1, std::byte{0x01})).empty());

  // When
  const std::optional<Lba> start = buffer.pending_start();

  // Then
  EXPECT_EQ(start, std::optional<Lba>{32});
}

// TU-67-11
TEST(DriveWriteBufferTest, ReportsNoPendingStartWhenEmpty) {
  // Given
  const DriveWriteBuffer buffer;

  // When
  const std::optional<Lba> start = buffer.pending_start();

  // Then
  EXPECT_FALSE(start.has_value());
}

}  // namespace
}  // namespace rurifs
