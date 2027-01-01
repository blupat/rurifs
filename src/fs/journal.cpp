#include "rurifs/fs/journal.hpp"

#include <algorithm>
#include <source_location>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/fs/disc_state.hpp"
#include "rurifs/udf/journal_key.hpp"

namespace rurifs {
namespace {

bool is_writing(Journal::State state) noexcept {
  return state == Journal::State::kActive || state == Journal::State::kResuming;
}

bool has_journal(Journal::State state) noexcept {
  return state == Journal::State::kActive || state == Journal::State::kStopped ||
         state == Journal::State::kResuming;
}

}  // namespace

Journal::Journal(JournalStore& store, FileCalls& calls, Logger& logger, StateRecord disc_state,
                 std::optional<JournalKey> key) noexcept
    : store_(store),
      calls_(calls),
      logger_(logger),
      state_(key.has_value() ? State::kOff : State::kWaitingKey),
      disc_state_(std::move(disc_state)) {}

void Journal::warn(const std::string& message) {
  if (logger_.enabled(LogLevel::kWarn)) {
    logger_.log(LogLevel::kWarn, std::source_location::current(), message);
  }
}

bool Journal::write_disc(const DiscRecord& record, bool starts_segment) {
  if (!is_disc_open_) {
    return false;
  }
  const std::uint64_t sequence = next_disc_++;
  if (starts_segment) {
    const Result<bool> started = store_.start_log(JournalLog::kDisc, sequence);
    if (started.error_if_failed() != nullptr) {
      is_disc_open_ = false;
      is_applicable_on_disc_ = false;
      warn("the disc log of the journal " + store_.directory() + " cannot be written");
      return false;
    }
  }
  return append_disc(encode_disc(sequence, record), sequence);
}

bool Journal::append_disc(const EncodedRecord& encoded, std::uint64_t sequence) {
  const Result<bool> appended = store_.append(JournalLog::kDisc, encoded.pieces(), sequence);
  const Result<void> synced = store_.sync(JournalLog::kDisc);
  if (appended.error_if_failed() != nullptr || synced.error_if_failed() != nullptr) {
    // 以後の状態のレコードを書かない。再マウントの照合は拒む向きにずれる
    is_disc_open_ = false;
    is_applicable_on_disc_ = false;
    warn("the disc log of the journal " + store_.directory() + " cannot be written");
    return false;
  }
  return true;
}

Result<bool> Journal::begin_changes(bool is_resumed) {
  const std::uint64_t sequence = next_change_++;
  Result<bool> started = store_.start_log(JournalLog::kChanges, sequence);
  const bool* has_room = started.value_or_null();
  if (has_room == nullptr || !*has_room) {
    return started;
  }
  // 作ったばかりの .seg に書くので、次の .seg へ移らない
  const ChangeRecord marker = BeginMarker{.is_resumed = is_resumed};
  const EncodedRecord encoded = encode_change(sequence, marker);
  const Result<bool> appended =
      store_.append(JournalLog::kChanges, encoded.pieces(), sequence, false);
  const Error* unappended = appended.error_if_failed();
  if (unappended != nullptr) {
    return *unappended;
  }
  ++written_;
  segment_times_[store_.current_segment(JournalLog::kChanges)] = Clock::now();
  return true;
}

Result<void> Journal::start(const JournalKey& key, bool continues, std::uint64_t next_sequence) {
  if (!store_.is_open()) {
    const Result<void> opened = store_.open(key, true);
    const Error* unopened = opened.error_if_failed();
    if (unopened != nullptr) {
      state_ = State::kOff;
      return *unopened;
    }
  }
  State started_state = State::kActive;
  {
    const std::scoped_lock held(mutex_);
    next_change_ = next_sequence;
    const auto now = Clock::now();
    if (continues) {
      for (const std::uint32_t number : store_.segments(JournalLog::kChanges)) {
        segment_times_[number] = now;
      }
      replayed_at_ = now;
    }
    const Result<bool> begun = begin_changes(false);
    const bool* has_room = begun.value_or_null();
    if (has_room == nullptr) {
      return abandon(continues, *begun.error_if_failed());
    }
    if (!*has_room) {
      started_state = State::kStopped;
      warn("the journal directory has reached journal_limit; changes are not journaled");
    }
  }
  is_disc_open_ = true;
  if (!begin_disc_log(continues, started_state == State::kActive)) {
    return abandon(continues, Error{.code = ErrorCode::kHostIo,
                                    .sense = std::nullopt,
                                    .lba = std::nullopt,
                                    .detail = "cannot write the disc log of the journal " +
                                              store_.directory()});
  }
  state_ = started_state;
  return {};
}

// 続けるなら、前の .seg を残す。表の中身をディスクに書き終えるまで、復旧に要るため
bool Journal::begin_disc_log(bool continues, bool is_active) {
  if (!continues) {
    replace_state(is_active);
    return is_disc_open_;
  }
  is_applicable_on_disc_ = true;
  const Result<bool> started = store_.start_log(JournalLog::kDisc, next_disc_);
  if (started.error_if_failed() != nullptr) {
    return false;
  }
  const Result<void> synced = store_.sync(JournalLog::kDisc);
  return synced.error_if_failed() == nullptr;
}

// 始められなかったジャーナルを使わない。このマウントで作ったものなら消す（ディスクの状態の無い
// ジャーナルを残すと、次のマウントが当てられずに失敗するため）。前のマウントから残ったものは消さない
Error Journal::abandon(bool continues, Error error) {
  state_ = State::kOff;
  is_disc_open_ = false;
  if (!continues) {
    static_cast<void>(store_.remove());
  }
  return error;
}

void Journal::set_key_recorder(KeyRecorder* recorder) noexcept { recorder_ = recorder; }

Result<void> Journal::record_key() {
  if (recorder_ == nullptr) {
    return Error{.code = ErrorCode::kNotSupported,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "nothing records the journal key"};
  }
  const Result<JournalKey> made = make_journal_key(calls_);
  const JournalKey* key = made.value_or_null();
  if (key == nullptr) {
    return *made.error_if_failed();
  }
  const Result<void> recorded = recorder_->record_journal_key(*key);
  const Error* unrecorded = recorded.error_if_failed();
  if (unrecorded != nullptr) {
    return *unrecorded;
  }
  return start(*key, false, 1);
}

void Journal::prepare_for_change() {
  {
    std::unique_lock held(mutex_);
    while (state_ == State::kRecordingKey) {
      changed_.wait(held);
    }
    if (state_ != State::kWaitingKey) {
      return;
    }
    state_ = State::kRecordingKey;
  }
  const Result<void> recorded = record_key();
  const Error* failed = recorded.error_if_failed();
  if (failed != nullptr) {
    state_ = State::kOff;
    warn(
        "the journal key cannot be recorded or the journal cannot be created; changes are not "
        "journaled: " +
        failed->detail);
  }
  const std::scoped_lock held(mutex_);
  changed_.notify_all();
}

void Journal::append_change(const ChangeRecord& record) {
  if (!is_writing(state_)) {
    return;
  }
  const std::uint64_t sequence = next_change_++;
  const EncodedRecord encoded = encode_change(sequence, record);
  const Result<bool> appended = store_.append(JournalLog::kChanges, encoded.pieces(), sequence);
  const bool* is_appended = appended.value_or_null();
  if (is_appended == nullptr) {
    stop(StopReason::kHostIo);
    return;
  }
  if (!*is_appended) {
    stop(StopReason::kLimit);
    return;
  }
  ++written_;
  const Clock::time_point now = Clock::now();
  segment_times_[store_.current_segment(JournalLog::kChanges)] = now;
  appended_.emplace_back(now, sequence);
}

// 変更の時刻はレコードを書く前に取るので、その時刻より後に書いた最初のレコードから残っている。
RecordedMarker Journal::marker_of(const Unrecorded& unrecorded) const {
  RecordedMarker marker{.through = unrecorded.through, .unrecorded = {}};
  for (const auto& [ino, since] : unrecorded.since) {
    std::uint64_t first = 0;
    if (since > replayed_at_) {
      const auto found = std::ranges::lower_bound(
          appended_, since, {}, &std::pair<Clock::time_point, std::uint64_t>::first);
      first = found == appended_.end() ? unrecorded.through + 1 : found->second;
    }
    marker.unrecorded.push_back(UnrecordedFrom{.ino = ino, .first = first});
  }
  return marker;
}

std::uint64_t Journal::position() {
  const std::scoped_lock held(mutex_);
  return next_change_ - 1;
}

void Journal::stop(StopReason reason) {
  const std::uint64_t sequence = next_change_++;
  const ChangeRecord marker = StopMarker{.reason = reason};
  const EncodedRecord encoded = encode_change(sequence, marker);
  static_cast<void>(store_.append(JournalLog::kChanges, encoded.pieces(), sequence, false));
  state_ = State::kStopped;
  if (reason == StopReason::kLimit) {
    warn(
        "the journal directory has reached journal_limit; changes are not journaled until the next "
        "recording");
  } else if (reason == StopReason::kHostIo) {
    warn("the journal " + store_.directory() +
         " cannot be written; changes are not journaled until the next recording");
  } else {
    warn(
        "the journal was not replayed to the end; changes are not journaled until the next "
        "recording");
  }
}

// 続けて追記すると、次の異常終了の後に、戻さなかった操作が後の変更より先に戻る。
void Journal::stop_after_partial_replay() {
  const std::scoped_lock held(mutex_);
  if (state_ == State::kActive) {
    stop(StopReason::kNotReplayed);
  }
}

void Journal::on_write(Ino ino, std::uint64_t offset, std::span<const std::byte> data) {
  const std::scoped_lock held(mutex_);
  append_change(DataRecord{.ino = ino, .offset = offset, .bytes = {data.begin(), data.end()}});
}

void Journal::on_change(const ChangeRecord& record) {
  const std::scoped_lock held(mutex_);
  append_change(record);
}

void Journal::sync() {
  std::unique_lock held(mutex_);
  const std::uint64_t target = written_;
  while (state_ == State::kActive && is_applicable_on_disc_ && synced_ < target) {
    if (is_syncing_) {
      changed_.wait(held);
      continue;
    }
    is_syncing_ = true;
    const std::uint64_t covered = written_;
    const SyncPlan plan = store_.prepare_sync(JournalLog::kChanges);
    held.unlock();
    const Result<void> synced = store_.run_sync(plan);
    held.lock();
    is_syncing_ = false;
    if (synced.error_if_failed() != nullptr) {
      stop(StopReason::kHostIo);
    } else {
      synced_ = std::max(synced_, covered);
    }
    changed_.notify_all();
  }
}

void Journal::prune(const Unrecorded& unrecorded, bool was_committed) {
  const std::scoped_lock held(mutex_);
  Clock::time_point oldest_unrecorded = unrecorded.gathered_at;
  for (const auto& [ino, since] : unrecorded.since) {
    oldest_unrecorded = std::min(oldest_unrecorded, since);
  }
  if (state_ == State::kStopped && was_committed && !is_applicable_on_disc_) {
    // ディスクのログに最後に書けた状態は「当ててよくない」なので、前の変更のログは使わない。
    // 先に消して、上限を空けてから書き直す
    static_cast<void>(store_.remove_segments_before(
        JournalLog::kChanges, store_.current_segment(JournalLog::kChanges) + 1));
    segment_times_.clear();
    appended_.clear();
    const Result<bool> begun = begin_changes(true);
    const bool* has_room = begun.value_or_null();
    if (has_room != nullptr && *has_room) {
      resumed_at_ = Clock::now();
      state_ = State::kResuming;
    }
    return;
  }
  if (!is_writing(state_)) {
    return;
  }
  if (state_ == State::kResuming && oldest_unrecorded > resumed_at_) {
    state_ = State::kActive;
  }
  const std::uint32_t current = store_.current_segment(JournalLog::kChanges);
  std::uint32_t keep_from = current;
  for (const auto& [number, written_at] : segment_times_) {
    if (number < current && written_at >= oldest_unrecorded) {
      keep_from = number;
      break;
    }
  }
  // 消せなかった .seg は次の prune() でもう一度消す（番号の小さいほうから消すため）
  static_cast<void>(store_.remove_segments_before(JournalLog::kChanges, keep_from));
  std::erase_if(segment_times_, [keep_from](const auto& entry) { return entry.first < keep_from; });
  if (was_committed) {
    append_change(marker_of(unrecorded));
  }
  std::erase_if(appended_,
                [oldest_unrecorded](const auto& entry) { return entry.first < oldest_unrecorded; });
}

Result<void> Journal::finish_clean() {
  if (!has_journal(state_)) {
    return {};
  }
  return store_.remove();
}

Journal::State Journal::state() const noexcept { return state_; }

void Journal::before_overwrite(std::span<const EccImage> images) {
  // 識別鍵を記録している間も、見張る ECC ブロックの状態を差し替える（後で書くディスクの状態に使う）
  disc_state_ = with_images(disc_state_, images);
  if (!is_disc_open_) {
    return;
  }
  const std::uint64_t sequence = next_disc_++;
  static_cast<void>(append_disc(encode_overwrite(sequence, images), sequence));
}

void Journal::before_reclaimable(const BlockCandidates& added) {
  static_cast<void>(write_disc(CandidateRecord{.added = added}, false));
}

void Journal::after_commit(std::optional<std::uint64_t> recorded_blocks,
                           const BlockCandidates& remaining) {
  disc_state_.recorded_blocks = recorded_blocks;
  disc_state_.candidates = remaining;
  replace_state(state_ == State::kActive);
}

void Journal::after_incomplete_commit() {
  if (state_ != State::kActive) {
    replace_state(false);
  }
}

void Journal::after_recovery(const BlockCandidates& remaining) {
  disc_state_.candidates = remaining;
  replace_state(is_applicable_on_disc_);
}

bool Journal::is_recording_overwrites() const noexcept { return is_disc_open_; }

// ディスクの状態を次の .seg に書き、前の .seg を消す
void Journal::replace_state(bool is_applicable) {
  disc_state_.is_applicable = is_applicable;
  const bool is_written = write_disc(disc_state_, true);
  is_applicable_on_disc_ = is_written && is_applicable;
  if (is_written) {
    static_cast<void>(store_.remove_segments_before(JournalLog::kDisc,
                                                    store_.current_segment(JournalLog::kDisc)));
  }
}

}  // namespace rurifs
