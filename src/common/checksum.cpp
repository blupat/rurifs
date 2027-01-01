#include "rurifs/common/checksum.hpp"

#include <array>

namespace rurifs {
namespace {

// ビットを反転して計算するので、多項式 0x1EDC6F41 を反転した値を使う
constexpr std::uint32_t kCrc32cReflected = 0x82F63B78U;
constexpr std::uint64_t kCrc64Polynomial = 0x42F0E1EBA9EA3693ULL;
constexpr std::size_t kTableSize = 256;
constexpr int kBitsPerByte = 8;

consteval std::array<std::uint32_t, kTableSize> make_crc32c_table() {
  std::array<std::uint32_t, kTableSize> table{};
  for (std::size_t index = 0; index < kTableSize; ++index) {
    auto value = static_cast<std::uint32_t>(index);
    for (int bit = 0; bit < kBitsPerByte; ++bit) {
      const std::uint32_t mask = 0U - (value & 1U);
      value = (value >> 1U) ^ (kCrc32cReflected & mask);
    }
    table.at(index) = value;
  }
  return table;
}

consteval std::array<std::uint64_t, kTableSize> make_crc64_table() {
  std::array<std::uint64_t, kTableSize> table{};
  for (std::size_t index = 0; index < kTableSize; ++index) {
    std::uint64_t value = static_cast<std::uint64_t>(index) << 56U;
    for (int bit = 0; bit < kBitsPerByte; ++bit) {
      const std::uint64_t mask = 0ULL - (value >> 63U);
      value = (value << 1U) ^ (kCrc64Polynomial & mask);
    }
    table.at(index) = value;
  }
  return table;
}

constexpr std::array<std::uint32_t, kTableSize> kCrc32cTable = make_crc32c_table();
constexpr std::array<std::uint64_t, kTableSize> kCrc64Table = make_crc64_table();

}  // namespace

void Crc32c::add(std::span<const std::byte> data) noexcept {
  std::uint32_t crc = state_;
  for (const std::byte value : data) {
    const auto index =
        static_cast<std::size_t>((crc ^ std::to_integer<std::uint32_t>(value)) & 0xFFU);
    crc = (crc >> 8U) ^ kCrc32cTable.at(index);
  }
  state_ = crc;
}

std::uint32_t Crc32c::value() const noexcept { return state_ ^ 0xFFFFFFFFU; }

std::uint32_t crc32c(std::span<const std::byte> data) noexcept {
  Crc32c crc;
  crc.add(data);
  return crc.value();
}

std::uint64_t crc64(std::span<const std::byte> data) noexcept {
  std::uint64_t crc = 0;
  for (const std::byte value : data) {
    const auto index =
        static_cast<std::size_t>(((crc >> 56U) ^ std::to_integer<std::uint64_t>(value)) & 0xFFU);
    crc = (crc << 8U) ^ kCrc64Table.at(index);
  }
  return crc;
}

}  // namespace rurifs
