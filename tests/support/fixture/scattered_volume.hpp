#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_SCATTERED_VOLUME_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_SCATTERED_VOLUME_HPP

// Metadata Partition の空きが離れた、仮想 BD-RE を作る支援コード。

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs::fixture {

// dir に`count`個のファイルを作る要求
inline CommitRequest creating_in_dir(std::uint32_t count) {
  CommitRequest request;
  std::vector<DirectoryRecord> entries;
  for (std::uint32_t index = 0; index < count; ++index) {
    const std::uint64_t id = kNextUniqueId + index;
    DirectoryRecord record = created_record("n" + std::to_string(id), id, false);
    record.created = index;
    entries.push_back(std::move(record));
    request.created.push_back(created_entry(id, false));
  }
  request.directories.push_back(
      directory_rewrite(metadata_block(kDirBlock), metadata_block(kRootBlock), std::move(entries)));
  request.next_unique_id = kNextUniqueId + count;
  return request;
}

// 全体が空いた ECC ブロックを、前から 1 つおきに`count`個と、その後ろに続く`tail`個だけにする
inline void leave_scattered(FreeSpaceMap& metadata, std::uint32_t count, std::uint32_t tail) {
  const std::vector<PartialEccBlock> blocks = metadata.ecc_blocks();
  std::uint32_t left = count;
  std::uint32_t tail_left = tail;
  bool is_after_free = true;
  for (const PartialEccBlock& block : blocks) {
    const bool is_whole = block.free_mask == 0xFFFFFFFF;
    if (is_whole && !is_after_free && left != 0) {
      --left;
      is_after_free = true;
      continue;
    }
    if (is_whole && !is_after_free && tail_left != 0) {
      --tail_left;
      continue;
    }
    metadata.mark_used(block.first_block, kLogicalBlocksPerEccBlock);
    is_after_free = false;
  }
}

// Metadata File を 8,000 個のファイルで伸ばし、それを消したボリュームを読み直して、空きを
// `leave_scattered()` のとおりにする
inline std::optional<MountedVolume> mount_scattered(WritableVolume& volume, std::uint32_t count,
                                                    std::uint32_t tail = 0) {
  constexpr std::uint32_t kGrowingFiles = 8000;
  if (!volume.format() || !volume.populate()) {
    return std::nullopt;
  }
  std::optional<MountedVolume> mounted = volume.mount();
  if (!mounted.has_value() || !mounted->free_space.has_value()) {
    return std::nullopt;
  }
  {
    MetadataCommitter committer(*commit_targets_of(mounted->layout, kDataStartBlock),
                                std::move(*mounted->free_space), volume.logger(),
                                DataWriteMode::kVerified, 0);
    DeviceSession session = volume.lock().begin_session("grow");
    const Result<std::vector<LogicalBlockAddress>> created =
        committer.commit(session, creating_in_dir(kGrowingFiles));
    const std::vector<LogicalBlockAddress>* icbs = created.value_or_null();
    if (icbs == nullptr) {
      return std::nullopt;
    }
    CommitRequest removing = creating_in_dir(0);
    for (const LogicalBlockAddress& icb : *icbs) {
      removing.removed.push_back(RemovedEntry{.icb = icb, .is_directory = false, .released = {}});
    }
    const Result<std::vector<LogicalBlockAddress>> removed = committer.commit(session, removing);
    if (removed.value_or_null() == nullptr) {
      return std::nullopt;
    }
  }
  mounted = volume.mount();
  if (mounted.has_value() && mounted->free_space.has_value()) {
    leave_scattered(mounted->free_space->metadata, count, tail);
  }
  return mounted;
}

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_SCATTERED_VOLUME_HPP
