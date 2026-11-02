#include "blurayfs/device/optical_device.hpp"

namespace blurayfs {

std::uint16_t scsi_be16(std::span<const std::byte> data, std::size_t offset) noexcept {
  std::uint16_t value = 0;
  for (std::size_t index = 0; index < 2; ++index) {
    value = static_cast<std::uint16_t>(value << 8U);
    value = static_cast<std::uint16_t>(value | std::to_integer<std::uint8_t>(data[offset + index]));
  }
  return value;
}

std::uint32_t scsi_be32(std::span<const std::byte> data, std::size_t offset) noexcept {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value <<= 8U;
    value |= std::to_integer<std::uint8_t>(data[offset + index]);
  }
  return value;
}

void scsi_put_be16(std::span<std::byte> out, std::size_t offset, std::uint16_t value) noexcept {
  out[offset] = static_cast<std::byte>((value >> 8U) & 0xFFU);
  out[offset + 1] = static_cast<std::byte>(value & 0xFFU);
}

void scsi_put_be32(std::span<std::byte> out, std::size_t offset, std::uint32_t value) noexcept {
  for (std::size_t index = 0; index < 4; ++index) {
    const auto shift = static_cast<unsigned>((3 - index) * 8);
    out[offset + index] = static_cast<std::byte>((value >> shift) & 0xFFU);
  }
}

}  // namespace blurayfs
