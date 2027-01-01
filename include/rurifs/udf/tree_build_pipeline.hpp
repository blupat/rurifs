#ifndef RURIFS_UDF_TREE_BUILD_PIPELINE_HPP
#define RURIFS_UDF_TREE_BUILD_PIPELINE_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <variant>

#include "rurifs/block/chunk.hpp"
#include "rurifs/block/metadata_prefetcher.hpp"
#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/directory_tree_builder.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

struct TreeBuildConfig {
  ChunkSize chunk = ChunkSize::from_bytes(std::size_t{1} * 1024 * 1024);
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

}  // namespace rurifs

#endif  // RURIFS_UDF_TREE_BUILD_PIPELINE_HPP
