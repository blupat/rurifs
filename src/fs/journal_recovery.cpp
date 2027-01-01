#include "rurifs/fs/journal_recovery.hpp"

#include <algorithm>
#include <iterator>
#include <optional>
#include <source_location>
#include <string>
#include <utility>
#include <variant>

#include "rurifs/fs/replay_selection.hpp"

namespace rurifs {
namespace {

// ERROR はどのログの出力レベルでも出る（LogLevel の最も重いもの）
void log_error(Logger& logger, const std::string& message) {
  logger.log(LogLevel::kError, std::source_location::current(), message);
}

// ディスクのログの全レコード。先頭が合わない .seg があれば値が無い
std::optional<std::vector<DiscRecord>> disc_records(std::vector<std::vector<std::byte>> segments,
                                                    const JournalKey& key) {
  std::vector<DiscRecord> records;
  for (std::vector<std::byte>& read : segments) {
    const std::vector<std::byte> segment = std::move(read);
    if (segment.size() < kSegmentHeaderBytes) {
      // 作った直後に止まった .seg で、レコードは無い
      continue;
    }
    Result<std::vector<Sequenced<DiscRecord>>> decoded = decode_discs(segment, key);
    std::vector<Sequenced<DiscRecord>>* values = decoded.value_or_null();
    if (values == nullptr) {
      return std::nullopt;
    }
    for (Sequenced<DiscRecord>& value : *values) {
      records.push_back(std::move(value.record));
    }
  }
  return records;
}

// 変更のログのうち、当てるレコード（select_replayed()）。書くのをやめた印から次の書き始めた印までは、
// 変更のログに書いていない変更があった間なので当てない。次の書き始めた印（後のマウントが書く）
// からは、また当てる
RecoveryResult change_records(std::vector<std::vector<std::byte>> segments, const JournalKey& key) {
  RecoveryResult result;
  result.had_leftover = true;
  bool is_stopped = false;
  for (std::vector<std::byte>& read : segments) {
    const std::vector<std::byte> segment = std::move(read);
    Result<std::vector<Sequenced<ChangeRecord>>> decoded = decode_changes(segment, key);
    std::vector<Sequenced<ChangeRecord>>* values = decoded.value_or_null();
    if (values == nullptr) {
      continue;
    }
    for (Sequenced<ChangeRecord>& value : *values) {
      result.next_sequence = std::max(result.next_sequence, value.sequence + 1);
      if (std::holds_alternative<StopMarker>(value.record)) {
        is_stopped = true;
      } else if (std::holds_alternative<BeginMarker>(value.record)) {
        is_stopped = false;
      } else if (!is_stopped) {
        result.changes.push_back(std::move(value));
      }
    }
  }
  result.changes = select_replayed(std::move(result.changes));
  return result;
}

Error not_applied(const JournalStore& store, const std::string& reason) {
  return Error{.code = ErrorCode::kJournalNotApplied,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "the journal " + store.directory() + " cannot be applied: " + reason};
}

// 最後のディスクの状態に残っていた候補と、その後に足した候補を合わせる
BlockCandidates candidates_of(const StateRecord& base, const std::vector<DiscRecord>& tail) {
  CandidateSet candidates;
  candidates.add(base.candidates);
  for (const DiscRecord& record : tail) {
    const auto* added = std::get_if<CandidateRecord>(&record);
    if (added != nullptr) {
      candidates.add(added->added);
    }
  }
  return candidates.blocks();
}

// 途中のメタデータの上書きのレコードの中身を、書いた順に集める
std::vector<OverwriteImage> images_of(std::vector<DiscRecord> tail) {
  std::vector<OverwriteImage> images;
  for (DiscRecord& record : tail) {
    auto* overwrite = std::get_if<OverwriteRecord>(&record);
    if (overwrite != nullptr) {
      std::ranges::move(overwrite->images, std::back_inserter(images));
    }
  }
  return images;
}

std::vector<EccImage> views_of(const std::vector<DiscRecord>& tail) {
  std::vector<EccImage> views;
  for (const DiscRecord& record : tail) {
    const auto* overwrite = std::get_if<OverwriteRecord>(&record);
    if (overwrite == nullptr) {
      continue;
    }
    for (const OverwriteImage& image : overwrite->images) {
      views.push_back(EccImage{.lba = image.lba, .bytes = image.bytes});
    }
  }
  return views;
}

StateRecord state_after(const StateRecord& base, const std::vector<DiscRecord>& tail,
                        std::optional<std::uint64_t> recorded_blocks) {
  StateRecord state = with_images(base, views_of(tail));
  state.recorded_blocks = recorded_blocks;
  return state;
}

std::vector<Lba> lbas_of(const StateRecord& state) {
  std::vector<Lba> lbas;
  lbas.reserve(state.blocks.size());
  for (const WatchedBlock& block : state.blocks) {
    lbas.push_back(block.lba);
  }
  return lbas;
}

// ディスクのログの、最後のディスクの状態と、その後のレコード
struct DiscLog {
  StateRecord base;
  std::vector<DiscRecord> tail;
};

Result<DiscLog> read_disc_log(JournalStore& store, const JournalKey& key) {
  Result<std::vector<std::vector<std::byte>>> read = store.read_log(JournalLog::kDisc);
  std::vector<std::vector<std::byte>>* segments = read.value_or_null();
  if (segments == nullptr) {
    return not_applied(store, read.error_if_failed()->detail);
  }
  std::optional<std::vector<DiscRecord>> records = disc_records(std::move(*segments), key);
  if (!records.has_value()) {
    return not_applied(store, "the disc log is damaged");
  }
  const auto last = std::ranges::find_if(
      records->rbegin(), records->rend(),
      [](const DiscRecord& record) { return std::holds_alternative<StateRecord>(record); });
  if (last == records->rend()) {
    return not_applied(store, "the disc log has no disc state");
  }
  StateRecord base = std::move(std::get<StateRecord>(*last));
  records->erase(records->begin(), last.base());
  return DiscLog{.base = std::move(base), .tail = std::move(*records)};
}

}  // namespace

Result<RecoveryResult> recover_journal(JournalStore& store, const JournalKey& key,
                                       DeviceSession& session,
                                       std::optional<std::uint64_t> recorded_blocks,
                                       Logger& logger) {
  if (!store.has_journal(key)) {
    return RecoveryResult{};
  }
  const Result<void> opened = store.open(key, false);
  const Error* unopened = opened.error_if_failed();
  if (unopened != nullptr) {
    return store.is_used_elsewhere() ? *unopened : not_applied(store, unopened->detail);
  }
  Result<DiscLog> disc = read_disc_log(store, key);
  DiscLog* log = disc.value_or_null();
  if (log == nullptr) {
    return *disc.error_if_failed();
  }
  const CapturedState current = capture_blocks(session, lbas_of(log->base), recorded_blocks);
  const std::vector<std::string> mismatches = check_disc_state(log->base, log->tail, current);
  if (!mismatches.empty()) {
    for (const std::string& mismatch : mismatches) {
      log_error(logger, "the disc does not match the journal: " + mismatch);
    }
    RecoveryResult rejected;
    rejected.had_leftover = true;
    rejected.is_rejected = true;
    return rejected;
  }
  if (!log->base.is_applicable) {
    return not_applied(store, "changes were recorded while the journal was stopped");
  }
  Result<std::vector<std::vector<std::byte>>> changes = store.read_log(JournalLog::kChanges);
  std::vector<std::vector<std::byte>>* change_segments = changes.value_or_null();
  if (change_segments == nullptr) {
    return not_applied(store, changes.error_if_failed()->detail);
  }
  RecoveryResult result = change_records(std::move(*change_segments), key);
  result.disc_state = state_after(log->base, log->tail, recorded_blocks);
  if (!recorded_blocks.has_value()) {
    result.candidates = candidates_of(log->base, log->tail);
  }
  result.images = images_of(std::move(log->tail));
  return result;
}

}  // namespace rurifs
