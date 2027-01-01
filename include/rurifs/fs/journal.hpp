#ifndef RURIFS_FS_JOURNAL_HPP
#define RURIFS_FS_JOURNAL_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/journal_sink.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/udf/overwrite_observer.hpp"

namespace rurifs {

// 識別鍵をディスクに記録させる相手
class KeyRecorder {
 public:
  KeyRecorder() = default;
  KeyRecorder(const KeyRecorder&) = delete;
  KeyRecorder& operator=(const KeyRecorder&) = delete;
  KeyRecorder(KeyRecorder&&) = delete;
  KeyRecorder& operator=(KeyRecorder&&) = delete;
  virtual ~KeyRecorder() = default;

  [[nodiscard]] virtual Result<void> record_journal_key(const JournalKey& key) = 0;
};

class Journal final : public JournalSink, public OverwriteObserver {
 public:
  enum class State : std::uint8_t {
    kWaitingKey,
    kRecordingKey,
    kActive,
    kStopped,
    kResuming,
    kOff
  };
  using Clock = std::chrono::steady_clock;

  // まだ記録していない変更。since は inode ごとの最も古い時刻。through は、集める前の position()
  struct Unrecorded {
    Clock::time_point gathered_at;
    std::uint64_t through = 0;
    std::map<Ino, Clock::time_point> since;
  };

  Journal(JournalStore& store, FileCalls& calls, Logger& logger, StateRecord disc_state,
          std::optional<JournalKey> key) noexcept;

  [[nodiscard]] Result<void> start(const JournalKey& key, bool continues,
                                   std::uint64_t next_sequence);
  void set_key_recorder(KeyRecorder* recorder) noexcept;
  void prepare_for_change();
  void sync();
  // 最後に書いたレコードの通し番号
  [[nodiscard]] std::uint64_t position();
  // 記録済みの古い部分を消し、記録が成功していれば記録した印を書く
  void prune(const Unrecorded& unrecorded, bool was_committed);
  void stop_after_partial_replay();
  [[nodiscard]] Result<void> finish_clean();
  [[nodiscard]] State state() const noexcept;

  void on_write(Ino ino, std::uint64_t offset, std::span<const std::byte> data) override;
  void on_change(const ChangeRecord& record) override;
  void before_overwrite(std::span<const EccImage> images) override;
  void before_reclaimable(const BlockCandidates& added) override;
  void after_commit(std::optional<std::uint64_t> recorded_blocks,
                    const BlockCandidates& remaining) override;
  void after_incomplete_commit() override;
  void after_recovery(const BlockCandidates& remaining) override;
  [[nodiscard]] bool is_recording_overwrites() const noexcept override;

 private:
  [[nodiscard]] Result<void> record_key();
  [[nodiscard]] Error abandon(bool continues, Error error);
  void append_change(const ChangeRecord& record);
  [[nodiscard]] RecordedMarker marker_of(const Unrecorded& unrecorded) const;
  void stop(StopReason reason);
  [[nodiscard]] Result<bool> begin_changes(bool is_resumed);
  [[nodiscard]] bool write_disc(const DiscRecord& record, bool starts_segment);
  [[nodiscard]] bool append_disc(const EncodedRecord& encoded, std::uint64_t sequence);
  void replace_state(bool is_applicable);
  [[nodiscard]] bool begin_disc_log(bool continues, bool is_active);
  void warn(const std::string& message);

  JournalStore& store_;
  FileCalls& calls_;
  Logger& logger_;
  KeyRecorder* recorder_ = nullptr;
  std::atomic<State> state_;

  // 変更のログのロック（Logger のすぐ外）。中でほかのロックを取らない
  std::mutex mutex_;
  std::condition_variable changed_;
  bool is_syncing_ = false;
  std::uint64_t written_ = 0;  // 変更のログに追記したレコードの数
  std::uint64_t synced_ = 0;   // 同期を終えたところまでの written_
  std::uint64_t next_change_ = 1;
  std::map<std::uint32_t, Clock::time_point> segment_times_;  // .seg の番号から最後に書いた時刻
  std::deque<std::pair<Clock::time_point, std::uint64_t>> appended_;  // 書いた時刻と通し番号
  Clock::time_point resumed_at_;
  Clock::time_point replayed_at_;  // 前のマウントの変更を戻し終えた時刻

  // ディスクのログ。std::atomic のほかは、デバイス I/O ロックを持つスレッドだけが触る
  StateRecord disc_state_;
  std::uint64_t next_disc_ = 1;
  std::atomic<bool> is_disc_open_{false};
  std::atomic<bool> is_applicable_on_disc_{
      false};  // ディスクのログに最後に書けた状態が当ててよいか
};

}  // namespace rurifs

#endif  // RURIFS_FS_JOURNAL_HPP
