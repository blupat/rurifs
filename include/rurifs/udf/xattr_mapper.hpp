#ifndef RURIFS_UDF_XATTR_MAPPER_HPP
#define RURIFS_UDF_XATTR_MAPPER_HPP

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/types.hpp"

namespace rurifs {

inline constexpr std::string_view kRurifsXattrIdentifier = "*rurifs Linux XATTR";

class XattrMapper {
 public:
  struct Limits {
    std::size_t max_value_bytes = std::size_t{64} * 1024;
  };

  explicit XattrMapper(Logger& logger) noexcept;
  XattrMapper(Logger& logger, Limits limits) noexcept;

  [[nodiscard]] std::vector<XattrEntry> map(std::span<const RawExtendedAttribute> attributes,
                                            const LogicalBlockAddress& location,
                                            ParseFailureLog& failures, std::string_view path) const;

 private:
  Logger& logger_;
  Limits limits_;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_XATTR_MAPPER_HPP
