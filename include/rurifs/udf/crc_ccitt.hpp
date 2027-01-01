#ifndef RURIFS_UDF_CRC_CCITT_HPP
#define RURIFS_UDF_CRC_CCITT_HPP

#include <cstddef>
#include <cstdint>
#include <span>

namespace rurifs {

[[nodiscard]] std::uint16_t crc_ccitt(std::span<const std::byte> data) noexcept;

}  // namespace rurifs

#endif  // RURIFS_UDF_CRC_CCITT_HPP
