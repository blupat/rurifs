#include "blurayfs/block/chunk.hpp"

#include <gtest/gtest.h>

#include <cstddef>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/types.hpp"

namespace blurayfs {
namespace {

constexpr std::size_t kKib = 1024;

// TU-30-01
TEST(ChunkTest, ZeroBytesBecomesOneEccBlock) {
  EXPECT_EQ(ChunkSize::from_bytes(0).bytes(), kEccBlockSize);
}

// TU-30-02
TEST(ChunkTest, JustBelowOneEccBlockBecomesOneEccBlock) {
  EXPECT_EQ(ChunkSize::from_bytes(kEccBlockSize - 1).bytes(), kEccBlockSize);
}

// TU-30-03
TEST(ChunkTest, NonMultipleIsRoundedDown) {
  EXPECT_EQ(ChunkSize::from_bytes(100 * kKib).bytes(), kEccBlockSize);
}

// TU-30-04
TEST(ChunkTest, MultipleIsKept) {
  EXPECT_EQ(ChunkSize::from_bytes(128 * kKib).bytes(), 128 * kKib);
}

// TU-30-05
TEST(ChunkTest, TransferUnitIsLimitedByTheDevice) {
  const auto result = TransferUnit::create(ChunkSize::from_bytes(1024 * kKib), 128);

  const TransferUnit* transfer = result.value_or_null();
  ASSERT_NE(transfer, nullptr);
  EXPECT_EQ(transfer->bytes(), 256 * kKib);
}

// TU-30-06
TEST(ChunkTest, TransferUnitIsLimitedByTheChunkSize) {
  const auto result = TransferUnit::create(ChunkSize::from_bytes(128 * kKib), 128);

  const TransferUnit* transfer = result.value_or_null();
  ASSERT_NE(transfer, nullptr);
  EXPECT_EQ(transfer->bytes(), 128 * kKib);
}

// TU-30-07
TEST(ChunkTest, TransferUnitIsRoundedDownToAnEccBlock) {
  const auto result = TransferUnit::create(ChunkSize::from_bytes(1024 * kKib), 40);

  const TransferUnit* transfer = result.value_or_null();
  ASSERT_NE(transfer, nullptr);
  EXPECT_EQ(transfer->bytes(), kEccBlockSize);
}

// TU-30-08
TEST(ChunkTest, DeviceBelowOneEccBlockIsRejected) {
  const auto result = TransferUnit::create(ChunkSize::from_bytes(1024 * kKib), 31);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedDevice);
}

// TU-30-09
TEST(ChunkTest, UnknownDeviceLimitIsRejected) {
  const auto result = TransferUnit::create(ChunkSize::from_bytes(1024 * kKib), 0);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedDevice);
}

// TU-30-10
TEST(ChunkTest, ExactlyOneEccBlockIsAccepted) {
  const auto result = TransferUnit::create(ChunkSize::from_bytes(1024 * kKib), 32);

  const TransferUnit* transfer = result.value_or_null();
  ASSERT_NE(transfer, nullptr);
  EXPECT_EQ(transfer->bytes(), kEccBlockSize);
}

// TU-30-11
TEST(ChunkTest, TransferUnitReportsBlockCount) {
  const auto result = TransferUnit::create(ChunkSize::from_bytes(128 * kKib), 128);

  const TransferUnit* transfer = result.value_or_null();
  ASSERT_NE(transfer, nullptr);
  EXPECT_EQ(transfer->blocks(), (128 * kKib) / kLogicalBlockSize);
}

// TU-30-12
TEST(ChunkTest, ByteLengthCountsWholeBlocks) {
  const Chunk chunk{.start_lba = 10, .block_count = 3};

  EXPECT_EQ(chunk.byte_length(), 3U * kLogicalBlockSize);
}

}  // namespace
}  // namespace blurayfs
