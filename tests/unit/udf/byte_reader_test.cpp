#include "blurayfs/udf/byte_reader.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace blurayfs {
namespace {

constexpr std::array<std::byte, 8> kSequence{std::byte{0x01}, std::byte{0x02}, std::byte{0x03},
                                             std::byte{0x04}, std::byte{0x05}, std::byte{0x06},
                                             std::byte{0x07}, std::byte{0x08}};

// TU-13-01
TEST(ByteReaderTest, ReadsLittleEndianValues) {
  ByteReader reader{kSequence};

  const Result<std::uint8_t> first_read = reader.u8();
  const std::uint8_t* first = first_read.value_or_null();
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(*first, 0x01);
  EXPECT_EQ(reader.position(), 1U);

  const Result<std::uint16_t> second_read = reader.le16();
  const std::uint16_t* second = second_read.value_or_null();
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(*second, 0x0302);

  const Result<std::uint32_t> third_read = reader.le32();
  const std::uint32_t* third = third_read.value_or_null();
  ASSERT_NE(third, nullptr);
  EXPECT_EQ(*third, 0x07060504U);

  EXPECT_EQ(reader.remaining(), 1U);
  EXPECT_EQ(reader.size(), 8U);
}

// TU-13-16
TEST(ByteReaderTest, ReadsSixtyFourBitValue) {
  ByteReader reader{kSequence};

  const Result<std::uint64_t> read = reader.le64();

  const std::uint64_t* value = read.value_or_null();
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(*value, 0x0807060504030201ULL);
  EXPECT_EQ(reader.remaining(), 0U);
}

// TU-13-02
TEST(ByteReaderTest, RejectsReadFromEmptyBuffer) {
  ByteReader reader{std::span<const std::byte>{}};

  const Result<std::uint8_t> read = reader.u8();

  const Error* error = read.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
  EXPECT_FALSE(error->detail.empty());
}

// TU-13-03
TEST(ByteReaderTest, RejectsSixteenBitReadOneByteShort) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(1)};

  const Result<std::uint16_t> read = reader.le16();

  const Error* error = read.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
  EXPECT_EQ(reader.position(), 0U) << "失敗時に位置を進めてはならない";
}

// TU-13-04
TEST(ByteReaderTest, AcceptsSixteenBitReadAtExactBoundary) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(2)};

  const Result<std::uint16_t> read = reader.le16();

  const std::uint16_t* value = read.value_or_null();
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(*value, 0x0201);
  EXPECT_EQ(reader.remaining(), 0U);
}

// TU-13-05
TEST(ByteReaderTest, RejectsThirtyTwoBitReadOneByteShort) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(3)};

  const Result<std::uint32_t> read = reader.le32();

  const Error* error = read.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-13-06
TEST(ByteReaderTest, RejectsSixtyFourBitReadOneByteShort) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(7)};

  const Result<std::uint64_t> read = reader.le64();

  const Error* error = read.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-13-07
TEST(ByteReaderTest, ReturnsRequestedSlice) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(4)};

  const Result<std::span<const std::byte>> read = reader.bytes(4);

  const std::span<const std::byte>* slice = read.value_or_null();
  ASSERT_NE(slice, nullptr);
  ASSERT_EQ(slice->size(), 4U);
  EXPECT_EQ((*slice)[0], std::byte{0x01});
  EXPECT_EQ((*slice)[3], std::byte{0x04});
  EXPECT_EQ(reader.remaining(), 0U);
}

// TU-13-08
TEST(ByteReaderTest, RejectsSliceLongerThanBuffer) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(4)};

  const Result<std::span<const std::byte>> read = reader.bytes(5);

  const Error* error = read.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
  EXPECT_EQ(reader.position(), 0U);
}

// TU-13-09
TEST(ByteReaderTest, ReturnsEmptySliceWithoutAdvancing) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(4)};

  const Result<std::span<const std::byte>> read = reader.bytes(0);

  const std::span<const std::byte>* slice = read.value_or_null();
  ASSERT_NE(slice, nullptr);
  EXPECT_TRUE(slice->empty());
  EXPECT_EQ(reader.position(), 0U);
}

// TU-13-10
TEST(ByteReaderTest, SkipsRequestedCount) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(4)};

  ASSERT_TRUE(reader.skip(2));

  EXPECT_EQ(reader.remaining(), 2U);
  EXPECT_EQ(reader.position(), 2U);
}

// TU-13-11
TEST(ByteReaderTest, RejectsSkipBeyondEnd) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(4)};

  const Result<void> outcome = reader.skip(5);

  const Error* error = outcome.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
  EXPECT_EQ(reader.position(), 0U);
}

// TU-13-12
TEST(ByteReaderTest, SeeksToExactEnd) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(4)};

  ASSERT_TRUE(reader.seek(4));

  EXPECT_EQ(reader.remaining(), 0U);
  EXPECT_EQ(reader.position(), 4U);
}

// TU-13-13
TEST(ByteReaderTest, RejectsSeekBeyondEnd) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(4)};

  const Result<void> outcome = reader.seek(5);

  const Error* error = outcome.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTruncatedDescriptor);
}

// TU-13-14
TEST(ByteReaderTest, SeeksBackToStart) {
  ByteReader reader{std::span<const std::byte>{kSequence}.first(4)};
  ASSERT_TRUE(reader.skip(3));

  ASSERT_TRUE(reader.seek(0));

  EXPECT_EQ(reader.position(), 0U);
  const Result<std::uint8_t> read = reader.u8();
  const std::uint8_t* value = read.value_or_null();
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(*value, 0x01);
}

// TU-13-15
TEST(ByteReaderTest, DoesNotSignExtendHighBytes) {
  std::array<std::byte, 8> filled{};
  filled.fill(std::byte{0xFF});
  ByteReader reader{filled};

  const Result<std::uint64_t> read = reader.le64();

  const std::uint64_t* value = read.value_or_null();
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(*value, 0xFFFFFFFFFFFFFFFFULL);
}

}  // namespace
}  // namespace blurayfs
