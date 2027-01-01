#include "rurifs/udf/tree_build_pipeline.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <variant>

#include "rurifs/udf/format_support.hpp"

namespace rurifs {
namespace {

constexpr std::size_t kDiscardedFailureCapacity = 1;

static_assert(!std::is_copy_constructible_v<TreeBuildPipeline>,
              "TreeBuildPipeline はコピー構築できない");
static_assert(!std::is_move_constructible_v<TreeBuildPipeline>,
              "TreeBuildPipeline はムーブ構築できない");
static_assert(!std::is_copy_assignable_v<TreeBuildPipeline>,
              "TreeBuildPipeline はコピー代入できない");
static_assert(!std::is_move_assignable_v<TreeBuildPipeline>,
              "TreeBuildPipeline はムーブ代入できない");

}  // namespace

TreeBuildPipeline::TreeBuildPipeline(DeviceIoLock& lock, const RecordedRangeMap& range,
                                     Statistics& statistics, Logger& logger,
                                     const TreeBuildConfig& config) noexcept
    : lock_(lock), range_(range), statistics_(statistics), logger_(logger), config_(config) {}

TreeBuildWiring TreeBuildPipeline::wire(PartitionMapper& partitions, ParseFailureLog& failures) {
  builder_.reset();
  descriptors_.reset();
  prefetcher_.reset();
  reader_.reset();

  std::uint32_t transfer_blocks = 0;
  {
    DeviceSession probe_session = lock_.begin_session("transfer-unit");
    transfer_blocks = probe_session.max_transfer_blocks();
  }
  Result<TransferUnit> transfer = TransferUnit::create(config_.chunk, transfer_blocks);
  const TransferUnit* unit = transfer.value_or_null();
  if (unit == nullptr) {
    return TreeBuildFailure{.stage = TreeBuildStage::kTransferUnit,
                            .error = *transfer.error_if_failed()};
  }

  reader_.emplace(statistics_, logger_, RetryingBlockReader::Config{},
                  &RetryingBlockReader::sleep_for);
  prefetcher_.emplace(lock_, range_, *reader_, statistics_, config_.chunk, *unit);
  prefetcher_->set_cache_limit(config_.metadata_cache_bytes);
  descriptors_.emplace(*prefetcher_, partitions, logger_);
  const Result<void> resolved =
      partitions.resolve_metadata(*prefetcher_, *descriptors_, failures, logger_);
  const Error* unresolved = resolved.error_if_failed();
  if (unresolved != nullptr) {
    return TreeBuildFailure{.stage = TreeBuildStage::kMetadataPartition, .error = *unresolved};
  }

  builder_.emplace(*prefetcher_, partitions, *descriptors_, logger_);
  return std::ref(*builder_);
}

TreeStartAcceptance::TreeStartAcceptance(DeviceIoLock& lock, const RecordedRangeMap& range,
                                         Statistics& statistics, Logger& logger,
                                         const MediaInfo& media,
                                         const TreeBuildConfig& config) noexcept
    : lock_(lock),
      range_(range),
      statistics_(statistics),
      logger_(logger),
      media_(media),
      config_(config) {}

Result<void> TreeStartAcceptance::accept(const VolumeLayout& layout) {
  if (classify_format(layout, media_) != FormatSupport::kSupported) {
    return {};
  }

  PartitionMapper partitions(layout.partitions);
  ParseFailureLog discarded(kDiscardedFailureCapacity);
  TreeBuildPipeline pipeline(lock_, range_, statistics_, logger_, config_);
  const TreeBuildWiring wiring = pipeline.wire(partitions, discarded);
  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
  if (wired == nullptr) {
    const TreeBuildFailure* failure = std::get_if<TreeBuildFailure>(&wiring);
    if (failure->stage == TreeBuildStage::kTransferUnit) {
      return {};
    }
    return failure->error;
  }
  const Result<FileSetInfo> start = wired->get().read_tree_start(layout);
  const Error* unreadable = start.error_if_failed();
  if (unreadable != nullptr) {
    return *unreadable;
  }
  return {};
}

}  // namespace rurifs
