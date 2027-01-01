#include "rurifs/fs/dirty_layer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rurifs/fs/metadata_tree.hpp"
#include "support/fixture/recording_journal_sink.hpp"

namespace rurifs {
namespace {

constexpr Ino kIno = 5;

std::vector<std::byte> filled(std::size_t length, std::uint8_t value) {
  return std::vector<std::byte>(length, std::byte{value});
}

// バージョンを持たない保持者。区間だけを確かめるテストが使う。
const SnapshotSource& no_version() {
  static const SnapshotSource source;
  return source;
}

void put(DirtyLayer& layer, Ino ino, std::uint64_t offset, std::span<const std::byte> data) {
  static_cast<void>(layer.write(ino, offset, data));
}

InodeAttr attr_of(Ino ino, std::uint64_t size) {
  InodeAttr attr;
  attr.ino = ino;
  attr.size = size;
  return attr;
}

using Step = DirtyLayer::DirtyStep;

Step step_of(Step::Kind kind, std::uint64_t first, std::uint64_t second,
             std::vector<std::byte> content = {}) {
  return Step{.kind = kind, .first = first, .second = second, .content = std::move(content)};
}

// 手順 1 つの編集。公開するバージョンは見ない。
void edit(DirtyLayer& layer, Ino ino, const Step& step) {
  SnapshotSource source;
  layer.edit(ino, std::vector<Step>{step}, source, nullptr, std::nullopt);
}

// TU-85-01
TEST(DirtyLayerTest, HasNothingBeforeAnyWrite) {
  // Given
  const DirtyLayer layer;

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());

  // Then
  EXPECT_TRUE(view.pieces.empty());
  EXPECT_EQ(view.end, 0U);
  EXPECT_EQ(layer.end_of(kIno, no_version()).end, 0U);
}

// TU-85-02
TEST(DirtyLayerTest, ReturnsAWrittenRange) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 10, filled(5, 0xA1));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());

  // Then
  ASSERT_EQ(view.pieces.size(), 1U);
  EXPECT_EQ(view.pieces[0].offset, 10U);
  EXPECT_EQ(view.pieces[0].bytes, filled(5, 0xA1));
  EXPECT_EQ(view.end, 15U);
}

// TU-85-03
TEST(DirtyLayerTest, LetsALaterWriteOverwriteAnOverlappingRange) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 10, filled(5, 0xA1));
  put(layer, kIno, 12, filled(5, 0xB2));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());

  // Then
  ASSERT_EQ(view.pieces.size(), 2U);
  EXPECT_EQ(view.pieces[0].offset, 10U);
  std::vector<std::byte> expected = filled(5, 0xA1);
  std::ranges::fill(std::span{expected}.subspan(2), std::byte{0xB2});
  EXPECT_EQ(view.pieces[0].bytes, expected);
  EXPECT_EQ(view.pieces[1].offset, 15U);
  EXPECT_EQ(view.pieces[1].bytes, filled(2, 0xB2));
}

// TU-85-04
TEST(DirtyLayerTest, KeepsSeparateRangesInOrder) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 20, filled(5, 0xA1));
  put(layer, kIno, 0, filled(5, 0xB2));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());

  // Then
  ASSERT_EQ(view.pieces.size(), 2U);
  EXPECT_EQ(view.pieces[0].offset, 0U);
  EXPECT_EQ(view.pieces[1].offset, 20U);
  EXPECT_EQ(view.end, 25U);
}

// TU-85-05
TEST(DirtyLayerTest, KeepsAdjacentRangesApart) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(5, 0xA1));
  put(layer, kIno, 5, filled(5, 0xB2));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());

  // Then
  ASSERT_EQ(view.pieces.size(), 2U);
  EXPECT_EQ(view.pieces[0].offset, 0U);
  EXPECT_EQ(view.pieces[0].bytes, filled(5, 0xA1));
  EXPECT_EQ(view.pieces[1].offset, 5U);
  EXPECT_EQ(view.pieces[1].bytes, filled(5, 0xB2));
}

// TU-85-06
TEST(DirtyLayerTest, FillsGapsBetweenRangesThatAWriteTouches) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(5, 0xA1));
  put(layer, kIno, 10, filled(5, 0xA1));
  put(layer, kIno, 20, filled(5, 0xA1));
  put(layer, kIno, 3, filled(20, 0xB2));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());

  // Then
  ASSERT_EQ(view.pieces.size(), 5U);
  std::vector<std::byte> joined;
  for (std::size_t index = 0; index < view.pieces.size(); ++index) {
    EXPECT_EQ(view.pieces[index].offset, index * 5);
    EXPECT_EQ(view.pieces[index].bytes.size(), 5U);
    joined.insert(joined.end(), view.pieces[index].bytes.begin(), view.pieces[index].bytes.end());
  }
  std::vector<std::byte> expected = filled(25, 0xA1);
  std::ranges::fill(std::span{expected}.subspan(3, 20), std::byte{0xB2});
  EXPECT_EQ(joined, expected);
}

// TU-85-07
TEST(DirtyLayerTest, CutsARangeToTheRequest) {
  // Given
  DirtyLayer layer;
  std::vector<std::byte> data(10);
  for (std::size_t index = 0; index < data.size(); ++index) {
    data[index] = static_cast<std::byte>(index);
  }
  put(layer, kIno, 10, data);

  // When
  const DirtyLayer::View view = layer.collect(kIno, 12, 5, no_version());

  // Then
  ASSERT_EQ(view.pieces.size(), 1U);
  EXPECT_EQ(view.pieces[0].offset, 12U);
  EXPECT_EQ(view.pieces[0].bytes, std::vector<std::byte>(data.begin() + 2, data.begin() + 7));
}

// TU-85-08
TEST(DirtyLayerTest, KeepsFilesApart) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(5, 0xA1));

  // When
  const DirtyLayer::View view = layer.collect(kIno + 1, 0, 100, no_version());

  // Then
  EXPECT_TRUE(view.pieces.empty());
  EXPECT_EQ(layer.end_of(kIno + 1, no_version()).end, 0U);
}

// TU-85-09
TEST(DirtyLayerTest, IgnoresAnEmptyWrite) {
  // Given
  DirtyLayer layer;

  // When
  put(layer, kIno, 10, {});

  // Then
  EXPECT_EQ(layer.end_of(kIno, no_version()).end, 0U);
}

// TU-85-10
TEST(DirtyLayerTest, ReturnsNoPieceForARequestAfterTheRanges) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(5, 0xA1));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 10, 5, no_version());

  // Then
  EXPECT_TRUE(view.pieces.empty());
  EXPECT_EQ(view.end, 5U);
}

// TU-85-11
TEST(DirtyLayerTest, LeavesOutARangeAfterTheRequest) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(5, 0xA1));
  put(layer, kIno, 50, filled(5, 0xB2));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 10, no_version());

  // Then
  ASSERT_EQ(view.pieces.size(), 1U);
  EXPECT_EQ(view.pieces[0].offset, 0U);
}

// TU-85-12
TEST(DirtyLayerTest, OverwritesInsideARangeWithoutSplittingIt) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(100, 0xA1));
  put(layer, kIno, 40, filled(10, 0xB2));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());

  // Then
  ASSERT_EQ(view.pieces.size(), 1U);
  EXPECT_EQ(view.pieces[0].offset, 0U);
  std::vector<std::byte> expected = filled(100, 0xA1);
  std::ranges::fill(std::span{expected}.subspan(40, 10), std::byte{0xB2});
  EXPECT_EQ(view.pieces[0].bytes, expected);
}

// ルートだけのバージョン。スナップショットが今のバージョンを指すかを確かめるテストが使う。
std::shared_ptr<const MetadataTree> root_only() {
  InodeAttr attr;
  attr.ino = kRootIno;
  attr.kind = FileKind::kDirectory;
  auto root = std::make_shared<const Node>(attr, std::vector<DirEntry>{}, EmbeddedData{}, 0, false,
                                           nullptr);
  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes;
  nodes.emplace(kRootIno, root);
  return std::make_shared<const MetadataTree>(std::move(nodes), std::move(root));
}

// steady_clock が進むまで待つ。2 つの書き込みの時刻を違えるため。
void wait_for_clock_to_advance() {
  const DirtyLayer::Clock::time_point start = DirtyLayer::Clock::now();
  while (DirtyLayer::Clock::now() == start) {
  }
}

// TU-85-16
TEST(DirtyLayerTest, ReportsOnlyTheFirstWriteToACleanFile) {
  // Given
  DirtyLayer layer;

  // When
  const DirtyLayer::WriteEffect first = layer.write(kIno, 0, filled(5, 0xA1));
  const DirtyLayer::WriteEffect second = layer.write(kIno, 5, filled(5, 0xB2));

  // Then
  EXPECT_TRUE(first.starts_dirty);
  EXPECT_FALSE(second.starts_dirty);
}

// TU-85-17
TEST(DirtyLayerTest, ReportsNothingForAnEmptyWrite) {
  // Given
  DirtyLayer layer;

  // When
  const DirtyLayer::WriteEffect effect = layer.write(kIno, 0, {});

  // Then
  EXPECT_FALSE(effect.starts_dirty);
}

// TU-85-18
TEST(DirtyLayerTest, TakesTheSnapshotWithTheRangesOfAFile) {
  // Given
  const SnapshotSource source(root_only());
  DirtyLayer layer;
  put(layer, kIno, 0, filled(5, 0xA1));

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, source);
  const DirtyLayer::End end = layer.end_of(kIno, source);

  // Then
  EXPECT_EQ(view.snapshot.version(), source.acquire().version());
  EXPECT_EQ(end.snapshot.version(), source.acquire().version());
  EXPECT_EQ(end.end, 5U);
}

// TU-85-19
TEST(DirtyLayerTest, TakesTheSnapshotForAFileWithoutRanges) {
  // Given
  const SnapshotSource source(root_only());
  const DirtyLayer layer;

  // When
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, source);
  const DirtyLayer::End end = layer.end_of(kIno, source);

  // Then
  EXPECT_EQ(view.snapshot.version(), source.acquire().version());
  EXPECT_EQ(end.snapshot.version(), source.acquire().version());
}

// TU-85-20
TEST(DirtyLayerTest, ForgetsRangesEqualToTheFlushedBytes) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(10, 0xA1));

  // When
  layer.forget(kIno, 0, filled(10, 0xA1), DirtyLayer::Clock::now(), 0);

  // Then
  EXPECT_TRUE(layer.collect(kIno, 0, 100, no_version()).pieces.empty());
  EXPECT_EQ(layer.total_bytes(), 0U);
  EXPECT_TRUE(layer.dirty_files().empty());
}

// TU-85-21
TEST(DirtyLayerTest, KeepsBytesThatDifferFromTheFlushedBytes) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(10, 0xA1));
  std::vector<std::byte> flushed = filled(10, 0xA1);
  std::ranges::fill(std::span{flushed}.subspan(3, 3), std::byte{0xB2});

  // When
  layer.forget(kIno, 0, flushed, DirtyLayer::Clock::now(), 0);

  // Then
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());
  ASSERT_EQ(view.pieces.size(), 1U);
  EXPECT_EQ(view.pieces[0].offset, 3U);
  EXPECT_EQ(view.pieces[0].bytes, filled(3, 0xA1));
  EXPECT_EQ(layer.total_bytes(), 3U);
}

// TU-85-22
TEST(DirtyLayerTest, KeepsTheHeadOfARangeOutsideTheFlushedRange) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(10, 0xA1));
  std::vector<std::byte> flushed = filled(10, 0xA1);
  std::ranges::fill(std::span{flushed}.subspan(5), std::byte{0xB2});

  // When
  layer.forget(kIno, 5, flushed, DirtyLayer::Clock::now(), 0);

  // Then
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());
  ASSERT_EQ(view.pieces.size(), 1U);
  EXPECT_EQ(view.pieces[0].offset, 0U);
  EXPECT_EQ(view.pieces[0].bytes, filled(5, 0xA1));
}

// TU-85-23
TEST(DirtyLayerTest, ForgetsEveryRangeThatTheFlushedRangeCovers) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 10, filled(10, 0xA1));
  put(layer, kIno, 30, filled(10, 0xA1));
  std::vector<std::byte> flushed = filled(40, 0x00);
  std::ranges::fill(std::span{flushed}.subspan(10, 10), std::byte{0xA1});
  std::ranges::fill(std::span{flushed}.subspan(30, 10), std::byte{0xA1});

  // When
  layer.forget(kIno, 0, flushed, DirtyLayer::Clock::now(), 0);

  // Then
  EXPECT_TRUE(layer.collect(kIno, 0, 100, no_version()).pieces.empty());
}

// TU-85-24
TEST(DirtyLayerTest, DoesNothingWhenForgettingAnUnwrittenFile) {
  // Given
  DirtyLayer layer;

  // When
  layer.forget(kIno, 0, filled(10, 0xA1), DirtyLayer::Clock::now(), 0);

  // Then
  EXPECT_EQ(layer.total_bytes(), 0U);
  EXPECT_TRUE(layer.dirty_files().empty());
}

// TU-85-25
TEST(DirtyLayerTest, CountsOverlappingBytesOnce) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(10, 0xA1));
  put(layer, kIno, 5, filled(10, 0xB2));

  // When
  const std::uint64_t total = layer.total_bytes();

  // Then
  EXPECT_EQ(total, 15U);
}

// TU-85-26
TEST(DirtyLayerTest, ListsDirtyFilesOldestFirst) {
  // Given
  DirtyLayer layer;
  put(layer, kIno + 1, 0, filled(4, 0xA1));
  wait_for_clock_to_advance();
  put(layer, kIno, 0, filled(6, 0xB2));
  put(layer, kIno + 2, 0, filled(3, 0xC3));
  layer.forget(kIno + 2, 0, filled(3, 0xC3), DirtyLayer::Clock::now(), 0);

  // When
  const std::vector<DirtyLayer::DirtyFile> files = layer.dirty_files();

  // Then
  ASSERT_EQ(files.size(), 2U);
  EXPECT_EQ(files[0].ino, kIno + 1);
  EXPECT_EQ(files[0].bytes, 4U);
  EXPECT_EQ(files[1].ino, kIno);
  EXPECT_EQ(files[1].bytes, 6U);
  EXPECT_LT(files[0].since, files[1].since);
}

// TU-85-27
TEST(DirtyLayerTest, KeepsRangesOutsideTheFlushedRange) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(5, 0xA1));
  put(layer, kIno, 10, filled(5, 0xB2));
  put(layer, kIno, 20, filled(5, 0xC3));
  std::vector<std::byte> flushed = filled(8, 0x00);
  std::ranges::fill(std::span{flushed}.subspan(3), std::byte{0xB2});

  // When
  layer.forget(kIno, 7, flushed, DirtyLayer::Clock::now(), 0);

  // Then
  const DirtyLayer::View view = layer.collect(kIno, 0, 100, no_version());
  ASSERT_EQ(view.pieces.size(), 2U);
  EXPECT_EQ(view.pieces[0].offset, 0U);
  EXPECT_EQ(view.pieces[1].offset, 20U);
}

// TU-85-29
TEST(DirtyLayerTest, ReportsTheOldestRemainingDataAfterPartOfTheFileIsFlushed) {
  // Given
  DirtyLayer layer;
  const DirtyLayer::Clock::time_point round_started = DirtyLayer::Clock::now();
  const std::vector<std::byte> block = filled(kEccBlockSize, 0xA1);
  put(layer, kIno, 0, block);
  wait_for_clock_to_advance();
  const DirtyLayer::Clock::time_point tail_written = DirtyLayer::Clock::now();
  put(layer, kIno, kEccBlockSize, filled(100, 0xB2));

  // When
  layer.forget(kIno, 0, block, round_started, 0);
  const std::vector<DirtyLayer::DirtyFile> files = layer.dirty_files();

  // Then
  ASSERT_EQ(files.size(), 1U);
  EXPECT_EQ(files[0].bytes, 100U);
  EXPECT_GE(files[0].since, tail_written);
}

// TU-85-31
TEST(DirtyLayerTest, ForgetsTheTimeOfAnEccBlockLeftWithoutRanges) {
  // Given
  DirtyLayer layer;
  const DirtyLayer::Clock::time_point round_started = DirtyLayer::Clock::now();
  const std::vector<std::byte> later_block = filled(10, 0xA1);
  put(layer, kIno, kEccBlockSize, later_block);
  wait_for_clock_to_advance();
  const DirtyLayer::Clock::time_point first_block_written = DirtyLayer::Clock::now();
  put(layer, kIno, 0, filled(10, 0xB2));

  // When
  layer.forget(kIno, kEccBlockSize, later_block, round_started, 0);
  const std::vector<DirtyLayer::DirtyFile> files = layer.dirty_files();

  // Then
  ASSERT_EQ(files.size(), 1U);
  EXPECT_GE(files[0].since, first_block_written);
}

// TU-85-32
TEST(DirtyLayerTest, DatesTheDataLeftInAFlushedEccBlockFromTheRoundStart) {
  // Given
  DirtyLayer layer;
  const std::vector<std::byte> flushed = filled(10, 0xA1);
  put(layer, kIno, 0, flushed);
  wait_for_clock_to_advance();
  const DirtyLayer::Clock::time_point round_started = DirtyLayer::Clock::now();
  wait_for_clock_to_advance();
  put(layer, kIno, 10, filled(10, 0xB2));

  // When
  layer.forget(kIno, 0, flushed, round_started, 0);
  const std::vector<DirtyLayer::DirtyFile> files = layer.dirty_files();

  // Then
  ASSERT_EQ(files.size(), 1U);
  EXPECT_EQ(files[0].bytes, 10U);
  EXPECT_EQ(files[0].since, round_started);
}

// TU-85-33
TEST(DirtyLayerTest, HasNoModifiedTimeForAFileNeverWritten) {
  // Given
  const DirtyLayer layer;

  // When
  const std::optional<FileTime> modified = layer.modified_of(kIno);

  // Then
  EXPECT_FALSE(modified.has_value());
}

// TU-85-34
TEST(DirtyLayerTest, KeepsTheNewerModifiedTime) {
  // Given
  DirtyLayer layer;
  const FileTime earlier = FileTime{std::chrono::seconds{100}};
  const FileTime later = FileTime{std::chrono::seconds{200}};
  layer.mark_modified(kIno, later);

  // When
  layer.mark_modified(kIno, earlier);

  // Then
  ASSERT_TRUE(layer.modified_of(kIno).has_value());
  EXPECT_EQ(*layer.modified_of(kIno), later);
}

// TU-85-35
TEST(DirtyLayerTest, ClearsTheModifiedTimeMovedByAnEdit) {
  // Given
  DirtyLayer layer;
  const FileTime time = FileTime{std::chrono::seconds{100}};
  layer.mark_modified(kIno, time);
  SnapshotSource source;

  // When
  layer.edit(kIno, {}, source, nullptr, time);

  // Then
  EXPECT_FALSE(layer.modified_of(kIno).has_value());
}

// TU-85-36
TEST(DirtyLayerTest, PublishesAnEditOfAFileNeverWritten) {
  // Given
  DirtyLayer layer;
  SnapshotSource source;
  auto root = std::make_shared<const Node>(attr_of(kRootIno, 0), std::vector<DirEntry>{},
                                           EmbeddedData{}, 0, false, nullptr);
  auto next = std::make_shared<const MetadataTree>(MetadataTree::NodeMap{{kRootIno, root}}, root);

  // When
  layer.edit(kIno, {}, source, next, std::nullopt);

  // Then
  EXPECT_EQ(source.acquire().version(), next);
  EXPECT_EQ(layer.layout_of(kIno), 0U);
}

// TU-85-37
TEST(DirtyLayerTest, DiscardsTheBytesInARangeAndKeepsTheRest) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(100, 0xA1));

  // When
  edit(layer, kIno, step_of(Step::Kind::kDiscard, 40, 20));

  // Then
  const DirtyLayer::View view = layer.collect(kIno, 0, 200, no_version());
  ASSERT_EQ(view.pieces.size(), 2U);
  EXPECT_EQ(view.pieces[0].offset, 0U);
  EXPECT_EQ(view.pieces[0].bytes.size(), 40U);
  EXPECT_EQ(view.pieces[1].offset, 60U);
  EXPECT_EQ(view.pieces[1].bytes.size(), 40U);
  EXPECT_EQ(layer.total_bytes(), 80U);
}

// TU-85-38
TEST(DirtyLayerTest, DiscardsEverythingAfterAnOffset) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(100, 0xA1));
  put(layer, kIno, kEccBlockSize, filled(10, 0xB2));

  // When
  edit(layer, kIno, step_of(Step::Kind::kDiscard, 50, std::numeric_limits<std::uint64_t>::max()));

  // Then
  EXPECT_EQ(layer.end_of(kIno, no_version()).end, 50U);
  EXPECT_EQ(layer.total_bytes(), 50U);
}

// TU-85-39
TEST(DirtyLayerTest, DiscardsNothingFromAFileNeverWritten) {
  // Given
  DirtyLayer layer;

  // When
  edit(layer, kIno, step_of(Step::Kind::kDiscard, 0, 10));

  // Then
  EXPECT_EQ(layer.total_bytes(), 0U);
}

// TU-85-43
TEST(DirtyLayerTest, KeepsTheBytesWhenTheLayoutChangedAfterTheyWereCollected) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(10, 0xA1));
  const std::uint64_t layout = layer.collect(kIno, 0, 10, no_version()).layout;
  edit(layer, kIno, step_of(Step::Kind::kDiscard, 100, 10));

  // When
  layer.forget(kIno, 0, filled(10, 0xA1), DirtyLayer::Clock::now(), layout);

  // Then
  EXPECT_EQ(layer.total_bytes(), 10U);
}

// TU-85-44
TEST(DirtyLayerTest, KeepsTheLayoutWhenAnEditHasNoSteps) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(10, 0xA1));
  SnapshotSource source;

  // When
  layer.edit(kIno, {}, source, nullptr, std::nullopt);

  // Then
  EXPECT_EQ(layer.layout_of(kIno), 0U);
}

// TU-85-45
TEST(DirtyLayerTest, HasTheFirstLayoutForAFileNeverWritten) {
  const DirtyLayer layer;

  EXPECT_EQ(layer.layout_of(kIno), 0U);
}

// TU-85-46
TEST(DirtyLayerTest, ShowsTheBytesAndTheVersionOfTheSameEdit) {
  // Given
  DirtyLayer layer;
  SnapshotSource source;
  auto root = std::make_shared<const Node>(attr_of(kRootIno, 0), std::vector<DirEntry>{},
                                           EmbeddedData{}, 0, false, nullptr);
  // 偶数回目の編集は区間を捨て、奇数回目は載せる。ノードのサイズに同じ偶奇を入れる。
  std::vector<std::shared_ptr<const MetadataTree>> versions;
  for (std::uint64_t parity = 0; parity < 2; ++parity) {
    auto node = std::make_shared<const Node>(attr_of(kIno, parity), std::vector<DirEntry>{},
                                             EmbeddedData{}, 0, false, nullptr);
    versions.push_back(std::make_shared<const MetadataTree>(
        MetadataTree::NodeMap{{kRootIno, root}, {kIno, node}}, root));
  }
  put(layer, kIno, 0, filled(10, 0xA1));
  source.publish(versions[1]);
  std::atomic<bool> is_stopped{false};
  std::atomic<int> mismatches{0};

  // When
  std::thread reader([&layer, &source, &is_stopped, &mismatches] {
    while (!is_stopped.load()) {
      const DirtyLayer::View view = layer.collect(kIno, 0, 10, source);
      if (view.pieces.size() != view.snapshot.node(kIno)->attr().size) {
        ++mismatches;
      }
    }
  });
  for (int round = 0; round < 2000; ++round) {
    layer.edit(kIno, std::vector<Step>{step_of(Step::Kind::kDiscard, 0, 10)}, source, versions[0],
               std::nullopt);
    layer.edit(kIno, std::vector<Step>{step_of(Step::Kind::kZero, 0, 10)}, source, versions[1],
               std::nullopt);
  }
  is_stopped.store(true);
  reader.join();

  // Then
  EXPECT_EQ(mismatches.load(), 0);
}

// TU-85-47
TEST(DirtyLayerTest, FillsOnlyTheGapsAroundTheExistingBytes) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 3, filled(3, 0xA1));

  // When
  edit(layer, kIno, step_of(Step::Kind::kFill, 0, 0, filled(10, 0xB2)));

  // Then
  std::vector<std::byte> expected = filled(10, 0xB2);
  std::ranges::fill(std::span{expected}.subspan(3, 3), std::byte{0xA1});
  std::vector<std::byte> actual;
  for (const DirtyLayer::Piece& piece : layer.collect(kIno, 0, 10, no_version()).pieces) {
    actual.insert(actual.end(), piece.bytes.begin(), piece.bytes.end());
  }
  EXPECT_EQ(actual, expected);
  EXPECT_EQ(layer.total_bytes(), 10U);
}

// TU-85-48
TEST(DirtyLayerTest, KeepsAModifiedTimeNewerThanTheOneMoved) {
  // Given
  DirtyLayer layer;
  const FileTime newer = FileTime{std::chrono::seconds{200}};
  layer.mark_modified(kIno, newer);
  SnapshotSource source;

  // When
  layer.edit(kIno, {}, source, nullptr, FileTime{std::chrono::seconds{100}});

  // Then
  EXPECT_EQ(layer.modified_of(kIno), newer);
}

// TU-85-49
TEST(DirtyLayerTest, OverwritesTheBytesWithZeros) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 0, filled(10, 0xA1));

  // When
  edit(layer, kIno, step_of(Step::Kind::kZero, 2, 5));

  // Then
  std::vector<std::byte> expected = filled(10, 0xA1);
  std::ranges::fill(std::span{expected}.subspan(2, 3), std::byte{0});
  const DirtyLayer::View view = layer.collect(kIno, 0, 10, no_version());
  ASSERT_EQ(view.pieces.size(), 1U);
  EXPECT_EQ(view.pieces[0].bytes, expected);
}

// TU-85-50
TEST(DirtyLayerTest, FillsNothingWhenThereIsNoGap) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 3, filled(3, 0xA1));

  // When
  edit(layer, kIno, step_of(Step::Kind::kFill, 4, 0, filled(2, 0xB2)));

  // Then
  const DirtyLayer::View view = layer.collect(kIno, 0, 10, no_version());
  ASSERT_EQ(view.pieces.size(), 1U);
  EXPECT_EQ(view.pieces[0].bytes, filled(3, 0xA1));
}

// TU-85-51
TEST(DirtyLayerTest, FillsARangeBeforeTheExistingBytes) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 8, filled(2, 0xA1));

  // When
  edit(layer, kIno, step_of(Step::Kind::kFill, 0, 0, filled(4, 0xB2)));

  // Then
  const DirtyLayer::View view = layer.collect(kIno, 0, 20, no_version());
  ASSERT_EQ(view.pieces.size(), 2U);
  EXPECT_EQ(view.pieces[0].bytes, filled(4, 0xB2));
  EXPECT_EQ(view.pieces[1].offset, 8U);
}

AttrChange size_change(std::uint64_t size) {
  AttrChange change;
  change.size = size;
  return change;
}

AttrChange mode_change(std::uint32_t mode) {
  AttrChange change;
  change.mode = mode;
  return change;
}

// TU-85-52
TEST(DirtyLayerTest, WritesTheWrittenDataToTheJournal) {
  // Given
  DirtyLayer layer;
  fixture::RecordingJournalSink journal;
  layer.set_journal(&journal);

  // When
  put(layer, kIno, 7, filled(3, 0xA1));

  // Then
  const std::vector<DataRecord> records = journal.of<DataRecord>();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].ino, kIno);
  EXPECT_EQ(records[0].offset, 7U);
  EXPECT_EQ(records[0].bytes, filled(3, 0xA1));
}

// TU-85-53
TEST(DirtyLayerTest, WritesNothingForAnEmptyWrite) {
  // Given
  DirtyLayer layer;
  fixture::RecordingJournalSink journal;
  layer.set_journal(&journal);

  // When
  put(layer, kIno, 7, {});

  // Then
  EXPECT_TRUE(journal.records().empty());
}

// TU-85-54
TEST(DirtyLayerTest, WritesTheEditRecordAfterTheSteps) {
  // Given
  DirtyLayer layer;
  fixture::RecordingJournalSink journal;
  layer.set_journal(&journal);
  put(layer, kIno, 0, filled(10, 0xA1));
  SnapshotSource source;
  const ChangeRecord record = AttributeRecord{.ino = kIno, .change = size_change(4)};

  // When
  layer.edit(kIno, std::vector<Step>{step_of(Step::Kind::kDiscard, 4, 6)}, source, nullptr,
             std::nullopt, &record);

  // Then
  const std::vector<AttributeRecord> records = journal.of<AttributeRecord>();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].change.size, std::optional<std::uint64_t>{4});
  EXPECT_EQ(journal.records().size(), 2U);
}

// TU-85-55
TEST(DirtyLayerTest, WritesTheEditRecordOfAFileWithoutDirtyData) {
  // Given
  DirtyLayer layer;
  fixture::RecordingJournalSink journal;
  layer.set_journal(&journal);
  SnapshotSource source;
  const ChangeRecord record = AttributeRecord{.ino = kIno, .change = mode_change(0600)};

  // When
  layer.edit(kIno, {}, source, nullptr, std::nullopt, &record);

  // Then
  EXPECT_EQ(journal.of<AttributeRecord>().size(), 1U);
  EXPECT_TRUE(layer.dirty_files().empty());
}

// TU-85-56
TEST(DirtyLayerTest, WritesNoRecordForAnEditWithoutOne) {
  // Given
  DirtyLayer layer;
  fixture::RecordingJournalSink journal;
  layer.set_journal(&journal);
  put(layer, kIno, 0, filled(10, 0xA1));

  // When
  edit(layer, kIno, step_of(Step::Kind::kDiscard, 4, 6));

  // Then
  EXPECT_EQ(journal.records().size(), 1U);
}

// TU-85-57
TEST(DirtyLayerTest, IgnoresTheRecordWithoutAJournal) {
  // Given
  DirtyLayer layer;
  SnapshotSource source;
  const ChangeRecord record = AttributeRecord{.ino = kIno, .change = mode_change(0600)};

  // When
  layer.edit(kIno, {}, source, nullptr, std::nullopt, &record);

  // Then
  EXPECT_EQ(layer.layout_of(kIno), 0U);
  EXPECT_TRUE(layer.dirty_files().empty());
}

// TU-85-58
TEST(DirtyLayerTest, ListsEveryRangeWithoutItsContent) {
  // Given
  DirtyLayer layer;
  put(layer, kIno, 30, filled(10, 2));
  put(layer, kIno, 10, filled(5, 1));

  // When
  const DirtyLayer::Ranges found = layer.ranges_of(kIno, no_version());

  // Then
  ASSERT_EQ(found.ranges.size(), 2U);
  EXPECT_EQ(found.ranges[0].offset, 10U);
  EXPECT_EQ(found.ranges[0].length, 5U);
  EXPECT_EQ(found.ranges[1].offset, 30U);
  EXPECT_EQ(found.ranges[1].length, 10U);
  EXPECT_EQ(found.end, 40U);
}

// TU-85-59
TEST(DirtyLayerTest, ListsNoRangesForAFileWithoutWrites) {
  // Given
  const DirtyLayer layer;
  SnapshotSource source;
  const std::shared_ptr<const MetadataTree> version = root_only();
  source.publish(version);

  // When
  const DirtyLayer::Ranges found = layer.ranges_of(kIno, source);

  // Then
  EXPECT_TRUE(found.ranges.empty());
  EXPECT_EQ(found.end, 0U);
  EXPECT_EQ(found.snapshot.version(), version);
}

DirtyLayer::Next next_of_two_ranges(std::uint64_t offset) {
  DirtyLayer layer;
  put(layer, kIno, 10, filled(10, 1));
  put(layer, kIno, 30, filled(10, 2));
  return layer.next_range(kIno, offset, no_version());
}

// TU-85-60
TEST(DirtyLayerTest, FindsTheRangeContainingTheOffset) {
  // When
  const DirtyLayer::Next next = next_of_two_ranges(15);

  // Then
  EXPECT_EQ(next.begin, 10U);
  EXPECT_EQ(next.stop, 20U);
  EXPECT_EQ(next.end, 40U);
}

// TU-85-61
TEST(DirtyLayerTest, FindsTheRangeAfterTheOffset) {
  // When
  const DirtyLayer::Next next = next_of_two_ranges(20);

  // Then
  EXPECT_EQ(next.begin, 30U);
  EXPECT_EQ(next.stop, 40U);
}

// TU-85-62
TEST(DirtyLayerTest, FindsNoRangeAfterTheLastOne) {
  // When
  const DirtyLayer::Next next = next_of_two_ranges(40);

  // Then
  EXPECT_EQ(next.begin, std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(next.stop, std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(next.end, 40U);
}

// TU-85-63
TEST(DirtyLayerTest, FindsNoRangeForAFileWithoutWrites) {
  // Given
  const DirtyLayer layer;
  SnapshotSource source;
  const std::shared_ptr<const MetadataTree> version = root_only();
  source.publish(version);

  // When
  const DirtyLayer::Next next = layer.next_range(kIno, 0, source);

  // Then
  EXPECT_EQ(next.begin, std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(next.end, 0U);
  EXPECT_EQ(next.snapshot.version(), version);
}

// TU-85-64
TEST(DirtyLayerTest, CountsTheEccBlocksThatHoldDirtyData) {
  // Given
  DirtyLayer layer;
  SnapshotSource source;
  source.publish(root_only());
  const std::vector<std::byte> data(10);
  static_cast<void>(layer.write(kIno, 0, data));
  static_cast<void>(layer.write(kIno, 100, data));
  static_cast<void>(layer.write(kIno, std::uint64_t{3} * kEccBlockSize, data));
  static_cast<void>(layer.write(kIno + 1, 0, data));
  const std::uint64_t written = layer.touched_ecc_blocks();

  // When
  layer.forget(kIno, std::uint64_t{3} * kEccBlockSize, data, DirtyLayer::Clock::now(), 0);
  const std::uint64_t flushed = layer.touched_ecc_blocks();
  const std::vector<DirtyLayer::DirtyStep> discard{
      DirtyLayer::DirtyStep{.kind = DirtyLayer::DirtyStep::Kind::kDiscard,
                            .first = 0,
                            .second = kEccBlockSize,
                            .content = {}}};
  layer.edit(kIno, discard, source, root_only(), std::nullopt);

  // Then
  EXPECT_EQ(written, 3U);
  EXPECT_EQ(flushed, 2U);
  EXPECT_EQ(layer.touched_ecc_blocks(), 1U);
}

// TU-85-65
TEST(DirtyLayerTest, ListsTheEccBlocksZeroedByAnEdit) {
  // Given
  DirtyLayer layer;

  // When
  edit(layer, kIno, step_of(Step::Kind::kZero, (2 * kEccBlockSize) - 10, (2 * kEccBlockSize) + 10));

  // Then
  EXPECT_EQ(layer.ranges_of(kIno, no_version()).covering, (std::vector<std::uint64_t>{1, 2}));
}

// TU-85-66
TEST(DirtyLayerTest, ListsTheEccBlockFilledByAnEdit) {
  // Given
  DirtyLayer layer;

  // When
  edit(layer, kIno, step_of(Step::Kind::kFill, std::uint64_t{3} * kEccBlockSize, 0, filled(10, 0)));

  // Then
  EXPECT_EQ(layer.ranges_of(kIno, no_version()).covering, (std::vector<std::uint64_t>{3}));
}

// TU-85-67
TEST(DirtyLayerTest, DoesNotListTheEccBlocksOfAWrite) {
  // Given
  DirtyLayer layer;

  // When
  put(layer, kIno, 0, filled(10, 0xA1));

  // Then
  EXPECT_TRUE(layer.ranges_of(kIno, no_version()).covering.empty());
}

// TU-85-68
TEST(DirtyLayerTest, UnlistsAnEccBlockOnceItsDataIsWritten) {
  // Given
  DirtyLayer layer;
  edit(layer, kIno, step_of(Step::Kind::kZero, 0, 10));
  edit(layer, kIno, step_of(Step::Kind::kZero, kEccBlockSize, kEccBlockSize + 10));

  // When
  layer.forget(kIno, 0, filled(10, 0), DirtyLayer::Clock::now(), layer.layout_of(kIno));

  // Then
  EXPECT_EQ(layer.ranges_of(kIno, no_version()).covering, (std::vector<std::uint64_t>{1}));
}

// TU-85-69
TEST(DirtyLayerTest, UnlistsAnEccBlockOnceItsDataIsDiscarded) {
  // Given
  DirtyLayer layer;
  edit(layer, kIno, step_of(Step::Kind::kZero, 0, 10));
  edit(layer, kIno, step_of(Step::Kind::kZero, kEccBlockSize, kEccBlockSize + 10));

  // When
  edit(layer, kIno, step_of(Step::Kind::kDiscard, 0, kEccBlockSize));

  // Then
  EXPECT_EQ(layer.ranges_of(kIno, no_version()).covering, (std::vector<std::uint64_t>{1}));
}

// TU-85-70
TEST(DirtyLayerTest, KeepsAnEccBlockListedWhileSomeOfItsDataRemains) {
  // Given
  DirtyLayer layer;
  edit(layer, kIno, step_of(Step::Kind::kZero, 0, 10));

  // When
  edit(layer, kIno, step_of(Step::Kind::kDiscard, 5, kEccBlockSize));

  // Then
  EXPECT_EQ(layer.ranges_of(kIno, no_version()).covering, (std::vector<std::uint64_t>{0}));
}

// 区間が ranges で、covering のブロックが載っているもの。
DirtyLayer::Ranges ranges_with(std::vector<ByteRange> ranges,
                               std::vector<std::uint64_t> covering = {}) {
  DirtyLayer::Ranges before;
  before.end = ranges.empty() ? 0 : ranges.back().offset + ranges.back().length;
  before.ranges = std::move(ranges);
  before.covering = std::move(covering);
  return before;
}

// 区間を {位置, 長さ} の列にする。
std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs_of(const DirtyLayer::Ranges& ranges) {
  std::vector<std::pair<std::uint64_t, std::uint64_t>> pairs;
  pairs.reserve(ranges.ranges.size());
  for (const ByteRange& range : ranges.ranges) {
    pairs.emplace_back(range.offset, range.length);
  }
  return pairs;
}

DirtyLayer::Ranges applied(DirtyLayer::Ranges before, const Step& step) {
  return DirtyLayer::apply_steps(std::move(before), std::vector<Step>{step});
}

// TU-85-71
TEST(DirtyLayerTest, CutsTheCopiedRangesAtADiscard) {
  // Given
  const DirtyLayer::Ranges before = ranges_with({ByteRange{10, 10}, ByteRange{30, 10}});

  // When
  const DirtyLayer::Ranges after =
      applied(before, step_of(Step::Kind::kDiscard, 15, std::numeric_limits<std::uint64_t>::max()));

  // Then
  EXPECT_EQ(pairs_of(after), (std::vector<std::pair<std::uint64_t, std::uint64_t>>{{10, 5}}));
  EXPECT_EQ(after.end, 15U);
}

// TU-85-72
TEST(DirtyLayerTest, AddsAZeroedRangeAndItsEccBlocksToTheCopiedRanges) {
  // Given
  const DirtyLayer::Ranges before = ranges_with({});

  // When
  const DirtyLayer::Ranges after =
      applied(before, step_of(Step::Kind::kZero, kEccBlockSize - 10, kEccBlockSize + 10));

  // Then
  EXPECT_EQ(pairs_of(after),
            (std::vector<std::pair<std::uint64_t, std::uint64_t>>{{kEccBlockSize - 10, 20}}));
  EXPECT_EQ(after.covering, (std::vector<std::uint64_t>{0, 1}));
}

// TU-85-73
TEST(DirtyLayerTest, JoinsAFilledRangeToTheCopiedRanges) {
  // Given
  const DirtyLayer::Ranges before = ranges_with({ByteRange{10, 10}});

  // When
  const DirtyLayer::Ranges after =
      applied(before, step_of(Step::Kind::kFill, 15, 0, filled(15, 0)));

  // Then
  EXPECT_EQ(pairs_of(after), (std::vector<std::pair<std::uint64_t, std::uint64_t>>{{10, 20}}));
  EXPECT_EQ(after.covering, (std::vector<std::uint64_t>{0}));
}

// TU-85-74
TEST(DirtyLayerTest, UnlistsAnEccBlockDiscardedFromTheCopiedRanges) {
  // Given
  const DirtyLayer::Ranges before = ranges_with({ByteRange{0, 10}}, {0});

  // When
  const DirtyLayer::Ranges after = applied(before, step_of(Step::Kind::kDiscard, 0, kEccBlockSize));

  // Then
  EXPECT_TRUE(after.covering.empty());
}

// TU-85-75
TEST(DirtyLayerTest, UnlistsADiscardedEccBlockBeforeARemainingRange) {
  // Given
  constexpr std::uint64_t kNext = kEccBlockSize;
  const DirtyLayer::Ranges before = ranges_with({ByteRange{0, 10}, ByteRange{kNext, 10}}, {0});

  // When
  const DirtyLayer::Ranges after = applied(before, step_of(Step::Kind::kDiscard, 0, kEccBlockSize));

  // Then
  EXPECT_TRUE(after.covering.empty());
  EXPECT_EQ(pairs_of(after), (std::vector<std::pair<std::uint64_t, std::uint64_t>>{{kNext, 10}}));
}

// TU-85-76
TEST(DirtyLayerTest, GivesTheOldestTimeOfAFile) {
  DirtyLayer layer;
  const std::vector<std::byte> data(10);
  static_cast<void>(layer.write(5, 0, data));
  const auto between = DirtyLayer::Clock::now();
  static_cast<void>(layer.write(5, kEccBlockSize, data));

  ASSERT_TRUE(layer.since_of(5).has_value());
  EXPECT_LE(*layer.since_of(5), between);
}

// TU-85-77
TEST(DirtyLayerTest, GivesNoTimeForAFileWithoutDirtyData) {
  DirtyLayer layer;
  const std::vector<std::byte> data(10);
  static_cast<void>(layer.write(5, 0, data));
  layer.forget(5, 0, data, DirtyLayer::Clock::now(), layer.layout_of(5));

  EXPECT_FALSE(layer.since_of(5).has_value());
}

// TU-85-78
TEST(DirtyLayerTest, GivesNoTimeForAFileThatWasNeverWritten) {
  const DirtyLayer layer;

  EXPECT_FALSE(layer.since_of(5).has_value());
}

}  // namespace
}  // namespace rurifs
