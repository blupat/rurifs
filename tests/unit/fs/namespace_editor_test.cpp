#include "rurifs/fs/namespace_editor.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/posix_acl.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/udf/pathname.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/recording_journal_sink.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

template <typename T>
bool succeeded(const Result<T>& result) {
  return result.error_if_failed() == nullptr;
}

using fixture::Harness;
using fixture::kFileIno;
using fixture::MountedVolume;
using fixture::prepared;
using fixture::WritableVolume;

constexpr Ino kDirIno = fixture::kDirUniqueId + 2;
constexpr NewOwner kOwner{.mode = 0640, .uid = 1000, .gid = 100};

struct Namespaces {
  explicit Namespaces(std::uint64_t next_unique_id = fixture::kNextUniqueId)
      : mounted(prepared(volume)),
        harness(std::make_unique<Harness>(volume, std::move(*mounted), Flusher::Config{},
                                          next_unique_id)),
        editor(harness->source, harness->dirty, harness->writer, harness->space, harness->fs) {}

  [[nodiscard]] Snapshot snapshot() const { return harness->source.acquire(); }

  [[nodiscard]] const Node* node(Ino ino) const {
    held = snapshot();
    return held.node(ino);
  }

  [[nodiscard]] std::optional<InodeAttr> lookup(Ino parent, std::string_view name) const {
    const Result<InodeAttr> found = harness->fs.lookup(snapshot(), parent, name);
    const InodeAttr* attr = found.value_or_null();
    return attr == nullptr ? std::nullopt : std::optional<InodeAttr>{*attr};
  }

  [[nodiscard]] std::optional<DirEntry> entry(Ino parent, std::string_view name) const {
    const Snapshot snap = snapshot();
    for (const DirEntry& child : snap.node(parent)->children()) {
      if (child.name == name) {
        return child;
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::vector<NamespaceChange> changes() const {
    const EditGuard edits = harness->writer.hold_edits();
    return harness->writer.pending_changes(edits);
  }

  [[nodiscard]] std::vector<Ino> unrecorded() const {
    const EditGuard edits = harness->writer.hold_edits();
    return harness->writer.unrecorded_inos(edits);
  }

  // `ino` のノードに拡張属性を持たせて公開する。
  void set_xattr(Ino ino, std::vector<std::byte> embedded) const {
    const Snapshot snap = snapshot();
    const Node& node = *snap.node(ino);
    auto spaces = std::make_shared<ExtendedAttributeSpaces>();
    spaces->embedded = std::move(embedded);
    const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
        node.attr(), std::vector<DirEntry>{node.children().begin(), node.children().end()},
        node.content(), node.covered_length(), node.has_named_streams(), std::move(spaces),
        node.icb())};
    harness->source.publish(
        std::make_shared<const MetadataTree>(snap.version()->with_nodes(replaced)));
  }

  // `ino` のノードの属性を差し替えて公開する。
  void set_link_count(Ino ino, std::uint32_t link_count) const {
    const Snapshot snap = snapshot();
    const Node& node = *snap.node(ino);
    InodeAttr attr = node.attr();
    attr.link_count = link_count;
    const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
        attr, std::vector<DirEntry>{node.children().begin(), node.children().end()}, node.content(),
        node.covered_length(), node.has_named_streams(), nullptr, node.icb())};
    harness->source.publish(
        std::make_shared<const MetadataTree>(snap.version()->with_nodes(replaced)));
  }

  WritableVolume volume;
  std::optional<MountedVolume> mounted;
  std::unique_ptr<Harness> harness;
  NamespaceEditor editor;
  mutable Snapshot held;
};

template <typename T>
ErrorCode code_of(const Result<T>& result) {
  const Error* error = result.error_if_failed();
  return error == nullptr ? ErrorCode::kDeviceIo : error->code;
}

FileTime now_in_microseconds() {
  return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
}

Ino created_ino(const Result<InodeAttr>& result) {
  const InodeAttr* attr = result.value_or_null();
  return attr == nullptr ? 0 : attr->ino;
}

// 公開されたバージョンを取り続け、どのエントリにもノードがあるかを確かめる。
void watch(const SnapshotSource& source, const std::atomic<bool>& is_done,
           std::atomic<bool>& is_torn) {
  while (!is_done.load()) {
    const Snapshot snap = source.acquire();
    for (const DirEntry& entry : snap.root()->children()) {
      if (snap.node(entry.ino) == nullptr) {
        is_torn.store(true);
      }
    }
  }
}

bool is_between(FileTime time, FileTime before, FileTime after) {
  return before <= time && time <= after;
}

// TU-91-01
TEST(NamespaceEditorTest, CreatesAnEmptyRegularFile) {
  Namespaces ns;

  const Result<InodeAttr> created = ns.editor.create(kRootIno, "new", kOwner);

  ASSERT_NE(created.value_or_null(), nullptr);
  const std::optional<InodeAttr> attr = ns.lookup(kRootIno, "new");
  ASSERT_TRUE(attr.has_value());
  EXPECT_EQ(attr->kind, FileKind::kRegular);
  EXPECT_EQ(attr->size, 0U);
  EXPECT_EQ(attr->link_count, 1U);
  EXPECT_EQ(attr->mode & 0777U, 0640U);
}

// TU-91-02
TEST(NamespaceEditorTest, NumbersANewFileFromTheNextUniqueId) {
  Namespaces ns;

  const Result<InodeAttr> created = ns.editor.create(kRootIno, "new", kOwner);

  EXPECT_EQ(created_ino(created), fixture::kNextUniqueId + 2);
  const std::optional<DirEntry> entry = ns.entry(kRootIno, "new");
  ASSERT_TRUE(entry.has_value());
  EXPECT_EQ(entry->unique_id, fixture::kNextUniqueId);
}

// TU-91-03
TEST(NamespaceEditorTest, AdvancesTheUniqueIdForEachFile) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.create(kRootIno, "first", kOwner)));

  const Result<InodeAttr> created = ns.editor.create(kRootIno, "second", kOwner);

  EXPECT_EQ(created_ino(created), fixture::kNextUniqueId + 3);
}

// TU-91-04
TEST(NamespaceEditorTest, StampsAllTimesOfANewFile) {
  Namespaces ns;
  const FileTime before = now_in_microseconds();

  const Ino ino = created_ino(ns.editor.create(kRootIno, "new", kOwner));

  const FileTime after = now_in_microseconds();
  const Timestamps& times = ns.node(ino)->attr().times;
  ASSERT_TRUE(times.create.has_value());
  EXPECT_TRUE(is_between(*times.create, before, after));
  EXPECT_TRUE(is_between(times.access, before, after));
  EXPECT_TRUE(is_between(times.modify, before, after));
  EXPECT_TRUE(is_between(times.attribute, before, after));
}

// TU-91-05
TEST(NamespaceEditorTest, StampsTheParentWhenCreating) {
  Namespaces ns;
  const FileTime before = now_in_microseconds();

  ASSERT_TRUE(succeeded(ns.editor.create(kRootIno, "new", kOwner)));

  const FileTime after = now_in_microseconds();
  const Timestamps& times = ns.node(kRootIno)->attr().times;
  EXPECT_TRUE(is_between(times.access, before, after));
  EXPECT_TRUE(is_between(times.modify, before, after));
  EXPECT_TRUE(is_between(times.attribute, before, after));
}

// TU-91-06
TEST(NamespaceEditorTest, QueuesOneChangeForACreation) {
  Namespaces ns;

  const Ino ino = created_ino(ns.editor.create(kRootIno, "new", kOwner));

  const std::vector<NamespaceChange> changes = ns.changes();
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_EQ(changes.front().members, (std::vector<Ino>{kRootIno, ino}));
}

// TU-91-07
TEST(NamespaceEditorTest, LeavesTheDiscUnchangedWhenCreating) {
  Namespaces ns;
  const std::uint64_t commands = ns.volume.statistics().snapshot().commands_issued;

  const Ino ino = created_ino(ns.editor.create(kRootIno, "new", kOwner));

  EXPECT_EQ(ns.volume.statistics().snapshot().commands_issued, commands);
  const std::vector<Ino> unrecorded = ns.unrecorded();
  EXPECT_NE(std::ranges::find(unrecorded, kRootIno), unrecorded.end());
  EXPECT_NE(std::ranges::find(unrecorded, ino), unrecorded.end());
  const std::optional<MountedVolume> remounted = ns.volume.mount();
  ASSERT_TRUE(remounted.has_value());
  EXPECT_EQ(remounted->tree.node(ino), nullptr);
}

// TU-91-08
TEST(NamespaceEditorTest, RefusesToCreateAnExistingName) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.create(kRootIno, "file", kOwner)), ErrorCode::kExists);
}

// TU-91-09
TEST(NamespaceEditorTest, RefusesToCreateUnderAFile) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.create(kFileIno, "new", kOwner)), ErrorCode::kNotDirectory);
}

// TU-91-10
TEST(NamespaceEditorTest, RefusesToCreateUnderAMissingParent) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.create(9999, "new", kOwner)), ErrorCode::kNotFound);
}

// TU-91-11
TEST(NamespaceEditorTest, RefusesANameLongerThan255Bytes) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.create(kRootIno, std::string(255, 'a'), kOwner)),
            ErrorCode::kNameTooLong);
}

// TU-91-12
TEST(NamespaceEditorTest, AcceptsANameOf255Bytes) {
  Namespaces ns;

  EXPECT_TRUE(succeeded(ns.editor.create(kRootIno, std::string(254, 'a'), kOwner)));
}

// TU-91-13
TEST(NamespaceEditorTest, RefusesANameThatIsNotUtf8) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.create(kRootIno, "\xff", kOwner)), ErrorCode::kInvalidOption);
}

// TU-91-14
TEST(NamespaceEditorTest, MakesAnEmptyDirectory) {
  Namespaces ns;
  const std::uint32_t links = ns.node(kRootIno)->attr().link_count;

  const Ino ino = created_ino(ns.editor.make_directory(kRootIno, "sub", kOwner));

  const Node* node = ns.node(ino);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().kind, FileKind::kDirectory);
  EXPECT_TRUE(node->children().empty());
  EXPECT_EQ(node->attr().link_count, 1U);
  EXPECT_EQ(ns.node(kRootIno)->attr().link_count, links + 1);
}

// TU-91-15
TEST(NamespaceEditorTest, RefusesADirectoryWhenTheParentHasTooManyLinks) {
  Namespaces ns;
  ns.set_link_count(kRootIno, 65535);

  EXPECT_EQ(code_of(ns.editor.make_directory(kRootIno, "sub", kOwner)), ErrorCode::kTooManyLinks);
}

// TU-91-16
TEST(NamespaceEditorTest, MakesASymbolicLink) {
  Namespaces ns;

  const Ino ino = created_ino(ns.editor.make_symlink(kRootIno, "link", "../a/b", kOwner));

  const Result<std::string_view> target = ns.harness->fs.readlink(ns.snapshot(), ino);
  ASSERT_NE(target.value_or_null(), nullptr);
  EXPECT_EQ(*target.value_or_null(), "../a/b");
  const Result<std::vector<std::byte>> encoded = encode_pathname("../a/b");
  ASSERT_NE(encoded.value_or_null(), nullptr);
  EXPECT_EQ(ns.node(ino)->attr().size, encoded.value_or_null()->size());
}

// TU-91-17
TEST(NamespaceEditorTest, RefusesASymbolicLinkTargetTooLongToEmbed) {
  Namespaces ns;
  std::string target;
  while (target.size() < kMaxEmbeddedPathBytes) {
    target += "abcdefgh/";
  }

  EXPECT_EQ(code_of(ns.editor.make_symlink(kRootIno, "link", target, kOwner)),
            ErrorCode::kNameTooLong);
}

// TU-91-18
TEST(NamespaceEditorTest, LinksAFileUnderAnotherName) {
  Namespaces ns;

  const Result<InodeAttr> linked = ns.editor.link(kFileIno, kRootIno, "alias");

  ASSERT_NE(linked.value_or_null(), nullptr);
  EXPECT_EQ(linked.value_or_null()->link_count, 2U);
  const std::optional<DirEntry> entry = ns.entry(kRootIno, "alias");
  ASSERT_TRUE(entry.has_value());
  EXPECT_EQ(entry->ino, kFileIno);
  EXPECT_EQ(entry->unique_id, static_cast<std::uint32_t>(fixture::kNextUniqueId));
}

// TU-91-19
TEST(NamespaceEditorTest, StampsTheFileAndTheParentWhenLinking) {
  Namespaces ns;
  const FileTime before = now_in_microseconds();

  ASSERT_TRUE(succeeded(ns.editor.link(kFileIno, kRootIno, "alias")));

  const FileTime after = now_in_microseconds();
  EXPECT_TRUE(is_between(ns.node(kFileIno)->attr().times.attribute, before, after));
  EXPECT_TRUE(is_between(ns.node(kRootIno)->attr().times.modify, before, after));
  EXPECT_TRUE(is_between(ns.node(kRootIno)->attr().times.attribute, before, after));
}

// TU-91-20
TEST(NamespaceEditorTest, RefusesToLinkADirectory) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.link(kDirIno, kRootIno, "alias")), ErrorCode::kPermissionDenied);
}

// TU-91-21
TEST(NamespaceEditorTest, RefusesToLinkAFileWithTooManyLinks) {
  Namespaces ns;
  ns.set_link_count(kFileIno, 65535);

  EXPECT_EQ(code_of(ns.editor.link(kFileIno, kRootIno, "alias")), ErrorCode::kTooManyLinks);
}

// TU-91-22
TEST(NamespaceEditorTest, UnlinksAFile) {
  Namespaces ns;

  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  EXPECT_FALSE(ns.lookup(kRootIno, "file").has_value());
  EXPECT_EQ(ns.node(kFileIno), nullptr);
}

// TU-91-23
TEST(NamespaceEditorTest, KeepsAnOpenFileAfterUnlinking) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.open(kFileIno)));

  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  EXPECT_FALSE(ns.lookup(kRootIno, "file").has_value());
  ASSERT_NE(ns.node(kFileIno), nullptr);
  EXPECT_EQ(ns.node(kFileIno)->attr().link_count, 0U);
}

// TU-91-24
TEST(NamespaceEditorTest, RemovesAnUnlinkedFileOnTheLastRelease) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.open(kFileIno)));
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  const bool removed = ns.editor.release(kFileIno);

  EXPECT_TRUE(removed);
  EXPECT_EQ(ns.node(kFileIno), nullptr);
}

// TU-91-25
TEST(NamespaceEditorTest, KeepsAnUnlinkedFileWhileAnotherHandleIsOpen) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.open(kFileIno)));
  ASSERT_TRUE(succeeded(ns.editor.open(kFileIno)));
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  const bool removed = ns.editor.release(kFileIno);

  EXPECT_FALSE(removed);
  EXPECT_NE(ns.node(kFileIno), nullptr);
}

// TU-91-26
TEST(NamespaceEditorTest, DiscardsTheDirtyDataOfAnUnlinkedFile) {
  Namespaces ns;
  ASSERT_TRUE(ns.harness->wrote(0, std::vector<std::byte>(100, std::byte{1})));
  const std::uint64_t layout = ns.harness->dirty.layout_of(kFileIno);

  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  EXPECT_EQ(ns.harness->dirty.end_of(kFileIno, ns.harness->source).end, 0U);
  EXPECT_GT(ns.harness->dirty.layout_of(kFileIno), layout);
}

// TU-91-27
TEST(NamespaceEditorTest, KeepsAFileWithAnotherLink) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.link(kFileIno, kRootIno, "alias")));
  const FileTime before = now_in_microseconds();

  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  const Node* node = ns.node(kFileIno);
  ASSERT_NE(node, nullptr);
  EXPECT_EQ(node->attr().link_count, 1U);
  EXPECT_TRUE(is_between(node->attr().times.attribute, before, now_in_microseconds()));
}

// TU-91-28
TEST(NamespaceEditorTest, RefusesToUnlinkADirectory) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.unlink(kRootIno, "dir")), ErrorCode::kIsDirectory);
}

// TU-91-29
TEST(NamespaceEditorTest, RefusesToUnlinkAMissingName) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.unlink(kRootIno, "missing")), ErrorCode::kNotFound);
}

// TU-91-30
TEST(NamespaceEditorTest, RemovesAnEmptyDirectory) {
  Namespaces ns;
  const Ino ino = created_ino(ns.editor.make_directory(kRootIno, "e", kOwner));
  const std::uint32_t links = ns.node(kRootIno)->attr().link_count;

  ASSERT_TRUE(succeeded(ns.editor.remove_directory(kRootIno, "e")));

  EXPECT_FALSE(ns.lookup(kRootIno, "e").has_value());
  EXPECT_EQ(ns.node(ino), nullptr);
  EXPECT_EQ(ns.node(kRootIno)->attr().link_count, links - 1);
}

// TU-91-31
TEST(NamespaceEditorTest, RefusesToRemoveADirectoryWithChildren) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.remove_directory(kRootIno, "dir")), ErrorCode::kNotEmpty);
}

// TU-91-32
TEST(NamespaceEditorTest, RefusesToRemoveAFileAsADirectory) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.remove_directory(kRootIno, "file")), ErrorCode::kNotDirectory);
}

// TU-91-33
TEST(NamespaceEditorTest, RenamesInTheSameDirectory) {
  Namespaces ns;
  const std::optional<DirEntry> before = ns.entry(kRootIno, "file");
  ASSERT_TRUE(before.has_value());

  ASSERT_TRUE(
      succeeded(ns.editor.rename(kRootIno, "file", kRootIno, "renamed", RenameMode::kReplace)));

  const std::optional<DirEntry> after = ns.entry(kRootIno, "renamed");
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->ino, kFileIno);
  EXPECT_EQ(after->unique_id, before->unique_id);
  EXPECT_FALSE(ns.entry(kRootIno, "file").has_value());
}

// TU-91-34
TEST(NamespaceEditorTest, MovesAFileToAnotherDirectory) {
  Namespaces ns;

  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "file", kDirIno, "file", RenameMode::kReplace)));

  EXPECT_TRUE(ns.entry(kDirIno, "file").has_value());
  EXPECT_FALSE(ns.entry(kRootIno, "file").has_value());
  const std::vector<NamespaceChange> changes = ns.changes();
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_EQ(changes.front().first, kDirIno);
}

// TU-91-35
TEST(NamespaceEditorTest, GroupsBothDirectoriesAndTheMovedFile) {
  Namespaces ns;

  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "file", kDirIno, "file", RenameMode::kReplace)));

  const std::vector<NamespaceChange> changes = ns.changes();
  ASSERT_EQ(changes.size(), 1U);
  std::vector<Ino> expected{kRootIno, kDirIno, kFileIno};
  std::ranges::sort(expected);
  EXPECT_EQ(changes.front().members, expected);
}

// TU-91-36
TEST(NamespaceEditorTest, ReplacesTheTargetOfARename) {
  Namespaces ns;
  const Ino replaced = created_ino(ns.editor.create(kRootIno, "f2", kOwner));
  ASSERT_FALSE(ns.editor.release(replaced));

  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "file", kRootIno, "f2", RenameMode::kReplace)));

  EXPECT_EQ(ns.entry(kRootIno, "f2")->ino, kFileIno);
  EXPECT_EQ(ns.node(replaced), nullptr);
}

// TU-91-37
TEST(NamespaceEditorTest, KeepsAnOpenTargetOfARename) {
  Namespaces ns;
  const Ino replaced = created_ino(ns.editor.create(kRootIno, "f2", kOwner));

  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "file", kRootIno, "f2", RenameMode::kReplace)));

  ASSERT_NE(ns.node(replaced), nullptr);
  EXPECT_EQ(ns.node(replaced)->attr().link_count, 0U);
}

// TU-91-38
TEST(NamespaceEditorTest, RefusesToReplaceWithNoReplace) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.create(kRootIno, "f2", kOwner)));

  EXPECT_EQ(code_of(ns.editor.rename(kRootIno, "file", kRootIno, "f2", RenameMode::kNoReplace)),
            ErrorCode::kExists);
}

// TU-91-39
TEST(NamespaceEditorTest, IgnoresARenameOntoTheSameInode) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.link(kFileIno, kRootIno, "alias")));
  const std::size_t changes = ns.changes().size();

  ASSERT_TRUE(
      succeeded(ns.editor.rename(kRootIno, "file", kRootIno, "alias", RenameMode::kReplace)));

  EXPECT_TRUE(ns.entry(kRootIno, "file").has_value());
  EXPECT_EQ(ns.changes().size(), changes);
}

// TU-91-40
TEST(NamespaceEditorTest, RefusesToReplaceAFileWithADirectory) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.rename(kRootIno, "dir", kRootIno, "file", RenameMode::kReplace)),
            ErrorCode::kNotDirectory);
}

// TU-91-41
TEST(NamespaceEditorTest, RefusesToReplaceADirectoryWithAFile) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.make_directory(kRootIno, "e", kOwner)));

  EXPECT_EQ(code_of(ns.editor.rename(kRootIno, "file", kRootIno, "e", RenameMode::kReplace)),
            ErrorCode::kIsDirectory);
}

// TU-91-42
TEST(NamespaceEditorTest, ReplacesAnEmptyDirectory) {
  Namespaces ns;
  const Ino empty = created_ino(ns.editor.make_directory(kRootIno, "e", kOwner));
  const std::uint32_t links = ns.node(kRootIno)->attr().link_count;

  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "dir", kRootIno, "e", RenameMode::kReplace)));

  EXPECT_EQ(ns.node(empty), nullptr);
  EXPECT_EQ(ns.node(kRootIno)->attr().link_count, links - 1);
}

// TU-91-43
TEST(NamespaceEditorTest, RefusesToReplaceADirectoryWithChildren) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.make_directory(kRootIno, "e", kOwner)));

  EXPECT_EQ(code_of(ns.editor.rename(kRootIno, "e", kRootIno, "dir", RenameMode::kReplace)),
            ErrorCode::kNotEmpty);
}

// TU-91-44
TEST(NamespaceEditorTest, MovesTheLinkOfAMovedDirectory) {
  Namespaces ns;
  const Ino a = created_ino(ns.editor.make_directory(kRootIno, "a", kOwner));
  const Ino b = created_ino(ns.editor.make_directory(kRootIno, "b", kOwner));
  ASSERT_TRUE(succeeded(ns.editor.make_directory(a, "c", kOwner)));

  ASSERT_TRUE(succeeded(ns.editor.rename(a, "c", b, "c", RenameMode::kReplace)));

  EXPECT_EQ(ns.node(a)->attr().link_count, 1U);
  EXPECT_EQ(ns.node(b)->attr().link_count, 2U);
}

// TU-91-45
TEST(NamespaceEditorTest, StampsBothParentsAndTheMovedFile) {
  Namespaces ns;
  const FileTime before = now_in_microseconds();

  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "file", kDirIno, "file", RenameMode::kReplace)));

  const FileTime after = now_in_microseconds();
  EXPECT_TRUE(is_between(ns.node(kRootIno)->attr().times.modify, before, after));
  EXPECT_TRUE(is_between(ns.node(kDirIno)->attr().times.modify, before, after));
  EXPECT_TRUE(is_between(ns.node(kDirIno)->attr().times.attribute, before, after));
  EXPECT_TRUE(is_between(ns.node(kFileIno)->attr().times.attribute, before, after));
}

// TU-91-46
TEST(NamespaceEditorTest, RefusesToOpenAMissingNode) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.open(9999)), ErrorCode::kNotFound);
}

// TU-91-47
TEST(NamespaceEditorTest, RefusesToCreateWhenNoUniqueIdIsLeft) {
  Namespaces ns(kSubstituteBit - 2);
  const std::uint64_t count = ns.snapshot().node_count();

  EXPECT_EQ(code_of(ns.editor.create(kRootIno, "new", kOwner)), ErrorCode::kNoSpace);
  EXPECT_EQ(ns.snapshot().node_count(), count);
}

// TU-91-48
TEST(NamespaceEditorTest, ShowsReadersEitherNoNameOrTheWholeFile) {
  Namespaces ns;
  std::atomic<bool> is_done{false};
  std::atomic<bool> is_torn{false};
  std::jthread reader(watch, std::cref(ns.harness->source), std::cref(is_done), std::ref(is_torn));

  for (int index = 0; index < 50; ++index) {
    ASSERT_TRUE(succeeded(ns.editor.create(kRootIno, "new" + std::to_string(index), kOwner)));
  }
  is_done.store(true);
  reader.join();

  EXPECT_FALSE(is_torn.load());
}

// TU-91-49
TEST(NamespaceEditorTest, KeepsTheExtendedAttributesOfAMovedFile) {
  Namespaces ns;
  const std::vector<std::byte> attributes{std::byte{1}, std::byte{2}, std::byte{3}};
  ns.set_xattr(kFileIno, attributes);

  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "file", kDirIno, "file", RenameMode::kReplace)));

  const ExtendedAttributeSpaces* spaces = ns.node(kFileIno)->xattr_spaces();
  ASSERT_NE(spaces, nullptr);
  EXPECT_EQ(spaces->embedded, attributes);
}

// TU-91-50
TEST(NamespaceEditorTest, RefusesASymbolicLinkTargetThatIsNotUtf8) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.make_symlink(kRootIno, "link", "\xff", kOwner)),
            ErrorCode::kInvalidOption);
}

// TU-91-51
TEST(NamespaceEditorTest, RefusesToLinkAMissingNode) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.link(9999, kRootIno, "alias")), ErrorCode::kNotFound);
}

// TU-91-52
TEST(NamespaceEditorTest, RefusesToLinkAnUnlinkedFile) {
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.open(kFileIno)));
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  EXPECT_EQ(code_of(ns.editor.link(kFileIno, kRootIno, "alias")), ErrorCode::kNotFound);
}

// TU-91-53
TEST(NamespaceEditorTest, RefusesToLinkIntoAMissingParent) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.link(kFileIno, 9999, "alias")), ErrorCode::kNotFound);
}

// TU-91-54
TEST(NamespaceEditorTest, RefusesToLinkWithANameThatIsNotUtf8) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.link(kFileIno, kRootIno, "\xff")), ErrorCode::kInvalidOption);
}

// TU-91-55
TEST(NamespaceEditorTest, RefusesToLinkOntoAnExistingName) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.link(kFileIno, kRootIno, "dir")), ErrorCode::kExists);
}

// TU-91-56
TEST(NamespaceEditorTest, RefusesToLinkWhenNoUniqueIdIsLeft) {
  Namespaces ns(kSubstituteBit - 2);

  EXPECT_EQ(code_of(ns.editor.link(kFileIno, kRootIno, "alias")), ErrorCode::kNoSpace);
}

// TU-91-57
TEST(NamespaceEditorTest, RefusesToUnlinkInAMissingParent) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.unlink(9999, "file")), ErrorCode::kNotFound);
}

// TU-91-58
TEST(NamespaceEditorTest, RefusesToRenameFromAMissingParent) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.rename(9999, "file", kRootIno, "x", RenameMode::kReplace)),
            ErrorCode::kNotFound);
}

// TU-91-59
TEST(NamespaceEditorTest, RefusesToRenameIntoAFile) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.rename(kRootIno, "dir", kFileIno, "x", RenameMode::kReplace)),
            ErrorCode::kNotDirectory);
}

// TU-91-60
TEST(NamespaceEditorTest, RefusesToRenameToANameThatIsNotUtf8) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.rename(kRootIno, "file", kRootIno, "\xff", RenameMode::kReplace)),
            ErrorCode::kInvalidOption);
}

// TU-91-61
TEST(NamespaceEditorTest, RefusesToRenameAMissingName) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.rename(kRootIno, "missing", kRootIno, "x", RenameMode::kReplace)),
            ErrorCode::kNotFound);
}

// TU-91-62
TEST(NamespaceEditorTest, KeepsTheLinkCountWhenRenamingADirectoryInPlace) {
  Namespaces ns;
  const std::uint32_t links = ns.node(kRootIno)->attr().link_count;

  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "dir", kRootIno, "dir2", RenameMode::kReplace)));

  EXPECT_EQ(ns.node(kRootIno)->attr().link_count, links);
}

// TU-91-63
TEST(NamespaceEditorTest, KeepsTheLinkCountWhenADirectoryReplacesAnother) {
  Namespaces ns;
  const Ino a = created_ino(ns.editor.make_directory(kRootIno, "a", kOwner));
  const Ino b = created_ino(ns.editor.make_directory(kRootIno, "b", kOwner));
  ASSERT_TRUE(succeeded(ns.editor.make_directory(a, "c", kOwner)));
  ASSERT_TRUE(succeeded(ns.editor.make_directory(b, "c", kOwner)));

  ASSERT_TRUE(succeeded(ns.editor.rename(a, "c", b, "c", RenameMode::kReplace)));

  EXPECT_EQ(ns.node(a)->attr().link_count, 1U);
  EXPECT_EQ(ns.node(b)->attr().link_count, 2U);
}

// TU-91-64
TEST(NamespaceEditorTest, RefusesToMoveADirectoryIntoAParentWithTooManyLinks) {
  Namespaces ns;
  const Ino target = created_ino(ns.editor.make_directory(kRootIno, "t", kOwner));
  ns.set_link_count(target, 65535);

  EXPECT_EQ(code_of(ns.editor.rename(kRootIno, "dir", target, "dir", RenameMode::kReplace)),
            ErrorCode::kTooManyLinks);
}

// TU-91-65
TEST(NamespaceEditorTest, IgnoresAReleaseWithoutAnOpen) {
  Namespaces ns;
  const std::shared_ptr<const MetadataTree> before = ns.snapshot().version();

  const bool removed = ns.editor.release(kFileIno);

  EXPECT_FALSE(removed);
  EXPECT_EQ(ns.snapshot().version(), before);
}

std::vector<AclEntry> default_acl(bool has_mask) {
  std::vector<AclEntry> entries{AclEntry{.tag = kAclUserObj, .permissions = 7, .id = 0},
                                AclEntry{.tag = kAclGroupObj, .permissions = 5, .id = 0},
                                AclEntry{.tag = kAclOther, .permissions = 5, .id = 0}};
  if (has_mask) {
    entries.push_back(AclEntry{.tag = kAclUser, .permissions = 7, .id = 1000});
    entries.push_back(AclEntry{.tag = kAclMask, .permissions = 7, .id = 0});
  }
  return entries;
}

// ルートに Default ACL を付ける
bool set_root_default(Namespaces& ns, const std::vector<AclEntry>& entries) {
  Logger logger;
  XattrEditor xattrs(ns.harness->source, ns.harness->writer, ns.harness->space, logger);
  const Result<void> set =
      xattrs.set(kRootIno, kDefaultAclName, encode_acl(entries), XattrSetMode::kAny);
  return set.error_if_failed() == nullptr;
}

std::optional<std::vector<std::byte>> acl_of(const Node* node, std::string_view name) {
  Logger quiet;
  if (node == nullptr) {
    return std::nullopt;
  }
  for (const XattrEntry& entry : collect_xattrs(node->xattr_spaces(), quiet)) {
    if (entry.name == name) {
      return entry.value;
    }
  }
  return std::nullopt;
}

constexpr NewOwner kOpenOwner{.mode = 0666, .uid = 1000, .gid = 100, .umask = 022};

// TU-91-66
TEST(NamespaceEditorTest, CreatesAFileThatInheritsTheDefaultAcl) {
  // Given
  Namespaces ns;
  ASSERT_TRUE(set_root_default(ns, default_acl(true)));

  // When
  const Ino ino = created_ino(ns.editor.create(kRootIno, "new", kOpenOwner));

  // Then
  const std::optional<std::vector<std::byte>> access = acl_of(ns.node(ino), kAccessAclName);
  ASSERT_TRUE(access.has_value());
  EXPECT_EQ(ns.node(ino)->attr().mode & 0777U, 0664U);
}

// TU-91-67
TEST(NamespaceEditorTest, MakesADirectoryThatInheritsBothAcls) {
  // Given
  Namespaces ns;
  ASSERT_TRUE(set_root_default(ns, default_acl(true)));

  // When
  const Ino ino = created_ino(ns.editor.make_directory(kRootIno, "dir2", kOpenOwner));

  // Then
  EXPECT_TRUE(acl_of(ns.node(ino), kAccessAclName).has_value());
  EXPECT_EQ(acl_of(ns.node(ino), kDefaultAclName), encode_acl(default_acl(true)));
}

// TU-91-68
TEST(NamespaceEditorTest, AppliesTheUmaskWithoutADefaultAcl) {
  // Given
  Namespaces ns;

  // When
  const Ino ino = created_ino(ns.editor.create(kRootIno, "new", kOpenOwner));

  // Then
  EXPECT_EQ(ns.node(ino)->attr().mode & 0777U, 0644U);
  EXPECT_FALSE(acl_of(ns.node(ino), kAccessAclName).has_value());
}

// TU-91-69
TEST(NamespaceEditorTest, MakesASymlinkWithoutAnAcl) {
  // Given
  Namespaces ns;
  ASSERT_TRUE(set_root_default(ns, default_acl(true)));

  // When
  const Ino ino = created_ino(ns.editor.make_symlink(kRootIno, "link", "a/b", kOpenOwner));

  // Then
  EXPECT_FALSE(acl_of(ns.node(ino), kAccessAclName).has_value());
}

// TU-91-70
TEST(NamespaceEditorTest, KeepsOnlyThePermissionBitsOfAnInheritedBaseAcl) {
  // Given
  Namespaces ns;
  ASSERT_TRUE(set_root_default(ns, default_acl(false)));
  constexpr NewOwner kNoUmask{.mode = 0666, .uid = 1000, .gid = 100, .umask = 0};

  // When
  const Ino ino = created_ino(ns.editor.create(kRootIno, "new", kNoUmask));

  // Then
  EXPECT_FALSE(acl_of(ns.node(ino), kAccessAclName).has_value());
  EXPECT_EQ(ns.node(ino)->attr().mode & 0777U, 0644U);
}

// TU-91-71
TEST(NamespaceEditorTest, RefusesToCreateUnderAnInvalidDefaultAcl) {
  // Given
  Namespaces ns;
  Logger logger;
  XattrEditor xattrs(ns.harness->source, ns.harness->writer, ns.harness->space, logger);
  const std::vector<std::byte> invalid(3);
  const Result<void> set = xattrs.set(kRootIno, kDefaultAclName, invalid, XattrSetMode::kAny);
  ASSERT_EQ(set.error_if_failed(), nullptr);

  // When
  const Result<InodeAttr> created = ns.editor.create(kRootIno, "new", kOpenOwner);

  // Then
  const Error* error = created.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-91-72
TEST(NamespaceEditorTest, RecordsTheEntryAndTheNodesOfANewSymbolicLink) {
  Namespaces ns;
  fixture::RecordingJournalSink journal;
  ns.editor.set_journal(&journal);

  const Ino ino = created_ino(ns.editor.make_symlink(kRootIno, "link", "../a/b", kOwner));

  const std::vector<NamespaceRecord> records = journal.of<NamespaceRecord>();
  ASSERT_EQ(records.size(), 1U);
  ASSERT_EQ(records[0].entries.size(), 1U);
  EXPECT_EQ(records[0].entries[0].directory, kRootIno);
  EXPECT_EQ(records[0].entries[0].name, "link");
  ASSERT_TRUE(records[0].entries[0].entry.has_value());
  EXPECT_EQ(records[0].entries[0].entry->ino, ino);
  ASSERT_EQ(records[0].nodes.size(), 2U);
  const auto link = std::ranges::find(records[0].nodes, ino, &NodeValue::ino);
  ASSERT_NE(link, records[0].nodes.end());
  EXPECT_EQ(link->symlink_target, "../a/b");
  EXPECT_EQ(link->unique_id, ino - 2);
  EXPECT_EQ(link->mode, ns.node(ino)->attr().mode);
  EXPECT_TRUE(records[0].removed.empty());
}

// TU-91-73
TEST(NamespaceEditorTest, RecordsTheRemovedNodeOnceWhenUnlinking) {
  Namespaces ns;
  fixture::RecordingJournalSink journal;
  ns.editor.set_journal(&journal);
  ns.harness->dirty.set_journal(&journal);

  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  const std::vector<ChangeRecord> records = journal.records();
  ASSERT_EQ(records.size(), 1U);
  const auto* record = std::get_if<NamespaceRecord>(records.data());
  ASSERT_NE(record, nullptr);
  ASSERT_EQ(record->entries.size(), 1U);
  EXPECT_FALSE(record->entries[0].entry.has_value());
  EXPECT_EQ(record->removed, std::vector<Ino>{kFileIno});
  ASSERT_EQ(record->nodes.size(), 1U);
  EXPECT_EQ(record->nodes[0].ino, kRootIno);
}

// TU-91-74
TEST(NamespaceEditorTest, RecordsNothingForARefusedChange) {
  Namespaces ns;
  fixture::RecordingJournalSink journal;
  ns.editor.set_journal(&journal);

  EXPECT_FALSE(succeeded(ns.editor.unlink(kRootIno, "missing")));

  EXPECT_TRUE(journal.records().empty());
}

// `ns` で記録した名前空間の変更のレコード
NamespaceRecord only_record(const fixture::RecordingJournalSink& journal) {
  const std::vector<NamespaceRecord> records = journal.of<NamespaceRecord>();
  return records.empty() ? NamespaceRecord{} : records.back();
}

// TU-91-75
TEST(NamespaceEditorTest, ReplaysARecordedSymbolicLink) {
  Namespaces recorded;
  fixture::RecordingJournalSink journal;
  recorded.editor.set_journal(&journal);
  const Ino ino = created_ino(recorded.editor.make_symlink(kRootIno, "link", "../a/b", kOwner));
  Namespaces replayed;

  ASSERT_TRUE(succeeded(replayed.editor.replay(only_record(journal))));

  ASSERT_TRUE(replayed.entry(kRootIno, "link").has_value());
  EXPECT_EQ(replayed.entry(kRootIno, "link")->ino, ino);
  const Result<std::string_view> target = replayed.harness->fs.readlink(replayed.snapshot(), ino);
  ASSERT_NE(target.value_or_null(), nullptr);
  EXPECT_EQ(*target.value_or_null(), "../a/b");
  EXPECT_EQ(replayed.node(ino)->attr().mode, recorded.node(ino)->attr().mode);
  EXPECT_EQ(replayed.node(kRootIno)->attr().times.modify,
            recorded.node(kRootIno)->attr().times.modify);
  EXPECT_EQ(replayed.changes().size(), 1U);
}

// TU-91-76
TEST(NamespaceEditorTest, ReplaysTheSameRecordTwiceWithTheSameResult) {
  Namespaces recorded;
  fixture::RecordingJournalSink journal;
  recorded.editor.set_journal(&journal);
  const Ino ino = created_ino(recorded.editor.make_directory(kRootIno, "sub", kOwner));
  Namespaces replayed;
  ASSERT_TRUE(succeeded(replayed.editor.replay(only_record(journal))));
  const std::uint32_t links = replayed.node(kRootIno)->attr().link_count;

  ASSERT_TRUE(succeeded(replayed.editor.replay(only_record(journal))));

  EXPECT_EQ(replayed.node(kRootIno)->attr().link_count, links);
  EXPECT_EQ(replayed.entry(kRootIno, "sub")->ino, ino);
  EXPECT_EQ(replayed.node(kRootIno)->children().size(), recorded.node(kRootIno)->children().size());
}

// TU-91-77
TEST(NamespaceEditorTest, ReplaysARecordedUnlink) {
  Namespaces recorded;
  fixture::RecordingJournalSink journal;
  recorded.editor.set_journal(&journal);
  ASSERT_TRUE(succeeded(recorded.editor.unlink(kRootIno, "file")));
  Namespaces replayed;

  ASSERT_TRUE(succeeded(replayed.editor.replay(only_record(journal))));

  EXPECT_FALSE(replayed.entry(kRootIno, "file").has_value());
  EXPECT_EQ(replayed.node(kFileIno), nullptr);
}

// TU-91-78
TEST(NamespaceEditorTest, RefusesAnEntryInAMissingDirectory) {
  Namespaces ns;
  NamespaceRecord record;
  record.entries.push_back(EntryValue{.directory = 999, .name = "x", .entry = std::nullopt});

  EXPECT_EQ(code_of(ns.editor.replay(record)), ErrorCode::kNotFound);
}

// TU-91-79
TEST(NamespaceEditorTest, RefusesAnEntryToAMissingNode) {
  Namespaces ns;
  NamespaceRecord record;
  record.entries.push_back(EntryValue{
      .directory = kRootIno,
      .name = "x",
      .entry = DirEntry{
          .name = "x", .ino = 999, .kind = FileKind::kRegular, .hidden = false, .unique_id = 997}});

  EXPECT_EQ(code_of(ns.editor.replay(record)), ErrorCode::kNotFound);
  EXPECT_FALSE(ns.entry(kRootIno, "x").has_value());
}

// TU-91-80
TEST(NamespaceEditorTest, ReplaysTheRemovalOfAnAbsentName) {
  Namespaces ns;
  NamespaceRecord record;
  record.entries.push_back(EntryValue{.directory = kRootIno, .name = "x", .entry = std::nullopt});
  record.removed.push_back(999);

  EXPECT_TRUE(succeeded(ns.editor.replay(record)));
}

// TU-91-81
TEST(NamespaceEditorTest, ReplaysAHardLinkKeepingTheContent) {
  Namespaces recorded;
  fixture::RecordingJournalSink journal;
  recorded.editor.set_journal(&journal);
  ASSERT_TRUE(succeeded(recorded.editor.link(kFileIno, kRootIno, "hard")));
  Namespaces replayed;
  const std::uint64_t size = replayed.node(kFileIno)->attr().size;

  ASSERT_TRUE(succeeded(replayed.editor.replay(only_record(journal))));

  EXPECT_EQ(replayed.node(kFileIno)->attr().link_count, 2U);
  EXPECT_EQ(replayed.node(kFileIno)->attr().size, size);
  EXPECT_EQ(replayed.entry(kRootIno, "hard")->ino, kFileIno);
}

// TU-91-82
TEST(NamespaceEditorTest, RecordsAnOpenUnlinkedFileAsRemoved) {
  Namespaces ns;
  fixture::RecordingJournalSink journal;
  ns.editor.set_journal(&journal);
  ASSERT_TRUE(succeeded(ns.editor.open(kFileIno)));

  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  EXPECT_EQ(only_record(journal).removed, std::vector<Ino>{kFileIno});
}

// TU-91-83
TEST(NamespaceEditorTest, ReplaysAnOpenUnlinkedFileAsRemoved) {
  Namespaces recorded;
  fixture::RecordingJournalSink journal;
  recorded.editor.set_journal(&journal);
  ASSERT_TRUE(succeeded(recorded.editor.open(kFileIno)));
  ASSERT_TRUE(succeeded(recorded.editor.unlink(kRootIno, "file")));
  Namespaces replayed;

  ASSERT_TRUE(succeeded(replayed.editor.replay(only_record(journal))));

  EXPECT_EQ(replayed.node(kFileIno), nullptr);
  EXPECT_NE(recorded.node(kFileIno), nullptr);
}

// TU-91-84
TEST(NamespaceEditorTest, ReplaysANewNodeWhoseAttributesAreOnlyInTheIcb) {
  Namespaces ns;
  NodeValue value;
  value.ino = 500;
  value.kind = FileKind::kRegular;
  value.unique_id = 498;
  value.link_count = 1;
  value.spaces.icb = {std::byte{1}, std::byte{2}};
  NamespaceRecord record;
  record.nodes.push_back(value);
  record.entries.push_back(EntryValue{.directory = kRootIno,
                                      .name = "icb",
                                      .entry = DirEntry{.name = "icb",
                                                        .ino = 500,
                                                        .kind = FileKind::kRegular,
                                                        .hidden = false,
                                                        .unique_id = 498}});

  ASSERT_TRUE(succeeded(ns.editor.replay(record)));

  ASSERT_NE(ns.node(500), nullptr);
  ASSERT_NE(ns.node(500)->xattr_spaces(), nullptr);
  EXPECT_EQ(ns.node(500)->xattr_spaces()->icb, value.spaces.icb);
}

// TU-91-85
TEST(NamespaceEditorTest, RefusesAnEntryInAFile) {
  Namespaces ns;
  NamespaceRecord record;
  record.entries.push_back(EntryValue{.directory = kFileIno, .name = "x", .entry = std::nullopt});

  EXPECT_EQ(code_of(ns.editor.replay(record)), ErrorCode::kNotFound);
}

// TU-91-86
TEST(NamespaceEditorTest, ReplaysANewNodeWithEmbeddedAttributes) {
  Namespaces ns;
  NodeValue value;
  value.ino = 501;
  value.kind = FileKind::kRegular;
  value.unique_id = 499;
  value.link_count = 1;
  value.spaces.embedded = {std::byte{3}};
  NamespaceRecord record;
  record.nodes.push_back(value);

  ASSERT_TRUE(succeeded(ns.editor.replay(record)));

  ASSERT_NE(ns.node(501), nullptr);
  ASSERT_NE(ns.node(501)->xattr_spaces(), nullptr);
  EXPECT_EQ(ns.node(501)->xattr_spaces()->embedded, value.spaces.embedded);
}

// 使える空きも、Metadata Partition の空きも無い状態。
struct Full : fixture::Spaced {
  Full() : Spaced(0, 0) {}

  // 記録していない編集が無い。
  [[nodiscard]] bool is_untouched() const {
    const EditGuard edits = harness->writer.hold_edits();
    return harness->writer.unrecorded_inos(edits).empty() &&
           harness->writer.pending_changes(edits).empty();
  }
};

// TU-91-87
TEST(NamespaceEditorTest, RefusesToCreateAFileWithoutSpace) {
  const Full full;

  const Result<InodeAttr> refused = full.names->create(kRootIno, "new", kOwner);

  EXPECT_EQ(code_of(refused), ErrorCode::kNoSpace);
  EXPECT_TRUE(full.is_untouched());
}

// TU-91-88
TEST(NamespaceEditorTest, RefusesToMakeADirectoryWithoutSpace) {
  const Full full;

  const Result<InodeAttr> refused = full.names->make_directory(kRootIno, "new", kOwner);

  EXPECT_EQ(code_of(refused), ErrorCode::kNoSpace);
  EXPECT_TRUE(full.is_untouched());
}

// TU-91-89
TEST(NamespaceEditorTest, RefusesToMakeASymlinkWithoutSpace) {
  const Full full;

  const Result<InodeAttr> refused = full.names->make_symlink(kRootIno, "new", "target", kOwner);

  EXPECT_EQ(code_of(refused), ErrorCode::kNoSpace);
  EXPECT_TRUE(full.is_untouched());
}

// TU-91-90
TEST(NamespaceEditorTest, RefusesToLinkWithoutSpace) {
  const Full full;

  const Result<InodeAttr> refused = full.names->link(kFileIno, kRootIno, "new");

  EXPECT_EQ(code_of(refused), ErrorCode::kNoSpace);
  EXPECT_TRUE(full.is_untouched());
}

// TU-91-91
TEST(NamespaceEditorTest, RenamesWithoutSpace) {
  const Full full;

  EXPECT_TRUE(succeeded(
      full.names->rename(kRootIno, "file", kRootIno, "a longer name", RenameMode::kReplace)));
}

// TU-91-92
TEST(NamespaceEditorTest, UnlinksWithoutSpace) {
  const Full full;

  EXPECT_TRUE(succeeded(full.names->unlink(kRootIno, "file")));
}

// 空きを決めた、100 文字の名前が `count` 個あるディレクトリ "list" と、空のディレクトリ "empty"。
struct Listed : fixture::Spaced {
  Listed(int count, std::uint64_t free, std::uint64_t metadata) : Spaced(300) {
    EXPECT_TRUE(succeeded(names->make_directory(kRootIno, "list", kOwner)));
    for (int index = 0; index < count; ++index) {
      EXPECT_TRUE(succeeded(names->link(kFileIno, find("list"), name_of(index))));
    }
    EXPECT_TRUE(succeeded(names->make_directory(find("list"), "empty", kOwner)));
    EXPECT_TRUE(flushed());
    EXPECT_TRUE(reopened_with(free, metadata));
    list = find("list");
    names->set_journal(&journal);
  }

  [[nodiscard]] static std::string name_of(int index) {
    return std::to_string(1000 + index) + std::string(96, 'x');
  }

  // 何も変わらず、変更のログにも書いていない。
  [[nodiscard]] bool is_untouched() const {
    const EditGuard edits = harness->writer.hold_edits();
    return harness->writer.unrecorded_inos(edits).empty() &&
           harness->writer.pending_changes(edits).empty() && journal.records().empty();
  }

  Ino list = 0;
  fixture::RecordingJournalSink journal;
};

// TU-91-93
TEST(NamespaceEditorTest, RefusesToUnlinkWhenTheListCannotBeRecorded) {
  const Listed listed(50, 0, 0);

  const Result<void> removed = listed.names->unlink(listed.list, Listed::name_of(0));

  EXPECT_EQ(code_of(removed), ErrorCode::kNoSpace);
  EXPECT_TRUE(listed.is_untouched());
}

// TU-91-94
TEST(NamespaceEditorTest, RefusesToRemoveADirectoryWhenTheListCannotBeRecorded) {
  const Listed listed(50, 0, 0);

  const Result<void> removed = listed.names->remove_directory(listed.list, "empty");

  EXPECT_EQ(code_of(removed), ErrorCode::kNoSpace);
  EXPECT_TRUE(listed.is_untouched());
}

// TU-91-95
TEST(NamespaceEditorTest, RefusesToRenameWhenTheListCannotBeRecorded) {
  const Listed listed(50, 0, 0);

  const Result<void> renamed = listed.names->rename(listed.list, Listed::name_of(0), listed.list,
                                                    "new", RenameMode::kReplace);

  EXPECT_EQ(code_of(renamed), ErrorCode::kNoSpace);
  EXPECT_TRUE(listed.is_untouched());
}

// TU-91-96
TEST(NamespaceEditorTest, RefusesToCreateWhenTheListCannotBeRecorded) {
  const Listed listed(600, 0, 1);

  const Result<InodeAttr> created = listed.names->create(listed.list, "new", kOwner);

  EXPECT_EQ(code_of(created), ErrorCode::kNoSpace);
  EXPECT_TRUE(listed.is_untouched());
}

// TU-91-97
TEST(NamespaceEditorTest, RefusesToLinkWhenTheListCannotBeRecorded) {
  const Listed listed(600, 0, 1);

  const Result<InodeAttr> linked = listed.names->link(kFileIno, listed.list, "new");

  EXPECT_EQ(code_of(linked), ErrorCode::kNoSpace);
  EXPECT_TRUE(listed.is_untouched());
}

// TU-91-98
TEST(NamespaceEditorTest, UnlinksWithoutSpaceWhenTheListFitsInTheFileEntry) {
  const Listed listed(3, 0, 0);

  EXPECT_TRUE(succeeded(listed.names->unlink(listed.list, Listed::name_of(0))));
}

// `edit` のレコードを、使える空きの無いディスクに戻す。
template <typename Edit>
NamespaceRecord recorded_by(Edit edit) {
  const fixture::Spaced spaced(20);
  fixture::RecordingJournalSink journal;
  spaced.names->set_journal(&journal);
  EXPECT_TRUE(edit(*spaced.names));
  const std::vector<NamespaceRecord> records = journal.of<NamespaceRecord>();
  return records.empty() ? NamespaceRecord{} : records.front();
}

bool creates_a_file(NamespaceEditor& names) {
  return succeeded(names.create(kRootIno, "new", kOwner));
}

bool unlinks_the_file(NamespaceEditor& names) { return succeeded(names.unlink(kRootIno, "file")); }

// TU-91-99
TEST(NamespaceEditorTest, RefusesToReplayANewFileWithoutSpace) {
  const Full full;

  const Result<void> replayed = full.names->replay(recorded_by(creates_a_file));

  EXPECT_EQ(code_of(replayed), ErrorCode::kNoSpace);
  EXPECT_TRUE(full.is_untouched());
}

// TU-91-100
TEST(NamespaceEditorTest, ReplaysARemovalWithoutSpace) {
  const Full full;

  EXPECT_TRUE(succeeded(full.names->replay(recorded_by(unlinks_the_file))));
  EXPECT_EQ(full.find("file"), 0U);
}

// TU-91-101
TEST(NamespaceEditorTest, RefusesToReplayARemovalThatCannotBeRecorded) {
  // Given
  const Listed listed(50, 0, 0);
  NamespaceRecord record;
  record.entries.push_back(
      EntryValue{.directory = listed.list, .name = Listed::name_of(0), .entry = std::nullopt});

  // When
  const Result<void> replayed = listed.names->replay(record);

  // Then
  EXPECT_EQ(code_of(replayed), ErrorCode::kNoSpace);
  EXPECT_TRUE(listed.is_untouched());
}

// TU-91-102
TEST(NamespaceEditorTest, ReplaysARenameWithoutSpace) {
  const Full full;
  const NamespaceRecord record{
      .entries = {EntryValue{.directory = kRootIno, .name = "file", .entry = std::nullopt},
                  EntryValue{.directory = kRootIno,
                             .name = "renamed",
                             .entry = DirEntry{.name = "renamed", .ino = kFileIno}}},
      .nodes = {},
      .removed = {}};

  EXPECT_TRUE(succeeded(full.names->replay(record)));
  EXPECT_EQ(full.find("renamed"), kFileIno);
}

// TU-91-103
TEST(NamespaceEditorTest, ReplaysANameInADirectoryMadeByTheSameRecord) {
  // Given
  const fixture::Spaced spaced(100);
  NodeValue directory;
  directory.ino = 5000;
  directory.kind = FileKind::kDirectory;
  directory.unique_id = 5000;
  directory.link_count = 1;
  const NamespaceRecord record{
      .entries = {EntryValue{.directory = kRootIno,
                             .name = "made",
                             .entry = DirEntry{.name = "made",
                                               .ino = directory.ino,
                                               .kind = FileKind::kDirectory}},
                  EntryValue{.directory = directory.ino,
                             .name = "inside",
                             .entry = DirEntry{.name = "inside", .ino = kFileIno}}},
      .nodes = {directory},
      .removed = {}};

  // When
  ASSERT_TRUE(succeeded(spaced.names->replay(record)));

  // Then
  const Snapshot after = spaced.harness->source.acquire();
  ASSERT_NE(after.node(directory.ino), nullptr);
  ASSERT_EQ(after.node(directory.ino)->children().size(), 1U);
  EXPECT_EQ(after.node(directory.ino)->children().front().name, "inside");
}

// TU-91-104
TEST(NamespaceEditorTest, ReplaysANameThatIsAlreadyThereWithoutSpace) {
  const Full full;
  const NamespaceRecord record{
      .entries = {EntryValue{.directory = kRootIno,
                             .name = "file",
                             .entry = DirEntry{.name = "file", .ino = kFileIno}}},
      .nodes = {},
      .removed = {}};

  EXPECT_TRUE(succeeded(full.names->replay(record)));
  EXPECT_EQ(full.find("file"), kFileIno);
}

// TU-91-105
TEST(NamespaceEditorTest, MakesAnEmptyRegularFile) {
  Namespaces ns;

  const Result<InodeAttr> made = ns.editor.make_file(kRootIno, "new", kOwner);

  ASSERT_NE(made.value_or_null(), nullptr);
  const std::optional<InodeAttr> attr = ns.lookup(kRootIno, "new");
  ASSERT_TRUE(attr.has_value());
  EXPECT_EQ(attr->kind, FileKind::kRegular);
  EXPECT_EQ(attr->size, 0U);
  EXPECT_EQ(attr->link_count, 1U);
}

// TU-91-106
TEST(NamespaceEditorTest, AppliesTheUmaskToAMadeFile) {
  Namespaces ns;

  const Ino ino = created_ino(ns.editor.make_file(kRootIno, "new", kOpenOwner));

  ASSERT_NE(ns.node(ino), nullptr);
  EXPECT_EQ(ns.node(ino)->attr().mode & 0777U, 0644U);
}

// TU-91-107
TEST(NamespaceEditorTest, MakesAFileThatInheritsTheDefaultAcl) {
  // Given
  Namespaces ns;
  ASSERT_TRUE(set_root_default(ns, default_acl(true)));

  // When
  const Ino ino = created_ino(ns.editor.make_file(kRootIno, "new", kOpenOwner));

  // Then
  EXPECT_TRUE(acl_of(ns.node(ino), kAccessAclName).has_value());
}

// TU-91-108
TEST(NamespaceEditorTest, RefusesToMakeAFileOverAnExistingName) {
  Namespaces ns;

  EXPECT_EQ(code_of(ns.editor.make_file(kRootIno, "file", kOwner)), ErrorCode::kExists);
}

// TU-91-109
TEST(NamespaceEditorTest, DropsAMadeFileThatWasNeverOpenedWhenUnlinking) {
  // Given
  Namespaces ns;
  const Ino ino = created_ino(ns.editor.make_file(kRootIno, "new", kOwner));
  ASSERT_NE(ns.node(ino), nullptr);

  // When
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "new")));

  // Then
  EXPECT_EQ(ns.node(ino), nullptr);
}

// TU-91-110
TEST(NamespaceEditorTest, DropsAMadeFileAtTheLastRelease) {
  // Given
  Namespaces ns;
  const Ino ino = created_ino(ns.editor.make_file(kRootIno, "new", kOwner));
  ASSERT_TRUE(succeeded(ns.editor.open(ino)));
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "new")));
  ASSERT_NE(ns.node(ino), nullptr);

  // When
  const bool removed = ns.editor.release(ino);

  // Then
  EXPECT_TRUE(removed);
  EXPECT_EQ(ns.node(ino), nullptr);
}

// TU-91-111
TEST(NamespaceEditorTest, LooksUpTheNewParentOfAMovedDirectory) {
  // Given
  Namespaces ns;
  const Ino a = created_ino(ns.editor.make_directory(kRootIno, "a", kOwner));
  const Ino b = created_ino(ns.editor.make_directory(kRootIno, "b", kOwner));
  const Ino c = created_ino(ns.editor.make_directory(a, "c", kOwner));

  // When
  ASSERT_TRUE(succeeded(ns.editor.rename(a, "c", b, "c", RenameMode::kReplace)));

  // Then
  const std::optional<InodeAttr> parent = ns.lookup(c, "..");
  ASSERT_TRUE(parent.has_value());
  EXPECT_EQ(parent->ino, b);
}

// TU-91-112
TEST(NamespaceEditorTest, LooksUpTheNewParentAfterReplayingAMove) {
  // Given
  Namespaces recorded;
  Namespaces replayed;
  const Ino a = created_ino(recorded.editor.make_directory(kRootIno, "a", kOwner));
  const Ino b = created_ino(recorded.editor.make_directory(kRootIno, "b", kOwner));
  const Ino c = created_ino(recorded.editor.make_directory(a, "c", kOwner));
  ASSERT_EQ(created_ino(replayed.editor.make_directory(kRootIno, "a", kOwner)), a);
  ASSERT_EQ(created_ino(replayed.editor.make_directory(kRootIno, "b", kOwner)), b);
  ASSERT_EQ(created_ino(replayed.editor.make_directory(a, "c", kOwner)), c);
  fixture::RecordingJournalSink journal;
  recorded.editor.set_journal(&journal);
  ASSERT_TRUE(succeeded(recorded.editor.rename(a, "c", b, "c", RenameMode::kReplace)));

  // When
  ASSERT_TRUE(succeeded(replayed.editor.replay(only_record(journal))));

  // Then
  const std::optional<InodeAttr> parent = replayed.lookup(c, "..");
  ASSERT_TRUE(parent.has_value());
  EXPECT_EQ(parent->ino, b);
}

// TU-91-113
TEST(NamespaceEditorTest, LooksUpAnOpenFileItselfAfterUnlinking) {
  // Given
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.open(kFileIno)));
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  // When
  const std::optional<InodeAttr> self = ns.lookup(kFileIno, ".");

  // Then
  ASSERT_TRUE(self.has_value());
  EXPECT_EQ(self->ino, kFileIno);
}

// TU-91-114
TEST(NamespaceEditorTest, FindsNoUnlinkedFileAfterTheLastRelease) {
  // Given
  Namespaces ns;
  ASSERT_TRUE(succeeded(ns.editor.open(kFileIno)));
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));
  ASSERT_TRUE(ns.editor.release(kFileIno));

  // When
  const Result<InodeAttr> self = ns.harness->fs.lookup(ns.snapshot(), kFileIno, ".");

  // Then
  EXPECT_EQ(code_of(self), ErrorCode::kNotFound);
}

// TU-91-115
TEST(NamespaceEditorTest, KeepsAFileHiddenWhenItMoves) {
  // Given
  Namespaces ns;
  fixture::hide_file(*ns.harness);

  // When
  ASSERT_TRUE(
      succeeded(ns.editor.rename(kRootIno, "file", kDirIno, "moved", RenameMode::kReplace)));

  // Then
  EXPECT_TRUE(ns.node(kFileIno)->attr().is_hidden);
}

// TU-91-116
TEST(NamespaceEditorTest, KeepsAFileHiddenWhenReplayingAMove) {
  // Given
  Namespaces recorded;
  Namespaces replayed;
  fixture::hide_file(*recorded.harness);
  fixture::hide_file(*replayed.harness);
  fixture::RecordingJournalSink journal;
  recorded.editor.set_journal(&journal);
  ASSERT_TRUE(
      succeeded(recorded.editor.rename(kRootIno, "file", kDirIno, "moved", RenameMode::kReplace)));

  // When
  ASSERT_TRUE(succeeded(replayed.editor.replay(only_record(journal))));

  // Then
  EXPECT_TRUE(replayed.node(kFileIno)->attr().is_hidden);
}

// TU-91-117
TEST(NamespaceEditorTest, CreatesAFileThatIsNotHidden) {
  // Given
  Namespaces ns;

  // When
  const Ino ino = created_ino(ns.editor.create(kRootIno, "new", kOwner));

  // Then
  ASSERT_NE(ns.node(ino), nullptr);
  EXPECT_FALSE(ns.node(ino)->attr().is_hidden);
}

}  // namespace
}  // namespace rurifs
