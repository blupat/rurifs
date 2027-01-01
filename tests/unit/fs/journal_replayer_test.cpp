#include "rurifs/fs/journal_replayer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/recording_journal_sink.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::kFileIno;
using fixture::pattern_of;

constexpr NewOwner kOwner{.mode = 0640, .uid = 1000, .gid = 100, .umask = 0};

// 書き出しまでの部品と、編集の部品と、戻す部品
struct Replaying {
  Replaying()
      : mounted(fixture::prepared(volume)),
        harness(std::make_unique<fixture::Harness>(volume, std::move(*mounted))),
        files(harness->source, harness->dirty, harness->writer, harness->committer, harness->space,
              harness->fs, harness->statistics, 65536),
        names(harness->source, harness->dirty, harness->writer, harness->space, harness->fs),
        xattrs(harness->source, harness->writer, harness->space, volume.logger()),
        replayer(harness->fs, files, names, xattrs, harness->flusher, harness->space,
                 volume.logger()) {}

  // 編集を変更のログの代わりに `journal` に書かせる
  void record_into(fixture::RecordingJournalSink& journal) {
    harness->dirty.set_journal(&journal);
    names.set_journal(&journal);
    xattrs.set_journal(&journal);
  }

  [[nodiscard]] std::vector<std::byte> read(Ino ino, std::size_t length) const {
    std::vector<std::byte> out(length);
    const Result<std::size_t> read = harness->fs.read_file(ino, 0, out);
    const std::size_t* filled = read.value_or_null();
    out.resize(filled == nullptr ? 0 : *filled);
    return out;
  }

  [[nodiscard]] const Node* node(Ino ino) const {
    held = harness->source.acquire();
    return held.node(ino);
  }

  fixture::WritableVolume volume;
  std::optional<fixture::MountedVolume> mounted;
  std::unique_ptr<fixture::Harness> harness;
  FileEditor files;
  NamespaceEditor names;
  XattrEditor xattrs;
  JournalReplayer replayer;
  mutable Snapshot held;
};

std::vector<Sequenced<ChangeRecord>> sequenced(const std::vector<ChangeRecord>& records) {
  std::vector<Sequenced<ChangeRecord>> numbered;
  numbered.reserve(records.size());
  for (const ChangeRecord& record : records) {
    numbered.push_back(Sequenced<ChangeRecord>{.sequence = numbered.size() + 1, .record = record});
  }
  return numbered;
}

const MemorySink& capture(Replaying& replaying) {
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  replaying.volume.logger().add_sink(std::move(sink));
  replaying.volume.logger().set_level(LogLevel::kInfo);
  return records;
}

bool has_record(const MemorySink& sink, const std::string& text) {
  return std::ranges::any_of(sink.records(), [&text](const std::string& record) {
    return record.find(text) != std::string::npos;
  });
}

// TU-105-01
TEST(JournalReplayerTest, ReplaysEveryKindOfRecord) {
  // Given
  Replaying recorded;
  fixture::RecordingJournalSink journal;
  recorded.record_into(journal);
  const Result<InodeAttr> created = recorded.names.create(kRootIno, "new", kOwner);
  ASSERT_NE(created.value_or_null(), nullptr);
  const Ino ino = created.value_or_null()->ino;
  const Result<FileSystem::WriteOutcome> written =
      recorded.harness->fs.write_file(ino, 0, pattern_of(300, 0x21));
  ASSERT_NE(written.value_or_null(), nullptr);
  AttrChange mode;
  mode.mode = 0600;
  const Result<InodeAttr> changed = recorded.files.set_attributes(ino, mode);
  ASSERT_NE(changed.value_or_null(), nullptr);
  const Result<void> set =
      recorded.xattrs.set(ino, "user.a", pattern_of(3, 0x41), XattrSetMode::kAny);
  ASSERT_EQ(set.error_if_failed(), nullptr);
  const Result<void> punched = recorded.files.allocate(ino, FallocateMode::kPunchHole, 0, 100);
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  Replaying replayed;

  // When
  static_cast<void>(replayed.replayer.replay(sequenced(journal.records()), {}));

  // Then
  ASSERT_NE(replayed.node(ino), nullptr);
  EXPECT_EQ(replayed.read(ino, 300), recorded.read(ino, 300));
  EXPECT_EQ(replayed.node(ino)->attr().mode, recorded.node(ino)->attr().mode);
  EXPECT_EQ(replayed.node(ino)->xattr_spaces()->embedded,
            recorded.node(ino)->xattr_spaces()->embedded);
}

// TU-105-02
TEST(JournalReplayerTest, WarnsAboutARecordItCannotReplayAndContinues) {
  // Given
  Replaying replaying;
  const MemorySink& logged = capture(replaying);
  const std::vector<ChangeRecord> records{
      DataRecord{.ino = 999, .offset = 0, .bytes = pattern_of(4, 0x31)},
      DataRecord{.ino = kFileIno, .offset = 0, .bytes = pattern_of(4, 0x32)}};

  // When
  static_cast<void>(replaying.replayer.replay(sequenced(records), {}));

  // Then
  EXPECT_TRUE(has_record(logged, "journal record 1 (inode 999)"));
  EXPECT_EQ(replaying.read(kFileIno, 4), pattern_of(4, 0x32));
}

// TU-105-03
TEST(JournalReplayerTest, ReportsTheFilesAndBytesItReplayed) {
  // Given
  Replaying replaying;
  const MemorySink& logged = capture(replaying);
  const std::vector<ChangeRecord> records{
      BeginMarker{}, DataRecord{.ino = kFileIno, .offset = 0, .bytes = pattern_of(4, 0x31)},
      DataRecord{.ino = kFileIno, .offset = 4, .bytes = pattern_of(6, 0x32)},
      StopMarker{.reason = StopReason::kLimit}, RecordedMarker{}};

  // When
  static_cast<void>(replaying.replayer.replay(sequenced(records), {}));

  // Then
  EXPECT_TRUE(has_record(logged, "1 files written, 10 bytes"));
  EXPECT_FALSE(has_record(logged, "cannot replay"));
}

// TU-105-04
TEST(JournalReplayerTest, WarnsAboutEditsOfMissingNodes) {
  // Given
  Replaying replaying;
  const MemorySink& logged = capture(replaying);
  NamespaceRecord missing_directory;
  missing_directory.entries.push_back(
      EntryValue{.directory = 998, .name = "x", .entry = std::nullopt});
  NodeRecord missing_node;
  missing_node.node.ino = 997;
  const std::vector<ChangeRecord> records{
      missing_directory, AttributeRecord{.ino = 996, .change = {}},
      AllocateRecord{.ino = 995, .mode = FallocateMode::kReserve, .offset = 0, .length = 1},
      missing_node};

  // When
  static_cast<void>(replaying.replayer.replay(sequenced(records), {}));

  // Then
  EXPECT_TRUE(has_record(logged, "(inode 998)"));
  EXPECT_TRUE(has_record(logged, "(inode 996)"));
  EXPECT_TRUE(has_record(logged, "(inode 995)"));
  EXPECT_TRUE(has_record(logged, "(inode 997)"));
}

// TU-105-05
TEST(JournalReplayerTest, NamesNoInodeForMarkersAndEntrylessChanges) {
  EXPECT_EQ(target_of(BeginMarker{}), 0U);
  EXPECT_EQ(target_of(StopMarker{}), 0U);
  EXPECT_EQ(target_of(RecordedMarker{}), 0U);
  EXPECT_EQ(target_of(NamespaceRecord{}), 0U);
}

// TU-105-06
TEST(JournalReplayerTest, ContinuesWithoutLoggingBelowTheWarningLevel) {
  // Given
  Replaying replaying;
  replaying.volume.logger().set_level(LogLevel::kError);
  const std::vector<ChangeRecord> records{
      DataRecord{.ino = 999, .offset = 0, .bytes = pattern_of(4, 0x31)},
      DataRecord{.ino = kFileIno, .offset = 0, .bytes = pattern_of(4, 0x32)}};

  // When
  static_cast<void>(replaying.replayer.replay(sequenced(records), {}));

  // Then
  EXPECT_EQ(replaying.read(kFileIno, 4), pattern_of(4, 0x32));
}

constexpr std::size_t kEcc = kEccBlockSize;

// 使える空きを `usable` 個の ECC ブロックにした、戻す部品。
struct Limited : fixture::Spaced {
  // 戻す間は、余裕分のうち書き出しが使う分も使える。
  static constexpr std::uint64_t kShare = fixture::kReserve - ((fixture::kReserve / 2) + 2);

  explicit Limited(std::uint64_t usable) : Spaced(usable) { assemble(); }

  // 戻す間に使える空きを `ecc_blocks` 個にして、マウントし直す。
  [[nodiscard]] bool reopened_for_replay(std::uint64_t ecc_blocks) {
    if (!reopened(0)) {
      return false;
    }
    {
      const EditGuard edits = harness->writer.hold_edits();
      if (!fixture::succeeded(
              harness->committer.allocate_data(static_cast<std::uint32_t>(kShare - ecc_blocks)))) {
        return false;
      }
      const SpaceAccount::Change change = harness->space.begin_change();
      harness->space.refresh(change, {}, harness->writer.unrecorded_load(edits), {});
    }
    assemble();
    return true;
  }

  void assemble() {
    replayer.reset();
    xattrs = std::make_unique<XattrEditor>(harness->source, harness->writer, harness->space,
                                           volume.logger());
    replayer = std::make_unique<JournalReplayer>(harness->fs, *files, *names, *xattrs,
                                                 harness->flusher, harness->space, volume.logger());
  }

  std::unique_ptr<XattrEditor> xattrs;
  std::unique_ptr<JournalReplayer> replayer;
};

DataRecord data_at(std::uint64_t ecc_block, std::size_t ecc_blocks, std::uint8_t seed) {
  return DataRecord{
      .ino = kFileIno, .offset = ecc_block * kEcc, .bytes = pattern_of(ecc_blocks * kEcc, seed)};
}

// TU-105-07
TEST(JournalReplayerTest, StopsAtTheFirstRecordThatDoesNotFit) {
  // Given
  Limited limited(0);
  ASSERT_TRUE(limited.reopened_for_replay(4));
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& logged = *sink;
  limited.volume.logger().add_sink(std::move(sink));
  limited.volume.logger().set_level(LogLevel::kInfo);
  const std::vector<ChangeRecord> records{data_at(0, 1, 1), data_at(1, 10, 2), data_at(0, 1, 3)};

  // When
  const bool is_complete = limited.replayer->replay(sequenced(records), {}).is_complete;

  // Then
  EXPECT_FALSE(is_complete);
  EXPECT_EQ(limited.harness->dirty.total_bytes(), kEcc);
  EXPECT_TRUE(has_record(logged, "journal record 2 (inode"));
  EXPECT_TRUE(has_record(logged, "journal record 3 (inode"));
  EXPECT_TRUE(has_record(logged, "replayed the journal: 1 records"));
}

// TU-105-08
TEST(JournalReplayerTest, TreatsDataThatIsAlreadyOnTheDiscAsReplayed) {
  // Given
  Limited limited(20);
  const DataRecord recorded = data_at(0, 8, 1);
  ASSERT_TRUE(fixture::succeeded(limited.harness->fs.write_file(kFileIno, 0, recorded.bytes)));
  ASSERT_TRUE(limited.flushed());
  ASSERT_TRUE(limited.reopened_for_replay(4));
  const std::vector<ChangeRecord> records{recorded, data_at(8, 2, 2)};

  // When
  const bool is_complete = limited.replayer->replay(sequenced(records), {}).is_complete;

  // Then
  EXPECT_TRUE(is_complete);
  EXPECT_EQ(limited.harness->dirty.total_bytes(), 2 * kEcc);
}

// TU-105-09
TEST(JournalReplayerTest, StopsAtDataThatDiffersFromTheDisc) {
  // Given
  Limited limited(20);
  ASSERT_TRUE(
      fixture::succeeded(limited.harness->fs.write_file(kFileIno, 0, data_at(0, 8, 1).bytes)));
  ASSERT_TRUE(limited.flushed());
  ASSERT_TRUE(limited.reopened_for_replay(4));
  DataRecord changed = data_at(0, 8, 1);
  changed.bytes.back() ^= std::byte{1};

  // When
  const bool is_complete =
      limited.replayer->replay(sequenced(std::vector<ChangeRecord>{changed}), {}).is_complete;

  // Then
  EXPECT_FALSE(is_complete);
  EXPECT_EQ(limited.harness->dirty.total_bytes(), 0U);
}

// TU-105-10
TEST(JournalReplayerTest, StopsAtDataThatCannotBeReadFromTheDisc) {
  // Given
  Limited limited(20);
  const DataRecord recorded = data_at(0, 8, 1);
  ASSERT_TRUE(fixture::succeeded(limited.harness->fs.write_file(kFileIno, 0, recorded.bytes)));
  ASSERT_TRUE(limited.flushed());
  ASSERT_TRUE(limited.reopened_for_replay(4));
  limited.volume.device().add_injection_rule(
      InjectionRule{.opcode = 0x28,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{.sense_key = 0x03, .asc = 0x11, .ascq = 0x00}});

  // When
  const bool is_complete =
      limited.replayer->replay(sequenced(std::vector<ChangeRecord>{recorded}), {}).is_complete;

  // Then
  EXPECT_FALSE(is_complete);
}

// TU-105-11
TEST(JournalReplayerTest, DoesNotCompareWithTheDiscWhenThereIsRoom) {
  // Given
  Limited limited(20);
  const DataRecord recorded = data_at(0, 2, 1);
  ASSERT_TRUE(fixture::succeeded(limited.harness->fs.write_file(kFileIno, 0, recorded.bytes)));
  ASSERT_TRUE(limited.flushed());
  ASSERT_TRUE(limited.reopened(20));
  limited.assemble();

  // When
  const bool is_complete =
      limited.replayer->replay(sequenced(std::vector<ChangeRecord>{recorded}), {}).is_complete;

  // Then
  EXPECT_TRUE(is_complete);
  EXPECT_EQ(limited.harness->dirty.total_bytes(), 2 * kEcc);
}

AttributeRecord resized(std::uint64_t size) {
  AttributeRecord record{.ino = kFileIno, .change = {}};
  record.change.size = size;
  return record;
}

std::vector<std::byte> content_of(const Limited& limited, std::size_t length) {
  std::vector<std::byte> out(length);
  const Result<std::size_t> read = limited.harness->fs.read_file(kFileIno, 0, out);
  const std::size_t* filled = read.value_or_null();
  out.resize(filled == nullptr ? 0 : *filled);
  return out;
}

// TU-105-12
TEST(JournalReplayerTest, SkipsAWriteThatALaterRecordDiscards) {
  // Given
  Limited limited(0);
  ASSERT_TRUE(limited.reopened_for_replay(24));
  const DataRecord last = data_at(0, 2, 2);

  // When
  const bool is_complete =
      limited.replayer
          ->replay(sequenced(std::vector<ChangeRecord>{data_at(0, 28, 1), resized(0), last}), {})
          .is_complete;

  // Then
  EXPECT_TRUE(is_complete);
  EXPECT_EQ(content_of(limited, 28 * kEcc), last.bytes);
}

// TU-105-13
TEST(JournalReplayerTest, SkipsNothingWhenTheLastStateDoesNotFit) {
  // Given
  Limited limited(0);
  ASSERT_TRUE(limited.reopened_for_replay(8));
  const DataRecord first = data_at(0, 6, 1);
  std::vector<ChangeRecord> records{resized(0), first};
  for (std::uint64_t block = 8; block < 12; ++block) {
    records.emplace_back(data_at(block, 1, 2));
  }
  records.emplace_back(data_at(0, 6, 3));

  // When
  const bool is_complete = limited.replayer->replay(sequenced(records), {}).is_complete;

  // Then
  EXPECT_FALSE(is_complete);
  EXPECT_EQ(content_of(limited, 6 * kEcc), first.bytes);
}

// TU-105-14
TEST(JournalReplayerTest, CountsNoSpaceForContentThatIsOnTheDisc) {
  // Given
  Limited limited(30);
  const DataRecord recorded = data_at(0, 18, 1);
  ASSERT_TRUE(fixture::succeeded(limited.harness->fs.write_file(kFileIno, 0, recorded.bytes)));
  ASSERT_TRUE(limited.flushed());
  ASSERT_TRUE(limited.reopened_for_replay(20));
  const std::vector<ChangeRecord> records{data_at(0, 18, 9), recorded, data_at(18, 3, 2)};

  // When
  const bool is_complete = limited.replayer->replay(sequenced(records), {}).is_complete;

  // Then
  EXPECT_TRUE(is_complete);
  EXPECT_EQ(limited.harness->dirty.total_bytes(), 3 * kEcc);
}

// 1 つ目の書き込みを覆う書き込みの前で空きが足りなくなる並びを戻し、1 つ目の内容が残るか。
void expect_first_write_kept(Limited& limited, const std::vector<ChangeRecord>& between,
                             const DataRecord& first) {
  // 同じ内容を繰り返し書いて、順に載せると入らないことがある量にする。
  std::vector<ChangeRecord> records{resized(0), first, first, first, first};
  records.insert(records.end(), between.begin(), between.end());
  records.emplace_back(data_at(0, 6, 3));

  EXPECT_FALSE(limited.replayer->replay(sequenced(records), {}).is_complete);
  EXPECT_EQ(content_of(limited, 6 * kEcc), first.bytes);
}

// TU-105-16
TEST(JournalReplayerTest, CountsTheSpaceOfAReservation) {
  Limited limited(0);
  ASSERT_TRUE(limited.reopened_for_replay(28));
  const Ino other = limited.create("other");
  ASSERT_NE(other, 0U);

  expect_first_write_kept(
      limited,
      {AllocateRecord{
          .ino = other, .mode = FallocateMode::kReserve, .offset = 0, .length = 25 * kEcc}},
      data_at(0, 6, 1));
}

// TU-105-17
TEST(JournalReplayerTest, CountsContentOnTheDiscThatAnEarlierRecordCutsOff) {
  // Given
  Limited limited(30);
  const Ino other = limited.create("other");
  ASSERT_NE(other, 0U);
  DataRecord recorded = data_at(0, 25, 5);
  recorded.ino = other;
  ASSERT_TRUE(fixture::succeeded(limited.harness->fs.write_file(other, 0, recorded.bytes)));
  ASSERT_TRUE(limited.flushed());
  ASSERT_TRUE(limited.reopened_for_replay(28));
  recorded.ino = limited.find("other");
  AttributeRecord cut = resized(0);
  cut.ino = recorded.ino;

  expect_first_write_kept(limited, {cut, recorded}, data_at(0, 6, 1));
}

// TU-105-18
TEST(JournalReplayerTest, CountsTheMetadataOfManyNames) {
  // Given
  Replaying recorded;
  fixture::RecordingJournalSink journal;
  recorded.record_into(journal);
  for (int index = 0; index < 600; ++index) {
    ASSERT_TRUE(fixture::succeeded(
        recorded.names.make_symlink(kRootIno, "s" + std::to_string(index), "t", kOwner)));
  }
  Limited limited(0);
  ASSERT_TRUE(limited.reopened_with((fixture::kReserve / 2) + 2 + 30, 0));
  limited.assemble();

  // When
  const std::vector<ChangeRecord> names = journal.records();
  const DataRecord first = data_at(0, 6, 1);
  std::vector<ChangeRecord> records{resized(0), first, first, first, first};
  records.insert(records.end(), names.begin(), names.end());
  records.emplace_back(data_at(0, 6, 3));
  static_cast<void>(limited.replayer->replay(sequenced(records), {}));

  // Then
  EXPECT_EQ(content_of(limited, 6 * kEcc).size(), 6 * kEcc);
}

// TU-105-15
TEST(JournalReplayerTest, SaysNothingAboutAMissingFileThatIsRemovedLater) {
  // Given
  Replaying replaying;
  const MemorySink& logged = capture(replaying);
  AttrChange mode;
  mode.mode = 0600;
  const std::vector<ChangeRecord> records{
      AttributeRecord{.ino = 999, .change = mode},
      NamespaceRecord{.entries = {}, .nodes = {}, .removed = {999}}};

  // When
  const bool is_complete = replaying.replayer.replay(sequenced(records), {}).is_complete;

  // Then
  EXPECT_TRUE(is_complete);
  EXPECT_FALSE(has_record(logged, "cannot replay"));
}

// TU-105-19
TEST(JournalReplayerTest, CountsTheExtendedAttributes) {
  // Given
  constexpr int kFiles = 24;
  Limited limited(100);
  for (int index = 0; index < kFiles; ++index) {
    ASSERT_NE(limited.create("f" + std::to_string(index)), 0U);
  }
  ASSERT_TRUE(limited.flushed());
  ASSERT_TRUE(limited.reopened_with((fixture::kReserve / 2) + 2 + 28, 0));
  limited.assemble();
  std::vector<ChangeRecord> attributes;
  for (int index = 0; index < kFiles; ++index) {
    const Ino ino = limited.find("f" + std::to_string(index));
    ASSERT_NE(ino, 0U);
    NodeValue value = node_value_of(*limited.harness->source.acquire().node(ino));
    value.spaces.icb.resize(60'000);
    attributes.emplace_back(NodeRecord{.node = value});
  }

  expect_first_write_kept(limited, attributes, data_at(0, 6, 1));
}

// TU-105-20
TEST(JournalReplayerTest, ContinuesAfterAWriteToAMissingFileWhileSkipping) {
  // Given
  Limited limited(0);
  ASSERT_TRUE(limited.reopened_for_replay(24));
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& logged = *sink;
  limited.volume.logger().add_sink(std::move(sink));
  DataRecord missing = data_at(0, 1, 7);
  missing.ino = 999;
  const DataRecord last = data_at(0, 2, 2);

  // When
  const bool is_complete =
      limited.replayer
          ->replay(
              sequenced(std::vector<ChangeRecord>{data_at(0, 28, 1), resized(0), missing, last}),
              {})
          .is_complete;

  // Then
  EXPECT_TRUE(is_complete);
  EXPECT_TRUE(has_record(logged, "(inode 999)"));
  EXPECT_EQ(content_of(limited, 28 * kEcc), last.bytes);
}

// TU-105-21
TEST(JournalReplayerTest, StopsAtAWriteThatDoesNotFitToAFileRemovedLater) {
  // Given
  Limited limited(0);
  ASSERT_TRUE(limited.reopened_for_replay(8));
  const Ino other = limited.create("other");
  ASSERT_NE(other, 0U);
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& logged = *sink;
  limited.volume.logger().add_sink(std::move(sink));
  DataRecord large = data_at(0, 12, 1);
  large.ino = other;
  const std::vector<ChangeRecord> records{
      large, NamespaceRecord{.entries = {}, .nodes = {}, .removed = {other}}, data_at(0, 12, 2)};

  // When
  const bool is_complete = limited.replayer->replay(sequenced(records), {}).is_complete;

  // Then
  EXPECT_FALSE(is_complete);
  EXPECT_TRUE(has_record(logged, "journal record 1 (inode"));
}

// TU-105-22
TEST(JournalReplayerTest, ComparesTheContentAfterAChangeOfTheModeOnly) {
  // Given
  Limited limited(30);
  const DataRecord recorded = data_at(0, 18, 1);
  ASSERT_TRUE(fixture::succeeded(limited.harness->fs.write_file(kFileIno, 0, recorded.bytes)));
  ASSERT_TRUE(limited.flushed());
  ASSERT_TRUE(limited.reopened_for_replay(20));
  AttributeRecord mode{.ino = kFileIno, .change = {}};
  mode.change.mode = 0600;
  const std::vector<ChangeRecord> records{data_at(0, 18, 9), mode, recorded, data_at(18, 3, 2)};

  // When
  const bool is_complete = limited.replayer->replay(sequenced(records), {}).is_complete;

  // Then
  EXPECT_TRUE(is_complete);
  EXPECT_EQ(limited.harness->dirty.total_bytes(), 3 * kEcc);
}

// TU-105-23
TEST(JournalReplayerTest, CountsTheRecordsItCannotReplay) {
  Replaying replaying;
  const std::vector<ChangeRecord> records{
      DataRecord{.ino = kFileIno, .offset = 0, .bytes = pattern_of(4, 0x32)},
      DataRecord{.ino = 999, .offset = 0, .bytes = pattern_of(4, 0x31)},
      DataRecord{.ino = 998, .offset = 0, .bytes = pattern_of(4, 0x31)}};

  const ReplayOutcome outcome = replaying.replayer.replay(sequenced(records), {});

  EXPECT_EQ(outcome.failed, 2U);
  EXPECT_NE(outcome.first_failure.find("journal record 2 (inode 999)"), std::string::npos);
}

// TU-105-24
TEST(JournalReplayerTest, ReportsNoFailureWhenEverythingIsReplayed) {
  Replaying replaying;
  const std::vector<ChangeRecord> records{
      DataRecord{.ino = kFileIno, .offset = 0, .bytes = pattern_of(4, 0x32)}};

  const ReplayOutcome outcome = replaying.replayer.replay(sequenced(records), {});

  EXPECT_EQ(outcome.failed, 0U);
  EXPECT_TRUE(outcome.first_failure.empty());
}

// `directory` の `name` を除くレコード
NamespaceRecord removal_of(const Node& directory, const std::string& name) {
  return NamespaceRecord{
      .entries = {EntryValue{
          .directory = directory.attr().ino, .name = name, .entry = std::nullopt}},
      .nodes = {node_value_of(directory)},
      .removed = {}};
}

// TU-105-25
TEST(JournalReplayerTest, ResolvesASecondNameThatARecordRemoves) {
  Replaying replaying;
  const Node* before = replaying.node(kRootIno);
  const Snapshot held = replaying.held;
  const std::vector<DirectoryName> names{{.directory = kRootIno, .name = "second"}};

  const ReplayOutcome outcome =
      replaying.replayer.replay(sequenced({removal_of(*before, "second")}), names);

  EXPECT_EQ(outcome.failed, 0U);
  EXPECT_TRUE(outcome.second_names.empty());
  EXPECT_NE(replaying.node(kRootIno), before);
}

// TU-105-26
TEST(JournalReplayerTest, ResolvesASecondNameThatARecordPuts) {
  Replaying replaying;
  const Node* root = replaying.node(kRootIno);
  const DirEntry entry{.name = "second",
                       .ino = kFileIno,
                       .kind = FileKind::kRegular,
                       .hidden = false,
                       .unique_id = 17};
  NamespaceRecord record = removal_of(*root, "second");
  record.entries.front().entry = entry;
  const std::vector<DirectoryName> names{{.directory = kRootIno, .name = "second"}};

  const ReplayOutcome outcome = replaying.replayer.replay(sequenced({record}), names);

  EXPECT_EQ(outcome.failed, 0U);
  EXPECT_TRUE(outcome.second_names.empty());
}

// TU-105-27
TEST(JournalReplayerTest, KeepsASecondNameThatNoRecordTouches) {
  Replaying replaying;
  const Node* root = replaying.node(kRootIno);
  const std::vector<DirectoryName> names{{.directory = kRootIno, .name = "second"}};

  const ReplayOutcome outcome =
      replaying.replayer.replay(sequenced({removal_of(*root, "other")}), names);

  EXPECT_EQ(outcome.failed, 0U);
  EXPECT_EQ(outcome.second_names, names);
}

// TU-105-28
TEST(JournalReplayerTest, KeepsASecondNameWhoseRecordCannotBeReplayed) {
  Replaying replaying;
  const Node* root = replaying.node(kRootIno);
  NamespaceRecord record = removal_of(*root, "second");
  record.entries.push_back(EntryValue{.directory = 999, .name = "a", .entry = std::nullopt});
  const std::vector<DirectoryName> names{{.directory = kRootIno, .name = "second"}};

  const ReplayOutcome outcome = replaying.replayer.replay(sequenced({record}), names);

  EXPECT_EQ(outcome.failed, 1U);
  EXPECT_EQ(outcome.second_names, names);
}

// TU-105-29
TEST(JournalReplayerTest, ReplaysTheChangedAttributesOfASymlink) {
  // Given
  Replaying recorded;
  fixture::RecordingJournalSink journal;
  recorded.record_into(journal);
  const Result<InodeAttr> made = recorded.names.make_symlink(kRootIno, "link", "file", kOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  const Ino ino = made.value_or_null()->ino;
  AttrChange change;
  change.modify = FileTime{std::chrono::microseconds{1'400'000'000'000'002}};
  change.uid = 1234;
  change.gid = 5678;
  ASSERT_TRUE(fixture::succeeded(recorded.files.set_attributes(ino, change)));
  Replaying replayed;

  // When
  const ReplayOutcome outcome = replayed.replayer.replay(sequenced(journal.records()), {});

  // Then
  EXPECT_EQ(outcome.failed, 0U);
  ASSERT_NE(replayed.node(ino), nullptr);
  const InodeAttr& attr = replayed.node(ino)->attr();
  EXPECT_EQ(attr.times.modify, change.modify);
  EXPECT_EQ(attr.times.access, recorded.node(ino)->attr().times.access);
  EXPECT_EQ(attr.uid, change.uid);
  EXPECT_EQ(attr.gid, change.gid);
}

}  // namespace
}  // namespace rurifs
