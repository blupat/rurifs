#ifndef BLURAYFS_UDF_ALLOCATION_DESCRIPTOR_READER_HPP
#define BLURAYFS_UDF_ALLOCATION_DESCRIPTOR_READER_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_set>
#include <vector>

#include "blurayfs/block/metadata_prefetcher.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/udf/partition_mapper.hpp"

namespace blurayfs {

struct IcbEntry {
  PartitionRef partition_reference_number = 0;

  std::uint16_t icb_flags = 0;

  std::uint64_t information_length = 0;

  std::span<const std::byte> allocation_descriptors_or_embedded_data;
};

class AllocationDescriptorReader {
 public:
  struct Limits {
    std::uint32_t max_extents_per_file = 65536;

    std::uint32_t max_chain_length = 1024;
  };

  struct Resolved {
    std::vector<FileExtent> extents;
    bool truncated = false;

    std::uint64_t covered_length = 0;
  };

  AllocationDescriptorReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                             Logger& logger) noexcept;

  AllocationDescriptorReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                             Logger& logger, Limits limits) noexcept;

  [[nodiscard]] Resolved resolve(const IcbEntry& icb, ParseFailureLog& failures,
                                 std::string_view path);

 private:
  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  Logger& logger_;
  Limits limits_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_ALLOCATION_DESCRIPTOR_READER_HPP
