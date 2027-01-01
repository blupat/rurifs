#ifndef RURIFS_FS_JOURNAL_REPLAYER_HPP
#define RURIFS_FS_JOURNAL_REPLAYER_HPP

#include <cstdint>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/fs/space_account.hpp"
#include "rurifs/fs/xattr_editor.hpp"

namespace rurifs {

struct ReplayOutcome {
  bool is_complete = true;                  // 空きが足りずに途中でやめていないか
  std::size_t failed = 0;                   // 戻せなかったレコードの数
  std::string first_failure;                // 最初に戻せなかったレコードと理由
  std::vector<DirectoryName> second_names;  // 戻した変更で書き直されない、2 つ目の名前
};

class JournalReplayer {
 public:
  JournalReplayer(FileSystem& filesystem, FileEditor& files, NamespaceEditor& namespaces,
                  XattrEditor& xattrs, Flusher& flusher, SpaceAccount& space,
                  Logger& logger) noexcept;

  // 空きが足りない操作が出たら、そこでやめる
  [[nodiscard]] ReplayOutcome replay(std::span<const Sequenced<ChangeRecord>> records,
                                     std::span<const DirectoryName> second_names);

  // レコード 1 つを戻す（種類ごと）。戻せなければ Error と対象の inode 番号
  [[nodiscard]] Result<void> operator()(const DataRecord& record);
  [[nodiscard]] Result<void> operator()(const NamespaceRecord& record);
  [[nodiscard]] Result<void> operator()(const AttributeRecord& record);
  [[nodiscard]] Result<void> operator()(const AllocateRecord& record);
  [[nodiscard]] Result<void> operator()(const NodeRecord& record);
  [[nodiscard]] Result<void> operator()(const BeginMarker& record);
  [[nodiscard]] Result<void> operator()(const StopMarker& record);
  [[nodiscard]] Result<void> operator()(const RecordedMarker& record);

 private:
  // レコード 1 つの、後のレコードをすべて戻した後の見込み
  struct Outlook {
    std::vector<ByteRange> remaining;  // 書き込まれたデータのうち、残る部分
    bool is_removed_later = false;     // 対象のファイルが後で除かれるか
  };

  [[nodiscard]] static std::vector<Outlook> outlook_of(
      std::span<const Sequenced<ChangeRecord>> records);
  [[nodiscard]] bool fits_when_skipping(std::span<const Sequenced<ChangeRecord>> records,
                                        std::span<const Outlook> outlook);
  [[nodiscard]] Result<void> write_parts(const DataRecord& record,
                                         std::span<const ByteRange> parts);
  [[nodiscard]] bool may_run_short(std::span<const Sequenced<ChangeRecord>> records);
  [[nodiscard]] bool is_already_there(const DataRecord& record);
  void note_failure(const Sequenced<ChangeRecord>& record, const std::string& reason);

  FileSystem& fs_;
  FileEditor& files_;
  NamespaceEditor& namespaces_;
  XattrEditor& xattrs_;
  Flusher& flusher_;
  SpaceAccount& space_;
  Logger& logger_;
  std::set<Ino> written_files_;
  std::uint64_t written_bytes_ = 0;
  bool compares_ = false;  // 今の内容と同じ書き込みを除くか
  ReplayOutcome outcome_;
};

// レコードの対象の inode 番号（ログに出す）。名前空間の変更は最初のエントリのディレクトリ
[[nodiscard]] Ino target_of(const ChangeRecord& record);

}  // namespace rurifs

#endif  // RURIFS_FS_JOURNAL_REPLAYER_HPP
