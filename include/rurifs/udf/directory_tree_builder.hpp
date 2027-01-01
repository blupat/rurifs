#ifndef RURIFS_UDF_DIRECTORY_TREE_BUILDER_HPP
#define RURIFS_UDF_DIRECTORY_TREE_BUILDER_HPP

#include <optional>
#include <span>
#include <vector>

#include "rurifs/block/metadata_prefetcher.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/extended_attribute.hpp"
#include "rurifs/udf/extended_attribute_reader.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/free_space_reader.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

class DirectoryTreeBuilder {
 public:
  DirectoryTreeBuilder(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                       AllocationDescriptorReader& reader, Logger& log) noexcept;

  [[nodiscard]] Result<MetadataTree> build(const VolumeLayout& layout, ParseFailureLog& failures);

  [[nodiscard]] std::span<const DirectoryName> second_names() const noexcept;

  [[nodiscard]] Result<FileSetInfo> read_file_set(const VolumeLayout& layout);

  [[nodiscard]] Result<FileSetInfo> read_tree_start(const VolumeLayout& layout);

  [[nodiscard]] std::optional<FreeSpace> read_free_space(ParseFailureLog& failures);

  [[nodiscard]] bool has_unique_id_mapping(const VolumeLayout& layout, ParseFailureLog& failures);

 private:
  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  AllocationDescriptorReader& reader_;
  Logger& logger_;

  ExtendedAttributeReader xattr_reader_;
  ExtendedAttributeParser xattr_parser_;
  FreeSpaceReader free_space_reader_;
  std::vector<DirectoryName> second_names_;  // 最後の build() で飛ばした、ディレクトリを指す名前
};

}  // namespace rurifs

#endif  // RURIFS_UDF_DIRECTORY_TREE_BUILDER_HPP
