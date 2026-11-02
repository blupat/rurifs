#ifndef BLURAYFS_UDF_CRC_CCITT_HPP
#define BLURAYFS_UDF_CRC_CCITT_HPP

#include <cstddef>
#include <cstdint>
#include <span>

namespace blurayfs {

[[nodiscard]] std::uint16_t crc_ccitt(std::span<const std::byte> data) noexcept;

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_CRC_CCITT_HPP
