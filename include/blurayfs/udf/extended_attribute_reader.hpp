#ifndef BLURAYFS_UDF_EXTENDED_ATTRIBUTE_READER_HPP
#define BLURAYFS_UDF_EXTENDED_ATTRIBUTE_READER_HPP

#include <cstddef>
#include <span>
#include <string_view>

#include "blurayfs/block/metadata_prefetcher.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/udf/allocation_descriptor_reader.hpp"
#include "blurayfs/udf/partition_mapper.hpp"

namespace blurayfs {

class ExtendedAttributeReader {
 public:
  ExtendedAttributeReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                          AllocationDescriptorReader& reader, Logger& logger) noexcept;

  [[nodiscard]] ExtendedAttributeSpaces read_spaces(std::span<const std::byte> embedded,
                                                    const LogicalBlockAddress& ea_icb,
                                                    ParseFailureLog& failures,
                                                    std::string_view path);

 private:
  [[nodiscard]] std::vector<std::byte> read_icb_space(const LogicalBlockAddress& ea_icb,
                                                      std::size_t budget, ParseFailureLog& failures,
                                                      std::string_view path);

  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  AllocationDescriptorReader& reader_;
  Logger& logger_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_EXTENDED_ATTRIBUTE_READER_HPP
