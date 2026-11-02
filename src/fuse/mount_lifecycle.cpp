#include "blurayfs/fuse/mount_lifecycle.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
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

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/image_optical_device.hpp"
#include "blurayfs/device/media_probe.hpp"
#include "blurayfs/device/ready_waiter.hpp"
#include "blurayfs/device/scsi_optical_device.hpp"
#include "blurayfs/fs/unrecorded_check.hpp"
#include "blurayfs/udf/format_support.hpp"
#include "blurayfs/udf/tree_build_pipeline.hpp"
#include "blurayfs/udf/volume_probe.hpp"

namespace blurayfs {
namespace {

Result<std::unique_ptr<OpticalDevice>> open_target(const MountOptions& opts, SystemCalls& calls) {
  if (opts.image_path.has_value()) {
    Result<std::vector<std::byte>> image = load_image_file(*opts.image_path);
    std::vector<std::byte>* loaded = image.value_or_null();
    if (loaded == nullptr) {
      return *image.error_if_failed();
    }
    return std::unique_ptr<OpticalDevice>{std::make_unique<ImageOpticalDevice>(std::move(*loaded))};
  }
  auto device = std::make_unique<ScsiOpticalDevice>(calls);
  const Result<void> opened = device->open(opts.device_path, /*exclusive=*/true);
  const Error* failure = opened.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return std::unique_ptr<OpticalDevice>{std::move(device)};
}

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
};

Result<BuiltTree> build_tree(DeviceIoLock& lock, const RecordedRangeMap& range,
                             Statistics& statistics, Logger& logger, const VolumeLayout& layout,
                             const TreeBuildConfig& config, ParseFailureLog& failures) {
  PartitionMapper partitions(layout.partitions);
  TreeBuildPipeline pipeline(lock, range, statistics, logger, config);
  const TreeBuildWiring wiring = pipeline.wire(partitions, failures);
  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
  if (wired == nullptr) {
    return std::get_if<TreeBuildFailure>(&wiring)->error;
  }
  Result<MetadataTree> built = wired->get().build(layout, failures);
  MetadataTree* tree = built.value_or_null();
  if (tree == nullptr) {
    return *built.error_if_failed();
  }
  return BuiltTree{.tree = std::move(*tree), .partitions = std::move(partitions)};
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

}  // namespace

MountLifecycle::MountLifecycle(SystemCalls& calls) noexcept : calls_(calls) {}

Result<FileSystemHandle> MountLifecycle::startup(const MountOptions& opts, Statistics& statistics,
                                                 Logger& logger, ParseFailureLog& failures) {
  Result<std::unique_ptr<OpticalDevice>> opened = open_target(opts, calls_);
  std::unique_ptr<OpticalDevice>* device = opened.value_or_null();
  if (device == nullptr) {
    return *opened.error_if_failed();
  }
  state_.store(MountState::kAcquired, std::memory_order_release);

  auto lock = std::make_unique<DeviceIoLock>(
      **device, statistics, logger,
      DeviceIoLock::Config{.unit_attention_retry_limit = opts.ua_retry_limit});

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

  const TreeBuildConfig config{
      .retry =
          RetryingBlockReader::Config{
              .retry_limit = opts.read_retries,
              .initial_backoff = std::chrono::milliseconds{opts.retry_backoff_ms},
              .max_backoff = std::chrono::milliseconds{opts.retry_backoff_max_ms}},
      .limits =
          AllocationDescriptorReader::Limits{.max_extents_per_file = opts.max_extents_per_file,
                                             .max_chain_length = opts.max_ad_chain},
      .metadata_cache_bytes = opts.cache_size};
  TreeStartAcceptance acceptance(*lock, range, statistics, logger, *identified, config);
  VolumeProbe probe(*lock, logger);
  Result<VolumeLayout> layout = probe.probe(*identified, range, failures, acceptance);
  const VolumeLayout* probed = layout.value_or_null();
  if (probed == nullptr) {
    return *layout.error_if_failed();
  }
  const FormatSupport support = classify_format(*probed, *identified);
  if (support != FormatSupport::kSupported) {
    return Error{.code = ErrorCode::kUnsupportedFormat,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = std::string{to_string(support)}};
  }

  Result<BuiltTree> built = build_tree(*lock, range, statistics, logger, *probed, config, failures);
  BuiltTree* tree = built.value_or_null();
  if (tree == nullptr) {
    return *built.error_if_failed();
  }
  report_files_referencing_unrecorded(
      logger, find_files_referencing_unrecorded(tree->tree, tree->partitions, range,
                                                kReportedUnrecordedPaths));
  const std::uint64_t drive_free_blocks = query_drive_free_blocks(*lock, tree->partitions, logger);
  lock->medium().start_watching();
  state_.store(MountState::kProbed, std::memory_order_release);
  auto tree_source =
      std::make_unique<SnapshotSource>(std::make_shared<const MetadataTree>(std::move(tree->tree)));
  return FileSystemHandle{
      .device = std::move(*device),
      .lock = std::move(lock),
      .tree_source = std::move(tree_source),
      .partitions = std::move(tree->partitions),
      .medium_blocks = std::max(identified->total_blocks,
                                probed->session.has_value() ? probed->session->end : Lba{0}),
      .drive_free_blocks = drive_free_blocks};
}

void MountLifecycle::watch_medium(FileSystemHandle& handle, KernelCacheNotifier& notifier) {
  watcher_ = std::jthread(invalidate_on_change, std::ref(handle.lock->medium()),
                          std::cref(*handle.tree_source), std::ref(notifier));
}

void MountLifecycle::shutdown(FileSystemHandle& handle, const MountOptions& opts, Logger& logger) {
  watcher_ = std::jthread{};
  {
    DeviceSession session = handle.lock->begin_session("release");
    static_cast<void>(session.allow_medium_removal());
    if (opts.eject_on_unmount) {
      eject_or_warn(session, logger);
    }
  }
  state_.store(MountState::kStopped, std::memory_order_release);
}

MountState MountLifecycle::state() const noexcept { return state_.load(std::memory_order_acquire); }

}  // namespace blurayfs
