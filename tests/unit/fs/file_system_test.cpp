#include "blurayfs/fs/file_system.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/image_optical_device.hpp"

namespace blurayfs {
namespace {

constexpr std::uint64_t kTotalBlocks = 256;

constexpr std::uint64_t kFreeBlocks = 100;

void no_sleep(std::chrono::milliseconds /*duration*/) {}

std::byte pattern_at(std::uint64_t image_offset) {
  return static_cast<std::byte>(((image_offset * 31) + 7) & 0xFFU);
}

std::vector<std::byte> make_image(std::uint64_t blocks) {
  std::vector<std::byte> image(blocks * kLogicalBlockSize, std::byte{0});
  for (std::size_t index = 0; index < image.size(); ++index) {
    image[index] = pattern_at(index);
  }
  return image;
}

std::vector<std::byte> pattern_range(std::uint64_t image_offset, std::size_t length) {
  std::vector<std::byte> expected(length);
  for (std::size_t index = 0; index < length; ++index) {
    expected[index] = pattern_at(image_offset + index);
  }
  return expected;
}

std::vector<std::byte> block_range(std::uint64_t lba, std::uint64_t in_block, std::size_t length) {
  return pattern_range((lba * kLogicalBlockSize) + in_block, length);
}

std::vector<PartitionEntry> default_partitions() {
  PartitionEntry entry;
  entry.reference_number = 0;
  entry.kind = PartitionMapKind::kPhysical;
  entry.starting_location = 0;
  entry.length_blocks = kTotalBlocks;
  entry.free_blocks = kFreeBlocks;
  return {entry};
}

struct FsSetup {
  std::uint64_t total_blocks = kTotalBlocks;

  std::optional<Lba> unrecorded_start;

  AttrPolicy policy;

  BlockCache::ReadBarrier barrier = &BlockCache::no_barrier;

  std::vector<PartitionEntry> partitions = default_partitions();

  std::uint64_t drive_free_blocks = 0;
};

struct Harness {
  explicit Harness(std::shared_ptr<const MetadataTree> tree, const FsSetup& setup = FsSetup{})
      : device(make_image(setup.total_blocks), device_config(setup)),
        lock(device, statistics, logger),
        reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep),
        cache(lock, reader, statistics,
              BlockCache::Config{.limit_bytes = std::size_t{256} * 1024 * 1024,
                                 .medium_blocks = setup.total_blocks,
                                 .before_device_read = setup.barrier}),
        mapper(setup.partitions),
        source(std::move(tree)),
        fs(source, cache, order, mapper, setup.policy, setup.drive_free_blocks) {}

  static ImageOpticalDevice::Config device_config(const FsSetup& setup) {
    ImageOpticalDevice::Config config;
    config.media.unrecorded_start = setup.unrecorded_start;
    return config;
  }

  [[nodiscard]] std::uint64_t commands() const { return statistics.snapshot().commands_issued; }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RetryingBlockReader reader;
  BlockCache cache;
  ReadOrder order;
  PartitionMapper mapper;
  SnapshotSource source;
  FileSystem fs;
};

std::shared_ptr<const Node> make_node(Ino ino, FileKind kind, std::uint64_t size,
                                      FileContent content, std::uint64_t covered,
                                      std::vector<DirEntry> children) {
  InodeAttr attr;
  attr.ino = ino;
  attr.kind = kind;
  attr.size = size;
  attr.mode = 0644;
  attr.uid = 1000;
  attr.gid = 1000;
  return std::make_shared<const Node>(attr, std::move(children), std::move(content), covered, false,
                                      nullptr);
}

std::shared_ptr<const Node> make_file(Ino ino, std::uint64_t size, FileContent content) {
  return make_node(ino, FileKind::kRegular, size, std::move(content), size, {});
}

std::shared_ptr<const Node> make_partial_file(Ino ino, std::uint64_t size, FileContent content,
                                              std::uint64_t covered) {
  return make_node(ino, FileKind::kRegular, size, std::move(content), covered, {});
}

std::shared_ptr<const Node> make_dir(Ino ino, std::vector<DirEntry> children) {
  return make_node(ino, FileKind::kDirectory, 0, EmbeddedData{}, 0, std::move(children));
}

std::shared_ptr<const Node> make_symlink(Ino ino, FileContent content) {
  return make_node(ino, FileKind::kSymlink, 10, std::move(content), 10, {});
}

FileExtent extent(std::uint64_t file_offset, std::uint64_t length, std::uint32_t lbn,
                  ExtentKind kind) {
  FileExtent value;
  value.file_offset = file_offset;
  value.length = length;
  value.location =
      LogicalBlockAddress{.logical_block_number = lbn, .partition_reference_number = 0};
  value.kind = kind;
  return value;
}

FileExtent recorded(std::uint64_t file_offset, std::uint64_t length, std::uint32_t lbn) {
  return extent(file_offset, length, lbn, ExtentKind::kRecorded);
}

DirEntry child(std::string name, Ino ino) {
  return DirEntry{.name = std::move(name), .ino = ino, .kind = FileKind::kRegular, .hidden = false};
}

std::shared_ptr<const MetadataTree> make_tree(std::vector<std::shared_ptr<const Node>> nodes) {
  std::unordered_map<Ino, std::shared_ptr<const Node>> map;
  for (const std::shared_ptr<const Node>& node : nodes) {
    map.emplace(node->attr().ino, node);
  }
  std::shared_ptr<const Node> root = nodes.front();
  return std::make_shared<const MetadataTree>(std::move(map), std::move(root));
}

std::shared_ptr<const MetadataTree> tree_with(const std::shared_ptr<const Node>& node) {
  return make_tree({make_dir(1, {child("entry", node->attr().ino)}), node});
}

FsSetup forced_uid_setup(std::uint32_t uid) {
  FsSetup setup;
  setup.policy.force_uid = uid;
  return setup;
}

EmbeddedData make_embedded(std::size_t length) {
  EmbeddedData data(length);
  for (std::size_t index = 0; index < length; ++index) {
    data[index] = static_cast<std::byte>((index * 3) + 1);
  }
  return data;
}

// TU-47-01
TEST(FileSystemTest, ReadsWholeEmbeddedFile) {
  const EmbeddedData embedded = make_embedded(100);
  Harness harness(tree_with(make_file(2, 100, embedded)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(100);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 100U);
  EXPECT_EQ(out, embedded);
}

// TU-47-02
TEST(FileSystemTest, ReadsPartOfEmbeddedFile) {
  const EmbeddedData embedded = make_embedded(100);
  Harness harness(tree_with(make_file(2, 100, embedded)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(20);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 30, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  const std::vector<std::byte> expected(embedded.begin() + 30, embedded.begin() + 50);
  EXPECT_EQ(out, expected);
}

// TU-47-03
TEST(FileSystemTest, ReadsWholeSingleExtentFile) {
  const std::vector<FileExtent> extents{recorded(0, 4096, 32)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(4096);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(out, block_range(32, 0, 4096));
}

// TU-47-04
TEST(FileSystemTest, ReadsAcrossTwoAdjacentExtents) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32), recorded(2048, 2048, 34)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(2048);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 1024, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  std::vector<std::byte> expected = block_range(32, 1024, 1024);
  const std::vector<std::byte> tail = block_range(34, 0, 1024);
  expected.insert(expected.end(), tail.begin(), tail.end());
  EXPECT_EQ(out, expected);
}

// TU-47-05
TEST(FileSystemTest, ReadsExtentSpanningTwoEccBlocks) {
  const std::vector<FileExtent> extents{recorded(0, 8192, 62)};
  Harness harness(tree_with(make_file(2, 8192, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(8192);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(out, block_range(62, 0, 8192));
}

// TU-47-06
TEST(FileSystemTest, ReadsNotRecordedExtentAsZero) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32),
                                        extent(2048, 2048, 34, ExtentKind::kNotRecorded)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(2048, std::byte{0xFF});
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 2048, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(out, std::vector<std::byte>(2048, std::byte{0}));
}

// TU-47-07
TEST(FileSystemTest, ReadsNotAllocatedExtentAsZero) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32),
                                        extent(2048, 2048, 34, ExtentKind::kNotAllocated)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(2048, std::byte{0xFF});
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 2048, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(out, std::vector<std::byte>(2048, std::byte{0}));
}

// TU-47-08
TEST(FileSystemTest, FailsWhenRecordedExtentIsUnrecordedOnMedium) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 96)};
  Harness harness(tree_with(make_file(2, 2048, extents)),
                  FsSetup{.total_blocks = kTotalBlocks, .unrecorded_start = 96, .policy = {}});
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(2048);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kCorruptExtentList);
}

// TU-47-09
TEST(FileSystemTest, ReturnsPartialLengthWhenSecondExtentFails) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32), recorded(2048, 2048, 96)};
  Harness harness(tree_with(make_file(2, 4096, extents)),
                  FsSetup{.total_blocks = kTotalBlocks, .unrecorded_start = 96, .policy = {}});
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(4096);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 2048U);
}

// TU-47-10
TEST(FileSystemTest, ClipsReadAtEndOfFile) {
  const std::vector<FileExtent> extents{recorded(0, 100, 32)};
  Harness harness(tree_with(make_file(2, 100, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(64);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 90, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 10U);
}

// TU-47-11
TEST(FileSystemTest, ReturnsZeroBytesAtEndOfFile) {
  const std::vector<FileExtent> extents{recorded(0, 100, 32)};
  Harness harness(tree_with(make_file(2, 100, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(64);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 100, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 0U);
}

// TU-47-12
TEST(FileSystemTest, ReturnsZeroBytesBeyondEndOfFile) {
  const std::vector<FileExtent> extents{recorded(0, 100, 32)};
  Harness harness(tree_with(make_file(2, 100, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(64);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 200, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 0U);
}

// TU-47-13
TEST(FileSystemTest, StopsAtCoveredLength) {
  const std::vector<FileExtent> extents{recorded(0, 4096, 32)};
  Harness harness(tree_with(make_partial_file(2, 8192, extents, 4096)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(200);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 4000, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 96U);
}

// TU-47-14
TEST(FileSystemTest, FailsWhenOffsetIsBeyondCoveredLength) {
  const std::vector<FileExtent> extents{recorded(0, 4096, 32)};
  Harness harness(tree_with(make_partial_file(2, 8192, extents, 4096)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(200);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 4096, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kCorruptExtentList);
}

// TU-47-15
TEST(FileSystemTest, FailsWhenExtentListHasAGap) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32), recorded(4096, 2048, 34)};
  Harness harness(tree_with(make_file(2, 6144, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(6144);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kCorruptExtentList);
}

// TU-47-16
TEST(FileSystemTest, RejectsReadOnDirectory) {
  Harness harness(make_tree({make_dir(1, {})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(16);
  const Result<std::size_t> result = harness.fs.read_file(snap, 1, 0, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kIsDirectory);
}

// TU-47-17
TEST(FileSystemTest, RejectsReadOnUnknownInode) {
  Harness harness(make_tree({make_dir(1, {})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(16);
  const Result<std::size_t> result = harness.fs.read_file(snap, 99, 0, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-47-18
TEST(FileSystemTest, ReadsNothingForZeroSizedRequest) {
  const std::vector<FileExtent> extents{recorded(0, 4096, 32)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  const std::uint64_t before = harness.commands();

  std::vector<std::byte> out;
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 0U);
  EXPECT_EQ(harness.commands(), before);
}

// TU-47-48
TEST(FileSystemTest, ReadsNothingFromSymbolicLink) {
  Harness harness(tree_with(make_symlink(2, SymlinkTarget{"/target"})));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(10);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 0U);
}

// TU-47-49
TEST(FileSystemTest, FailsWhenExtentPointsAtUnknownPartition) {
  const std::vector<FileExtent> extents{extent(0, 2048, 32, ExtentKind::kRecorded)};
  std::vector<FileExtent> broken = extents;
  broken[0].location.partition_reference_number = 7;
  Harness harness(tree_with(make_file(2, 2048, broken)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(2048);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kCorruptExtentList);
}

// TU-47-53
TEST(FileSystemTest, FailsWhenExtentStartsPastTheEndOfTheMedium) {
  // partition が申告する長さ (256 ブロック) の内側だが、媒体には 64 ブロックしかない位置。
  const std::vector<FileExtent> extents{recorded(0, 2048, 200)};
  Harness harness(tree_with(make_file(2, 2048, extents)),
                  FsSetup{.total_blocks = 64, .unrecorded_start = std::nullopt, .policy = {}});
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(2048);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-47-19
TEST(FileSystemTest, AppliesForcedUidOnGetattr) {
  Harness harness(tree_with(make_file(2, 0, EmbeddedData{})), forced_uid_setup(42));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> result = harness.fs.getattr(snap, 2);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->uid, 42U);
}

// TU-47-20
TEST(FileSystemTest, AppliesForcedUidOnLookup) {
  Harness harness(tree_with(make_file(2, 0, EmbeddedData{})), forced_uid_setup(42));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> result = harness.fs.lookup(snap, 1, "entry");

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->uid, 42U);
}

// TU-47-21
TEST(FileSystemTest, RejectsGetattrOnUnknownInode) {
  Harness harness(make_tree({make_dir(1, {})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> result = harness.fs.getattr(snap, 99);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-47-52
TEST(FileSystemTest, RejectsLookupOnUnknownInode) {
  Harness harness(make_tree({make_dir(1, {})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> result = harness.fs.lookup(snap, 99, "entry");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-47-22
TEST(FileSystemTest, LooksUpExistingChild) {
  const std::shared_ptr<const Node> dir =
      make_dir(1, {child("alpha", 2), child("beta", 3), child("gamma", 4)});
  Harness harness(make_tree({dir, make_file(2, 10, EmbeddedData{}),
                             make_file(3, 20, EmbeddedData{}), make_file(4, 30, EmbeddedData{})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> result = harness.fs.lookup(snap, 1, "beta");

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->ino, 3U);
}

// TU-47-23
TEST(FileSystemTest, RejectsLookupOfMissingNameBetweenChildren) {
  const std::shared_ptr<const Node> dir =
      make_dir(1, {child("alpha", 2), child("beta", 3), child("gamma", 4)});
  Harness harness(make_tree({dir, make_file(2, 10, EmbeddedData{}),
                             make_file(3, 20, EmbeddedData{}), make_file(4, 30, EmbeddedData{})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> result = harness.fs.lookup(snap, 1, "delta");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-47-50
TEST(FileSystemTest, RejectsLookupOfNameAfterLastChild) {
  const std::shared_ptr<const Node> dir =
      make_dir(1, {child("alpha", 2), child("beta", 3), child("gamma", 4)});
  Harness harness(make_tree({dir, make_file(2, 10, EmbeddedData{}),
                             make_file(3, 20, EmbeddedData{}), make_file(4, 30, EmbeddedData{})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> result = harness.fs.lookup(snap, 1, "zulu");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-47-24
TEST(FileSystemTest, RejectsLookupOnRegularFile) {
  Harness harness(tree_with(make_file(2, 10, EmbeddedData{})));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> result = harness.fs.lookup(snap, 2, "entry");

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotDirectory);
}

// TU-47-25
TEST(FileSystemTest, LooksUpFirstMiddleAndLastOfEightChildren) {
  std::vector<DirEntry> children;
  std::vector<std::shared_ptr<const Node>> nodes;
  for (std::uint64_t index = 0; index < 8; ++index) {
    const Ino ino = index + 2;
    children.push_back(child("f" + std::to_string(index), ino));
    nodes.push_back(make_file(ino, 10, EmbeddedData{}));
  }
  nodes.insert(nodes.begin(), make_dir(1, children));
  Harness harness(make_tree(nodes));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<InodeAttr> first = harness.fs.lookup(snap, 1, "f0");
  const Result<InodeAttr> middle = harness.fs.lookup(snap, 1, "f4");
  const Result<InodeAttr> last = harness.fs.lookup(snap, 1, "f7");

  ASSERT_NE(first.value_or_null(), nullptr);
  ASSERT_NE(middle.value_or_null(), nullptr);
  ASSERT_NE(last.value_or_null(), nullptr);
  EXPECT_EQ(first.value_or_null()->ino, 2U);
  EXPECT_EQ(middle.value_or_null()->ino, 6U);
  EXPECT_EQ(last.value_or_null()->ino, 9U);
}

// TU-47-26
TEST(FileSystemTest, ReadsAllChildrenFromTheFirstCookie) {
  Harness harness(make_tree({make_dir(1, {child("alpha", 2), child("beta", 3), child("gamma", 4)}),
                             make_file(2, 10, EmbeddedData{})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<DirSpan> result = harness.fs.readdir(snap, 1, 0);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_EQ(result.value_or_null()->entries.size(), 3U);
  EXPECT_EQ(result.value_or_null()->entries[0].name, "alpha");
  EXPECT_EQ(result.value_or_null()->first_cookie, 0U);
}

// TU-47-27
TEST(FileSystemTest, ReadsRemainingChildrenFromAMiddleCookie) {
  Harness harness(make_tree({make_dir(1, {child("alpha", 2), child("beta", 3), child("gamma", 4)}),
                             make_file(2, 10, EmbeddedData{})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<DirSpan> result = harness.fs.readdir(snap, 1, 2);

  ASSERT_NE(result.value_or_null(), nullptr);
  ASSERT_EQ(result.value_or_null()->entries.size(), 1U);
  EXPECT_EQ(result.value_or_null()->entries[0].name, "gamma");
}

// TU-47-28
TEST(FileSystemTest, ReturnsEmptySpanAtTheEndCookie) {
  Harness harness(make_tree({make_dir(1, {child("alpha", 2), child("beta", 3), child("gamma", 4)}),
                             make_file(2, 10, EmbeddedData{})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<DirSpan> result = harness.fs.readdir(snap, 1, 3);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_TRUE(result.value_or_null()->entries.empty());
}

// TU-47-29
TEST(FileSystemTest, ReturnsEmptySpanForAnOutOfRangeCookie) {
  Harness harness(make_tree({make_dir(1, {child("alpha", 2), child("beta", 3), child("gamma", 4)}),
                             make_file(2, 10, EmbeddedData{})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<DirSpan> result = harness.fs.readdir(snap, 1, 100);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_TRUE(result.value_or_null()->entries.empty());
}

// TU-47-30
TEST(FileSystemTest, RejectsReaddirOnRegularFile) {
  Harness harness(tree_with(make_file(2, 10, EmbeddedData{})));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<DirSpan> result = harness.fs.readdir(snap, 2, 0);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotDirectory);
}

// TU-47-31
TEST(FileSystemTest, RejectsReaddirOnUnknownInode) {
  Harness harness(make_tree({make_dir(1, {})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<DirSpan> result = harness.fs.readdir(snap, 99, 0);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-47-32
TEST(FileSystemTest, ReportsPartitionCapacityAndNodeCount) {
  Harness harness(make_tree({make_dir(1, {child("entry", 2)}), make_file(2, 10, EmbeddedData{})}));

  const FsStat result = harness.fs.statfs();

  EXPECT_EQ(result.block_size, kLogicalBlockSize);
  EXPECT_EQ(result.name_max, 255U);
  EXPECT_EQ(result.total_blocks, kTotalBlocks);
  EXPECT_EQ(result.free_blocks, kFreeBlocks);
  EXPECT_EQ(result.total_files, 2U);
  EXPECT_EQ(result.free_files, 0U);
}

// TU-47-69
TEST(FileSystemTest, LeavesTheMetadataPartitionOutOfTheCapacity) {
  // Given
  FsSetup setup;
  PartitionEntry metadata = setup.partitions.front();
  metadata.reference_number = 1;
  metadata.kind = PartitionMapKind::kMetadata;
  setup.partitions.push_back(metadata);
  Harness harness(make_tree({make_dir(1, {})}), setup);

  // When
  const FsStat result = harness.fs.statfs();

  // Then
  EXPECT_EQ(result.total_blocks, kTotalBlocks);
  EXPECT_EQ(result.free_blocks, kFreeBlocks);
}

// TU-47-70
TEST(FileSystemTest, ReportsTheDriveFreeBlocksForAPartitionWithUnknownFreeSpace) {
  // Given
  FsSetup setup;
  setup.partitions.front().free_blocks = kUnknownFreeSpace;
  setup.drive_free_blocks = 42;
  Harness harness(make_tree({make_dir(1, {})}), setup);

  // When
  const FsStat result = harness.fs.statfs();

  // Then
  EXPECT_EQ(result.free_blocks, 42U);
  EXPECT_EQ(harness.mapper.entries().front().free_blocks, kUnknownFreeSpace);
}

// TU-47-71
TEST(FileSystemTest, CapsTheFreeBlocksAtTheTotalBlocks) {
  // Given
  FsSetup setup;
  setup.partitions.front().free_blocks = kTotalBlocks + 1;
  Harness harness(make_tree({make_dir(1, {})}), setup);

  // When
  const FsStat result = harness.fs.statfs();

  // Then
  EXPECT_EQ(result.free_blocks, kTotalBlocks);
}

// TU-47-72
TEST(FileSystemTest, IgnoresTheDriveFreeBlocksWhenTheFreeSpaceIsKnown) {
  // Given
  FsSetup setup;
  setup.drive_free_blocks = 42;
  Harness harness(make_tree({make_dir(1, {})}), setup);

  // When
  const FsStat result = harness.fs.statfs();

  // Then
  EXPECT_EQ(result.free_blocks, kFreeBlocks);
}

// TU-47-51
TEST(FileSystemTest, ReportsZeroNodesWithoutAVersion) {
  Harness harness(nullptr);

  const FsStat result = harness.fs.statfs();

  EXPECT_EQ(result.total_files, 0U);
}

// TU-47-33
TEST(FileSystemTest, SeeksToTheStartOfTheFirstRecordedExtent) {
  const std::vector<FileExtent> extents{extent(0, 2048, 32, ExtentKind::kNotRecorded),
                                        recorded(2048, 2048, 34)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 2, 0, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 2048U);
}

// TU-47-34
TEST(FileSystemTest, SeeksToTheGivenOffsetInsideRecordedData) {
  const std::vector<FileExtent> extents{extent(0, 2048, 32, ExtentKind::kNotRecorded),
                                        recorded(2048, 2048, 34)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result =
      harness.fs.lseek(snap, 2, 3000, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 3000U);
}

// TU-47-35
TEST(FileSystemTest, SeeksToTheStartOfTheFirstHole) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32),
                                        extent(2048, 2048, 34, ExtentKind::kNotRecorded)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 2, 0, FileSystem::SeekTarget::kHole);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 2048U);
}

// TU-47-36
TEST(FileSystemTest, SeeksToTheGivenOffsetInsideAHole) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32),
                                        extent(2048, 2048, 34, ExtentKind::kNotRecorded)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result =
      harness.fs.lseek(snap, 2, 3000, FileSystem::SeekTarget::kHole);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 3000U);
}

// TU-47-37
TEST(FileSystemTest, ReportsEndOfFileAsAHole) {
  const std::vector<FileExtent> extents{recorded(0, 4096, 32)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 2, 0, FileSystem::SeekTarget::kHole);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 4096U);
}

// TU-47-38
TEST(FileSystemTest, RejectsDataSeekInAFullyUnrecordedFile) {
  const std::vector<FileExtent> extents{extent(0, 4096, 32, ExtentKind::kNotRecorded)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 2, 0, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoDataAtOffset);
}

// TU-47-39
TEST(FileSystemTest, RejectsSeekAtEndOfFile) {
  const std::vector<FileExtent> extents{recorded(0, 100, 32)};
  Harness harness(tree_with(make_file(2, 100, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result =
      harness.fs.lseek(snap, 2, 100, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoDataAtOffset);
}

// TU-47-40
TEST(FileSystemTest, TreatsEmbeddedDataAsFullyData) {
  Harness harness(tree_with(make_file(2, 100, make_embedded(100))));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 2, 10, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 10U);
}

// TU-47-66
TEST(FileSystemTest, ReportsEndOfEmbeddedDataAsAHole) {
  Harness harness(tree_with(make_file(2, 100, make_embedded(100))));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 2, 10, FileSystem::SeekTarget::kHole);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 100U);
}

// TU-47-41
TEST(FileSystemTest, ReportsUncoveredRangeAsData) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32)};
  Harness harness(tree_with(make_partial_file(2, 4096, extents, 2048)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result =
      harness.fs.lseek(snap, 2, 3000, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), 3000U);
}

// TU-47-67
TEST(FileSystemTest, RejectsHoleSeekInAnUncoveredRange) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32)};
  Harness harness(tree_with(make_partial_file(2, 4096, extents, 2048)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result =
      harness.fs.lseek(snap, 2, 3000, FileSystem::SeekTarget::kHole);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoDataAtOffset);
}

// TU-47-42
TEST(FileSystemTest, RejectsSeekOnSymbolicLink) {
  Harness harness(tree_with(make_symlink(2, SymlinkTarget{"/target"})));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 2, 0, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoDataAtOffset);
}

// TU-47-43
TEST(FileSystemTest, IssuesNoCommandForSeek) {
  const std::vector<FileExtent> extents{recorded(0, 4096, 32)};
  Harness harness(tree_with(make_file(2, 4096, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  const std::uint64_t before = harness.commands();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 2, 0, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(harness.commands(), before);
}

// TU-47-54
TEST(FileSystemTest, RejectsSeekOnUnknownInode) {
  Harness harness(make_tree({make_dir(1, {})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::uint64_t> result = harness.fs.lseek(snap, 99, 0, FileSystem::SeekTarget::kData);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-47-44
TEST(FileSystemTest, ReturnsResolvedSymlinkTarget) {
  Harness harness(tree_with(make_symlink(2, SymlinkTarget{"../target"})));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::string_view> result = harness.fs.readlink(snap, 2);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(*result.value_or_null(), "../target");
}

// TU-47-45
TEST(FileSystemTest, RejectsReadlinkOnRegularFile) {
  Harness harness(tree_with(make_file(2, 10, EmbeddedData{})));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::string_view> result = harness.fs.readlink(snap, 2);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kUnsupportedFileType);
}

// TU-47-46
TEST(FileSystemTest, RejectsReadlinkOnUnresolvedSymlink) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 32)};
  Harness harness(tree_with(make_symlink(2, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::string_view> result = harness.fs.readlink(snap, 2);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kBrokenSymlink);
}

// TU-47-47
TEST(FileSystemTest, RejectsReadlinkOnUnknownInode) {
  Harness harness(make_tree({make_dir(1, {})}));
  const Snapshot snap = harness.fs.acquire_snapshot();

  const Result<std::string_view> result = harness.fs.readlink(snap, 99);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNotFound);
}

// `before_device_read` は関数ポインタで状態を捕捉できないため、記録先を大域に置く。
std::mutex g_read_log_mutex;
std::vector<EccBlockNo> g_read_log;
EccBlockNo g_hold_block = 0;
std::atomic<bool> g_held{false};
std::atomic<bool> g_release_hold{false};

void record_device_read(EccBlockNo block_no) {
  {
    const std::lock_guard<std::mutex> guard(g_read_log_mutex);
    g_read_log.push_back(block_no);
  }
  if (block_no != g_hold_block) {
    return;
  }
  g_held.store(true);
  while (!g_release_hold.load()) {
    std::this_thread::yield();
  }
}

// TU-47-55
TEST(FileSystemTest, ReadsTheDeviceInTheOrderTheRequestsArrived) {
  constexpr std::uint64_t kHalf = std::uint64_t{2} * kEccBlockSize;
  constexpr std::uint32_t kFirstLbn = 64;
  const std::vector<FileExtent> extents{recorded(0, kHalf * 2, kFirstLbn)};
  FsSetup setup;
  setup.barrier = &record_device_read;
  g_read_log.clear();
  g_hold_block = kFirstLbn / kLogicalBlocksPerEccBlock;
  g_held.store(false);
  g_release_hold.store(false);
  Harness harness(tree_with(make_file(2, kHalf * 2, extents)), setup);
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> first_out(kHalf);
  std::thread first([&harness, &snap, &first_out] {
    const Result<std::size_t> read = harness.fs.read_file(snap, 2, 0, first_out);
    EXPECT_NE(read.value_or_null(), nullptr);
  });
  while (!g_held.load()) {
    std::this_thread::yield();
  }
  std::vector<std::byte> second_out(kHalf);
  std::thread second([&harness, &snap, &second_out] {
    const Result<std::size_t> read = harness.fs.read_file(snap, 2, kHalf, second_out);
    EXPECT_NE(read.value_or_null(), nullptr);
  });
  while (harness.order.active() < 2U) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds{20});
  g_release_hold.store(true);
  first.join();
  second.join();

  const EccBlockNo base = g_hold_block;
  EXPECT_EQ(g_read_log, (std::vector<EccBlockNo>{base, base + 1, base + 2, base + 3}));
}

// TU-47-56
TEST(FileSystemTest, FinishesTheTurnWhenTheReadFails) {
  const std::vector<FileExtent> extents{recorded(0, 2048, 200)};
  Harness harness(tree_with(make_file(2, 2048, extents)),
                  FsSetup{.total_blocks = 64, .unrecorded_start = std::nullopt, .policy = {}});
  const Snapshot snap = harness.fs.acquire_snapshot();

  std::vector<std::byte> out(2048);
  const Result<std::size_t> result = harness.fs.read_file(snap, 2, 0, out);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(harness.order.active(), 0U);
}

constexpr std::uint64_t kEcc = kEccBlockSize;

void read_twice_then_read_ahead(Harness& harness, const Snapshot& snap, ReadAhead& ahead) {
  std::vector<std::byte> out(kEcc);
  for (std::uint64_t offset = 0; offset < 2 * kEcc; offset += kEcc) {
    ReadOrder::Turn turn = harness.fs.begin_read();
    const Result<std::size_t> read = harness.fs.read_file(snap, 2, offset, out, turn);
    ASSERT_NE(read.value_or_null(), nullptr);
    harness.fs.read_ahead(snap, 2, ahead.on_read(offset, *read.value_or_null()), turn);
  }
}

// TU-47-57
TEST(FileSystemTest, ReadsAheadWithinTheExtentAfterSequentialReads) {
  const std::vector<FileExtent> extents{recorded(0, 6 * kEcc, 32)};
  Harness harness(tree_with(make_file(2, 6 * kEcc, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  ReadAhead ahead;

  read_twice_then_read_ahead(harness, snap, ahead);
  const std::uint64_t before = harness.commands();
  std::vector<std::byte> rest(4 * kEcc);
  const Result<std::size_t> read = harness.fs.read_file(snap, 2, 2 * kEcc, rest);

  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(*read.value_or_null(), 4 * kEcc);
  EXPECT_EQ(harness.commands(), before);
  EXPECT_EQ(harness.cache.statistics().prefetched, 4U);
  EXPECT_EQ(rest, block_range(32 + (2 * kLogicalBlocksPerEccBlock), 0, 4 * kEcc));
}

// TU-47-58
TEST(FileSystemTest, DoesNotReadAheadIntoTheNextExtent) {
  const std::vector<FileExtent> extents{recorded(0, 3 * kEcc, 32),
                                        recorded(3 * kEcc, 3 * kEcc, 160)};
  Harness harness(tree_with(make_file(2, 6 * kEcc, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  ReadAhead ahead;

  read_twice_then_read_ahead(harness, snap, ahead);

  EXPECT_EQ(harness.cache.statistics().prefetched, 1U);
}

// TU-47-59
TEST(FileSystemTest, DoesNotReadAheadIntoAZeroFilledRange) {
  const std::vector<FileExtent> extents{recorded(0, 2 * kEcc, 32),
                                        extent(2 * kEcc, 4 * kEcc, 0, ExtentKind::kNotAllocated)};
  Harness harness(tree_with(make_file(2, 6 * kEcc, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  ReadAhead ahead;
  const std::uint64_t before = harness.commands();

  read_twice_then_read_ahead(harness, snap, ahead);

  EXPECT_EQ(harness.cache.statistics().prefetched, 0U);
  EXPECT_EQ(harness.commands() - before, 2U);
}

// TU-47-60
TEST(FileSystemTest, StopsReadingAheadAtABlockThatCannotBeRead) {
  const std::vector<FileExtent> extents{recorded(0, 6 * kEcc, 32)};
  Harness harness(tree_with(make_file(2, 6 * kEcc, extents)));
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = Lba{32 + (3 * kLogicalBlocksPerEccBlock)},
                    .skip_count = 0,
                    .fire_count = 1,
                    .sense = SenseData{.sense_key = 0x03, .asc = 0x11, .ascq = 0x00}});
  const Snapshot snap = harness.fs.acquire_snapshot();
  ReadAhead ahead;

  read_twice_then_read_ahead(harness, snap, ahead);

  EXPECT_EQ(harness.cache.statistics().prefetched, 1U);
  EXPECT_EQ(harness.cache.statistics().entry_count, 3U);
}

ReadAheadRange range_at(std::uint64_t offset) {
  return ReadAheadRange{.offset = offset, .length = ReadAhead::kInitialWindow};
}

// TU-47-61
TEST(FileSystemTest, IgnoresReadAheadForAMissingInode) {
  Harness harness(tree_with(make_file(2, kEcc, std::vector<FileExtent>{recorded(0, kEcc, 32)})));
  const Snapshot snap = harness.fs.acquire_snapshot();
  ReadOrder::Turn turn = harness.fs.begin_read();
  const std::uint64_t before = harness.commands();

  harness.fs.read_ahead(snap, 99, range_at(0), turn);

  EXPECT_EQ(harness.commands(), before);
}

// TU-47-62
TEST(FileSystemTest, DoesNotReadAheadOutsideTheCoveredRangeOrPastTheEnd) {
  const std::vector<FileExtent> extents{recorded(0, kEcc, 32)};
  Harness harness(tree_with(make_partial_file(2, 4 * kEcc, extents, kEcc)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  ReadOrder::Turn turn = harness.fs.begin_read();
  const std::uint64_t before = harness.commands();

  harness.fs.read_ahead(snap, 2, range_at(2 * kEcc), turn);
  harness.fs.read_ahead(snap, 2, range_at(8 * kEcc), turn);

  EXPECT_EQ(harness.commands(), before);
}

// TU-47-63
TEST(FileSystemTest, DoesNotReadAheadAnExtentInAnUnknownPartition) {
  FileExtent foreign = recorded(kEcc, kEcc, 64);
  foreign.location.partition_reference_number = 7;
  const std::vector<FileExtent> extents{recorded(0, kEcc, 32), foreign};
  Harness harness(tree_with(make_file(2, 2 * kEcc, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  ReadOrder::Turn turn = harness.fs.begin_read();
  const std::uint64_t before = harness.commands();

  harness.fs.read_ahead(snap, 2, range_at(kEcc), turn);

  EXPECT_EQ(harness.commands(), before);
}

// TU-47-64
TEST(FileSystemTest, StopsReadingAheadAtACachedBlockAfterFetchingOne) {
  const std::vector<FileExtent> extents{recorded(0, 6 * kEcc, 32)};
  Harness harness(tree_with(make_file(2, 6 * kEcc, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  std::vector<std::byte> out(kEcc);
  const Result<std::size_t> warm = harness.fs.read_file(snap, 2, 2 * kEcc, out);
  ASSERT_NE(warm.value_or_null(), nullptr);
  ReadOrder::Turn turn = harness.fs.begin_read();

  harness.fs.read_ahead(snap, 2, range_at(kEcc), turn);

  EXPECT_EQ(harness.cache.statistics().prefetched, 1U);
  EXPECT_EQ(harness.cache.statistics().entry_count, 2U);
}

// TU-47-65
TEST(FileSystemTest, SkipsLeadingCachedBlocksWhenReadingAhead) {
  const std::vector<FileExtent> extents{recorded(0, 6 * kEcc, 32)};
  Harness harness(tree_with(make_file(2, 6 * kEcc, extents)));
  const Snapshot snap = harness.fs.acquire_snapshot();
  std::vector<std::byte> out(kEcc / 2);
  const Result<std::size_t> warm = harness.fs.read_file(snap, 2, 0, out);
  ASSERT_NE(warm.value_or_null(), nullptr);
  ReadOrder::Turn turn = harness.fs.begin_read();

  harness.fs.read_ahead(snap, 2, range_at(kEcc / 2), turn);

  EXPECT_EQ(harness.cache.statistics().prefetched, 4U);
}

// TU-47-68
TEST(FileSystemTest, ReportsWhetherTheMediumWasChanged) {
  Harness changed(tree_with(make_file(2, 100, EmbeddedData{})));
  Harness unchanged(tree_with(make_file(2, 100, EmbeddedData{})));

  changed.lock.medium().report_change();

  EXPECT_TRUE(changed.fs.medium_changed());
  EXPECT_FALSE(unchanged.fs.medium_changed());
}

}  // namespace
}  // namespace blurayfs
