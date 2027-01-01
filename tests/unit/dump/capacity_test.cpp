#include "rurifs/dump/capacity.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/bdr_volume.hpp"

namespace rurifs {
namespace {

constexpr Lba kPartitionStart = 64;
constexpr std::uint64_t kPartitionBlocks = 320;
constexpr std::uint64_t kTotalBlocks = 1024;
constexpr std::uint64_t kEccBytes = std::uint64_t{kLogicalBlocksPerEccBlock} * kLogicalBlockSize;

TrackProfile make_track(Lba start, std::uint64_t size, Lba next_writable) {
  return TrackProfile{.session = 1,
                      .start = start,
                      .size = size,
                      .next_writable_address = next_writable,
                      .last_recorded_address = 0,
                      .next_writable_valid = true,
                      .last_recorded_valid = false,
                      .free_blocks = 0};
}

class TrackedRange {
 public:
  explicit TrackedRange(std::vector<TrackProfile> tracks)
      : device_(std::vector<std::byte>(kTotalBlocks * kLogicalBlockSize, std::byte{0}),
                make_config(std::move(tracks))),
        lock_(device_, statistics_, logger_),
        range_(MediaInfo{.type = MediaType::kBdR,
                         .status = DiscStatus::kIncomplete,
                         .total_blocks = kTotalBlocks,
                         .sequential_without_pow = true}) {
    DeviceSession session = lock_.begin_session("capacity");
    static_cast<void>(range_.refresh(session));
  }

  [[nodiscard]] static TrackedRange upto(Lba recorded_end) {
    return TrackedRange({make_track(0, kTotalBlocks, recorded_end)});
  }

  [[nodiscard]] const RecordedRangeMap& range() const noexcept { return range_; }

 private:
  static ImageOpticalDevice::Config make_config(std::vector<TrackProfile> tracks) {
    ImageOpticalDevice::Config config;
    config.media.tracks = std::move(tracks);
    return config;
  }

  ImageOpticalDevice device_;
  Statistics statistics_;
  Logger logger_;
  DeviceIoLock lock_;
  RecordedRangeMap range_;
};

PartitionEntry physical_partition() {
  return PartitionEntry{.reference_number = 0,
                        .kind = PartitionMapKind::kPhysical,
                        .starting_location = kPartitionStart,
                        .length_blocks = kPartitionBlocks,
                        .free_blocks = 0,
                        .metadata_payload = std::nullopt};
}

PartitionMapper make_mapper() { return PartitionMapper(std::vector{physical_partition()}); }

LogicalBlockAddress make_addr(std::uint32_t block, PartitionRef partition) {
  LogicalBlockAddress address;
  address.logical_block_number = block;
  address.partition_reference_number = partition;
  return address;
}

PartitionMapper make_mapper_with_icbs(const MetadataPartitionMapPayload& payload) {
  return PartitionMapper(
      std::vector{physical_partition(), PartitionEntry{.reference_number = 1,
                                                       .kind = PartitionMapKind::kMetadata,
                                                       .starting_location = 0,
                                                       .length_blocks = 0,
                                                       .free_blocks = 0,
                                                       .metadata_payload = payload}});
}

FileExtent extent_at(std::uint32_t block, std::uint64_t length,
                     ExtentKind kind = ExtentKind::kRecorded, PartitionRef partition = 0) {
  return FileExtent{
      .file_offset = 0, .length = length, .location = make_addr(block, partition), .kind = kind};
}

std::uint64_t blocks_bytes(std::uint64_t blocks) { return blocks * kLogicalBlockSize; }

std::shared_ptr<const Node> make_node(Ino ino, FileKind kind, std::vector<DirEntry> children,
                                      FileContent content) {
  InodeAttr attr;
  attr.ino = ino;
  attr.kind = kind;
  return std::make_shared<const Node>(attr, std::move(children), std::move(content), 0, false,
                                      nullptr);
}

class TreeFixture {
 public:
  TreeFixture() = default;

  void add_file(Ino ino, std::vector<FileExtent> extents, FileKind kind = FileKind::kRegular) {
    nodes_.emplace(ino, make_node(ino, kind, {}, std::move(extents)));
    entries_.push_back(DirEntry{.name = "f" + std::to_string(ino),
                                .ino = ino,
                                .kind = FileKind::kRegular,
                                .hidden = false,
                                .unique_id = 0});
  }

  void add_link(Ino ino) {
    entries_.push_back(DirEntry{.name = "link" + std::to_string(ino),
                                .ino = ino,
                                .kind = FileKind::kRegular,
                                .hidden = false,
                                .unique_id = 0});
  }

  [[nodiscard]] MetadataTree build() {
    nodes_.emplace(2, make_node(2, FileKind::kDirectory, entries_, EmbeddedData{}));
    std::shared_ptr<const Node> root = nodes_.at(2);
    return {nodes_, std::move(root)};
  }

 private:
  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes_;
  std::vector<DirEntry> entries_;
};

constexpr Lba kOneEccBlockEnd = kPartitionStart + kLogicalBlocksPerEccBlock;

// TU-94-01
TEST(ComputeCapacityTest, CountsNothingWhenTheRecordedEccBlockIsFullyReferenced) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, blocks_bytes(kLogicalBlocksPerEccBlock))});

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, 0U);
  EXPECT_EQ(stats.padding_bytes, 0U);
}

// TU-94-02
TEST(ComputeCapacityTest, CountsTheUnusedPartOfAnEccBlockAsPadding) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, blocks_bytes(10))});

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.padding_bytes, blocks_bytes(22));
  EXPECT_EQ(stats.unrecoverable_bytes, 0U);
}

// TU-94-03
TEST(ComputeCapacityTest, CountsAnUnreferencedRecordedEccBlockAsUnrecoverable) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, kEccBytes);
  EXPECT_EQ(stats.padding_bytes, 0U);
}

// TU-94-04
TEST(ComputeCapacityTest, IgnoresReferencedBlocksPastTheRecordedEnd) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(kLogicalBlocksPerEccBlock, blocks_bytes(40))});

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, kEccBytes);
  EXPECT_EQ(stats.padding_bytes, 0U);
}

// TU-94-05
TEST(ComputeCapacityTest, SumsTheBlocksOfFilesSharingAnEccBlock) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, blocks_bytes(10))});
  fixture.add_file(11, {extent_at(10, blocks_bytes(10))});

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.padding_bytes, blocks_bytes(12));
  EXPECT_EQ(stats.unrecoverable_bytes, 0U);
}

// TU-94-06
TEST(ComputeCapacityTest, CountsNoUnrecoverableBytesRightAfterTheLogicalFormat) {
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());

  const std::optional<fixture::Mounted> mounted = volume.mount();

  ASSERT_TRUE(mounted.has_value());
  EXPECT_EQ(mounted->capacity.unrecoverable_bytes, 0U);
}

// TU-94-07
TEST(ComputeCapacityTest, CountsFileEntryBlocksAsInUse) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  const MetadataPartitionMapPayload payload{.metadata_file_icb = make_addr(0, 0),
                                            .metadata_mirror_file_icb = make_addr(0, 0),
                                            .metadata_bitmap_file_icb = std::nullopt,
                                            .read_only_partition = std::nullopt};

  const CapacityStats stats =
      compute_capacity(fixture.build(), make_mapper_with_icbs(payload), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, 0U);
  EXPECT_EQ(stats.padding_bytes, blocks_bytes(31));
}

// TU-94-07
TEST(ComputeCapacityTest, CountsTheBitmapFileEntryBlockAsInUse) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  const MetadataPartitionMapPayload payload{.metadata_file_icb = make_addr(0, 0),
                                            .metadata_mirror_file_icb = make_addr(0, 0),
                                            .metadata_bitmap_file_icb = make_addr(1, 0),
                                            .read_only_partition = std::nullopt};

  const CapacityStats stats =
      compute_capacity(fixture.build(), make_mapper_with_icbs(payload), recorded.range());

  EXPECT_EQ(stats.padding_bytes, blocks_bytes(30));
}

// TU-94-08
TEST(ComputeCapacityTest, IgnoresRecordedBlocksOutsideThePartition) {
  TrackedRange recorded =
      TrackedRange::upto(kPartitionStart + (Lba{3} * kLogicalBlocksPerEccBlock));
  TreeFixture fixture;

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, 3 * kEccBytes);
  EXPECT_EQ(stats.padding_bytes, 0U);
}

// TU-94-09
TEST(ComputeCapacityTest, DoesNotCountHoleExtents) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, blocks_bytes(16), ExtentKind::kNotRecorded),
                        extent_at(16, blocks_bytes(16), ExtentKind::kNotAllocated)});

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, kEccBytes);
  EXPECT_EQ(stats.file_count, 0U);
  EXPECT_EQ(stats.extent_count, 0U);
}

// TU-94-10
TEST(ComputeCapacityTest, CountsExtentsPerFileOncePerInode) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, blocks_bytes(1))});
  fixture.add_file(11, {extent_at(1, blocks_bytes(1)), extent_at(3, blocks_bytes(1)),
                        extent_at(5, blocks_bytes(1))});
  fixture.add_file(12, {extent_at(7, blocks_bytes(1)), extent_at(9, blocks_bytes(1))});
  fixture.add_link(10);

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.file_count, 3U);
  EXPECT_EQ(stats.extent_count, 6U);
  EXPECT_EQ(stats.max_extents, 3U);
}

// TU-94-11
TEST(ComputeCapacityTest, ReportsZeroFilesForATreeWithoutRegularFiles) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.file_count, 0U);
  EXPECT_EQ(stats.extent_count, 0U);
  EXPECT_EQ(stats.max_extents, 0U);
}

// TU-94-12
TEST(ComputeCapacityTest, RoundsAnExtentLengthUpToWholeBlocks) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, 100)});

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.padding_bytes, blocks_bytes(31));
}

// TU-94-13
TEST(ComputeCapacityTest, DoesNotCountAnExtentThatCannotBeMapped) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, blocks_bytes(32), ExtentKind::kRecorded, 9)});

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, kEccBytes);
}

// TU-94-14
TEST(ComputeCapacityTest, CountsOverlappingExtentsOnce) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, blocks_bytes(20))});
  fixture.add_file(11, {extent_at(10, blocks_bytes(20))});

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.padding_bytes, blocks_bytes(2));
}

// TU-94-15
TEST(ComputeCapacityTest, SkipsTheUnrecordedGapBetweenTracks) {
  TrackedRange recorded({make_track(0, 128, 96), make_track(128, 896, 192)});
  TreeFixture fixture;

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, 3 * kEccBytes);
}

// TU-94-16
TEST(ComputeCapacityTest, DoesNotCountAFileEntryThatCannotBeMapped) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  const MetadataPartitionMapPayload payload{.metadata_file_icb = make_addr(0, 9),
                                            .metadata_mirror_file_icb = make_addr(0, 9),
                                            .metadata_bitmap_file_icb = std::nullopt,
                                            .read_only_partition = std::nullopt};

  const CapacityStats stats =
      compute_capacity(fixture.build(), make_mapper_with_icbs(payload), recorded.range());

  EXPECT_EQ(stats.unrecoverable_bytes, kEccBytes);
}

// TU-94-17
TEST(ComputeCapacityTest, CountsTheBlocksOfADirectoryButNotItsExtentsPerFile) {
  TrackedRange recorded = TrackedRange::upto(kOneEccBlockEnd);
  TreeFixture fixture;
  fixture.add_file(10, {extent_at(0, blocks_bytes(10))}, FileKind::kDirectory);

  const CapacityStats stats = compute_capacity(fixture.build(), make_mapper(), recorded.range());

  EXPECT_EQ(stats.padding_bytes, blocks_bytes(22));
  EXPECT_EQ(stats.file_count, 0U);
  EXPECT_EQ(stats.extent_count, 0U);
}

}  // namespace
}  // namespace rurifs
