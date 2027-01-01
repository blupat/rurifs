#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/metadata_tree.hpp"

namespace rurifs {
namespace {

constexpr Ino kChildIno = 2;

InodeAttr make_attr(Ino ino, FileKind kind) {
  InodeAttr attr;
  attr.ino = ino;
  attr.kind = kind;
  return attr;
}

std::shared_ptr<const MetadataTree> make_tree() {
  auto child =
      std::make_shared<const Node>(make_attr(kChildIno, FileKind::kRegular),
                                   std::vector<DirEntry>{}, EmbeddedData{}, 0, false, nullptr);
  std::vector<DirEntry> children{
      DirEntry{.name = "a", .ino = kChildIno, .kind = FileKind::kRegular}};
  auto root = std::make_shared<const Node>(make_attr(kRootIno, FileKind::kDirectory),
                                           std::move(children), EmbeddedData{}, 0, false, nullptr);

  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes;
  nodes.emplace(kRootIno, root);
  nodes.emplace(kChildIno, std::move(child));
  return std::make_shared<const MetadataTree>(std::move(nodes), std::move(root));
}

// TU-44-01
TEST(SnapshotSourceTest, AcquiredSnapshotReturnsTheRoot) {
  const SnapshotSource source(make_tree());

  const Snapshot snapshot = source.acquire();

  ASSERT_NE(snapshot.root(), nullptr);
  EXPECT_EQ(snapshot.root()->attr().ino, kRootIno);
}

// TU-44-02
TEST(SnapshotSourceTest, AcquiredSnapshotResolvesAChildInode) {
  const SnapshotSource source(make_tree());

  const Snapshot snapshot = source.acquire();

  ASSERT_NE(snapshot.node(kChildIno), nullptr);
  EXPECT_EQ(snapshot.node(kChildIno)->attr().ino, kChildIno);
}

// TU-44-03
TEST(SnapshotSourceTest, TwoSnapshotsShareTheSameVersion) {
  const SnapshotSource source(make_tree());

  const Snapshot first = source.acquire();
  const Snapshot second = source.acquire();

  EXPECT_EQ(first.root(), second.root());
}

// TU-44-04
TEST(SnapshotSourceTest, SnapshotOutlivesItsSource) {
  auto source = std::make_optional<SnapshotSource>(make_tree());
  const Snapshot snapshot = source->acquire();

  source.reset();

  ASSERT_NE(snapshot.node(kChildIno), nullptr);
  EXPECT_EQ(snapshot.node(kChildIno)->attr().ino, kChildIno);
}

// TU-44-05
TEST(SnapshotSourceTest, CopiedSnapshotSharesTheSameVersion) {
  const SnapshotSource source(make_tree());
  const Snapshot original = source.acquire();

  const Snapshot copy = original;

  EXPECT_EQ(copy.node(kChildIno), original.node(kChildIno));
}

// TU-44-06
TEST(SnapshotSourceTest, ReturnsNullForAnInodeThatIsNotInTheTree) {
  const SnapshotSource source(make_tree());

  const Snapshot snapshot = source.acquire();

  EXPECT_EQ(snapshot.node(999), nullptr);
}

// TU-44-07
TEST(SnapshotSourceTest, ReturnsNullWhenNoVersionIsPublished) {
  const SnapshotSource source;

  const Snapshot snapshot = source.acquire();

  EXPECT_EQ(snapshot.root(), nullptr);
  EXPECT_EQ(snapshot.node(kRootIno), nullptr);
}

// TU-44-08
TEST(SnapshotSourceTest, ListsTheInodesOfThePublishedVersionOnly) {
  const SnapshotSource empty;
  const SnapshotSource published(make_tree());

  const std::vector<Ino> none = empty.acquire().inodes();
  std::vector<Ino> numbers = published.acquire().inodes();
  std::ranges::sort(numbers);

  EXPECT_TRUE(none.empty());
  EXPECT_EQ(numbers, (std::vector<Ino>{kRootIno, kChildIno}));
}

// TU-44-09
TEST(SnapshotSourceTest, AcquiresThePublishedVersion) {
  // Given
  SnapshotSource source(make_tree());
  const std::shared_ptr<const MetadataTree> next = make_tree();

  // When
  source.publish(next);

  // Then
  EXPECT_EQ(source.acquire().root(), next->root());
}

// TU-44-10
TEST(SnapshotSourceTest, KeepsAnAcquiredSnapshotOnItsVersionAfterPublishing) {
  // Given
  SnapshotSource source(make_tree());
  const Snapshot before = source.acquire();
  const Node* old_root = before.root();

  // When
  source.publish(make_tree());

  // Then
  EXPECT_EQ(before.root(), old_root);
  EXPECT_NE(source.acquire().root(), old_root);
}

// TU-44-11
TEST(SnapshotSourceTest, ReleasesAVersionWhenItsLastSnapshotIsGone) {
  // Given
  std::shared_ptr<const MetadataTree> first = make_tree();
  const std::weak_ptr<const MetadataTree> watched = first;
  SnapshotSource source(std::move(first));
  std::optional<Snapshot> held = source.acquire();
  source.publish(make_tree());
  const bool is_alive_while_held = !watched.expired();

  // When
  held.reset();

  // Then
  EXPECT_TRUE(is_alive_while_held);
  EXPECT_TRUE(watched.expired());
}

// TU-44-12
TEST(SnapshotSourceTest, ReturnsTheFixedVersion) {
  // Given
  const std::shared_ptr<const MetadataTree> tree = make_tree();
  const SnapshotSource source(tree);

  // When
  const Snapshot snapshot = source.acquire();

  // Then
  EXPECT_EQ(snapshot.version(), tree);
}

// TU-44-13
TEST(SnapshotSourceTest, ReturnsNoVersionForAnEmptySnapshot) {
  // Given
  const Snapshot snapshot;

  // When / Then
  EXPECT_EQ(snapshot.version(), nullptr);
}

}  // namespace
}  // namespace rurifs
