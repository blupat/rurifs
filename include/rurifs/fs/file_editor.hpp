#ifndef RURIFS_FS_FILE_EDITOR_HPP
#define RURIFS_FS_FILE_EDITOR_HPP

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/attr_change.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/extent_edit.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/space_account.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/udf/metadata_committer.hpp"

namespace rurifs {

class FileEditor {
 public:
  FileEditor(SnapshotSource& source, DirtyLayer& dirty, TreeWriter& writer,
             MetadataCommitter& committer, SpaceAccount& space, FileSystem& filesystem,
             Statistics& statistics, std::uint32_t max_extents) noexcept;

  [[nodiscard]] Result<InodeAttr> set_attributes(Ino ino, const AttrChange& change);
  [[nodiscard]] Result<void> allocate(Ino ino, FallocateMode mode, std::uint64_t offset,
                                      std::uint64_t length);

 private:
  struct Draft {
    InodeAttr attr;
    std::vector<FileExtent> extents;
    std::uint64_t size = 0;
    std::vector<DirtyLayer::DirtyStep> steps;
    std::vector<ByteRange> reserved;  // 予約する穴。admit() が割り当てる
    std::vector<DataRun> runs;
    std::vector<BlockRange> unused;
    std::optional<FileTime> access;
    std::optional<FileTime> modify;
    std::optional<FileTime> attribute;
    std::optional<std::shared_ptr<const ExtendedAttributeSpaces>> spaces;
  };

  [[nodiscard]] Result<Draft> draft_of(Ino ino, const Node& node, bool is_resize);
  static void cover_tail(Draft& draft, std::uint64_t recorded);
  [[nodiscard]] Result<void> check_growth(const Draft& draft, std::uint64_t length) const;
  [[nodiscard]] Result<void> resize(Draft& draft, std::uint64_t size) const;
  [[nodiscard]] Result<void> grow(Draft& draft, std::uint64_t size) const;
  static void prepare_tail(Draft& draft);
  [[nodiscard]] Result<void> reserve(Draft& draft, std::uint64_t begin, std::uint64_t end) const;
  [[nodiscard]] Result<void> reserve_write_once(std::uint64_t begin, std::uint64_t end) const;
  static void zero(Draft& draft, std::uint64_t begin, std::uint64_t end);
  [[nodiscard]] Result<void> apply_mode(Draft& draft, FallocateMode mode, std::uint64_t offset,
                                        std::uint64_t length);
  [[nodiscard]] Result<void> apply_allocate(Draft& draft, FallocateMode mode, std::uint64_t offset,
                                            std::uint64_t length);
  [[nodiscard]] Result<void> admit(const SpaceAccount::Change& change, Ino ino, const Node& node,
                                   Draft& draft);
  void publish(const EditGuard& edits, const SpaceAccount::Change& change, const Snapshot& snap,
               Ino ino, const Node& node, Draft& draft, bool has_content,
               const ChangeRecord& record);

  [[nodiscard]] Result<void> admit_or_recount(const SpaceAccount::Change& change, Ino ino,
                                              const Node& node, Draft& draft);
  [[nodiscard]] Result<void> admit_attributes(const EditGuard& edits,
                                              const SpaceAccount::Change& change, const Node& node,
                                              const Draft& draft);
  [[nodiscard]] static Result<void> sync_acl(const Node& node, std::uint32_t mode, Draft& draft);

  SnapshotSource& source_;
  DirtyLayer& dirty_;
  TreeWriter& writer_;
  MetadataCommitter& committer_;
  SpaceAccount& space_;
  FileSystem& fs_;
  Statistics& statistics_;
  std::uint32_t max_extents_;
};

}  // namespace rurifs

#endif  // RURIFS_FS_FILE_EDITOR_HPP
