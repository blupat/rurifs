#include "rurifs/fuse/mount_journal.hpp"

#include <source_location>
#include <utility>

#include "rurifs/common/parse_failure.hpp"
#include "rurifs/fs/disc_state.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/track_space.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {
namespace {

void warn(Logger& logger, const std::string& message) {
  if (logger.enabled(LogLevel::kWarn)) {
    logger.log(LogLevel::kWarn, std::source_location::current(), message);
  }
}

class AcceptAnyVolume final : public VolumeAcceptance {
 public:
  [[nodiscard]] Result<void> accept(const VolumeLayout& /*layout*/) override { return {}; }
};

// ログと解析の失敗を捨てるのは、後の読み込みがもう一度出すため
Result<VolumeLayout> probe_structures(DeviceIoLock& lock, const MediaInfo& media,
                                      const RecordedRangeMap& range) {
  Logger silent;
  ParseFailureLog failures(1);
  AcceptAnyVolume acceptance;
  VolumeProbe probe(lock, silent);
  return probe.probe(media, range, failures, acceptance);
}

std::optional<JournalKey> leftover_key(DeviceSession& session, const MetadataEntries& entries) {
  for (const bool is_mirror : {false, true}) {
    const Result<std::optional<JournalKey>> read = read_journal_key(session, entries, is_mirror);
    const std::optional<JournalKey>* key = read.value_or_null();
    if (key != nullptr) {
      return *key;
    }
  }
  return std::nullopt;
}

Result<std::optional<std::uint64_t>> recorded_blocks_of(DeviceSession& session,
                                                        const MediaInfo& media,
                                                        const MetadataEntries& entries) {
  if (!media.has_pseudo_overwrite) {
    return std::optional<std::uint64_t>{};
  }
  const Result<TrackSpace> loaded =
      TrackSpace::load(session, entries.partition_start + entries.file_block);
  const TrackSpace* tracks = loaded.value_or_null();
  if (tracks == nullptr) {
    return *loaded.error_if_failed();
  }
  return std::optional<std::uint64_t>{tracks->recorded_blocks()};
}

Result<RecoveryResult> recover_into_table(const PreparedJournal& journal,
                                          const std::string& directory, const JournalKey& key,
                                          DeviceSession& session, const MediaInfo& media,
                                          const MetadataEntries& entries, Logger& logger) {
  const Result<void> rooted = journal.store->prepare_root();
  const Error* unrooted = rooted.error_if_failed();
  if (unrooted != nullptr) {
    return unrooted->code == ErrorCode::kPermissionDenied
               ? *unrooted
               : journal_not_applied(directory, unrooted->detail);
  }
  const Result<std::optional<std::uint64_t>> counted = recorded_blocks_of(session, media, entries);
  const std::optional<std::uint64_t>* recorded_blocks = counted.value_or_null();
  if (recorded_blocks == nullptr) {
    return journal_not_applied(directory, "the recorded blocks of the disc cannot be counted");
  }
  Result<RecoveryResult> result =
      recover_journal(*journal.store, key, session, *recorded_blocks, logger);
  RecoveryResult* recovered = result.value_or_null();
  if (recovered != nullptr) {
    std::vector<OverwriteImage> images = std::move(recovered->images);
    for (OverwriteImage& image : images) {
      session.recovered().put(image.lba, std::move(image.bytes));
    }
  }
  return result;
}

PreparedJournal journal_at(std::unique_ptr<FileCalls> calls, const MountOptions& opts,
                           Logger& logger) {
  PreparedJournal prepared;
  prepared.calls = std::move(calls);
  prepared.store =
      std::make_unique<JournalStore>(*prepared.calls, logger, opts.journal_dir, opts.journal_limit);
  return prepared;
}

Result<std::optional<PreparedJournal>> prepare_new_journal(DeviceIoLock& lock,
                                                           const MountOptions& opts,
                                                           const VolumeLayout& layout,
                                                           bool is_using_mirror, Logger& logger) {
  std::optional<PreparedJournal> unused;
  if (opts.journal_dir.empty()) {
    warn(logger,
         "no journal directory (set journal_dir, XDG_STATE_HOME or HOME); changes are "
         "not journaled");
    return unused;
  }
  const MetadataEntries entries = metadata_entries_of(layout).value_or(MetadataEntries{});
  DeviceSession session = lock.begin_session("journal-key");
  const Result<std::optional<JournalKey>> read =
      read_journal_key(session, entries, is_using_mirror);
  const std::optional<JournalKey>* key = read.value_or_null();
  if (key == nullptr) {
    warn(logger, "the journal key cannot be read; changes are not journaled: " +
                     read.error_if_failed()->detail);
    return unused;
  }
  PreparedJournal prepared = journal_at(std::make_unique<PosixFileCalls>(), opts, logger);
  prepared.key = *key;
  const Result<void> rooted = prepared.store->prepare_root();
  const Error* unrooted = rooted.error_if_failed();
  if (unrooted != nullptr && unrooted->code == ErrorCode::kPermissionDenied) {
    return *unrooted;
  }
  if (unrooted != nullptr) {
    warn(logger,
         "the journal directory cannot be used; changes are not journaled: " + unrooted->detail);
    return unused;
  }
  if (key->has_value() && prepared.store->has_journal(**key)) {
    return journal_not_applied(opts.journal_dir, "it was not found before reading the volume");
  }
  return std::optional<PreparedJournal>{std::move(prepared)};
}

Result<void> set_aside(const PreparedJournal& journal, const Error& failure,
                       const std::string& directory, Logger& logger) {
  const Result<std::string> renamed = journal.store->reject(journal.key.value_or(JournalKey{}));
  const std::string* name = renamed.value_or_null();
  if (name == nullptr) {
    return journal_not_applied(directory, renamed.error_if_failed()->detail);
  }
  warn(logger, failure.detail + "; mounting without it. The journal is kept as " + *name);
  return {};
}

bool has_leftover_journal(const MountOptions& opts, DeviceIoLock& lock, const VolumeLayout& layout,
                          bool is_using_mirror, Logger& logger) {
  if (opts.journal_dir.empty()) {
    return false;
  }
  const MetadataEntries entries = metadata_entries_of(layout).value_or(MetadataEntries{});
  DeviceSession session = lock.begin_session("journal-key");
  const Result<std::optional<JournalKey>> read =
      read_journal_key(session, entries, is_using_mirror);
  const std::optional<JournalKey>* key = read.value_or_null();
  if (key == nullptr || !key->has_value()) {
    return false;
  }
  const PreparedJournal journal = journal_at(std::make_unique<PosixFileCalls>(), opts, logger);
  return journal.store->has_journal(**key);
}

}  // namespace

Error disc_not_recovered(const std::string& directory, const std::string& reason) {
  return Error{.code = ErrorCode::kDiscNotRecovered,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "a journal of this disc is left in " + directory +
                         ", but the disc cannot be written: " + reason};
}

Error journal_not_applied(const std::string& directory, const std::string& reason) {
  return Error{.code = ErrorCode::kJournalNotApplied,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "the journal in " + directory + " cannot be applied: " + reason};
}

JournalAttempt recover_leftover_journal(std::unique_ptr<FileCalls> calls, DeviceIoLock& lock,
                                        const MediaInfo& media, const RecordedRangeMap& range,
                                        const MountOptions& opts, Logger& logger) {
  JournalAttempt attempt;
  if (opts.journal_dir.empty()) {
    return attempt;
  }
  PreparedJournal journal = journal_at(std::move(calls), opts, logger);
  if (!journal.store->has_any_journal()) {
    return attempt;
  }
  const Result<VolumeLayout> probed = probe_structures(lock, media, range);
  const VolumeLayout* layout = probed.value_or_null();
  if (layout == nullptr) {
    return attempt;
  }
  attempt.entries = metadata_entries_of(*layout);
  if (!attempt.entries.has_value()) {
    return attempt;
  }
  DeviceSession session = lock.begin_session("journal-recovery");
  journal.key = leftover_key(session, *attempt.entries);
  if (!journal.key.has_value() || !journal.store->has_journal(*journal.key)) {
    return attempt;
  }
  Result<RecoveryResult> result = recover_into_table(journal, opts.journal_dir, *journal.key,
                                                     session, media, *attempt.entries, logger);
  RecoveryResult* recovered = result.value_or_null();
  if (recovered != nullptr) {
    journal.recovered = std::move(*recovered);
  } else if (journal.store->is_used_elsewhere()) {
    attempt.is_used_elsewhere = true;
  } else {
    attempt.failure = *result.error_if_failed();
  }
  attempt.journal = std::move(journal);
  return attempt;
}

Result<std::optional<PreparedJournal>> settle_journal(JournalAttempt attempt, DeviceIoLock& lock,
                                                      const MountOptions& opts,
                                                      const VolumeLayout& layout,
                                                      bool is_using_mirror, Logger& logger) {
  if (attempt.is_used_elsewhere) {
    warn(logger, "the journal is used by another mount; changes are not journaled");
    return std::optional<PreparedJournal>{};
  }
  if (!attempt.journal.has_value()) {
    return prepare_new_journal(lock, opts, layout, is_using_mirror, logger);
  }
  if (attempt.failure.has_value()) {
    if (!opts.recovers_partially || attempt.failure->code != ErrorCode::kJournalNotApplied) {
      return *attempt.failure;
    }
    const Result<void> kept =
        set_aside(*attempt.journal, *attempt.failure, opts.journal_dir, logger);
    const Error* unkept = kept.error_if_failed();
    if (unkept != nullptr) {
      return *unkept;
    }
    return prepare_new_journal(lock, opts, layout, is_using_mirror, logger);
  }
  if (!attempt.journal->recovered.is_rejected) {
    return std::move(attempt.journal);
  }
  const Result<std::string> renamed =
      attempt.journal->store->reject(attempt.journal->key.value_or(JournalKey{}));
  const Error* unrenamed = renamed.error_if_failed();
  if (unrenamed != nullptr) {
    warn(logger,
         "the journal of another state of the disc cannot be set aside; changes are not "
         "journaled: " +
             unrenamed->detail);
    return std::optional<PreparedJournal>{};
  }
  return prepare_new_journal(lock, opts, layout, is_using_mirror, logger);
}

bool has_journal_to_apply(const JournalAttempt& attempt, const MountOptions& opts,
                          DeviceIoLock& lock, const VolumeLayout& layout, bool is_using_mirror,
                          Logger& logger) {
  if (attempt.journal.has_value()) {
    return !attempt.is_used_elsewhere && !attempt.journal->recovered.is_rejected;
  }
  return has_leftover_journal(opts, lock, layout, is_using_mirror, logger);
}

void warn_leftover_journal(const MountOptions& opts, DeviceIoLock& lock, const VolumeLayout& layout,
                           bool is_using_mirror, Logger& logger) {
  if (has_leftover_journal(opts, lock, layout, is_using_mirror, logger)) {
    warn(logger, "a journal of this disc is left in " + opts.journal_dir +
                     "; it is applied at the next read-write mount");
  }
}

void attach_journal_to(FileSystemHandle& handle, PreparedJournal prepared,
                       const BlockCandidates& unreferenced, std::uint32_t integrity_type,
                       Logger& logger) {
  MetadataCommitter& committer = *handle.metadata_committer;
  const bool had_leftover = prepared.recovered.had_leftover;
  if (!prepared.recovered.disc_state.has_value()) {
    DeviceSession session = handle.lock->begin_session("journal-state");
    const DiscStateSource source{.integrity_lba = committer.integrity_lba(),
                                 .bitmaps = committer.bitmap_areas(),
                                 .recorded_blocks = committer.recorded_blocks()};
    prepared.recovered.disc_state = capture_disc_state(session, source).state;
  }
  StateRecord state = std::move(*prepared.recovered.disc_state);
  state.candidates = unreferenced;
  handle.file_calls = std::move(prepared.calls);
  handle.journal_store = std::move(prepared.store);
  handle.journal = std::make_unique<Journal>(*handle.journal_store, *handle.file_calls, logger,
                                             std::move(state), prepared.key);
  committer.set_observer(handle.journal.get());
  handle.replay = std::move(prepared.recovered.changes);
  handle.journal_key = prepared.key;
  handle.continues_journal = had_leftover;
  handle.next_sequence = prepared.recovered.next_sequence;
  if (!had_leftover || integrity_type != LogicalVolumeIntegrityDescriptor::kIntegrityTypeOpen) {
    return;
  }
  committer.reclaim(unreferenced);
  // Close に入れる空きの数は、空きに戻した後のもの
  const EditGuard edits = handle.tree_writer->hold_edits();
  committer.expect_close(handle.tree_writer->integrity_values(edits));
}

Result<void> start_journal(FileSystemHandle& handle, const ReplayOutcome& replayed,
                           const MountOptions& opts, Logger& logger) {
  if (!replayed.second_names.empty()) {
    return disc_not_recovered(opts.journal_dir,
                              "a directory is still referenced by more than one "
                              "name after applying the journal: " +
                                  replayed.second_names.front().name);
  }
  if (!handle.journal_key.has_value()) {
    return {};
  }
  if (replayed.failed > 0) {
    if (!opts.recovers_partially) {
      return journal_not_applied(
          opts.journal_dir,
          std::to_string(replayed.failed) +
              " records cannot be replayed; the first one: " + replayed.first_failure);
    }
    const Result<std::string> kept = handle.journal_store->keep_copy();
    const std::string* name = kept.value_or_null();
    if (name == nullptr) {
      return journal_not_applied(opts.journal_dir, kept.error_if_failed()->detail);
    }
    warn(logger, std::to_string(replayed.failed) +
                     " journal records were not restored; the journal is kept as " + *name);
  }
  const Result<void> started =
      handle.journal->start(*handle.journal_key, handle.continues_journal, handle.next_sequence);
  const Error* unstarted = started.error_if_failed();
  if (unstarted != nullptr) {
    warn(logger, "the journal cannot be created; changes are not journaled: " + unstarted->detail);
    return {};
  }
  if (!replayed.is_complete) {
    handle.journal->stop_after_partial_replay();
  }
  return {};
}

}  // namespace rurifs
