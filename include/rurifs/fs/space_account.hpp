#ifndef RURIFS_FS_SPACE_ACCOUNT_HPP
#define RURIFS_FS_SPACE_ACCOUNT_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/extent_edit.hpp"
#include "rurifs/fs/flush_plan.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/udf/metadata_committer.hpp"

namespace rurifs {

// 予約に場所を割り当てた結果。extents は予約の種別 1 のエクステント
struct PlacedReservation {
  std::vector<FileExtent> extents;
  std::vector<DataRun> runs;
  std::vector<BlockRange> unused;
};

class SpaceAccount {
 public:
  class Change {
   public:
    Change(const Change&) = delete;
    Change(Change&&) = delete;
    Change& operator=(const Change&) = delete;
    Change& operator=(Change&&) = delete;
    ~Change() = default;

   private:
    friend class SpaceAccount;

    explicit Change(std::mutex& mutex) : held_(mutex) {}

    std::unique_lock<std::mutex> held_;
  };

  SpaceAccount(const DirtyLayer& dirty, const SnapshotSource& source, MetadataCommitter& committer,
               std::uint32_t max_extents, bool packs_tails);

  SpaceAccount(const SpaceAccount&) = delete;
  SpaceAccount& operator=(const SpaceAccount&) = delete;
  SpaceAccount(SpaceAccount&&) = delete;
  SpaceAccount& operator=(SpaceAccount&&) = delete;
  ~SpaceAccount() = default;

  [[nodiscard]] Change begin_change();
  [[nodiscard]] bool admits_write(const Change& change, Ino ino, std::uint64_t offset,
                                  std::uint64_t length);
  // steps は公開するときに dirty 層へ行う手順、placed は place() で割り当てた ECC ブロックの数
  [[nodiscard]] bool admits_node(const Change& change, Ino ino, const Node& edited,
                                 std::span<const DirtyLayer::DirtyStep> steps,
                                 std::uint64_t placed);
  [[nodiscard]] bool admits_load(const Change& change, const UnrecordedLoad& added);
  // 編集の後の、記録していない編集の量 `load` を、余裕分も使って記録できるか
  [[nodiscard]] bool admits_edit(const Change& change, const UnrecordedLoad& load);
  [[nodiscard]] SpaceNeed flush_need();
  // tried は成功したラウンドが空きのために行ったこと。refresh() の後に、同じ change で呼ぶ
  void note_flush(const Change& change, SpaceNeed tried, bool was_freed);
  [[nodiscard]] std::uint64_t free_blocks();
  [[nodiscard]] std::uint64_t round_limit() const;
  // ジャーナルから戻す間は真にする
  void set_restoring(bool is_restoring);
  // 実際の空きが余裕分より少ないか
  [[nodiscard]] bool is_tight() const;
  void touch(const Change& change, Ino ino);
  void replace(const Change& change, const Snapshot& before, const MetadataTree& next,
               std::span<const Ino> changed, const UnrecordedLoad& load);
  void add_unused(const Change& change, std::span<const BlockRange> unused);
  void hold_node(const Change& change, Ino ino, std::shared_ptr<const Node> node);
  void take(const Change& change, std::uint64_t ecc_blocks);
  // 予約が載る区切りを新しい ECC ブロックへ移した数を引き、その数を返す。公開と同じ change
  // で呼ぶ
  [[nodiscard]] std::uint64_t take_moved(const Change& change, std::span<const FileExtent> extents,
                                         const FlushRange& range);
  void refresh(const Change& change, std::span<const BlockRange> released,
               const UnrecordedLoad& load, std::span<const Ino> unrecorded);
  [[nodiscard]] Result<PlacedReservation> place(const Change& change,
                                                std::span<const ByteRange> ranges);
  // place() で割り当てた run を、使わずに空きへ戻す
  void give_back(const Change& change, std::span<const DataRun> runs);

 private:
  // ファイル 1 つが要る量
  struct FileDemand {
    EccDemand data;
    std::uint64_t descriptors = 0;  // エクステントの一覧の論理ブロックの数
    std::uint64_t overwritten = 0;  // 書き直すと空く ECC ブロックの数
    std::optional<std::uint32_t> entry_block;
    bool is_dirty = false;
  };
  // flush_need() が数え直して kNone を返したときの値
  struct QuietPoint {
    std::uint64_t returning = 0;  // 全体が空く ECC ブロックと、dirty が触れた ECC ブロックの数の和
    std::int64_t base = 0;
    [[nodiscard]] bool operator==(const QuietPoint&) const = default;
  };

  [[nodiscard]] FileDemand demand_of(Ino ino, const Node* edited, std::optional<ByteRange> extra,
                                     std::span<const DirtyLayer::DirtyStep> steps) const;
  static void count_data(FileDemand& demand, const FilePlan& plan,
                         std::span<const FileExtent> extents,
                         std::span<const std::uint64_t> covering, const DataArea& area);
  void put(Ino ino, const FileDemand& demand);
  void count_entry(const FileDemand& demand, bool is_added);
  void settle();
  [[nodiscard]] bool admits(Ino ino, const FileDemand& wanted, std::uint64_t placed);
  // 今の dirty が要る量
  struct Usage {
    std::uint64_t data = 0;          // ECC ブロックの数
    std::uint64_t descriptors = 0;   // エクステントの一覧の論理ブロックの数
    std::uint64_t entry_blocks = 0;  // File Entry がある ECC ブロックの数
  };
  // 編集の前の、記録すると新しく使う論理ブロックの数
  struct Before {
    std::uint64_t logical = 0;
    std::uint64_t recorded = 0;
  };

  [[nodiscard]] Before measure() const;
  [[nodiscard]] bool accepts(const UnrecordedLoad& load, std::uint64_t placed,
                             const Before& before);
  [[nodiscard]] bool is_recordable(const UnrecordedLoad& load, std::uint64_t placed,
                                   const Before& before) const;
  [[nodiscard]] Usage usage() const;
  [[nodiscard]] std::uint64_t recorded_blocks(const UnrecordedLoad& load,
                                              const Usage& usage) const noexcept;
  [[nodiscard]] std::uint64_t extra_commits(const UnrecordedLoad& load,
                                            std::uint64_t new_blocks) const noexcept;
  [[nodiscard]] std::optional<std::uint64_t> recorded_need(const UnrecordedLoad& load,
                                                           const Usage& usage) const noexcept;
  [[nodiscard]] std::int64_t room() const noexcept;
  [[nodiscard]] std::uint64_t kept() const noexcept;
  [[nodiscard]] std::uint64_t round_reserve() const noexcept;
  [[nodiscard]] std::int64_t needed(const UnrecordedLoad& load) const;
  [[nodiscard]] std::int64_t most_needed(std::uint64_t extra_touched) const noexcept;
  [[nodiscard]] std::uint64_t logical_blocks(const UnrecordedLoad& load) const;
  [[nodiscard]] std::uint64_t metadata_blocks(const UnrecordedLoad& load, std::uint64_t files,
                                              std::uint64_t entry_blocks,
                                              std::uint64_t descriptors) const noexcept;
  [[nodiscard]] std::uint64_t metadata_ecc_blocks(const UnrecordedLoad& load, std::uint64_t files,
                                                  std::uint64_t entry_blocks,
                                                  std::uint64_t descriptors) const noexcept;
  [[nodiscard]] std::uint64_t returning_total() const noexcept;
  [[nodiscard]] bool is_repeated(std::uint64_t returning) const;
  [[nodiscard]] std::uint64_t real_free() const noexcept;
  void read_metadata_space();
  void add_returning(std::span<const BlockRange> blocks);
  [[nodiscard]] bool will_be_free(std::size_t index) const noexcept;

  const DirtyLayer& dirty_;
  const SnapshotSource& source_;
  MetadataCommitter& committer_;
  std::uint32_t max_extents_;
  bool packs_tails_;
  std::uint64_t reserve_;

  std::mutex mutex_;  // 以下の欄を守る。編集のロックの内側、inode 単位のデータロックの外側
  std::int64_t base_ = 0;
  // ECC ブロックごとの、今のバージョンから外れてまだ空きに戻していないブロック（BD-R では空）
  std::vector<std::uint32_t> returning_;
  std::uint64_t returning_count_ = 0;
  std::uint64_t metadata_free_ = 0;
  std::uint64_t metadata_spans_ = 0;
  bool has_many_gaps_ = false;
  bool is_restoring_ = false;
  std::optional<std::uint64_t> extension_overhead_;  // Metadata File を伸ばせなければ値が無い
  UnrecordedLoad load_;
  std::unordered_map<Ino, FileDemand> files_;
  std::unordered_set<Ino> stale_;
  std::unordered_map<Ino, std::shared_ptr<const Node>> held_;
  std::unordered_set<Ino> edited_;  // 記録していない編集を持つファイル
  bool has_uncounted_ = false;      // 数えたことの無いファイルが stale_ にあるか
  EccDemand data_;
  std::uint64_t descriptors_ = 0;
  std::uint64_t overwritten_ = 0;
  std::uint64_t dirty_files_ = 0;
  std::map<std::uint32_t, std::uint32_t> entry_blocks_;
  bool is_refused_ = false;
  bool has_refused_edit_ = false;  // 断ったものに admits_edit() のものがある
  bool has_tried_edits_ = false;
  // 空かなかった書き出しの後、空く場所がこの数になるか、この時刻になるまで書き出さない
  std::uint64_t retry_returning_ = 0;
  std::chrono::steady_clock::time_point retry_at_;
  std::optional<QuietPoint> quiet_;
};

}  // namespace rurifs

#endif  // RURIFS_FS_SPACE_ACCOUNT_HPP
