#include "rurifs/udf/tree_build_pipeline.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/directory_tree_builder.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/image/image_builder.hpp"

namespace rurifs {
namespace {

using image::ImageBuilder;

constexpr std::uint32_t kEnoughTransferBlocks = 128;
constexpr std::uint32_t kTooFewTransferBlocks = 4;

void corrupt_tag_checksum(std::vector<std::byte>& bytes, std::uint32_t lba) {
  // Tag Checksum はタグの 4 バイト目にある。
  const std::size_t offset = (static_cast<std::size_t>(lba) * image::kLogicalBlockSize) + 4;
  bytes[offset] = bytes[offset] ^ std::byte{0xFF};
}

ImageOpticalDevice::Config transfer_limited(std::uint32_t max_transfer_blocks) {
  ImageOpticalDevice::Config config;
  config.max_transfer_blocks = max_transfer_blocks;
  return config;
}

struct Harness {
  explicit Harness(std::vector<std::byte> bytes,
                   std::uint32_t max_transfer_blocks = kEnoughTransferBlocks)
      : total_blocks(bytes.size() / image::kLogicalBlockSize),
        device(std::move(bytes), transfer_limited(max_transfer_blocks)),
        lock(device, statistics, logger),
        media{.type = MediaType::kBdRe,
              .status = DiscStatus::kFinalized,
              .total_blocks = total_blocks,
              .sequential_without_pow = false},
        range(media) {}

  [[nodiscard]] std::optional<VolumeLayout> probe() {
    ParseFailureLog failures(16);
    VolumeProbe probe(lock, logger);
    Result<VolumeLayout> layout = probe.probe(media, range, 1, failures);
    VolumeLayout* probed = layout.value_or_null();
    if (probed == nullptr) {
      return std::nullopt;
    }
    return std::move(*probed);
  }

  [[nodiscard]] Result<void> accept() {
    ParseFailureLog failures(16);
    VolumeProbe probe(lock, logger);
    const Result<VolumeLayout> layout = probe.probe(media, range, 1, failures);
    const VolumeLayout* probed = layout.value_or_null();
    EXPECT_NE(probed, nullptr);
    if (probed == nullptr) {
      return *layout.error_if_failed();
    }
    TreeStartAcceptance acceptance(lock, range, statistics, logger, media, config);
    return acceptance.accept(*probed);
  }

  std::uint64_t total_blocks;
  Statistics statistics;
  Logger logger;
  ImageOpticalDevice device;
  DeviceIoLock lock;
  MediaInfo media;
  RecordedRangeMap range;
  TreeBuildConfig config;
};

// TU-61-01
TEST(TreeStartAcceptanceTest, AcceptsAVolumeWhoseTreeStartIsReadable) {
  Harness harness(ImageBuilder{}.build());

  const Result<void> accepted = harness.accept();

  EXPECT_EQ(accepted.error_if_failed(), nullptr);
}

// TU-61-02
TEST(TreeStartAcceptanceTest, RejectsAVolumeWhoseMetadataPartitionCannotBeResolved) {
  std::vector<std::byte> bytes = ImageBuilder{}.build();
  corrupt_tag_checksum(bytes, image::kMetadataFileIcbLba);
  corrupt_tag_checksum(bytes, image::kMetadataMirrorFileIcbLba);
  Harness harness(std::move(bytes));

  const Result<void> accepted = harness.accept();

  const Error* error = accepted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagChecksum);
}

// TU-61-03
TEST(TreeStartAcceptanceTest, RejectsAVolumeWithoutAFileSet) {
  Harness harness(ImageBuilder{}.without_file_set().build());

  const Result<void> accepted = harness.accept();

  EXPECT_NE(accepted.error_if_failed(), nullptr);
}

// TU-61-04
TEST(TreeStartAcceptanceTest, RejectsAVolumeWhoseRootEntryIsCorrupt) {
  std::vector<std::byte> bytes = ImageBuilder{}.build();
  corrupt_tag_checksum(bytes, image::kRootIcbLba);
  Harness harness(std::move(bytes));

  const Result<void> accepted = harness.accept();

  const Error* error = accepted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagChecksum);
}

// TU-61-05
TEST(TreeStartAcceptanceTest, AcceptsAnUnsupportedFormatWithoutReading) {
  Harness harness(ImageBuilder{}.with_partition_map(image::PartitionMapKind::kPhysical).build());
  ParseFailureLog failures(16);
  VolumeProbe probe(harness.lock, harness.logger);
  const Result<VolumeLayout> layout = probe.probe(harness.media, harness.range, 1, failures);
  ASSERT_NE(layout.value_or_null(), nullptr);
  const std::uint64_t before = harness.statistics.snapshot().commands_issued;
  TreeStartAcceptance acceptance(harness.lock, harness.range, harness.statistics, harness.logger,
                                 harness.media, harness.config);

  const Result<void> accepted = acceptance.accept(*layout.value_or_null());

  EXPECT_EQ(accepted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, before);
}

// TU-61-06
TEST(TreeStartAcceptanceTest, AcceptsAVolumeWhenTheDriveCannotTransferAnEccBlock) {
  Harness harness(ImageBuilder{}.build(), kTooFewTransferBlocks);

  const Result<void> accepted = harness.accept();

  EXPECT_EQ(accepted.error_if_failed(), nullptr);
}

// TU-64-01
TEST(TreeBuildPipelineTest, WiresABuilderThatBuildsTheTree) {
  Harness harness(ImageBuilder{}.build());
  const std::optional<VolumeLayout> layout = harness.probe();
  ASSERT_TRUE(layout.has_value());
  PartitionMapper partitions(layout->partitions);
  ParseFailureLog failures(16);
  TreeBuildPipeline pipeline(harness.lock, harness.range, harness.statistics, harness.logger,
                             harness.config);

  const TreeBuildWiring wiring = pipeline.wire(partitions, failures);

  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
  ASSERT_NE(wired, nullptr);
  const Result<MetadataTree> built = wired->get().build(*layout, failures);
  EXPECT_NE(built.value_or_null(), nullptr);
}

// TU-36-90
TEST(DirectoryTreeBuilderTest, ReadsTheFreeSpaceAfterBuildingTheTree) {
  Harness harness(ImageBuilder{}.with_partition_access_type(4).with_space_bitmaps().build());
  const std::optional<VolumeLayout> layout = harness.probe();
  ASSERT_TRUE(layout.has_value());
  PartitionMapper partitions(layout->partitions);
  ParseFailureLog failures(16);
  TreeBuildPipeline pipeline(harness.lock, harness.range, harness.statistics, harness.logger,
                             harness.config);
  const TreeBuildWiring wiring = pipeline.wire(partitions, failures);
  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
  ASSERT_NE(wired, nullptr);
  const Result<MetadataTree> built = wired->get().build(*layout, failures);
  ASSERT_NE(built.value_or_null(), nullptr);

  const std::optional<FreeSpace> space = wired->get().read_free_space(failures);

  EXPECT_TRUE(space.has_value());
  EXPECT_EQ(failures.total(), 0U);
}

// TU-64-02
TEST(TreeBuildPipelineTest, ReportsTheTransferUnitStageWhenTheDriveCannotTransferAnEccBlock) {
  Harness harness(ImageBuilder{}.build(), kTooFewTransferBlocks);
  const std::optional<VolumeLayout> layout = harness.probe();
  ASSERT_TRUE(layout.has_value());
  PartitionMapper partitions(layout->partitions);
  ParseFailureLog failures(16);
  TreeBuildPipeline pipeline(harness.lock, harness.range, harness.statistics, harness.logger,
                             harness.config);

  const TreeBuildWiring wiring = pipeline.wire(partitions, failures);

  const TreeBuildFailure* failure = std::get_if<TreeBuildFailure>(&wiring);
  ASSERT_NE(failure, nullptr);
  EXPECT_EQ(failure->stage, TreeBuildStage::kTransferUnit);
  EXPECT_EQ(failure->error.code, ErrorCode::kUnsupportedDevice);
}

// TU-64-03
TEST(TreeBuildPipelineTest, ReportsTheMetadataPartitionStageWhenItCannotBeResolved) {
  std::vector<std::byte> bytes = ImageBuilder{}.build();
  corrupt_tag_checksum(bytes, image::kMetadataFileIcbLba);
  corrupt_tag_checksum(bytes, image::kMetadataMirrorFileIcbLba);
  Harness harness(std::move(bytes));
  const std::optional<VolumeLayout> layout = harness.probe();
  ASSERT_TRUE(layout.has_value());
  PartitionMapper partitions(layout->partitions);
  ParseFailureLog failures(16);
  TreeBuildPipeline pipeline(harness.lock, harness.range, harness.statistics, harness.logger,
                             harness.config);

  const TreeBuildWiring wiring = pipeline.wire(partitions, failures);

  const TreeBuildFailure* failure = std::get_if<TreeBuildFailure>(&wiring);
  ASSERT_NE(failure, nullptr);
  EXPECT_EQ(failure->stage, TreeBuildStage::kMetadataPartition);
  EXPECT_EQ(failure->error.code, ErrorCode::kBadTagChecksum);
}

// TU-64-04
TEST(TreeBuildPipelineTest, WiresAgainWhenWireIsCalledTwice) {
  Harness harness(ImageBuilder{}.build());
  const std::optional<VolumeLayout> layout = harness.probe();
  ASSERT_TRUE(layout.has_value());
  PartitionMapper partitions(layout->partitions);
  ParseFailureLog failures(16);
  TreeBuildPipeline pipeline(harness.lock, harness.range, harness.statistics, harness.logger,
                             harness.config);
  const std::uint64_t before_first = harness.lock.wait_statistics().acquisitions;
  const TreeBuildWiring first = pipeline.wire(partitions, failures);
  ASSERT_NE(std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&first), nullptr);
  const std::uint64_t first_acquisitions =
      harness.lock.wait_statistics().acquisitions - before_first;

  const std::uint64_t before_second = harness.lock.wait_statistics().acquisitions;
  const TreeBuildWiring second = pipeline.wire(partitions, failures);

  EXPECT_EQ(harness.lock.wait_statistics().acquisitions - before_second, first_acquisitions);
  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&second);
  ASSERT_NE(wired, nullptr);
  const Result<MetadataTree> built = wired->get().build(*layout, failures);
  EXPECT_NE(built.value_or_null(), nullptr);
}

}  // namespace
}  // namespace rurifs
