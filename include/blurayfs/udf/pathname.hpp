#ifndef BLURAYFS_UDF_PATHNAME_HPP
#define BLURAYFS_UDF_PATHNAME_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "blurayfs/common/result.hpp"
#include "blurayfs/udf/byte_reader.hpp"

namespace blurayfs {

struct PathComponentHeader {
  std::uint8_t component_type = 0;
  std::uint8_t id_length = 0;
  std::uint16_t file_version = 0;
};

[[nodiscard]] Result<PathComponentHeader> read_component_header(ByteReader& reader);

[[nodiscard]] Result<std::string> decode_pathname(std::span<const std::byte> raw);

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_PATHNAME_HPP
