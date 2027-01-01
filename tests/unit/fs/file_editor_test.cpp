#include "rurifs/fs/file_editor.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/posix_acl.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/udf/xattr_space.hpp"
#include "support/fixture/bdr_flush_harness.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/recording_journal_sink.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::BdrHarness;
using fixture::BdrVolume;
using fixture::Harness;
using fixture::kFileIno;
using fixture::MountedVolume;
using fixture::pattern_of;
using fixture::prepared;
using fixture::WritableVolume;

constexpr Ino kDirIno = fixture::kDirUniqueId + 2;
constexpr std::uint64_t kBlock = kLogicalBlockSize;

struct Edited {
  explicit Edited(std::uint64_t blocks = fixture::kRoomyDiscBlocks,
                  std::uint32_t max_extents = 65536)
      : volume(blocks),
        mounted(prepared(volume)),
        harness(std::make_unique<Harness>(volume, std::move(*mounted))),
        editor(harness->source, harness->dirty, harness->writer, harness->committer, harness->space,
               harness->fs, harness->statistics, max_extents) {}

  [[nodiscard]] InodeAttr attr(Ino ino = kFileIno) const {
    const Result<InodeAttr> result = harness->fs.getattr(harness->source.acquire(), ino);
    const InodeAttr* value = result.value_or_null();
    return value == nullptr ? InodeAttr{} : *value;
  }

  [[nodiscard]] std::vector<FileExtent> extents() const {
    const auto* value = harness->extents();
    return value == nullptr ? std::vector<FileExtent>{} : *value;
  }

  [[nodiscard]] bool flushed() const {
    const Result<void> finished = harness->flusher.finish();
    return finished.error_if_failed() == nullptr;
  }

  WritableVolume volume;
  std::optional<MountedVolume> mounted;
  std::unique_ptr<Harness> harness;
  FileEditor editor;
};

AttrChange size_of(std::uint64_t size) {
  AttrChange change;
  change.size = size;
  return change;
}

ErrorCode code_of(const Result<void>& result) {
  const Error* error = result.error_if_failed();
  return error == nullptr ? ErrorCode::kDeviceIo : error->code;
}

FileTime now_in_microseconds() {
  return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
}

// `ino` のノードを、属性と内容と拡張属性を差し替えたノードにして公開する。
void replace_node(fixture::Harness& harness, Ino ino, const FileContent& content,
                  std::uint64_t size, std::shared_ptr<const ExtendedAttributeSpaces> spaces) {
  const Snapshot snap = harness.source.acquire();
  InodeAttr attr = snap.node(ino)->attr();
  attr.size = size;
  const std::array<std::shared_ptr<const Node>, 1> replaced{
      std::make_shared<const Node>(attr, std::vector<DirEntry>{}, content, size, false,
                                   std::move(spaces), snap.node(ino)->icb())};
  harness.source.publish(
      std::make_shared<const MetadataTree>(snap.version()->with_nodes(replaced)));
}

// TU-88-01
TEST(FileEditorTest, ShrinksAFileAndDiscardsTheDirtyDataBeyond) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(100, 0x11)));

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(40));

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->size, 40U);
  EXPECT_EQ(edited.harness->read(0, 100), pattern_of(40, 0x11));
  EXPECT_EQ(edited.harness->dirty.total_bytes(), 40U);
}

// TU-88-02
TEST(FileEditorTest, GrowsAFileWithAHoleThatReadsAsZeros) {
  // Given
  Edited edited;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(3 * kBlock));

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->size, 3 * kBlock);
  EXPECT_EQ(edited.harness->read(0, 3 * kBlock), std::vector<std::byte>(3 * kBlock));
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_EQ(extents.size(), 1U);
  EXPECT_EQ(extents[0].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(edited.harness->dirty.total_bytes(), 0U);
}

// TU-88-03
TEST(FileEditorTest, ExtendsAPartialRecordedTailToTheBlockBoundaryWhenGrowing) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(100, 0x12)));
  ASSERT_TRUE(edited.flushed());

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(3 * kBlock));

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_EQ(extents.size(), 2U);
  EXPECT_EQ(extents[0].kind, ExtentKind::kRecorded);
  EXPECT_EQ(extents[0].length, kBlock);
  EXPECT_EQ(extents[1].kind, ExtentKind::kNotAllocated);
  std::vector<std::byte> expected = pattern_of(100, 0x12);
  expected.resize(3 * kBlock);
  EXPECT_EQ(edited.harness->read(0, 3 * kBlock), expected);
}

// TU-88-04
TEST(FileEditorTest, ChangesThePermissionsAndTheAttributeTime) {
  // Given
  Edited edited;
  const InodeAttr original = edited.attr();
  const FileTime before = now_in_microseconds();
  AttrChange change;
  change.mode = 0100640U;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->mode & 0777U, 0640U);
  EXPECT_GE(result.value_or_null()->times.attribute, before);
  EXPECT_EQ(result.value_or_null()->times.modify, original.times.modify);
  EXPECT_EQ(result.value_or_null()->times.access, original.times.access);
}

// TU-88-05
TEST(FileEditorTest, ChangesTheOwnerAndTheGroup) {
  // Given
  Edited edited;
  const InodeAttr original = edited.attr();
  AttrChange change;
  change.uid = 1000;
  change.gid = 100;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->uid, 1000U);
  EXPECT_EQ(result.value_or_null()->gid, 100U);
  EXPECT_EQ(result.value_or_null()->times.modify, original.times.modify);
  EXPECT_EQ(result.value_or_null()->times.access, original.times.access);
}

// TU-88-06
TEST(FileEditorTest, SetsTheGivenAccessAndModificationTimes) {
  // Given
  Edited edited;
  const FileTime point = FileTime{std::chrono::sys_days{std::chrono::year{2020} / 1 / 2}};
  const FileTime before = now_in_microseconds();
  AttrChange change;
  change.access = point;
  change.modify = point + std::chrono::hours{1};

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->times.access, point);
  EXPECT_EQ(result.value_or_null()->times.modify, point + std::chrono::hours{1});
  EXPECT_GE(result.value_or_null()->times.attribute, before);
}

// TU-88-07
TEST(FileEditorTest, SetsTheThreeTimesOnASizeChange) {
  // Given
  Edited edited;
  const FileTime before = now_in_microseconds();

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(10));

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  const Timestamps& times = result.value_or_null()->times;
  EXPECT_GE(times.modify, before);
  EXPECT_EQ(times.access, times.modify);
  EXPECT_EQ(times.attribute, times.modify);
}

// TU-88-08
TEST(FileEditorTest, ChangesThePermissionsOfADirectory) {
  // Given
  Edited edited;
  AttrChange change;
  change.mode = 040700U;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kDirIno, change);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->mode & 0777U, 0700U);
  EXPECT_FALSE(edited.harness->source.acquire().node(kDirIno)->children().empty());
}

// TU-88-09
TEST(FileEditorTest, RefusesToResizeADirectory) {
  // Given
  Edited edited;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kDirIno, size_of(0));

  // Then
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kIsDirectory);
}

// file のノードを、リンク先が target のシンボリックリンクに差し替えて公開する。
void make_file_a_symlink(fixture::Harness& harness) {
  const Snapshot snap = harness.source.acquire();
  InodeAttr attr = snap.node(kFileIno)->attr();
  attr.kind = FileKind::kSymlink;
  const std::array<std::shared_ptr<const Node>, 1> replaced{
      std::make_shared<const Node>(attr, std::vector<DirEntry>{}, SymlinkTarget{"target"}, 0, false,
                                   nullptr, snap.node(kFileIno)->icb())};
  harness.source.publish(
      std::make_shared<const MetadataTree>(snap.version()->with_nodes(replaced)));
}

constexpr FileTime kPastAccess{std::chrono::microseconds{1'500'000'000'000'001}};
constexpr FileTime kPastModify{std::chrono::microseconds{1'400'000'000'000'002}};

// TU-88-10
TEST(FileEditorTest, ChangesTheTimesOfASymlink) {
  // Given
  Edited edited;
  make_file_a_symlink(*edited.harness);
  AttrChange change;
  change.access = kPastAccess;
  change.modify = kPastModify;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->times.access, kPastAccess);
  EXPECT_EQ(result.value_or_null()->times.modify, kPastModify);
}

// TU-88-11
TEST(FileEditorTest, ReportsAnUnknownInode) {
  // Given
  Edited edited;

  // When
  const Result<InodeAttr> attributes = edited.editor.set_attributes(999999, size_of(0));
  const Result<void> allocated = edited.editor.allocate(999999, FallocateMode::kReserve, 0, kBlock);

  // Then
  ASSERT_NE(attributes.error_if_failed(), nullptr);
  EXPECT_EQ(attributes.error_if_failed()->code, ErrorCode::kNotFound);
  EXPECT_EQ(code_of(allocated), ErrorCode::kNotFound);
}

// TU-88-12
TEST(FileEditorTest, ReservesBlocksAndGrowsTheFile) {
  // Given
  Edited edited;
  const std::uint64_t free_before = edited.harness->committer.free_space().physical.free_blocks();
  const std::uint64_t usable_before = edited.harness->fs.statfs().free_blocks;

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserve, 0, 3 * kBlock);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(edited.attr().size, 3 * kBlock);
  EXPECT_EQ(edited.attr().blocks, 3 * kBlock / 512);
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_EQ(extents.size(), 1U);
  EXPECT_EQ(extents[0].kind, ExtentKind::kNotRecorded);
  EXPECT_LT(edited.harness->committer.free_space().physical.free_blocks(), free_before);
  EXPECT_EQ(edited.harness->fs.statfs().free_blocks, usable_before - kLogicalBlocksPerEccBlock);
  EXPECT_EQ(edited.harness->read(0, 3 * kBlock), std::vector<std::byte>(3 * kBlock));
}

// TU-88-13
TEST(FileEditorTest, ReservesBeyondTheEndWithoutChangingTheSize) {
  // Given
  Edited edited;

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserveKeepSize, 0, 2 * kBlock);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(edited.attr().size, 0U);
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_EQ(extents.size(), 1U);
  EXPECT_EQ(extents[0].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(extents[0].length, 2 * kBlock);
}

// TU-88-14
TEST(FileEditorTest, ReturnsTheBlocksWhenTheReservationDoesNotFit) {
  // Given
  Edited edited(fixture::kSmallDiscBlocks);
  const std::uint64_t free_before = edited.harness->committer.free_space().physical.free_blocks();

  // When
  const Result<void> allocated = edited.editor.allocate(kFileIno, FallocateMode::kReserve, 0,
                                                        fixture::kSmallDiscBlocks * kBlock);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
  EXPECT_EQ(edited.harness->committer.free_space().physical.free_blocks(), free_before);
  EXPECT_EQ(edited.attr().size, 0U);
}

// TU-88-15
TEST(FileEditorTest, PunchesAnAlignedHole) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(4 * kBlock, 0x13)));
  ASSERT_TRUE(edited.flushed());

  // When
  const Result<void> punched =
      edited.editor.allocate(kFileIno, FallocateMode::kPunchHole, kBlock, 2 * kBlock);

  // Then
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_EQ(extents.size(), 3U);
  EXPECT_EQ(extents[1].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(edited.harness->read(kBlock, 2 * kBlock), std::vector<std::byte>(2 * kBlock));
  EXPECT_EQ(edited.attr().size, 4 * kBlock);
}

// TU-88-16
TEST(FileEditorTest, ZeroesTheUnalignedEdgesOfAPunchedRange) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(4 * kBlock, 0x14)));
  ASSERT_TRUE(edited.flushed());

  // When
  const Result<void> punched =
      edited.editor.allocate(kFileIno, FallocateMode::kPunchHole, 100, 3 * kBlock);

  // Then
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  std::vector<std::byte> expected = pattern_of(4 * kBlock, 0x14);
  std::fill(expected.begin() + 100, expected.begin() + 100 + 3 * kBlock, std::byte{0});
  EXPECT_EQ(edited.harness->read(0, 4 * kBlock), expected);
}

// TU-88-17
TEST(FileEditorTest, ZeroesARangeInsideOneBlock) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(kBlock, 0x15)));

  // When
  const Result<void> zeroed =
      edited.editor.allocate(kFileIno, FallocateMode::kZeroRangeKeepSize, 10, 20);

  // Then
  ASSERT_EQ(zeroed.error_if_failed(), nullptr);
  std::vector<std::byte> expected = pattern_of(kBlock, 0x15);
  std::fill(expected.begin() + 10, expected.begin() + 30, std::byte{0});
  EXPECT_EQ(edited.harness->read(0, kBlock), expected);
}

// TU-88-18
TEST(FileEditorTest, GrowsTheFileWhenZeroingBeyondTheEnd) {
  // Given
  Edited edited;

  // When
  const Result<void> zeroed =
      edited.editor.allocate(kFileIno, FallocateMode::kZeroRange, kBlock, kBlock);

  // Then
  ASSERT_EQ(zeroed.error_if_failed(), nullptr);
  EXPECT_EQ(edited.attr().size, 2 * kBlock);
}

// TU-88-25
TEST(FileEditorTest, RefusesAnUnsupportedModeAndCountsTheCall) {
  // Given
  Edited edited;

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kUnsupported, 0, 123);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNotSupported);
  const StatisticsView view = edited.harness->statistics.snapshot();
  EXPECT_EQ(view.fallocate_calls, 1U);
  EXPECT_EQ(view.fallocate_bytes, 123U);
}

// TU-88-26
TEST(FileEditorTest, RefusesAnEmptyRange) {
  // Given
  Edited edited;

  // When
  const Result<void> allocated = edited.editor.allocate(kFileIno, FallocateMode::kReserve, 0, 0);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kInvalidOption);
}

// TU-88-27
TEST(FileEditorTest, RefusesAnEditOverTheExtentLimit) {
  // Given
  Edited edited(fixture::kRoomyDiscBlocks, 2);
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(4 * kBlock, 0x1C)));
  ASSERT_TRUE(edited.flushed());

  // When
  const Result<void> punched =
      edited.editor.allocate(kFileIno, FallocateMode::kPunchHole, kBlock, kBlock);

  // Then
  EXPECT_EQ(code_of(punched), ErrorCode::kNoSpace);
  EXPECT_EQ(edited.extents().size(), 1U);
}

// TU-88-28
TEST(FileEditorTest, RefusesToAllocateInADirectory) {
  // Given
  Edited edited;

  // When
  const Result<void> allocated =
      edited.editor.allocate(kDirIno, FallocateMode::kReserve, 0, kBlock);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kIsDirectory);
}

// TU-88-29
TEST(FileEditorTest, PunchesDataNotYetFlushedBeyondTheExtents) {
  // Given
  Edited edited;
  const std::vector<std::byte> data = pattern_of(3 * kBlock, 0x1D);
  ASSERT_TRUE(
      edited.harness->wrote(0, std::vector<std::byte>(data.begin(), data.begin() + kBlock)));
  ASSERT_TRUE(edited.flushed());
  ASSERT_TRUE(
      edited.harness->wrote(kBlock, std::vector<std::byte>(data.begin() + kBlock, data.end())));

  // When
  const Result<void> punched =
      edited.editor.allocate(kFileIno, FallocateMode::kPunchHole, 2 * kBlock, kBlock);

  // Then
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  std::vector<std::byte> expected(data.begin(), data.begin() + 2 * kBlock);
  expected.resize(3 * kBlock);
  EXPECT_EQ(edited.attr().size, 3 * kBlock);
  EXPECT_EQ(edited.harness->read(0, 4 * kBlock), expected);
}

// TU-88-30
TEST(FileEditorTest, KeepsTheTimeOfAnEarlierWriteWhenChangingTheOwner) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(10, 0x1E)));
  const std::optional<FileTime> written = edited.harness->dirty.modified_of(kFileIno);
  ASSERT_TRUE(written.has_value());
  AttrChange change;
  change.uid = 5;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->times.modify, *written);
  EXPECT_FALSE(edited.harness->dirty.modified_of(kFileIno).has_value());
}

// TU-88-31
TEST(FileEditorTest, RefusesAResizeOverTheExtentLimit) {
  // Given
  Edited edited(fixture::kRoomyDiscBlocks, 1);
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(kBlock, 0x31)));
  ASSERT_TRUE(edited.flushed());

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(3 * kBlock));

  // Then
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(edited.attr().size, kBlock);
}

// TU-88-32
TEST(FileEditorTest, RefusesARangeEndingBeyondSixtyFourBits) {
  // Given
  Edited edited;

  // When
  const Result<void> allocated = edited.editor.allocate(
      kFileIno, FallocateMode::kReserve, std::numeric_limits<std::uint64_t>::max(), 10);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kInvalidOption);
}

// TU-88-33
TEST(FileEditorTest, MovesEmbeddedDataUnderTheDirtyDataBeforeEditing) {
  // Given
  Edited edited;
  replace_node(*edited.harness, kFileIno,
               EmbeddedData{std::byte{'h'}, std::byte{'e'}, std::byte{'l'}}, 3, nullptr);
  ASSERT_TRUE(edited.harness->wrote(1, std::vector<std::byte>{std::byte{'X'}}));

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(5));

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(edited.harness->read(0, 5),
            (std::vector<std::byte>{std::byte{'h'}, std::byte{'X'}, std::byte{'l'}, std::byte{0},
                                    std::byte{0}}));
}

// TU-88-34
TEST(FileEditorTest, KeepsTheContentWhenTheSizeDoesNotChange) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(100, 0x34)));

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(100));

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->size, 100U);
  EXPECT_EQ(edited.harness->read(0, 100), pattern_of(100, 0x34));
}

// TU-88-35
TEST(FileEditorTest, PunchesNothingBeyondTheEnd) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(100, 0x35)));

  // When
  const Result<void> punched =
      edited.editor.allocate(kFileIno, FallocateMode::kPunchHole, kBlock, kBlock);

  // Then
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  EXPECT_EQ(edited.harness->read(0, 100), pattern_of(100, 0x35));
  EXPECT_EQ(edited.attr().size, 100U);
}

// TU-88-37
TEST(FileEditorTest, ReservesInsideTheFileWithoutChangingTheSize) {
  // Given
  Edited edited;
  const Result<InodeAttr> grown = edited.editor.set_attributes(kFileIno, size_of(3 * kBlock));
  ASSERT_NE(grown.value_or_null(), nullptr);

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserve, 0, kBlock);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(edited.attr().size, 3 * kBlock);
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_EQ(extents.size(), 2U);
  EXPECT_EQ(extents[0].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(extents[1].kind, ExtentKind::kNotAllocated);
}

// TU-88-38
TEST(FileEditorTest, ZeroesInsideTheFileWithoutChangingTheSize) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(kBlock, 0x38)));

  // When
  const Result<void> zeroed = edited.editor.allocate(kFileIno, FallocateMode::kZeroRange, 0, 10);

  // Then
  ASSERT_EQ(zeroed.error_if_failed(), nullptr);
  std::vector<std::byte> expected = pattern_of(kBlock, 0x38);
  std::fill(expected.begin(), expected.begin() + 10, std::byte{0});
  EXPECT_EQ(edited.harness->read(0, kBlock), expected);
  EXPECT_EQ(edited.attr().size, kBlock);
}

// TU-88-39
TEST(FileEditorTest, KeepsTheExtendedAttributesOfTheNode) {
  // Given
  Edited edited;
  replace_node(*edited.harness, kFileIno, std::vector<FileExtent>{}, 0,
               std::make_shared<const ExtendedAttributeSpaces>(
                   ExtendedAttributeSpaces{.embedded = {std::byte{1}}, .icb = {}}));
  AttrChange change;
  change.uid = 9;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  const Node* node = edited.harness->source.acquire().node(kFileIno);
  ASSERT_NE(node->xattr_spaces(), nullptr);
  EXPECT_EQ(node->xattr_spaces()->embedded.size(), 1U);
}

// TU-88-41
TEST(FileEditorTest, RefusesAModeOutsideTheEnumeration) {
  // Given
  Edited edited;

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, static_cast<FallocateMode>(0xFFU), 0, kBlock);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNotSupported);
}

// TU-88-42
TEST(FileEditorTest, ReturnsAReservationOverwrittenBeforeItIsRecorded) {
  // Given
  Edited edited;
  const std::uint64_t free_before = edited.harness->committer.free_space().physical.free_blocks();
  const Result<void> reserved =
      edited.editor.allocate(kFileIno, FallocateMode::kReserve, 0, kEccBlockSize);
  ASSERT_EQ(reserved.error_if_failed(), nullptr);
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(kEccBlockSize, 0x42)));

  // When
  const bool flushed = edited.flushed();

  // Then
  EXPECT_TRUE(flushed);
  EXPECT_EQ(edited.harness->committer.free_space().physical.free_blocks(),
            free_before - kLogicalBlocksPerEccBlock);
}

// TU-88-43
TEST(FileEditorTest, ReturnsAReservationCutBeforeItIsRecorded) {
  // Given
  Edited edited;
  const std::uint64_t free_before = edited.harness->committer.free_space().physical.free_blocks();
  const Result<void> reserved =
      edited.editor.allocate(kFileIno, FallocateMode::kReserve, 0, kEccBlockSize);
  ASSERT_EQ(reserved.error_if_failed(), nullptr);
  const Result<InodeAttr> shrunk = edited.editor.set_attributes(kFileIno, size_of(0));
  ASSERT_NE(shrunk.value_or_null(), nullptr);

  // When
  const Result<void> finished = edited.harness->flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(edited.harness->committer.free_space().physical.free_blocks(), free_before);
}

// TU-88-44
TEST(FileEditorTest, KeepsAPartialRecordedTailLastWhenDirtyDataLiesBeyondIt) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(1000, 0x44)));
  ASSERT_TRUE(edited.flushed());
  ASSERT_TRUE(edited.harness->wrote(std::uint64_t{16} * kEccBlockSize, pattern_of(10, 0x45)));
  AttrChange change;
  change.mode = 0600U;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);
  const bool is_flushed = edited.flushed();

  // Then
  ASSERT_TRUE(is_flushed);
  ASSERT_NE(result.value_or_null(), nullptr);
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_GE(extents.size(), 2U);
  for (std::size_t index = 0; index + 1 < extents.size(); ++index) {
    EXPECT_EQ(extents[index].length % kBlock, 0U);
  }
  std::vector<std::byte> expected = pattern_of(1000, 0x44);
  expected.resize(kBlock);
  EXPECT_EQ(edited.harness->read(0, kBlock), expected);
}

// TU-88-45
TEST(FileEditorTest, RefusesAReservationLargerThanTheFreeSpace) {
  // Given
  Edited edited;
  constexpr std::uint64_t kEightTebibytes = std::uint64_t{1} << 43U;

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserveKeepSize, 0, kEightTebibytes);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
  EXPECT_TRUE(edited.extents().empty());
}

// TU-88-46
TEST(FileEditorTest, RefusesAGrowthThatNeedsMoreExtentsThanTheLimit) {
  // Given
  Edited edited;

  // When
  const Result<InodeAttr> result =
      edited.editor.set_attributes(kFileIno, size_of(std::uint64_t{1} << 62U));

  // Then
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(edited.attr().size, 0U);
}

// TU-88-48
TEST(FileEditorTest, RefusesAnEditWhenCoveringTheDirtyDataExceedsTheExtentLimit) {
  // Given
  Edited edited(fixture::kRoomyDiscBlocks, 1);
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(kBlock, 0x48)));
  ASSERT_TRUE(edited.flushed());
  ASSERT_TRUE(edited.harness->wrote(3 * kBlock, pattern_of(10, 0x49)));
  AttrChange change;
  change.mode = 0600U;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoSpace);
}

// TU-88-49
TEST(FileEditorTest, RefusesAReservationWhoseEccBlocksExceedThirtyTwoBits) {
  // Given
  Edited edited;
  const std::uint64_t free_before = edited.harness->committer.free_space().physical.free_blocks();

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserveKeepSize, 0, std::uint64_t{1} << 50U);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
  EXPECT_EQ(edited.harness->committer.free_space().physical.free_blocks(), free_before);
}

// TU-88-50
TEST(FileEditorTest, RefusesAReservationThatGrowsBeyondTheExtentLimit) {
  // Given
  Edited edited;

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserve, 0, std::uint64_t{1} << 62U);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
  EXPECT_EQ(edited.attr().size, 0U);
}

// TU-88-51
TEST(FileEditorTest, RefusesAZeroRangeThatGrowsBeyondTheExtentLimit) {
  // Given
  Edited edited;

  // When
  const Result<void> zeroed =
      edited.editor.allocate(kFileIno, FallocateMode::kZeroRange, 0, std::uint64_t{1} << 62U);

  // Then
  EXPECT_EQ(code_of(zeroed), ErrorCode::kNoSpace);
  EXPECT_EQ(edited.attr().size, 0U);
}

// TU-88-52
TEST(FileEditorTest, KeepsAPartialRecordedTailLastWhenReservingInsideTheFile) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(100, 0x52)));
  ASSERT_TRUE(edited.flushed());

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserveKeepSize, 0, 50);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  const std::vector<FileExtent> extents = edited.extents();
  for (std::size_t index = 0; index + 1 < extents.size(); ++index) {
    EXPECT_EQ(extents[index].length % kBlock, 0U);
  }
  EXPECT_EQ(edited.harness->read(0, 100), pattern_of(100, 0x52));
}

std::size_t nonzero_between(const std::vector<std::byte>& bytes, std::size_t first) {
  return static_cast<std::size_t>(
      std::count_if(bytes.begin() + static_cast<std::ptrdiff_t>(first), bytes.end(),
                    [](std::byte value) { return value != std::byte{0}; }));
}

// 'A' の 2,048 バイトを記録してから、サイズを 100 にする。
bool shrank(Edited& edited) {
  if (!edited.harness->wrote(0, std::vector<std::byte>(kBlock, std::byte{'A'})) ||
      !edited.flushed()) {
    return false;
  }
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(100));
  return result.value_or_null() != nullptr;
}

// TU-88-53
TEST(FileEditorTest, HidesTheShrunkBytesAfterGrowingAndChangingTheMode) {
  // Given
  Edited edited;
  ASSERT_TRUE(shrank(edited));
  const Result<InodeAttr> grown = edited.editor.set_attributes(kFileIno, size_of(200));
  ASSERT_NE(grown.value_or_null(), nullptr);
  ASSERT_TRUE(edited.harness->wrote(5000, pattern_of(10, 0x53)));
  AttrChange change;
  change.mode = 0600U;

  // When
  const Result<InodeAttr> changed = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(changed.value_or_null(), nullptr);
  EXPECT_EQ(nonzero_between(edited.harness->read(0, 5000), 100), 0U);
  ASSERT_TRUE(edited.flushed());
  EXPECT_EQ(nonzero_between(edited.harness->read(0, 5000), 100), 0U);
}

// TU-88-54
TEST(FileEditorTest, HidesTheShrunkBytesAfterReservingAndChangingTheMode) {
  // Given
  Edited edited;
  ASSERT_TRUE(shrank(edited));
  const Result<void> reserved =
      edited.editor.allocate(kFileIno, FallocateMode::kReserveKeepSize, 0, kEccBlockSize);
  ASSERT_EQ(reserved.error_if_failed(), nullptr);
  ASSERT_TRUE(edited.harness->wrote(5000, pattern_of(10, 0x54)));
  AttrChange change;
  change.mode = 0600U;

  // When
  const Result<InodeAttr> changed = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(changed.value_or_null(), nullptr);
  EXPECT_EQ(nonzero_between(edited.harness->read(0, 5000), 100), 0U);
  ASSERT_TRUE(edited.flushed());
  EXPECT_EQ(nonzero_between(edited.harness->read(0, 5000), 100), 0U);
}

// TU-88-55
TEST(FileEditorTest, LeavesTheDirtyDataUnchangedWhenAnEditIsRefused) {
  // Given
  Edited edited(fixture::kRoomyDiscBlocks, 1);
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(100, 0x55)));
  ASSERT_TRUE(edited.flushed());
  ASSERT_TRUE(edited.harness->wrote(std::uint64_t{1} << 20U, pattern_of(10, 0x56)));
  AttrChange change;
  change.mode = 0600U;

  // When
  const Result<InodeAttr> changed = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(changed.error_if_failed(), nullptr);
  EXPECT_EQ(changed.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(edited.harness->dirty.total_bytes(), 10U);
}

// TU-88-56
TEST(FileEditorTest, RefusesAReservationAfterTheRecordingStopped) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(100, 0x57)));
  edited.volume.device().add_injection_rule(
      InjectionRule{.opcode = fixture::kWrite12,
                    .lba = fixture::kMetadataLba,
                    .skip_count = 0,
                    .fire_count = 2,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});
  ASSERT_FALSE(edited.flushed());

  // When
  const Result<void> allocated = edited.editor.allocate(
      kFileIno, FallocateMode::kReserve, std::uint64_t{4} * kEccBlockSize, kEccBlockSize);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kReadOnly);
}

// 仮想 BD-R の上の FileEditor。
struct BdrEdited {
  BdrEdited() : harness(BdrHarness::make(volume)) {
    if (harness != nullptr) {
      editor.emplace(harness->source, harness->dirty, harness->writer, harness->committer,
                     harness->space, harness->fs, harness->statistics, 65536U);
    }
  }

  [[nodiscard]] std::vector<FileExtent> extents() const {
    const auto* value = harness->extents();
    return value == nullptr ? std::vector<FileExtent>{} : *value;
  }

  BdrVolume volume;
  std::unique_ptr<BdrHarness> harness;
  std::optional<FileEditor> editor;
};

// TU-88-57
TEST(FileEditorBdrTest, ReservesWithoutTakingSpaceAndAddsANotAllocatedExtent) {
  // Given
  BdrEdited edited;
  ASSERT_NE(edited.harness, nullptr);
  const std::uint64_t free_before = edited.harness->committer.free_blocks();
  const std::size_t commands = edited.volume.device().commands;

  // When
  const Result<void> allocated =
      edited.editor->allocate(edited.harness->file_ino, FallocateMode::kReserve, 0, 3 * kBlock);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_EQ(extents.size(), 1U);
  EXPECT_EQ(extents[0].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(extents[0].length, 3 * kBlock);
  const Result<InodeAttr> attr =
      edited.harness->fs.getattr(edited.harness->source.acquire(), edited.harness->file_ino);
  ASSERT_NE(attr.value_or_null(), nullptr);
  EXPECT_EQ(attr.value_or_null()->size, 3 * kBlock);
  EXPECT_EQ(edited.harness->committer.free_blocks(), free_before);
  EXPECT_EQ(edited.volume.device().commands, commands);
}

// TU-88-58
TEST(FileEditorBdrTest, ReservesKeepingTheSizeWithoutAddingAnExtent) {
  // Given
  BdrEdited edited;
  ASSERT_NE(edited.harness, nullptr);

  // When
  const Result<void> allocated = edited.editor->allocate(
      edited.harness->file_ino, FallocateMode::kReserveKeepSize, 0, 2 * kBlock);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  EXPECT_TRUE(edited.extents().empty());
  const Result<InodeAttr> attr =
      edited.harness->fs.getattr(edited.harness->source.acquire(), edited.harness->file_ino);
  ASSERT_NE(attr.value_or_null(), nullptr);
  EXPECT_EQ(attr.value_or_null()->size, 0U);
}

// TU-88-59
TEST(FileEditorBdrTest, RefusesAReservationBeyondTheFreeSpace) {
  // Given
  BdrEdited edited;
  ASSERT_NE(edited.harness, nullptr);
  const std::uint64_t beyond = (edited.harness->committer.free_blocks() + 1) * kBlock;

  // When
  const Result<void> allocated =
      edited.editor->allocate(edited.harness->file_ino, FallocateMode::kReserve, 0, beyond);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
  EXPECT_TRUE(edited.extents().empty());
  const Result<InodeAttr> attr =
      edited.harness->fs.getattr(edited.harness->source.acquire(), edited.harness->file_ino);
  ASSERT_NE(attr.value_or_null(), nullptr);
  EXPECT_EQ(attr.value_or_null()->size, 0U);
}

// TU-88-60
TEST(FileEditorBdrTest, PunchesAHoleWithoutGivingTheSpaceBack) {
  // Given
  BdrEdited edited;
  ASSERT_NE(edited.harness, nullptr);
  constexpr std::uint64_t kEcc = std::uint64_t{kLogicalBlocksPerEccBlock} * kBlock;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(3 * kEcc, 0x31)));
  ASSERT_TRUE(edited.harness->flusher.finish().has_value());
  const std::uint64_t free_before = edited.harness->committer.free_blocks();

  // When
  const Result<void> punched =
      edited.editor->allocate(edited.harness->file_ino, FallocateMode::kPunchHole, kEcc, kEcc);
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  ASSERT_TRUE(edited.harness->flusher.finish().has_value());

  // Then
  const std::vector<FileExtent> extents = edited.extents();
  ASSERT_EQ(extents.size(), 3U);
  EXPECT_EQ(extents[1].kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(extents[1].length, kEcc);
  const Result<InodeAttr> attr =
      edited.harness->fs.getattr(edited.harness->source.acquire(), edited.harness->file_ino);
  ASSERT_NE(attr.value_or_null(), nullptr);
  EXPECT_EQ(attr.value_or_null()->size, 3 * kEcc);
  EXPECT_LE(edited.harness->committer.free_blocks(), free_before);
}

std::optional<std::vector<AclEntry>> access_acl_of(const Edited& edited) {
  Logger quiet;
  const Snapshot snapshot = edited.harness->source.acquire();
  for (const XattrEntry& entry : collect_xattrs(snapshot.node(kFileIno)->xattr_spaces(), quiet)) {
    if (entry.name == kAccessAclName) {
      const Result<std::vector<AclEntry>> parsed = parse_acl(entry.value);
      const std::vector<AclEntry>* entries = parsed.value_or_null();
      return entries == nullptr ? std::nullopt : std::make_optional(*entries);
    }
  }
  return std::nullopt;
}

std::uint16_t permissions_of(const std::vector<AclEntry>& entries, std::uint16_t tag) {
  for (const AclEntry& entry : entries) {
    if (entry.tag == tag) {
      return entry.permissions;
    }
  }
  return 0xFFFF;
}

// file の Extended Attributes Space の写し。無ければ値なし
std::optional<ExtendedAttributeSpaces> spaces_of(const Snapshot& snapshot) {
  const ExtendedAttributeSpaces* spaces = snapshot.node(kFileIno)->xattr_spaces();
  return spaces == nullptr ? std::nullopt : std::make_optional(*spaces);
}

AttrChange mode_of(std::uint32_t mode) {
  return AttrChange{.size = std::nullopt,
                    .mode = mode,
                    .uid = std::nullopt,
                    .gid = std::nullopt,
                    .access = std::nullopt,
                    .modify = std::nullopt};
}

// TU-88-61
TEST(FileEditorTest, ChmodSyncsTheAccessAcl) {
  // Given
  Edited edited;
  Logger logger;
  XattrEditor xattrs(edited.harness->source, edited.harness->writer, edited.harness->space, logger);
  const std::vector<std::byte> acl =
      encode_acl(std::vector<AclEntry>{AclEntry{.tag = kAclUserObj, .permissions = 7, .id = 0},
                                       AclEntry{.tag = kAclUser, .permissions = 6, .id = 1000},
                                       AclEntry{.tag = kAclGroupObj, .permissions = 5, .id = 0},
                                       AclEntry{.tag = kAclMask, .permissions = 7, .id = 0},
                                       AclEntry{.tag = kAclOther, .permissions = 5, .id = 0}});
  const Result<void> set = xattrs.set(kFileIno, kAccessAclName, acl, XattrSetMode::kAny);
  ASSERT_EQ(set.error_if_failed(), nullptr);

  // When
  const Result<InodeAttr> changed = edited.editor.set_attributes(kFileIno, mode_of(0600));

  // Then
  ASSERT_NE(changed.value_or_null(), nullptr);
  const std::optional<std::vector<AclEntry>> entries = access_acl_of(edited);
  ASSERT_TRUE(entries.has_value());
  EXPECT_EQ(permissions_of(*entries, kAclUserObj), 6U);
  EXPECT_EQ(permissions_of(*entries, kAclMask), 0U);
  EXPECT_EQ(permissions_of(*entries, kAclOther), 0U);
}

// TU-88-62
TEST(FileEditorTest, ChmodLeavesTheSpacesOfAFileWithoutAnAcl) {
  // Given
  Edited edited;
  const Snapshot before = edited.harness->source.acquire();
  const std::optional<ExtendedAttributeSpaces> spaces_before = spaces_of(before);

  // When
  const Result<InodeAttr> changed = edited.editor.set_attributes(kFileIno, mode_of(0600));

  // Then
  ASSERT_NE(changed.value_or_null(), nullptr);
  const std::optional<ExtendedAttributeSpaces> spaces_after =
      spaces_of(edited.harness->source.acquire());
  ASSERT_EQ(spaces_after.has_value(), spaces_before.has_value());
  if (spaces_after.has_value()) {
    EXPECT_EQ(spaces_after->embedded, spaces_before->embedded);
    EXPECT_EQ(spaces_after->icb, spaces_before->icb);
  }
}

// file に `spaces` を付けて公開する
void attach_spaces(Edited& edited, const ExtendedAttributeSpaces& spaces) {
  const EditGuard edits = edited.harness->writer.hold_edits();
  const Snapshot current = edited.harness->source.acquire();
  const Node& node = *current.node(kFileIno);
  const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
      node.attr(), std::vector<DirEntry>(node.children().begin(), node.children().end()),
      node.content(), node.covered_length(), node.has_named_streams(),
      std::make_shared<const ExtendedAttributeSpaces>(spaces), node.icb())};
  edited.harness->source.publish(
      std::make_shared<const MetadataTree>(current.version()->with_nodes(replaced)));
}

std::optional<ErrorCode> code_of(const Result<InodeAttr>& result) {
  const Error* error = result.error_if_failed();
  return error == nullptr ? std::nullopt : std::make_optional(error->code);
}

// TU-88-63
TEST(FileEditorTest, RefusesChmodWithAnInvalidStoredAcl) {
  // Given
  Edited edited;
  const std::vector<XattrEntry> acl{XattrEntry{
      .name = std::string{kAccessAclName}, .value = std::vector<std::byte>(3), .read_only = false}};
  attach_spaces(edited, new_xattr_spaces(acl, 1800));

  // When / Then
  EXPECT_EQ(code_of(edited.editor.set_attributes(kFileIno, mode_of(0600))),
            ErrorCode::kInvalidOption);
}

// TU-88-64
TEST(FileEditorTest, RefusesChmodWhenTheSpaceHasABrokenAttribute) {
  // Given
  Edited edited;
  const std::vector<AclEntry> entries{AclEntry{.tag = kAclUserObj, .permissions = 7, .id = 0},
                                      AclEntry{.tag = kAclUser, .permissions = 6, .id = 1000},
                                      AclEntry{.tag = kAclGroupObj, .permissions = 5, .id = 0},
                                      AclEntry{.tag = kAclMask, .permissions = 7, .id = 0},
                                      AclEntry{.tag = kAclOther, .permissions = 5, .id = 0}};
  const std::vector<XattrEntry> acl{XattrEntry{
      .name = std::string{kAccessAclName}, .value = encode_acl(entries), .read_only = false}};
  ExtendedAttributeSpaces spaces = new_xattr_spaces(acl, 1800);
  std::vector<std::byte> broken(12);
  broken[0] = std::byte{1};
  broken[8] = std::byte{0xF0};
  spaces.embedded.insert(spaces.embedded.end(), broken.begin(), broken.end());
  attach_spaces(edited, spaces);

  // When / Then
  EXPECT_EQ(code_of(edited.editor.set_attributes(kFileIno, mode_of(0600))),
            ErrorCode::kUnsupportedFormat);
}

// TU-88-65
TEST(FileEditorTest, RecordsTheSizeChangeWithTheTimesItSet) {
  // Given
  Edited edited;
  fixture::RecordingJournalSink journal;
  edited.harness->dirty.set_journal(&journal);

  // When
  const Result<InodeAttr> changed = edited.editor.set_attributes(kFileIno, size_of(10));
  ASSERT_NE(changed.value_or_null(), nullptr);

  // Then
  const std::vector<AttributeRecord> records = journal.of<AttributeRecord>();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].ino, kFileIno);
  EXPECT_EQ(records[0].change.size, std::optional<std::uint64_t>{10});
  EXPECT_EQ(records[0].change.access, std::optional<FileTime>{edited.attr().times.access});
  EXPECT_EQ(records[0].change.modify, std::optional<FileTime>{edited.attr().times.modify});
}

// TU-88-66
TEST(FileEditorTest, RecordsAModeChangeWithoutTimes) {
  // Given
  Edited edited;
  fixture::RecordingJournalSink journal;
  edited.harness->dirty.set_journal(&journal);

  // When
  const Result<InodeAttr> changed = edited.editor.set_attributes(kFileIno, mode_of(0600));
  ASSERT_NE(changed.value_or_null(), nullptr);

  // Then
  const std::vector<AttributeRecord> records = journal.of<AttributeRecord>();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].change.mode, std::optional<std::uint32_t>{0600});
  EXPECT_FALSE(records[0].change.access.has_value());
  EXPECT_FALSE(records[0].change.modify.has_value());
}

// TU-88-67
TEST(FileEditorTest, RecordsTheAllocateOperation) {
  // Given
  Edited edited;
  fixture::RecordingJournalSink journal;
  edited.harness->dirty.set_journal(&journal);

  // When
  const Result<void> allocated = edited.editor.allocate(kFileIno, FallocateMode::kZeroRange, 5, 20);
  ASSERT_EQ(allocated.error_if_failed(), nullptr);

  // Then
  const std::vector<AllocateRecord> records = journal.of<AllocateRecord>();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].ino, kFileIno);
  EXPECT_EQ(records[0].mode, FallocateMode::kZeroRange);
  EXPECT_EQ(records[0].offset, 5U);
  EXPECT_EQ(records[0].length, 20U);
}

// TU-88-68
TEST(FileEditorTest, RecordsNothingForARefusedChange) {
  // Given
  Edited edited;
  fixture::RecordingJournalSink journal;
  edited.harness->dirty.set_journal(&journal);

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno + 100, size_of(10));

  // Then
  EXPECT_NE(result.error_if_failed(), nullptr);
  EXPECT_TRUE(journal.records().empty());
}

std::uint64_t first_hole(const Edited& edited) {
  const Result<std::uint64_t> found = edited.harness->fs.lseek(
      edited.harness->source.acquire(), kFileIno, 0, FileSystem::SeekTarget::kHole);
  const std::uint64_t* position = found.value_or_null();
  return position == nullptr ? std::numeric_limits<std::uint64_t>::max() : *position;
}

// TU-88-69
TEST(FileEditorTest, EndsTheDataAtTheNewSizeAfterShrinking) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(100, 0x11)));

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(40));

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(first_hole(edited), 40U);
}

// TU-88-70
TEST(FileEditorTest, ReportsAHolePunchedIntoUnrecordedData) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(4 * kBlock, 0x11)));

  // When
  const Result<void> punched =
      edited.editor.allocate(kFileIno, FallocateMode::kPunchHole, kBlock, kBlock);

  // Then
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  EXPECT_EQ(first_hole(edited), kBlock);
}

// TU-88-71
TEST(FileEditorTest, LeavesAPunchedHoleOutOfTheBlocks) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(4 * kBlock, 0x11)));

  // When
  const Result<void> punched =
      edited.editor.allocate(kFileIno, FallocateMode::kPunchHole, kBlock, kBlock);

  // Then
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  EXPECT_EQ(edited.attr().blocks, 3 * kBlock / 512);
}

// 使える空き 40 ECC ブロックのうち 38
// 個を占めるファイルを記録して除き、新しいファイルを作った状態。
struct Emptied : fixture::Spaced {
  Emptied() : Spaced(40) {
    const Ino old = create("old");
    is_ready = wrote(old, 0, std::size_t{38} * kEccBlockSize) && flushed() && removed("old");
    target = create("target");
  }

  [[nodiscard]] Result<void> reserve(std::uint64_t ecc_blocks) const {
    return files->allocate(target, FallocateMode::kReserve, 0, ecc_blocks * kEccBlockSize);
  }

  Ino target = 0;
  bool is_ready = false;
};

// TU-88-72
TEST(FileEditorTest, RefusesTheSpaceOfARemovedFileBeforeItIsRecorded) {
  // Given
  const Emptied emptied;
  ASSERT_TRUE(emptied.is_ready);

  // When
  const Result<void> result = emptied.reserve(30);

  // Then
  EXPECT_EQ(code_of(result), ErrorCode::kNoSpace);
  const Snapshot now = emptied.harness->source.acquire();
  EXPECT_TRUE(extents_of(now.node(emptied.target)).empty());
}

// TU-88-73
TEST(FileEditorTest, ReservesTheSpaceOfARemovedFileOnceItIsRecorded) {
  // Given
  const Emptied emptied;
  ASSERT_TRUE(emptied.is_ready);
  ASSERT_TRUE(emptied.flushed());

  // When
  const Result<void> result = emptied.reserve(30);

  // Then
  EXPECT_TRUE(fixture::succeeded(result));
  const Snapshot now = emptied.harness->source.acquire();
  const std::vector<FileExtent> extents = extents_of(now.node(emptied.target));
  ASSERT_FALSE(extents.empty());
  EXPECT_EQ(extents.front().kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(now.node(emptied.target)->attr().blocks, std::uint64_t{30} * kEccBlockSize / 512);
}

// TU-88-74
TEST(FileEditorTest, RefusesAReservationOfTheSpaceThatDirtyDataNeeds) {
  // Given
  const Emptied emptied;
  ASSERT_TRUE(emptied.is_ready);
  ASSERT_TRUE(emptied.flushed());
  const std::uint64_t before = emptied.usable();
  ASSERT_TRUE(emptied.wrote(emptied.create("other"), 0, std::size_t{10} * kEccBlockSize));

  // When
  const Result<void> result = emptied.reserve(before - 9);

  // Then
  EXPECT_EQ(code_of(result), ErrorCode::kNoSpace);
}

// TU-88-75
TEST(FileEditorTest, RefusesAReservationThatTheFreeSpaceSplitsBeyondTheExtentLimit) {
  // Given
  const fixture::Spaced spaced(170);
  constexpr int kFiles = 160;
  for (int index = 0; index < kFiles; ++index) {
    ASSERT_TRUE(spaced.wrote(spaced.create("f" + std::to_string(index)), 0, kEccBlockSize));
  }
  ASSERT_TRUE(spaced.flushed());
  {
    // 残りの空きをすべて使い、1 つおきに消して、1 ECC ブロックずつに分かれた空きだけにする。
    const EditGuard edits = spaced.harness->writer.hold_edits();
    const std::uint64_t left = spaced.harness->committer.free_space().physical.free_ecc_blocks();
    ASSERT_TRUE(fixture::succeeded(
        spaced.harness->committer.allocate_data(static_cast<std::uint32_t>(left))));
  }
  for (int index = 0; index < kFiles; index += 2) {
    ASSERT_TRUE(spaced.removed("f" + std::to_string(index)));
  }
  ASSERT_TRUE(spaced.flushed());
  FileEditor editor(spaced.harness->source, spaced.harness->dirty, spaced.harness->writer,
                    spaced.harness->committer, spaced.harness->space, spaced.harness->fs,
                    spaced.harness->statistics, 4);
  const FreeSpaceMap& physical = spaced.harness->committer.free_space().physical;
  const std::uint64_t before = physical.free_ecc_blocks();

  // When
  const Result<void> allocated =
      editor.allocate(kFileIno, FallocateMode::kReserve, 0, std::uint64_t{6} * kEccBlockSize);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
  EXPECT_EQ(before, 80U);
  EXPECT_EQ(physical.free_ecc_blocks(), before);
}

constexpr std::uint64_t kFarOffset = std::uint64_t{1024} * 1024;

// 最初の `size` バイトより後ろにある種別 2 のエクステントの数。
std::int64_t holes_beyond(const std::vector<FileExtent>& extents, std::uint64_t size) {
  return std::ranges::count_if(extents, [size](const FileExtent& extent) {
    return extent.kind == ExtentKind::kNotAllocated && extent.file_offset + extent.length > size;
  });
}

bool is_same_extent(const FileExtent& left, const FileExtent& right) {
  return left.file_offset == right.file_offset && left.length == right.length &&
         left.location == right.location && left.kind == right.kind;
}

bool are_same_extents(const std::vector<FileExtent>& left, const std::vector<FileExtent>& right) {
  return std::ranges::equal(left, right, is_same_extent);
}

// TU-88-76
TEST(FileEditorTest, ReservesTheGapBetweenTheEndAndAReservationBeyondIt) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(10000, 0x41)));
  ASSERT_TRUE(edited.flushed());

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserveKeepSize, kFarOffset, kEccBlockSize);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  const std::vector<FileExtent> extents = edited.extents();
  EXPECT_EQ(holes_beyond(extents, 10000), 0);
  EXPECT_EQ(extents.back().kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(covered_end(extents), kFarOffset + kEccBlockSize);
  EXPECT_EQ(edited.attr().size, 10000U);
}

// TU-88-77
TEST(FileEditorTest, ReservesTheGapBeforeAReservationInAnEmptyFile) {
  // Given
  Edited edited;

  // When
  const Result<void> allocated =
      edited.editor.allocate(kFileIno, FallocateMode::kReserveKeepSize, kFarOffset, kEccBlockSize);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  const std::vector<FileExtent> extents = edited.extents();
  EXPECT_EQ(holes_beyond(extents, 0), 0);
  ASSERT_FALSE(extents.empty());
  EXPECT_EQ(extents.back().kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(covered_end(extents), kFarOffset + kEccBlockSize);
}

// TU-88-78
TEST(FileEditorTest, RefusesAReservationWhoseGapDoesNotFit) {
  // Given
  const fixture::Spaced spaced(20);
  const Ino ino = spaced.create("near");
  ASSERT_TRUE(spaced.wrote(ino, 0, 10000));
  ASSERT_TRUE(spaced.flushed());
  const std::vector<FileExtent> before = extents_of(spaced.harness->source.acquire().node(ino));

  // When
  const Result<void> allocated = spaced.files->allocate(
      ino, FallocateMode::kReserveKeepSize, std::uint64_t{100} * kEccBlockSize, kEccBlockSize);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
  EXPECT_TRUE(are_same_extents(extents_of(spaced.harness->source.acquire().node(ino)), before));
}

// TU-88-79
TEST(FileEditorTest, RefusesAReservationTooFarForTheExtentLimit) {
  // Given
  Edited edited;
  ASSERT_TRUE(edited.harness->wrote(0, pattern_of(10000, 0x42)));
  ASSERT_TRUE(edited.flushed());
  const std::vector<FileExtent> before = edited.extents();

  // When
  const Result<void> allocated = edited.editor.allocate(kFileIno, FallocateMode::kReserveKeepSize,
                                                        std::uint64_t{1} << 62U, kEccBlockSize);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
  EXPECT_TRUE(are_same_extents(edited.extents(), before));
}

// 10,000 バイトを記録したファイルを持つ仮想 BD-R。
struct BdrRecorded : BdrEdited {
  BdrRecorded()
      : is_ready(harness != nullptr && harness->wrote(0, pattern_of(10000, 0x43)) &&
                 fixture::succeeded(harness->flusher.finish())) {}

  [[nodiscard]] InodeAttr attr() const {
    return harness->source.acquire().node(harness->file_ino)->attr();
  }

  [[nodiscard]] bool has_unrecorded_edits() const {
    const EditGuard edits = harness->writer.hold_edits();
    return !harness->writer.unrecorded_inos(edits).empty();
  }

  [[nodiscard]] Result<void> allocate(FallocateMode mode, std::uint64_t offset,
                                      std::uint64_t length) {
    return editor->allocate(harness->file_ino, mode, offset, length);
  }

  bool is_ready = false;
};

// TU-88-80
TEST(FileEditorBdrTest, ChangesNothingWhenAReservationKeepsTheSize) {
  // Given
  BdrRecorded recorded;
  ASSERT_TRUE(recorded.is_ready);
  const InodeAttr before = recorded.attr();
  const std::vector<FileExtent> extents = recorded.extents();

  // When
  const Result<void> allocated =
      recorded.allocate(FallocateMode::kReserveKeepSize, 12288, kEccBlockSize);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(recorded.attr().times.access, before.times.access);
  EXPECT_EQ(recorded.attr().times.modify, before.times.modify);
  EXPECT_EQ(recorded.attr().times.attribute, before.times.attribute);
  EXPECT_TRUE(are_same_extents(recorded.extents(), extents));
  EXPECT_FALSE(recorded.has_unrecorded_edits());
}

// TU-88-81
TEST(FileEditorBdrTest, ChangesNothingWhenAReservationIsInsideTheSize) {
  // Given
  BdrRecorded recorded;
  ASSERT_TRUE(recorded.is_ready);
  const InodeAttr before = recorded.attr();
  const std::vector<FileExtent> extents = recorded.extents();

  // When
  const Result<void> allocated = recorded.allocate(FallocateMode::kReserve, 0, 5000);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(recorded.attr().times.access, before.times.access);
  EXPECT_EQ(recorded.attr().times.modify, before.times.modify);
  EXPECT_EQ(recorded.attr().times.attribute, before.times.attribute);
  EXPECT_TRUE(are_same_extents(recorded.extents(), extents));
  EXPECT_FALSE(recorded.has_unrecorded_edits());
}

// TU-88-82
TEST(FileEditorBdrTest, RefusesAReservationThatKeepsTheSizeBeyondTheFreeSpace) {
  // Given
  BdrRecorded recorded;
  ASSERT_TRUE(recorded.is_ready);

  // When
  const Result<void> allocated = recorded.allocate(
      FallocateMode::kReserveKeepSize, 0, (recorded.harness->committer.free_blocks() + 1) * kBlock);

  // Then
  EXPECT_EQ(code_of(allocated), ErrorCode::kNoSpace);
}

// TU-88-83
TEST(FileEditorBdrTest, SetsTheThreeTimesWhenAReservationGrowsTheFile) {
  // Given
  BdrRecorded recorded;
  ASSERT_TRUE(recorded.is_ready);
  const FileTime before = now_in_microseconds();

  // When
  const Result<void> allocated = recorded.allocate(FallocateMode::kReserve, 0, 20000);

  // Then
  ASSERT_EQ(allocated.error_if_failed(), nullptr);
  EXPECT_EQ(recorded.attr().size, 20000U);
  EXPECT_GE(recorded.attr().times.access, before);
  EXPECT_GE(recorded.attr().times.modify, before);
  EXPECT_GE(recorded.attr().times.attribute, before);
}

// TU-88-84
TEST(FileEditorBdrTest, ChecksOnlyTheRequestedRangeOfAFarReservation) {
  // Given
  BdrRecorded recorded;
  ASSERT_TRUE(recorded.is_ready);
  const std::uint64_t beyond = (recorded.harness->committer.free_blocks() + 1) * kBlock;

  // When
  const Result<void> allocated =
      recorded.allocate(FallocateMode::kReserveKeepSize, beyond, kEccBlockSize);

  // Then
  EXPECT_EQ(allocated.error_if_failed(), nullptr);
}

// 末尾が論理ブロックの途中にあるファイルを記録し、使える空きを 0 にした状態。
struct Exhausted : fixture::Spaced {
  Exhausted() : Spaced(4), is_ready(wrote(kFileIno, 0, 5000) && flushed()) {
    const std::uint64_t left = usable();
    const SpaceAccount::Change change = harness->space.begin_change();
    harness->space.take(change, left);
  }

  bool is_ready;
};

// TU-88-85
TEST(FileEditorTest, RefusesToGrowAFileWithoutSpaceForTheZeros) {
  const Exhausted exhausted;
  ASSERT_TRUE(exhausted.is_ready);

  const Result<InodeAttr> result = exhausted.files->set_attributes(kFileIno, size_of(100'000));

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(exhausted.harness->source.acquire().node(kFileIno)->attr().size, 5000U);
}

// TU-88-86
TEST(FileEditorTest, ShrinksAFileWithoutSpace) {
  const Exhausted exhausted;
  ASSERT_TRUE(exhausted.is_ready);

  EXPECT_TRUE(fixture::succeeded(exhausted.files->set_attributes(kFileIno, size_of(0))));
}

// 論理ブロックの途中から途中までの `mode` の編集を断り、dirty を足さないことを確かめる。
void expect_partial_zeros_refused(FallocateMode mode) {
  const Exhausted exhausted;
  ASSERT_TRUE(exhausted.is_ready);

  const Result<void> result = exhausted.files->allocate(kFileIno, mode, 100, 200);

  EXPECT_EQ(code_of(result), ErrorCode::kNoSpace);
  EXPECT_EQ(exhausted.harness->dirty.total_bytes(), 0U);
}

// TU-88-87
TEST(FileEditorTest, RefusesToPunchAPartialBlockWithoutSpace) {
  expect_partial_zeros_refused(FallocateMode::kPunchHole);
}

// TU-88-88
TEST(FileEditorTest, RefusesToZeroAPartialBlockWithoutSpace) {
  expect_partial_zeros_refused(FallocateMode::kZeroRange);
}

// TU-88-89
TEST(FileEditorBdrTest, RefusesToGrowAFileWithoutSpaceForTheZeros) {
  // Given
  BdrRecorded recorded;
  ASSERT_TRUE(recorded.is_ready);
  const std::uint64_t left = recorded.harness->space.free_blocks() / kLogicalBlocksPerEccBlock;
  {
    const SpaceAccount::Change change = recorded.harness->space.begin_change();
    recorded.harness->space.take(change, left);
  }

  // When
  const Result<InodeAttr> result =
      recorded.editor->set_attributes(recorded.harness->file_ino, size_of(100'000));

  // Then
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoSpace);
}

// TU-88-90
TEST(FileEditorTest, ChangesTheModeWithoutSpace) {
  const Exhausted exhausted;
  ASSERT_TRUE(exhausted.is_ready);
  AttrChange change;
  change.mode = 0600;

  EXPECT_TRUE(fixture::succeeded(exhausted.files->set_attributes(kFileIno, change)));
}

// TU-88-91
TEST(FileEditorTest, RefusesToChangeTheModeOfEmbeddedDataWithoutSpace) {
  // Given
  const Exhausted exhausted;
  ASSERT_TRUE(exhausted.is_ready);
  replace_node(*exhausted.harness, kFileIno, EmbeddedData(100, std::byte{'x'}), 100, nullptr);
  const std::uint16_t before = exhausted.harness->source.acquire().node(kFileIno)->attr().mode;
  AttrChange change;
  change.mode = 0600;
  ASSERT_NE(before & 0777U, 0600U);

  // When
  const Result<InodeAttr> result = exhausted.files->set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(exhausted.harness->source.acquire().node(kFileIno)->attr().mode, before);
}

// TU-88-92
TEST(FileEditorTest, ChangesTheModeOfAFileWithUnrecordedDataWithoutSpace) {
  // Given
  const fixture::Spaced spaced(4);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, 5000));
  ASSERT_TRUE(fixture::succeeded(
      spaced.files->allocate(kFileIno, FallocateMode::kReserveKeepSize, 0, kEccBlockSize)));
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.wrote(kFileIno, 8000, 100));
  {
    const std::uint64_t left = spaced.usable();
    const SpaceAccount::Change change = spaced.harness->space.begin_change();
    spaced.harness->space.take(change, left);
  }
  ASSERT_EQ(spaced.usable(), 0U);
  AttrChange change;
  change.mode = 0600;

  // When / Then
  EXPECT_TRUE(fixture::succeeded(spaced.files->set_attributes(kFileIno, change)));
}

// TU-88-93
TEST(FileEditorTest, RefusesTheAttributesOfADirectoryWhoseListCannotBeRecorded) {
  // Given
  fixture::Spaced spaced(100);
  const std::string suffix(96, 'x');
  for (int index = 0; index < 50; ++index) {
    ASSERT_TRUE(fixture::succeeded(
        spaced.names->link(kFileIno, kRootIno, std::to_string(1000 + index) + suffix)));
  }
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.reopened_with(0, 0));
  const std::uint32_t before = spaced.harness->source.acquire().root()->attr().mode;
  AttrChange change;
  change.mode = 0700;

  // When
  const Result<InodeAttr> changed = spaced.files->set_attributes(kRootIno, change);

  // Then
  EXPECT_EQ(code_of(changed), ErrorCode::kNoSpace);
  EXPECT_EQ(spaced.harness->source.acquire().root()->attr().mode, before);
}

// TU-88-94
TEST(FileEditorTest, JournalsAReservationOfAWriteOnceDiscAsASize) {
  // Given
  BdrEdited edited;
  ASSERT_NE(edited.harness, nullptr);
  fixture::RecordingJournalSink journal;
  edited.harness->dirty.set_journal(&journal);

  // When
  const Result<void> reserved =
      edited.editor->allocate(edited.harness->file_ino, FallocateMode::kReserve, 0, 100'000);

  // Then
  ASSERT_EQ(reserved.error_if_failed(), nullptr);
  EXPECT_TRUE(journal.of<AllocateRecord>().empty());
  const std::vector<AttributeRecord> records = journal.of<AttributeRecord>();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].change.size, 100'000U);
}

// TU-88-95
TEST(FileEditorTest, ChmodSyncsTheAccessAclOfADirectory) {
  // Given
  fixture::Spaced spaced(100);
  Logger logger;
  XattrEditor xattrs(spaced.harness->source, spaced.harness->writer, spaced.harness->space, logger);
  const std::vector<std::byte> acl =
      encode_acl(std::vector<AclEntry>{AclEntry{.tag = kAclUserObj, .permissions = 7, .id = 0},
                                       AclEntry{.tag = kAclUser, .permissions = 6, .id = 1000},
                                       AclEntry{.tag = kAclGroupObj, .permissions = 5, .id = 0},
                                       AclEntry{.tag = kAclMask, .permissions = 7, .id = 0},
                                       AclEntry{.tag = kAclOther, .permissions = 5, .id = 0}});
  ASSERT_TRUE(fixture::succeeded(xattrs.set(kRootIno, kAccessAclName, acl, XattrSetMode::kAny)));

  // When
  const Result<InodeAttr> changed = spaced.files->set_attributes(kRootIno, mode_of(0600));

  // Then
  ASSERT_NE(changed.value_or_null(), nullptr);
  const Snapshot after = spaced.harness->source.acquire();
  const std::vector<XattrEntry> entries = collect_xattrs(after.root()->xattr_spaces(), logger);
  ASSERT_EQ(entries.size(), 1U);
  const Result<std::vector<AclEntry>> parsed = parse_acl(entries.front().value);
  ASSERT_NE(parsed.value_or_null(), nullptr);
  EXPECT_EQ(permissions_of(*parsed.value_or_null(), kAclMask), 0U);
}

// TU-88-96
TEST(FileEditorTest, ChangesTheOwnerAndTheGroupOfASymlink) {
  // Given
  Edited edited;
  make_file_a_symlink(*edited.harness);
  AttrChange change;
  change.uid = 1234;
  change.gid = 5678;

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, change);

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(result.value_or_null()->uid, 1234U);
  EXPECT_EQ(result.value_or_null()->gid, 5678U);
}

// TU-88-97
TEST(FileEditorTest, RefusesToResizeASymlink) {
  // Given
  Edited edited;
  make_file_a_symlink(*edited.harness);

  // When
  const Result<InodeAttr> result = edited.editor.set_attributes(kFileIno, size_of(0));

  // Then
  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_EQ(result.error_if_failed()->code, ErrorCode::kPermissionDenied);
}

// TU-88-98
TEST(FileEditorTest, RefusesToAllocateForASymlink) {
  // Given
  Edited edited;
  make_file_a_symlink(*edited.harness);

  // When
  const Result<void> result = edited.editor.allocate(kFileIno, FallocateMode::kReserve, 0, kBlock);

  // Then
  EXPECT_EQ(code_of(result), ErrorCode::kPermissionDenied);
}

// TU-88-99
TEST(FileEditorTest, ChangesTheTimeOfASymlinkWithoutSpace) {
  // Given
  const Exhausted exhausted;
  ASSERT_TRUE(exhausted.is_ready);
  make_file_a_symlink(*exhausted.harness);
  AttrChange change;
  change.modify = kPastModify;

  // When
  const Result<InodeAttr> result = exhausted.files->set_attributes(kFileIno, change);

  // Then
  EXPECT_TRUE(fixture::succeeded(result));
}

// TU-88-100
TEST(FileEditorTest, KeepsAFileHiddenWhenItsAttributesChange) {
  // Given
  Edited edited;
  fixture::hide_file(*edited.harness);
  AttrChange change;
  change.mode = 0600;
  change.modify = kPastModify;

  // When
  ASSERT_TRUE(fixture::succeeded(edited.editor.set_attributes(kFileIno, change)));

  // Then
  EXPECT_TRUE(edited.attr().is_hidden);
}

}  // namespace
}  // namespace rurifs
