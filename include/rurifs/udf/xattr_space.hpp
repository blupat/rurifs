#ifndef RURIFS_UDF_XATTR_SPACE_HPP
#define RURIFS_UDF_XATTR_SPACE_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"

namespace rurifs {

inline constexpr std::size_t kExtendedFileEntryHeadBytes = 216;

// Extended Attribute ICB の内容の断片 1 つ
struct AttributePiece {
  LogicalBlockAddress location;
  std::uint32_t length = 0;
};

[[nodiscard]] std::vector<std::byte> encode_xattr_attribute(std::string_view name,
                                                            std::span<const std::byte> value);

[[nodiscard]] Result<ExtendedAttributeSpaces> with_xattr(
    const ExtendedAttributeSpaces& spaces, std::string_view name,
    std::optional<std::span<const std::byte>> value, std::size_t embedded_room);

[[nodiscard]] Result<std::optional<std::vector<std::byte>>> find_xattr_value(
    std::span<const std::byte> space, std::string_view name);

[[nodiscard]] ExtendedAttributeSpaces new_xattr_spaces(std::span<const XattrEntry> entries,
                                                       std::size_t embedded_room);

void stamp_attribute_header(std::span<std::byte> space, std::uint32_t location) noexcept;

[[nodiscard]] std::vector<std::byte> attribute_icb_entry(std::uint32_t entry_block,
                                                         std::span<const AttributePiece> pieces,
                                                         const Timestamp& recorded);

}  // namespace rurifs

#endif  // RURIFS_UDF_XATTR_SPACE_HPP
