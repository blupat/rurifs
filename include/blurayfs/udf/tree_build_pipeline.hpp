#ifndef BLURAYFS_UDF_TREE_BUILD_PIPELINE_HPP
#define BLURAYFS_UDF_TREE_BUILD_PIPELINE_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <variant>

#include "blurayfs/block/chunk.hpp"
#include "blurayfs/block/metadata_prefetcher.hpp"
#include "blurayfs/block/recorded_range_map.hpp"
#include "blurayfs/block/retrying_block_reader.hpp"
#include "blurayfs/common/error.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/media_info.hpp"
#include "blurayfs/udf/allocation_descriptor_reader.hpp"
#include "blurayfs/udf/directory_tree_builder.hpp"
#include "blurayfs/udf/partition_mapper.hpp"
#include "blurayfs/udf/volume_probe.hpp"

namespace blurayfs {

struct TreeBuildConfig {
  ChunkSize chunk = ChunkSize::from_bytes(std::size_t{1} * 1024 * 1024);
  RetryingBlockReader::Config retry;
  AllocationDescriptorReader::Limits limits;
  std::uint64_t metadata_cache_bytes = 0;
};

enum class TreeBuildStage : std::uint8_t { kTransferUnit, kMetadataPartition };

struct TreeBuildFailure {
  TreeBuildStage stage;
  Error error;
};

using TreeBuildWiring =
    std::variant<TreeBuildFailure, std::reference_wrapper<DirectoryTreeBuilder>>;

class TreeBuildPipeline {
 public:
  TreeBuildPipeline(DeviceIoLock& lock, const RecordedRangeMap& range, Statistics& statistics,
                    Logger& logger, const TreeBuildConfig& config) noexcept;

  TreeBuildPipeline(const TreeBuildPipeline&) = delete;
  TreeBuildPipeline(TreeBuildPipeline&&) = delete;
  TreeBuildPipeline& operator=(const TreeBuildPipeline&) = delete;
  TreeBuildPipeline& operator=(TreeBuildPipeline&&) = delete;
  ~TreeBuildPipeline() = default;

  [[nodiscard]] TreeBuildWiring wire(PartitionMapper& partitions, ParseFailureLog& failures);

 private:
  DeviceIoLock& lock_;
  const RecordedRangeMap& range_;
  Statistics& statistics_;
  Logger& logger_;
  const TreeBuildConfig& config_;
  std::optional<RetryingBlockReader> reader_;
  std::optional<MetadataPrefetcher> prefetcher_;
  std::optional<AllocationDescriptorReader> descriptors_;
  std::optional<DirectoryTreeBuilder> builder_;
};

class TreeStartAcceptance final : public VolumeAcceptance {
 public:
  TreeStartAcceptance(DeviceIoLock& lock, const RecordedRangeMap& range, Statistics& statistics,
                      Logger& logger, const MediaInfo& media,
                      const TreeBuildConfig& config) noexcept;

  [[nodiscard]] Result<void> accept(const VolumeLayout& layout) override;

 private:
  DeviceIoLock& lock_;
  const RecordedRangeMap& range_;
  Statistics& statistics_;
  Logger& logger_;
  const MediaInfo& media_;
  const TreeBuildConfig& config_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_TREE_BUILD_PIPELINE_HPP
