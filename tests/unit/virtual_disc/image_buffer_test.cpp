#include "rurifs/virtual_disc/image_buffer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <span>
#include <utility>

namespace rurifs {
namespace {

constexpr std::size_t kBufferSize = 8192;

// TU-90-01
TEST(ImageBufferTest, DefaultConstructedIsEmpty) {
  // Given
  const ImageBuffer buffer;

  // When
  const std::span<const std::byte> bytes = buffer.bytes();

  // Then
  EXPECT_EQ(buffer.size(), 0U);
  EXPECT_TRUE(bytes.empty());
}

// TU-90-02
TEST(ImageBufferTest, ZeroSizeIsEmpty) {
  // Given
  const ImageBuffer buffer(0);

  // When
  const std::size_t size = buffer.size();

  // Then
  EXPECT_EQ(size, 0U);
}

// TU-90-03
TEST(ImageBufferTest, StartsWithZeros) {
  // Given
  const ImageBuffer buffer(kBufferSize);

  // When
  const std::span<const std::byte> bytes = buffer.bytes();

  // Then
  EXPECT_EQ(bytes.size(), kBufferSize);
  EXPECT_TRUE(std::ranges::all_of(bytes, [](std::byte value) { return value == std::byte{0}; }));
}

// TU-90-04
TEST(ImageBufferTest, KeepsWrittenBytes) {
  // Given
  ImageBuffer buffer(kBufferSize);

  // When
  buffer.bytes().front() = std::byte{0x5A};
  buffer.bytes().back() = std::byte{0xA5};

  // Then
  EXPECT_EQ(buffer.bytes().front(), std::byte{0x5A});
  EXPECT_EQ(buffer.bytes().back(), std::byte{0xA5});
}

// TU-90-05
TEST(ImageBufferTest, IsEmptyWhenMemoryCannotBeReserved) {
  // Given
  constexpr std::size_t kHuge = std::size_t{1} << 60U;

  // When
  const ImageBuffer buffer(kHuge);

  // Then
  EXPECT_EQ(buffer.size(), 0U);
}

// TU-90-06
TEST(ImageBufferTest, MovesTheMemory) {
  // Given
  ImageBuffer source(kBufferSize);
  source.bytes().front() = std::byte{0x11};

  // When
  const ImageBuffer target(std::move(source));

  // Then
  EXPECT_EQ(target.size(), kBufferSize);
  EXPECT_EQ(target.bytes().front(), std::byte{0x11});
}

}  // namespace
}  // namespace rurifs
