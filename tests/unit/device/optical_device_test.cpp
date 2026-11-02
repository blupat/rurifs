#include "blurayfs/device/optical_device.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <span>

namespace blurayfs {
namespace {

// TU-23-01
TEST(CommandOutcomeTest, DefaultsToGoodStatusWithoutSense) {
  const CommandOutcome outcome;
  EXPECT_EQ(outcome.status, kScsiStatusGood);
  EXPECT_FALSE(outcome.sense.has_value());
  EXPECT_EQ(outcome.transferred, 0U);
}

// TU-23-02
TEST(DeviceCapabilitiesTest, DefaultsToUnknownLimit) {
  const DeviceCapabilities capabilities;
  EXPECT_EQ(capabilities.max_transfer_blocks, 0U);

  const Capacity capacity;
  EXPECT_EQ(capacity.last_lba, 0U);
  EXPECT_EQ(capacity.block_length, 0U);
}

// TU-23-03
TEST(DataBufferTest, DefaultsToNoTransfer) {
  const DataBuffer data;
  EXPECT_EQ(data.direction, DataBuffer::Direction::kNone);
  EXPECT_TRUE(data.buffer.empty());
}

// TU-23-04
TEST(DataBufferTest, CarriesDirectionAndRegion) {
  std::array<std::byte, 4> storage{};
  const DataBuffer data{DataBuffer::Direction::kFromDevice, std::span{storage}};

  EXPECT_EQ(data.direction, DataBuffer::Direction::kFromDevice);
  EXPECT_EQ(data.buffer.size(), storage.size());
  EXPECT_EQ(data.buffer.data(), storage.data());
}

}  // namespace
}  // namespace blurayfs
