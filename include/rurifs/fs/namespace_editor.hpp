#ifndef RURIFS_FS_NAMESPACE_EDITOR_HPP
#define RURIFS_FS_NAMESPACE_EDITOR_HPP

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/journal_sink.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/space_account.hpp"
#include "rurifs/fs/tree_writer.hpp"

namespace rurifs {

struct NewOwner {
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint32_t umask = 0;
};

enum class RenameMode : std::uint8_t { kReplace, kNoReplace };

class NamespaceEditor {
 public:
  NamespaceEditor(SnapshotSource& source, DirtyLayer& dirty, TreeWriter& writer,
                  SpaceAccount& space, FileSystem& filesystem) noexcept;

  NamespaceEditor(const NamespaceEditor&) = delete;
  NamespaceEditor& operator=(const NamespaceEditor&) = delete;

  void set_journal(JournalSink* journal) noexcept;

  [[nodiscard]] Result<InodeAttr> create(Ino parent, std::string_view name, const NewOwner& owner);
  [[nodiscard]] Result<InodeAttr> make_file(Ino parent, std::string_view name,
                                            const NewOwner& owner);
  [[nodiscard]] Result<InodeAttr> make_directory(Ino parent, std::string_view name,
                                                 const NewOwner& owner);
  [[nodiscard]] Result<InodeAttr> make_symlink(Ino parent, std::string_view name,
                                               std::string_view target, const NewOwner& owner);
  [[nodiscard]] Result<InodeAttr> link(Ino ino, Ino parent, std::string_view name);
  [[nodiscard]] Result<void> unlink(Ino parent, std::string_view name);
  [[nodiscard]] Result<void> remove_directory(Ino parent, std::string_view name);
  [[nodiscard]] Result<void> rename(Ino parent, std::string_view name, Ino new_parent,
                                    std::string_view new_name, RenameMode mode);
  [[nodiscard]] Result<void> open(Ino ino);
  [[nodiscard]] bool release(Ino ino);
  [[nodiscard]] Result<void> replay(const NamespaceRecord& record);

 private:
  struct Draft {
    std::map<Ino, std::shared_ptr<const Node>> nodes;
    std::vector<Ino> removed;
    NamespaceChange change;
  };

  struct NewContent {
    FileKind kind = FileKind::kRegular;
    FileContent content;
    std::uint64_t size = 0;
    bool is_opened = false;
  };

  struct RenameRequest {
    Ino parent = 0;
    std::string_view name;
    Ino new_parent = 0;
    std::string_view new_name;
    RenameMode mode = RenameMode::kReplace;
  };

  [[nodiscard]] Result<void> admit_names(const UnrecordedLoad& added);
  [[nodiscard]] Result<void> admit_draft(const EditGuard& edits, const Draft& draft);
  [[nodiscard]] Result<void> admit_replayed(const EditGuard& edits, const Snapshot& snap,
                                            const NamespaceRecord& record, const Draft& draft);
  [[nodiscard]] Result<InodeAttr> add_new(Ino parent, std::string_view name, const NewOwner& owner,
                                          const NewContent& content);
  [[nodiscard]] Result<void> remove(Ino parent, std::string_view name, bool is_directory);
  [[nodiscard]] Result<void> move(const Snapshot& snap, Draft& draft, const RenameRequest& request);
  void apply_move(const Snapshot& snap, Draft& draft, const RenameRequest& request,
                  const DirEntry& entry, const Node* replaced);
  static void put_entry(Draft& draft, const Snapshot& snap, Ino directory, std::string_view name,
                        std::optional<DirEntry> entry, FileTime now);
  static const Node* node_in(const Draft& draft, const Snapshot& snap, Ino ino);
  static void change_links(Draft& draft, const Snapshot& snap, Ino ino, int delta);
  void drop_link(Draft& draft, const Node& node, FileTime now);
  void publish(const EditGuard& edits, const Snapshot& snap, Draft draft);
  [[nodiscard]] static Result<void> replay_entry(Draft& draft, const Snapshot& snap,
                                                 const EntryValue& value, FileTime now);
  [[nodiscard]] Result<InodeAttr> attr_of(Ino ino) const;

  SnapshotSource& source_;
  DirtyLayer& dirty_;
  TreeWriter& writer_;
  SpaceAccount& space_;
  FileSystem& fs_;
  std::unordered_map<Ino, std::uint32_t> open_counts_;
  JournalSink* journal_ = nullptr;  // 変更のログ（無ければ書かない）。要求を受ける前に入れる
};

}  // namespace rurifs

#endif  // RURIFS_FS_NAMESPACE_EDITOR_HPP
