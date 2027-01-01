#ifndef RURIFS_FS_FILE_SYSTEM_HPP
#define RURIFS_FS_FILE_SYSTEM_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/block/block_cache.hpp"
#include "rurifs/block/read_order.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/attr_policy.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/read_ahead.hpp"
#include "rurifs/fs/space_account.hpp"
#include "rurifs/udf/partition_mapper.hpp"

namespace rurifs {

struct DirSpan {
  std::span<const DirEntry> entries;
  std::uint64_t first_cookie = 0;
};

struct FsStat {
  std::uint32_t block_size = kLogicalBlockSize;
  std::uint64_t total_blocks = 0;
  std::uint64_t free_blocks = 0;
  std::uint64_t total_files = 0;
  std::uint64_t free_files = 0;
  std::uint32_t name_max = 255;
};

class FileSystem {
 public:
  enum class SeekTarget : std::uint8_t { kData, kHole };

  // 書き込み 1 回の結果
  struct WriteOutcome {
    std::size_t written = 0;
    DirtyLayer::WriteEffect effect;
  };

  FileSystem(const SnapshotSource& tree, BlockCache& cache, ReadOrder& order,
             PartitionMapper& mapper, DirtyLayer& dirty, AttrPolicy policy,
             std::uint64_t drive_free_blocks, std::uint32_t max_extents) noexcept;

  FileSystem(const FileSystem&) = delete;
  FileSystem& operator=(const FileSystem&) = delete;

  [[nodiscard]] Snapshot acquire_snapshot() const;

  [[nodiscard]] ReadOrder::Turn begin_read();

  [[nodiscard]] Result<std::size_t> read_file(Ino ino, std::uint64_t offset,
                                              std::span<std::byte> out);

  [[nodiscard]] Result<std::size_t> read_file(Ino ino, std::uint64_t offset,
                                              std::span<std::byte> out, ReadOrder::Turn& turn);

  void read_ahead(Ino ino, ReadAheadRange range, ReadOrder::Turn& turn);

  [[nodiscard]] Result<InodeAttr> lookup(const Snapshot& snap, Ino parent,
                                         std::string_view name) const;

  [[nodiscard]] Result<DirSpan> readdir(const Snapshot& snap, Ino ino, std::uint64_t cookie) const;

  [[nodiscard]] Result<InodeAttr> getattr(const Snapshot& snap, Ino ino) const;

  [[nodiscard]] Result<std::string_view> readlink(const Snapshot& snap, Ino ino) const;

  [[nodiscard]] FsStat statfs() const noexcept;

  void set_space(SpaceAccount* space) noexcept;

  [[nodiscard]] bool medium_changed() const noexcept;

  [[nodiscard]] Result<std::uint64_t> lseek(const Snapshot& snap, Ino ino, std::uint64_t offset,
                                            SeekTarget target) const;

  [[nodiscard]] Result<WriteOutcome> write_file(Ino ino, std::uint64_t offset,
                                                std::span<const std::byte> data);

 private:
  enum class SegmentSource : std::uint8_t { kEmbedded, kPhysical, kZeroFill, kDirty };

  struct Segment {
    std::uint64_t file_offset = 0;
    std::uint64_t length = 0;
    SegmentSource source = SegmentSource::kZeroFill;

    LogicalBlockAddress location;

    // Allocation Descriptor の長さは論理ブロックの倍数とは限らないため、区間が
    // ブロック境界から始まらないことがある。
    std::uint32_t block_offset = 0;

    std::span<const std::byte> bytes;
  };

  [[nodiscard]] Result<DirtyLayer::WriteEffect> put_data(Ino ino, std::uint64_t offset,
                                                         std::span<const std::byte> data);

  [[nodiscard]] InodeAttr apply_policy(const InodeAttr& attr) const noexcept;

  void apply_modified(Ino ino, InodeAttr& attr) const;

  [[nodiscard]] Result<std::vector<Segment>> split(const Node& node, std::uint64_t offset,
                                                   std::uint64_t size,
                                                   const DirtyLayer::View& view) const;

  [[nodiscard]] Result<bool> split_disk(const Node& node, std::uint64_t begin, std::uint64_t end,
                                        std::vector<Segment>& segments) const;

  [[nodiscard]] static Result<void> split_extents(std::span<const FileExtent> extents,
                                                  std::uint64_t begin, std::uint64_t end,
                                                  std::vector<Segment>& segments);

  [[nodiscard]] Result<Lba> resolve_lba(const Segment& segment, std::uint64_t advance) const;

  [[nodiscard]] Result<void> fill_segment(const Segment& segment, std::span<std::byte> target,
                                          std::size_t& filled, ReadOrder::Turn& turn);

  [[nodiscard]] Result<void> fill_physical(const Segment& segment, std::span<std::byte> target,
                                           std::size_t& filled, ReadOrder::Turn& turn);

  void prefetch_segment(const Segment& segment, ReadOrder::Turn& turn);

  const SnapshotSource& tree_;
  BlockCache& cache_;
  ReadOrder& order_;
  PartitionMapper& mapper_;
  AttrPolicy policy_;
  std::uint64_t drive_free_blocks_;
  std::uint32_t max_extents_;
  DirtyLayer& dirty_;
  SpaceAccount* space_ = nullptr;  // 使える空き。要求を受ける前に入れる
};

}  // namespace rurifs

#endif  // RURIFS_FS_FILE_SYSTEM_HPP
