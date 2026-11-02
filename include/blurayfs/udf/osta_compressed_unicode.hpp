#ifndef BLURAYFS_UDF_OSTA_COMPRESSED_UNICODE_HPP
#define BLURAYFS_UDF_OSTA_COMPRESSED_UNICODE_HPP

#include <cstddef>
#include <span>
#include <string>

#include "blurayfs/common/result.hpp"

namespace blurayfs {

struct OstaCompressedUnicode {
  [[nodiscard]] static Result<std::string> decode_cs0(std::span<const std::byte> data);

  [[nodiscard]] static Result<std::string> decode_dstring(std::span<const std::byte> field);
};

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_OSTA_COMPRESSED_UNICODE_HPP
