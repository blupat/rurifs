#include "rurifs/fuse/mount_lifecycle.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/media_probe.hpp"
#include "rurifs/device/ready_waiter.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/unrecorded_check.hpp"
#include "rurifs/fuse/mount_journal.hpp"
#include "rurifs/udf/disc_layout.hpp"
#include "rurifs/udf/format_support.hpp"
#include "rurifs/udf/track_space.hpp"
#include "rurifs/udf/tree_build_pipeline.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {
namespace {

Result<MediaInfo> identify_ready_media(DeviceIoLock& lock, ReadyWaiter& waiter, Logger& logger) {
  DeviceSession session = lock.begin_session("ready");
  const Result<void> ready = waiter.wait(session);
  const Error* not_ready = ready.error_if_failed();
  if (not_ready != nullptr) {
    return *not_ready;
  }
  const Result<void> prevented = session.prevent_medium_removal();
  const Error* removable = prevented.error_if_failed();
  if (removable != nullptr) {
    return *removable;
  }
  return identify_media(session, logger);
}

void invalidate_on_change(std::stop_token token, MediumWatch& medium, const SnapshotSource& source,
                          KernelCacheNotifier& notifier) {
  if (!medium.wait_for_change(std::move(token))) {
    return;
  }
  for (const Ino ino : source.acquire().inodes()) {
    notifier.invalidate_inode(ino);
  }
}

void report_unread_recorded_range(const Error& error, Logger& logger, ParseFailureLog& failures) {
  failures.record(ParseFailure{
      .location = LogicalBlockAddress{.logical_block_number =
                                          static_cast<std::uint32_t>(error.lba.value_or(0)),
                                      .partition_reference_number = 0},
      .descriptor = "RecordedRange",
      .error = error.code,
      .action = FailureAction::kContinued,
      .path = std::nullopt,
      .detail = error.detail});
  if (!logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "recorded range: ";
  message.append(to_string(error.code));
  message.append(", continuing without it");
  logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

struct BuiltTree {
  MetadataTree tree;
  PartitionMapper partitions;
  EntityId file_set_domain;
  std::optional<FreeSpace> free_space;
  TreeWriteFacts facts;
  std::vector<DirectoryName> second_names;
};

bool has_named_streams(const MetadataTree& tree) {
  const std::vector<Ino> inodes = tree.inodes();
  return std::ranges::any_of(inodes,
                             [&tree](Ino ino) { return tree.node(ino)->has_named_streams(); });
}

Result<BuiltTree> build_tree(DeviceIoLock& lock, const RecordedRangeMap& range,
                             Statistics& statistics, Logger& logger, const VolumeLayout& layout,
                             const TreeBuildConfig& config, ParseFailureLog& failures,
                             bool reads_file_set, ReferenceFilter* filter) {
  PartitionMapper partitions(layout.partitions);
  partitions.set_reference_filter(filter);
  TreeBuildPipeline pipeline(lock, range, statistics, logger, config);
  const TreeBuildWiring wiring = pipeline.wire(partitions, failures);
  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
  if (wired == nullptr) {
    return std::get_if<TreeBuildFailure>(&wiring)->error;
  }
  EntityId file_set_domain{};
  if (reads_file_set) {
    const Result<FileSetInfo> file_set = wired->get().read_file_set(layout);
    const FileSetInfo* read = file_set.value_or_null();
    if (read == nullptr) {
      return *file_set.error_if_failed();
    }
    file_set_domain = read->domain_id;
  }
  Result<MetadataTree> built = wired->get().build(layout, failures);
  MetadataTree* tree = built.value_or_null();
  if (tree == nullptr) {
    return *built.error_if_failed();
  }
  std::optional<FreeSpace> free_space;
  TreeWriteFacts facts;
  if (reads_file_set) {
    free_space = wired->get().read_free_space(failures);
    facts.has_unique_id_mapping = wired->get().has_unique_id_mapping(layout, failures);
    facts.has_named_streams = has_named_streams(*tree);
    facts.is_using_mirror = partitions.is_using_mirror();
  }
  // PartitionMapper はマウント中も要求を処理するスレッドが使う
  partitions.set_reference_filter(nullptr);
  const std::span<const DirectoryName> second_names = wired->get().second_names();
  return BuiltTree{.tree = std::move(*tree),
                   .partitions = std::move(partitions),
                   .file_set_domain = file_set_domain,
                   .free_space = std::move(free_space),
                   .facts = facts,
                   .second_names = {second_names.begin(), second_names.end()}};
}

std::optional<TrackSpace> load_track_space(DeviceIoLock& lock, const MediaInfo& media,
                                           const std::optional<FreeSpace>& free_space,
                                           Logger& logger, ParseFailureLog& failures) {
  if (!media.has_pseudo_overwrite || !free_space.has_value()) {
    return std::nullopt;
  }
  DeviceSession session = lock.begin_session("track-space");
  Result<TrackSpace> loaded = TrackSpace::load(session, free_space->metadata_last_lba);
  TrackSpace* tracks = loaded.value_or_null();
  if (tracks != nullptr) {
    return std::move(*tracks);
  }
  const Error& error = *loaded.error_if_failed();
  failures.record(ParseFailure{.location = LogicalBlockAddress{},
                               .descriptor = "TrackInformation",
                               .error = error.code,
                               .action = FailureAction::kContinued,
                               .path = std::nullopt,
                               .detail = error.detail});
  if (logger.enabled(LogLevel::kWarn)) {
    std::string message = "track information: ";
    message.append(to_string(error.code));
    logger.log(LogLevel::kWarn, std::source_location::current(), message);
  }
  return std::nullopt;
}

Result<void> check_writable(const VolumeLayout& layout, const MediaInfo& media,
                            const EntityId& file_set_domain, const TreeWriteFacts& tree_facts,
                            const WriteFeatures& drive, const ParseFailureLog& failures,
                            std::size_t pending_names) {
  const WriteSupport support =
      classify_write_support(layout, media, file_set_domain, tree_facts, drive);
  if (support != WriteSupport::kWritable) {
    return Error{.code = ErrorCode::kReadOnly,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = std::string{to_string(support)}};
  }
  const std::size_t tolerated = (tree_facts.is_using_mirror ? 1U : 0U) + pending_names;
  if (failures.total() != tolerated) {
    return Error{.code = ErrorCode::kReadOnly,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the disc has " + std::to_string(failures.total() - pending_names) +
                           " parse failures; writing could lose the entries that were skipped"};
  }
  return {};
}

std::optional<Error> refusal_of(const MountOptions& opts, const VolumeLayout& layout,
                                const MediaInfo& media, const EntityId& file_set_domain,
                                const TreeWriteFacts& tree_facts, const WriteFeatures& drive,
                                const ParseFailureLog& failures, std::size_t pending_names) {
  if (opts.access == AccessMode::kReadOnly) {
    return std::nullopt;
  }
  const Result<void> writable =
      check_writable(layout, media, file_set_domain, tree_facts, drive, failures, pending_names);
  const Error* refused = writable.error_if_failed();
  return refused == nullptr ? std::nullopt : std::optional<Error>{*refused};
}

void eject_or_warn(DeviceSession& session, Logger& logger) {
  const Result<void> ejected = session.eject_medium();
  const Error* error = ejected.error_if_failed();
  if (error == nullptr || !logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "eject on unmount failed: ";
  message.append(to_string(error->code));
  logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

WriteFeatures query_write_features(const MountOptions& opts, DeviceIoLock& lock, Logger& logger) {
  if (opts.access == AccessMode::kReadOnly) {
    return WriteFeatures{};
  }
  DeviceSession session = lock.begin_session("write-features");
  return identify_write_features(session, logger);
}

std::uint64_t query_drive_free_blocks(DeviceIoLock& lock, const PartitionMapper& partitions,
                                      Logger& logger) {
  if (!has_unknown_free_space(partitions.entries())) {
    return 0;
  }
  DeviceSession session = lock.begin_session("free-blocks");
  Result<std::uint64_t> counted = count_free_blocks(session);
  const std::uint64_t* free_blocks = counted.value_or_null();
  if (free_blocks != nullptr) {
    return *free_blocks;
  }
  if (logger.enabled(LogLevel::kWarn)) {
    std::string message = "free space query failed, reporting no free space: ";
    message.append(to_string(counted.error_if_failed()->code));
    logger.log(LogLevel::kWarn, std::source_location::current(), message);
  }
  return 0;
}

// 読んだボリュームと、記録できるかの判定
struct ReadVolume {
  VolumeLayout layout;
  BuiltTree tree;
  WriteFeatures drive;
  std::optional<TrackSpace> tracks;
  std::vector<DirectoryName> second_names;  // 変更を当て終えてから判定する、2 つ目の名前
  std::optional<Error> refusal;             // 記録できない理由（-o ro では調べない）
  bool is_writable = false;
};

// 残っていたジャーナルの使い方
struct RecoveryView {
  ReferenceFilter* filter = nullptr;  // 空きに戻す候補があるとき
  bool applies_changes = false;       // マウントの後で変更を当てるか
};

Result<ReadVolume> read_volume(DeviceIoLock& lock, const MediaInfo& media,
                               const RecordedRangeMap& range, const MountOptions& opts,
                               const TreeBuildConfig& config, Statistics& statistics,
                               Logger& logger, ParseFailureLog& failures,
                               const RecoveryView& view) {
  TreeStartAcceptance acceptance(lock, range, statistics, logger, media, config);
  VolumeProbe probe(lock, logger);
  Result<VolumeLayout> layout = probe.probe(media, range, failures, acceptance);
  VolumeLayout* probed = layout.value_or_null();
  if (probed == nullptr) {
    return *layout.error_if_failed();
  }
  const FormatSupport support = classify_format(*probed, media);
  if (support != FormatSupport::kSupported) {
    return Error{.code = ErrorCode::kUnsupportedFormat,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = std::string{to_string(support)}};
  }
  Result<BuiltTree> built = build_tree(lock, range, statistics, logger, *probed, config, failures,
                                       opts.access != AccessMode::kReadOnly, view.filter);
  BuiltTree* tree = built.value_or_null();
  if (tree == nullptr) {
    return *built.error_if_failed();
  }
  const WriteFeatures drive = query_write_features(opts, lock, logger);
  std::optional<TrackSpace> tracks =
      load_track_space(lock, media, tree->free_space, logger, failures);
  if (!view.applies_changes) {
    tree->second_names.clear();
  }
  std::optional<Error> refusal =
      refusal_of(opts, *probed, media, tree->file_set_domain, tree->facts, drive, failures,
                 tree->second_names.size());
  const bool is_writable = opts.access != AccessMode::kReadOnly && !refusal.has_value();
  if (!is_writable) {
    tree->free_space.reset();
    tracks.reset();
  }
  std::vector<DirectoryName> second_names = std::move(tree->second_names);
  return ReadVolume{.layout = std::move(*probed),
                    .tree = std::move(*tree),
                    .drive = drive,
                    .tracks = std::move(tracks),
                    .second_names = std::move(second_names),
                    .refusal = std::move(refusal),
                    .is_writable = is_writable};
}

std::optional<CommitTargets> writer_targets(const ReadVolume& volume, const MediaInfo& media) {
  const std::uint32_t data_start_block = data_start_block_of(media.type, media.total_blocks);
  if (volume.tracks.has_value()) {
    return write_once_targets_of(volume.layout, data_start_block);
  }
  if (volume.tree.free_space.has_value()) {
    return commit_targets_of(volume.layout, data_start_block);
  }
  return std::nullopt;
}

struct RecoveredVolume {
  ReadVolume volume;
  std::optional<PreparedJournal> journal;
  BlockCandidates unreferenced;
};

bool is_writable(const Result<ReadVolume>& read) {
  const ReadVolume* volume = read.value_or_null();
  return volume != nullptr && volume->is_writable;
}

bool discard_recovered_blocks(DeviceIoLock& lock) {
  DeviceSession session = lock.begin_session("journal-recovery");
  if (session.recovered().empty()) {
    return false;
  }
  session.recovered().clear();
  return true;
}

bool applies_changes(const JournalAttempt& attempt) {
  return attempt.journal.has_value() && !attempt.failure.has_value() &&
         !attempt.is_used_elsewhere && !attempt.journal->recovered.is_rejected;
}

// 記録できないと決まったボリュームを、読み取り専用で続けてよいか
Result<void> settle_unwritable(const JournalAttempt& attempt, const ReadVolume& volume,
                               const MountOptions& opts, DeviceIoLock& lock, Logger& logger) {
  if (!volume.refusal.has_value()) {
    return {};
  }
  if (has_journal_to_apply(attempt, opts, lock, volume.layout,
                           volume.tree.partitions.is_using_mirror(), logger)) {
    return disc_not_recovered(opts.journal_dir, volume.refusal->detail);
  }
  if (opts.access == AccessMode::kReadWrite) {
    return *volume.refusal;
  }
  if (logger.enabled(LogLevel::kInfo)) {
    logger.log(
        LogLevel::kInfo, std::source_location::current(),
        "mounting read-only because rurifs cannot write the disc: " + volume.refusal->detail);
  }
  return {};
}

Result<RecoveredVolume> read_with_journal(DeviceIoLock& lock, const MediaInfo& media,
                                          const RecordedRangeMap& range, const MountOptions& opts,
                                          const TreeBuildConfig& config, Statistics& statistics,
                                          Logger& logger, ParseFailureLog& failures) {
  JournalAttempt attempt;
  if (opts.access != AccessMode::kReadOnly) {
    attempt = recover_leftover_journal(std::make_unique<PosixFileCalls>(), lock, media, range, opts,
                                       logger);
  }
  BlockCandidates candidates;
  if (attempt.journal.has_value()) {
    candidates = attempt.journal->recovered.candidates;
  }
  const MetadataEntries entries = attempt.entries.value_or(MetadataEntries{});
  ReferenceFilter filter(candidates, entries.physical_reference, entries.metadata_reference);
  const ParseFailureLog before = failures;
  Result<ReadVolume> read =
      read_volume(lock, media, range, opts, config, statistics, logger, failures,
                  RecoveryView{.filter = candidates.empty() ? nullptr : &filter,
                               .applies_changes = applies_changes(attempt)});
  if (!is_writable(read) && discard_recovered_blocks(lock)) {
    failures = before;
    read =
        read_volume(lock, media, range, opts, config, statistics, logger, failures, RecoveryView{});
    if (is_writable(read)) {
      attempt.failure = journal_not_applied(
          opts.journal_dir, "the disc cannot be written after applying the overwritten blocks");
    }
  }
  ReadVolume* volume = read.value_or_null();
  if (volume == nullptr) {
    return *read.error_if_failed();
  }
  if (!volume->is_writable) {
    const Result<void> unwritable = settle_unwritable(attempt, *volume, opts, lock, logger);
    const Error* refused = unwritable.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
    return RecoveredVolume{
        .volume = std::move(*volume), .journal = std::nullopt, .unreferenced = {}};
  }
  Result<std::optional<PreparedJournal>> settled =
      settle_journal(std::move(attempt), lock, opts, volume->layout,
                     volume->tree.partitions.is_using_mirror(), logger);
  std::optional<PreparedJournal>* journal = settled.value_or_null();
  if (journal == nullptr) {
    return *settled.error_if_failed();
  }
  return RecoveredVolume{.volume = std::move(*volume),
                         .journal = std::move(*journal),
                         .unreferenced = filter.unreferenced()};
}

struct WriterParts {
  std::unique_ptr<MetadataCommitter> committer;
  std::unique_ptr<TreeWriter> writer;
};

WriterParts make_writer(ReadVolume& volume, const std::optional<CommitTargets>& targets,
                        SnapshotSource& source, DeviceIoLock& lock, Logger& logger,
                        DataWriteMode data_write_mode) {
  if (!targets.has_value()) {
    return {};
  }
  FreeSpace space = std::move(volume.tree.free_space)
                        .value_or(FreeSpace{.physical = FreeSpaceMap({}, 0, {}),
                                            .metadata = FreeSpaceMap({}, 0, {})});
  std::unique_ptr<MetadataCommitter> committer;
  if (volume.tracks.has_value()) {
    committer =
        std::make_unique<MetadataCommitter>(*targets, std::move(space), std::move(*volume.tracks),
                                            logger, data_write_mode, standard_utc_offset_minutes());
  } else {
    committer = std::make_unique<MetadataCommitter>(*targets, std::move(space), logger,
                                                    data_write_mode, standard_utc_offset_minutes());
  }
  auto writer = std::make_unique<TreeWriter>(
      source, *committer, lock, volume.layout.integrity.value_or(LvidState{}).next_unique_id);
  return WriterParts{.committer = std::move(committer), .writer = std::move(writer)};
}

}  // namespace

MountLifecycle::MountLifecycle(DeviceOpener& opener) noexcept : opener_(opener) {}

DataWriteMode data_write_mode_of(const MountOptions& opts, const WriteFeatures& drive,
                                 MediaType media) {
  if (opts.verify_data) {
    return DataWriteMode::kVerified;
  }
  if (media == MediaType::kBdR && drive.can_vnr) {
    return DataWriteMode::kVnr;
  }
  if (media == MediaType::kBdRe && drive.can_stream) {
    return DataWriteMode::kStreaming;
  }
  return DataWriteMode::kVerified;
}

std::int16_t standard_utc_offset_minutes() {
  constexpr long kSecondsPerMinute = 60;
  ::tzset();
  return static_cast<std::int16_t>(-::timezone / kSecondsPerMinute);
}

Result<FileSystemHandle> MountLifecycle::startup(const MountOptions& opts, Statistics& statistics,
                                                 Logger& logger, ParseFailureLog& failures) {
  Result<std::unique_ptr<OpticalDevice>> opened =
      opener_.open(opts.device_path, /*exclusive=*/true);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  if (device == nullptr) {
    return *opened.error_if_failed();
  }
  state_.store(MountState::kAcquired, std::memory_order_release);

  auto lock = std::make_unique<DeviceIoLock>(**device, statistics, logger);

  SteadyWaitClock clock;
  ReadyWaiter waiter(
      clock, logger,
      ReadyWaiter::Config{.ready_timeout = std::chrono::seconds{opts.ready_timeout_sec},
                          .load_medium = opts.load_medium});
  Result<MediaInfo> media = identify_ready_media(*lock, waiter, logger);
  const MediaInfo* identified = media.value_or_null();
  if (identified == nullptr) {
    return *media.error_if_failed();
  }

  RecordedRangeMap range(*identified);
  // 各セッションはブロックの中だけで生かす。生きたまま次の呼び出しへ進むと、
  // その呼び出しが内部で lock->begin_session() を呼んだ時点で同じスレッドが
  // ロックの解放を待ち続け、自己デッドロックする。
  {
    DeviceSession session = lock->begin_session("recorded-range");
    const Result<void> refreshed = range.refresh(session);
    const Error* unread = refreshed.error_if_failed();
    if (unread != nullptr) {
      report_unread_recorded_range(*unread, logger, failures);
    }
  }

  const TreeBuildConfig config{.metadata_cache_bytes = opts.cache_size};
  Result<RecoveredVolume> read =
      read_with_journal(*lock, *identified, range, opts, config, statistics, logger, failures);
  RecoveredVolume* recovered = read.value_or_null();
  if (recovered == nullptr) {
    return *read.error_if_failed();
  }
  ReadVolume* volume = &recovered->volume;
  BuiltTree& tree = volume->tree;
  report_files_referencing_unrecorded(
      logger, find_files_referencing_unrecorded(tree.tree, tree.partitions, range,
                                                kReportedUnrecordedPaths));
  const std::uint64_t drive_free_blocks =
      volume->tracks.has_value() ? volume->tracks->free_blocks()
                                 : query_drive_free_blocks(*lock, tree.partitions, logger);
  lock->medium().start_watching();
  state_.store(MountState::kProbed, std::memory_order_release);
  auto tree_source =
      std::make_unique<SnapshotSource>(std::make_shared<const MetadataTree>(std::move(tree.tree)));
  if (!volume->is_writable) {
    warn_leftover_journal(opts, *lock, volume->layout, tree.partitions.is_using_mirror(), logger);
  }
  WriterParts writer =
      make_writer(*volume, writer_targets(*volume, *identified), *tree_source, *lock, logger,
                  data_write_mode_of(opts, volume->drive, identified->type));
  FileSystemHandle handle{
      .device = std::move(*device),
      .lock = std::move(lock),
      .tree_source = std::move(tree_source),
      .partitions = std::move(tree.partitions),
      .medium_blocks =
          std::max(identified->total_blocks,
                   volume->layout.session.has_value() ? volume->layout.session->end : Lba{0}),
      .drive_free_blocks = drive_free_blocks,
      .is_writable = writer.committer != nullptr,
      .metadata_committer = std::move(writer.committer),
      .tree_writer = std::move(writer.writer),
      .file_calls = nullptr,
      .journal_store = nullptr,
      .journal = nullptr,
      .replay = {},
      .journal_key = std::nullopt,
      .continues_journal = false,
      .next_sequence = 1,
      .second_names = std::move(volume->second_names)};
  if (recovered->journal.has_value()) {
    attach_journal_to(handle, std::move(*recovered->journal), recovered->unreferenced,
                      volume->layout.integrity.value_or(LvidState{}).integrity_type, logger);
  }
  return handle;
}

void MountLifecycle::watch_medium(FileSystemHandle& handle, KernelCacheNotifier& notifier) {
  watcher_ = std::jthread(invalidate_on_change, std::ref(handle.lock->medium()),
                          std::cref(*handle.tree_source), std::ref(notifier));
}

bool MountLifecycle::shutdown(FileSystemHandle& handle, const MountOptions& opts, Logger& logger,
                              Flusher* flusher) {
  // ALLOW の前に全 dirty データを書き出す (F-18 の順序 1)。失敗しても先へ進む。プロセスが終われば
  // dirty データは失われ、抑止を残しても取り戻せないため。
  bool is_flushed = true;
  if (flusher != nullptr) {
    const Result<void> finished = flusher->finish();
    is_flushed = finished.error_if_failed() == nullptr;
  }
  watcher_ = std::jthread{};
  {
    DeviceSession session = handle.lock->begin_session("release");
    static_cast<void>(session.allow_medium_removal());
    if (opts.eject_on_unmount) {
      eject_or_warn(session, logger);
    }
  }
  state_.store(MountState::kStopped, std::memory_order_release);
  return is_flushed;
}

MountState MountLifecycle::state() const noexcept { return state_.load(std::memory_order_acquire); }

}  // namespace rurifs
