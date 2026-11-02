#ifndef BLURAYFS_UDF_BYTE_READER_HPP
#define BLURAYFS_UDF_BYTE_READER_HPP

#include <cstddef>
#include <cstdint>
#include <span>

#include "blurayfs/common/result.hpp"

namespace blurayfs {

class ByteReader {
 public:
  explicit ByteReader(std::span<const std::byte> data) noexcept;

  Result<std::uint8_t> u8();

  Result<std::uint16_t> le16();

  Result<std::uint32_t> le32();

  Result<std::uint64_t> le64();

  Result<std::span<const std::byte>> bytes(std::size_t count);

  Result<void> skip(std::size_t count);

  Result<void> seek(std::size_t offset);

  [[nodiscard]] std::size_t remaining() const noexcept;

  [[nodiscard]] std::size_t position() const noexcept;

  [[nodiscard]] std::size_t size() const noexcept;

 private:
  std::span<const std::byte> data_;
  std::size_t position_ = 0;
};

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_BYTE_READER_HPP
