#ifndef BLURAYFS_UDF_PARTITION_MAPPER_HPP
#define BLURAYFS_UDF_PARTITION_MAPPER_HPP

#include <optional>
#include <span>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/udf/volume_probe.hpp"

namespace blurayfs {

// resolve_metadata() の引数としてのみ参照する。ヘッダの循環 include を避ける
// ため前方宣言にとどめ、完全な型は partition_mapper.cpp でのみ必要とする
// (`AllocationDescriptorReader` は `PartitionMapper&` を保持するため、
// allocation_descriptor_reader.hpp から partition_mapper.hpp を include
// している。逆方向を完全な include にすると循環する)。
class AllocationDescriptorReader;
class MetadataPrefetcher;
class ParseFailureLog;

class MetadataPartition {
 public:
  struct PhysicalRun {
    std::uint64_t file_offset = 0;
    std::uint64_t length = 0;
    Lba physical_start = 0;
    ExtentKind kind = ExtentKind::kNotAllocated;
  };

  explicit MetadataPartition(std::vector<PhysicalRun> runs) noexcept;

  [[nodiscard]] Result<Lba> to_physical(std::uint32_t logical_block_number) const;

  [[nodiscard]] std::vector<PhysicalExtent> recorded_extents() const;

 private:
  std::vector<PhysicalRun> runs_;
};

class PartitionMapper {
 public:
  explicit PartitionMapper(std::vector<PartitionEntry> partitions) noexcept;

  [[nodiscard]] Result<Lba> to_physical(const LogicalBlockAddress& addr) const;

  [[nodiscard]] Result<Lba> resolve_physical(const LogicalBlockAddress& addr) const;

  [[nodiscard]] std::span<const PartitionEntry> entries() const noexcept;

  [[nodiscard]] std::vector<PhysicalExtent> metadata_extents() const;

  [[nodiscard]] std::optional<PartitionRef> metadata_base_partition() const noexcept;

  [[nodiscard]] std::optional<PartitionRef> metadata_read_only_partition() const noexcept;

  Result<void> resolve_metadata(MetadataPrefetcher& prefetcher, AllocationDescriptorReader& reader,
                                ParseFailureLog& failures, Logger& logger);

 private:
  [[nodiscard]] const PartitionEntry* find(PartitionRef reference_number) const noexcept;

  [[nodiscard]] const MetadataPartitionMapPayload* metadata_payload() const noexcept;

  std::vector<PartitionEntry> partitions_;
  std::optional<MetadataPartition> metadata_partition_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_PARTITION_MAPPER_HPP
