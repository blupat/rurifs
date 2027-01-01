#ifndef RURIFS_FS_TREE_WRITER_HPP
#define RURIFS_FS_TREE_WRITER_HPP

#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rurifs/block/read_order.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/metadata_committer.hpp"

namespace rurifs {

class EditGuard {
 public:
  EditGuard(const EditGuard&) = delete;
  EditGuard(EditGuard&&) = delete;
  EditGuard& operator=(const EditGuard&) = delete;
  EditGuard& operator=(EditGuard&&) = delete;
  ~EditGuard() = default;

 private:
  friend class TreeWriter;

  explicit EditGuard(std::mutex& edits) : held_(edits) {}

  std::unique_lock<std::mutex> held_;
};

// ディレクトリのエントリの変更 1 つ。entry が無ければ名前を除く
struct EntryEdit {
  Ino directory = 0;
  std::string name;
  std::optional<DirEntry> entry;
};

struct NamespaceChange {
  std::uint64_t sequence = 0;
  std::chrono::steady_clock::time_point made;
  std::vector<EntryEdit> edits;
  std::vector<Ino> members;
  std::vector<Ino> removed;
  std::optional<Ino> first;
};

// 記録 1 回の内容
struct Recording {
  Snapshot base;
  Snapshot target;
  std::vector<BlockRange> unused;
  std::vector<BlockRange> allocated;
  std::vector<std::uint64_t> changes;
  std::vector<Ino> first;
  std::uint64_t next_unique_id = 0;
  bool fills_gaps = false;
  std::uint32_t max_gap_writes = 0;
  std::uint64_t fresh_blocks = 0;
  std::uint64_t spare_ecc_blocks = 0;
};

// ノード 1 つの記録に要るもの
struct NodeLoad {
  std::optional<std::uint64_t>
      entry_block;  // File Entry がある ECC ブロックの番号（物理 LBA ÷ 32）
  std::vector<std::uint32_t>
      pieces;                     // 新しく置くもの（ディレクトリの内容を除く）の、続くブロック数
  std::uint32_t list_blocks = 0;  // ディレクトリの内容の全体のブロック数。File Entry に収まれば 0
};

// 記録 1 回の結果。作った File Entry の位置
struct RecordOutcome {
  std::vector<std::pair<Ino, LogicalBlockAddress>> placed;
  std::vector<BlockRange> released;  // 空きに戻したブロック
};

// 記録していない編集の量
struct UnrecordedLoad {
  std::uint64_t nodes = 0;
  std::uint64_t entry_ecc_blocks = 0;      // File Entry がある異なる ECC ブロックの数
  std::uint64_t attribute_ecc_blocks = 0;  // Extended Attribute ICB の内容が占める ECC ブロックの数
  std::uint64_t name_bytes = 0;
  std::uint64_t single_blocks = 0;     // 1 ブロックずつ新しく置くものの数
  std::uint64_t piece_blocks = 0;      // 続けて新しく置くもの（ディレクトリの内容など）のブロック数
  std::uint64_t piece_ecc_blocks = 0;  // 続けて置くものごとに切り上げた ECC ブロックの数の和
  std::uint64_t recording_ecc_blocks = 0;  // 記録の途中のものが使う ECC ブロックの数
};

// 1 ブロックずつ置くもの `singles` 個と、続けて置くものを、1 回の記録で新しく置くのに要る
// ECC ブロックの数
[[nodiscard]] std::uint64_t placed_ecc_blocks(const UnrecordedLoad& load,
                                              std::uint64_t singles) noexcept;

[[nodiscard]] std::uint64_t name_bytes_of(std::string_view name) noexcept;

class TreeWriter {
 public:
  TreeWriter(SnapshotSource& source, MetadataCommitter& committer, DeviceIoLock& lock,
             std::uint64_t next_unique_id);

  [[nodiscard]] EditGuard hold_edits();
  void add_abandoned(const EditGuard& edits, const MetadataTree& next, std::span<const Ino> changed,
                     std::span<const EntryEdit> entries = {});
  // 編集したノードの編集の時刻を、`since` より後にしない
  void date_back(const EditGuard& edits, Ino ino, std::chrono::steady_clock::time_point since);
  void add_unused(const EditGuard& edits, std::span<const BlockRange> unused);
  void add_allocated(const EditGuard& edits, std::span<const DataRun> runs);
  void add_change(const EditGuard& edits, NamespaceChange change);
  [[nodiscard]] std::vector<NamespaceChange> pending_changes(const EditGuard& edits) const;
  [[nodiscard]] Result<std::uint64_t> take_unique_id(const EditGuard& edits);
  [[nodiscard]] bool is_unrecorded(const EditGuard& edits, Ino ino) const;
  // ディスクの File Entry がある ECC ブロックの番号。まだ File Entry が無ければ値が無い
  [[nodiscard]] std::optional<std::uint64_t> entry_ecc_block(const EditGuard& edits, Ino ino) const;
  // 今のバージョンのノードを記録するときに要るもの
  [[nodiscard]] NodeLoad node_load(const EditGuard& edits, Ino ino) const;
  [[nodiscard]] std::vector<Ino> unrecorded_inos(const EditGuard& edits) const;
  [[nodiscard]] Recording begin_record(const EditGuard& edits, std::span<const Ino> selected,
                                       std::span<const std::uint64_t> changes);
  [[nodiscard]] Result<RecordOutcome> record(const Recording& recording, ReadOrder::Turn& turn);
  void end_record(const EditGuard& edits, const Recording& recording, const RecordOutcome* outcome);
  // 記録の後の空きを読み直すときに呼ぶ。それまでは、記録したものを unrecorded_load() に残す
  void settle_recorded(const EditGuard& edits);
  [[nodiscard]] UnrecordedLoad unrecorded_load(const EditGuard& edits) const;
  // 編集を公開した後の unrecorded_load()。足す名前の長さは数え直さない
  [[nodiscard]] UnrecordedLoad load_after(const EditGuard& edits,
                                          std::span<const std::shared_ptr<const Node>> nodes,
                                          std::span<const Ino> removed,
                                          std::span<const EntryEdit> entries) const;
  // 最後に記録したバージョンのノードが、空でない embedded data を持つか
  [[nodiscard]] bool has_embedded_record(const EditGuard& edits, Ino ino) const;
  // inode ごとの、記録していない編集の最も古い時刻
  [[nodiscard]] std::map<Ino, std::chrono::steady_clock::time_point> edit_times(
      const EditGuard& edits) const;
  void reserve_unique_id(const EditGuard& edits, std::uint64_t unique_id);
  [[nodiscard]] IntegrityValues integrity_values(const EditGuard& edits) const;
  [[nodiscard]] Result<void> record_journal_key(const JournalKey& key, ReadOrder::Turn& turn);

 private:
  // 記録していない編集を持つノード 1 つ。since は最も古い編集の時刻
  struct EditedNode {
    std::chrono::steady_clock::time_point since;
    std::optional<std::chrono::steady_clock::time_point> taken;  // 今の編集をすべて記録し始めた時刻
    std::optional<std::uint64_t> entry_block;
    std::uint64_t attribute_ecc_blocks = 0;
    std::optional<std::uint64_t> list_bytes;  // ディレクトリの内容の長さ
    std::uint64_t single_blocks = 0;
    std::uint64_t piece_blocks = 0;
    std::uint64_t piece_ecc_blocks = 0;
  };

  void mark_edited(const EditGuard& edits, const MetadataTree& next, std::span<const Ino> changed,
                   std::span<const EntryEdit> entries);
  [[nodiscard]] EditedNode edited_after(Ino ino, const Node* next,
                                        std::span<const EntryEdit> entries) const;
  [[nodiscard]] std::uint64_t list_bytes_after(const Node& next,
                                               std::span<const EntryEdit> entries) const;
  static void add_load(UnrecordedLoad& load, const EditedNode& edited);
  static void remove_load(UnrecordedLoad& load, const EditedNode& edited);
  [[nodiscard]] std::optional<std::uint64_t> entry_block_of(const Node* node, Ino ino) const;
  void count_edited();
  void count_names(const NamespaceChange& change);
  [[nodiscard]] std::set<Ino> partial_directories(
      std::span<const NamespaceChange* const> chosen,
      const std::unordered_map<Ino, std::shared_ptr<const Node>>& replaced) const;
  [[nodiscard]] std::shared_ptr<const MetadataTree> partial_version(
      const Snapshot& current, std::span<const Ino> selected,
      std::span<const NamespaceChange* const> chosen, std::span<const Ino> removed) const;
  [[nodiscard]] std::shared_ptr<const Node> partial_directory(
      Ino directory, std::span<const NamespaceChange* const> selected, const Snapshot& current,
      const std::unordered_map<Ino, std::shared_ptr<const Node>>& replaced) const;

  SnapshotSource& source_;
  MetadataCommitter& committer_;
  DeviceIoLock& lock_;
  std::mutex edits_;
  Snapshot recorded_;
  Snapshot recording_;
  std::vector<BlockRange> unused_;
  std::vector<BlockRange> allocated_;
  std::deque<NamespaceChange> changes_;
  std::set<std::pair<Ino, std::string>> names_;
  std::uint64_t name_bytes_ = 0;
  std::uint64_t next_sequence_ = 0;
  std::uint64_t next_unique_id_ = 0;
  std::unordered_map<Ino, LogicalBlockAddress> placed_;
  // 記録していない編集を持つノード。since はジャーナルの古い部分を消す境目に使う
  std::unordered_map<Ino, EditedNode> edited_;
  std::set<std::uint64_t> edited_blocks_;
  std::uint64_t recording_ecc_blocks_ = 0;  // 記録の途中のものが使う ECC ブロックの数
  UnrecordedLoad edited_load_;  // edited_ の、Extended Attribute ICB と新しく置くブロックの和
};

}  // namespace rurifs

#endif  // RURIFS_FS_TREE_WRITER_HPP
