#include "blurayfs/fs/unrecorded_check.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/udf/partition_mapper.hpp"
#include "support/fixture/recorded_range_fixture.hpp"

namespace blurayfs {
namespace {

constexpr Lba kPartitionStart = 100;
// 物理 LBA 110 以降は未記録。
constexpr Lba kRecordedEnd = 110;

PartitionMapper make_mapper() {
  return PartitionMapper(
      std::vector<PartitionEntry>{PartitionEntry{.reference_number = 0,
                                                 .kind = PartitionMapKind::kPhysical,
                                                 .starting_location = kPartitionStart,
                                                 .length_blocks = 500,
                                                 .free_blocks = 0,
                                                 .metadata_payload = std::nullopt}});
}

FileExtent make_extent(std::uint32_t block, ExtentKind kind, PartitionRef partition = 0) {
  LogicalBlockAddress address;
  address.logical_block_number = block;
  address.partition_reference_number = partition;
  return FileExtent{.file_offset = 0, .length = 2048, .location = address, .kind = kind};
}

// 範囲の中（partition 内ブロック 0 = 物理 100）と外（partition 内ブロック 20 = 物理 120）。
FileExtent inside() { return make_extent(0, ExtentKind::kRecorded); }
FileExtent outside() { return make_extent(20, ExtentKind::kRecorded); }

InodeAttr make_attr(Ino ino, FileKind kind) {
  InodeAttr attr;
  attr.ino = ino;
  attr.kind = kind;
  return attr;
}

class TreeFixture {
 public:
  void add_file(Ino ino, FileExtent extent) {
    nodes_.emplace(ino, std::make_shared<const Node>(
                            make_attr(ino, FileKind::kRegular), std::vector<DirEntry>{},
                            std::vector<FileExtent>{extent}, std::uint64_t{0}, false, nullptr));
  }

  void add_dir(Ino ino, std::vector<DirEntry> children) {
    nodes_.emplace(
        ino, std::make_shared<const Node>(make_attr(ino, FileKind::kDirectory), std::move(children),
                                          EmbeddedData{}, std::uint64_t{0}, false, nullptr));
  }

  [[nodiscard]] MetadataTree build(Ino root_ino) const {
    const auto found = nodes_.find(root_ino);
    std::shared_ptr<const Node> root =
        found == nodes_.end() ? nullptr : std::shared_ptr<const Node>(found->second);
    return {nodes_, std::move(root)};
  }

 private:
  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes_;
};

DirEntry entry(std::string name, Ino ino, FileKind kind = FileKind::kRegular) {
  return DirEntry{.name = std::move(name), .ino = ino, .kind = kind, .hidden = false};
}

bool refers(std::vector<FileExtent> extents) {
  const test::RecordedRangeFixture fixture(kRecordedEnd);
  return refers_to_unrecorded(extents, make_mapper(), fixture.range());
}

// TU-60-01
TEST(UnrecordedCheckTest, ExtentsInsideTheRecordedRangeAreNotUnrecorded) {
  EXPECT_FALSE(refers({inside(), inside()}));
}

// TU-60-02
TEST(UnrecordedCheckTest, OneExtentOutsideTheRecordedRangeIsUnrecorded) {
  EXPECT_TRUE(refers({inside(), outside()}));
}

// TU-60-03
TEST(UnrecordedCheckTest, HolesOutsideTheRecordedRangeAreNotUnrecorded) {
  EXPECT_FALSE(refers(
      {make_extent(20, ExtentKind::kNotRecorded), make_extent(20, ExtentKind::kNotAllocated)}));
}

// TU-60-04
TEST(UnrecordedCheckTest, ExtentsThatCannotBeMappedAreNotCounted) {
  EXPECT_FALSE(refers({make_extent(20, ExtentKind::kRecorded, 9)}));
}

// TU-60-05
TEST(UnrecordedCheckTest, WalksTheTreeInNameOrderAndKeepsTheFirstPaths) {
  TreeFixture fixture;
  for (Ino ino = 10; ino < 17; ++ino) {
    fixture.add_file(ino, outside());
  }
  fixture.add_file(20, inside());
  fixture.add_dir(3, {entry("a", 14), entry("b", 15), entry("z", 16)});
  fixture.add_dir(2, {entry("a", 10), entry("c", 12), entry("d", 11), entry("g", 13),
                      entry("ok", 20), entry("sub", 3, FileKind::kDirectory)});
  const MetadataTree tree = fixture.build(2);
  const test::RecordedRangeFixture range(kRecordedEnd);

  const UnrecordedFiles found =
      find_files_referencing_unrecorded(tree, make_mapper(), range.range(), 5);

  EXPECT_EQ(found.count, 7U);
  EXPECT_EQ(found.first_paths, (std::vector<std::string>{"/a", "/c", "/d", "/g", "/sub/a"}));
}

// TU-60-06
TEST(UnrecordedCheckTest, FindsNothingWhenEveryExtentIsRecorded) {
  TreeFixture fixture;
  fixture.add_file(10, inside());
  fixture.add_dir(2, {entry("a", 10)});
  const MetadataTree tree = fixture.build(2);
  const test::RecordedRangeFixture range(kRecordedEnd);

  const UnrecordedFiles found =
      find_files_referencing_unrecorded(tree, make_mapper(), range.range(), 5);

  EXPECT_EQ(found.count, 0U);
  EXPECT_TRUE(found.first_paths.empty());
}

// TU-60-07
TEST(UnrecordedCheckTest, DoesNotFollowACycleBackToAnAncestor) {
  TreeFixture fixture;
  fixture.add_file(10, outside());
  fixture.add_dir(3, {entry("up", 2, FileKind::kDirectory), entry("f", 10)});
  fixture.add_dir(2, {entry("dir", 3, FileKind::kDirectory), entry("missing", 99)});
  const MetadataTree tree = fixture.build(2);
  const test::RecordedRangeFixture range(kRecordedEnd);

  const UnrecordedFiles found =
      find_files_referencing_unrecorded(tree, make_mapper(), range.range(), 5);

  EXPECT_EQ(found.count, 1U);
  EXPECT_EQ(found.first_paths, (std::vector<std::string>{"/dir/f"}));
}

// TU-60-08
TEST(UnrecordedCheckTest, FindsNothingWithoutARoot) {
  const TreeFixture fixture;
  const MetadataTree tree = fixture.build(2);
  const test::RecordedRangeFixture range(kRecordedEnd);

  EXPECT_EQ(find_files_referencing_unrecorded(tree, make_mapper(), range.range(), 5).count, 0U);
}

std::vector<std::string> report(const UnrecordedFiles& found) {
  Logger logger;
  auto sink = std::make_unique<MemorySink>(16);
  MemorySink& records = *sink;
  logger.add_sink(std::move(sink));
  report_files_referencing_unrecorded(logger, found);
  return {records.records().begin(), records.records().end()};
}

UnrecordedFiles make_found(std::uint64_t count) {
  return UnrecordedFiles{.count = count, .first_paths = {"/a", "/b", "/c", "/d", "/e"}};
}

bool contains(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

// TU-60-09
TEST(UnrecordedCheckTest, ReportsTheCountTheFirstPathsAndTheTruncatedRest) {
  const std::vector<std::string> lines = report(make_found(7));

  ASSERT_EQ(lines.size(), 7U);
  EXPECT_TRUE(contains(lines[0], "7 files reference unrecorded areas"));
  EXPECT_TRUE(contains(lines[1], "  /a"));
  EXPECT_TRUE(contains(lines[5], "  /e"));
  EXPECT_TRUE(contains(lines[6], "... 2 more (truncated; see blurayfs-dump --section=tree)"));
}

// TU-60-10
TEST(UnrecordedCheckTest, ReportsNoTruncatedLineWhenEveryPathIsShown) {
  const std::vector<std::string> lines = report(make_found(5));

  ASSERT_EQ(lines.size(), 6U);
  EXPECT_TRUE(contains(lines[5], "  /e"));
}

// TU-60-11
TEST(UnrecordedCheckTest, ReportsNothingWhenNoFileIsUnrecorded) {
  EXPECT_TRUE(report(UnrecordedFiles{}).empty());
}

}  // namespace
}  // namespace blurayfs
