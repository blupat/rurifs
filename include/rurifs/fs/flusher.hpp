#ifndef RURIFS_FS_FLUSHER_HPP
#define RURIFS_FS_FLUSHER_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string_view>
#include <thread>
#include <vector>

#include "rurifs/block/block_cache.hpp"
#include "rurifs/block/read_order.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/flush_failures.hpp"
#include "rurifs/fs/flush_plan.hpp"
#include "rurifs/fs/flush_selection.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/space_account.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/udf/metadata_committer.hpp"

namespace rurifs {

// 応答を保留した要求の受け口。応答の返し方は FUSE レイヤーが実装する。
class PendingReply {
 public:
  PendingReply() = default;
  PendingReply(const PendingReply&) = delete;
  PendingReply& operator=(const PendingReply&) = delete;
  PendingReply(PendingReply&&) = delete;
  PendingReply& operator=(PendingReply&&) = delete;
  virtual ~PendingReply() = default;

  virtual void complete() = 0;
};

// 応答を保留した write(2) の受け口
class ThrottledReply : public PendingReply {
 public:
  // 書き出せないので断る
  virtual void refuse() = 0;
};

class Flusher final : public KeyRecorder {
 public:
  using Clock = std::chrono::steady_clock;

  struct Config {
    std::uint64_t dirty_limit = std::uint64_t{256} * 1024 * 1024;
    std::chrono::seconds flush_interval{300};
    std::chrono::milliseconds hold_limit{10000};
    std::uint32_t max_extents = kMaxExtentsPerFile;
    std::uint32_t max_files_per_round = 4096;
    std::uint32_t max_writes = kMaxCommitWrites;
    bool packs_tails = true;
    std::uint64_t warning_interval_bytes = std::uint64_t{100} * 1024 * 1024;
  };

  Flusher(FileSystem& file_system, DirtyLayer& dirty, SnapshotSource& source, BlockCache& cache,
          ReadOrder& order, DeviceIoLock& lock, TreeWriter& writer, MetadataCommitter& committer,
          SpaceAccount& space, Statistics& statistics, Logger& logger, Config config);

  Flusher(const Flusher&) = delete;
  Flusher& operator=(const Flusher&) = delete;
  Flusher(Flusher&&) = delete;
  Flusher& operator=(Flusher&&) = delete;
  ~Flusher() override = default;

  void set_journal(Journal* journal) noexcept;
  [[nodiscard]] Result<void> record_journal_key(const JournalKey& key) override;
  void start();
  void on_written(DirtyLayer::WriteEffect effect);
  void on_edited(Ino ino);
  // ENOSPC を返すときに呼ぶ
  void on_refused();
  void reply_when_admitted(std::unique_ptr<ThrottledReply> reply);
  void reply_to_edit(Ino ino, std::unique_ptr<PendingReply> reply);
  void close_replies();
  [[nodiscard]] bool has_failed() const noexcept;
  // 書き出せないので、変更する操作を断るか
  [[nodiscard]] bool refuses_changes() const noexcept;
  [[nodiscard]] Result<void> finish();

 private:
  // 書き出す 1 ファイルと、書き出す範囲
  struct FlushTarget {
    Ino ino = 0;
    std::uint64_t layout = 0;
    FilePlan plan;
    // 分けて書くときも必ず書く 64 KiB の区切りの番号（昇順）。値が無ければ分けない
    std::optional<std::vector<std::uint64_t>> required;
  };

  // 続けて書く範囲 1 つ
  struct Bundle {
    Ino ino = 0;
    std::uint64_t layout = 0;
    PlannedRange planned;
  };

  // 相乗りさせる端数 1 つ
  struct Tail {
    Ino ino = 0;
    std::uint64_t layout = 0;
    FlushRange range;
  };

  // 応答を保留した編集 1 つ
  struct HeldEdit {
    Ino ino = 0;
    std::unique_ptr<PendingReply> reply;
  };

  // ラウンドが成功したか、進んだか（データを書いたか、写したときから配置の版が変わったファイルを
  // 捨てたか、記録したか）
  struct RoundOutcome {
    bool succeeded = false;
    bool progressed = false;
    bool committed = false;            // メタデータの記録が成功した
    std::vector<BlockRange> released;  // 記録が空きに戻したブロック
  };

  // 失敗の後にどうするかを分ける種類
  enum class FailureKind : std::uint8_t { kWrite, kNoSpace, kUnreadableMetadata };

  // 応答待ちの列から取り出した受け口
  struct ReadyReplies {
    std::vector<std::unique_ptr<PendingReply>> completed;
    std::vector<std::unique_ptr<ThrottledReply>> refused;
    [[nodiscard]] bool empty() const noexcept { return completed.empty() && refused.empty(); }
  };

  // 記録するものと、中身を待たずに記録するものを選んだか
  struct Selection {
    EditChoice choice;
    bool precedes_content = false;
  };

  // ディスクに書いた 1 範囲。メタデータを切り替えた後に dirty 層から外す
  struct WrittenRange {
    Ino ino = 0;
    std::uint64_t layout = 0;
    std::uint64_t offset = 0;
    std::vector<std::byte> content;
    std::vector<DataPlacement> placement;
    std::vector<DataRun> runs;
    std::vector<DataRun> reserved;
    std::optional<std::uint32_t> packed_run;
    std::uint64_t moved = 0;  // runs のうち、公開のときに使える空きから引いた ECC ブロックの数
  };

  struct RewriteUnit {
    std::uint32_t ecc_blocks = 0;
    std::vector<const WrittenRange*> ranges;
  };

  static void work(const std::stop_token& token, Flusher* self);
  void close_integrity();
  void wake();
  void run(const std::stop_token& token);
  [[nodiscard]] std::vector<Ino> take_requests() const;
  void settle_requests(FlushTrigger trigger, std::span<const Ino> chosen,
                       std::span<const Ino> deferred, bool succeeded);
  void settle_dropped(std::span<const Ino> deferred);
  void note_round(FlushTrigger trigger, const RoundOutcome& outcome, Clock::time_point started);
  [[nodiscard]] Journal::Unrecorded unrecorded();
  [[nodiscard]] std::optional<FlushTrigger> next_trigger(std::unique_lock<std::mutex>& guard,
                                                         const std::stop_token& token);
  [[nodiscard]] std::optional<Clock::time_point> oldest_edit() const;
  [[nodiscard]] std::optional<Clock::time_point> oldest_of(
      std::span<const Clock::time_point> times) const;
  void wait_for_news(std::unique_lock<std::mutex>& guard, const std::stop_token& token,
                     std::optional<Clock::time_point> deadline);
  [[nodiscard]] ReadyReplies take_replies();
  [[nodiscard]] std::optional<FlushTrigger> ready_trigger(std::optional<Clock::time_point> oldest,
                                                          SpaceNeed space_need) const;
  [[nodiscard]] std::optional<Clock::time_point> next_deadline(
      std::optional<Clock::time_point> oldest, std::vector<Clock::time_point> times) const;
  [[nodiscard]] std::optional<Clock::time_point> oldest_since() const;
  [[nodiscard]] std::vector<Clock::time_point> survey_dirty();
  [[nodiscard]] std::map<Ino, Clock::time_point> oldest_unrecorded();
  [[nodiscard]] std::map<Ino, Clock::time_point> edit_times() const;
  [[nodiscard]] FileChoice files_for(FlushTrigger trigger, std::span<const Ino> requested,
                                     std::span<const Ino> dropped);
  [[nodiscard]] bool is_over_limit() const noexcept;
  [[nodiscard]] bool is_half_full() const noexcept;
  [[nodiscard]] bool is_edited(Ino ino, std::uint64_t layout) const;
  [[nodiscard]] std::vector<FlushTarget> targets_of(std::span<const Ino> inos);
  [[nodiscard]] std::vector<Ino> fit_targets(std::vector<FlushTarget>& targets) const;
  [[nodiscard]] std::optional<FilePlan> moved_plan(const FilePlan& plan) const;
  [[nodiscard]] static bool cut_to_fit(FlushTarget& target, std::uint64_t ecc_blocks);
  [[nodiscard]] RoundOutcome run_round(FlushTrigger trigger, std::span<const FlushTarget> targets,
                                       bool has_short, std::vector<Ino>& deferred,
                                       std::vector<Ino>& left, Clock::time_point started);
  void settle_space(FlushTrigger trigger, const RoundOutcome& outcome);
  void forget_written(std::span<const WrittenRange> written, Clock::time_point started);
  [[nodiscard]] bool publish_written(const EditGuard& edits, FlushTrigger trigger,
                                     std::vector<WrittenRange>& written,
                                     std::vector<DataRun>& allocated);
  void hold_published(const SpaceAccount::Change& change, const Snapshot& before,
                      std::span<const Ino> changed, std::span<WrittenRange> written);
  void drop_edited(std::span<const FlushTarget> targets, std::vector<WrittenRange>& written,
                   std::vector<DataRun>& allocated, std::vector<Ino>& deferred);
  void drop_file(Ino ino, std::vector<WrittenRange>& written, std::vector<DataRun>& allocated);
  [[nodiscard]] std::uint32_t files_limit(FlushTrigger trigger) const;
  [[nodiscard]] std::uint64_t spare_ecc_blocks() const;
  [[nodiscard]] std::uint64_t fresh_blocks_of(const EditGuard& edits, FlushTrigger trigger,
                                              const CommitWrites& writes) const;
  [[nodiscard]] WriteLimits write_limits(FlushTrigger trigger,
                                         std::uint64_t spare_ecc_blocks) const;
  [[nodiscard]] std::uint32_t gap_writes_limit(FlushTrigger trigger,
                                               const CommitWrites& writes) const;
  [[nodiscard]] Selection select_edits(const EditGuard& edits, FlushTrigger trigger,
                                       std::span<const WrittenRange> written, bool has_short,
                                       WriteLimits limits);
  [[nodiscard]] bool can_precede_content(const EditGuard& edits, const Node& node,
                                         std::span<const ByteRange> dirty) const;
  [[nodiscard]] bool record(FlushTrigger trigger, const Recording& recording,
                            std::span<const Ino> failed, RoundOutcome& outcome);
  void abandon_round(FlushTrigger trigger, std::span<const FlushTarget> targets,
                     std::span<const WrittenRange> written, std::span<const DataRun> allocated,
                     const Error& error);
  void drop_unreadable(FlushTrigger trigger, std::vector<WrittenRange>& written,
                       std::vector<DataRun>& allocated, std::vector<Ino>& deferred);
  void set_aside(FlushTrigger trigger, Ino ino, const Error& error);
  void settle_edits();
  [[nodiscard]] Result<void> write_data(std::span<const FlushTarget> targets,
                                        std::vector<WrittenRange>& written,
                                        std::vector<DataRun>& allocated);
  [[nodiscard]] Result<void> write_bundles(std::span<const Bundle> bundles,
                                           std::vector<WrittenRange>& written,
                                           std::vector<DataRun>& allocated);
  [[nodiscard]] Result<void> synchronize_data(std::span<const WrittenRange> written);
  [[nodiscard]] Result<void> rewrite_data(std::span<const WrittenRange> written);
  [[nodiscard]] static std::map<std::uint32_t, RewriteUnit> rewrite_units_of(
      std::span<const WrittenRange> written);
  [[nodiscard]] static std::vector<std::byte> image_of(std::uint32_t first_block,
                                                       const RewriteUnit& unit);
  void abandon_data();
  [[nodiscard]] Result<std::vector<DataRun>> allocate(std::uint32_t ecc_blocks);
  void forget_cached(const DataRun& run);
  [[nodiscard]] Result<void> write_tails(std::span<const FlushTarget> targets,
                                         std::vector<WrittenRange>& written,
                                         std::vector<DataRun>& allocated);
  [[nodiscard]] Result<void> write_packed(std::span<const Tail> tails,
                                          std::span<const TailSlot> slots, std::size_t ecc_block,
                                          ReadOrder::Turn& turn, std::vector<WrittenRange>& written,
                                          std::vector<DataRun>& allocated);
  [[nodiscard]] std::vector<std::byte> compose_tails(std::span<const Tail> tails,
                                                     std::span<const TailSlot> slots,
                                                     std::size_t ecc_block, ReadOrder::Turn& turn);
  [[nodiscard]] Result<void> write_range(const Bundle& bundle, ReadOrder::Turn& turn,
                                         std::vector<WrittenRange>& written,
                                         std::vector<DataRun>& allocated);
  [[nodiscard]] Result<std::vector<std::byte>> compose(Ino ino, const FlushRange& range,
                                                       ReadOrder::Turn& turn);
  void discard(std::span<const DataRun> runs);
  [[nodiscard]] static std::vector<BlockRange> unused_blocks_of(
      std::span<const DataRun> allocated, std::span<const WrittenRange> written);
  void release_dropped(std::span<const WrittenRange> dropped, std::span<const WrittenRange> kept,
                       std::vector<DataRun>& allocated);
  void count_padding(FlushTrigger trigger, std::span<const WrittenRange> written);
  void fail(FlushTrigger trigger, const Error& error, FailureKind kind, std::span<const Ino> inos);
  void log_failure(const Error& error, std::string_view what) const;
  void log_statistics() const;

  FileSystem& fs_;
  DirtyLayer& dirty_;
  SnapshotSource& source_;
  BlockCache& cache_;
  ReadOrder& order_;
  DeviceIoLock& lock_;
  TreeWriter& writer_;
  MetadataCommitter& committer_;
  SpaceAccount& space_;
  Statistics& statistics_;
  Logger& logger_;
  Config config_;

  mutable std::mutex mutex_;
  std::condition_variable_any changed_;
  std::set<Ino> draining_;
  std::uint32_t run_ecc_blocks_ = 1;
  std::deque<std::unique_ptr<ThrottledReply>> throttled_;
  std::set<Ino> dropped_;
  std::vector<HeldEdit> held_edits_;
  bool is_finishing_ = false;
  bool replies_closed_ = false;
  bool is_replying_ = false;
  bool has_news_ = false;
  // 成功したのに何も書かず何も記録しなかったラウンドの契機。状態が変わるまで選ばない
  std::set<FlushTrigger> stalled_;
  Clock::time_point interval_started_;  // 最後の kInterval のラウンドの開始時刻
  std::map<Ino, Clock::time_point> edited_since_;
  std::vector<Ino> taken_;
  Clock::time_point taken_at_;
  std::set<Ino> unwritable_;
  FlushFailures failures_;                         // 変えるのは書き出しのスレッドだけ
  std::map<Ino, Error> unreadable_;                // このラウンドで中身を読めなかったファイル
  std::atomic<std::uint64_t> postponed_bytes_{0};  // 後に回したファイルの dirty の量
  std::uint64_t data_since_warning_ = 0;
  std::optional<Error> finish_error_;
  std::jthread worker_;
  Journal* journal_ = nullptr;  // ジャーナル（無ければ消さない）。start() の前に入れる
};

}  // namespace rurifs

#endif  // RURIFS_FS_FLUSHER_HPP
