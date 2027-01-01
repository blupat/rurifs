#ifndef RURIFS_UDF_OSTA_COMPRESSED_UNICODE_HPP
#define RURIFS_UDF_OSTA_COMPRESSED_UNICODE_HPP

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/result.hpp"

namespace rurifs {

struct OstaCompressedUnicode {
  [[nodiscard]] static Result<std::string> decode_cs0(std::span<const std::byte> data);

  [[nodiscard]] static Result<std::string> decode_dstring(std::span<const std::byte> field);

  [[nodiscard]] static Result<std::vector<std::byte>> encode_cs0(std::string_view text);

  [[nodiscard]] static Result<std::vector<std::byte>> encode_dstring(std::string_view text,
                                                                     std::size_t field_size);
};

}  // namespace rurifs

#endif  // RURIFS_UDF_OSTA_COMPRESSED_UNICODE_HPP
