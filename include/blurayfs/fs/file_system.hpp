#ifndef BLURAYFS_FS_FILE_SYSTEM_HPP
#define BLURAYFS_FS_FILE_SYSTEM_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "blurayfs/block/block_cache.hpp"
#include "blurayfs/block/read_order.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/fs/attr_policy.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/fs/read_ahead.hpp"
#include "blurayfs/udf/partition_mapper.hpp"

namespace blurayfs {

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

  FileSystem(const SnapshotSource& tree, BlockCache& cache, ReadOrder& order,
             PartitionMapper& mapper, AttrPolicy policy, std::uint64_t drive_free_blocks) noexcept;

  FileSystem(const FileSystem&) = delete;
  FileSystem& operator=(const FileSystem&) = delete;

  [[nodiscard]] Snapshot acquire_snapshot() const;

  [[nodiscard]] ReadOrder::Turn begin_read();

  [[nodiscard]] Result<std::size_t> read_file(const Snapshot& snap, Ino ino, std::uint64_t offset,
                                              std::span<std::byte> out);

  [[nodiscard]] Result<std::size_t> read_file(const Snapshot& snap, Ino ino, std::uint64_t offset,
                                              std::span<std::byte> out, ReadOrder::Turn& turn);

  void read_ahead(const Snapshot& snap, Ino ino, ReadAheadRange range, ReadOrder::Turn& turn);

  [[nodiscard]] Result<InodeAttr> lookup(const Snapshot& snap, Ino parent,
                                         std::string_view name) const;

  [[nodiscard]] Result<DirSpan> readdir(const Snapshot& snap, Ino ino, std::uint64_t cookie) const;

  [[nodiscard]] Result<InodeAttr> getattr(const Snapshot& snap, Ino ino) const;

  [[nodiscard]] Result<std::string_view> readlink(const Snapshot& snap, Ino ino) const;

  [[nodiscard]] FsStat statfs() const noexcept;

  [[nodiscard]] bool medium_changed() const noexcept;

  [[nodiscard]] Result<std::uint64_t> lseek(const Snapshot& snap, Ino ino, std::uint64_t offset,
                                            SeekTarget target) const;

 private:
  enum class SegmentSource : std::uint8_t { kEmbedded, kPhysical, kZeroFill };

  struct Segment {
    std::uint64_t file_offset = 0;
    std::uint64_t length = 0;
    SegmentSource source = SegmentSource::kZeroFill;

    LogicalBlockAddress location;

    // Allocation Descriptor の長さは論理ブロックの倍数とは限らないため、区間が
    // ブロック境界から始まらないことがある。
    std::uint32_t block_offset = 0;

    std::span<const std::byte> embedded;
  };

  [[nodiscard]] InodeAttr apply_policy(const InodeAttr& attr) const noexcept;

  [[nodiscard]] Result<std::vector<Segment>> split(const Node& node, std::uint64_t offset,
                                                   std::uint64_t size) const;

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
};

}  // namespace blurayfs

#endif  // BLURAYFS_FS_FILE_SYSTEM_HPP
