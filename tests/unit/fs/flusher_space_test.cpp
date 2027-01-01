#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <future>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "support/fixture/bdr_flush_harness.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/temporary_journal.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::Harness;
using fixture::kFileIno;
using fixture::MountedVolume;
using fixture::pattern_of;
using fixture::Spaced;
using fixture::succeeded;
using fixture::TemporaryJournal;

constexpr std::size_t kEcc = kEccBlockSize;

const Node* child_named(const MountedVolume& mounted, const std::string& name) {
  for (const DirEntry& entry : mounted.tree.root()->children()) {
    if (entry.name == name) {
      return mounted.tree.node(entry.ino);
    }
  }
  return nullptr;
}

// ディスクに記録されたルートのファイルのサイズ。無ければ値が無い。
std::optional<std::uint64_t> size_on_disc(Spaced& spaced, const std::string& name) {
  const std::optional<MountedVolume> after = spaced.volume.mount();
  if (!after.has_value()) {
    return std::nullopt;
  }
  const Node* node = child_named(*after, name);
  return node == nullptr ? std::nullopt : std::make_optional(node->attr().size);
}

// ディスクを読み直して読んだ内容。
std::vector<std::byte> content_on_disc(Spaced& spaced, Ino ino, std::size_t length) {
  std::optional<MountedVolume> after = spaced.volume.mount();
  if (!after.has_value()) {
    return {};
  }
  fixture::Harness reader(spaced.volume, std::move(*after));
  std::vector<std::byte> out(length);
  const Result<std::size_t> read = reader.fs.read_file(ino, 0, out);
  const std::size_t* filled = read.value_or_null();
  out.resize(filled == nullptr ? 0 : *filled);
  return out;
}

bool resized(const Spaced& spaced, Ino ino, std::uint64_t size) {
  AttrChange change;
  change.size = size;
  return succeeded(spaced.files->set_attributes(ino, change));
}

// 使える空きのうち 2 ECC ブロックを残して "old" が使い、記録した状態。
struct Recorded : Spaced {
  explicit Recorded(std::uint64_t old_ecc_blocks, const Flusher::Config& config = Flusher::Config{})
      : Spaced(old_ecc_blocks + 2, fixture::kNoLimit, config),
        old(create("old")),
        is_ready(wrote(old, 0, old_ecc_blocks * kEcc) && flushed()) {}

  Ino old;
  bool is_ready;
};

// "old" が既定で 8 ECC
// ブロックを使い、書き込みに使わせない量のうちラウンドが使ってよい分も埋めた状態。
struct Crowded : Recorded {
  explicit Crowded(const Flusher::Config& config = Flusher::Config{},
                   std::uint64_t old_ecc_blocks = 8)
      : Recorded(old_ecc_blocks, config) {
    fill_reserve();
  }

  void fill_reserve() const {
    const EditGuard edits = harness->writer.hold_edits();
    static_cast<void>(harness->committer.allocate_data((fixture::kReserve / 2) - 2));
    const SpaceAccount::Change change = harness->space.begin_change();
    harness->space.refresh(change, {}, harness->writer.unrecorded_load(edits),
                           harness->writer.unrecorded_inos(edits));
  }

  // 空きの判定を通さずに載せる（受け付けた後に空きが減ったときと同じ状態を作る）。
  [[nodiscard]] bool forced(Ino ino, std::uint64_t offset, std::size_t length) const {
    harness->fs.set_space(nullptr);
    const bool is_written = wrote(ino, offset, length);
    harness->fs.set_space(&harness->space);
    harness->space.touch(harness->space.begin_change(), ino);
    return is_written;
  }
};

// TU-86-162
TEST(FlusherSpaceTest, RecordsARemovalBeforeTheContentThatNeedsItsSpace) {
  // Given
  Crowded crowded;
  ASSERT_TRUE(crowded.is_ready);
  ASSERT_NE(crowded.create("other"), 0U);
  ASSERT_TRUE(crowded.flushed());
  ASSERT_TRUE(crowded.removed("other"));
  const Ino created = crowded.create("new");
  ASSERT_TRUE(crowded.removed("old"));
  ASSERT_TRUE(crowded.forced(created, 0, 6 * kEcc));

  // When
  const bool is_flushed = crowded.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_FALSE(size_on_disc(crowded, "other").has_value());
  EXPECT_FALSE(size_on_disc(crowded, "old").has_value());
  EXPECT_EQ(content_on_disc(crowded, created, 6 * kEcc), pattern_of(6 * kEcc, 1));
}

// TU-86-163
TEST(FlusherSpaceTest, RecordsTheFilesThatFitWhenAnotherDoesNot) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{0};
  Crowded crowded(config);
  ASSERT_TRUE(crowded.is_ready);
  const Ino large = crowded.create("large");
  const Ino small = crowded.create("small");
  ASSERT_TRUE(crowded.forced(large, 0, 30 * kEcc));
  ASSERT_TRUE(crowded.forced(small, 0, kEcc));

  // When
  const bool is_flushed = crowded.flushed();

  // Then
  EXPECT_FALSE(is_flushed);
  EXPECT_EQ(size_on_disc(crowded, "small"), kEcc);
  EXPECT_EQ(size_on_disc(crowded, "large"), 0U);
  EXPECT_EQ(crowded.harness->dirty.total_bytes(), 30 * kEcc);
}

// TU-86-164
TEST(FlusherSpaceTest, RecordsATruncatedFileBeforeItsNewContent) {
  // Given
  Crowded crowded;
  ASSERT_TRUE(crowded.is_ready);
  ASSERT_TRUE(resized(crowded, crowded.old, 0));
  ASSERT_TRUE(crowded.forced(crowded.old, 0, 7 * kEcc));

  // When
  const bool is_flushed = crowded.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(crowded, crowded.old, 7 * kEcc), pattern_of(7 * kEcc, 1));
}

// TU-86-165
TEST(FlusherSpaceTest, RecordsTheLeadingPartOfAFileThatOverwritesWhatRemains) {
  // Given
  Crowded crowded;
  ASSERT_TRUE(crowded.is_ready);
  ASSERT_TRUE(resized(crowded, crowded.old, 100));
  ASSERT_TRUE(crowded.forced(crowded.old, 50, 30 * kEcc));
  const std::uint64_t limit = crowded.harness->space.round_limit();
  ASSERT_GT(limit, 0U);

  // When
  const Result<void> finished = crowded.harness->flusher.finish();

  // Then
  ASSERT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(finished.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(size_on_disc(crowded, "old"), kEcc);
}

// TU-86-166
TEST(FlusherSpaceTest, FailsWhenNothingCanBeWrittenOrRecorded) {
  // Given
  const Crowded crowded;
  ASSERT_TRUE(crowded.is_ready);
  const Ino created = crowded.create("new");
  ASSERT_TRUE(crowded.flushed());
  ASSERT_TRUE(crowded.forced(created, 0, 8 * kEcc));

  // When
  const Result<void> finished = crowded.harness->flusher.finish();

  // Then
  ASSERT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(finished.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_TRUE(crowded.harness->flusher.has_failed());
}

// TU-86-167
TEST(FlusherSpaceTest, SynchronizesTheJournalBeforeRecordingWithoutTheContent) {
  // Given
  TemporaryJournal temporary;
  Journal journal(temporary.store, temporary.calls, temporary.logger, StateRecord{}, temporary.key);
  const Result<void> started = journal.start(temporary.key, false, 1);
  ASSERT_TRUE(succeeded(started));
  Crowded crowded;
  ASSERT_TRUE(crowded.is_ready);
  crowded.harness->dirty.set_journal(&journal);
  crowded.harness->flusher.set_journal(&journal);
  ASSERT_TRUE(resized(crowded, crowded.old, 0));
  ASSERT_TRUE(crowded.forced(crowded.old, 0, 7 * kEcc));
  temporary.calls.pause_syncs();

  // When
  std::future<bool> flushed = std::async(std::launch::async, &Spaced::flushed, &crowded);
  temporary.calls.wait_until_paused();
  const std::optional<std::uint64_t> size_before_the_sync = size_on_disc(crowded, "old");
  temporary.calls.resume_syncs();

  // Then
  EXPECT_EQ(size_before_the_sync, 8 * kEcc);
  EXPECT_TRUE(flushed.get());
}

// TU-86-168
TEST(FlusherSpaceTest, DoesNotSynchronizeTheJournalWhenTheContentIsWrittenFirst) {
  // Given
  TemporaryJournal temporary;
  Journal journal(temporary.store, temporary.calls, temporary.logger, StateRecord{}, temporary.key);
  const Result<void> started = journal.start(temporary.key, false, 1);
  ASSERT_TRUE(succeeded(started));
  Recorded crowded(8);
  ASSERT_TRUE(crowded.is_ready);
  crowded.harness->dirty.set_journal(&journal);
  crowded.harness->flusher.set_journal(&journal);
  const Ino created = crowded.create("new");
  ASSERT_TRUE(crowded.wrote(created, 0, kEcc));
  const std::size_t before = temporary.calls.count(fixture::FaultyFileCalls::Call::kSync);

  // When
  const bool is_flushed = crowded.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(temporary.calls.count(fixture::FaultyFileCalls::Call::kSync), before);
}

// TU-86-170
TEST(FlusherSpaceTest, UsesNoSpaceOfAWriteOnceDiscForAFileThatDoesNotFit) {
  // Given
  fixture::BdrVolume volume;
  const std::unique_ptr<fixture::BdrHarness> harness = fixture::BdrHarness::make(volume);
  ASSERT_NE(harness, nullptr);
  NamespaceEditor names(harness->source, harness->dirty, harness->writer, harness->space,
                        harness->fs);
  ASSERT_TRUE(harness->wrote(0, pattern_of(kEcc, 1)));
  ASSERT_TRUE(succeeded(harness->flusher.finish()));
  const Result<InodeAttr> large = names.create(kRootIno, "large", fixture::kOwner);
  ASSERT_NE(large.value_or_null(), nullptr);
  ASSERT_TRUE(succeeded(names.unlink(kRootIno, "file")));
  const std::uint64_t free_before = harness->committer.free_blocks() / kLogicalBlocksPerEccBlock;
  harness->fs.set_space(nullptr);
  ASSERT_TRUE(succeeded(harness->fs.write_file(large.value_or_null()->ino, 0,
                                               std::vector<std::byte>(free_before * kEcc))));

  // When
  const Result<void> finished = harness->flusher.finish();

  // Then
  EXPECT_FALSE(succeeded(finished));
  EXPECT_GE(harness->committer.free_blocks() / kLogicalBlocksPerEccBlock, free_before - 8);
  const std::optional<fixture::Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(fixture::child_of(*after->tree.root(), "file"), nullptr);
}

// 書き出す前の使える空きから、書き出した後の使える空きへの増減（ECC ブロック）。
template <typename HarnessType>
std::int64_t change_by_flushing(HarnessType& harness) {
  const auto before = static_cast<std::int64_t>(harness.space.free_blocks());
  EXPECT_TRUE(succeeded(harness.flusher.finish()));
  const auto after = static_cast<std::int64_t>(harness.space.free_blocks());
  return (after - before) / static_cast<std::int64_t>(kLogicalBlocksPerEccBlock);
}

// 作ったファイルの inode 番号。失敗したら 0。
template <typename HarnessType>
Ino wrote_new_file(HarnessType& harness, NamespaceEditor& names, const std::string& name,
                   std::size_t length) {
  const Result<InodeAttr> created = names.create(kRootIno, name, fixture::kOwner);
  const InodeAttr* attr = created.value_or_null();
  if (attr == nullptr) {
    return 0;
  }
  static_cast<void>(names.release(attr->ino));
  return succeeded(harness.fs.write_file(attr->ino, 0, pattern_of(length, 1))) ? attr->ino : 0;
}

// 大きいファイル・小さいファイル 300 個・上書き・削除のそれぞれの後の、書き出しによる増減。
template <typename HarnessType>
std::vector<std::int64_t> changes_by_flushing(HarnessType& harness) {
  NamespaceEditor names(harness.source, harness.dirty, harness.writer, harness.space, harness.fs);
  std::vector<std::int64_t> changes;
  const Ino large = wrote_new_file(harness, names, "large", (50 * kEcc) + 100);
  EXPECT_NE(large, 0U);
  changes.push_back(change_by_flushing(harness));
  for (int index = 0; index < 300; ++index) {
    EXPECT_NE(wrote_new_file(harness, names, "f" + std::to_string(index), 5000), 0U);
  }
  changes.push_back(change_by_flushing(harness));
  EXPECT_TRUE(succeeded(harness.fs.write_file(large, 1000, pattern_of(10 * kEcc, 2))));
  changes.push_back(change_by_flushing(harness));
  EXPECT_TRUE(succeeded(names.unlink(kRootIno, "large")));
  changes.push_back(change_by_flushing(harness));
  return changes;
}

// TU-86-171
TEST(FlusherSpaceTest, EstimatesTheSpaceOfARewritableDiscWithinTwoEccBlocks) {
  // Given
  Spaced spaced(400);

  // When
  const std::vector<std::int64_t> changes = changes_by_flushing(*spaced.harness);

  // Then
  // 小さいファイルでは見積もった Metadata File
  // の伸長（16）が、上書きでは古い場所（11）が、削除では消した場所（50）が 戻る。
  const std::array<std::int64_t, 4> returned{0, 16, 11, 50};
  ASSERT_EQ(changes.size(), returned.size());
  for (std::size_t index = 0; index < returned.size(); ++index) {
    EXPECT_GE(changes[index], returned[index]) << index;
    EXPECT_LE(changes[index], returned[index] + 2) << index;
  }
}

// TU-86-173
TEST(FlusherSpaceTest, NeverUsesMoreOfAWriteOnceDiscThanEstimated) {
  // Given
  fixture::BdrVolume volume;
  const std::unique_ptr<fixture::BdrHarness> harness = fixture::BdrHarness::make(volume);
  ASSERT_NE(harness, nullptr);

  // When
  const std::vector<std::int64_t> changes = changes_by_flushing(*harness);

  // Then
  // 小さいファイル 300 個のメタデータの見積もり（追記 38 と、上書きと伸長の分）が最も多い。
  constexpr std::int64_t kMostEstimated = 45;
  ASSERT_EQ(changes.size(), 4U);
  for (const std::int64_t change : changes) {
    EXPECT_GE(change, 0);
    EXPECT_LE(change, kMostEstimated);
  }
}

// TU-86-220
TEST(FlusherSpaceTest, RecordsTheOtherChangesAfterFailedWritesUseUpAWriteOnceDisc) {
  // Given
  fixture::BdrVolume volume;
  const std::unique_ptr<fixture::BdrHarness> harness = fixture::BdrHarness::make(volume);
  ASSERT_NE(harness, nullptr);
  NamespaceEditor names(harness->source, harness->dirty, harness->writer, harness->space,
                        harness->fs);
  constexpr std::uint64_t kLarge = 200;
  ASSERT_NE(wrote_new_file(*harness, names, "large", kLarge * kEcc), 0U);
  ASSERT_NE(wrote_new_file(*harness, names, "small", kEcc), 0U);
  InjectionRule rule = fixture::fail_writes(3);
  rule.skip_count = 40;
  // 初めの 1 回は、書き直しも失敗させる
  volume.device().inner.add_injection_rule(rule);
  while (harness->space.round_limit() >= kLarge) {
    volume.device().inner.add_injection_rule(rule);
    ASSERT_FALSE(succeeded(harness->flusher.finish()));
  }

  // When
  const Result<void> finished = harness->flusher.finish();

  // Then
  EXPECT_FALSE(succeeded(finished));
  const std::optional<fixture::Mounted> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const DirEntry* small = fixture::child_of(*after->tree.root(), "small");
  ASSERT_NE(small, nullptr);
  EXPECT_EQ(after->tree.node(small->ino)->attr().size, kEcc);
}

// 空きを `ecc_blocks` 個だけ残して使う。
bool leaves_only(Harness& harness, std::uint64_t ecc_blocks) {
  const EditGuard edits = harness.writer.hold_edits();
  const std::uint64_t free = harness.committer.free_space().physical.free_ecc_blocks();
  const bool is_taken =
      free >= ecc_blocks &&
      succeeded(harness.committer.allocate_data(static_cast<std::uint32_t>(free - ecc_blocks)));
  const SpaceAccount::Change change = harness.space.begin_change();
  harness.space.refresh(change, {}, harness.writer.unrecorded_load(edits),
                        harness.writer.unrecorded_inos(edits));
  return is_taken;
}

// file を `embedded` バイトの embedded data として記録し、許可を変えて、空きが無いまま書き出す。
// その後も file が記録していない編集を持つか。
std::optional<bool> stays_unrecorded(std::size_t embedded) {
  fixture::WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> mounted = fixture::prepared(volume);
  if (!mounted.has_value()) {
    return std::nullopt;
  }
  const Node& file = *mounted->tree.node(kFileIno);
  InodeAttr attr = file.attr();
  attr.size = embedded;
  const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
      attr, std::vector<DirEntry>{}, EmbeddedData(embedded, std::byte{0x41}), embedded, false,
      nullptr, file.icb())};
  mounted->tree = mounted->tree.with_nodes(replaced);
  fixture::Harness harness(volume, std::move(*mounted));
  FileEditor files(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                   harness.fs, harness.statistics, 65536);
  AttrChange change;
  change.mode = 0600;
  EXPECT_TRUE(succeeded(files.set_attributes(kFileIno, change)));
  EXPECT_TRUE(leaves_only(harness, fixture::kReserve / 2));
  harness.fs.set_space(nullptr);
  EXPECT_TRUE(succeeded(harness.fs.write_file(kFileIno, 200, pattern_of(10, 1))));
  EXPECT_FALSE(succeeded(harness.flusher.finish()));
  const EditGuard edits = harness.writer.hold_edits();
  return harness.writer.is_unrecorded(edits, kFileIno);
}

// TU-86-172
TEST(FlusherSpaceTest, WaitsForTheContentOfAFileRecordedAsEmbeddedData) {
  EXPECT_EQ(stays_unrecorded(100), true);
}

// TU-86-182
TEST(FlusherSpaceTest, RecordsAFileRecordedAsEmptyEmbeddedDataBeforeItsContent) {
  EXPECT_EQ(stays_unrecorded(0), false);
}

// TU-86-176
TEST(FlusherSpaceTest, RecordsATruncatedFileWhoseReservationWasWritten) {
  // Given
  Spaced recorded(40);
  const Ino old = recorded.create("old");
  ASSERT_TRUE(recorded.wrote(old, 0, 18 * kEcc));
  ASSERT_TRUE(recorded.flushed());
  ASSERT_TRUE(resized(recorded, old, 0));
  ASSERT_TRUE(recorded.reserved(old, 20 * kEcc));
  ASSERT_TRUE(recorded.wrote(old, 0, 20 * kEcc));

  // When
  const bool is_flushed = recorded.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(recorded, old, 20 * kEcc), pattern_of(20 * kEcc, 1));
}

// TU-86-177
TEST(FlusherSpaceTest, RecordsARemovalBeforeTheContentOfAReservation) {
  // Given
  Spaced recorded(40);
  ASSERT_TRUE(recorded.wrote(recorded.create("old"), 0, 18 * kEcc));
  ASSERT_TRUE(recorded.flushed());
  const Ino created = recorded.create("new");
  ASSERT_TRUE(recorded.removed("old"));
  ASSERT_TRUE(recorded.reserved(created, 20 * kEcc));
  ASSERT_TRUE(recorded.wrote(created, 0, 20 * kEcc));

  // When
  const bool is_flushed = recorded.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_FALSE(size_on_disc(recorded, "old").has_value());
  EXPECT_EQ(content_on_disc(recorded, created, 20 * kEcc), pattern_of(20 * kEcc, 1));
}

// 書くファイルを選んだ後、書く前に、空きをすべて取る。書き出しの結果が失敗だったか。
bool fails_when_the_space_is_taken(const Spaced& spaced) {
  std::future<bool> flushed;
  {
    fixture::StageHold hold(*spaced.harness);
    flushed = std::async(std::launch::async, &Spaced::flushed, &spaced);
    hold.until_data_stage();
    const FreeSpaceMap& physical = spaced.harness->committer.free_space().physical;
    const auto free = static_cast<std::uint32_t>(physical.free_ecc_blocks());
    EXPECT_TRUE(succeeded(spaced.harness->committer.allocate_data(free)));
  }
  return !flushed.get();
}

// TU-86-180
TEST(FlusherSpaceTest, KeepsTheDataDirtyWhenTheSpaceIsTakenAfterTheCheck) {
  // Given
  const Spaced spaced(10);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, 2 * kEcc));

  // When
  const bool is_failed = fails_when_the_space_is_taken(spaced);

  // Then
  EXPECT_TRUE(is_failed);
  EXPECT_EQ(spaced.harness->dirty.total_bytes(), 2 * kEcc);
}

// TU-86-181
TEST(FlusherSpaceTest, KeepsTheTailDirtyWhenTheSpaceIsTakenAfterTheCheck) {
  // Given
  const Spaced spaced(10);
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, 5000));

  // When
  const bool is_failed = fails_when_the_space_is_taken(spaced);

  // Then
  EXPECT_TRUE(is_failed);
  EXPECT_EQ(spaced.harness->dirty.total_bytes(), 5000U);
}

constexpr std::uint64_t kBlock = kLogicalBlockSize;

std::vector<FileExtent> extents_now(const Spaced& spaced, Ino ino) {
  return extents_of(spaced.harness->source.acquire().node(ino));
}

// TU-86-186
TEST(FlusherSpaceTest, KeepsTheUnwrittenPartsOfAReservationNotRecorded) {
  // Given
  Spaced spaced(20);
  ASSERT_TRUE(spaced.reserved(kFileIno, 4 * kEcc));
  ASSERT_TRUE(spaced.wrote(kFileIno, kEcc + (3 * kBlock), kBlock));

  // When
  const bool is_flushed = spaced.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  const std::optional<MountedVolume> after = spaced.volume.mount();
  ASSERT_TRUE(after.has_value());
  const std::vector<FileExtent> extents = extents_of(after->tree.node(kFileIno));
  ASSERT_EQ(extents.size(), 3U);
  EXPECT_EQ(extents[0].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(extents[1].kind, ExtentKind::kRecorded);
  EXPECT_EQ(extents[1].file_offset, kEcc + (3 * kBlock));
  EXPECT_EQ(extents[1].length, kBlock);
  EXPECT_EQ(extents[2].kind, ExtentKind::kNotRecorded);
}

// TU-86-187
TEST(FlusherSpaceTest, MovesTheWholeEccBlockOfAPartlyRecordedReservation) {
  // Given
  const Spaced spaced(20);
  ASSERT_TRUE(spaced.reserved(kFileIno, kEcc));
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kBlock));
  ASSERT_TRUE(spaced.flushed());
  const std::uint32_t old_block =
      extents_now(spaced, kFileIno).front().location.logical_block_number;
  ASSERT_TRUE(spaced.wrote(kFileIno, 3 * kBlock, kBlock));

  // When
  const bool is_flushed = spaced.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  const std::vector<FileExtent> extents = extents_now(spaced, kFileIno);
  ASSERT_EQ(extents.size(), 4U);
  const std::uint32_t new_block = extents.front().location.logical_block_number;
  EXPECT_NE(new_block, old_block);
  for (const FileExtent& extent : extents) {
    EXPECT_EQ(extent.location.logical_block_number, new_block + (extent.file_offset / kBlock));
  }
  EXPECT_EQ(spaced.harness->committer.free_space().physical.free_mask(old_block), 0xFFFFFFFFU);
}

// TU-86-188
TEST(FlusherSpaceTest, KeepsDataWrittenToTheReservationAfterThePlan) {
  // Given
  Spaced spaced(20);
  ASSERT_TRUE(spaced.reserved(kFileIno, kEcc));
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kBlock));
  std::future<bool> flushed;
  bool is_written = false;

  // When
  {
    fixture::StageHold hold(*spaced.harness);
    flushed = std::async(std::launch::async, &Spaced::flushed, &spaced);
    hold.until_data_stage();
    is_written = spaced.wrote(kFileIno, 4 * kBlock, kBlock);
  }
  const bool is_flushed = flushed.get() && spaced.flushed();

  // Then
  ASSERT_TRUE(is_written);
  EXPECT_TRUE(is_flushed);
  std::vector<std::byte> expected(kEcc);
  std::ranges::copy(pattern_of(kBlock, 1), expected.begin());
  std::ranges::copy(pattern_of(kBlock, 1), expected.begin() + (4 * kBlock));
  EXPECT_EQ(content_on_disc(spaced, kFileIno, kEcc), expected);
}

bool keeps_only(const Spaced& spaced, std::uint64_t ecc_blocks) {
  return leaves_only(*spaced.harness, ecc_blocks);
}

// 64 KiB の区切り 40 個を予約して記録し、空きを `reserve` だけにした状態。40 個は、ラウンドで
// 使える ECC ブロックの数より多い。
struct FullyReserved : Spaced {
  static constexpr std::uint64_t kParts = 40;

  explicit FullyReserved(std::uint64_t left = 0)
      : Spaced(kParts + 2 + left),
        is_ready(reserved(kFileIno, kParts * kEcc) && flushed() &&
                 keeps_only(*this, fixture::kReserve + left)) {}

  // どの区切りにも、`block` 番目の 1 ブロックを書く。
  [[nodiscard]] bool write_each(std::uint64_t block) const {
    bool is_written = true;
    for (std::uint64_t part = 0; part < kParts; ++part) {
      is_written = is_written && wrote(kFileIno, (part * kEcc) + (block * kBlock), kBlock);
    }
    return is_written;
  }

  [[nodiscard]] bool changed_mode() const {
    AttrChange change;
    change.mode = 0600;
    return succeeded(files->set_attributes(kFileIno, change));
  }

  [[nodiscard]] static std::vector<std::byte> content_with_blocks(
      const std::vector<std::uint64_t>& blocks) {
    const std::vector<std::byte> pattern = pattern_of(kBlock, 1);
    std::vector<std::byte> content(kParts * kEcc);
    for (std::uint64_t part = 0; part < kParts; ++part) {
      for (const std::uint64_t block : blocks) {
        std::ranges::copy(pattern, content.begin() + static_cast<std::ptrdiff_t>((part * kEcc) +
                                                                                 (block * kBlock)));
      }
    }
    return content;
  }

  bool is_ready = false;
};

// さらに、どの区切りにも先頭の 1 ブロックを記録した状態。
struct PartlyRecorded : FullyReserved {
  explicit PartlyRecorded(std::uint64_t left = 0) : FullyReserved(left) {
    is_ready =
        is_ready && write_each(0) && flushed() && keeps_only(*this, fixture::kReserve + left);
  }

  // どの区切りにも書いた後、記録した先頭の 1 ブロックの途中へ縮めて、伸ばす。
  [[nodiscard]] bool wrote_and_cut() const {
    return write_each(5) && resized(*this, kFileIno, kCutSize) &&
           resized(*this, kFileIno, kGrownSize);
  }

  static constexpr std::uint64_t kCutSize = ((kParts - 1) * kEcc) + 1000;
  static constexpr std::uint64_t kGrownSize = ((kParts - 1) * kEcc) + 9000;
};

// TU-86-189
TEST(FlusherSpaceTest, SplitsAFileThatFillsMoreReservationsThanARoundCanMove) {
  // Given
  PartlyRecorded partly;
  ASSERT_TRUE(partly.is_ready);
  ASSERT_EQ(partly.usable(), 0U);
  ASSERT_TRUE(partly.write_each(5));
  const std::uint64_t rounds_before = partly.harness->statistics.snapshot().flush_rounds_started;

  // When
  const bool is_flushed = partly.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_GT(partly.harness->statistics.snapshot().flush_rounds_started - rounds_before, 1U);
  EXPECT_EQ(content_on_disc(partly, kFileIno, PartlyRecorded::kParts * kEcc),
            PartlyRecorded::content_with_blocks({0, 5}));
}

// TU-86-190
TEST(FlusherSpaceTest, SplitsAnEditedFileWhoseDirtyDataOverwritesNothing) {
  // Given
  PartlyRecorded partly;
  ASSERT_TRUE(partly.is_ready);
  ASSERT_TRUE(partly.changed_mode());
  ASSERT_TRUE(partly.write_each(5));

  // When
  const bool is_flushed = partly.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(partly, kFileIno, PartlyRecorded::kParts * kEcc),
            PartlyRecorded::content_with_blocks({0, 5}));
}

// TU-86-191
TEST(FlusherSpaceTest, SplitsAnEditedFileThatOverwritesRecordedData) {
  // Given
  PartlyRecorded partly;
  ASSERT_TRUE(partly.is_ready);
  ASSERT_TRUE(partly.changed_mode());
  ASSERT_TRUE(partly.write_each(5));
  ASSERT_TRUE(partly.wrote(kFileIno, (PartlyRecorded::kParts - 1) * kEcc, kBlock));

  // When
  const bool is_flushed = partly.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(partly, kFileIno, PartlyRecorded::kParts * kEcc),
            PartlyRecorded::content_with_blocks({0, 5}));
}

// TU-86-193
TEST(FlusherSpaceTest, SplitsAFileThatWasCutAndGrown) {
  // Given
  PartlyRecorded partly(1);
  ASSERT_TRUE(partly.is_ready);
  ASSERT_TRUE(partly.wrote_and_cut());

  // When
  const bool is_flushed = partly.flushed();

  // Then
  std::vector<std::byte> expected = PartlyRecorded::content_with_blocks({0, 5});
  expected.resize(PartlyRecorded::kCutSize);
  expected.resize(PartlyRecorded::kGrownSize);
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(partly, kFileIno, PartlyRecorded::kParts * kEcc), expected);
}

// `writes` 回の書き込みの後に止まったときの、ディスクの内容と、書き出しが成功したか。
std::optional<std::pair<std::vector<std::byte>, bool>> content_after_writes(std::uint32_t writes) {
  PartlyRecorded partly(1);
  if (!partly.is_ready || !partly.wrote_and_cut()) {
    return std::nullopt;
  }
  InjectionRule rule = fixture::fail_writes(1'000'000);
  rule.skip_count = writes;
  partly.volume.device().add_injection_rule(rule);
  const bool is_flushed = partly.flushed();
  return std::make_pair(content_on_disc(partly, kFileIno, PartlyRecorded::kParts * kEcc),
                        is_flushed);
}

// TU-86-194
TEST(FlusherSpaceTest, NeverRecordsTheGrownSizeWithoutTheZeros) {
  bool is_finished = false;
  std::size_t partly_recorded = 0;
  for (std::uint32_t writes = 0; !is_finished; ++writes) {
    const auto stopped = content_after_writes(writes);
    ASSERT_TRUE(stopped.has_value());
    const auto& [content, is_flushed] = *stopped;
    if (content.size() != PartlyRecorded::kParts * kEcc) {
      const auto erased = std::span{content}.subspan(
          std::min<std::size_t>(content.size(), PartlyRecorded::kCutSize));
      EXPECT_EQ(content.size(), PartlyRecorded::kGrownSize) << writes;
      EXPECT_TRUE(std::ranges::all_of(erased, [](std::byte each) { return each == std::byte{0}; }))
          << writes;
      partly_recorded +=
          content[((PartlyRecorded::kParts - 2) * kEcc) + (5 * kBlock) + 1] == std::byte{0} ? 1U
                                                                                            : 0U;
    }
    is_finished = is_flushed;
  }
  EXPECT_GT(partly_recorded, 0U);
}

// TU-86-195
TEST(FlusherSpaceTest, SplitsAFileRewrittenWhileItsReservationIsWritten) {
  // Given
  constexpr std::size_t kLength = FullyReserved::kParts * kEcc;
  FullyReserved full;
  ASSERT_TRUE(full.is_ready);
  ASSERT_TRUE(full.wrote(kFileIno, 0, kLength));
  std::future<bool> flushed;
  bool is_written = false;

  // When
  {
    fixture::StageHold hold(*full.harness);
    flushed = std::async(std::launch::async, &Spaced::flushed, &full);
    hold.until_record_stage();
    is_written = full.harness->wrote(0, pattern_of(kLength, 2));
  }
  const bool is_flushed = flushed.get() && full.flushed();

  // Then
  ASSERT_TRUE(is_written);
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(full, kFileIno, kLength), pattern_of(kLength, 2));
}

// TU-86-196
TEST(FlusherSpaceTest, SplitsARewrittenFileWhoseReservationWasReturned) {
  // Given
  FullyReserved full(60);
  ASSERT_TRUE(full.is_ready);
  ASSERT_TRUE(full.write_each(0));
  std::future<bool> flushed;
  bool is_written = true;

  // When
  {
    fixture::StageHold hold(*full.harness);
    flushed = std::async(std::launch::async, &Spaced::flushed, &full);
    hold.until_record_stage();
    for (std::uint64_t part = 0; part < FullyReserved::kParts; ++part) {
      is_written = is_written && full.harness->wrote(part * kEcc, pattern_of(kBlock, 2));
    }
    hold.until_next_stage();
    for (std::uint64_t part = 0; part < FullyReserved::kParts; ++part) {
      is_written =
          is_written && succeeded(full.files->allocate(kFileIno, FallocateMode::kPunchHole,
                                                       (part * kEcc) + kBlock, kEcc - kBlock));
    }
  }
  const bool is_flushed = flushed.get() && keeps_only(full, fixture::kReserve) && full.flushed();

  // Then
  ASSERT_TRUE(is_written);
  EXPECT_TRUE(is_flushed);
  std::vector<std::byte> expected(FullyReserved::kParts * kEcc);
  for (std::uint64_t part = 0; part < FullyReserved::kParts; ++part) {
    std::ranges::copy(pattern_of(kBlock, 2),
                      expected.begin() + static_cast<std::ptrdiff_t>(part * kEcc));
  }
  EXPECT_EQ(content_on_disc(full, kFileIno, expected.size()), expected);
}

// TU-86-197
TEST(FlusherSpaceTest, RecordsACutFileThatWasReservedAgain) {
  // Given
  constexpr std::size_t kReservedLength = 14 * kEcc;
  Spaced recorded(48);
  const Ino old = recorded.create("old");
  ASSERT_TRUE(recorded.wrote(old, 0, 30 * kEcc));
  ASSERT_TRUE(recorded.flushed());
  ASSERT_TRUE(keeps_only(recorded, fixture::kReserve + 16));
  ASSERT_TRUE(resized(recorded, old, 3000));
  ASSERT_TRUE(recorded.reserved(old, kReservedLength));
  ASSERT_TRUE(recorded.wrote(old, 2 * kEcc, 100));

  // When
  const bool is_flushed = recorded.flushed();

  // Then
  std::vector<std::byte> expected = pattern_of(3000, 1);
  expected.resize(kReservedLength);
  std::ranges::copy(pattern_of(100, 1), expected.begin() + (2 * kEcc));
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(recorded, old, kReservedLength), expected);
}

// TU-86-198
TEST(FlusherSpaceTest, UsesNoSpaceOfAWriteOnceDiscToOverwriteAFileThatDoesNotFit) {
  // Given
  fixture::BdrVolume volume;
  const std::unique_ptr<fixture::BdrHarness> harness = fixture::BdrHarness::make(volume);
  ASSERT_NE(harness, nullptr);
  ASSERT_TRUE(harness->wrote(0, pattern_of(kEcc, 1)));
  ASSERT_TRUE(succeeded(harness->flusher.finish()));
  const std::uint64_t free_before = harness->committer.free_blocks() / kLogicalBlocksPerEccBlock;
  harness->fs.set_space(nullptr);
  ASSERT_TRUE(harness->wrote(0, std::vector<std::byte>(free_before * kEcc)));

  // When
  const Result<void> finished = harness->flusher.finish();

  // Then
  EXPECT_FALSE(succeeded(finished));
  EXPECT_EQ(harness->committer.free_blocks() / kLogicalBlocksPerEccBlock, free_before);
}

// TU-86-199
TEST(FlusherSpaceTest, DoesNotSplitAnEditedFileThatOnlyNeedsNewSpace) {
  // Given
  const Crowded crowded;
  ASSERT_TRUE(crowded.is_ready);
  const Ino large = crowded.create("large");
  const Ino small = crowded.create("small");
  ASSERT_TRUE(crowded.flushed());
  AttrChange change;
  change.mode = 0600;
  ASSERT_TRUE(succeeded(crowded.files->set_attributes(large, change)));
  ASSERT_TRUE(crowded.forced(large, 0, 30 * kEcc));
  ASSERT_TRUE(crowded.forced(small, 0, kEcc));

  // When
  const bool is_flushed = crowded.flushed();

  // Then
  EXPECT_FALSE(is_flushed);
  EXPECT_EQ(crowded.harness->dirty.total_bytes(), 30 * kEcc);
}

// TU-86-200
TEST(FlusherSpaceTest, RecordsAGrownTailWhenNothingElseFits) {
  // Given
  constexpr std::size_t kCut = (2 * kEcc) + 1000;
  constexpr std::size_t kGrown = (2 * kEcc) + 3000;
  Spaced recorded(40);
  const Ino old = recorded.create("old");
  ASSERT_TRUE(recorded.wrote(old, 0, 30 * kEcc) && recorded.flushed());
  ASSERT_TRUE(succeeded(recorded.harness->fs.write_file(old, 0, pattern_of(2 * kEcc, 2))));
  ASSERT_TRUE(resized(recorded, old, kCut));
  ASSERT_TRUE(resized(recorded, old, kGrown));
  ASSERT_TRUE(keeps_only(recorded, (fixture::kReserve / 2) + 3));
  ASSERT_EQ(recorded.harness->space.round_limit(), 1U);

  // When
  const bool is_flushed = recorded.flushed();

  // Then
  std::vector<std::byte> expected = pattern_of(kCut, 1);
  expected.resize(kGrown);
  std::ranges::copy(pattern_of(2 * kEcc, 2), expected.begin());
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(recorded, old, kGrown), expected);
}

// 穴のあるファイルと、縮めて伸ばすファイル "old" を記録した状態。
struct Sparse : Spaced {
  static constexpr std::uint64_t kOldParts = 30;
  static constexpr std::uint64_t kTail = 40 * kEcc;

  Sparse()
      : Spaced(100),
        sparse(create("sparse")),
        old(create("old")),
        is_ready(wrote(sparse, kTail, kEcc) && wrote(old, 0, kOldParts * kEcc) && flushed()) {}

  [[nodiscard]] static std::vector<std::byte> cut_content() {
    std::vector<std::byte> expected = pattern_of(3000, 1);
    expected.resize(9000);
    return expected;
  }

  Ino sparse;
  Ino old;
  bool is_ready;
};

// TU-86-201
TEST(FlusherSpaceTest, KeepsTheSpaceForAFileEditedDuringTheRound) {
  // Given
  Sparse spaced;
  ASSERT_TRUE(spaced.is_ready);
  const Ino created = spaced.create("reserved");
  const Ino small = spaced.create("small");
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(keeps_only(spaced, fixture::kReserve + 20));
  ASSERT_TRUE(spaced.wrote(small, 0, 100));
  std::future<bool> flushed;
  bool is_edited = false;

  // When
  {
    fixture::StageHold hold(*spaced.harness);
    flushed = std::async(std::launch::async, &Spaced::flushed, &spaced);
    hold.until_data_stage();
    is_edited = resized(spaced, spaced.old, 3000) && resized(spaced, spaced.old, 9000) &&
                spaced.reserved(created, 15 * kEcc);
  }
  const bool is_flushed = flushed.get() && spaced.flushed();

  // Then
  ASSERT_TRUE(is_edited);
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(spaced, spaced.old, 9000), Sparse::cut_content());
}

// ファイル "old" を記録してマウントし直し、使える空きを `usable` 個にして、書き出しのスレッドを
// 動かした状態。`flush_interval` は、テストの間に期限が来ない長さである。
struct Running : Spaced {
  Running(std::uint64_t old_ecc_blocks, std::uint64_t usable) : Spaced(old_ecc_blocks + 2) {
    static_cast<void>(create("other"));
    is_ready = wrote(create("old"), 0, old_ecc_blocks * kEcc) && flushed() && reopened(usable);
    if (is_ready) {
      harness->flusher.start();
    }
  }

  // 使える空きに入らない書き込みを断らせて、書き出しに知らせる。
  [[nodiscard]] bool refused() const {
    const bool is_refused = !wrote(find("other"), 0, (usable() + 1) * kEcc);
    harness->flusher.on_refused();
    return is_refused;
  }

  // 使える空きが `ecc_blocks` 個以上になるのを待つ。
  [[nodiscard]] bool waited_for(std::uint64_t ecc_blocks) const {
    const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
    while (usable() < ecc_blocks) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    return true;
  }

  bool is_ready = false;
};

// TU-86-202
TEST(FlusherSpaceTest, FreesTheRemovedSpaceAfterARefusal) {
  // Given
  const Running running(8, 2);
  ASSERT_TRUE(running.is_ready);
  ASSERT_TRUE(running.removed("old"));

  // When
  ASSERT_TRUE(running.refused());

  // Then
  EXPECT_TRUE(running.waited_for(10));
  EXPECT_TRUE(running.wrote(running.find("other"), 0, 10 * kEcc));
}

// TU-86-215
TEST(FlusherSpaceTest, KeepsFreeingTheRemovedSpaceAfterAnUnrelatedFileWasFreed) {
  // Given
  Spaced recorded(20);
  ASSERT_TRUE(recorded.wrote(recorded.create("old"), 0, 8 * kEcc));
  ASSERT_TRUE(recorded.wrote(recorded.create("small"), 0, kEcc));
  ASSERT_NE(recorded.create("big"), 0U);
  ASSERT_TRUE(recorded.flushed());
  ASSERT_TRUE(recorded.reopened(4));
  recorded.harness->flusher.start();
  ASSERT_TRUE(recorded.wrote(recorded.create("new"), 0, kEcc));
  ASSERT_TRUE(recorded.removed("old"));
  ASSERT_TRUE(resized(recorded, recorded.find("small"), 0));

  // When
  ASSERT_FALSE(recorded.wrote(recorded.find("big"), 0, 10 * kEcc));
  recorded.harness->flusher.on_refused();

  // Then
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (recorded.usable() < 12 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
  }
  EXPECT_EQ(recorded.usable(), 12U);
}

// TU-86-203
TEST(FlusherSpaceTest, StartsNoRoundAfterARefusalWhenNothingWouldBeFreed) {
  // Given
  const Running running(8, 2);
  ASSERT_TRUE(running.is_ready);

  // When
  ASSERT_TRUE(running.refused());
  std::this_thread::sleep_for(std::chrono::milliseconds{200});

  // Then
  EXPECT_EQ(running.harness->statistics.snapshot().flush_rounds_started, 0U);
}

// TU-86-204
TEST(FlusherSpaceTest, FreesTheOverwrittenSpaceAfterARefusal) {
  // Given
  const Running running(8, 9);
  ASSERT_TRUE(running.is_ready);
  ASSERT_TRUE(running.wrote(running.find("old"), 0, 8 * kEcc));

  // When
  ASSERT_TRUE(running.refused());

  // Then
  EXPECT_TRUE(running.waited_for(9));
  EXPECT_EQ(running.harness->dirty.total_bytes(), 0U);
}

// TU-86-205
TEST(FlusherSpaceTest, FreesTheRemovedSpaceBeforeAnyRefusal) {
  // Given
  const Running running(256, 100);
  ASSERT_TRUE(running.is_ready);
  ASSERT_TRUE(running.removed("old"));

  // When
  running.harness->flusher.on_edited(kRootIno);

  // Then
  EXPECT_TRUE(running.waited_for(356));
}

// TU-86-206
TEST(FlusherSpaceTest, KeepsTheDataDirtyWhenRecordingTheRemovalFreesSpace) {
  // Given
  const Running running(256, 100);
  ASSERT_TRUE(running.is_ready);
  ASSERT_TRUE(running.wrote(running.find("other"), 0, kEcc));
  ASSERT_TRUE(running.removed("old"));

  // When
  running.harness->flusher.on_edited(kRootIno);

  // Then
  EXPECT_TRUE(running.waited_for(355));
  EXPECT_EQ(running.harness->dirty.total_bytes(), kEcc);
}

// TU-86-207
TEST(FlusherSpaceTest, FreesTheOverwrittenSpaceBeforeAnyRefusal) {
  // Given
  const Running running(256, 300);
  ASSERT_TRUE(running.is_ready);
  ASSERT_TRUE(running.wrote(running.find("old"), 0, 256 * kEcc));

  // When
  running.harness->flusher.on_written(DirtyLayer::WriteEffect{});

  // Then
  EXPECT_TRUE(running.waited_for(300));
  EXPECT_EQ(running.harness->dirty.total_bytes(), 0U);
}

// TU-86-208
TEST(FlusherSpaceTest, CountsThePaddingWrittenToFreeSpace) {
  // Given
  const Running running(256, 300);
  ASSERT_TRUE(running.is_ready);
  ASSERT_TRUE(running.wrote(running.find("other"), 0, 5000));
  ASSERT_TRUE(running.wrote(running.find("old"), 0, 256 * kEcc));

  // When
  running.harness->flusher.on_written(DirtyLayer::WriteEffect{});

  // Then
  ASSERT_TRUE(running.waited_for(299));
  const StatisticsView view = running.harness->statistics.snapshot();
  EXPECT_GT(view.padding_low_space, 0U);
  EXPECT_EQ(view.padding_flush_interval + view.padding_dirty_limit + view.padding_unmount, 0U);
}

// TU-86-209
TEST(FlusherSpaceTest, RecordsRemovalsFromManyDirectoriesInTheReserve) {
  // Given
  constexpr int kDirectories = 40;
  constexpr int kNames = 480;
  constexpr int kStep = 48;
  const std::string suffix(196, 'x');
  Spaced spaced(400);
  const Ino linked = spaced.create("linked");
  std::vector<std::string> directories;
  for (int index = 0; index < kDirectories; ++index) {
    directories.push_back("d" + std::to_string(index));
    const Result<InodeAttr> made =
        spaced.names->make_directory(kRootIno, directories.back(), fixture::kOwner);
    ASSERT_NE(made.value_or_null(), nullptr);
    for (int name = 0; name < kNames; ++name) {
      ASSERT_TRUE(succeeded(spaced.names->link(linked, made.value_or_null()->ino,
                                               std::to_string(1000 + name) + suffix)));
    }
  }
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.reopened(0, 0));

  // When
  for (int name = 0; name < kNames; name += kStep) {
    for (const std::string& directory : directories) {
      const Ino parent = spaced.find(directory);
      const std::string removed = std::to_string(1000 + name) + suffix;
      if (!succeeded(spaced.names->unlink(parent, removed))) {
        ASSERT_TRUE(spaced.flushed());
        ASSERT_TRUE(succeeded(spaced.names->unlink(parent, removed)));
      }
    }
  }
  const bool is_flushed = spaced.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  const std::optional<MountedVolume> after = spaced.volume.mount();
  ASSERT_TRUE(after.has_value());
  for (const std::string& name : directories) {
    const Node* directory = child_named(*after, name);
    ASSERT_NE(directory, nullptr);
    EXPECT_EQ(directory->children().size(), static_cast<std::size_t>(kNames - (kNames / kStep)));
  }
}

// TU-86-210
TEST(FlusherSpaceTest, WritesAFileThatBecameDueDuringARoundThatDidNothing) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  fixture::BdrVolume volume;
  const std::unique_ptr<fixture::BdrHarness> harness = fixture::BdrHarness::make(volume, config);
  ASSERT_NE(harness, nullptr);
  harness->flusher.start();
  const auto begun = std::chrono::steady_clock::now();
  harness->flusher.on_edited(harness->file_ino);
  std::this_thread::sleep_until(begun + std::chrono::milliseconds{500});
  ASSERT_TRUE(harness->wrote(0, pattern_of(kEcc, 1)));

  // When
  {
    // ラウンドの終わりの数え直しを待たせて、その間に期限を過ぎさせる。
    const SpaceAccount::Change change = harness->space.begin_change();
    std::this_thread::sleep_until(begun + std::chrono::milliseconds{1700});
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (harness->dirty.total_bytes() != 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
  }

  // Then
  EXPECT_EQ(harness->dirty.total_bytes(), 0U);
}

// TU-86-211
TEST(FlusherSpaceTest, FreesTheOverwrittenSpaceOfAFileCutDuringTheRound) {
  // Given
  const Running running(8, 9);
  ASSERT_TRUE(running.is_ready);
  const Ino old = running.find("old");
  ASSERT_TRUE(running.wrote(old, 0, 8 * kEcc));

  // When
  {
    fixture::StageHold hold(*running.harness);
    ASSERT_TRUE(running.refused());
    hold.until_data_stage();
    ASSERT_TRUE(resized(running, old, 4 * kEcc));
  }

  // Then
  EXPECT_TRUE(running.waited_for(12));
}

// TU-86-212
TEST(FlusherSpaceTest, FreesTheOverwrittenSpaceAfterAFailedRound) {
  // Given
  Running running(8, 9);
  ASSERT_TRUE(running.is_ready);
  std::atomic<int> errors = 0;
  running.volume.logger().add_sink(std::make_unique<fixture::ErrorCountingSink>(errors));
  ASSERT_TRUE(running.wrote(running.find("old"), 0, 8 * kEcc));
  running.volume.device().add_injection_rule(fixture::fail_writes(3));
  ASSERT_TRUE(running.refused());
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (errors == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
  }
  ASSERT_NE(errors, 0);

  // When
  const bool is_flushed = running.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(running.harness->dirty.total_bytes(), 0U);
  EXPECT_EQ(running.usable(), 9U);
}

// TU-86-213
TEST(FlusherSpaceTest, FreesTheRemovedSpaceWhileAnotherEditIsUnrecorded) {
  // Given
  const Running running(256, 100);
  ASSERT_TRUE(running.is_ready);
  const Ino other = running.find("other");
  AttrChange change;
  change.mode = 0600;
  ASSERT_TRUE(succeeded(running.files->set_attributes(other, change)));
  running.harness->flusher.on_edited(other);
  ASSERT_TRUE(running.removed("old"));

  // When
  running.harness->flusher.on_edited(kRootIno);

  // Then
  EXPECT_TRUE(running.waited_for(356));
}

// TU-86-214
TEST(FlusherSpaceTest, WritesASecondFileAfterTheFirstUsedTheWholeRound) {
  // Given
  constexpr std::uint64_t kParts = 40;
  Spaced spaced((2 * kParts) + 2);
  const std::array<Ino, 2> inos{spaced.create("first"), spaced.create("second")};
  for (const Ino ino : inos) {
    ASSERT_TRUE(spaced.reserved(ino, kParts * kEcc));
    for (std::uint64_t part = 0; part < kParts; ++part) {
      ASSERT_TRUE(spaced.wrote(ino, part * kEcc, kBlock));
    }
  }
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(keeps_only(spaced, fixture::kReserve));
  ASSERT_LT(spaced.harness->space.round_limit(), kParts);
  for (const Ino ino : inos) {
    for (std::uint64_t part = 0; part < kParts; ++part) {
      ASSERT_TRUE(spaced.wrote(ino, (part * kEcc) + kBlock, kBlock));
    }
  }

  // When
  const bool is_flushed = spaced.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  const std::vector<std::byte> pattern = pattern_of(kBlock, 1);
  std::vector<std::byte> expected(kParts * kEcc);
  for (std::uint64_t part = 0; part < kParts; ++part) {
    const auto begin = expected.begin() + static_cast<std::ptrdiff_t>(part * kEcc);
    std::ranges::copy(pattern, begin);
    std::ranges::copy(pattern, begin + kBlock);
  }
  for (const Ino ino : inos) {
    EXPECT_EQ(content_on_disc(spaced, ino, expected.size()), expected);
  }
}

// TU-86-216
TEST(FlusherSpaceTest, DoesNotSplitARecordInTheReserve) {
  // Given
  constexpr int kFiles = 10;
  Flusher::Config config;
  config.max_files_per_round = 4;
  config.flush_interval = std::chrono::seconds{0};
  Spaced spaced(100);
  for (int index = 0; index < kFiles; ++index) {
    ASSERT_NE(spaced.create("n" + std::to_string(index)), 0U);
  }
  ASSERT_TRUE(spaced.flushed());
  ASSERT_TRUE(spaced.reopened_with(fixture::kReserve - 1, 0, config));
  for (int index = 0; index < kFiles; ++index) {
    ASSERT_TRUE(succeeded(spaced.names->rename(kRootIno, "n" + std::to_string(index), kRootIno,
                                               "m" + std::to_string(index), RenameMode::kReplace)));
  }

  // When
  spaced.harness->flusher.start();
  spaced.harness->flusher.on_edited(kRootIno);
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (!size_on_disc(spaced, "m0").has_value() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
  }

  // Then
  EXPECT_TRUE(size_on_disc(spaced, "m9").has_value());
}

// `count` 個のファイルがあるルートで、空きを `free` 個にして `removed` 個を消した結果。
struct Removal {
  int removed = 0;
  bool is_flushed = false;
  std::ptrdiff_t left = 0;
};

Removal removal_with(int count, std::uint64_t free, int wanted) {
  Spaced spaced(300);
  for (int index = 0; index < count; ++index) {
    EXPECT_TRUE(spaced.wrote(spaced.create("r" + std::to_string(index)), 0, 3000));
  }
  EXPECT_TRUE(spaced.flushed());
  EXPECT_TRUE(spaced.reopened_with(free, 0));
  Removal result;
  for (int index = 0; index < wanted; ++index) {
    result.removed += spaced.removed("r" + std::to_string(index)) ? 1 : 0;
  }
  result.is_flushed = spaced.flushed();
  const std::optional<MountedVolume> after = spaced.volume.mount();
  if (after.has_value()) {
    result.left = std::ranges::count_if(after->tree.root()->children(), [](const DirEntry& entry) {
      return entry.name.starts_with("r");
    });
  }
  return result;
}

// TU-86-217
TEST(FlusherSpaceTest, KeepsAFileWhoseRemovalCannotBeRecorded) {
  const Removal result = removal_with(1500, 1, 1);

  EXPECT_EQ(result.removed, 0);
  EXPECT_TRUE(result.is_flushed);
  EXPECT_EQ(result.left, 1500);
}

// TU-86-218
TEST(FlusherSpaceTest, RecordsTheRemovalOfEveryFileInTwoEccBlocks) {
  const Removal result = removal_with(1500, 2, 1500);

  EXPECT_EQ(result.removed, 1500);
  EXPECT_TRUE(result.is_flushed);
  EXPECT_EQ(result.left, 0);
}

// TU-86-219
TEST(FlusherSpaceTest, RecordsTheRemovalOfEveryFileInOneEccBlock) {
  const Removal result = removal_with(100, 1, 100);

  EXPECT_EQ(result.removed, 100);
  EXPECT_TRUE(result.is_flushed);
  EXPECT_EQ(result.left, 0);
}

}  // namespace
}  // namespace rurifs
