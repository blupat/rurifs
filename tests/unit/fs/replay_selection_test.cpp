#include "rurifs/fs/replay_selection.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <utility>
#include <vector>

namespace rurifs {
namespace {

constexpr Ino kFile = 20;
constexpr Ino kOther = 21;
constexpr Ino kDirectory = 22;

DataRecord written(Ino ino, std::uint64_t offset, std::size_t length) {
  return DataRecord{.ino = ino, .offset = offset, .bytes = std::vector<std::byte>(length)};
}

AttributeRecord resized(Ino ino, std::uint64_t size) {
  AttributeRecord record{.ino = ino, .change = {}};
  record.change.size = size;
  return record;
}

RecordedMarker recorded(std::uint64_t through, std::vector<UnrecordedFrom> unrecorded = {}) {
  return RecordedMarker{.through = through, .unrecorded = std::move(unrecorded)};
}

// 1 から番号を振ったレコードから選んだものの、通し番号
std::vector<std::uint64_t> selected(const std::vector<ChangeRecord>& records) {
  std::vector<Sequenced<ChangeRecord>> numbered;
  numbered.reserve(records.size());
  for (const ChangeRecord& record : records) {
    numbered.push_back(Sequenced<ChangeRecord>{.sequence = numbered.size() + 1, .record = record});
  }
  std::vector<std::uint64_t> sequences;
  for (const Sequenced<ChangeRecord>& record : select_replayed(std::move(numbered))) {
    sequences.push_back(record.sequence);
  }
  return sequences;
}

using Sequences = std::vector<std::uint64_t>;

// TU-109-01
TEST(ReplaySelectionTest, LeavesOutTheMarkers) {
  EXPECT_EQ(selected({BeginMarker{}, StopMarker{}, recorded(0)}), Sequences{});
}

// TU-109-02
TEST(ReplaySelectionTest, KeepsTheOrderWithoutARecordedMarker) {
  EXPECT_EQ(selected({written(kFile, 0, 4), written(kOther, 0, 4), written(kFile, 4, 4)}),
            (Sequences{1, 2, 3}));
}

// TU-109-03
TEST(ReplaySelectionTest, LeavesOutWhatIsRecorded) {
  EXPECT_EQ(
      selected({written(kFile, 0, 4), written(kFile, 4, 4), recorded(2), written(kFile, 8, 4)}),
      Sequences{4});
}

// TU-109-04
TEST(ReplaySelectionTest, KeepsTheUnrecordedPartOfAListedInode) {
  EXPECT_EQ(selected({written(kFile, 0, 4), written(kFile, 4, 4), written(kOther, 0, 4),
                      recorded(3, {{.ino = kFile, .first = 2}})}),
            Sequences{2});
}

// TU-109-05
TEST(ReplaySelectionTest, DoesNotReturnToAnEarlierPositionAtALaterMarker) {
  EXPECT_EQ(selected({written(kFile, 0, 4), written(kFile, 4, 4),
                      recorded(2, {{.ino = kFile, .first = 2}}),
                      recorded(3, {{.ino = kFile, .first = 0}})}),
            Sequences{2});
}

// TU-109-06
TEST(ReplaySelectionTest, KeepsANamespaceChangeThatTouchesAListedInode) {
  const EntryValue entry{.directory = kDirectory, .name = "n", .entry = std::nullopt};
  NodeValue node;
  node.ino = kOther;
  const NamespaceRecord change{.entries = {entry}, .nodes = {node}, .removed = {kFile}};
  for (const Ino listed : {kDirectory, kOther, kFile}) {
    EXPECT_EQ(selected({change, recorded(1, {{.ino = listed, .first = 1}})}), Sequences{1})
        << listed;
  }
}

// TU-109-07
TEST(ReplaySelectionTest, LeavesOutTheRecordedChangesOfEveryKind) {
  NodeValue node;
  node.ino = kFile;
  EXPECT_EQ(
      selected({NamespaceRecord{.entries = {}, .nodes = {node}, .removed = {}}, resized(kFile, 4),
                AllocateRecord{.ino = kFile}, NodeRecord{.node = node}, recorded(4)}),
      Sequences{});
}

// TU-109-08
TEST(ReplaySelectionTest, KeepsTheChangesAfterAReplayedOneThatTouchTheSameDirectory) {
  // Given
  const EntryValue removed{.directory = kDirectory, .name = "file", .entry = std::nullopt};
  NodeValue renamed;
  renamed.ino = kFile;
  const EntryValue added{
      .directory = kDirectory, .name = "file", .entry = DirEntry{.name = "file", .ino = kOther}};
  NodeValue created;
  created.ino = kOther;

  // When
  const Sequences chosen =
      selected({written(kFile, 0, 4),
                NamespaceRecord{.entries = {removed}, .nodes = {renamed}, .removed = {}},
                NamespaceRecord{.entries = {added}, .nodes = {created}, .removed = {}},
                recorded(3, {{.ino = kFile, .first = 1}}), written(kOther, 0, 4)});

  // Then
  EXPECT_EQ(chosen, (Sequences{1, 2, 3, 5}));
}

using Parts = std::vector<std::pair<std::uint64_t, std::uint64_t>>;

// `record` のうち、`later` の後にも残る部分（オフセットと長さ）
Parts remaining(const DataRecord& record, const std::vector<ChangeRecord>& later) {
  ReplacedParts parts;
  for (const ChangeRecord& change : later | std::views::reverse) {
    parts.add(change);
  }
  Parts remaining;
  for (const ByteRange& range : parts.remaining_of(record)) {
    remaining.emplace_back(range.offset, range.length);
  }
  return remaining;
}

// TU-109-09
TEST(ReplacedPartsTest, LeavesNothingOfAWriteThatIsOverwritten) {
  EXPECT_EQ(remaining(written(kFile, 4, 4), {written(kFile, 0, 12)}), (Parts{}));
}

// TU-109-10
TEST(ReplacedPartsTest, LeavesThePartThatIsNotOverwritten) {
  EXPECT_EQ(remaining(written(kFile, 4, 4), {written(kFile, 0, 7)}), (Parts{{7, 1}}));
}

// TU-109-11
TEST(ReplacedPartsTest, LeavesNothingWhenSeveralWritesReplaceTogether) {
  EXPECT_EQ(remaining(written(kFile, 0, 12),
                      {written(kFile, 8, 4), written(kFile, 0, 4), written(kFile, 4, 4)}),
            (Parts{}));
}

// TU-109-12
TEST(ReplacedPartsTest, LeavesNothingOfAWriteThatIsCutOff) {
  EXPECT_EQ(remaining(written(kFile, 4, 4), {resized(kFile, 4), resized(kFile, 100)}), (Parts{}));
}

// TU-109-13
TEST(ReplacedPartsTest, LeavesThePartBeforeTheCut) {
  EXPECT_EQ(remaining(written(kFile, 4, 4), {resized(kFile, 5)}), (Parts{{4, 1}}));
}

// TU-109-14
TEST(ReplacedPartsTest, LeavesNothingOfAWriteToARemovedFile) {
  EXPECT_EQ(remaining(written(kFile, 0, 4),
                      {NamespaceRecord{.entries = {}, .nodes = {}, .removed = {kFile}}}),
            (Parts{}));
}

// TU-109-15
TEST(ReplacedPartsTest, LeavesAWriteBeforeAWriteToAnotherFile) {
  EXPECT_EQ(remaining(written(kFile, 0, 4), {written(kOther, 0, 4)}), (Parts{{0, 4}}));
}

// TU-109-16
TEST(ReplacedPartsTest, LeavesAWriteBeforeChangesThatKeepTheContent) {
  EXPECT_EQ(remaining(written(kFile, 0, 4),
                      {AttributeRecord{.ino = kFile, .change = {}}, AllocateRecord{.ino = kFile}}),
            (Parts{{0, 4}}));
}

// TU-109-17
TEST(ReplacedPartsTest, LeavesThePartsBetweenLaterWrites) {
  EXPECT_EQ(remaining(written(kFile, 0, 20), {written(kFile, 2, 4), written(kFile, 10, 4)}),
            (Parts{{0, 2}, {6, 4}, {14, 6}}));
}

// TU-109-18
TEST(ReplacedPartsTest, IgnoresLaterWritesOutsideTheRange) {
  EXPECT_EQ(remaining(written(kFile, 8, 4), {written(kFile, 0, 4), written(kFile, 20, 4)}),
            (Parts{{8, 4}}));
}

}  // namespace
}  // namespace rurifs
