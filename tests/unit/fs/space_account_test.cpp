#include "rurifs/fs/space_account.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "support/fixture/bdr_flush_harness.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::kFileIno;
using fixture::kReserve;
using fixture::pattern_of;
using fixture::Spaced;
using fixture::succeeded;

// 場所を持つファイル "a" と "b" を記録し、それ以外の空きをすべて使った状態。
struct Recorded : Spaced {
  Recorded(std::size_t length_of_a, std::size_t length_of_b) : Spaced(20) {
    first = create("a");
    const Ino second = create("b");
    is_ready = wrote(first, 0, length_of_a) && wrote(second, 0, length_of_b) && flushed();
  }

  Ino first = 0;
  bool is_ready = false;
};

SpaceNeed need_of(const Spaced& spaced) { return spaced.harness->space.flush_need(); }

// 空きに入らない書き込みを問い、断られたかを返す。
bool was_refused(const Spaced& spaced) {
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  return !spaced.harness->space.admits_write(change, kFileIno, 0, std::uint64_t{1} << 34U);
}

// TU-108-01
TEST(SpaceAccountTest, ReportsTheFreeEccBlocksWithoutTheReserve) {
  const Spaced spaced(5);

  EXPECT_EQ(spaced.harness->committer.free_space().physical.free_ecc_blocks(), 5 + kReserve);
  EXPECT_EQ(spaced.usable(), 5U);
}

// TU-108-02
TEST(SpaceAccountTest, DoesNotCountARemovedFileBeforeItIsRecorded) {
  // Given
  const Recorded recorded(std::size_t{3} * kEccBlockSize, kEccBlockSize);
  ASSERT_TRUE(recorded.is_ready);
  const std::uint64_t before = recorded.usable();

  // When
  ASSERT_TRUE(recorded.removed("a"));

  // Then
  EXPECT_EQ(recorded.usable(), before);
}

// TU-108-03
TEST(SpaceAccountTest, FreesNothingWhileAnotherFileUsesTheEccBlock) {
  // Given
  const Recorded recorded(5000, 5000);
  ASSERT_TRUE(recorded.is_ready);
  ASSERT_TRUE(was_refused(recorded));

  // When
  ASSERT_TRUE(recorded.removed("a"));

  // Then
  EXPECT_EQ(need_of(recorded), SpaceNeed::kNone);
}

// TU-108-04
TEST(SpaceAccountTest, FreesAnEccBlockOnceEveryFileInItIsRemoved) {
  // Given
  const Recorded recorded(5000, 5000);
  ASSERT_TRUE(recorded.is_ready);
  ASSERT_TRUE(was_refused(recorded));

  // When
  ASSERT_TRUE(recorded.removed("a"));
  ASSERT_TRUE(recorded.removed("b"));

  // Then
  EXPECT_EQ(need_of(recorded), SpaceNeed::kEdits);
}

// TU-108-05
TEST(SpaceAccountTest, CombinesTheReturningBlocksWithTheBlocksAlreadyFree) {
  // Given
  const Recorded recorded(5000, 5000);
  ASSERT_TRUE(recorded.is_ready);
  ASSERT_TRUE(recorded.removed("a"));
  ASSERT_TRUE(recorded.flushed());
  ASSERT_TRUE(was_refused(recorded));

  // When
  ASSERT_TRUE(recorded.removed("b"));

  // Then
  EXPECT_EQ(need_of(recorded), SpaceNeed::kEdits);
}

// TU-108-06
TEST(SpaceAccountTest, AdmitsAWriteThatFillsTheUsableSpace) {
  const Spaced spaced(3);

  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  EXPECT_TRUE(
      spaced.harness->space.admits_write(change, kFileIno, 0, std::uint64_t{3} * kEccBlockSize));
}

// TU-108-07
TEST(SpaceAccountTest, RefusesAWriteBeyondTheUsableSpace) {
  // Given
  const Spaced spaced(3);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, std::size_t{3} * kEccBlockSize));

  // When
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  const bool is_admitted = spaced.harness->space.admits_write(
      change, kFileIno, std::uint64_t{3} * kEccBlockSize, kEccBlockSize);

  // Then
  EXPECT_FALSE(is_admitted);
}

// TU-108-08
TEST(SpaceAccountTest, AdmitsRewritingDirtyDataWithoutSpace) {
  // Given
  const Spaced spaced(1);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kEccBlockSize));
  ASSERT_EQ(spaced.usable(), 0U);

  // When
  const SpaceAccount::Change change = spaced.harness->space.begin_change();

  // Then
  EXPECT_TRUE(spaced.harness->space.admits_write(change, kFileIno, 100, 1000));
}

// TU-108-09
TEST(SpaceAccountTest, AdmitsAWriteIntoAReservationWithoutSpace) {
  // Given
  const Spaced spaced(2);
  ASSERT_TRUE(spaced.reserved(kFileIno, std::uint64_t{2} * kEccBlockSize));
  ASSERT_EQ(spaced.usable(), 0U);

  // When
  const SpaceAccount::Change change = spaced.harness->space.begin_change();

  // Then
  EXPECT_TRUE(
      spaced.harness->space.admits_write(change, kFileIno, 0, std::uint64_t{2} * kEccBlockSize));
}

// TU-108-10
TEST(SpaceAccountTest, AdmitsTheTailOfAReservationWithoutSpace) {
  // Given
  const Spaced spaced(2);
  constexpr std::uint64_t kLength = kEccBlockSize + 5000;
  ASSERT_TRUE(spaced.reserved(kFileIno, kLength));
  ASSERT_EQ(spaced.usable(), 0U);

  // When
  const SpaceAccount::Change change = spaced.harness->space.begin_change();

  // Then
  EXPECT_TRUE(spaced.harness->space.admits_write(change, kFileIno, kEccBlockSize, 5000));
}

// TU-108-11
TEST(SpaceAccountTest, PacksTheTailsOfSmallFiles) {
  // Given
  const Spaced spaced(10);

  // When
  for (int index = 0; index < 16; ++index) {
    ASSERT_TRUE(spaced.wrote(spaced.create("f" + std::to_string(index)), 0, 4096));
  }

  // Then
  EXPECT_EQ(spaced.usable(), 9U);
}

// TU-108-12
TEST(SpaceAccountTest, AddsAnEccBlockForEveryRoundOfFiles) {
  // Given
  const Spaced spaced(80);

  // When
  for (int index = 0; index < 256; ++index) {
    ASSERT_TRUE(spaced.wrote(spaced.create("f" + std::to_string(index)), 0, 4096));
  }

  // Then
  constexpr std::uint64_t kPackedTails = 16;
  constexpr std::uint64_t kMetadataFileExtension = 16;
  EXPECT_EQ(spaced.usable(), 80 - kPackedTails - 2 - kMetadataFileExtension);
}

// TU-108-13
TEST(SpaceAccountTest, CountsTheMetadataFileExtension) {
  // Given
  const Spaced spaced(20, 0);
  ASSERT_EQ(spaced.usable(), 20U);

  // When
  ASSERT_NE(spaced.create("new"), 0U);

  // Then
  EXPECT_EQ(spaced.usable(), 20U - 16U);
}

// 仮想 BD-R の上の部品。
struct BdrSpaced {
  BdrSpaced() : harness(fixture::BdrHarness::make(volume)) {
    if (harness != nullptr) {
      names = std::make_unique<NamespaceEditor>(harness->source, harness->dirty, harness->writer,
                                                harness->space, harness->fs);
      xattrs = std::make_unique<XattrEditor>(harness->source, harness->writer, harness->space,
                                             volume.logger());
    }
  }

  [[nodiscard]] std::uint64_t usable() const {
    return harness->space.free_blocks() / kLogicalBlocksPerEccBlock;
  }

  // `nodes` 個の、`step` ブロックおきに File Entry があるファイルの許可を変えたことにして公開する。
  void edit_files(std::uint32_t nodes, std::uint32_t step) const {
    const EditGuard edits = harness->writer.hold_edits();
    const Snapshot before = harness->source.acquire();
    std::vector<std::shared_ptr<const Node>> replaced;
    std::vector<Ino> changed;
    for (std::uint32_t index = 0; index < nodes; ++index) {
      InodeAttr attr = before.node(harness->file_ino)->attr();
      attr.ino = 1000 + index;
      replaced.push_back(std::make_shared<const Node>(
          attr, std::vector<DirEntry>{}, std::vector<FileExtent>{}, 0, false, nullptr,
          LogicalBlockAddress{.logical_block_number = (index + 1) * step,
                              .partition_reference_number = 1}));
      changed.push_back(attr.ino);
    }
    harness->source.publish(
        std::make_shared<const MetadataTree>(before.version()->with_nodes(replaced)));
    const Snapshot now = harness->source.acquire();
    harness->writer.add_abandoned(edits, *now.version(), changed);
    const SpaceAccount::Change change = harness->space.begin_change();
    harness->space.replace(change, now, *now.version(), changed,
                           harness->writer.unrecorded_load(edits));
  }

  fixture::BdrVolume volume;
  std::unique_ptr<fixture::BdrHarness> harness;
  std::unique_ptr<NamespaceEditor> names;
  std::unique_ptr<XattrEditor> xattrs;
};

// TU-108-14
TEST(SpaceAccountTest, NeedsNoFlushOnAWriteOnceDisc) {
  // Given
  BdrSpaced spaced;
  ASSERT_NE(spaced.harness, nullptr);
  ASSERT_TRUE(spaced.harness->wrote(0, pattern_of(std::size_t{20} * kEccBlockSize, 1)));
  ASSERT_TRUE(succeeded(spaced.harness->flusher.finish()));
  {
    const SpaceAccount::Change change = spaced.harness->space.begin_change();
    ASSERT_FALSE(spaced.harness->space.admits_write(change, spaced.harness->file_ino, 0,
                                                    std::uint64_t{1} << 40U));
  }

  // When
  ASSERT_TRUE(succeeded(spaced.names->unlink(kRootIno, "file")));

  // Then
  EXPECT_EQ(spaced.harness->space.flush_need(), SpaceNeed::kNone);
}

// TU-108-15
TEST(SpaceAccountTest, CountsWhatRecordingANodeUsesOnAWriteOnceDisc) {
  // Given
  const BdrSpaced spaced;
  ASSERT_NE(spaced.harness, nullptr);
  const std::uint64_t before = spaced.usable();

  // When
  spaced.edit_files(1, 32);

  // Then
  EXPECT_EQ(spaced.usable(), before - 5);
}

// TU-108-24
TEST(SpaceAccountTest, CountsEveryOverwrittenEccBlockOnAWriteOnceDisc) {
  // Given
  const BdrSpaced spaced;
  ASSERT_NE(spaced.harness, nullptr);
  const std::uint64_t before = spaced.usable();

  // When
  spaced.edit_files(3, 64);

  // Then
  EXPECT_EQ(spaced.usable(), before - 7);
}

// TU-108-25
TEST(SpaceAccountTest, CountsTheAttributeIcbOnAWriteOnceDisc) {
  // Given
  const BdrSpaced spaced;
  ASSERT_NE(spaced.harness, nullptr);
  const std::uint64_t before = spaced.usable();
  const std::vector<std::byte> value(50'000);

  // When
  for (const char* name : {"user.a", "user.b", "user.c", "user.d"}) {
    ASSERT_TRUE(
        succeeded(spaced.xattrs->set(spaced.harness->file_ino, name, value, XattrSetMode::kAny)));
  }

  // Then
  EXPECT_EQ(spaced.usable(), before - 5 - 4);
}

// 予約の全体に書き、公開して、まだ記録していない状態を作る。
void publish_as_written(const Spaced& spaced) {
  const EditGuard edits = spaced.harness->writer.hold_edits();
  const Snapshot before = spaced.harness->source.acquire();
  const Node& node = *before.node(kFileIno);
  std::vector<FileExtent> extents = extents_of(&node);
  for (FileExtent& extent : extents) {
    extent.kind = ExtentKind::kRecorded;
  }
  const std::array<std::shared_ptr<const Node>, 1> replaced{
      std::make_shared<const Node>(node.attr(), std::vector<DirEntry>{}, std::move(extents),
                                   node.covered_length(), false, nullptr, node.icb())};
  const std::array<Ino, 1> changed{kFileIno};
  auto next = std::make_shared<const MetadataTree>(before.version()->with_nodes(replaced));
  spaced.harness->writer.add_abandoned(edits, *next, changed);
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  spaced.harness->space.replace(change, before, *next, changed,
                                spaced.harness->writer.unrecorded_load(edits));
  spaced.harness->space.hold_node(change, kFileIno, before.version()->shared_node(kFileIno));
  spaced.harness->source.publish(std::move(next));
}

// TU-108-16
TEST(SpaceAccountTest, CountsAPublishedReservationAsBeforeUntilTheRecordingEnds) {
  // Given
  const Spaced spaced(5);
  ASSERT_TRUE(spaced.reserved(kFileIno, std::uint64_t{2} * kEccBlockSize));
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, std::size_t{2} * kEccBlockSize));
  const std::uint64_t before = spaced.usable();

  // When
  publish_as_written(spaced);

  // Then
  EXPECT_EQ(spaced.usable(), before);
}

// TU-108-17
TEST(SpaceAccountTest, CountsAFileEditedDuringTheRecordingByItsNewNode) {
  // Given
  const Spaced spaced(5);
  ASSERT_TRUE(spaced.reserved(kFileIno, std::uint64_t{2} * kEccBlockSize));
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, std::size_t{2} * kEccBlockSize));
  const std::uint64_t before = spaced.usable();
  publish_as_written(spaced);
  AttrChange change;
  change.mode = 0600;

  // When
  ASSERT_TRUE(succeeded(spaced.files->set_attributes(kFileIno, change)));

  // Then
  EXPECT_EQ(spaced.usable(), before - 2);
}

// TU-108-18
TEST(SpaceAccountTest, CountsARemovedFileOnceItIsRecorded) {
  // Given
  const Recorded recorded(std::size_t{3} * kEccBlockSize, kEccBlockSize);
  ASSERT_TRUE(recorded.is_ready);
  ASSERT_TRUE(recorded.removed("a"));
  const std::uint64_t before = recorded.usable();

  // When
  ASSERT_TRUE(recorded.flushed());

  // Then
  EXPECT_EQ(recorded.usable(), before + 3);
}

ByteRange first_blocks(std::uint64_t ecc_blocks) {
  return ByteRange{.offset = 0, .length = ecc_blocks * kEccBlockSize};
}

Result<PlacedReservation> place(const Spaced& spaced, const ByteRange& range) {
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  return spaced.harness->space.place(change, std::span{&range, 1});
}

// TU-108-19
TEST(SpaceAccountTest, PlacesAReservationInThePhysicalPartition) {
  // Given
  const Spaced spaced(5);

  // When
  const Result<PlacedReservation> placed = place(spaced, first_blocks(2));

  // Then
  ASSERT_NE(placed.value_or_null(), nullptr);
  const std::vector<FileExtent>& extents = placed.value_or_null()->extents;
  ASSERT_FALSE(extents.empty());
  EXPECT_EQ(extents.front().kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(extents.front().location.partition_reference_number, fixture::kPhysicalReference);
  EXPECT_EQ(spaced.usable(), 3U);
}

// TU-108-20
TEST(SpaceAccountTest, PlacesNothingBeyondTheUsableSpace) {
  // Given
  const Spaced spaced(5);

  // When
  const Result<PlacedReservation> placed = place(spaced, first_blocks(6));

  // Then
  ASSERT_NE(placed.error_if_failed(), nullptr);
  EXPECT_EQ(placed.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(spaced.usable(), 5U);
}

// TU-108-21
TEST(SpaceAccountTest, ReportsNoSpaceWhenTheEstimateExceedsTheFreeSpace) {
  // Given
  const Spaced spaced(1);
  spaced.harness->fs.set_space(nullptr);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, std::size_t{4} * kEccBlockSize));
  spaced.harness->space.touch(spaced.harness->space.begin_change(), kFileIno);

  // Then
  EXPECT_EQ(spaced.usable(), 0U);
}

// TU-108-22
TEST(SpaceAccountTest, LetsARoundUseHalfOfTheReserve) {
  const Spaced rewritable(5);
  const BdrSpaced write_once;
  ASSERT_NE(write_once.harness, nullptr);
  constexpr std::uint64_t kWriteOnceReserve = 66;

  EXPECT_EQ(rewritable.harness->space.round_limit(), 5 + kReserve - (kReserve / 2) - 2);
  EXPECT_EQ(write_once.harness->space.round_limit(),
            (write_once.harness->committer.free_blocks() / kLogicalBlocksPerEccBlock) -
                (kWriteOnceReserve / 2) - 2);
}

// TU-108-23
TEST(SpaceAccountTest, RefusesAWriteWhenAReservationTakesTheSpace) {
  // Given
  const Spaced spaced(3);
  ASSERT_TRUE(succeeded(place(spaced, first_blocks(3))));

  // When
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  const bool is_admitted =
      spaced.harness->space.admits_write(change, fixture::kInnerUniqueId + 2, 0, 100);

  // Then
  EXPECT_FALSE(is_admitted);
}

// 予約 `extent` を持つ file の `written_at` に 1 ECC ブロックを書いて、使える空きが減る数。
std::uint64_t used_by_writing(const FileExtent& extent, std::uint64_t written_at) {
  const Spaced spaced(40);
  const Snapshot before = spaced.harness->source.acquire();
  const Node& node = *before.node(kFileIno);
  InodeAttr attr = node.attr();
  attr.size = std::uint64_t{4} * kEccBlockSize;
  const std::vector<FileExtent> reserved{extent};
  const std::array<std::shared_ptr<const Node>, 1> replaced{
      std::make_shared<const Node>(attr, std::vector<DirEntry>{}, place_extents({}, reserved),
                                   attr.size, false, nullptr, node.icb())};
  spaced.harness->source.publish(
      std::make_shared<const MetadataTree>(before.version()->with_nodes(replaced)));
  {
    const SpaceAccount::Change change = spaced.harness->space.begin_change();
    spaced.harness->space.touch(change, kFileIno);
  }
  const std::uint64_t unwritten = spaced.usable();
  EXPECT_TRUE(spaced.wrote(kFileIno, written_at, kEccBlockSize));
  return unwritten - spaced.usable();
}

// ファイルの先頭からの 2 ECC ブロックの予約。
FileExtent reserved_at(std::uint32_t first_block, PartitionRef partition) {
  return FileExtent{.file_offset = 0,
                    .length = std::uint64_t{2} * kEccBlockSize,
                    .location = LogicalBlockAddress{.logical_block_number = first_block,
                                                    .partition_reference_number = partition},
                    .kind = ExtentKind::kNotRecorded};
}

// TU-108-26
TEST(SpaceAccountTest, CountsAWriteBehindAReservation) {
  const FileExtent reserved = reserved_at(3200, fixture::kPhysicalReference);

  EXPECT_EQ(used_by_writing(reserved, kEccBlockSize), 0U);
  EXPECT_EQ(used_by_writing(reserved, std::uint64_t{2} * kEccBlockSize), 1U);
}

// TU-108-28
TEST(SpaceAccountTest, AdmitsRewritingDirtyDataWhenTheEstimateExceedsTheFreeSpace) {
  // Given
  const Spaced spaced(1);
  spaced.harness->fs.set_space(nullptr);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, std::size_t{4} * kEccBlockSize));
  spaced.harness->space.touch(spaced.harness->space.begin_change(), kFileIno);

  // When
  const SpaceAccount::Change change = spaced.harness->space.begin_change();

  // Then
  EXPECT_TRUE(spaced.harness->space.admits_write(change, kFileIno, 100, 1000));
  EXPECT_FALSE(
      spaced.harness->space.admits_write(change, kFileIno, std::uint64_t{4} * kEccBlockSize, 1000));
}

// Metadata File を 1 回伸ばす分だけの空きがあり、Metadata Partition に空きが無いとき、`added`
// が入るか。
bool admits_with_one_extension(const UnrecordedLoad& added) {
  const Spaced spaced(16, 0);
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  return spaced.harness->space.admits_load(change, added);
}

// TU-108-31
TEST(SpaceAccountTest, AdmitsANodeThatFitsInOneExtension) {
  EXPECT_TRUE(admits_with_one_extension(UnrecordedLoad{.nodes = 1}));
}

// TU-108-32
TEST(SpaceAccountTest, RefusesNodesBeyondOneExtension) {
  EXPECT_FALSE(admits_with_one_extension(UnrecordedLoad{.nodes = 257}));
}

// TU-108-33
TEST(SpaceAccountTest, RefusesNamesBeyondOneExtension) {
  EXPECT_FALSE(admits_with_one_extension(
      UnrecordedLoad{.nodes = 1, .name_bytes = std::uint64_t{511} * kLogicalBlockSize}));
}

// TU-108-34
TEST(SpaceAccountTest, RefusesAttributesBeyondOneExtension) {
  EXPECT_FALSE(admits_with_one_extension(UnrecordedLoad{.nodes = 1, .attribute_ecc_blocks = 16}));
}

// TU-108-35
TEST(SpaceAccountTest, AdmitsANodeThatFitsInTheMetadataPartitionWithoutUsableSpace) {
  // Given
  const Spaced spaced(0);
  const EditGuard edits = spaced.harness->writer.hold_edits();
  ASSERT_TRUE(succeeded(spaced.harness->committer.allocate_data(4)));
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  spaced.harness->space.refresh(change, {}, spaced.harness->writer.unrecorded_load(edits), {});

  // When
  const bool is_admitted = spaced.harness->space.admits_load(change, UnrecordedLoad{.nodes = 1});

  // Then
  EXPECT_TRUE(is_admitted);
}

// TU-108-36
TEST(SpaceAccountTest, CountsAWriteIntoAPlacedReservationThatIsNotAligned) {
  EXPECT_EQ(used_by_writing(reserved_at(3201, fixture::kPhysicalReference), 0), 1U);
}

// 64 KiB の予約の先頭の 1 ブロックを記録した状態。
struct PartlyRecorded : Spaced {
  PartlyRecorded()
      : Spaced(20),
        is_ready(reserved(kFileIno, kEccBlockSize) && wrote(kFileIno, 0, kLogicalBlockSize) &&
                 flushed()) {}

  bool is_ready = false;
};

// TU-108-37
TEST(SpaceAccountTest, DoesNotCountAWriteIntoTheRestOfAPartlyRecordedReservation) {
  // Given
  const PartlyRecorded partly;
  ASSERT_TRUE(partly.is_ready);
  const std::uint64_t before = partly.usable();

  // When
  ASSERT_TRUE(partly.wrote(kFileIno, std::uint64_t{3} * kLogicalBlockSize, kLogicalBlockSize));

  // Then
  EXPECT_EQ(partly.usable(), before);
}

// TU-108-38
TEST(SpaceAccountTest, PlacesAReservationAtItsPositionInTheEccBlock) {
  // Given
  const Spaced spaced(5);
  constexpr std::uint32_t kLead = 6;

  // When
  const Result<PlacedReservation> result =
      place(spaced,
            ByteRange{.offset = std::uint64_t{kLead} * kLogicalBlockSize, .length = kEccBlockSize});

  // Then
  ASSERT_NE(result.value_or_null(), nullptr);
  const PlacedReservation& placed = *result.value_or_null();
  ASSERT_FALSE(placed.runs.empty());
  ASSERT_FALSE(placed.extents.empty());
  const std::uint32_t first = placed.runs.front().first_block;
  EXPECT_EQ(placed.extents.front().location.logical_block_number, first + kLead);
  ASSERT_FALSE(placed.unused.empty());
  EXPECT_EQ(placed.unused.front().first_block, first);
  EXPECT_EQ(placed.unused.front().block_count, kLead);
}

// TU-108-39
TEST(SpaceAccountTest, CountsNoMetadataForRewritingARecordedFile) {
  // Given
  const Spaced spaced(20, 0);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kEccBlockSize));
  ASSERT_TRUE(spaced.flushed());
  ASSERT_EQ(spaced.harness->committer.free_space().metadata.free_ecc_blocks(), 0U);
  const std::uint64_t before = spaced.usable();

  // When
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kEccBlockSize));

  // Then
  EXPECT_EQ(spaced.usable(), before - 1);
}

// 予約の先頭の 64 KiB を、新しい ECC ブロックへ書いて公開し、まだ記録していない状態を作る。
void publish_as_moved(const Spaced& spaced) {
  const EditGuard edits = spaced.harness->writer.hold_edits();
  const Snapshot before = spaced.harness->source.acquire();
  const Node& node = *before.node(kFileIno);
  const std::vector<FileExtent> old = extents_of(&node);
  const Result<std::vector<DataRun>> taken = spaced.harness->committer.allocate_data(1);
  ASSERT_NE(taken.value_or_null(), nullptr);
  const std::vector<DataPlacement> placement{
      DataPlacement{.file_offset = 0,
                    .length = kEccBlockSize,
                    .first_block = taken.value_or_null()->front().first_block}};
  const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
      node.attr(), std::vector<DirEntry>{},
      replace_extents(old, placement, fixture::kPhysicalReference, node.attr().size),
      node.covered_length(), false, nullptr, node.icb())};
  const std::array<Ino, 1> changed{kFileIno};
  auto next = std::make_shared<const MetadataTree>(before.version()->with_nodes(replaced));
  spaced.harness->writer.add_abandoned(edits, *next, changed);
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  spaced.harness->space.replace(change, before, *next, changed,
                                spaced.harness->writer.unrecorded_load(edits));
  spaced.harness->space.hold_node(change, kFileIno, before.version()->shared_node(kFileIno));
  static_cast<void>(spaced.harness->space.take_moved(
      change, old, FlushRange{.offset = 0, .length = kEccBlockSize}));
  spaced.harness->source.publish(std::move(next));
}

// TU-108-40
TEST(SpaceAccountTest, CountsAMovedReservationAsUsedUntilTheRecordingEnds) {
  // Given
  const PartlyRecorded partly;
  ASSERT_TRUE(partly.is_ready);
  ASSERT_TRUE(partly.wrote(kFileIno, std::uint64_t{3} * kLogicalBlockSize, kLogicalBlockSize));
  const std::uint64_t before = partly.usable();

  // When
  publish_as_moved(partly);

  // Then
  EXPECT_EQ(partly.usable(), before - 1);
}

// TU-108-42
TEST(SpaceAccountTest, CountsAWriteIntoAReservationOutsideThePhysicalPartition) {
  EXPECT_EQ(used_by_writing(reserved_at(3200, fixture::kPhysicalReference + 1), 0), 1U);
}

constexpr std::uint64_t kGib = std::uint64_t{1} << 30U;

// 末尾が ECC ブロックの途中にあるファイルを記録し、使える空きを 0 にした状態。
struct Filled : Spaced {
  Filled() : Spaced(2), is_ready(wrote(kFileIno, 0, 5000) && flushed()) {
    is_ready = is_ready && succeeded(place(*this, first_blocks(usable())));
  }

  // `size` に伸ばし、`steps` を行う編集が入るか。
  [[nodiscard]] bool admits(std::uint64_t size, std::span<const DirtyLayer::DirtyStep> steps,
                            std::uint64_t placed) const {
    const Snapshot now = harness->source.acquire();
    const Node& node = *now.node(kFileIno);
    InodeAttr attr = node.attr();
    attr.size = size;
    const Node edited(attr, std::vector<DirEntry>{}, extents_of(&node), node.covered_length(),
                      false, nullptr, node.icb());
    const SpaceAccount::Change change = harness->space.begin_change();
    return harness->space.admits_node(change, kFileIno, edited, steps, placed);
  }

  bool is_ready;
};

const std::array<DirtyLayer::DirtyStep, 1> kZeroedTail{DirtyLayer::DirtyStep{
    .kind = DirtyLayer::DirtyStep::Kind::kZero, .first = 5000, .second = 6000, .content = {}}};

// TU-108-43
TEST(SpaceAccountTest, RefusesTheZerosOfAGrownFileWithoutSpace) {
  const Filled filled;
  ASSERT_TRUE(filled.is_ready);
  ASSERT_EQ(filled.usable(), 0U);

  EXPECT_FALSE(filled.admits(100'000, kZeroedTail, 0));
}

// TU-108-44
TEST(SpaceAccountTest, AdmitsDiscardingDirtyDataWhenTheEstimateExceedsTheFreeSpace) {
  // Given
  const Filled filled;
  ASSERT_TRUE(filled.is_ready);
  filled.harness->fs.set_space(nullptr);
  ASSERT_TRUE(filled.wrote(kFileIno, 0, std::size_t{4} * kEccBlockSize));
  filled.harness->space.touch(filled.harness->space.begin_change(), kFileIno);
  const std::array<DirtyLayer::DirtyStep, 1> discarded{
      DirtyLayer::DirtyStep{.kind = DirtyLayer::DirtyStep::Kind::kDiscard,
                            .first = kEccBlockSize,
                            .second = std::uint64_t{4} * kEccBlockSize,
                            .content = {}}};

  // Then
  EXPECT_TRUE(filled.admits(kEccBlockSize, discarded, 0));
}

// TU-108-45
TEST(SpaceAccountTest, RefusesAnEditWithAPlacedReservationBeyondTheFreeSpace) {
  const Filled filled;
  ASSERT_TRUE(filled.is_ready);
  filled.harness->fs.set_space(nullptr);
  ASSERT_TRUE(filled.wrote(kFileIno, 0, kEccBlockSize));
  filled.harness->space.touch(filled.harness->space.begin_change(), kFileIno);

  EXPECT_FALSE(filled.admits(kEccBlockSize, {}, 1));
}

// 離れた `count` 個のエクステントを持つノード。
std::shared_ptr<const Node> scattered(const Node& node, std::uint32_t count) {
  std::vector<FileExtent> extents;
  extents.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    extents.push_back(FileExtent{
        .file_offset = std::uint64_t{index} * kLogicalBlockSize,
        .length = kLogicalBlockSize,
        .location = LogicalBlockAddress{.logical_block_number = 3200 + (index * 2),
                                        .partition_reference_number = fixture::kPhysicalReference},
        .kind = ExtentKind::kRecorded});
  }
  InodeAttr attr = node.attr();
  attr.size = std::uint64_t{count} * kLogicalBlockSize;
  return std::make_shared<const Node>(attr, std::vector<DirEntry>{}, std::move(extents), attr.size,
                                      false, nullptr, node.icb());
}

// エクステントが `count` 個のファイルを、記録済みとして木に置く。
template <typename Harness>
void place_scattered(Harness& harness, Ino ino, std::uint32_t count) {
  const Snapshot before = harness.source.acquire();
  const std::array<std::shared_ptr<const Node>, 1> replaced{scattered(*before.node(ino), count)};
  harness.source.publish(
      std::make_shared<const MetadataTree>(before.version()->with_nodes(replaced)));
}

// エクステントが `count` 個のファイルを編集したことにして、使える空きが減る数。
std::uint64_t used_by_editing(const BdrSpaced& spaced, std::uint32_t count) {
  place_scattered(*spaced.harness, spaced.harness->file_ino, count);
  const std::uint64_t before = spaced.harness->space.free_blocks();
  const EditGuard edits = spaced.harness->writer.hold_edits();
  const Snapshot now = spaced.harness->source.acquire();
  const std::array<Ino, 1> changed{spaced.harness->file_ino};
  spaced.harness->writer.add_abandoned(edits, *now.version(), changed);
  {
    const SpaceAccount::Change change = spaced.harness->space.begin_change();
    spaced.harness->space.replace(change, now, *now.version(), changed,
                                  spaced.harness->writer.unrecorded_load(edits));
  }
  return (before - spaced.harness->space.free_blocks()) / kLogicalBlocksPerEccBlock;
}

// TU-108-46
TEST(SpaceAccountTest, CountsTheExtentListOfAnEditedFile) {
  const BdrSpaced plain;
  const BdrSpaced listed;
  ASSERT_NE(plain.harness, nullptr);
  ASSERT_NE(listed.harness, nullptr);

  EXPECT_EQ(used_by_editing(listed, 3750), used_by_editing(plain, 1) + 1);
}

// TU-108-47
TEST(SpaceAccountTest, DoesNotCountAnExtentListThatFitsInTheFileEntry) {
  const BdrSpaced plain;
  const BdrSpaced listed;
  ASSERT_NE(plain.harness, nullptr);
  ASSERT_NE(listed.harness, nullptr);

  EXPECT_EQ(used_by_editing(listed, 100), used_by_editing(plain, 1));
}

// TU-108-48
TEST(SpaceAccountTest, DoesNotCountTheExtentListOfAnUneditedFile) {
  // Given
  const BdrSpaced spaced;
  ASSERT_NE(spaced.harness, nullptr);
  const std::uint64_t before = spaced.usable();

  // When
  place_scattered(*spaced.harness, spaced.harness->file_ino, 3750);
  {
    const SpaceAccount::Change change = spaced.harness->space.begin_change();
    spaced.harness->space.touch(change, spaced.harness->file_ino);
  }

  // Then
  EXPECT_EQ(spaced.usable(), before);
}

// TU-108-49
TEST(SpaceAccountTest, CountsZerosInsideAReservation) {
  // Given
  const Spaced spaced(10);
  ASSERT_TRUE(spaced.reserved(kFileIno, kEccBlockSize));
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kEccBlockSize));
  const std::uint64_t before = spaced.usable();

  // When
  ASSERT_TRUE(succeeded(spaced.files->allocate(kFileIno, FallocateMode::kZeroRange, 100, 100)));

  // Then
  EXPECT_EQ(spaced.usable(), before - 1);
}

// TU-108-50
TEST(SpaceAccountTest, NeedsTheDataWrittenWhenOnlyOverwritingFreesSpace) {
  // Given
  const Recorded recorded(kEccBlockSize, kEccBlockSize);
  ASSERT_TRUE(recorded.is_ready);
  ASSERT_TRUE(recorded.wrote(recorded.first, 0, kEccBlockSize));

  // When
  ASSERT_TRUE(was_refused(recorded));

  // Then
  EXPECT_EQ(need_of(recorded), SpaceNeed::kAll);
}

// TU-108-51
TEST(SpaceAccountTest, ForgetsARefusalWhenNothingWouldBeFreed) {
  // Given
  const Recorded recorded(kEccBlockSize, kEccBlockSize);
  ASSERT_TRUE(recorded.is_ready);
  ASSERT_TRUE(was_refused(recorded));

  // When
  const SpaceNeed first = need_of(recorded);
  ASSERT_TRUE(recorded.removed("a"));
  const SpaceNeed second = need_of(recorded);

  // Then
  EXPECT_EQ(first, SpaceNeed::kNone);
  EXPECT_EQ(second, SpaceNeed::kNone);
}

// 記録済みのファイル "old" を消した後の、残りが `usable` 個のときに要る書き出し。
SpaceNeed need_after_removing(std::uint64_t old_ecc_blocks, std::uint64_t usable) {
  const Spaced spaced(old_ecc_blocks + usable);
  EXPECT_TRUE(spaced.wrote(spaced.create("old"), 0, old_ecc_blocks * kEccBlockSize));
  EXPECT_TRUE(spaced.flushed());
  EXPECT_TRUE(spaced.removed("old"));
  return need_of(spaced);
}

// TU-108-52
TEST(SpaceAccountTest, NeedsTheEditsRecordedWhenLittleIsLeft) {
  EXPECT_EQ(need_after_removing(256, 100), SpaceNeed::kEdits);
}

// TU-108-53
TEST(SpaceAccountTest, NeedsNothingWhenLittleWouldBeFreed) {
  EXPECT_EQ(need_after_removing(255, 100), SpaceNeed::kNone);
}

// TU-108-54
TEST(SpaceAccountTest, NeedsNothingWhenMuchIsLeft) {
  EXPECT_EQ(need_after_removing(256, 4200), SpaceNeed::kNone);
}

// TU-108-55
TEST(SpaceAccountTest, NeedsTheDataWrittenWhenLittleIsLeftAndMuchIsOverwritten) {
  // Given
  const Spaced spaced(600);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, std::size_t{256} * kEccBlockSize));
  ASSERT_TRUE(spaced.flushed());

  // When
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, std::size_t{256} * kEccBlockSize));

  // Then
  EXPECT_EQ(need_of(spaced), SpaceNeed::kAll);
}

void note(const Spaced& spaced, SpaceNeed tried, bool was_freed) {
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  spaced.harness->space.note_flush(change, tried, was_freed);
}

// 1 ECC ブロックのファイルと、255 ECC ブロックのファイルを記録し、前者を消して断られた状態。
struct Refused : Spaced {
  Refused() : Spaced(400) {
    is_ready = wrote(create("a"), 0, kEccBlockSize) &&
               wrote(create("b"), 0, std::size_t{255} * kEccBlockSize) &&
               wrote(create("c"), 0, kEccBlockSize) && flushed() && removed("a") &&
               was_refused(*this);
  }

  bool is_ready = false;
};

// TU-108-56
TEST(SpaceAccountTest, NeedsTheDataWrittenWhenTheEditsFreedNothing) {
  const Refused refused;
  ASSERT_TRUE(refused.is_ready);
  ASSERT_EQ(need_of(refused), SpaceNeed::kEdits);

  note(refused, SpaceNeed::kEdits, false);

  EXPECT_EQ(need_of(refused), SpaceNeed::kAll);
}

// TU-108-57
TEST(SpaceAccountTest, NeedsNothingOnceWritingTheDataFreedNothing) {
  const Refused refused;
  ASSERT_TRUE(refused.is_ready);
  note(refused, SpaceNeed::kEdits, false);
  ASSERT_EQ(need_of(refused), SpaceNeed::kAll);

  note(refused, SpaceNeed::kAll, false);

  EXPECT_EQ(need_of(refused), SpaceNeed::kNone);
}

// TU-108-58
TEST(SpaceAccountTest, NeedsAnotherFlushOnlyWhenMuchMoreWouldBeFreed) {
  // Given
  const Refused refused;
  ASSERT_TRUE(refused.is_ready);
  note(refused, SpaceNeed::kAll, false);
  ASSERT_TRUE(was_refused(refused));

  // When
  ASSERT_TRUE(refused.removed("b"));
  const SpaceNeed first = need_of(refused);
  ASSERT_TRUE(refused.removed("c"));
  const SpaceNeed second = need_of(refused);

  // Then
  EXPECT_EQ(first, SpaceNeed::kNone);
  EXPECT_EQ(second, SpaceNeed::kEdits);
}

// 名前のファイルのブロックが空きに戻ったことを、ラウンドの終わりと同じく伝える。
void note_freed(const Spaced& spaced, const std::vector<FileExtent>& extents, SpaceNeed tried) {
  const std::vector<BlockRange> released =
      released_blocks(extents, {}, spaced.harness->committer.physical_reference());
  const EditGuard edits = spaced.harness->writer.hold_edits();
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  spaced.harness->space.refresh(change, released, spaced.harness->writer.unrecorded_load(edits),
                                spaced.harness->writer.unrecorded_inos(edits));
  spaced.harness->space.note_flush(change, tried, true);
}

std::vector<FileExtent> extents_named(const Spaced& spaced, const std::string& name) {
  return extents_of(spaced.harness->source.acquire().node(spaced.find(name)));
}

// Refused の状態から "c" も消し、`tried` のラウンドで "c" の場所だけが空いた後の判定。
SpaceNeed need_after_freeing_one(SpaceNeed tried) {
  const Refused refused;
  EXPECT_TRUE(refused.is_ready);
  const std::vector<FileExtent> freed = extents_named(refused, "c");
  EXPECT_TRUE(refused.removed("c"));
  note_freed(refused, freed, tried);
  return need_of(refused);
}

// TU-108-59
TEST(SpaceAccountTest, ForgetsTheRefusalOnceAllTheSpaceWasFreed) {
  // Given
  Spaced spaced(400);
  ASSERT_TRUE(spaced.wrote(spaced.create("a"), 0, kEccBlockSize));
  ASSERT_TRUE(spaced.wrote(spaced.create("b"), 0, std::size_t{255} * kEccBlockSize));
  ASSERT_TRUE(spaced.flushed());
  const std::vector<FileExtent> freed = extents_named(spaced, "a");
  ASSERT_TRUE(spaced.removed("a"));
  ASSERT_TRUE(was_refused(spaced));
  ASSERT_EQ(need_of(spaced), SpaceNeed::kEdits);

  // When
  note_freed(spaced, freed, SpaceNeed::kEdits);
  ASSERT_TRUE(spaced.removed("b"));

  // Then
  EXPECT_EQ(need_of(spaced), SpaceNeed::kNone);
}

// TU-108-71
TEST(SpaceAccountTest, KeepsNeedingAFlushWhileMoreWouldBeFreed) {
  EXPECT_EQ(need_after_freeing_one(SpaceNeed::kEdits), SpaceNeed::kEdits);
}

// TU-108-72
TEST(SpaceAccountTest, NeedsNothingOnceWritingTheDataFreedSomeSpace) {
  EXPECT_EQ(need_after_freeing_one(SpaceNeed::kAll), SpaceNeed::kNone);
}

// TU-108-62
TEST(SpaceAccountTest, CountsTheExtentListOfAFileBeforeItsFirstWrite) {
  // Given
  const BdrSpaced spaced;
  ASSERT_NE(spaced.harness, nullptr);
  SpaceAccount& space = spaced.harness->space;
  place_scattered(*spaced.harness, spaced.harness->file_ino, 60'000);
  const std::uint64_t usable = spaced.usable();
  {
    const SpaceAccount::Change change = space.begin_change();
    space.take(change, usable - 12);
  }

  // When
  const SpaceAccount::Change change = space.begin_change();
  const bool is_admitted =
      space.admits_write(change, spaced.harness->file_ino, kGib, kEccBlockSize);

  // Then
  EXPECT_FALSE(is_admitted);
}

// TU-108-63
TEST(SpaceAccountTest, ReturnsTheExtentListOnceTheEditIsRecorded) {
  // Given
  const BdrSpaced spaced;
  ASSERT_NE(spaced.harness, nullptr);
  const std::uint64_t before = spaced.usable();
  ASSERT_GT(used_by_editing(spaced, 3750), 0U);

  // When
  {
    const SpaceAccount::Change change = spaced.harness->space.begin_change();
    spaced.harness->space.refresh(change, {}, UnrecordedLoad{}, {});
  }

  // Then
  EXPECT_EQ(spaced.usable(), before);
}

// TU-108-64
TEST(SpaceAccountTest, RefusesTheFirstNodeWhenAnExtensionExceedsTheFreeSpace) {
  // Given
  const Spaced spaced(0, 0);
  const SpaceAccount::Change change = spaced.harness->space.begin_change();

  // Then
  EXPECT_FALSE(spaced.harness->space.admits_load(change, UnrecordedLoad{.nodes = 1}));
}

// TU-108-65
TEST(SpaceAccountTest, CountsAgainWhenAnotherEccBlockIsTouched) {
  // Given
  constexpr std::uint64_t kLast = std::uint64_t{255} * kEccBlockSize;
  const Spaced spaced(600);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kLast + kEccBlockSize));
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kLast));
  ASSERT_TRUE(spaced.wrote(spaced.create("new"), 0, 100));
  ASSERT_EQ(need_of(spaced), SpaceNeed::kNone);

  // When
  ASSERT_TRUE(spaced.wrote(kFileIno, kLast, kEccBlockSize));

  // Then
  EXPECT_EQ(need_of(spaced), SpaceNeed::kAll);
}

// TU-108-66
TEST(SpaceAccountTest, CountsAgainWhenTheFreeSpaceChanged) {
  // Given
  constexpr std::size_t kLength = std::size_t{256} * kEccBlockSize;
  const Spaced spaced(4700);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kLength));
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kLength));
  ASSERT_EQ(need_of(spaced), SpaceNeed::kNone);

  // When
  ASSERT_TRUE(spaced.reserved(spaced.create("reserved"), std::uint64_t{1000} * kEccBlockSize));

  // Then
  EXPECT_EQ(need_of(spaced), SpaceNeed::kAll);
}

// TU-108-67
TEST(SpaceAccountTest, KeepsAtMostSixtyFourMebibytesAsTheReserve) {
  // Given
  constexpr std::uint64_t kSingleLayerBlocks = 12'219'392;
  fixture::WritableVolume volume(kSingleLayerBlocks);
  std::optional<fixture::MountedVolume> mounted = fixture::prepared(volume);
  ASSERT_TRUE(mounted.has_value());
  const std::uint64_t next_unique_id = mounted->layout.integrity->next_unique_id;

  // When
  const fixture::Harness harness(volume, std::move(*mounted), Flusher::Config{}, next_unique_id);

  // Then
  EXPECT_EQ(harness.space.round_limit(),
            harness.committer.free_space().physical.free_ecc_blocks() - 512 - 2);
}

// 記録した "a" の内容を、1 ECC ブロックの長さで `location` にあることにする。
bool relocate(const Recorded& recorded, const LogicalBlockAddress& location) {
  const Snapshot before = recorded.harness->source.acquire();
  const Node& node = *before.node(recorded.first);
  std::vector<FileExtent> extents = extents_of(&node);
  if (extents.size() != 1) {
    return false;
  }
  extents.front().location = location;
  const std::array<std::shared_ptr<const Node>, 1> moved{
      std::make_shared<const Node>(node.attr(), std::vector<DirEntry>{}, std::move(extents),
                                   node.attr().size, false, nullptr, node.icb())};
  recorded.harness->source.publish(
      std::make_shared<const MetadataTree>(before.version()->with_nodes(moved)));
  return true;
}

LogicalBlockAddress location_of(const Recorded& recorded) {
  const Snapshot now = recorded.harness->source.acquire();
  return extents_of(now.node(recorded.first)).front().location;
}

// TU-108-68
TEST(SpaceAccountTest, DoesNotCountAnOverwrittenExtentOutOfStepWithTheEccBlocks) {
  // Given
  const Recorded recorded(kEccBlockSize, kEccBlockSize);
  ASSERT_TRUE(recorded.is_ready);
  LogicalBlockAddress location = location_of(recorded);
  ++location.logical_block_number;
  ASSERT_TRUE(relocate(recorded, location));
  ASSERT_TRUE(recorded.wrote(recorded.first, 0, kEccBlockSize));

  // When
  ASSERT_TRUE(was_refused(recorded));

  // Then
  EXPECT_EQ(need_of(recorded), SpaceNeed::kNone);
}

// TU-108-69
TEST(SpaceAccountTest, DoesNotCountAnOverwrittenExtentOutsideThePhysicalPartition) {
  // Given
  const Recorded recorded(kEccBlockSize, kEccBlockSize);
  ASSERT_TRUE(recorded.is_ready);
  LogicalBlockAddress location = location_of(recorded);
  ASSERT_EQ(location.partition_reference_number, fixture::kPhysicalReference);
  ++location.partition_reference_number;
  ASSERT_TRUE(relocate(recorded, location));
  ASSERT_TRUE(recorded.wrote(recorded.first, 0, kEccBlockSize));

  // When
  ASSERT_TRUE(was_refused(recorded));

  // Then
  EXPECT_EQ(need_of(recorded), SpaceNeed::kNone);
}

// TU-108-70
TEST(SpaceAccountTest, KeepsTheAnswerWhileNothingChanges) {
  // Given
  constexpr std::uint64_t kLength = std::uint64_t{255} * kEccBlockSize;
  const Spaced spaced(600);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kLength + kEccBlockSize));
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kLength));
  ASSERT_TRUE(spaced.wrote(spaced.create("new"), 0, 100));
  ASSERT_EQ(need_of(spaced), SpaceNeed::kNone);

  EXPECT_EQ(need_of(spaced), SpaceNeed::kNone);
}

// 空きを `ecc_blocks`、Metadata Partition の空いた ECC ブロックを `metadata` 個にした BD-RE。
struct Tight {
  explicit Tight(std::uint64_t ecc_blocks, std::uint64_t metadata = 0,
                 std::uint32_t alignment_blocks = kLogicalBlocksPerEccBlock)
      : volume(fixture::kRoomyDiscBlocks), mounted(fixture::prepared(volume)) {
    fixture::leave_free(mounted->free_space->physical, ecc_blocks);
    fixture::leave_free(mounted->free_space->metadata, metadata);
    mounted->free_space->metadata_alignment_blocks = alignment_blocks;
  }

  // Metadata File を伸ばすと Metadata Bitmap も移す大きさにする。
  void grow_metadata_bitmap() {
    constexpr std::uint32_t kBlocksInOneBlock = (2048 - 24) * 8;
    FreeSpaceMap& metadata = mounted->free_space->metadata;
    metadata.append_span(FreeSpaceSpan{.first_block = metadata.block_count(),
                                       .block_count = kBlocksInOneBlock - metadata.block_count(),
                                       .first_lba = 0});
    fixture::leave_free(metadata, 0);
  }

  [[nodiscard]] fixture::Harness& harness() {
    if (built == nullptr) {
      built = std::make_unique<fixture::Harness>(volume, std::move(*mounted));
    }
    return *built;
  }

  [[nodiscard]] bool admits(const UnrecordedLoad& load) {
    const SpaceAccount::Change change = harness().space.begin_change();
    return harness().space.admits_edit(change, load);
  }

  fixture::WritableVolume volume;
  std::optional<fixture::MountedVolume> mounted;
  std::unique_ptr<fixture::Harness> built;
};

// 続けて置くもの `count` 個（それぞれ `blocks` ブロック）を足す編集。
UnrecordedLoad pieces(std::uint64_t count, std::uint64_t blocks) {
  return UnrecordedLoad{.nodes = count,
                        .piece_blocks = count * blocks,
                        .piece_ecc_blocks = count * ((blocks + kLogicalBlocksPerEccBlock - 1) /
                                                     kLogicalBlocksPerEccBlock)};
}

// TU-108-73
TEST(SpaceAccountTest, AdmitsAnEditThatFitsInTheLastEccBlock) {
  EXPECT_TRUE(Tight(1).admits(pieces(1, 32)));
}

// TU-108-74
TEST(SpaceAccountTest, RefusesAnEditLargerThanTheFreeSpace) {
  EXPECT_FALSE(Tight(1).admits(pieces(1, 33)));
}

// TU-108-75
TEST(SpaceAccountTest, AdmitsAnEditThatFitsInTheMetadataPartition) {
  EXPECT_TRUE(Tight(0, 1).admits(pieces(1, 32)));
}

// TU-108-76
TEST(SpaceAccountTest, RefusesAnEditWhoseExtensionLeavesNoSpaceForTheDirtyData) {
  // Given
  Tight tight(2);
  tight.harness().fs.set_space(nullptr);
  ASSERT_TRUE(
      succeeded(tight.harness().fs.write_file(kFileIno, 0, std::vector<std::byte>(kEccBlockSize))));
  tight.harness().space.touch(tight.harness().space.begin_change(), kFileIno);

  EXPECT_FALSE(tight.admits(pieces(1, 32)));
}

// TU-108-77
TEST(SpaceAccountTest, AdmitsAnEditThatNeedsNoMoreThanBefore) {
  // Given
  Tight tight(1);
  tight.harness().fs.set_space(nullptr);
  ASSERT_TRUE(succeeded(tight.harness().fs.write_file(
      kFileIno, 0, std::vector<std::byte>(std::size_t{2} * kEccBlockSize))));
  tight.harness().space.touch(tight.harness().space.begin_change(), kFileIno);

  EXPECT_TRUE(tight.admits(UnrecordedLoad{.nodes = 1}));
}

// 1 つの編集を公開し、`refused` を断られた後の、空きのために要る書き出し。
SpaceNeed need_after_refusing(const UnrecordedLoad& recorded, const UnrecordedLoad& refused) {
  Tight tight(1);
  {
    const SpaceAccount::Change change = tight.harness().space.begin_change();
    tight.harness().space.refresh(change, {}, recorded, {});
  }
  EXPECT_FALSE(tight.admits(refused));
  return tight.harness().space.flush_need();
}

// TU-108-78
TEST(SpaceAccountTest, NeedsTheEditsRecordedAfterRefusingAnother) {
  EXPECT_EQ(need_after_refusing(pieces(1, 32), pieces(2, 32)), SpaceNeed::kEdits);
}

// TU-108-79
TEST(SpaceAccountTest, NeedsNothingAfterRefusingAnEditWithNothingToRecord) {
  EXPECT_EQ(need_after_refusing(UnrecordedLoad{}, pieces(2, 32)), SpaceNeed::kNone);
}

// TU-108-80
TEST(SpaceAccountTest, RefusesAnEditWhenTheMetadataBitmapMustMoveToo) {
  Tight tight(16);
  tight.grow_metadata_bitmap();

  EXPECT_FALSE(tight.admits(pieces(1, 32)));
}

// TU-108-81
TEST(SpaceAccountTest, RefusesAnEditWhenTheMetadataFileCannotBeExtended) {
  EXPECT_FALSE(Tight(8, 0, 512).admits(pieces(1, 32)));
}

// TU-108-82
TEST(SpaceAccountTest, RefusesAWriteThatLeavesNoSpaceForTheEdits) {
  // Given
  Tight tight(kReserve + 8);
  const SpaceAccount::Change change = tight.harness().space.begin_change();
  tight.harness().space.refresh(change, {}, pieces(1, kReserve * 32), {});

  // When
  const bool is_admitted =
      tight.harness().space.admits_write(change, kFileIno, 0, std::uint64_t{4} * kEccBlockSize);

  // Then
  EXPECT_FALSE(is_admitted);
}

// TU-108-83
TEST(SpaceAccountTest, CountsTheOverwrittenEntriesOfAWriteOnceDisc) {
  // Given
  const BdrSpaced spaced;
  ASSERT_NE(spaced.harness, nullptr);
  const SpaceAccount::Change change = spaced.harness->space.begin_change();
  const std::uint64_t free = spaced.harness->committer.free_blocks() / kLogicalBlocksPerEccBlock;

  EXPECT_FALSE(spaced.harness->space.admits_edit(
      change, UnrecordedLoad{.nodes = free, .entry_ecc_blocks = free}));
}

// TU-108-84
TEST(SpaceAccountTest, AdmitsSmallPiecesThatShareEccBlocks) {
  EXPECT_TRUE(Tight(6).admits(pieces(64, 1)));
}

// TU-108-86
TEST(SpaceAccountTest, DoesNotShareEccBlocksAmongTheRecordsThatSplit) {
  // Given
  UnrecordedLoad load = pieces(64, 1);
  load.entry_ecc_blocks = 9;

  EXPECT_FALSE(Tight(6).admits(load));
}

// TU-108-87
TEST(SpaceAccountTest, CountsWhatIsBeingRecorded) {
  // Given
  UnrecordedLoad load = pieces(1, 32);
  load.recording_ecc_blocks = 1;

  EXPECT_FALSE(Tight(1).admits(load));
}

// TU-108-85
TEST(SpaceAccountTest, IsTightBelowTheReserve) {
  EXPECT_FALSE(Tight(kReserve).harness().space.is_tight());
  EXPECT_TRUE(Tight(kReserve - 1).harness().space.is_tight());
}

// TU-108-88
TEST(SpaceAccountTest, UsesTheShareOfARoundWhileRestoring) {
  // Given
  Tight tight(kReserve);
  SpaceAccount& space = tight.harness().space;
  space.set_restoring(true);
  const SpaceAccount::Change change = space.begin_change();

  EXPECT_TRUE(space.admits_write(change, kFileIno, 0, std::uint64_t{4} * kEccBlockSize));
}

// TU-108-89
TEST(SpaceAccountTest, KeepsTheReserveAfterRestoring) {
  // Given
  Tight tight(kReserve);
  SpaceAccount& space = tight.harness().space;
  space.set_restoring(true);
  space.set_restoring(false);
  const SpaceAccount::Change change = space.begin_change();

  EXPECT_FALSE(space.admits_write(change, kFileIno, 0, std::uint64_t{4} * kEccBlockSize));
}

// 1 ECC ブロックの dirty を持つファイルがあり、記録していない編集が `load` のとき、もう 1 ECC
// ブロックの 書き込みを受け付けるか。
bool admits_beside(Tight& tight, const UnrecordedLoad& load) {
  fixture::Harness& harness = tight.harness();
  EXPECT_TRUE(harness.wrote(0, fixture::pattern_of(kEccBlockSize, 1)));
  SpaceAccount& space = harness.space;
  const SpaceAccount::Change change = space.begin_change();
  space.refresh(change, {}, load, {});
  EXPECT_TRUE(space.admits_write(change, kFileIno, 0, 1));
  return space.admits_write(change, kFileIno, kEccBlockSize, kEccBlockSize);
}

// TU-108-90
TEST(SpaceAccountTest, RefusesAnotherWriteWhenTheEditsNeedTheSpace) {
  Tight tight(kReserve + 60);

  EXPECT_FALSE(admits_beside(tight, pieces(1, (kReserve + 60) * 32)));
}

// 編集を断った後、`tried` のラウンドで一部が空いた後の判定。
SpaceNeed need_after_freeing_for_an_edit(Spaced& spaced, const std::vector<FileExtent>& freed) {
  {
    const SpaceAccount::Change change = spaced.harness->space.begin_change();
    EXPECT_FALSE(spaced.harness->space.admits_edit(change, pieces(1, 1U << 24U)));
  }
  note_freed(spaced, freed, SpaceNeed::kEdits);
  return need_of(spaced);
}

// TU-108-91
TEST(SpaceAccountTest, ForgetsARefusedEditOnceAllTheSpaceWasFreed) {
  // Given
  Spaced spaced(400);
  ASSERT_TRUE(spaced.wrote(spaced.create("a"), 0, kEccBlockSize));
  ASSERT_TRUE(spaced.flushed());
  const std::vector<FileExtent> freed = extents_named(spaced, "a");
  ASSERT_TRUE(spaced.removed("a"));
  ASSERT_TRUE(spaced.wrote(spaced.create("new"), 0, 100));

  EXPECT_EQ(need_after_freeing_for_an_edit(spaced, freed), SpaceNeed::kNone);
}

// TU-108-92
TEST(SpaceAccountTest, RemembersARefusedEditWhileMoreWouldBeFreed) {
  // Given
  Spaced spaced(400);
  ASSERT_TRUE(spaced.wrote(spaced.create("a"), 0, kEccBlockSize));
  ASSERT_TRUE(spaced.wrote(spaced.create("b"), 0, kEccBlockSize));
  ASSERT_TRUE(spaced.flushed());
  const std::vector<FileExtent> freed = extents_named(spaced, "a");
  ASSERT_TRUE(spaced.removed("a"));
  ASSERT_TRUE(spaced.removed("b"));

  EXPECT_EQ(need_after_freeing_for_an_edit(spaced, freed), SpaceNeed::kEdits);
}

// TU-108-93
TEST(SpaceAccountTest, NeedsAnotherFlushAfterAWhileThoughNothingWasFreed) {
  // Given
  const Refused refused;
  ASSERT_TRUE(refused.is_ready);
  note(refused, SpaceNeed::kAll, false);
  ASSERT_TRUE(was_refused(refused));

  // When
  std::this_thread::sleep_for(std::chrono::milliseconds{1100});

  // Then
  EXPECT_NE(need_of(refused), SpaceNeed::kNone);
}

// `entry_ecc_blocks` 個の ECC ブロックの File Entry を書き直し、1 ブロックずつ続けて置く 64
// 個を足す 編集。隙間の ECC ブロック 4 つ分になる
UnrecordedLoad rewriting(std::uint64_t entry_ecc_blocks) {
  UnrecordedLoad load = pieces(64, 1);
  load.entry_ecc_blocks = entry_ecc_blocks;
  return load;
}

// TU-108-94
TEST(SpaceAccountTest, CountsTheGapsInTheRecordsWhenThereAreManyGaps) {
  // Given
  Tight tight(6, 15);
  fixture::leave_many_gaps(tight.mounted->free_space->metadata);

  EXPECT_TRUE(tight.admits(rewriting(2)));
  EXPECT_FALSE(tight.admits(rewriting(3)));
}

// TU-108-95
TEST(SpaceAccountTest, DoesNotCountTheGapsWhenThereAreFew) {
  EXPECT_TRUE(Tight(6, 15).admits(rewriting(3)));
}

// TU-108-96
TEST(SpaceAccountTest, ExpectsMoreRecordsForMoreThanTheLimitOfNewBlocks) {
  EXPECT_TRUE(Tight(1000).admits(pieces(8191, 1)));

  EXPECT_FALSE(Tight(1000).admits(pieces(8192, 1)));
}

// TU-108-97
TEST(SpaceAccountTest, LeavesOneWriteOfARecordForTheNewBlocks) {
  EXPECT_TRUE(Tight(6, 15).admits(rewriting(7)));
  EXPECT_FALSE(Tight(6, 15).admits(rewriting(8)));
}

}  // namespace
}  // namespace rurifs
