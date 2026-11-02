#include "blurayfs/udf/byte_reader.hpp"

#include <optional>
#include <string>

namespace blurayfs {
namespace {

constexpr unsigned int kBitsPerByte = 8;

std::uint64_t assemble_little_endian(std::span<const std::byte> raw) noexcept {
  std::uint64_t value = 0;
  for (std::size_t index = raw.size(); index > 0; --index) {
    value = (value << kBitsPerByte) | std::to_integer<std::uint64_t>(raw[index - 1]);
  }
  return value;
}

Error truncated(std::size_t requested, std::size_t available) {
  return Error{.code = ErrorCode::kTruncatedDescriptor,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "descriptor ends before the requested field (requested " +
                         std::to_string(requested) + " bytes, " + std::to_string(available) +
                         " available)"};
}

}  // namespace

ByteReader::ByteReader(std::span<const std::byte> data) noexcept : data_(data) {}

Result<std::span<const std::byte>> ByteReader::bytes(std::size_t count) {
  // `position_ + count` で比較すると加算があふれる。残量と比べる。
  if (count > remaining()) {
    return truncated(count, remaining());
  }
  const std::span<const std::byte> slice = data_.subspan(position_, count);
  position_ += count;
  return slice;
}

Result<std::uint8_t> ByteReader::u8() {
  Result<std::span<const std::byte>> raw = bytes(1);
  const std::span<const std::byte>* slice = raw.value_or_null();
  if (slice == nullptr) {
    return *raw.error_if_failed();
  }
  return static_cast<std::uint8_t>(assemble_little_endian(*slice));
}

Result<std::uint16_t> ByteReader::le16() {
  Result<std::span<const std::byte>> raw = bytes(2);
  const std::span<const std::byte>* slice = raw.value_or_null();
  if (slice == nullptr) {
    return *raw.error_if_failed();
  }
  return static_cast<std::uint16_t>(assemble_little_endian(*slice));
}

Result<std::uint32_t> ByteReader::le32() {
  Result<std::span<const std::byte>> raw = bytes(4);
  const std::span<const std::byte>* slice = raw.value_or_null();
  if (slice == nullptr) {
    return *raw.error_if_failed();
  }
  return static_cast<std::uint32_t>(assemble_little_endian(*slice));
}

Result<std::uint64_t> ByteReader::le64() {
  Result<std::span<const std::byte>> raw = bytes(8);
  const std::span<const std::byte>* slice = raw.value_or_null();
  if (slice == nullptr) {
    return *raw.error_if_failed();
  }
  return assemble_little_endian(*slice);
}

Result<void> ByteReader::skip(std::size_t count) {
  if (count > remaining()) {
    return truncated(count, remaining());
  }
  position_ += count;
  return {};
}

Result<void> ByteReader::seek(std::size_t offset) {
  if (offset > data_.size()) {
    return truncated(offset, data_.size());
  }
  position_ = offset;
  return {};
}

std::size_t ByteReader::remaining() const noexcept { return data_.size() - position_; }

std::size_t ByteReader::position() const noexcept { return position_; }

std::size_t ByteReader::size() const noexcept { return data_.size(); }

}  // namespace blurayfs
