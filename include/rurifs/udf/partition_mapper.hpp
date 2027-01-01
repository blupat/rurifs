#ifndef RURIFS_UDF_PARTITION_MAPPER_HPP
#define RURIFS_UDF_PARTITION_MAPPER_HPP

#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

// メンバ関数の引数としてのみ参照する。ヘッダの循環 include を避ける
// ため前方宣言にとどめ、完全な型は partition_mapper.cpp でのみ必要とする
// (`AllocationDescriptorReader` は `PartitionMapper&` を保持するため、
// allocation_descriptor_reader.hpp から partition_mapper.hpp を include
// している。逆方向を完全な include にすると循環する)。
class AllocationDescriptorReader;
class MetadataPrefetcher;
class ParseFailureLog;
class ReferenceFilter;

class MetadataPartition {
 public:
  struct PhysicalRun {
    std::uint64_t file_offset = 0;
    std::uint64_t length = 0;
    Lba physical_start = 0;
    ExtentKind kind = ExtentKind::kNotAllocated;

    friend bool operator==(const PhysicalRun&, const PhysicalRun&) = default;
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

  [[nodiscard]] Result<std::vector<PhysicalExtent>> physical_extents(
      const LogicalBlockAddress& addr, std::uint64_t block_count) const;

  [[nodiscard]] Result<Lba> resolve_physical(const LogicalBlockAddress& addr) const;

  [[nodiscard]] std::span<const PartitionEntry> entries() const noexcept;

  [[nodiscard]] std::vector<PhysicalExtent> metadata_extents() const;

  [[nodiscard]] std::optional<PartitionRef> metadata_base_partition() const noexcept;

  [[nodiscard]] std::optional<PartitionRef> metadata_read_only_partition() const noexcept;

  [[nodiscard]] bool is_using_mirror() const noexcept;

  Result<void> resolve_metadata(MetadataPrefetcher& prefetcher, AllocationDescriptorReader& reader,
                                ParseFailureLog& failures, Logger& logger);

  [[nodiscard]] Result<std::vector<MetadataPartition::PhysicalRun>> resolve_file_runs(
      const LogicalBlockAddress& icb_addr, MetadataPrefetcher& prefetcher,
      AllocationDescriptorReader& reader, ParseFailureLog& failures, std::string_view path) const;

  void set_reference_filter(ReferenceFilter* filter) noexcept;
  void mark_referenced(const LogicalBlockAddress& first, std::uint32_t block_count) const;

 private:
  [[nodiscard]] const PartitionEntry* find(PartitionRef reference_number) const noexcept;

  [[nodiscard]] const MetadataPartitionMapPayload* metadata_payload() const noexcept;

  std::vector<PartitionEntry> partitions_;
  std::optional<MetadataPartition> metadata_partition_;
  bool is_using_mirror_ = false;
  ReferenceFilter* filter_ = nullptr;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_PARTITION_MAPPER_HPP
