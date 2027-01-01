#ifndef RURIFS_COMMON_CHECKSUM_HPP
#define RURIFS_COMMON_CHECKSUM_HPP

#include <cstddef>
#include <cstdint>
#include <span>

namespace rurifs {

class Crc32c {
 public:
  void add(std::span<const std::byte> data) noexcept;
  [[nodiscard]] std::uint32_t value() const noexcept;

 private:
  std::uint32_t state_ = 0xFFFFFFFFU;
};

[[nodiscard]] std::uint32_t crc32c(std::span<const std::byte> data) noexcept;
[[nodiscard]] std::uint64_t crc64(std::span<const std::byte> data) noexcept;

}  // namespace rurifs

#endif  // RURIFS_COMMON_CHECKSUM_HPP
