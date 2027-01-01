#ifndef RURIFS_UDF_FREE_SPACE_READER_HPP
#define RURIFS_UDF_FREE_SPACE_READER_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "rurifs/block/metadata_prefetcher.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

class FreeSpaceReader {
 public:
  FreeSpaceReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                  AllocationDescriptorReader& reader) noexcept;

  [[nodiscard]] std::optional<FreeSpace> read(ParseFailureLog& failures);

 private:
  [[nodiscard]] std::optional<FreeSpace> read_write_once(const PartitionEntry& physical,
                                                         const MetadataPartitionMapPayload& payload,
                                                         ParseFailureLog& failures);
  [[nodiscard]] std::optional<FreeSpaceMap> read_physical(const PartitionEntry& entry,
                                                          ParseFailureLog& failures);
  struct MetadataSpace {
    FreeSpaceMap map;
    PhysicalExtent bitmap;
    MetadataEntry source = MetadataEntry::kMetadataFile;
    bool is_copy_stale = false;
  };

  [[nodiscard]] std::optional<MetadataSpace> read_metadata(
      const PartitionEntry& physical, const MetadataPartitionMapPayload& payload,
      const LogicalBlockAddress& bitmap_icb, ParseFailureLog& failures);
  [[nodiscard]] bool is_copy_stale(const LogicalBlockAddress& copy_icb,
                                   std::span<const MetadataPartition::PhysicalRun> source);
  [[nodiscard]] Result<std::vector<std::byte>> read_bitmap(std::span<const PhysicalExtent> extents,
                                                           std::uint32_t tag_location,
                                                           std::uint32_t block_count);

  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  AllocationDescriptorReader& reader_;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_FREE_SPACE_READER_HPP
