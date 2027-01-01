#ifndef RURIFS_FS_XATTR_EDITOR_HPP
#define RURIFS_FS_XATTR_EDITOR_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/journal_sink.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/space_account.hpp"
#include "rurifs/fs/tree_writer.hpp"

namespace rurifs {

enum class XattrSetMode : std::uint8_t { kAny, kCreate, kReplace };

[[nodiscard]] std::size_t attribute_room(const Node& node);

class XattrEditor {
 public:
  XattrEditor(SnapshotSource& source, TreeWriter& writer, SpaceAccount& space,
              Logger& logger) noexcept;

  void set_journal(JournalSink* journal) noexcept;

  [[nodiscard]] Result<void> set(Ino ino, std::string_view name, std::span<const std::byte> value,
                                 XattrSetMode mode);
  [[nodiscard]] Result<void> remove(Ino ino, std::string_view name);
  [[nodiscard]] Result<void> replay(const NodeRecord& record);

 private:
  [[nodiscard]] Result<void> apply(Ino ino, std::string_view name,
                                   std::optional<std::span<const std::byte>> value,
                                   XattrSetMode mode);
  [[nodiscard]] Result<void> admit(const EditGuard& edits, const Node& node,
                                   const std::shared_ptr<const Node>& next);

  SnapshotSource& source_;
  TreeWriter& writer_;
  SpaceAccount& space_;
  Logger& logger_;
  JournalSink* journal_ = nullptr;  // 変更のログ（無ければ書かない）。要求を受ける前に入れる
};

}  // namespace rurifs

#endif  // RURIFS_FS_XATTR_EDITOR_HPP
