#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_BDR_FLUSH_HARNESS_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_BDR_FLUSH_HARNESS_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/block/block_cache.hpp"
#include "rurifs/block/read_order.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/track_space.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/flush_harness.hpp"

// ファイルを 1 つ持つ仮想 BD-R の上に、書き出しまでの部品を組み立てる支援コード。
// BD-R の書き出しと、書き出しを使うハンドラのテストが使う。

namespace rurifs::fixture {

inline constexpr std::uint64_t kBdrFileUniqueId = 201;

// ルートに空のファイル "file" を作った仮想 BD-R を、読み直して返す。
inline std::optional<Mounted> mounted_with_file(BdrVolume& volume) {
  {
    Recording recording(volume);
    if (!recording.committer.has_value()) {
      return std::nullopt;
    }
    const Result<std::vector<LogicalBlockAddress>> created = recording.commit(
        creating_in(metadata_block(kBdrRootBlock), {}, "file", kBdrFileUniqueId, false));
    if (created.error_if_failed() != nullptr) {
      return std::nullopt;
    }
  }
  return volume.mount();
}

inline std::optional<TrackSpace> load_tracks(BdrVolume& volume, const Mounted& mounted) {
  DeviceSession session = volume.lock().begin_session("track-space");
  Result<TrackSpace> tracks = TrackSpace::load(session, mounted.metadata_last);
  TrackSpace* loaded = tracks.value_or_null();
  if (loaded == nullptr) {
    return std::nullopt;
  }
  return std::move(*loaded);
}

struct BdrHarness {
  // 準備に失敗したら null を返す。
  [[nodiscard]] static std::unique_ptr<BdrHarness> make(
      BdrVolume& target, Flusher::Config config = Flusher::Config{}) {
    std::optional<Mounted> mounted = mounted_with_file(target);
    if (!mounted.has_value()) {
      return nullptr;
    }
    const DirEntry* file = child_of(*mounted->tree.root(), "file");
    std::optional<TrackSpace> tracks = load_tracks(target, *mounted);
    if (file == nullptr || !tracks.has_value()) {
      return nullptr;
    }
    const Ino ino = file->ino;
    return std::make_unique<BdrHarness>(target, std::move(*mounted), std::move(*tracks), ino,
                                        config);
  }

  BdrHarness(BdrVolume& target, Mounted mounted, TrackSpace tracks, Ino ino, Flusher::Config config)
      : volume(target),
        file_ino(ino),
        partition_start(mounted.layout.partitions.front().starting_location),
        source(std::make_shared<const MetadataTree>(std::move(mounted.tree))),
        committer(*write_once_targets_of(mounted.layout, 0), std::move(mounted.free_space),
                  std::move(tracks), target.logger(), DataWriteMode::kVerified, 0),
        writer(source, committer, target.lock(), kBdrFileUniqueId + 1),
        reader(statistics, target.logger(), RetryingBlockReader::Config{}, no_sleep),
        cache(target.lock(), reader, statistics,
              BlockCache::Config{.limit_bytes = std::size_t{32} * 1024 * 1024,
                                 .medium_blocks = kDiscBlocks,
                                 .before_device_read = &BlockCache::no_barrier}),
        mapper(mounted.layout.partitions),
        space(dirty, source, committer, config.max_extents, config.packs_tails),
        fs(source, cache, order, mapper, dirty, AttrPolicy{}, 0, config.max_extents),
        flusher(fs, dirty, source, cache, order, target.lock(), writer, committer, space,
                statistics, target.logger(), config) {
    fs.set_space(&space);
  }

  [[nodiscard]] bool wrote(std::uint64_t offset, const std::vector<std::byte>& data) {
    const Result<FileSystem::WriteOutcome> written = fs.write_file(file_ino, offset, data);
    return written.value_or_null() != nullptr;
  }

  [[nodiscard]] std::vector<std::byte> read(std::uint64_t offset, std::size_t length) {
    std::vector<std::byte> out(length);
    const Result<std::size_t> read = fs.read_file(file_ino, offset, out);
    const std::size_t* filled = read.value_or_null();
    out.resize(filled == nullptr ? 0 : *filled);
    return out;
  }

  [[nodiscard]] const std::vector<FileExtent>* extents() const {
    return std::get_if<std::vector<FileExtent>>(&source.acquire().node(file_ino)->content());
  }

  BdrVolume& volume;
  Ino file_ino;
  Lba partition_start;
  SnapshotSource source;
  MetadataCommitter committer;
  TreeWriter writer;
  Statistics statistics;
  RetryingBlockReader reader;
  BlockCache cache;
  ReadOrder order;
  PartitionMapper mapper;
  DirtyLayer dirty;
  SpaceAccount space;
  FileSystem fs;
  Flusher flusher;
};

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_BDR_FLUSH_HARNESS_HPP
