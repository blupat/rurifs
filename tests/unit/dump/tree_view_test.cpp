#include "blurayfs/dump/tree_view.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/udf/extended_attribute.hpp"
#include "blurayfs/udf/partition_mapper.hpp"
#include "support/fixture/recorded_range_fixture.hpp"
#include "support/image/icb_builder.hpp"

namespace blurayfs {
namespace {

constexpr Lba kPartitionStart = 100;

PartitionMapper make_mapper() {
  return PartitionMapper(
      std::vector<PartitionEntry>{PartitionEntry{.reference_number = 0,
                                                 .kind = PartitionMapKind::kPhysical,
                                                 .starting_location = kPartitionStart,
                                                 .length_blocks = 500,
                                                 .free_blocks = 0,
                                                 .metadata_payload = std::nullopt}});
}

LogicalBlockAddress make_addr(std::uint32_t block, PartitionRef partition) {
  LogicalBlockAddress address;
  address.logical_block_number = block;
  address.partition_reference_number = partition;
  return address;
}

InodeAttr make_attr(Ino ino, FileKind kind) {
  InodeAttr attr;
  attr.ino = ino;
  attr.kind = kind;
  return attr;
}

std::shared_ptr<const Node> make_node(InodeAttr attr, std::vector<DirEntry> children,
                                      FileContent content) {
  const std::uint64_t covered = attr.size;
  return std::make_shared<const Node>(attr, std::move(children), std::move(content), covered, false,
                                      nullptr);
}

class TreeFixture {
 public:
  void add(std::shared_ptr<const Node> node) {
    const Ino ino = node->attr().ino;
    nodes_.emplace(ino, std::move(node));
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

std::shared_ptr<const Node> make_xattr_node(InodeAttr attr, std::vector<DirEntry> children,
                                            ExtendedAttributeSpaces spaces) {
  return std::make_shared<const Node>(
      attr, std::move(children), EmbeddedData{}, attr.size, false,
      std::make_shared<const ExtendedAttributeSpaces>(std::move(spaces)));
}

std::vector<std::byte> xattr_space(std::string_view name, std::string_view value) {
  std::vector<std::byte> bytes;
  bytes.reserve(value.size());
  for (const char character : value) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return image::encode_blurayfs_xattr_attribute(name, bytes);
}

FileContent one_extent(std::uint32_t block, std::uint64_t length, ExtentKind kind) {
  return std::vector<FileExtent>{FileExtent{
      .file_offset = 0, .length = length, .location = make_addr(block, 0), .kind = kind}};
}

// TU-37-01
TEST(TreeViewTest, NamesTheRootSlash) {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(2, FileKind::kDirectory), {}, EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  EXPECT_EQ(view.root.name, "/");
  EXPECT_EQ(view.root.ino, 2U);
  EXPECT_EQ(view.root.kind, FileKind::kDirectory);
  EXPECT_TRUE(view.root.children.empty());
}

// TU-37-02
TEST(TreeViewTest, ReturnsAnEmptyNodeWhenThereIsNoRoot) {
  const TreeFixture fixture;
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  EXPECT_TRUE(view.root.name.empty());
  EXPECT_EQ(view.root.ino, 0U);
  EXPECT_EQ(view.files_referencing_unrecorded, 0U);
}

// TU-37-03
TEST(TreeViewTest, CopiesTheChildNameAndHiddenFlag) {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(3, FileKind::kRegular), {}, EmbeddedData{}));
  fixture.add(
      make_node(make_attr(2, FileKind::kDirectory),
                {DirEntry{.name = "a.txt", .ino = 3, .kind = FileKind::kRegular, .hidden = true}},
                EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  ASSERT_EQ(view.root.children.size(), 1U);
  EXPECT_EQ(view.root.children[0].name, "a.txt");
  EXPECT_TRUE(view.root.children[0].hidden);
  EXPECT_FALSE(view.root.hidden);
}

// TU-37-04
TEST(TreeViewTest, CopiesTheAttributesOfANode) {
  InodeAttr attr = make_attr(7, FileKind::kRegular);
  attr.size = 4096;
  attr.link_count = 3;
  attr.mode = 0100644;
  attr.uid = 1000;
  attr.gid = 100;
  attr.blocks = 8;
  TreeFixture fixture;
  fixture.add(std::make_shared<const Node>(attr, std::vector<DirEntry>{}, EmbeddedData{}, 2048,
                                           true, nullptr));
  const MetadataTree tree = fixture.build(7);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  EXPECT_EQ(view.root.size, 4096U);
  EXPECT_EQ(view.root.link_count, 3U);
  EXPECT_EQ(view.root.mode, 0100644U);
  EXPECT_EQ(view.root.uid, 1000U);
  EXPECT_EQ(view.root.gid, 100U);
  EXPECT_EQ(view.root.blocks, 8U);
  EXPECT_TRUE(view.root.has_named_streams);
  EXPECT_EQ(view.root.covered_length, 2048U);
  // 解決できた範囲がファイル長に届いていない。
  EXPECT_TRUE(view.root.extents_truncated);
}

// TU-37-05
TEST(TreeViewTest, CopiesTheExtentsOfAFile) {
  TreeFixture fixture;
  fixture.add(
      make_node(make_attr(2, FileKind::kRegular), {}, one_extent(4, 2048, ExtentKind::kRecorded)));
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  ASSERT_EQ(view.root.extents.size(), 1U);
  EXPECT_EQ(view.root.extents[0].length, 2048U);
  EXPECT_EQ(view.root.extents[0].location.logical_block_number, 4U);
  EXPECT_FALSE(view.root.symlink_target.has_value());
}

// TU-37-06
TEST(TreeViewTest, CopiesTheTargetOfASymbolicLink) {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(2, FileKind::kSymlink), {}, SymlinkTarget{"/BDMV"}));
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  ASSERT_TRUE(view.root.symlink_target.has_value());
  EXPECT_EQ(*view.root.symlink_target, "/BDMV");
  EXPECT_TRUE(view.root.extents.empty());
}

// TU-37-07
TEST(TreeViewTest, ShowsNoLocationForEmbeddedData) {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(2, FileKind::kRegular), {},
                        EmbeddedData{std::byte{0x41}, std::byte{0x42}}));
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  EXPECT_TRUE(view.root.extents.empty());
  EXPECT_FALSE(view.root.symlink_target.has_value());
}

// TU-37-08
TEST(TreeViewTest, CountsAFileThatReachesBeyondTheRecordedEnd) {
  TreeFixture fixture;
  // partition 内ブロック 4 は物理 104。2 ブロック使うため終端は 106 となる。
  fixture.add(
      make_node(make_attr(2, FileKind::kRegular), {}, one_extent(4, 4096, ExtentKind::kRecorded)));
  const MetadataTree tree = fixture.build(2);

  EXPECT_EQ(build_tree_view(tree, make_mapper(), &test::RecordedRangeFixture(105).range())
                .files_referencing_unrecorded,
            1U);
  EXPECT_EQ(build_tree_view(tree, make_mapper(), &test::RecordedRangeFixture(106).range())
                .files_referencing_unrecorded,
            0U);
}

// TU-37-09
TEST(TreeViewTest, DoesNotCountWhenTheRecordedEndIsUnknown) {
  TreeFixture fixture;
  fixture.add(
      make_node(make_attr(2, FileKind::kRegular), {}, one_extent(4, 4096, ExtentKind::kRecorded)));
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  EXPECT_EQ(view.files_referencing_unrecorded, 0U);
}

// TU-37-10
TEST(TreeViewTest, DoesNotCountExtentsThatDoNotReferToTheMedium) {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(2, FileKind::kRegular), {},
                        one_extent(400, 4096, ExtentKind::kNotRecorded)));
  const MetadataTree tree = fixture.build(2);

  const TreeView view =
      build_tree_view(tree, make_mapper(), &test::RecordedRangeFixture(101).range());

  EXPECT_EQ(view.files_referencing_unrecorded, 0U);
}

// TU-37-11
TEST(TreeViewTest, DoesNotCountAnExtentThatCannotBeMappedToAPhysicalAddress) {
  TreeFixture fixture;
  // Partition Reference Number 9 に対応する partition は無い。
  fixture.add(make_node(make_attr(2, FileKind::kRegular), {},
                        std::vector<FileExtent>{FileExtent{.file_offset = 0,
                                                           .length = 2048,
                                                           .location = make_addr(4, 9),
                                                           .kind = ExtentKind::kRecorded}}));
  const MetadataTree tree = fixture.build(2);

  const TreeView view =
      build_tree_view(tree, make_mapper(), &test::RecordedRangeFixture(101).range());

  EXPECT_EQ(view.files_referencing_unrecorded, 0U);
}

// TU-37-12
TEST(TreeViewTest, CountsAFileWithSeveralUnrecordedExtentsOnlyOnce) {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(3, FileKind::kRegular), {},
                        std::vector<FileExtent>{FileExtent{.file_offset = 0,
                                                           .length = 2048,
                                                           .location = make_addr(400, 0),
                                                           .kind = ExtentKind::kRecorded},
                                                FileExtent{.file_offset = 2048,
                                                           .length = 2048,
                                                           .location = make_addr(401, 0),
                                                           .kind = ExtentKind::kRecorded}}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "big", .ino = 3, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const TreeView view =
      build_tree_view(tree, make_mapper(), &test::RecordedRangeFixture(101).range());

  EXPECT_EQ(view.files_referencing_unrecorded, 1U);
}

// TU-37-13
TEST(TreeViewTest, SkipsAChildWhoseNodeIsMissing) {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "gone", .ino = 99, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  EXPECT_TRUE(view.root.children.empty());
}

// TU-37-14
TEST(TreeViewTest, StopsAtABranchThatReturnsToAnAncestor) {
  TreeFixture fixture;
  // 子が親を指す。`DirectoryTreeBuilder` は作らない形だが、値を直接組めば作れる。
  fixture.add(make_node(make_attr(3, FileKind::kDirectory),
                        {DirEntry{.name = "up", .ino = 2, .kind = FileKind::kDirectory}},
                        EmbeddedData{}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "down", .ino = 3, .kind = FileKind::kDirectory}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr);

  ASSERT_EQ(view.root.children.size(), 1U);
  EXPECT_EQ(view.root.children[0].name, "down");
  EXPECT_TRUE(view.root.children[0].children.empty());
}

TreeFixture nested_fixture() {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(4, FileKind::kRegular), {}, EmbeddedData{}));
  fixture.add(make_node(make_attr(3, FileKind::kDirectory),
                        {DirEntry{.name = "file", .ino = 4, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "dir", .ino = 3, .kind = FileKind::kDirectory}},
                        EmbeddedData{}));
  return fixture;
}

// TU-37-15
TEST(TreeViewTest, ResolvesANestedPath) {
  const MetadataTree tree = nested_fixture().build(2);

  const Node* found = resolve_path(tree, "/dir/file");

  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->attr().ino, 4U);
}

// TU-37-16
TEST(TreeViewTest, ResolvesTheRootItself) {
  const MetadataTree tree = nested_fixture().build(2);

  const Node* found = resolve_path(tree, "/");

  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->attr().ino, 2U);
}

// TU-37-17
TEST(TreeViewTest, IgnoresRepeatedAndTrailingSeparators) {
  const MetadataTree tree = nested_fixture().build(2);

  const Node* found = resolve_path(tree, "//dir//");

  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->attr().ino, 3U);
}

// TU-37-18
TEST(TreeViewTest, ReturnsNullForAMissingComponent) {
  const MetadataTree tree = nested_fixture().build(2);

  EXPECT_EQ(resolve_path(tree, "/dir/absent"), nullptr);
}

// TU-37-19
TEST(TreeViewTest, ReturnsNullWhenTheChildInoHasNoNode) {
  TreeFixture fixture;
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "gone", .ino = 99, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  EXPECT_EQ(resolve_path(tree, "/gone"), nullptr);
}

// TU-37-20
TEST(TreeViewTest, ReturnsNullWhenThereIsNoRoot) {
  const TreeFixture fixture;
  const MetadataTree tree = fixture.build(2);

  EXPECT_EQ(resolve_path(tree, "/dir"), nullptr);
}

// TU-37-21
TEST(TreeViewTest, WritesOnlyTheRequestedSubtree) {
  TreeFixture fixture = nested_fixture();
  fixture.add(make_node(make_attr(5, FileKind::kRegular), {}, EmbeddedData{}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "dir", .ino = 3, .kind = FileKind::kDirectory},
                         DirEntry{.name = "other", .ino = 5, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);
  const Node* root = resolve_path(tree, "/dir");
  ASSERT_NE(root, nullptr);

  const TreeView view = build_tree_view(tree, make_mapper(), nullptr, *root, "/dir");

  EXPECT_EQ(view.root.name, "/dir");
  EXPECT_EQ(view.root.ino, 3U);
  ASSERT_EQ(view.root.children.size(), 1U);
  EXPECT_EQ(view.root.children[0].name, "file");
}

// TU-37-22
TEST(TreeViewTest, CountsUnrecordedReferencesInsideTheSubtreeOnly) {
  TreeFixture fixture;
  InodeAttr outside = make_attr(5, FileKind::kRegular);
  outside.size = 2048;
  fixture.add(make_node(outside, {}, one_extent(400, 2048, ExtentKind::kRecorded)));
  fixture.add(make_node(make_attr(3, FileKind::kDirectory), {}, EmbeddedData{}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "dir", .ino = 3, .kind = FileKind::kDirectory},
                         DirEntry{.name = "far", .ino = 5, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);
  const Node* root = resolve_path(tree, "/dir");
  ASSERT_NE(root, nullptr);

  // 記録済み終端は物理 LBA 200。partition 0 の論理ブロック 400 はその後ろにある。
  const TreeView whole =
      build_tree_view(tree, make_mapper(), &test::RecordedRangeFixture(200).range());
  const TreeView subtree =
      build_tree_view(tree, make_mapper(), &test::RecordedRangeFixture(200).range(), *root, "/dir");

  EXPECT_EQ(whole.files_referencing_unrecorded, 1U);
  EXPECT_EQ(subtree.files_referencing_unrecorded, 0U);
}

// TU-37-23
TEST(TreeViewTest, CopiesTheIdentityOfAFileWithoutAttributes) {
  Logger logger;
  const std::shared_ptr<const Node> node =
      make_node(make_attr(4, FileKind::kRegular), {}, EmbeddedData{});

  const XattrTarget target = build_xattr_target(*node, "/dir/file", logger);

  EXPECT_EQ(target.path, "/dir/file");
  EXPECT_EQ(target.ino, 4U);
  EXPECT_EQ(target.kind, FileKind::kRegular);
  EXPECT_TRUE(target.raw.empty());
  EXPECT_TRUE(target.mapped.empty());
}

// TU-37-24
TEST(TreeViewTest, KeepsBothSpacesApart) {
  Logger logger;
  const std::shared_ptr<const Node> node =
      make_xattr_node(make_attr(4, FileKind::kRegular), {},
                      ExtendedAttributeSpaces{.embedded = xattr_space("user.a", "1"),
                                              .icb = xattr_space("user.b", "2")});

  const XattrTarget target = build_xattr_target(*node, "/file", logger);

  ASSERT_EQ(target.raw.size(), 2U);
  EXPECT_EQ(target.raw[0].space, ExtendedAttributeSpace::kEmbedded);
  EXPECT_EQ(target.raw[1].space, ExtendedAttributeSpace::kIcb);
}

// TU-37-25
TEST(TreeViewTest, MapsTheAttributeItCanName) {
  Logger logger;
  const std::shared_ptr<const Node> node =
      make_xattr_node(make_attr(4, FileKind::kRegular), {},
                      ExtendedAttributeSpaces{.embedded = xattr_space("user.a", "xy"), .icb = {}});

  const XattrTarget target = build_xattr_target(*node, "/file", logger);

  ASSERT_EQ(target.mapped.size(), 1U);
  EXPECT_EQ(target.mapped[0].name, "user.a");
  ASSERT_EQ(target.mapped[0].value.size(), 2U);
  EXPECT_EQ(target.mapped[0].value[0], std::byte{'x'});
}

// TU-37-26
TEST(TreeViewTest, KeepsWhatItCouldParseFromABrokenSpace) {
  Logger logger;
  std::vector<std::byte> space = xattr_space("user.a", "1");
  // 2 件目として、次の位置を決められない Attribute Length を置く。
  const std::vector<std::byte> broken =
      image::encode_generic_extended_attribute(kFileTimesAttributeType, 0, {});
  space.insert(space.end(), broken.begin(), broken.end());
  space.back() = std::byte{0xFFU};  // Attribute Length の最上位バイトを壊す
  const std::shared_ptr<const Node> node =
      make_xattr_node(make_attr(4, FileKind::kRegular), {},
                      ExtendedAttributeSpaces{.embedded = std::move(space), .icb = {}});

  const XattrTarget target = build_xattr_target(*node, "/file", logger);

  ASSERT_EQ(target.raw.size(), 1U);
  EXPECT_EQ(target.raw[0].type, kImplementationUseAttributeType);
}

// TU-37-27
TEST(TreeViewTest, CollectsOnlyTheFilesThatCarryAttributes) {
  Logger logger;
  TreeFixture fixture;
  fixture.add(
      make_xattr_node(make_attr(4, FileKind::kRegular), {},
                      ExtendedAttributeSpaces{.embedded = xattr_space("user.a", "1"), .icb = {}}));
  fixture.add(make_node(make_attr(5, FileKind::kRegular), {}, EmbeddedData{}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "bare", .ino = 5, .kind = FileKind::kRegular},
                         DirEntry{.name = "with", .ino = 4, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const XattrDump dump = build_xattr_dump(tree, logger);

  ASSERT_EQ(dump.targets.size(), 1U);
  EXPECT_EQ(dump.targets[0].path, "/with");
  EXPECT_EQ(dump.scanned_files, 3U);
}

// TU-37-28
TEST(TreeViewTest, CountsAHardLinkOnce) {
  Logger logger;
  TreeFixture fixture;
  fixture.add(
      make_xattr_node(make_attr(4, FileKind::kRegular), {},
                      ExtendedAttributeSpaces{.embedded = xattr_space("user.a", "1"), .icb = {}}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "one", .ino = 4, .kind = FileKind::kRegular},
                         DirEntry{.name = "two", .ino = 4, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const XattrDump dump = build_xattr_dump(tree, logger);

  ASSERT_EQ(dump.targets.size(), 1U);
  EXPECT_EQ(dump.targets[0].path, "/one");
  EXPECT_EQ(dump.scanned_files, 2U);
}

// TU-37-29
TEST(TreeViewTest, StopsScanningABranchThatReturnsToAnAncestor) {
  Logger logger;
  TreeFixture fixture;
  fixture.add(make_node(make_attr(3, FileKind::kDirectory),
                        {DirEntry{.name = "up", .ino = 2, .kind = FileKind::kDirectory}},
                        EmbeddedData{}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "down", .ino = 3, .kind = FileKind::kDirectory}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const XattrDump dump = build_xattr_dump(tree, logger);

  EXPECT_TRUE(dump.targets.empty());
  EXPECT_EQ(dump.scanned_files, 2U);
}

// TU-37-30
TEST(TreeViewTest, SkipsAChildWhoseInoHasNoNodeWhileScanning) {
  Logger logger;
  TreeFixture fixture;
  fixture.add(make_node(make_attr(4, FileKind::kRegular), {}, EmbeddedData{}));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "gone", .ino = 99, .kind = FileKind::kRegular},
                         DirEntry{.name = "here", .ino = 4, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const XattrDump dump = build_xattr_dump(tree, logger);

  EXPECT_TRUE(dump.targets.empty());
  EXPECT_EQ(dump.scanned_files, 2U);
}

// TU-37-31
TEST(TreeViewTest, ReturnsAnEmptyDumpWhenThereIsNoRoot) {
  Logger logger;
  const TreeFixture fixture;
  const MetadataTree tree = fixture.build(2);

  const XattrDump dump = build_xattr_dump(tree, logger);

  EXPECT_TRUE(dump.targets.empty());
  EXPECT_EQ(dump.scanned_files, 0U);
}

// TU-37-32
TEST(TreeViewTest, FlagsOnlyTheFilesThatReferToUnrecordedAreas) {
  TreeFixture fixture;
  // partition 内ブロック 4 は物理 104、400 は物理 500。終端 106 の範囲では後者だけが外を指す。
  fixture.add(
      make_node(make_attr(3, FileKind::kRegular), {}, one_extent(4, 4096, ExtentKind::kRecorded)));
  fixture.add(make_node(make_attr(4, FileKind::kRegular), {},
                        one_extent(400, 2048, ExtentKind::kRecorded)));
  fixture.add(make_node(make_attr(2, FileKind::kDirectory),
                        {DirEntry{.name = "inside", .ino = 3, .kind = FileKind::kRegular},
                         DirEntry{.name = "outside", .ino = 4, .kind = FileKind::kRegular}},
                        EmbeddedData{}));
  const MetadataTree tree = fixture.build(2);

  const TreeView known =
      build_tree_view(tree, make_mapper(), &test::RecordedRangeFixture(106).range());
  const TreeView unknown = build_tree_view(tree, make_mapper(), nullptr);

  ASSERT_EQ(known.root.children.size(), 2U);
  EXPECT_FALSE(known.root.refers_to_unrecorded);
  EXPECT_FALSE(known.root.children[0].refers_to_unrecorded);
  EXPECT_TRUE(known.root.children[1].refers_to_unrecorded);
  ASSERT_EQ(unknown.root.children.size(), 2U);
  EXPECT_FALSE(unknown.root.children[0].refers_to_unrecorded);
  EXPECT_FALSE(unknown.root.children[1].refers_to_unrecorded);
}

}  // namespace
}  // namespace blurayfs
