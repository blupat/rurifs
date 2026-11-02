#ifndef BLURAYFS_FS_XATTR_VIEW_HPP
#define BLURAYFS_FS_XATTR_VIEW_HPP

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "blurayfs/common/result.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/fs/request_context.hpp"

namespace blurayfs {

inline constexpr std::string_view kTrustedXattrPrefix = "trusted.";

class XattrView {
 public:
  XattrView(const Node& node, const RequestContext& context);

  [[nodiscard]] Result<std::size_t> list(std::span<char> out) const;

  [[nodiscard]] Result<std::size_t> get(std::string_view name, std::span<std::byte> out) const;

 private:
  [[nodiscard]] const XattrEntry* find_stored(std::string_view name) const noexcept;

  std::vector<XattrEntry> entries_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_FS_XATTR_VIEW_HPP
