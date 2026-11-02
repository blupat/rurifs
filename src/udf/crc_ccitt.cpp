#include "blurayfs/udf/crc_ccitt.hpp"

#include <array>

namespace blurayfs {
namespace {

constexpr std::uint16_t kPolynomial = 0x1021;
constexpr std::uint16_t kMsb = 0x8000;
constexpr unsigned int kBitsPerByte = 8;
constexpr std::size_t kTableSize = 256;

consteval std::array<std::uint16_t, kTableSize> make_table() {
  std::array<std::uint16_t, kTableSize> table{};
  // 添字ではなく要素参照で書く。std::array の添字は clang-tidy が
  // 定数式を要求するため (cppcoreguidelines-pro-bounds-constant-array-index)。
  std::size_t index = 0;
  for (std::uint16_t& entry : table) {
    auto value = static_cast<std::uint16_t>(index << kBitsPerByte);
    for (unsigned int bit = 0; bit < kBitsPerByte; ++bit) {
      const bool msb_set = (value & kMsb) != 0;
      value = static_cast<std::uint16_t>(value << 1U);
      if (msb_set) {
        value = static_cast<std::uint16_t>(value ^ kPolynomial);
      }
    }
    entry = value;
    ++index;
  }
  return table;
}

constexpr std::array<std::uint16_t, kTableSize> kTable = make_table();

std::uint16_t table_entry(std::uint8_t index) noexcept {
  const std::span<const std::uint16_t> table{kTable};
  return table[index];
}

}  // namespace

std::uint16_t crc_ccitt(std::span<const std::byte> data) noexcept {
  std::uint16_t crc = 0;
  for (const std::byte value : data) {
    const auto index =
        static_cast<std::uint8_t>((crc >> kBitsPerByte) ^ std::to_integer<std::uint16_t>(value));
    crc = static_cast<std::uint16_t>(static_cast<std::uint16_t>(crc << kBitsPerByte) ^
                                     table_entry(index));
  }
  return crc;
}

}  // namespace blurayfs
