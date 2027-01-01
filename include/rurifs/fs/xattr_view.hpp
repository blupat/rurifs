#ifndef RURIFS_FS_XATTR_VIEW_HPP
#define RURIFS_FS_XATTR_VIEW_HPP

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/request_context.hpp"

namespace rurifs {

inline constexpr std::string_view kTrustedXattrPrefix = "trusted.";

[[nodiscard]] std::vector<XattrEntry> collect_xattrs(const ExtendedAttributeSpaces* spaces,
                                                     Logger& log);

class XattrView {
 public:
  XattrView(const Node& node, const RequestContext& context);

  [[nodiscard]] Result<std::size_t> list(std::span<char> out) const;

  [[nodiscard]] Result<std::size_t> get(std::string_view name, std::span<std::byte> out) const;

 private:
  [[nodiscard]] const XattrEntry* find_stored(std::string_view name) const noexcept;

  std::vector<XattrEntry> entries_;
  InodeAttr attr_;
};

}  // namespace rurifs

#endif  // RURIFS_FS_XATTR_VIEW_HPP
