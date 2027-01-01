#include "rurifs/fs/metadata_tree.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <unordered_map>
#include <vector>

namespace rurifs {
namespace {

InodeAttr make_attr(Ino ino, std::uint64_t size) {
  InodeAttr attr;
  attr.ino = ino;
  attr.kind = FileKind::kRegular;
  attr.size = size;
  return attr;
}

// TU-32-01
TEST(NodeTest, AccessorsReturnConstructedValues) {
  InodeAttr attr = make_attr(2, 100);
  std::vector<DirEntry> children{DirEntry{.name = "a", .ino = 3, .kind = FileKind::kRegular}};
  const Node node(attr, children, EmbeddedData{}, 100, true, nullptr);

  EXPECT_EQ(node.attr().ino, 2U);
  EXPECT_EQ(node.attr().size, 100U);
  ASSERT_EQ(node.children().size(), 1U);
  EXPECT_EQ(node.children()[0].name, "a");
  EXPECT_EQ(node.children()[0].ino, 3U);
  EXPECT_EQ(node.covered_length(), 100U);
  EXPECT_TRUE(node.has_named_streams());
  EXPECT_EQ(node.xattr_spaces(), nullptr);
}

// TU-32-02
TEST(NodeTest, ContentHoldsEmbeddedData) {
  const Node node(make_attr(2, 0), {}, EmbeddedData{std::byte{0x41}}, 0, false, nullptr);
  EXPECT_TRUE(std::holds_alternative<EmbeddedData>(node.content()));
}

// TU-32-03
TEST(NodeTest, ContentHoldsExtentList) {
  const std::vector<FileExtent> extents{
      FileExtent{.file_offset = 0, .length = 2048, .location = {}, .kind = ExtentKind::kRecorded}};
  const Node node(make_attr(2, 2048), {}, extents, 2048, false, nullptr);
  EXPECT_TRUE(std::holds_alternative<std::vector<FileExtent>>(node.content()));
}

// TU-32-04
TEST(NodeTest, ContentHoldsSymlinkTarget) {
  const Node node(make_attr(2, 0), {}, SymlinkTarget{"/mnt/target"}, 0, false, nullptr);
  ASSERT_TRUE(std::holds_alternative<SymlinkTarget>(node.content()));
  EXPECT_EQ(std::get<SymlinkTarget>(node.content()), "/mnt/target");
}

// TU-32-05
TEST(NodeTest, CoveredLengthIsIndependentFromSize) {
  const Node node(make_attr(2, 4096), {}, EmbeddedData{}, 2048, false, nullptr);
  EXPECT_EQ(node.attr().size, 4096U);
  EXPECT_EQ(node.covered_length(), 2048U);
}

// TU-32-06
TEST(MetadataTreeTest, NodeReturnsMatchingEntry) {
  auto root = std::make_shared<const Node>(make_attr(kRootIno, 0), std::vector<DirEntry>{},
                                           EmbeddedData{}, 0, false, nullptr);
  auto child = std::make_shared<const Node>(make_attr(2, 10), std::vector<DirEntry>{},
                                            EmbeddedData{}, 10, false, nullptr);
  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes{{kRootIno, root}, {2, child}};
  const MetadataTree tree(nodes, root);

  EXPECT_EQ(tree.node(kRootIno), root.get());
  EXPECT_EQ(tree.node(2), child.get());
}

// TU-32-07
TEST(MetadataTreeTest, NodeReturnsNullptrForUnknownIno) {
  auto root = std::make_shared<const Node>(make_attr(kRootIno, 0), std::vector<DirEntry>{},
                                           EmbeddedData{}, 0, false, nullptr);
  const MetadataTree tree(std::unordered_map<Ino, std::shared_ptr<const Node>>{{kRootIno, root}},
                          root);

  EXPECT_EQ(tree.node(999), nullptr);
}

// TU-32-08
TEST(MetadataTreeTest, RootReturnsRootNode) {
  auto root = std::make_shared<const Node>(make_attr(kRootIno, 0), std::vector<DirEntry>{},
                                           EmbeddedData{}, 0, false, nullptr);
  const MetadataTree tree(std::unordered_map<Ino, std::shared_ptr<const Node>>{{kRootIno, root}},
                          root);

  EXPECT_EQ(tree.root(), root.get());
}

// TU-32-09
TEST(NodeTest, KeepsBothExtendedAttributeSpacesAsRead) {
  auto spaces = std::make_shared<const ExtendedAttributeSpaces>(ExtendedAttributeSpaces{
      .embedded = {std::byte{0x41}, std::byte{0x42}}, .icb = {std::byte{0x43}}});
  const Node node(make_attr(2, 0), {}, EmbeddedData{}, 0, false, spaces);

  ASSERT_NE(node.xattr_spaces(), nullptr);
  EXPECT_EQ(node.xattr_spaces()->embedded,
            (std::vector<std::byte>{std::byte{0x41}, std::byte{0x42}}));
  EXPECT_EQ(node.xattr_spaces()->icb, (std::vector<std::byte>{std::byte{0x43}}));
}

// TU-32-10
TEST(NodeTest, SharesTheExtendedAttributeSpacesBetweenTrees) {
  auto spaces = std::make_shared<const ExtendedAttributeSpaces>(
      ExtendedAttributeSpaces{.embedded = {std::byte{0x41}}, .icb = {}});
  auto node = std::make_shared<const Node>(make_attr(kRootIno, 0), std::vector<DirEntry>{},
                                           EmbeddedData{}, 0, false, spaces);

  // 版を作り直しても `Node` は共有される (F-08)。実体が複製されないことを確かめる。
  const MetadataTree first(std::unordered_map<Ino, std::shared_ptr<const Node>>{{kRootIno, node}},
                           node);
  const MetadataTree second(std::unordered_map<Ino, std::shared_ptr<const Node>>{{kRootIno, node}},
                            node);

  ASSERT_NE(first.root(), nullptr);
  ASSERT_NE(second.root(), nullptr);
  EXPECT_EQ(first.root()->xattr_spaces(), second.root()->xattr_spaces());
  EXPECT_EQ(first.root()->xattr_spaces(), spaces.get());
}

// TU-32-11
TEST(MetadataTreeTest, ListsEveryInodeOnce) {
  auto root = std::make_shared<const Node>(make_attr(1, 0), std::vector<DirEntry>{}, EmbeddedData{},
                                           0, false, nullptr);
  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes{{1, root}};
  nodes.emplace(2, std::make_shared<const Node>(make_attr(2, 0), std::vector<DirEntry>{},
                                                EmbeddedData{}, 0, false, nullptr));
  nodes.emplace(3, std::make_shared<const Node>(make_attr(3, 0), std::vector<DirEntry>{},
                                                EmbeddedData{}, 0, false, nullptr));
  const MetadataTree tree(std::move(nodes), root);

  std::vector<Ino> numbers = tree.inodes();
  std::ranges::sort(numbers);

  EXPECT_EQ(numbers, (std::vector<Ino>{1, 2, 3}));
}

LogicalBlockAddress icb_at(std::uint32_t block) {
  return LogicalBlockAddress{.logical_block_number = block, .partition_reference_number = 1};
}

MetadataTree tree_with_icbs() {
  InodeAttr root_attr = make_attr(kRootIno, 0);
  root_attr.kind = FileKind::kDirectory;
  auto root = std::make_shared<const Node>(root_attr, std::vector<DirEntry>{}, EmbeddedData{}, 0,
                                           false, nullptr, icb_at(1));
  auto file = std::make_shared<const Node>(make_attr(5, 9), std::vector<DirEntry>{}, EmbeddedData{},
                                           9, false, nullptr, icb_at(3));
  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes;
  nodes.emplace(kRootIno, root);
  nodes.emplace(5, std::move(file));
  return MetadataTree{std::move(nodes), std::move(root)};
}

// TU-32-15
TEST(MetadataTreeTest, ExposesEveryNode) {
  // Given
  const MetadataTree tree = tree_with_icbs();

  // When / Then
  std::size_t count = 0;
  for (const std::shared_ptr<const MetadataTree::NodeMap>& bucket : tree.buckets()) {
    count += bucket->size();
  }
  EXPECT_EQ(count, 2U);
}

std::shared_ptr<const Node> node_with(Ino ino, std::uint64_t size) {
  return std::make_shared<const Node>(make_attr(ino, size), std::vector<DirEntry>{}, EmbeddedData{},
                                      size, false, nullptr);
}

// TU-32-16
TEST(MetadataTreeTest, ReplacesOnlyTheGivenNode) {
  // Given
  const MetadataTree tree = tree_with_icbs();
  const std::array<std::shared_ptr<const Node>, 1> replaced{node_with(5, 77)};

  // When
  const MetadataTree next = tree.with_nodes(replaced);

  // Then
  EXPECT_EQ(next.node(5), replaced[0].get());
  EXPECT_EQ(next.node(kRootIno), tree.node(kRootIno));
  EXPECT_EQ(next.node_count(), 2U);
}

// TU-32-17
TEST(MetadataTreeTest, ReplacesTheRoot) {
  // Given
  const MetadataTree tree = tree_with_icbs();
  const std::array<std::shared_ptr<const Node>, 1> replaced{node_with(kRootIno, 0)};

  // When
  const MetadataTree next = tree.with_nodes(replaced);

  // Then
  EXPECT_EQ(next.root(), replaced[0].get());
}

// TU-32-18
TEST(MetadataTreeTest, AddsANodeThatTheTreeDoesNotHave) {
  // Given
  const MetadataTree tree = tree_with_icbs();
  const std::array<std::shared_ptr<const Node>, 1> added{node_with(6, 0)};

  // When
  const MetadataTree next = tree.with_nodes(added);

  // Then
  EXPECT_EQ(next.node_count(), 3U);
  EXPECT_EQ(next.node(6), added[0].get());
}

// TU-32-19
TEST(MetadataTreeTest, SharesTheBucketsWithoutAReplacedNode) {
  // Given
  const MetadataTree tree = tree_with_icbs();
  const std::array<std::shared_ptr<const Node>, 1> replaced{node_with(5, 77)};

  // When
  const MetadataTree next = tree.with_nodes(replaced);

  // Then
  std::size_t copied = 0;
  for (std::size_t index = 0; index < tree.buckets().size(); ++index) {
    if (tree.buckets()[index] != next.buckets()[index]) {
      ++copied;
    }
  }
  EXPECT_EQ(copied, 1U);
}

// TU-32-20
TEST(MetadataTreeTest, FindsNoSharedNodeForAnUnknownInode) {
  const MetadataTree tree = tree_with_icbs();

  EXPECT_EQ(tree.shared_node(99), nullptr);
}

// TU-32-21
TEST(MetadataTreeTest, RemovesANodeInTheNextVersion) {
  // Given
  const MetadataTree tree = tree_with_icbs();
  const std::array<Ino, 1> removed{5};

  // When
  const MetadataTree next = tree.with_nodes({}, removed);

  // Then
  EXPECT_EQ(next.node(5), nullptr);
  EXPECT_EQ(next.node_count(), 1U);
  EXPECT_NE(tree.node(5), nullptr);
}

// TU-32-22
TEST(MetadataTreeTest, IgnoresAnUnknownInodeToRemove) {
  // Given
  const MetadataTree tree = tree_with_icbs();
  const std::array<Ino, 1> removed{99};

  // When
  const MetadataTree next = tree.with_nodes({}, removed);

  // Then
  EXPECT_EQ(next.node_count(), 2U);
}

}  // namespace
}  // namespace rurifs
