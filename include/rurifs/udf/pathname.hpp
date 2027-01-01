#ifndef RURIFS_UDF_PATHNAME_HPP
#define RURIFS_UDF_PATHNAME_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/udf/byte_reader.hpp"

namespace rurifs {

struct PathComponentHeader {
  std::uint8_t component_type = 0;
  std::uint8_t id_length = 0;
  std::uint16_t file_version = 0;
};

[[nodiscard]] Result<PathComponentHeader> read_component_header(ByteReader& reader);

[[nodiscard]] Result<std::string> decode_pathname(std::span<const std::byte> raw);

[[nodiscard]] Result<std::vector<std::byte>> encode_pathname(std::string_view path);

inline constexpr std::size_t kMaxEmbeddedPathBytes = 1832;

}  // namespace rurifs

#endif  // RURIFS_UDF_PATHNAME_HPP
