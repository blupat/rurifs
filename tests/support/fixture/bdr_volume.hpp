#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_BDR_VOLUME_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_BDR_VOLUME_HPP

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/media_probe.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/ready_waiter.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/dump/capacity.hpp"
#include "rurifs/format/disc_formatter.hpp"
#include "rurifs/format/format_progress.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/directory_tree_builder.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/track_space.hpp"
#include "rurifs/udf/tree_build_pipeline.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

// 物理フォーマットと論理フォーマットを終えた仮想 BD-R と、その上の MetadataCommitter
// を作る支援コード。

namespace rurifs::fixture {

inline constexpr std::uint64_t kDiscBlocks = 550240;
inline constexpr std::uint16_t kProfileBdR = 0x0041;
inline constexpr std::uint32_t kBdrRootBlock = 1;

class NullClock final : public WaitClock {
 public:
  [[nodiscard]] std::chrono::steady_clock::time_point now() const override { return {}; }

  void sleep_for(std::chrono::milliseconds /*duration*/) override {}
};

// WRITE(12) の先頭の LBA を順に記録する装置。
class RecordingDevice final : public OpticalDevice {
 public:
  RecordingDevice(std::uint64_t total_blocks, ImageOpticalDevice::Config config)
      : inner(total_blocks, std::move(config)) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    ++commands;
    opcodes.push_back(std::to_integer<std::uint8_t>(cdb.front()));
    if (std::to_integer<std::uint8_t>(cdb.front()) == kOpcodeWrite12) {
      Lba lba = 0;
      for (std::size_t index = 2; index < 6; ++index) {
        lba = (lba << 8U) | std::to_integer<std::uint8_t>(cdb[index]);
      }
      writes.push_back(lba);
    }
    return inner.execute(cdb, data, timeout);
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override { return inner.capabilities(); }

  ImageOpticalDevice inner;
  std::vector<Lba> writes;
  std::size_t commands = 0;
  std::vector<std::uint8_t> opcodes;
};

inline MediaProfile unformatted_bd_r(bool supports_vnr = false) {
  MediaProfile media;
  if (supports_vnr) {
    media.bd_write_feature = true;
    media.bd_write_svnr = true;
  }
  media.current_profile = kProfileBdR;
  media.disc_status = 0;
  media.last_session_state = 0;
  media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  return media;
}

inline Timestamps fixed_times() {
  const FileTime time{std::chrono::microseconds{1'700'000'000'123'456}};
  return Timestamps{.access = time,
                    .modify = time,
                    .attribute = time,
                    .create = time,
                    .access_invalid = false,
                    .modify_invalid = false,
                    .attribute_invalid = false,
                    .create_invalid = false};
}

struct Mounted {
  VolumeLayout layout;
  MetadataTree tree;
  FreeSpace free_space;
  Lba metadata_last = 0;
  std::size_t extents = 0;
  std::size_t failures = 0;
  CapacityStats capacity;
};

// 物理フォーマットと論理フォーマットを終えた仮想 BD-R。
class BdrVolume {
 public:
  explicit BdrVolume(bool supports_vnr = false)
      : device_(kDiscBlocks, config(supports_vnr)),
        lock_(device_, statistics_, logger_),
        progress_(out_, logger_, false) {
    DiscFormatter formatter(lock_, clock_, progress_, logger_, DiscFormatter::Config{});
    const Result<void> formatted = formatter.format();
    is_formatted_ = formatted.error_if_failed() == nullptr;
  }

  [[nodiscard]] bool is_formatted() const noexcept { return is_formatted_; }
  [[nodiscard]] RecordingDevice& device() noexcept { return device_; }
  [[nodiscard]] DeviceIoLock& lock() noexcept { return lock_; }
  [[nodiscard]] Logger& logger() noexcept { return logger_; }

  [[nodiscard]] std::optional<Mounted> mount() {
    const Result<MediaInfo> media = identify_media(lock_, logger_);
    const MediaInfo* identified = media.value_or_null();
    if (identified == nullptr) {
      return std::nullopt;
    }
    RecordedRangeMap range(*identified);
    {
      DeviceSession session = lock_.begin_session("refresh");
      if (!range.refresh(session)) {
        return std::nullopt;
      }
    }
    ParseFailureLog failures(64);
    VolumeProbe probe(lock_, logger_);
    Result<VolumeLayout> layout = probe.probe(*identified, range, 1, failures);
    VolumeLayout* probed = layout.value_or_null();
    if (probed == nullptr) {
      return std::nullopt;
    }
    PartitionMapper partitions(probed->partitions);
    const TreeBuildConfig tree_config{};
    TreeBuildPipeline pipeline(lock_, range, statistics_, logger_, tree_config);
    const TreeBuildWiring wiring = pipeline.wire(partitions, failures);
    const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
    if (wired == nullptr) {
      return std::nullopt;
    }
    Result<MetadataTree> built = wired->get().build(*probed, failures);
    MetadataTree* tree = built.value_or_null();
    if (tree == nullptr) {
      return std::nullopt;
    }
    MediaInfo with_tracks = *identified;
    with_tracks.sequential_without_pow = true;
    RecordedRangeMap track_range(with_tracks);
    {
      DeviceSession session = lock_.begin_session("capacity");
      if (!track_range.refresh(session)) {
        return std::nullopt;
      }
    }
    const CapacityStats capacity = compute_capacity(*tree, partitions, track_range);
    std::vector<MetadataPartition::PhysicalRun> runs;
    std::uint64_t offset = 0;
    for (const PhysicalExtent& extent : partitions.metadata_extents()) {
      const std::uint64_t length = extent.block_count * kLogicalBlockSize;
      runs.push_back(MetadataPartition::PhysicalRun{.file_offset = offset,
                                                    .length = length,
                                                    .physical_start = extent.start_lba,
                                                    .kind = ExtentKind::kRecorded});
      offset += length;
    }
    const PartitionEntry& physical = probed->partitions.front();
    return Mounted{.layout = std::move(*probed),
                   .tree = std::move(*tree),
                   .free_space = write_once_free_space_of(
                       runs, physical.starting_location,
                       static_cast<std::uint32_t>(identified->total_blocks -
                                                  physical.starting_location - 288)),
                   .metadata_last = metadata_last_lba_of(runs).value_or(0),
                   .extents = runs.size(),
                   .failures = failures.total(),
                   .capacity = capacity};
  }

 private:
  static ImageOpticalDevice::Config config(bool supports_vnr) {
    ImageOpticalDevice::Config config;
    config.media = unformatted_bd_r(supports_vnr);
    return config;
  }

  RecordingDevice device_;
  Statistics statistics_;
  Logger logger_;
  DeviceIoLock lock_;
  std::ostringstream out_;
  FormatProgress progress_;
  NullClock clock_;
  bool is_formatted_ = false;
};

inline LogicalBlockAddress metadata_block(std::uint32_t block) {
  return LogicalBlockAddress{.logical_block_number = block, .partition_reference_number = 1};
}

inline DirectoryRewrite directory_rewrite(const LogicalBlockAddress& icb,
                                          const LogicalBlockAddress& parent,
                                          std::vector<DirectoryRecord> entries) {
  return DirectoryRewrite{.icb = icb,
                          .parent = parent,
                          .parent_unique_id = 0,
                          .entries = std::move(entries),
                          .owner = std::nullopt,
                          .times = fixed_times(),
                          .created = std::nullopt,
                          .parent_created = std::nullopt,
                          .link_count = std::nullopt,
                          .switches_first = false};
}

inline DirectoryRecord record_of(std::string_view name, const LogicalBlockAddress& icb,
                                 std::uint64_t unique_id, bool is_directory) {
  return DirectoryRecord{.name = std::string(name),
                         .icb = icb,
                         .unique_id = static_cast<std::uint32_t>(unique_id),
                         .is_directory = is_directory,
                         .is_hidden = false,
                         .created = std::nullopt};
}

inline DirectoryRecord created_record(std::string_view name, std::uint64_t unique_id,
                                      bool is_directory) {
  DirectoryRecord record = record_of(name, {}, unique_id, is_directory);
  record.created = 0;
  return record;
}

inline CreatedEntry created_entry(std::uint64_t unique_id, bool is_directory) {
  return CreatedEntry{.kind = is_directory ? FileKind::kDirectory : FileKind::kRegular,
                      .unique_id = unique_id,
                      .owner = OwnerAttributes{.mode = 0755, .uid = 0, .gid = 0},
                      .times = fixed_times(),
                      .link_count = 1,
                      .symlink_target = {}};
}

// `parent` の子を `existing` と、新しく作る 1
// つにする要求。作るものがディレクトリなら、その内容も書く。
inline CommitRequest creating_in(const LogicalBlockAddress& parent,
                                 std::vector<DirectoryRecord> existing, std::string_view name,
                                 std::uint64_t unique_id, bool is_directory) {
  CommitRequest request;
  existing.push_back(created_record(name, unique_id, is_directory));
  request.directories.push_back(
      directory_rewrite(parent, metadata_block(kBdrRootBlock), std::move(existing)));
  if (is_directory) {
    DirectoryRewrite created = directory_rewrite({}, parent, {});
    created.created = 0;
    created.owner = OwnerAttributes{.mode = 0755, .uid = 0, .gid = 0};
    request.directories.push_back(std::move(created));
  }
  request.created.push_back(created_entry(unique_id, is_directory));
  request.next_unique_id = unique_id + 1;
  return request;
}

inline const DirEntry* child_of(const Node& node, std::string_view name) {
  for (const DirEntry& entry : node.children()) {
    if (entry.name == name) {
      return &entry;
    }
  }
  return nullptr;
}

struct Recording {
  explicit Recording(BdrVolume& target, std::optional<Lba> anchor = std::nullopt,
                     DataWriteMode mode = DataWriteMode::kVerified)
      : volume(target), mounted(target.mount()) {
    if (!mounted.has_value()) {
      return;
    }
    DeviceSession session = volume.lock().begin_session("track-space");
    Result<TrackSpace> tracks = TrackSpace::load(session, anchor.value_or(mounted->metadata_last));
    TrackSpace* loaded = tracks.value_or_null();
    if (loaded == nullptr) {
      return;
    }
    committer.emplace(*write_once_targets_of(mounted->layout, 0), std::move(mounted->free_space),
                      std::move(*loaded), volume.logger(), mode, 0);
  }

  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(const CommitRequest& request) {
    DeviceSession session = volume.lock().begin_session("commit");
    return committer->commit(session, request);
  }

  [[nodiscard]] Result<void> close() {
    DeviceSession session = volume.lock().begin_session("close-integrity");
    return committer->close_integrity(session);
  }

  BdrVolume& volume;
  std::optional<Mounted> mounted;
  std::optional<MetadataCommitter> committer;
};

inline std::vector<std::byte> read_blocks(BdrVolume& volume, Lba lba, std::uint32_t count) {
  std::vector<std::byte> data(std::size_t{count} * kLogicalBlockSize);
  DeviceSession session = volume.lock().begin_session("read");
  const Result<std::size_t> read = session.read10(lba, count, data);
  if (read.value_or_null() == nullptr) {
    return {};
  }
  return data;
}

inline Lba nwa_of(BdrVolume& volume, std::uint16_t track) {
  DeviceSession session = volume.lock().begin_session("nwa");
  const Result<TrackInformation> info = session.read_track_information(track);
  const TrackInformation* value = info.value_or_null();
  return value == nullptr ? 0 : value->next_writable_address;
}

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_BDR_VOLUME_HPP
