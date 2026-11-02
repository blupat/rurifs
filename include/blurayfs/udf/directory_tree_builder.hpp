#ifndef BLURAYFS_UDF_DIRECTORY_TREE_BUILDER_HPP
#define BLURAYFS_UDF_DIRECTORY_TREE_BUILDER_HPP

#include "blurayfs/block/metadata_prefetcher.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/udf/allocation_descriptor_reader.hpp"
#include "blurayfs/udf/extended_attribute.hpp"
#include "blurayfs/udf/extended_attribute_reader.hpp"
#include "blurayfs/udf/partition_mapper.hpp"
#include "blurayfs/udf/volume_probe.hpp"

namespace blurayfs {

class DirectoryTreeBuilder {
 public:
  DirectoryTreeBuilder(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                       AllocationDescriptorReader& reader, Logger& log) noexcept;

  [[nodiscard]] Result<MetadataTree> build(const VolumeLayout& layout, ParseFailureLog& failures);

  [[nodiscard]] Result<FileSetInfo> read_file_set(const VolumeLayout& layout);

  [[nodiscard]] Result<FileSetInfo> read_tree_start(const VolumeLayout& layout);

 private:
  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  AllocationDescriptorReader& reader_;
  Logger& logger_;

  ExtendedAttributeReader xattr_reader_;
  ExtendedAttributeParser xattr_parser_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_DIRECTORY_TREE_BUILDER_HPP
