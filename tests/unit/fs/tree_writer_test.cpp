#include "rurifs/fs/tree_writer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/block/read_order.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/xattr_space.hpp"
#include "support/fixture/failing_reads.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

template <typename T>
bool succeeded(const Result<T>& result) {
  return result.error_if_failed() == nullptr;
}

using fixture::MountedVolume;
using fixture::WritableVolume;

constexpr std::uint8_t kWrite12 = 0xAA;
constexpr Ino kFileIno = fixture::kFileUniqueId + 2;
constexpr Ino kDirIno = fixture::kDirUniqueId + 2;

// フォーマットして木を置いたボリュームと、その書き手。
struct Mounted {
  explicit Mounted(WritableVolume& target, MountedVolume mounted,
                   std::uint64_t next_unique_id = fixture::kNextUniqueId)
      : volume(target),
        source(std::make_shared<const MetadataTree>(std::move(mounted.tree))),
        committer(*commit_targets_of(mounted.layout, fixture::kDataStartBlock),
                  std::move(*mounted.free_space), target.logger(), DataWriteMode::kVerified, 0),
        writer(source, committer, target.lock(), next_unique_id) {}

  // 次のバージョンを公開する。
  void publish(const MetadataTree& next) {
    const EditGuard edits = writer.hold_edits();
    const std::vector<Ino> changed = differing_inos(next);
    writer.add_abandoned(edits, next, changed);
    source.publish(std::make_shared<const MetadataTree>(next));
  }

  // 公開済みのバージョンのうち、違うものをすべて選ぶ。
  [[nodiscard]] Recording begin_all() {
    const EditGuard edits = writer.hold_edits();
    std::vector<std::uint64_t> sequences;
    for (const NamespaceChange& change : writer.pending_changes(edits)) {
      sequences.push_back(change.sequence);
    }
    return writer.begin_record(edits, writer.unrecorded_inos(edits), sequences);
  }

  // アンマウントのときと同じく LVID を Close にする。
  [[nodiscard]] Result<void> close_integrity() {
    DeviceSession session = volume.lock().begin_session("close-integrity");
    return committer.close_integrity(session);
  }

  // 自分の Turn を取って記録する。
  [[nodiscard]] Result<void> record(const Recording& recording) {
    std::optional<Result<RecordOutcome>> recorded;
    {
      ReadOrder::Turn turn = order.begin();
      recorded.emplace(writer.record(recording, turn));
    }
    const EditGuard edits = writer.hold_edits();
    writer.end_record(edits, recording, recorded->value_or_null());
    const Error* error = recorded->error_if_failed();
    if (error != nullptr) {
      return *error;
    }
    return {};
  }

  // 次のバージョンを公開して、すべて記録する。
  [[nodiscard]] Result<void> commit(const MetadataTree& next) {
    publish(next);
    return record(begin_all());
  }

  // 選んだものだけを記録する。
  [[nodiscard]] Result<void> commit_only(const std::vector<Ino>& selected) {
    Recording recording;
    {
      const EditGuard edits = writer.hold_edits();
      recording = writer.begin_record(edits, selected, {});
    }
    return record(recording);
  }

 private:
  // 今のバージョンと `next` でノードが違う inode 番号。
  [[nodiscard]] std::vector<Ino> differing_inos(const MetadataTree& next) const {
    const Snapshot current = source.acquire();
    std::vector<Ino> inos = next.inodes();
    std::erase_if(inos, [&current, &next](Ino ino) { return current.node(ino) == next.node(ino); });
    return inos;
  }

 public:
  WritableVolume& volume;
  SnapshotSource source;
  MetadataCommitter committer;
  TreeWriter writer;
  ReadOrder order;
};

// `ino` のノードだけを、内容が同じ別のノードに差し替えた木。
MetadataTree with_replaced_node(const Snapshot& snapshot, const MetadataTree& tree, Ino ino) {
  const std::array<std::shared_ptr<const Node>, 1> replaced{
      std::make_shared<const Node>(*snapshot.node(ino))};
  return tree.with_nodes(replaced);
}

// `ino` のノードを除いた木。
MetadataTree without_node(const MetadataTree& tree, Ino ino) {
  MetadataTree::NodeMap nodes;
  for (const Ino kept : tree.inodes()) {
    if (kept != ino) {
      nodes.emplace(kept, tree.shared_node(kept));
    }
  }
  return MetadataTree{std::move(nodes), tree.shared_node(kRootIno)};
}

LogicalBlockAddress metadata_block_of(std::uint32_t block) {
  return LogicalBlockAddress{.logical_block_number = block,
                             .partition_reference_number = fixture::kMetadataReference};
}

using fixture::prepared;

// TU-84-01
TEST(TreeWriterTest, ReadsTheFileEntryOfAChangedEmbeddedFile) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const MetadataTree with_dir = with_replaced_node(mounted.source.acquire(), original, kDirIno);
  const MetadataTree next = with_replaced_node(mounted.source.acquire(), with_dir, kFileIno);
  fixture::fail_reads_of(volume.device(), fixture::kMetadataLba + fixture::kFileBlock, 1);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
}

// TU-84-02
TEST(TreeWriterTest, KeepsThePublishedVersionAfterRecordingIt) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const MetadataTree next = with_replaced_node(mounted.source.acquire(), original, kDirIno);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Snapshot published = mounted.source.acquire();
  EXPECT_EQ(published.node(kDirIno), next.node(kDirIno));
  EXPECT_EQ(published.node(kDirIno)->icb(), metadata_block_of(fixture::kDirBlock));
}

// TU-84-03
TEST(TreeWriterTest, DoesNotRewriteADirectoryWhoseNodeIsUnchanged) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const MetadataTree next = with_replaced_node(mounted.source.acquire(), original, kDirIno);
  fixture::fail_reads_of(volume.device(), fixture::kMetadataLba + fixture::kRootBlock, 1);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  EXPECT_EQ(committed.error_if_failed(), nullptr);
}

// TU-84-04
TEST(TreeWriterTest, RecordsTheNumberOfFilesAndDirectories) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before), fixture::kNextUniqueId + 5);

  // When
  const Result<void> committed = mounted.commit(original);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  ASSERT_TRUE(succeeded(mounted.close_integrity()));
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->file_count, 2U);
  EXPECT_EQ(after->layout.integrity->directory_count, 2U);
  EXPECT_EQ(after->layout.integrity->next_unique_id, fixture::kNextUniqueId + 5);
}

// TU-84-05
TEST(TreeWriterTest, KeepsTheEditUnrecordedWhenRecordingFails) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const Snapshot original = mounted.source.acquire();
  volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = fixture::kIntegrityLba,
                    .skip_count = 0,
                    .fire_count = 2,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});

  // When
  const Result<void> committed =
      mounted.commit(with_replaced_node(original, *original.version(), kDirIno));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
  const EditGuard edits = mounted.writer.hold_edits();
  EXPECT_FALSE(mounted.writer.unrecorded_inos(edits).empty());
}

// TU-84-06
TEST(TreeWriterTest, RecordsTheChildrenOfAReplacedDirectory) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const Node& old_root = *before->tree.root();
  std::vector<DirEntry> children;
  for (const DirEntry& entry : old_root.children()) {
    if (entry.ino != kFileIno) {
      children.push_back(entry);
    }
  }
  auto root = std::make_shared<const Node>(old_root.attr(), std::move(children), old_root.content(),
                                           old_root.covered_length(), old_root.has_named_streams(),
                                           nullptr, old_root.icb());
  const std::array<std::shared_ptr<const Node>, 1> replaced{std::move(root)};
  const MetadataTree next = before->tree.with_nodes(replaced);
  Mounted mounted(volume, std::move(*before));

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 1U);
}

// TU-84-07
TEST(TreeWriterTest, RecordsTheUniqueIdOfTheParentInANestedDirectory) {
  // Given
  WritableVolume volume;
  ASSERT_TRUE(volume.format());
  ASSERT_TRUE(volume.populate());
  ASSERT_TRUE(volume.add_subdirectory());
  std::optional<MountedVolume> before = volume.mount();
  ASSERT_TRUE(before.has_value());
  ASSERT_EQ(before->failures, 0U);
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before), fixture::kNextUniqueId + 1);
  const MetadataTree next =
      with_replaced_node(mounted.source.acquire(), original, fixture::kNextUniqueId + 2);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const Node* sub = mounted.source.acquire().node(fixture::kNextUniqueId + 2);
  ASSERT_NE(sub, nullptr);
  constexpr std::size_t kContentOffset = 216;
  constexpr std::size_t kUniqueIdOffset = 32;
  const std::vector<std::byte> block =
      volume.read_lba(fixture::kMetadataLba + sub->icb().logical_block_number);
  std::uint32_t parent_unique_id = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    parent_unique_id |=
        std::to_integer<std::uint32_t>(block[kContentOffset + kUniqueIdOffset + index])
        << (8 * index);
  }
  EXPECT_EQ(parent_unique_id, fixture::kDirUniqueId);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.node_count(), 5U);
}

// TU-84-09
TEST(TreeWriterTest, RecordsAVersionCopiedFromTheCurrentOne) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const Result<void> first = mounted.commit(original);
  ASSERT_EQ(first.error_if_failed(), nullptr);
  const Snapshot base = mounted.source.acquire();
  const MetadataTree next = with_replaced_node(base, *base.version(), kDirIno);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

// TU-84-10
TEST(TreeWriterTest, SkipsAChildWithoutANode) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const std::array<std::shared_ptr<const Node>, 1> replaced{
      std::make_shared<const Node>(*before->tree.root())};
  const MetadataTree next = without_node(before->tree.with_nodes(replaced), kFileIno);
  Mounted mounted(volume, std::move(*before));

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 1U);
}

// `ino` のノードを、エクステントの列とサイズだけを変えたノードに差し替えた木。
MetadataTree with_extents(const MetadataTree& tree, Ino ino, std::vector<FileExtent> extents,
                          std::uint64_t size) {
  const Node& node = *tree.node(ino);
  InodeAttr attr = node.attr();
  attr.size = size;
  const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
      attr, std::vector<DirEntry>{}, std::move(extents), size, false, nullptr, node.icb())};
  return tree.with_nodes(replaced);
}

FileExtent physical_extent(std::uint64_t file_offset, std::uint64_t length, std::uint32_t block) {
  return FileExtent{
      .file_offset = file_offset,
      .length = length,
      .location = LogicalBlockAddress{.logical_block_number = block,
                                      .partition_reference_number = fixture::kPhysicalReference},
      .kind = ExtentKind::kRecorded};
}

// `ecc_blocks` 個の ECC ブロックを割り当てて書き、先頭のブロックを返す。
std::optional<std::uint32_t> write_data(Mounted& mounted, std::uint32_t ecc_blocks) {
  Result<std::vector<DataRun>> allocated = mounted.committer.allocate_data(ecc_blocks);
  const std::vector<DataRun>* runs = allocated.value_or_null();
  if (runs == nullptr || runs->size() != 1) {
    return std::nullopt;
  }
  DeviceSession session = mounted.volume.lock().begin_session("write-data");
  const Result<void> written = mounted.committer.write_data(
      session, *runs,
      std::vector<std::byte>(std::size_t{ecc_blocks} * kEccBlockSize, std::byte{0x5A}));
  if (written.error_if_failed() != nullptr) {
    return std::nullopt;
  }
  return runs->front().first_block;
}

bool is_free(const FreeSpaceMap& map, std::uint32_t block) {
  const std::vector<std::byte> bitmap = map.to_bitmap();
  return ((std::to_integer<unsigned>(bitmap[block / 8]) >> (block % 8)) & 1U) != 0;
}

// TU-84-11
TEST(TreeWriterTest, RewritesTheAllocationDescriptorsOfAChangedFile) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> block = write_data(mounted, 2);
  ASSERT_TRUE(block.has_value());
  const MetadataTree next =
      with_extents(original, kFileIno, {physical_extent(0, 70000, *block)}, 70000);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* file = after->tree.node(kFileIno);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file->attr().size, 70000U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&file->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 1U);
  EXPECT_EQ(extents->front().location.logical_block_number, *block);
}

// TU-84-12
TEST(TreeWriterTest, WaitsForTheTurnOfAnEarlierRequest) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const MetadataTree next = with_replaced_node(mounted.source.acquire(), original, kDirIno);
  const std::vector<std::byte> integrity_before = volume.read_lba(fixture::kIntegrityLba);
  std::atomic<bool> is_done{false};
  std::thread writer;
  bool was_done_early = true;
  std::vector<std::byte> integrity_while_waiting;

  // When
  {
    const ReadOrder::Turn earlier = mounted.order.begin();
    writer = std::thread([&mounted, &next, &is_done] {
      const Result<void> committed = mounted.commit(next);
      EXPECT_EQ(committed.error_if_failed(), nullptr);
      is_done.store(true);
    });
    while (mounted.order.active() < 2U) {
      std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    was_done_early = is_done.load();
    integrity_while_waiting = volume.read_lba(fixture::kIntegrityLba);
  }
  writer.join();

  // Then
  EXPECT_FALSE(was_done_early);
  EXPECT_EQ(integrity_while_waiting, integrity_before);
  EXPECT_NE(volume.read_lba(fixture::kIntegrityLba), integrity_before);
}

// TU-84-13
TEST(TreeWriterTest, KeepsTheNextUniqueIdWhenNoneIsGiven) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  ASSERT_TRUE(before->layout.integrity.has_value());
  const std::uint64_t next_unique_id = before->layout.integrity->next_unique_id;
  Mounted mounted(volume, std::move(*before));
  const MetadataTree next = with_replaced_node(mounted.source.acquire(), original, kDirIno);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->next_unique_id, next_unique_id);
}

// TU-84-14
TEST(TreeWriterTest, ReleasesOnlyTheReplacedBlocksOfAFile) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> first = write_data(mounted, 2);
  ASSERT_TRUE(first.has_value());
  const MetadataTree written = with_extents(
      original, kFileIno, {physical_extent(0, std::uint64_t{2} * kEccBlockSize, *first)},
      std::uint64_t{2} * kEccBlockSize);
  const Result<void> first_commit = mounted.commit(written);
  ASSERT_EQ(first_commit.error_if_failed(), nullptr);
  const std::optional<std::uint32_t> replacement = write_data(mounted, 1);
  ASSERT_TRUE(replacement.has_value());
  const MetadataTree next = with_extents(
      written, kFileIno,
      {physical_extent(0, kEccBlockSize, *replacement),
       physical_extent(kEccBlockSize, kEccBlockSize, *first + kLogicalBlocksPerEccBlock)},
      std::uint64_t{2} * kEccBlockSize);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(mounted.committer.free_space().physical, *first));
  EXPECT_FALSE(
      is_free(mounted.committer.free_space().physical, *first + kLogicalBlocksPerEccBlock));
  EXPECT_FALSE(is_free(mounted.committer.free_space().physical, *replacement));
}

// TU-84-15
TEST(TreeWriterTest, ReleasesTwoSeparateBlocksOfAFile) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> first = write_data(mounted, 1);
  const std::optional<std::uint32_t> gap = write_data(mounted, 1);
  const std::optional<std::uint32_t> second = write_data(mounted, 1);
  ASSERT_TRUE(first.has_value() && gap.has_value() && second.has_value());
  const MetadataTree written =
      with_extents(original, kFileIno,
                   {physical_extent(0, kEccBlockSize, *first),
                    physical_extent(kEccBlockSize, kEccBlockSize, *second)},
                   std::uint64_t{2} * kEccBlockSize);
  const Result<void> first_commit = mounted.commit(written);
  ASSERT_EQ(first_commit.error_if_failed(), nullptr);
  const std::optional<std::uint32_t> replacement = write_data(mounted, 2);
  ASSERT_TRUE(replacement.has_value());
  const MetadataTree next = with_extents(
      written, kFileIno, {physical_extent(0, std::uint64_t{2} * kEccBlockSize, *replacement)},
      std::uint64_t{2} * kEccBlockSize);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(mounted.committer.free_space().physical, *first));
  EXPECT_TRUE(is_free(mounted.committer.free_space().physical, *second));
  EXPECT_FALSE(is_free(mounted.committer.free_space().physical, *gap));
}

// TU-84-16
TEST(TreeWriterTest, DoesNotReleaseAHole) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> first = write_data(mounted, 1);
  ASSERT_TRUE(first.has_value());
  const FileExtent hole{.file_offset = kEccBlockSize,
                        .length = kEccBlockSize,
                        .location = {},
                        .kind = ExtentKind::kNotAllocated};
  const MetadataTree written =
      with_extents(original, kFileIno, {physical_extent(0, kEccBlockSize, *first), hole},
                   std::uint64_t{2} * kEccBlockSize);
  const Result<void> first_commit = mounted.commit(written);
  ASSERT_EQ(first_commit.error_if_failed(), nullptr);
  const std::optional<std::uint32_t> replacement = write_data(mounted, 1);
  ASSERT_TRUE(replacement.has_value());
  const MetadataTree next =
      with_extents(written, kFileIno, {physical_extent(0, kEccBlockSize, *replacement), hole},
                   std::uint64_t{2} * kEccBlockSize);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(mounted.committer.free_space().physical, *first));
  EXPECT_FALSE(is_free(mounted.committer.free_space().physical, *replacement));
}

// TU-84-17
TEST(TreeWriterTest, DoesNotReleaseBlocksOutsideThePhysicalPartition) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> first = write_data(mounted, 2);
  ASSERT_TRUE(first.has_value());
  const std::uint32_t second = *first + kLogicalBlocksPerEccBlock;
  const FileExtent elsewhere{.file_offset = kEccBlockSize,
                             .length = kEccBlockSize,
                             .location = metadata_block_of(second),
                             .kind = ExtentKind::kRecorded};
  const MetadataTree written =
      with_extents(original, kFileIno, {physical_extent(0, kEccBlockSize, *first), elsewhere},
                   std::uint64_t{2} * kEccBlockSize);
  const Result<void> first_commit = mounted.commit(written);
  ASSERT_EQ(first_commit.error_if_failed(), nullptr);
  const MetadataTree next =
      with_extents(written, kFileIno, {physical_extent(0, kEccBlockSize, *first)}, kEccBlockSize);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_FALSE(is_free(mounted.committer.free_space().physical, second));
}

// TU-84-18
TEST(TreeWriterTest, DoesNotRewriteAnUnchangedFile) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const Snapshot base = mounted.source.acquire();
  const MetadataTree next = with_replaced_node(base, *base.version(), kDirIno);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* file = after->tree.node(kFileIno);
  ASSERT_NE(file, nullptr);
  EXPECT_TRUE(std::holds_alternative<EmbeddedData>(file->content()));
}

// TU-84-19
TEST(TreeWriterTest, RewritesAFileThatTheBaseVersionDoesNotHave) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  before->tree = without_node(original, kFileIno);
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> block = write_data(mounted, 1);
  ASSERT_TRUE(block.has_value());
  const MetadataTree next =
      with_extents(original, kFileIno, {physical_extent(0, kEccBlockSize, *block)}, kEccBlockSize);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const auto* extents =
      std::get_if<std::vector<FileExtent>>(&after->tree.node(kFileIno)->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 1U);
  EXPECT_EQ(extents->front().location.logical_block_number, *block);
}

// TU-84-20
TEST(TreeWriterTest, ReleasesOnlyTheReplacedMiddleOfContiguousExtents) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> first = write_data(mounted, 3);
  ASSERT_TRUE(first.has_value());
  const std::uint32_t middle = *first + kLogicalBlocksPerEccBlock;
  const std::uint32_t last = middle + kLogicalBlocksPerEccBlock;
  const MetadataTree written =
      with_extents(original, kFileIno,
                   {physical_extent(0, kEccBlockSize, *first),
                    physical_extent(kEccBlockSize, kEccBlockSize, middle),
                    physical_extent(std::uint64_t{2} * kEccBlockSize, kEccBlockSize, last)},
                   std::uint64_t{3} * kEccBlockSize);
  const Result<void> first_commit = mounted.commit(written);
  ASSERT_EQ(first_commit.error_if_failed(), nullptr);
  const std::optional<std::uint32_t> replacement = write_data(mounted, 1);
  ASSERT_TRUE(replacement.has_value());
  const MetadataTree next =
      with_extents(written, kFileIno,
                   {physical_extent(0, kEccBlockSize, *first),
                    physical_extent(kEccBlockSize, kEccBlockSize, *replacement),
                    physical_extent(std::uint64_t{2} * kEccBlockSize, kEccBlockSize, last)},
                   std::uint64_t{3} * kEccBlockSize);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& map = mounted.committer.free_space().physical;
  EXPECT_FALSE(is_free(map, *first + kLogicalBlocksPerEccBlock - 1));
  EXPECT_TRUE(is_free(map, middle));
  EXPECT_TRUE(is_free(map, last - 1));
  EXPECT_FALSE(is_free(map, last));
  EXPECT_FALSE(is_free(map, *replacement));
}

// TU-84-21
TEST(TreeWriterTest, ReleasesOnlyTheReplacedBlocksAcrossAnExtentBoundary) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> first = write_data(mounted, 3);
  ASSERT_TRUE(first.has_value());
  const std::uint64_t half_way = kEccBlockSize + (kEccBlockSize / 2);
  const std::uint32_t boundary = *first + static_cast<std::uint32_t>(half_way / kLogicalBlockSize);
  const MetadataTree written = with_extents(
      original, kFileIno,
      {physical_extent(0, half_way, *first), physical_extent(half_way, half_way, boundary)},
      std::uint64_t{3} * kEccBlockSize);
  const Result<void> first_commit = mounted.commit(written);
  ASSERT_EQ(first_commit.error_if_failed(), nullptr);
  const std::optional<std::uint32_t> replacement = write_data(mounted, 1);
  ASSERT_TRUE(replacement.has_value());
  const std::uint32_t second = *first + kLogicalBlocksPerEccBlock;
  const std::uint32_t third = second + kLogicalBlocksPerEccBlock;
  const MetadataTree next =
      with_extents(written, kFileIno,
                   {physical_extent(0, kEccBlockSize, *first),
                    physical_extent(kEccBlockSize, kEccBlockSize, *replacement),
                    physical_extent(std::uint64_t{2} * kEccBlockSize, kEccBlockSize, third)},
                   std::uint64_t{3} * kEccBlockSize);

  // When
  const Result<void> committed = mounted.commit(next);

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& map = mounted.committer.free_space().physical;
  EXPECT_FALSE(is_free(map, second - 1));
  EXPECT_TRUE(is_free(map, second));
  EXPECT_TRUE(is_free(map, boundary));
  EXPECT_TRUE(is_free(map, third - 1));
  EXPECT_FALSE(is_free(map, third));
  EXPECT_FALSE(is_free(map, *replacement));
}

// TU-84-22
TEST(TreeWriterTest, ReleasesTheBlocksNoExtentOccupies) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const MetadataTree original = before->tree;
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> first = write_data(mounted, 1);
  ASSERT_TRUE(first.has_value());
  constexpr std::uint32_t kHalf = kLogicalBlocksPerEccBlock / 2;
  const MetadataTree next = with_extents(
      original, kFileIno, {physical_extent(0, std::uint64_t{kHalf} * kLogicalBlockSize, *first)},
      std::uint64_t{kHalf} * kLogicalBlockSize);
  const std::vector<BlockRange> unused{
      BlockRange{.first_block = *first + kHalf, .block_count = kHalf}};
  mounted.publish(next);
  {
    const EditGuard edits = mounted.writer.hold_edits();
    mounted.writer.add_unused(edits, unused);
  }

  // When
  const Result<void> committed = mounted.record(mounted.begin_all());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const FreeSpaceMap& map = mounted.committer.free_space().physical;
  EXPECT_FALSE(is_free(map, *first + kHalf - 1));
  EXPECT_TRUE(is_free(map, *first + kHalf));
  EXPECT_TRUE(is_free(map, *first + kLogicalBlocksPerEccBlock - 1));
}

// TU-84-23
TEST(TreeWriterTest, RecordsAnEditedVersionAtTheNextCommit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const Snapshot original = mounted.source.acquire();
  mounted.publish(with_extents(*original.version(), kFileIno,
                               {physical_extent(0, 10, fixture::kDataStartBlock)}, 10));

  // When
  const Result<void> committed = mounted.record(mounted.begin_all());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* file = after->tree.node(kFileIno);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file->attr().size, 10U);
}

// TU-84-24
TEST(TreeWriterTest, ReportsAnUnrecordedEditUntilItIsRecorded) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const Snapshot original = mounted.source.acquire();
  bool is_unrecorded_before = false;
  bool is_unrecorded_after_edit = false;
  {
    const EditGuard edits = mounted.writer.hold_edits();
    is_unrecorded_before = !mounted.writer.unrecorded_inos(edits).empty();
  }
  mounted.publish(with_replaced_node(original, *original.version(), kDirIno));
  {
    const EditGuard edits = mounted.writer.hold_edits();
    is_unrecorded_after_edit = !mounted.writer.unrecorded_inos(edits).empty();
  }

  // When
  const Result<void> committed = mounted.record(mounted.begin_all());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_FALSE(is_unrecorded_before);
  EXPECT_TRUE(is_unrecorded_after_edit);
  const EditGuard edits = mounted.writer.hold_edits();
  EXPECT_TRUE(mounted.writer.unrecorded_inos(edits).empty());
}

// TU-84-25
TEST(TreeWriterTest, ReleasesTheBlocksAddedAsUnusedAtTheNextCommit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const Result<std::vector<DataRun>> allocated = mounted.committer.allocate_data(1);
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const std::uint32_t first = allocated.value_or_null()->front().first_block;
  {
    const EditGuard edits = mounted.writer.hold_edits();
    const std::array unused{
        BlockRange{.first_block = first, .block_count = kLogicalBlocksPerEccBlock}};
    mounted.writer.add_unused(edits, unused);
  }

  // When
  const Result<void> committed = mounted.record(mounted.begin_all());

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(mounted.committer.free_space().physical, first));
}

// file を、割り当てて書いた 1 ECC
// ブロックを指すノードにして公開し、記録を始めてから、エクステントを
// 空にして公開する。返すのは記録の内容と、そのブロック。
struct ShrunkWhileRecording {
  Recording recording;
  std::uint32_t block = 0;
};

std::optional<ShrunkWhileRecording> shrink_while_recording(Mounted& mounted) {
  const std::optional<std::uint32_t> block = write_data(mounted, 1);
  if (!block.has_value()) {
    return std::nullopt;
  }
  const Snapshot original = mounted.source.acquire();
  mounted.publish(with_extents(*original.version(), kFileIno,
                               {physical_extent(0, kEccBlockSize, *block)}, kEccBlockSize));
  Recording recording = mounted.begin_all();
  mounted.publish(with_extents(*mounted.source.acquire().version(), kFileIno, {}, 0));
  return ShrunkWhileRecording{.recording = std::move(recording), .block = *block};
}

// TU-84-26
TEST(TreeWriterTest, KeepsABlockThatTheRecordedVersionOccupies) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const std::optional<ShrunkWhileRecording> shrunk = shrink_while_recording(mounted);
  ASSERT_TRUE(shrunk.has_value());

  // When
  const Result<void> recorded = mounted.record(shrunk->recording);

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  EXPECT_FALSE(is_free(mounted.committer.free_space().physical, shrunk->block));
  const Result<void> again = mounted.record(mounted.begin_all());
  ASSERT_EQ(again.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(mounted.committer.free_space().physical, shrunk->block));
}

// TU-84-27
TEST(TreeWriterTest, ReleasesABlockThatOnlyAFailedRecordingOccupied) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const std::optional<ShrunkWhileRecording> shrunk = shrink_while_recording(mounted);
  ASSERT_TRUE(shrunk.has_value());
  volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = fixture::kIntegrityLba,
                    .skip_count = 0,
                    .fire_count = 2,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});
  const Result<void> failed = mounted.record(shrunk->recording);
  ASSERT_NE(failed.error_if_failed(), nullptr);

  // When
  const Result<void> recorded = mounted.record(mounted.begin_all());

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(mounted.committer.free_space().physical, shrunk->block));
}

// TU-84-28
TEST(TreeWriterTest, KeepsTheUnusedBlocksOfAFailedRecordingForTheNextOne) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> block = write_data(mounted, 1);
  ASSERT_TRUE(block.has_value());
  {
    const EditGuard edits = mounted.writer.hold_edits();
    const std::array unused{
        BlockRange{.first_block = *block, .block_count = kLogicalBlocksPerEccBlock}};
    mounted.writer.add_unused(edits, unused);
  }
  volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = fixture::kIntegrityLba,
                    .skip_count = 0,
                    .fire_count = 2,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});
  const Result<void> failed = mounted.record(mounted.begin_all());
  ASSERT_NE(failed.error_if_failed(), nullptr);

  // When
  const Result<void> recorded = mounted.record(mounted.begin_all());

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  EXPECT_TRUE(is_free(mounted.committer.free_space().physical, *block));
}

// dir の許可と file のサイズを変えたバージョンを公開する。
void publish_two_edits(Mounted& mounted) {
  const Snapshot original = mounted.source.acquire();
  const MetadataTree with_dir = with_replaced_node(original, *original.version(), kDirIno);
  mounted.publish(with_extents(with_dir, kFileIno, {}, 0));
}

// TU-84-29
TEST(TreeWriterTest, KeepsTheUnselectedEditsUnrecorded) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  publish_two_edits(mounted);

  // When
  const Result<void> recorded = mounted.commit_only({kDirIno});

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  const EditGuard edits = mounted.writer.hold_edits();
  EXPECT_EQ(mounted.writer.unrecorded_inos(edits), std::vector<Ino>{kFileIno});
}

// TU-84-30
TEST(TreeWriterTest, TellsWhichInodeHasAnUnrecordedEdit) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const Snapshot original = mounted.source.acquire();

  // When
  mounted.publish(with_replaced_node(original, *original.version(), kDirIno));

  // Then
  const EditGuard edits = mounted.writer.hold_edits();
  EXPECT_TRUE(mounted.writer.is_unrecorded(edits, kDirIno));
  EXPECT_FALSE(mounted.writer.is_unrecorded(edits, kFileIno));
}

// TU-84-31
TEST(TreeWriterTest, RecordsOnlyTheSelectedEdits) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  publish_two_edits(mounted);

  // When
  const Result<void> recorded = mounted.commit_only({kDirIno});

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_TRUE(std::holds_alternative<EmbeddedData>(after->tree.node(kFileIno)->content()));
}

// TU-84-32
TEST(TreeWriterTest, RecordsTheAllocatedBlocksAsUsed) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const std::optional<std::uint32_t> block = write_data(mounted, 1);
  ASSERT_TRUE(block.has_value());
  const Snapshot original = mounted.source.acquire();
  mounted.publish(with_extents(*original.version(), kFileIno,
                               {physical_extent(0, kEccBlockSize, *block)}, kEccBlockSize));
  {
    const EditGuard edits = mounted.writer.hold_edits();
    mounted.writer.add_allocated(edits,
                                 std::array{DataRun{.first_block = *block, .ecc_blocks = 1}});
  }

  // When
  const Result<void> recorded = mounted.record(mounted.begin_all());

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value() && after->free_space.has_value());
  EXPECT_FALSE(is_free(after->free_space->physical, *block));
}

// TU-84-33
TEST(TreeWriterTest, IgnoresARemovedNodeWhenRecordingAPart) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const Snapshot original = mounted.source.acquire();
  mounted.publish(
      without_node(with_replaced_node(original, *original.version(), kDirIno), kFileIno));

  // When
  const Result<void> recorded = mounted.commit_only({kFileIno});

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.root()->children().size(), 2U);
}

constexpr NewOwner kNewOwner{.mode = 0644, .uid = 1000, .gid = 100};

// 名前空間の操作をして、選んだものを記録する部品。
struct Namespaced {
  explicit Namespaced(std::uint64_t next_unique_id = fixture::kNextUniqueId)
      : mounted(fixture::prepared(volume)),
        harness(std::make_unique<fixture::Harness>(volume, std::move(*mounted), Flusher::Config{},
                                                   next_unique_id)),
        editor(harness->source, harness->dirty, harness->writer, harness->space, harness->fs) {}

  [[nodiscard]] Result<void> close_integrity() {
    DeviceSession session = volume.lock().begin_session("close-integrity");
    return harness->committer.close_integrity(session);
  }

  [[nodiscard]] std::vector<NamespaceChange> changes() const {
    const EditGuard edits = harness->writer.hold_edits();
    return harness->writer.pending_changes(edits);
  }

  [[nodiscard]] Result<void> record(std::span<const Ino> selected,
                                    std::span<const std::uint64_t> sequences,
                                    std::uint32_t max_gap_writes = 0) const {
    Recording recording;
    {
      const EditGuard edits = harness->writer.hold_edits();
      recording = harness->writer.begin_record(edits, selected, sequences);
    }
    recording.fills_gaps = max_gap_writes != 0;
    recording.max_gap_writes = max_gap_writes;
    std::optional<Result<RecordOutcome>> recorded;
    {
      ReadOrder::Turn turn = harness->order.begin();
      recorded.emplace(harness->writer.record(recording, turn));
    }
    const EditGuard edits = harness->writer.hold_edits();
    harness->writer.end_record(edits, recording, recorded->value_or_null());
    const Error* error = recorded->error_if_failed();
    if (error != nullptr) {
      return *error;
    }
    return {};
  }

  [[nodiscard]] Result<void> record_all(std::uint32_t max_gap_writes = 0) const {
    std::vector<Ino> selected;
    {
      const EditGuard edits = harness->writer.hold_edits();
      selected = harness->writer.unrecorded_inos(edits);
    }
    std::vector<std::uint64_t> sequences;
    for (const NamespaceChange& change : changes()) {
      sequences.push_back(change.sequence);
    }
    return record(selected, sequences, max_gap_writes);
  }

  [[nodiscard]] Result<void> record_first(std::size_t count) const {
    std::vector<Ino> selected;
    std::vector<std::uint64_t> sequences;
    const std::vector<NamespaceChange> pending = changes();
    const Snapshot current = harness->source.acquire();
    for (std::size_t index = 0; index < count; ++index) {
      sequences.push_back(pending[index].sequence);
      for (const Ino ino : pending[index].members) {
        if (current.node(ino) != nullptr) {
          selected.push_back(ino);
        }
      }
    }
    std::ranges::sort(selected);
    const auto duplicates = std::ranges::unique(selected);
    selected.erase(duplicates.begin(), duplicates.end());
    return record(selected, sequences);
  }

  [[nodiscard]] Ino create(Ino parent, std::string_view name) {
    const Result<InodeAttr> created = editor.create(parent, name, kNewOwner);
    const InodeAttr* attr = created.value_or_null();
    if (attr == nullptr) {
      return 0;
    }
    static_cast<void>(editor.release(attr->ino));
    return attr->ino;
  }

  [[nodiscard]] std::optional<MountedVolume> reread() { return volume.mount(); }

  WritableVolume volume;
  std::optional<MountedVolume> mounted;
  std::unique_ptr<fixture::Harness> harness;
  NamespaceEditor editor;
};

bool is_free_block(const FreeSpaceMap& map, std::uint32_t block) {
  const std::vector<std::byte> bitmap = map.to_bitmap();
  return (std::to_integer<unsigned>(bitmap[block / 8]) >> (block % 8) & 1U) != 0;
}

const DirEntry* entry_named(const Node& directory, std::string_view name) {
  for (const DirEntry& entry : directory.children()) {
    if (entry.name == name) {
      return &entry;
    }
  }
  return nullptr;
}

std::uint32_t first_data_block(const Node& node) {
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
  return extents == nullptr || extents->empty() ? 0
                                                : extents->front().location.logical_block_number;
}

// TU-84-34
TEST(TreeWriterTest, RecordsACreatedFileWithItsUniqueId) {
  Namespaced ns;
  ASSERT_NE(ns.create(kRootIno, "new"), 0U);

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const DirEntry* entry = entry_named(*after->tree.root(), "new");
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->unique_id, fixture::kNextUniqueId);
}

// TU-84-35
TEST(TreeWriterTest, KeepsTheInodeNumberOfACreatedFile) {
  Namespaced ns;
  const Ino ino = ns.create(kRootIno, "new");

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  const DirEntry* entry = entry_named(*after->tree.root(), "new");
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->ino, ino);
}

// TU-84-36
TEST(TreeWriterTest, RewritesACreatedFileEntryInItsPlace) {
  Namespaced ns;
  const Ino ino = ns.create(kRootIno, "new");
  ASSERT_TRUE(succeeded(ns.record_all()));
  FileEditor files(ns.harness->source, ns.harness->dirty, ns.harness->writer, ns.harness->committer,
                   ns.harness->space, ns.harness->fs, ns.harness->statistics, 65536);
  AttrChange change;
  change.mode = 0600;
  ASSERT_TRUE(succeeded(files.set_attributes(ino, change)));

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  ASSERT_NE(after->tree.node(ino), nullptr);
  EXPECT_EQ(after->tree.node(ino)->attr().mode & 0777U, 0600U);
}

// TU-84-37
TEST(TreeWriterTest, RecordsANewDirectoryAndAFileInIt) {
  Namespaced ns;
  const Result<InodeAttr> made = ns.editor.make_directory(kDirIno, "d", kNewOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  ASSERT_NE(ns.create(made.value_or_null()->ino, "g"), 0U);

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const DirEntry* d = entry_named(*after->tree.node(kDirIno), "d");
  ASSERT_NE(d, nullptr);
  EXPECT_NE(entry_named(*after->tree.node(d->ino), "g"), nullptr);
}

// TU-84-38
TEST(TreeWriterTest, RecordsOnlyTheSelectedChangesOfADirectory) {
  Namespaced ns;
  ASSERT_NE(ns.create(kRootIno, "a"), 0U);
  ASSERT_NE(ns.create(kRootIno, "b"), 0U);
  ASSERT_NE(ns.create(kRootIno, "c"), 0U);

  ASSERT_TRUE(succeeded(ns.record_first(2)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_NE(entry_named(*after->tree.root(), "a"), nullptr);
  EXPECT_NE(entry_named(*after->tree.root(), "b"), nullptr);
  EXPECT_EQ(entry_named(*after->tree.root(), "c"), nullptr);
}

// TU-84-39
TEST(TreeWriterTest, RecordsTheRestOfADirectoryLater) {
  Namespaced ns;
  ASSERT_NE(ns.create(kRootIno, "a"), 0U);
  ASSERT_NE(ns.create(kRootIno, "b"), 0U);
  ASSERT_NE(ns.create(kRootIno, "c"), 0U);
  ASSERT_TRUE(succeeded(ns.record_first(2)));

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(entry_named(*after->tree.root(), "c"), nullptr);
  const EditGuard edits = ns.harness->writer.hold_edits();
  EXPECT_TRUE(ns.harness->writer.unrecorded_inos(edits).empty());
}

// TU-84-40
TEST(TreeWriterTest, LeavesOutACreatedChildThatWasRemovedBeforeRecording) {
  Namespaced ns;
  ASSERT_NE(ns.create(kRootIno, "a"), 0U);
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "a")));

  ASSERT_TRUE(succeeded(ns.record_first(1)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(entry_named(*after->tree.root(), "a"), nullptr);
}

// TU-84-41
TEST(TreeWriterTest, ReleasesTheFileEntryOfARemovedFile) {
  Namespaced ns;
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(entry_named(*after->tree.root(), "file"), nullptr);
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free_block(after->free_space->metadata, fixture::kFileBlock));
}

// TU-84-42
TEST(TreeWriterTest, ReleasesTheBlocksOfARecordedFileThatWasRemoved) {
  Namespaced ns;
  const Ino ino = ns.create(kRootIno, "x");
  const std::vector<std::byte> data(100, std::byte{7});
  ASSERT_TRUE(succeeded(ns.harness->fs.write_file(ino, 0, data)));
  ASSERT_TRUE(succeeded(ns.harness->flusher.finish()));
  const std::uint32_t data_block = first_data_block(*ns.harness->source.acquire().node(ino));
  ASSERT_NE(data_block, 0U);
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "x")));

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free_block(after->free_space->physical, data_block));
}

// TU-84-43
TEST(TreeWriterTest, RecordsTheDataOfAnUnlinkedOpenFileWithoutAFileEntry) {
  Namespaced ns;
  const Result<InodeAttr> created = ns.editor.create(kRootIno, "x", kNewOwner);
  ASSERT_NE(created.value_or_null(), nullptr);
  const Ino ino = created.value_or_null()->ino;
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "x")));
  const std::vector<std::byte> data(100, std::byte{7});
  ASSERT_TRUE(succeeded(ns.harness->fs.write_file(ino, 0, data)));

  ASSERT_TRUE(succeeded(ns.harness->flusher.finish()));

  const std::uint32_t data_block = first_data_block(*ns.harness->source.acquire().node(ino));
  ASSERT_NE(data_block, 0U);
  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(entry_named(*after->tree.root(), "x"), nullptr);
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_FALSE(is_free_block(after->free_space->physical, data_block));
}

// TU-84-44
TEST(TreeWriterTest, ReleasesTheDataOfAnUnlinkedFileAfterTheLastRelease) {
  Namespaced ns;
  const Result<InodeAttr> created = ns.editor.create(kRootIno, "x", kNewOwner);
  ASSERT_NE(created.value_or_null(), nullptr);
  const Ino ino = created.value_or_null()->ino;
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "x")));
  const std::vector<std::byte> data(100, std::byte{7});
  ASSERT_TRUE(succeeded(ns.harness->fs.write_file(ino, 0, data)));
  ASSERT_TRUE(succeeded(ns.harness->flusher.finish()));
  const std::uint32_t data_block = first_data_block(*ns.harness->source.acquire().node(ino));
  ASSERT_TRUE(ns.editor.release(ino));

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free_block(after->free_space->physical, data_block));
}

// TU-84-45
TEST(TreeWriterTest, RecordsASymbolicLink) {
  Namespaced ns;
  const Result<InodeAttr> made = ns.editor.make_symlink(kRootIno, "link", "a/b", kNewOwner);
  ASSERT_NE(made.value_or_null(), nullptr);

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  const Node* node = after->tree.node(made.value_or_null()->ino);
  ASSERT_NE(node, nullptr);
  const auto* target = std::get_if<SymlinkTarget>(&node->content());
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(*target, "a/b");
}

// TU-84-46
TEST(TreeWriterTest, RecordsAHardLink) {
  Namespaced ns;
  const Ino ino = ns.create(kRootIno, "x");
  ASSERT_TRUE(succeeded(ns.record_all()));
  ASSERT_TRUE(succeeded(ns.editor.link(ino, kDirIno, "alias")));

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  ASSERT_NE(after->tree.node(ino), nullptr);
  EXPECT_EQ(after->tree.node(ino)->attr().link_count, 2U);
  const DirEntry* alias = entry_named(*after->tree.node(kDirIno), "alias");
  ASSERT_NE(alias, nullptr);
  EXPECT_EQ(alias->ino, ino);
}

// mkdir した d2 を記録し、ルートの file を d2 へ移した状態にする。
Ino moved_into_a_new_directory(Namespaced& ns) {
  const Result<InodeAttr> made = ns.editor.make_directory(kRootIno, "d2", kNewOwner);
  if (made.value_or_null() == nullptr || !succeeded(ns.record_all())) {
    return 0;
  }
  const Ino d2 = made.value_or_null()->ino;
  if (!succeeded(ns.editor.rename(kRootIno, "file", d2, "file", RenameMode::kReplace))) {
    return 0;
  }
  return d2;
}

// TU-84-47
TEST(TreeWriterTest, SwitchesTheDestinationOfAMoveFirst) {
  Namespaced ns;
  const Ino d2 = moved_into_a_new_directory(ns);
  ASSERT_NE(d2, 0U);
  ns.volume.device().add_injection_rule(InjectionRule{.opcode = kWrite12,
                                                      .lba = fixture::kMetadataLba,
                                                      .skip_count = 0,
                                                      .fire_count = 4,
                                                      .sense = SenseData{0x03, 0x0C, 0x00}});

  EXPECT_FALSE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(entry_named(*after->tree.node(d2), "file"), nullptr);
  EXPECT_NE(entry_named(*after->tree.root(), "file"), nullptr);
}

// TU-84-48
TEST(TreeWriterTest, RecordsAMoveBetweenDirectories) {
  Namespaced ns;
  const Ino d2 = moved_into_a_new_directory(ns);
  ASSERT_NE(d2, 0U);

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(entry_named(*after->tree.node(d2), "file"), nullptr);
  EXPECT_EQ(entry_named(*after->tree.root(), "file"), nullptr);
}

// TU-84-49
TEST(TreeWriterTest, WrapsTheLowerHalfOfTheUniqueIdTo16) {
  Namespaced ns(0xFFFFFFFFU);
  const EditGuard edits = ns.harness->writer.hold_edits();
  static_cast<void>(ns.harness->writer.take_unique_id(edits));

  const Result<std::uint64_t> second = ns.harness->writer.take_unique_id(edits);

  ASSERT_NE(second.value_or_null(), nullptr);
  EXPECT_EQ(*second.value_or_null(), (std::uint64_t{1} << 32U) + 16);
}

// TU-84-50
TEST(TreeWriterTest, StartsTheUniqueIdAt16) {
  WritableVolume volume;
  ASSERT_TRUE(volume.format());
  std::optional<MountedVolume> before = volume.mount();
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before), 3);
  const EditGuard edits = mounted.writer.hold_edits();

  const Result<std::uint64_t> taken = mounted.writer.take_unique_id(edits);

  ASSERT_NE(taken.value_or_null(), nullptr);
  EXPECT_EQ(*taken.value_or_null(), 16U);
}

// TU-84-51
TEST(TreeWriterTest, KeepsAChangeWhoseRecordFailed) {
  Namespaced ns;
  ASSERT_NE(ns.create(kRootIno, "new"), 0U);
  fixture::fail_reads_of(ns.volume.device(), fixture::kMetadataLba + 1, 1);
  ASSERT_FALSE(succeeded(ns.record_all()));

  EXPECT_EQ(ns.changes().size(), 1U);
  EXPECT_TRUE(succeeded(ns.record_all()));
}

// TU-84-52
TEST(TreeWriterTest, RewritesTheLinkCountOfAnEmbeddedFile) {
  Namespaced ns;
  ASSERT_TRUE(succeeded(ns.editor.link(fixture::kFileIno, kDirIno, "alias")));

  ASSERT_TRUE(succeeded(ns.record_all()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(fixture::kFileIno)->attr().link_count, 2U);
}

// TU-84-53
TEST(TreeWriterTest, ReleasesARemovedDirectory) {
  Namespaced ns;
  const Result<InodeAttr> made = ns.editor.make_directory(kRootIno, "e", kNewOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  ASSERT_TRUE(succeeded(ns.record_all()));
  ASSERT_TRUE(succeeded(ns.close_integrity()));
  const std::optional<MountedVolume> recorded = ns.reread();
  ASSERT_TRUE(recorded.has_value());
  const std::uint32_t block =
      recorded->tree.node(made.value_or_null()->ino)->icb().logical_block_number;
  ASSERT_TRUE(recorded->layout.integrity.has_value());
  const std::uint32_t directories = recorded->layout.integrity->directory_count;
  ASSERT_TRUE(succeeded(ns.editor.remove_directory(kRootIno, "e")));

  ASSERT_TRUE(succeeded(ns.record_all()));
  ASSERT_TRUE(succeeded(ns.close_integrity()));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_TRUE(is_free_block(after->free_space->metadata, block));
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->directory_count, directories - 1);
}

// TU-84-54
TEST(TreeWriterTest, RefusesAUniqueIdThatWouldWrapTheInodeNumber) {
  Namespaced ns(0xFFFFFFFFFFFFFFFEU);
  const EditGuard edits = ns.harness->writer.hold_edits();

  const Result<std::uint64_t> taken = ns.harness->writer.take_unique_id(edits);

  ASSERT_NE(taken.error_if_failed(), nullptr);
  EXPECT_EQ(taken.error_if_failed()->code, ErrorCode::kNoSpace);
}

// TU-84-55
TEST(TreeWriterTest, KeepsTheChangesOfAnUnselectedGroupOffTheDisc) {
  Namespaced ns;
  const Result<InodeAttr> a = ns.editor.make_directory(kRootIno, "a", kNewOwner);
  const Result<InodeAttr> b = ns.editor.make_directory(kRootIno, "b", kNewOwner);
  ASSERT_TRUE(succeeded(a));
  ASSERT_TRUE(succeeded(b));
  const Result<InodeAttr> c = ns.editor.make_directory(a.value_or_null()->ino, "c", kNewOwner);
  ASSERT_TRUE(succeeded(c));
  const Ino c_ino = c.value_or_null()->ino;
  ASSERT_NE(ns.create(c_ino, "f"), 0U);
  ASSERT_TRUE(succeeded(ns.record_all()));
  ASSERT_TRUE(succeeded(ns.editor.rename(a.value_or_null()->ino, "c", b.value_or_null()->ino, "c",
                                         RenameMode::kReplace)));
  ASSERT_TRUE(succeeded(ns.editor.rename(c_ino, "f", kRootIno, "f", RenameMode::kReplace)));

  ASSERT_TRUE(succeeded(ns.record_first(1)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_NE(entry_named(*after->tree.node(c_ino), "f"), nullptr);
  EXPECT_EQ(entry_named(*after->tree.root(), "f"), nullptr);
}

// TU-84-56
TEST(TreeWriterTest, RecordsAnOverwritingRenameInAPartialDirectory) {
  Namespaced ns;
  ASSERT_NE(ns.create(kRootIno, "f2"), 0U);
  ASSERT_TRUE(succeeded(ns.record_all()));
  ASSERT_TRUE(succeeded(ns.editor.rename(kRootIno, "file", kRootIno, "f2", RenameMode::kReplace)));
  ASSERT_NE(ns.create(kRootIno, "g"), 0U);

  ASSERT_TRUE(succeeded(ns.record_first(1)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  const DirEntry* f2 = entry_named(*after->tree.root(), "f2");
  ASSERT_NE(f2, nullptr);
  EXPECT_EQ(f2->ino, fixture::kFileIno);
  EXPECT_EQ(entry_named(*after->tree.root(), "g"), nullptr);
}

// TU-84-57
TEST(TreeWriterTest, KeepsTheExtendedAttributesOfAPartialDirectory) {
  Namespaced ns;
  {
    const Snapshot snap = ns.harness->source.acquire();
    const Node& root = *snap.root();
    auto spaces = std::make_shared<ExtendedAttributeSpaces>();
    spaces->embedded = {std::byte{9}};
    const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
        root.attr(), std::vector<DirEntry>{root.children().begin(), root.children().end()},
        root.content(), root.covered_length(), root.has_named_streams(), std::move(spaces),
        root.icb())};
    ns.harness->source.publish(
        std::make_shared<const MetadataTree>(snap.version()->with_nodes(replaced)));
  }
  ASSERT_NE(ns.create(kRootIno, "a"), 0U);
  ASSERT_NE(ns.create(kRootIno, "b"), 0U);

  ASSERT_TRUE(succeeded(ns.record_first(1)));

  const EditGuard edits = ns.harness->writer.hold_edits();
  const Recording recording = ns.harness->writer.begin_record(edits, {}, {});
  const ExtendedAttributeSpaces* spaces = recording.base.root()->xattr_spaces();
  ASSERT_NE(spaces, nullptr);
  EXPECT_EQ(spaces->embedded, std::vector<std::byte>{std::byte{9}});
  EXPECT_NE(entry_named(*recording.base.root(), "a"), nullptr);
  EXPECT_EQ(entry_named(*recording.base.root(), "b"), nullptr);
  ns.harness->writer.end_record(edits, recording, nullptr);
}

// d を記録してから、d に f を作り、消し、d を消す。
Ino with_a_removed_directory(Namespaced& ns) {
  const Result<InodeAttr> made = ns.editor.make_directory(kRootIno, "d", kNewOwner);
  if (made.value_or_null() == nullptr || !succeeded(ns.record_all())) {
    return 0;
  }
  const Ino d = made.value_or_null()->ino;
  if (ns.create(d, "f") == 0 || !succeeded(ns.editor.unlink(d, "f")) ||
      !succeeded(ns.editor.remove_directory(kRootIno, "d"))) {
    return 0;
  }
  return d;
}

// TU-84-58
TEST(TreeWriterTest, RecordsAPartialVersionOfARemovedDirectory) {
  Namespaced ns;
  const Ino d = with_a_removed_directory(ns);
  ASSERT_NE(d, 0U);

  ASSERT_TRUE(succeeded(ns.record_first(2)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  ASSERT_NE(after->tree.node(d), nullptr);
  EXPECT_TRUE(after->tree.node(d)->children().empty());
}

// TU-84-59
TEST(TreeWriterTest, SkipsADirectoryThatNoVersionCanRecord) {
  Namespaced ns;
  const Result<InodeAttr> made = ns.editor.make_directory(kRootIno, "d", kNewOwner);
  ASSERT_TRUE(succeeded(made));
  const Ino d = made.value_or_null()->ino;
  const Ino f = ns.create(d, "f");
  ASSERT_NE(f, 0U);
  ASSERT_TRUE(succeeded(ns.editor.unlink(d, "f")));
  ASSERT_TRUE(succeeded(ns.editor.remove_directory(kRootIno, "d")));

  ASSERT_TRUE(succeeded(ns.record_first(2)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_EQ(after->tree.node(d), nullptr);
  EXPECT_EQ(after->tree.node(f), nullptr);
}

// TU-84-60
TEST(TreeWriterTest, RecordsAPartialVersionOfANewDirectory) {
  Namespaced ns;
  const Result<InodeAttr> made = ns.editor.make_directory(kRootIno, "d", kNewOwner);
  ASSERT_TRUE(succeeded(made));
  const Ino d = made.value_or_null()->ino;
  ASSERT_NE(ns.create(d, "f"), 0U);
  ASSERT_NE(ns.create(d, "g"), 0U);

  ASSERT_TRUE(succeeded(ns.record_first(2)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  ASSERT_NE(after->tree.node(d), nullptr);
  EXPECT_NE(entry_named(*after->tree.node(d), "f"), nullptr);
  EXPECT_EQ(entry_named(*after->tree.node(d), "g"), nullptr);
}

// TU-84-61
TEST(TreeWriterTest, IgnoresASelectedNodeMissingFromTheCurrentVersion) {
  Namespaced ns;
  ASSERT_TRUE(succeeded(ns.editor.unlink(kRootIno, "file")));
  const std::vector<NamespaceChange> pending = ns.changes();
  ASSERT_EQ(pending.size(), 1U);
  const std::array<Ino, 2> selected{kRootIno, fixture::kFileIno};
  const std::array<std::uint64_t, 1> sequences{pending.front().sequence};

  ASSERT_TRUE(succeeded(ns.record(selected, sequences)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(entry_named(*after->tree.root(), "file"), nullptr);
}

// TU-84-62
TEST(TreeWriterTest, LeavesARemovedDirectoryOutOfThePartialVersion) {
  Namespaced ns;
  const Ino d = with_a_removed_directory(ns);
  ASSERT_NE(d, 0U);

  ASSERT_TRUE(succeeded(ns.record_first(3)));

  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(d), nullptr);
}

// TU-84-63
TEST(TreeWriterTest, StartsTheUniqueIdAboveTheTreeWhenTheRecordedOneIsStale) {
  Namespaced ns(fixture::kDirUniqueId);
  const EditGuard edits = ns.harness->writer.hold_edits();

  const Result<std::uint64_t> taken = ns.harness->writer.take_unique_id(edits);

  ASSERT_NE(taken.value_or_null(), nullptr);
  EXPECT_EQ(*taken.value_or_null(), fixture::kInnerUniqueId + 1);
}

// TU-84-64
TEST(TreeWriterTest, KeepsTheLowerHalfOfTheFirstUniqueIdAtLeast16) {
  Namespaced ns(0x100000000U);
  const EditGuard edits = ns.harness->writer.hold_edits();

  const Result<std::uint64_t> taken = ns.harness->writer.take_unique_id(edits);

  ASSERT_NE(taken.value_or_null(), nullptr);
  EXPECT_EQ(*taken.value_or_null(), 0x100000010U);
}

// TU-84-65
TEST(TreeWriterTest, TellsTheEccBlockOfARecordedFileEntryOnly) {
  Namespaced ns;
  const Ino created = ns.create(kRootIno, "new");
  ASSERT_NE(created, 0U);
  const EditGuard edits = ns.harness->writer.hold_edits();

  const std::optional<std::uint64_t> recorded =
      ns.harness->writer.entry_ecc_block(edits, fixture::kFileIno);
  const std::optional<std::uint64_t> unrecorded =
      ns.harness->writer.entry_ecc_block(edits, created);

  EXPECT_EQ(recorded, (fixture::kMetadataLba + fixture::kFileBlock) / kLogicalBlocksPerEccBlock);
  EXPECT_EQ(unrecorded, std::nullopt);
}

// TU-84-66
TEST(TreeWriterTest, LeavesSubstituteInodesOutOfTheFirstUniqueId) {
  Namespaced ns;
  InodeAttr attr;
  attr.ino = kSubstituteBit | 100U;
  attr.kind = FileKind::kRegular;
  const std::array<std::shared_ptr<const Node>, 1> added{std::make_shared<const Node>(
      attr, std::vector<DirEntry>{}, EmbeddedData{}, 0, false, nullptr)};
  SnapshotSource source(std::make_shared<const MetadataTree>(
      ns.harness->source.acquire().version()->with_nodes(added)));
  TreeWriter writer(source, ns.harness->committer, ns.volume.lock(), 0);
  const EditGuard edits = writer.hold_edits();

  const Result<std::uint64_t> taken = writer.take_unique_id(edits);

  ASSERT_NE(taken.value_or_null(), nullptr);
  EXPECT_EQ(*taken.value_or_null(), fixture::kInnerUniqueId + 1);
}

// `name` に `size` バイトの値を持つ空間。`room` が小さければ icb 側に入る
ExtendedAttributeSpaces spaces_with(std::string_view name, std::size_t size, std::size_t room) {
  const std::vector<std::byte> value(size, std::byte{'v'});
  Result<ExtendedAttributeSpaces> made =
      with_xattr({}, name, std::span<const std::byte>{value}, room);
  const ExtendedAttributeSpaces* spaces = made.value_or_null();
  return spaces == nullptr ? ExtendedAttributeSpaces{} : *spaces;
}

// `node` の空間と属性変更日時だけを差し替えたノード
std::shared_ptr<const Node> with_spaces(const Node& node, const ExtendedAttributeSpaces& spaces,
                                        std::chrono::microseconds attribute_time) {
  InodeAttr attr = node.attr();
  attr.times.attribute = FileTime{attribute_time};
  return std::make_shared<const Node>(
      attr, std::vector<DirEntry>(node.children().begin(), node.children().end()), node.content(),
      node.covered_length(), node.has_named_streams(),
      std::make_shared<const ExtendedAttributeSpaces>(spaces), node.icb());
}

std::vector<std::string> names_of(const Node* node) {
  Logger logger;
  std::vector<std::string> names;
  if (node == nullptr) {
    return names;
  }
  for (const XattrEntry& entry : collect_xattrs(node->xattr_spaces(), logger)) {
    names.push_back(entry.name);
  }
  return names;
}

// 公開済みの `ino` のノードに空間を付けて公開する
void attach(fixture::Harness& harness, Ino ino, const ExtendedAttributeSpaces& spaces) {
  const EditGuard edits = harness.writer.hold_edits();
  const Snapshot current = harness.source.acquire();
  const std::array<std::shared_ptr<const Node>, 1> replaced{
      with_spaces(*current.node(ino), spaces, std::chrono::microseconds{1})};
  harness.source.publish(
      std::make_shared<const MetadataTree>(current.version()->with_nodes(replaced)));
}

// TU-84-67
TEST(TreeWriterTest, RecordsTheChangedSpaceOfAFile) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const Snapshot current = mounted.source.acquire();
  const std::array<std::shared_ptr<const Node>, 1> replaced{with_spaces(
      *current.node(kFileIno), spaces_with("user.a", 3, 2048), std::chrono::microseconds{1})};

  // When
  const Result<void> committed = mounted.commit(current.version()->with_nodes(replaced));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(names_of(after->tree.node(kFileIno)), std::vector<std::string>{"user.a"});
}

// TU-84-68
TEST(TreeWriterTest, KeepsAnUnchangedExtendedAttributeIcbInPlace) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  const ExtendedAttributeSpaces spaces = spaces_with("user.big", 4096, 0);
  {
    const Snapshot current = mounted.source.acquire();
    const std::array<std::shared_ptr<const Node>, 1> replaced{
        with_spaces(*current.node(kFileIno), spaces, std::chrono::microseconds{1})};
    const Result<void> recorded = mounted.commit(current.version()->with_nodes(replaced));
    ASSERT_EQ(recorded.error_if_failed(), nullptr);
  }
  constexpr std::size_t kIcbField = 136;
  const std::vector<std::byte> first = volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  ASSERT_GE(first.size(), kIcbField + 16);
  ASSERT_NE(std::to_integer<int>(first[kIcbField]) | std::to_integer<int>(first[kIcbField + 1]), 0);
  const Snapshot current = mounted.source.acquire();
  const std::array<std::shared_ptr<const Node>, 1> replaced{
      with_spaces(*current.node(kFileIno), spaces, std::chrono::microseconds{2})};

  // When
  const Result<void> committed = mounted.commit(current.version()->with_nodes(replaced));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  const std::vector<std::byte> second =
      volume.read_lba(fixture::kMetadataLba + fixture::kFileBlock);
  ASSERT_GE(first.size(), kIcbField + 16);
  ASSERT_GE(second.size(), kIcbField + 16);
  EXPECT_TRUE(std::equal(first.begin() + kIcbField, first.begin() + kIcbField + 16,
                         second.begin() + kIcbField));
}

// TU-84-69
TEST(TreeWriterTest, RecordsTheSpaceOfACreatedFile) {
  // Given
  Namespaced ns;
  const Result<InodeAttr> created = ns.editor.create(kRootIno, "x", kNewOwner);
  const InodeAttr* attr = created.value_or_null();
  ASSERT_NE(attr, nullptr);
  attach(*ns.harness, attr->ino, spaces_with("user.c", 3, 2048));

  // When
  const Result<void> recorded = ns.record_all();

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = ns.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(names_of(after->tree.node(attr->ino)), std::vector<std::string>{"user.c"});
}

// TU-84-70
TEST(TreeWriterTest, RecordsTheSpaceOfACreatedSymlink) {
  // Given
  Namespaced ns;
  const Result<InodeAttr> made = ns.editor.make_symlink(kRootIno, "link", "a/b", kNewOwner);
  const InodeAttr* attr = made.value_or_null();
  ASSERT_NE(attr, nullptr);
  attach(*ns.harness, attr->ino, spaces_with("trusted.s", 3, 1024));

  // When
  const Result<void> recorded = ns.record_all();

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = ns.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(names_of(after->tree.node(attr->ino)), std::vector<std::string>{"trusted.s"});
}

// 準備したボリュームと書き手。`next_unique_id` は LVID の Next UniqueID として渡す
struct Fresh {
  explicit Fresh(std::uint64_t next_unique_id = fixture::kNextUniqueId)
      : before(prepared(volume)),
        original(before->tree),
        mounted(volume, std::move(*before), next_unique_id) {}

  // kDirIno の、記録していない編集の時刻
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> edit_time() {
    const EditGuard edits = mounted.writer.hold_edits();
    const std::map<Ino, std::chrono::steady_clock::time_point> times =
        mounted.writer.edit_times(edits);
    const auto found = times.find(kDirIno);
    return found == times.end() ? std::nullopt : std::optional{found->second};
  }

  [[nodiscard]] std::uint64_t take_unique_id() {
    const EditGuard edits = mounted.writer.hold_edits();
    const Result<std::uint64_t> taken = mounted.writer.take_unique_id(edits);
    const std::uint64_t* value = taken.value_or_null();
    return value == nullptr ? 0 : *value;
  }

  void reserve_unique_id(std::uint64_t unique_id) {
    const EditGuard edits = mounted.writer.hold_edits();
    mounted.writer.reserve_unique_id(edits, unique_id);
  }

  WritableVolume volume;
  std::optional<MountedVolume> before;
  MetadataTree original;
  Mounted mounted;
};

// TU-84-71
TEST(TreeWriterTest, HasNoEditTimeBeforeAnyEdit) {
  Fresh fresh;

  EXPECT_FALSE(fresh.edit_time().has_value());
}

// TU-84-72
TEST(TreeWriterTest, KeepsTheEditTimeOfTheFirstEdit) {
  // Given
  Fresh fresh;
  const auto before = std::chrono::steady_clock::now();
  fresh.mounted.publish(
      with_replaced_node(fresh.mounted.source.acquire(), fresh.original, kDirIno));
  const auto first = fresh.edit_time();

  // When
  fresh.mounted.publish(with_replaced_node(fresh.mounted.source.acquire(),
                                           *fresh.mounted.source.acquire().version(), kDirIno));

  // Then
  ASSERT_TRUE(first.has_value());
  EXPECT_GE(*first, before);
  EXPECT_EQ(fresh.edit_time(), first);
}

// TU-84-73
TEST(TreeWriterTest, ClearsTheEditTimeOfARecordedNode) {
  // Given
  Fresh fresh;
  const MetadataTree next =
      with_replaced_node(fresh.mounted.source.acquire(), fresh.original, kDirIno);

  // When
  ASSERT_TRUE(succeeded(fresh.mounted.commit(next)));

  // Then
  EXPECT_FALSE(fresh.edit_time().has_value());
}

// TU-84-74
TEST(TreeWriterTest, AdvancesTheEditTimeOfANodeEditedWhileRecording) {
  // Given
  Fresh fresh;
  fresh.mounted.publish(
      with_replaced_node(fresh.mounted.source.acquire(), fresh.original, kDirIno));
  const auto begun = std::chrono::steady_clock::now();
  const Recording recording = fresh.mounted.begin_all();
  fresh.mounted.publish(with_replaced_node(fresh.mounted.source.acquire(),
                                           *fresh.mounted.source.acquire().version(), kDirIno));

  // When
  ASSERT_TRUE(succeeded(fresh.mounted.record(recording)));

  // Then
  ASSERT_TRUE(fresh.edit_time().has_value());
  EXPECT_GE(*fresh.edit_time(), begun);
}

// TU-84-75
TEST(TreeWriterTest, KeepsTheEditTimeWhenRecordingFails) {
  // Given
  Fresh fresh;
  fresh.mounted.publish(
      with_replaced_node(fresh.mounted.source.acquire(), fresh.original, kDirIno));
  const auto first = fresh.edit_time();
  fixture::fail_reads_of(fresh.volume.device(), fixture::kMetadataLba + fixture::kDirBlock, 1);

  // When
  EXPECT_FALSE(succeeded(fresh.mounted.record(fresh.mounted.begin_all())));

  // Then
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(fresh.edit_time(), first);
}

// TU-84-103
TEST(TreeWriterTest, DatesAnEditBackToTheDiscardedData) {
  // Given
  Fresh fresh;
  const auto dirtied = std::chrono::steady_clock::now();
  fresh.mounted.publish(
      with_replaced_node(fresh.mounted.source.acquire(), fresh.original, kDirIno));

  // When
  {
    const EditGuard edits = fresh.mounted.writer.hold_edits();
    fresh.mounted.writer.date_back(edits, kDirIno, dirtied);
  }

  // Then
  EXPECT_EQ(fresh.edit_time(), dirtied);
}

// TU-84-104
TEST(TreeWriterTest, KeepsTheDateOfDiscardedDataOlderThanTheRecording) {
  // Given
  Fresh fresh;
  fresh.mounted.publish(
      with_replaced_node(fresh.mounted.source.acquire(), fresh.original, kDirIno));
  const auto dirtied = std::chrono::steady_clock::now();
  const Recording recording = fresh.mounted.begin_all();
  fresh.mounted.publish(with_replaced_node(fresh.mounted.source.acquire(),
                                           *fresh.mounted.source.acquire().version(), kDirIno));
  {
    const EditGuard edits = fresh.mounted.writer.hold_edits();
    fresh.mounted.writer.date_back(edits, kDirIno, dirtied);
  }

  // When
  ASSERT_TRUE(succeeded(fresh.mounted.record(recording)));

  // Then
  EXPECT_EQ(fresh.edit_time(), dirtied);
}

// TU-84-76
TEST(TreeWriterTest, GivesTheUniqueIdAfterAReservedOne) {
  // Given
  Fresh fresh;
  const std::uint64_t first = fresh.take_unique_id();

  // When
  fresh.reserve_unique_id(first + 10);

  // Then
  EXPECT_EQ(fresh.take_unique_id(), first + 11);
}

// TU-84-77
TEST(TreeWriterTest, KeepsTheNextUniqueIdAboveAnOlderReservation) {
  // Given
  Fresh fresh;
  const std::uint64_t first = fresh.take_unique_id();

  // When
  fresh.reserve_unique_id(first);

  // Then
  EXPECT_EQ(fresh.take_unique_id(), first + 1);
}

// TU-84-78
TEST(TreeWriterTest, SkipsTheReservedLowUniqueIdsAfterTheLowerHalfWraps) {
  // Given
  Fresh fresh;

  // When
  fresh.reserve_unique_id(0xFFFFFFFFU);

  // Then
  EXPECT_EQ(fresh.take_unique_id(), 0x100000010U);
}

// TU-84-79
TEST(TreeWriterTest, MakesTheClosingValuesFromTheRecordedVersion) {
  // Given
  Fresh fresh(fixture::kNextUniqueId + 5);

  // When
  IntegrityValues values;
  {
    const EditGuard edits = fresh.mounted.writer.hold_edits();
    values = fresh.mounted.writer.integrity_values(edits);
  }

  // Then
  EXPECT_EQ(values.file_count, 2U);
  EXPECT_EQ(values.directory_count, 2U);
  EXPECT_EQ(values.next_unique_id, std::optional<std::uint64_t>{fixture::kNextUniqueId + 5});
  EXPECT_EQ(values.physical_free_blocks,
            static_cast<std::uint32_t>(fresh.mounted.committer.free_blocks()));
}

// TU-84-80
TEST(TreeWriterTest, RecordsTheJournalKeyAndClosesWithTheRecordedValues) {
  // Given
  Fresh fresh(fixture::kNextUniqueId + 5);
  JournalKey key{};
  key.fill(std::byte{0x5A});

  // When
  Result<void> recorded = Result<void>{};
  {
    ReadOrder::Turn turn = fresh.mounted.order.begin();
    recorded = fresh.mounted.writer.record_journal_key(key, turn);
  }

  // Then
  ASSERT_TRUE(succeeded(recorded));
  ASSERT_TRUE(succeeded(fresh.mounted.close_integrity()));
  const std::optional<MountedVolume> after = fresh.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->layout.integrity.has_value());
  EXPECT_EQ(after->layout.integrity->next_unique_id, fixture::kNextUniqueId + 5);
  const std::optional<MetadataEntries> entries = metadata_entries_of(after->layout);
  ASSERT_TRUE(entries.has_value());
  DeviceSession session = fresh.volume.lock().begin_session("read-key");
  const Result<std::optional<JournalKey>> read = read_journal_key(session, *entries, false);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(*read.value_or_null(), std::optional<JournalKey>{key});
}

// 記録していない編集と NamespaceChange をすべて記録し、結果を返す。
Result<RecordOutcome> record_everything(fixture::Harness& harness) {
  Recording recording;
  {
    const EditGuard edits = harness.writer.hold_edits();
    std::vector<std::uint64_t> sequences;
    for (const NamespaceChange& change : harness.writer.pending_changes(edits)) {
      sequences.push_back(change.sequence);
    }
    recording =
        harness.writer.begin_record(edits, harness.writer.unrecorded_inos(edits), sequences);
  }
  ReadOrder::Turn turn = harness.order.begin();
  Result<RecordOutcome> recorded = harness.writer.record(recording, turn);
  const EditGuard edits = harness.writer.hold_edits();
  harness.writer.end_record(edits, recording, recorded.value_or_null());
  return recorded;
}

// TU-84-81
TEST(TreeWriterTest, ReportsTheBlocksReturnedToTheFreeSpace) {
  // Given
  const fixture::Spaced spaced(20);
  const Ino removed = spaced.create("removed");
  const Ino cut = spaced.create("cut");
  ASSERT_TRUE(spaced.wrote(removed, 0, std::size_t{3} * kEccBlockSize));
  ASSERT_TRUE(spaced.wrote(cut, 0, std::size_t{4} * kEccBlockSize));
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.removed("removed"));
  AttrChange change;
  change.size = kEccBlockSize;
  ASSERT_TRUE(succeeded(spaced.files->set_attributes(cut, change)));

  // When
  const Result<RecordOutcome> recorded = record_everything(*spaced.harness);

  // Then
  ASSERT_NE(recorded.value_or_null(), nullptr);
  std::uint64_t blocks = 0;
  for (const BlockRange& range : recorded.value_or_null()->released) {
    blocks += range.block_count;
  }
  EXPECT_EQ(blocks, std::uint64_t{3 + 3} * kLogicalBlocksPerEccBlock);
}

// TU-84-83
TEST(TreeWriterTest, ReportsTheAmountOfUnrecordedEdits) {
  // Given
  const fixture::Spaced spaced(20);
  Logger logger;
  XattrEditor xattrs(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
  const std::vector<std::byte> value(50'000);
  ASSERT_TRUE(succeeded(xattrs.set(kFileIno, "user.a", value, XattrSetMode::kAny)));
  ASSERT_TRUE(succeeded(xattrs.set(kFileIno, "user.b", value, XattrSetMode::kAny)));
  ASSERT_NE(spaced.create("new"), 0U);
  UnrecordedLoad before;
  {
    const EditGuard edits = spaced.harness->writer.hold_edits();
    before = spaced.harness->writer.unrecorded_load(edits);
  }

  // When
  const Result<RecordOutcome> recorded = record_everything(*spaced.harness);

  // Then
  ASSERT_NE(recorded.value_or_null(), nullptr);
  EXPECT_EQ(before.nodes, 3U);
  EXPECT_EQ(before.entry_ecc_blocks, 1U);
  EXPECT_EQ(before.attribute_ecc_blocks, 2U);
  const EditGuard edits = spaced.harness->writer.hold_edits();
  const UnrecordedLoad after = spaced.harness->writer.unrecorded_load(edits);
  EXPECT_EQ(after.nodes, 0U);
  EXPECT_EQ(after.entry_ecc_blocks, 0U);
  EXPECT_EQ(after.attribute_ecc_blocks, 0U);
}

// TU-84-84
TEST(TreeWriterTest, ForgetsAnEditOfAFileCreatedAndRemovedBeforeTheRecording) {
  // Given
  const fixture::Spaced spaced(20);
  ASSERT_NE(spaced.create("temporary"), 0U);
  ASSERT_TRUE(spaced.removed("temporary"));

  // When
  const Result<RecordOutcome> recorded = record_everything(*spaced.harness);

  // Then
  ASSERT_NE(recorded.value_or_null(), nullptr);
  const EditGuard edits = spaced.harness->writer.hold_edits();
  EXPECT_EQ(spaced.harness->writer.unrecorded_load(edits).nodes, 0U);
  EXPECT_TRUE(spaced.harness->writer.edit_times(edits).empty());
}

std::uint64_t name_bytes(const fixture::Spaced& spaced) {
  const EditGuard edits = spaced.harness->writer.hold_edits();
  return spaced.harness->writer.unrecorded_load(edits).name_bytes;
}

// TU-84-85
TEST(TreeWriterTest, CountsTheLengthOfAnAddedName) {
  // Given
  const fixture::Spaced spaced(20);

  // When
  ASSERT_NE(spaced.create("new"), 0U);

  // Then
  EXPECT_EQ(name_bytes(spaced), 44U);
  EXPECT_EQ(name_bytes(spaced), name_bytes_of("new"));
}

// TU-84-86
TEST(TreeWriterTest, ForgetsTheLengthOfANameRemovedBeforeTheRecording) {
  // Given
  const fixture::Spaced spaced(20);
  ASSERT_NE(spaced.create("new"), 0U);

  // When
  ASSERT_TRUE(spaced.removed("new"));

  // Then
  EXPECT_EQ(name_bytes(spaced), 0U);
}

// TU-84-87
TEST(TreeWriterTest, CountsTheLengthOfARenamedName) {
  // Given
  const fixture::Spaced spaced(20);
  const std::string longer(100, 'n');

  // When
  ASSERT_TRUE(
      succeeded(spaced.names->rename(kRootIno, "file", kRootIno, longer, RenameMode::kReplace)));

  // Then
  EXPECT_EQ(name_bytes(spaced), name_bytes_of(longer));
}

// TU-84-88
TEST(TreeWriterTest, ForgetsTheLengthOfRecordedNames) {
  // Given
  const fixture::Spaced spaced(20);
  ASSERT_NE(spaced.create("new"), 0U);

  // When
  ASSERT_TRUE(succeeded(record_everything(*spaced.harness)));

  // Then
  EXPECT_EQ(name_bytes(spaced), 0U);
}

// TU-84-89
TEST(TreeWriterTest, KeepsTheLengthOfTheNamesThatWereNotRecorded) {
  // Given
  const fixture::Spaced spaced(20);
  const Ino first = spaced.create("first");
  ASSERT_NE(first, 0U);
  ASSERT_NE(spaced.create("the second name"), 0U);
  Recording recording;
  {
    const EditGuard edits = spaced.harness->writer.hold_edits();
    const std::array<Ino, 2> selected{kRootIno, first};
    const std::array<std::uint64_t, 1> changes{
        spaced.harness->writer.pending_changes(edits).front().sequence};
    recording = spaced.harness->writer.begin_record(edits, selected, changes);
  }

  // When
  {
    ReadOrder::Turn turn = spaced.harness->order.begin();
    const Result<RecordOutcome> recorded = spaced.harness->writer.record(recording, turn);
    ASSERT_TRUE(succeeded(recorded));
    const EditGuard edits = spaced.harness->writer.hold_edits();
    spaced.harness->writer.end_record(edits, recording, recorded.value_or_null());
  }

  // Then
  EXPECT_EQ(name_bytes(spaced), name_bytes_of("the second name"));
}

// TU-84-90
TEST(TreeWriterTest, ReportsTheEccBlocksOfAnUnrecordedAttributeIcb) {
  // Given
  const fixture::Spaced spaced(20);
  Logger logger;
  XattrEditor xattrs(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
  const std::vector<std::byte> value(50'000);
  ASSERT_TRUE(succeeded(xattrs.set(kFileIno, "user.a", value, XattrSetMode::kAny)));
  ASSERT_TRUE(succeeded(xattrs.set(kFileIno, "user.b", value, XattrSetMode::kAny)));
  std::uint64_t before = 0;
  {
    const EditGuard edits = spaced.harness->writer.hold_edits();
    before = spaced.harness->writer.unrecorded_load(edits).attribute_ecc_blocks;
  }

  // When
  ASSERT_TRUE(succeeded(record_everything(*spaced.harness)));

  // Then
  EXPECT_EQ(before, 2U);
  const EditGuard edits = spaced.harness->writer.hold_edits();
  EXPECT_EQ(spaced.harness->writer.unrecorded_load(edits).attribute_ecc_blocks, 0U);
}

// TU-84-91
TEST(TreeWriterTest, CountsTwoBytesForEachWideCharacterOfAName) {
  EXPECT_EQ(name_bytes_of("あい"), 44U);
}

// TU-84-92
TEST(TreeWriterTest, LimitsTheEncodedLengthOfAName) {
  EXPECT_EQ(name_bytes_of("あ" + std::string(200, 'n')), 296U);
}

// TU-84-97
TEST(TreeWriterTest, CountsFourBytesForASurrogatePair) {
  EXPECT_EQ(name_bytes_of("\U0001F4BF\U0001F4BF\U0001F4BF"), 52U);
}

// TU-84-98
TEST(TreeWriterTest, CountsOneByteForALatin1Character) { EXPECT_EQ(name_bytes_of("éàüöñ"), 44U); }

// 名前が `count` 個（それぞれ 100 文字）あるディレクトリを記録した状態。
struct Listed : fixture::Spaced {
  explicit Listed(int count) : Spaced(200) {
    const Result<InodeAttr> made = names->make_directory(kRootIno, "list", fixture::kOwner);
    directory = made.value_or_null() == nullptr ? 0 : made.value_or_null()->ino;
    for (int index = 0; index < count; ++index) {
      is_ready = is_ready && succeeded(names->link(kFileIno, directory, name_of(index)));
    }
    is_ready = is_ready && succeeded(record_everything(*harness));
  }

  [[nodiscard]] static std::string name_of(int index) {
    return std::to_string(1000 + index) + std::string(96, 'x');
  }

  // 名前 `index` を消した後の、記録していない編集の量。公開はしない。
  [[nodiscard]] UnrecordedLoad load_after_removing(int index) const {
    const Snapshot now = harness->source.acquire();
    const Node& node = *now.node(directory);
    std::vector<DirEntry> children{node.children().begin(), node.children().end()};
    std::erase_if(children,
                  [index](const DirEntry& entry) { return entry.name == name_of(index); });
    const std::array<std::shared_ptr<const Node>, 1> nodes{
        std::make_shared<const Node>(node.attr(), std::move(children), node.content(),
                                     node.covered_length(), false, nullptr, node.icb())};
    const std::array<EntryEdit, 1> entries{
        EntryEdit{.directory = directory, .name = name_of(index), .entry = std::nullopt}};
    const EditGuard edits = harness->writer.hold_edits();
    return harness->writer.load_after(edits, nodes, {}, entries);
  }

  Ino directory = 0;
  bool is_ready = true;
};

// 100 文字の名前 `count` 個のディレクトリの内容のブロック数。
std::uint64_t blocks_of_names(std::uint64_t count) {
  const std::uint64_t bytes = 40 + (count * name_bytes_of(Listed::name_of(0)));
  const std::uint64_t padding = (bytes + kLogicalBlockSize - 1) / kLogicalBlockSize * 32;
  return (bytes + padding + kLogicalBlockSize - 1) / kLogicalBlockSize;
}

// TU-84-93
TEST(TreeWriterTest, CountsNoBlockForAListThatFitsInTheFileEntry) {
  const Listed listed(5);
  ASSERT_TRUE(listed.is_ready);

  const UnrecordedLoad load = listed.load_after_removing(0);

  EXPECT_EQ(load.piece_blocks, 0U);
  EXPECT_EQ(load.piece_ecc_blocks, 0U);
}

// TU-84-94
TEST(TreeWriterTest, CountsTheBlocksOfAListThatIsRewritten) {
  const Listed listed(50);
  ASSERT_TRUE(listed.is_ready);

  const UnrecordedLoad load = listed.load_after_removing(0);

  EXPECT_EQ(load.nodes, 1U);
  EXPECT_EQ(load.piece_blocks, blocks_of_names(49));
  EXPECT_EQ(load.piece_ecc_blocks, 1U);
}

// TU-84-95
TEST(TreeWriterTest, AdjustsTheLengthOfAListThatWasAlreadyCounted) {
  // Given
  const Listed listed(50);
  ASSERT_TRUE(listed.is_ready);
  for (int index = 1; index < 20; ++index) {
    ASSERT_TRUE(succeeded(listed.names->unlink(listed.directory, Listed::name_of(index))));
  }

  // When
  const UnrecordedLoad load = listed.load_after_removing(0);

  // Then
  EXPECT_EQ(load.piece_blocks, blocks_of_names(30));
}

// TU-84-96
TEST(TreeWriterTest, CountsTheFileEntriesOfNewFilesOnly) {
  // Given
  const fixture::Spaced spaced(20);
  const Result<InodeAttr> created = spaced.names->create(kRootIno, "new", fixture::kOwner);
  ASSERT_NE(created.value_or_null(), nullptr);
  const Result<InodeAttr> orphan = spaced.names->create(kRootIno, "orphan", fixture::kOwner);
  ASSERT_NE(orphan.value_or_null(), nullptr);
  ASSERT_TRUE(succeeded(spaced.names->unlink(kRootIno, "orphan")));

  // When
  const EditGuard edits = spaced.harness->writer.hold_edits();
  const std::array<Ino, 1> removed{kFileIno};
  const UnrecordedLoad load = spaced.harness->writer.load_after(edits, {}, removed, {});

  // Then
  EXPECT_EQ(load.nodes, 4U);
  EXPECT_EQ(load.single_blocks, 1U);
}

// TU-84-99
TEST(TreeWriterTest, CountsTheBlocksOfAnAttributeIcb) {
  // Given
  const fixture::Spaced spaced(20);
  Logger logger;
  XattrEditor xattrs(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);

  // When
  ASSERT_TRUE(succeeded(
      xattrs.set(kFileIno, "user.a", std::vector<std::byte>(10'000), XattrSetMode::kAny)));

  // Then
  const EditGuard edits = spaced.harness->writer.hold_edits();
  const UnrecordedLoad load = spaced.harness->writer.unrecorded_load(edits);
  EXPECT_EQ(load.single_blocks, 1U);
  EXPECT_EQ(load.piece_blocks, 6U);
  EXPECT_EQ(load.piece_ecc_blocks, 1U);
}

// TU-84-100
TEST(TreeWriterTest, CountsNoFileEntryForAFileThatWasRecorded) {
  // Given
  const fixture::Spaced spaced(20);
  const Ino created = spaced.create("new");
  ASSERT_TRUE(succeeded(record_everything(*spaced.harness)));
  AttrChange change;
  change.mode = 0600;

  // When
  ASSERT_TRUE(succeeded(spaced.files->set_attributes(created, change)));

  // Then
  const EditGuard edits = spaced.harness->writer.hold_edits();
  const UnrecordedLoad load = spaced.harness->writer.unrecorded_load(edits);
  EXPECT_EQ(load.nodes, 1U);
  EXPECT_EQ(load.single_blocks, 0U);
}

// TU-84-101
TEST(TreeWriterTest, CountsADescriptorForAListLargerThanAnEccBlock) {
  const Listed listed(600);
  ASSERT_TRUE(listed.is_ready);

  const UnrecordedLoad load = listed.load_after_removing(0);

  EXPECT_EQ(load.piece_blocks, blocks_of_names(599) + 1);
  EXPECT_EQ(load.piece_ecc_blocks, 2U);
}

// 名前を 1 つ消して記録を始め、記録の間にもう 1 つ消したときの量
struct Interrupted {
  std::uint64_t recording = 0;
  std::uint64_t pieces = 0;
  std::uint64_t recording_after = 0;
};

Interrupted interrupt_a_record(const Listed& listed) {
  Interrupted counted;
  EXPECT_TRUE(succeeded(listed.names->unlink(listed.directory, Listed::name_of(1))));
  TreeWriter& writer = listed.harness->writer;
  Recording recording;
  {
    const EditGuard edits = writer.hold_edits();
    writer.settle_recorded(edits);
    const std::vector<Ino> inos = writer.unrecorded_inos(edits);
    const std::array<std::uint64_t, 1> changes{writer.pending_changes(edits).front().sequence};
    recording = writer.begin_record(edits, inos, changes);
  }
  EXPECT_TRUE(succeeded(listed.names->unlink(listed.directory, Listed::name_of(2))));
  ReadOrder::Turn turn = listed.harness->order.begin();
  const Result<RecordOutcome> recorded = writer.record(recording, turn);
  const EditGuard edits = writer.hold_edits();
  counted.recording = writer.unrecorded_load(edits).recording_ecc_blocks;
  counted.pieces = writer.unrecorded_load(edits).piece_blocks;
  writer.end_record(edits, recording, recorded.value_or_null());
  writer.settle_recorded(edits);
  counted.recording_after = writer.unrecorded_load(edits).recording_ecc_blocks;
  return counted;
}

// TU-84-102
TEST(TreeWriterTest, CountsAListEditedWhileItIsRecordedAgain) {
  const Listed listed(50);
  ASSERT_TRUE(listed.is_ready);

  const Interrupted counted = interrupt_a_record(listed);

  EXPECT_EQ(counted.recording, 1U);
  EXPECT_EQ(counted.pieces, blocks_of_names(48));
  EXPECT_EQ(counted.recording_after, 0U);
}

// 残っている空きに戻す候補を覚える
class RemainingCandidates final : public OverwriteObserver {
 public:
  void before_overwrite(std::span<const EccImage> /*images*/) override {}
  void before_reclaimable(const BlockCandidates& /*added*/) override {}
  void after_commit(std::optional<std::uint64_t> /*recorded_blocks*/,
                    const BlockCandidates& left) override {
    remaining = left;
  }
  void after_incomplete_commit() override {}
  void after_recovery(const BlockCandidates& /*left*/) override {}
  [[nodiscard]] bool is_recording_overwrites() const noexcept override { return true; }

  BlockCandidates remaining;
};

bool holds(const std::vector<BlockRange>& ranges, std::uint32_t block) {
  return std::ranges::any_of(ranges, [block](const BlockRange& range) {
    return block >= range.first_block && block - range.first_block < range.block_count;
  });
}

// データを持つファイルを記録したボリュームを、もう一度開いたもの
struct RecordedFile {
  RecordedFile() {
    std::optional<MountedVolume> before = prepared(volume);
    if (!before.has_value()) {
      return;
    }
    const MetadataTree original = before->tree;
    Mounted first(volume, std::move(*before));
    block = write_data(first, 1);
    if (!block.has_value()) {
      return;
    }
    const bool is_recorded = succeeded(first.commit(with_extents(
        original, kFileIno, {physical_extent(0, kEccBlockSize, *block)}, kEccBlockSize)));
    std::optional<MountedVolume> again = volume.mount();
    if (is_recorded && again.has_value()) {
      mounted = std::make_unique<Mounted>(volume, std::move(*again));
      mounted->committer.set_observer(&candidates);
    }
  }

  // file の属性を差し替えて記録する
  [[nodiscard]] bool commit_with(std::uint32_t link_count, std::uint32_t mode) const {
    const Snapshot current = mounted->source.acquire();
    const Node& node = *current.node(kFileIno);
    InodeAttr attr = node.attr();
    attr.link_count = link_count;
    attr.mode = mode;
    const std::array<std::shared_ptr<const Node>, 1> replaced{
        std::make_shared<const Node>(attr, std::vector<DirEntry>{}, node.content(),
                                     node.covered_length(), false, nullptr, node.icb())};
    return succeeded(mounted->commit(current.version()->with_nodes(replaced)));
  }

  WritableVolume volume;
  std::optional<std::uint32_t> block;
  RemainingCandidates candidates;
  std::unique_ptr<Mounted> mounted;
};

// TU-84-105
TEST(TreeWriterTest, KeepsTheBlocksOfANodeWithoutNamesAsCandidates) {
  // Given
  const RecordedFile file;
  ASSERT_NE(file.mounted, nullptr);

  // When
  ASSERT_TRUE(file.commit_with(0, 0100644));

  // Then
  EXPECT_TRUE(holds(file.candidates.remaining.physical, *file.block));
  EXPECT_TRUE(holds(file.candidates.remaining.metadata, fixture::kFileBlock));
}

// TU-84-106
TEST(TreeWriterTest, DoesNotKeepTheBlocksOfANamedNodeAsCandidates) {
  // Given
  const RecordedFile file;
  ASSERT_NE(file.mounted, nullptr);

  // When
  ASSERT_TRUE(file.commit_with(1, 0100600));

  // Then
  EXPECT_FALSE(holds(file.candidates.remaining.metadata, fixture::kFileBlock));
}

// TU-84-107
TEST(TreeWriterTest, PassesTheNumberOfPlacesForTheGaps) {
  // Given: 先に作ったファイルの File Entry が、ブロック 32 にある
  Namespaced ns;
  ASSERT_NE(ns.create(kRootIno, "first"), 0U);
  ASSERT_TRUE(succeeded(ns.record_all()));
  const Ino ino = ns.create(kRootIno, "new");

  // When
  ASSERT_TRUE(succeeded(ns.record_all(8)));

  // Then
  const std::optional<MountedVolume> after = ns.reread();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(ino)->icb().logical_block_number, 33U);
}

NodeLoad load_of(const fixture::Spaced& spaced, Ino ino) {
  const EditGuard edits = spaced.harness->writer.hold_edits();
  return spaced.harness->writer.node_load(edits, ino);
}

// TU-84-108
TEST(TreeWriterTest, CountsTheFileEntryOfANewFile) {
  // Given
  const fixture::Spaced spaced(20);
  const Result<InodeAttr> created = spaced.names->create(kRootIno, "new", fixture::kOwner);
  ASSERT_NE(created.value_or_null(), nullptr);

  // When
  const NodeLoad load = load_of(spaced, created.value_or_null()->ino);

  // Then
  EXPECT_FALSE(load.entry_block.has_value());
  EXPECT_EQ(load.pieces, std::vector<std::uint32_t>{1});
  EXPECT_EQ(load.list_blocks, 0U);
  EXPECT_TRUE(load_of(spaced, 999).pieces.empty());
}

// TU-84-109
TEST(TreeWriterTest, CountsTheWholeListOfADirectory) {
  const Listed listed(50);
  ASSERT_TRUE(listed.is_ready);

  const NodeLoad load = load_of(listed, listed.directory);

  EXPECT_TRUE(load.entry_block.has_value());
  EXPECT_TRUE(load.pieces.empty());
  EXPECT_EQ(load.list_blocks, blocks_of_names(50));
}

// TU-84-110
TEST(TreeWriterTest, CountsTheEntryAndTheContentOfAnAttributeIcb) {
  // Given
  const fixture::Spaced spaced(20);
  Logger logger;
  XattrEditor xattrs(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
  ASSERT_TRUE(succeeded(
      xattrs.set(kFileIno, "user.a", std::vector<std::byte>(10'000), XattrSetMode::kAny)));

  EXPECT_EQ(load_of(spaced, kFileIno).pieces, (std::vector<std::uint32_t>{1, 6}));
}

// TU-84-111
TEST(TreeWriterTest, CountsTheExtentDescriptorsOfAFile) {
  // Given
  WritableVolume volume;
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Mounted mounted(volume, std::move(*before));
  constexpr std::uint32_t kExtents = 226;
  std::vector<FileExtent> extents;
  extents.reserve(kExtents);
  for (std::uint32_t index = 0; index < kExtents; ++index) {
    extents.push_back(
        physical_extent(std::uint64_t{index} * kLogicalBlockSize, kLogicalBlockSize, 1000 + index));
  }
  const Snapshot original = mounted.source.acquire();
  mounted.publish(with_extents(*original.version(), kFileIno, std::move(extents),
                               std::uint64_t{kExtents} * kLogicalBlockSize));

  // When
  const EditGuard edits = mounted.writer.hold_edits();

  // Then
  EXPECT_EQ(mounted.writer.node_load(edits, kFileIno).pieces, (std::vector<std::uint32_t>{1, 1}));
}

// TU-84-112
TEST(TreeWriterTest, DoesNotCountARecordedAttributeIcb) {
  // Given
  Namespaced ns;
  Logger logger;
  XattrEditor xattrs(ns.harness->source, ns.harness->writer, ns.harness->space, logger);
  ASSERT_TRUE(succeeded(
      xattrs.set(kFileIno, "user.a", std::vector<std::byte>(10'000), XattrSetMode::kAny)));
  ASSERT_TRUE(succeeded(ns.record_all()));

  // When
  const EditGuard edits = ns.harness->writer.hold_edits();
  const NodeLoad load = ns.harness->writer.node_load(edits, kFileIno);

  // Then
  EXPECT_TRUE(load.pieces.empty());
}

// TU-84-113
TEST(TreeWriterTest, HasNoEccBlockForAnUnknownInode) {
  Namespaced ns;
  const EditGuard edits = ns.harness->writer.hold_edits();

  EXPECT_EQ(ns.harness->writer.entry_ecc_block(edits, 999), std::nullopt);
}

}  // namespace
}  // namespace rurifs
