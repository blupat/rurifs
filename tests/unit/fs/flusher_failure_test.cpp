#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/failing_reads.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::kFileIno;
using fixture::kReplyTimeout;
using fixture::pattern_of;
using fixture::ReplyProbe;
using fixture::Spaced;
using fixture::succeeded;

constexpr std::uint64_t kEcc = kEccBlockSize;
constexpr std::uint64_t kUsable = 100;
constexpr std::uint32_t kForever = 0;
// 1 つの ECC ブロックを書くラウンドが失敗するまでの WRITE(12) の数（最初の 1 回と記録し直しの 2
// 回）
constexpr std::uint32_t kOneRound = 3;

InjectionRule failing(std::uint8_t opcode, std::optional<Lba> lba, std::uint32_t fire_count) {
  return InjectionRule{.opcode = opcode,
                       .lba = lba,
                       .skip_count = 0,
                       .fire_count = fire_count,
                       .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}};
}

Flusher::Config with_limit(std::uint64_t dirty_limit) {
  Flusher::Config config;
  config.dirty_limit = dirty_limit;
  return config;
}

// 次にファイルデータを割り当てる ECC ブロックの LBA
Lba next_data_lba(const Spaced& spaced) {
  FreeSpaceMap copy = spaced.harness->committer.free_space().physical;
  const std::uint32_t block =
      copy.allocate(1, 0,
                    AllocationWindow{.first_block = fixture::kDataStartBlock,
                                     .end_block = copy.block_count(),
                                     .direction = AllocationDirection::kForward})
          .value_or(0);
  return copy.lba_of(block).value_or(0);
}

Lba data_lba_of(const Spaced& spaced, Ino ino) {
  const Snapshot snapshot = spaced.harness->source.acquire();
  const std::vector<FileExtent> extents = extents_of(snapshot.node(ino));
  return extents.empty() ? 0
                         : spaced.harness->committer.free_space()
                               .physical.lba_of(extents.front().location.logical_block_number)
                               .value_or(0);
}

// 読み直したディスクの `name` の内容
std::vector<std::byte> content_on_disc(Spaced& spaced, const std::string& name) {
  std::optional<fixture::MountedVolume> after = spaced.volume.mount();
  if (!after.has_value() || after->failures != 0) {
    return {};
  }
  fixture::Harness reader(spaced.volume, std::move(*after));
  for (const DirEntry& entry : reader.source.acquire().node(kRootIno)->children()) {
    if (entry.name == name) {
      const Snapshot snapshot = reader.source.acquire();
      std::vector<std::byte> out(snapshot.node(entry.ino)->attr().size);
      const Result<std::size_t> read = reader.fs.read_file(entry.ino, 0, out);
      return read.value_or_null() == nullptr ? std::vector<std::byte>{} : out;
    }
  }
  return {};
}

std::chrono::steady_clock::time_point reply_deadline() {
  return std::chrono::steady_clock::now() + kReplyTimeout;
}

void pause_until(std::chrono::steady_clock::time_point deadline) {
  std::this_thread::sleep_until(
      std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds{5}));
}

// 変更する操作を断るようになるまで待つ
bool gives_up(const Spaced& spaced) {
  const auto deadline = reply_deadline();
  while (!spaced.harness->flusher.refuses_changes() &&
         std::chrono::steady_clock::now() < deadline) {
    pause_until(deadline);
  }
  return spaced.harness->flusher.refuses_changes();
}

// エラー状態になるまで待つ
bool fails(const Spaced& spaced) {
  const auto deadline = reply_deadline();
  while (!spaced.harness->flusher.has_failed() && std::chrono::steady_clock::now() < deadline) {
    pause_until(deadline);
  }
  return spaced.harness->flusher.has_failed();
}

// dirty が `bytes` になるまで待つ
bool leaves_dirty(const Spaced& spaced, std::uint64_t bytes) {
  const auto deadline = reply_deadline();
  while (spaced.harness->dirty.total_bytes() != bytes &&
         std::chrono::steady_clock::now() < deadline) {
    pause_until(deadline);
  }
  return spaced.harness->dirty.total_bytes() == bytes;
}

void start(const Spaced& spaced) {
  spaced.harness->flusher.start();
  spaced.harness->wake();
}

// TU-86-265
TEST(FlusherFailureTest, WritesElsewhereAtOnceWhenAPlaceCannotBeWritten) {
  // Given
  Spaced spaced(kUsable, fixture::kNoLimit, with_limit(kEcc));
  const Ino ino = spaced.create("a");
  ASSERT_TRUE(spaced.wrote(ino, 0, kEcc));
  const Lba bad = next_data_lba(spaced);
  spaced.volume.device().add_injection_rule(failing(fixture::kWrite12, bad, kForever));

  // When
  start(spaced);

  // Then
  ASSERT_TRUE(spaced.harness->flushed());
  EXPECT_FALSE(spaced.harness->flusher.has_failed());
  EXPECT_NE(data_lba_of(spaced, ino), bad);
  EXPECT_EQ(content_on_disc(spaced, "a"), pattern_of(kEcc, 1));
}

// TU-86-266
TEST(FlusherFailureTest, WritesToTheSamePlaceWhenEveryFreePlaceIsAvoided) {
  // Given
  Spaced spaced(kUsable);
  const Ino ino = spaced.create("a");
  ASSERT_TRUE(spaced.wrote(ino, 0, kEcc));
  const Lba only = next_data_lba(spaced);
  const std::uint32_t blocks = spaced.harness->committer.free_space().physical.block_count();
  const DataRun everything{.first_block = 0, .ecc_blocks = blocks / kLogicalBlocksPerEccBlock};
  spaced.harness->committer.avoid_data(std::span{&everything, 1});
  spaced.volume.device().add_injection_rule(failing(fixture::kWrite12, only, kOneRound));

  // When
  ASSERT_TRUE(spaced.flushed());

  // Then
  EXPECT_EQ(data_lba_of(spaced, ino), only);
  EXPECT_EQ(content_on_disc(spaced, "a"), pattern_of(kEcc, 1));
}

// 上限を超える 2 ECC ブロックを書き、書き出しに 2 回続けて失敗させる。
struct GivenUp : Spaced {
  GivenUp()
      : Spaced(kUsable, fixture::kNoLimit, with_limit(kEcc)),
        ino(create("a")),
        is_ready(wrote(ino, 0, 2 * kEcc)) {
    volume.device().add_injection_rule(failing(fixture::kWrite12, std::nullopt, 4 * kOneRound));
  }

  // 応答を待たせて、断られるまで待つ
  [[nodiscard]] bool refused() {
    harness->flusher.reply_when_admitted(probe.make());
    start(*this);
    return probe.is_refused_in(kReplyTimeout);
  }

  Ino ino;
  bool is_ready;
  ReplyProbe probe;
};

// TU-86-268
TEST(FlusherFailureTest, RefusesAWaitingWriteAfterTheSecondFailure) {
  // Given
  GivenUp spaced;
  ASSERT_TRUE(spaced.is_ready);

  // When
  const bool is_refused = spaced.refused();

  // Then
  ASSERT_TRUE(is_refused);
  EXPECT_TRUE(spaced.harness->flusher.refuses_changes());
  EXPECT_EQ(spaced.probe.count(), 0U);
  std::vector<std::byte> out(2 * kEcc);
  ASSERT_TRUE(succeeded(spaced.harness->fs.read_file(spaced.ino, 0, out)));
  EXPECT_EQ(out, pattern_of(2 * kEcc, 1));
}

// TU-86-269
TEST(FlusherFailureTest, RefusesALaterWriteOverTheLimitAfterGivingUp) {
  // Given
  GivenUp spaced;
  ASSERT_TRUE(spaced.is_ready);
  ASSERT_TRUE(spaced.refused());
  ReplyProbe later;

  // When
  spaced.harness->flusher.reply_when_admitted(later.make());

  // Then
  EXPECT_TRUE(later.is_refused_in(kReplyTimeout));
}

// TU-86-270
TEST(FlusherFailureTest, WritesOnceMoreAtTheUnmountAfterGivingUp) {
  // Given
  Spaced spaced(kUsable, fixture::kNoLimit, with_limit(kEcc));
  const Ino ino = spaced.create("a");
  ASSERT_TRUE(spaced.wrote(ino, 0, kEcc));
  spaced.volume.device().add_injection_rule(
      failing(fixture::kWrite12, std::nullopt, 2 * kOneRound));
  start(spaced);
  ASSERT_TRUE(gives_up(spaced));

  // When
  const bool is_flushed = spaced.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(spaced, "a"), pattern_of(kEcc, 1));
}

// TU-86-271
TEST(FlusherFailureTest, WritesAReservationElsewhereWhenItsPlaceCannotBeWritten) {
  // Given
  Spaced spaced(kUsable);
  const Ino ino = spaced.create("a");
  ASSERT_TRUE(spaced.reserved(ino, kEcc));
  const Lba reserved = data_lba_of(spaced, ino);
  ASSERT_TRUE(spaced.wrote(ino, 0, kEcc));
  spaced.volume.device().add_injection_rule(failing(fixture::kWrite12, reserved, kForever));

  // When
  ASSERT_TRUE(spaced.flushed());

  // Then
  EXPECT_NE(data_lba_of(spaced, ino), reserved);
  EXPECT_EQ(content_on_disc(spaced, "a"), pattern_of(kEcc, 1));
}

// TU-86-272
TEST(FlusherFailureTest, WritesToTheReservationAgainWithoutSpaceForAnotherPlace) {
  // Given
  Spaced spaced(kUsable);
  const Ino ino = spaced.create("a");
  ASSERT_TRUE(spaced.reserved(ino, kEcc));
  const Lba reserved = data_lba_of(spaced, ino);
  ASSERT_TRUE(spaced.wrote(ino, 0, kEcc));
  {
    const EditGuard edits = spaced.harness->writer.hold_edits();
    const auto usable = static_cast<std::uint32_t>(spaced.harness->space.round_limit());
    ASSERT_TRUE(succeeded(spaced.harness->committer.allocate_data(usable)));
  }
  ASSERT_EQ(spaced.harness->space.round_limit(), 0U);
  spaced.volume.device().add_injection_rule(failing(fixture::kWrite12, reserved, kOneRound));

  // When
  ASSERT_TRUE(spaced.flushed());

  // Then
  EXPECT_EQ(data_lba_of(spaced, ino), reserved);
  EXPECT_EQ(content_on_disc(spaced, "a"), pattern_of(kEcc, 1));
}

// TU-86-273
TEST(FlusherFailureTest, WritesNewMetadataElsewhereWhenItsPlaceCannotBeWritten) {
  // Given
  Spaced spaced(kUsable);
  const Ino ino = spaced.create("a");
  ASSERT_TRUE(spaced.wrote(ino, 0, kEcc));
  FreeSpaceMap metadata = spaced.harness->committer.free_space().metadata;
  const std::optional<std::uint32_t> block = metadata.allocate(1, 1, fixture::kEverywhere);
  ASSERT_TRUE(block.has_value());
  spaced.volume.device().add_injection_rule(
      failing(fixture::kWrite12, metadata.lba_of(*block), kForever));

  // When
  const bool is_flushed = spaced.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(content_on_disc(spaced, "a"), pattern_of(kEcc, 1));
}

// TU-86-274
TEST(FlusherFailureTest, GivesUpAtOnceWhenRecordingStops) {
  // Given
  Spaced spaced(kUsable, fixture::kNoLimit, with_limit(kEcc));
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, kEcc));
  spaced.volume.device().add_injection_rule(
      failing(fixture::kWrite12, fixture::kMetadataLba, kForever));

  // When
  start(spaced);

  // Then
  ASSERT_TRUE(gives_up(spaced));
  EXPECT_EQ(spaced.harness->statistics.snapshot().flush_rounds_started, 1U);
}

// 記録済みの "old" の、残りを読まないと書けない上書きがあり、"old" を読めない状態。
struct Unreadable : Spaced {
  Unreadable(const Flusher::Config& config, std::uint32_t fire_count, std::size_t old_length = kEcc)
      : Spaced(kUsable) {
    const bool is_recorded = wrote(create("old"), 0, old_length) && flushed();
    if (!is_recorded || !reopened_with(kUsable + fixture::kReserve, fixture::kNoLimit, config)) {
      return;
    }
    old = find("old");
    const std::uint32_t in_ecc = static_cast<std::uint32_t>(data_lba_of(*this, old)) %
                                 static_cast<std::uint32_t>(kLogicalBlocksPerEccBlock);
    volume.device().add_injection_rule(
        failing(kOpcodeRead10, data_lba_of(*this, old) - in_ecc, fire_count));
  }

  Ino old = 0;
};

// TU-86-275
TEST(FlusherFailureTest, RecordsTheOtherFilesWhenOneCannotBeRead) {
  // Given
  Unreadable spaced(with_limit(kEcc), kForever);
  ASSERT_NE(spaced.old, 0U);
  ASSERT_TRUE(spaced.wrote(spaced.old, 100, 10));
  ASSERT_TRUE(spaced.wrote(spaced.create("other"), 0, kEcc));

  // When
  start(spaced);

  // Then
  ASSERT_TRUE(leaves_dirty(spaced, 10));
  EXPECT_TRUE(spaced.harness->flusher.has_failed());
  EXPECT_FALSE(spaced.harness->flusher.refuses_changes());
  EXPECT_EQ(content_on_disc(spaced, "other"), pattern_of(kEcc, 1));
}

// TU-86-276
TEST(FlusherFailureTest, WritesTheFileAfterItCanBeRead) {
  // Given
  Flusher::Config config = with_limit(kEcc);
  config.flush_interval = std::chrono::seconds{1};
  Unreadable spaced(config, RetryingBlockReader::Config{}.retry_limit + 1);
  ASSERT_NE(spaced.old, 0U);
  ASSERT_TRUE(spaced.wrote(spaced.old, 100, 10));
  ASSERT_TRUE(spaced.wrote(spaced.create("other"), 0, kEcc));
  start(spaced);
  ASSERT_TRUE(fails(spaced));

  // When
  const bool is_flushed = spaced.harness->flushed();

  // Then
  ASSERT_TRUE(is_flushed);
  EXPECT_FALSE(spaced.harness->flusher.has_failed());
  std::vector<std::byte> expected = pattern_of(kEcc, 1);
  std::ranges::copy(pattern_of(10, 1), expected.begin() + 100);
  EXPECT_EQ(content_on_disc(spaced, "old"), expected);
}

// TU-86-277
TEST(FlusherFailureTest, RecordsAPackedTailWhenAnotherCannotBeRead) {
  // Given
  Unreadable spaced(with_limit(1000), kForever, 3000);
  ASSERT_NE(spaced.old, 0U);
  ASSERT_TRUE(spaced.wrote(spaced.old, 100, 10));
  ASSERT_TRUE(spaced.wrote(spaced.create("other"), 0, 900));

  // When
  start(spaced);

  // Then
  ASSERT_TRUE(leaves_dirty(spaced, 10));
  EXPECT_EQ(content_on_disc(spaced, "other"), pattern_of(900, 1));
}

// TU-86-278
TEST(FlusherFailureTest, RefusesAWaitingWriteWhenOnlyUnreadableDataIsLeft) {
  // Given
  Unreadable spaced(with_limit(kEcc), kForever);
  ASSERT_NE(spaced.old, 0U);
  ASSERT_TRUE(spaced.wrote(spaced.old, 100, 2 * kEcc));
  ReplyProbe probe;
  spaced.harness->flusher.reply_when_admitted(probe.make());

  // When
  start(spaced);

  // Then
  EXPECT_TRUE(probe.is_refused_in(kReplyTimeout));
  EXPECT_FALSE(spaced.harness->flusher.refuses_changes());
}

// TU-86-283
TEST(FlusherFailureTest, AdmitsWritesAgainAfterTheUnreadableFileIsRemoved) {
  // Given
  Unreadable spaced(with_limit(kEcc), kForever);
  ASSERT_NE(spaced.old, 0U);
  const Ino other = spaced.create("other");
  ASSERT_TRUE(spaced.wrote(spaced.old, 100, 2 * kEcc));
  ReplyProbe refused;
  spaced.harness->flusher.reply_when_admitted(refused.make());
  start(spaced);
  ASSERT_TRUE(refused.is_refused_in(kReplyTimeout));
  ASSERT_TRUE(spaced.removed("old"));
  spaced.harness->flusher.on_edited(kRootIno);
  ASSERT_TRUE(spaced.wrote(other, 0, 2 * kEcc));
  ReplyProbe later;

  // When
  spaced.harness->flusher.reply_when_admitted(later.make());

  // Then
  EXPECT_TRUE(later.wait_for(kReplyTimeout));
}

// TU-86-279
TEST(FlusherFailureTest, RefusesOnlyAWaitingWriteWhenAnEntryCannotBeRead) {
  // Given
  Spaced spaced(kUsable, fixture::kNoLimit, with_limit(kEcc));
  ASSERT_TRUE(spaced.wrote(kFileIno, 0, 2 * kEcc));
  fixture::fail_reads_of(spaced.volume.device(), fixture::kMetadataLba + fixture::kFileBlock,
                         kForever);
  ReplyProbe probe;
  spaced.harness->flusher.reply_when_admitted(probe.make());

  // When
  start(spaced);

  // Then
  EXPECT_TRUE(probe.is_refused_in(kReplyTimeout));
  EXPECT_FALSE(spaced.harness->flusher.refuses_changes());
}

// TU-86-280
TEST(FlusherFailureTest, WritesAgainWhenTheFirstFailureIsAtTheUnmount) {
  // Given
  Spaced spaced(kUsable);
  ASSERT_TRUE(spaced.wrote(spaced.create("a"), 0, kEcc));
  spaced.volume.device().add_injection_rule(failing(fixture::kWrite12, std::nullopt, kOneRound));

  // When
  const bool is_flushed = spaced.flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(spaced.harness->dirty.total_bytes(), 0U);
  EXPECT_FALSE(spaced.harness->flusher.has_failed());
}

// TU-86-281
TEST(FlusherFailureTest, RetriesTheChosenFileBelowHalfOfTheLimit) {
  // Given
  Spaced spaced(kUsable, fixture::kNoLimit, with_limit(4 * kEcc));
  ASSERT_TRUE(spaced.wrote(spaced.create("small"), 0, 100));
  ASSERT_TRUE(spaced.wrote(spaced.create("large"), 0, 2 * kEcc));
  spaced.volume.device().add_injection_rule(failing(fixture::kWrite12, std::nullopt, kOneRound));

  // When
  {
    fixture::StageHold hold(*spaced.harness);
    start(spaced);
    hold.until_data_stage();
    ASSERT_TRUE(spaced.removed("large"));
  }

  // Then
  EXPECT_TRUE(leaves_dirty(spaced, 0));
}

// TU-86-282
TEST(FlusherFailureTest, FailsWhenARenameAloneCannotBeRecorded) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Spaced spaced(kUsable, fixture::kNoLimit, config);
  fixture::fail_reads_of(spaced.volume.device(), fixture::kMetadataLba + fixture::kRootBlock,
                         kForever);
  spaced.harness->flusher.start();

  // When
  ASSERT_TRUE(
      succeeded(spaced.names->rename(kRootIno, "file", kRootIno, "new", RenameMode::kReplace)));
  spaced.harness->flusher.on_edited(kRootIno);

  // Then
  ASSERT_TRUE(fails(spaced));
  std::this_thread::sleep_for(std::chrono::milliseconds{200});
  EXPECT_TRUE(spaced.harness->flusher.has_failed());
  EXPECT_FALSE(spaced.harness->flusher.refuses_changes());
}

// TU-86-284
TEST(FlusherFailureTest, StartsNoSmallRoundForDataThatWasPutOff) {
  // Given
  Flusher::Config config = with_limit(kEcc);
  config.max_extents = 1;
  Spaced spaced(kUsable, fixture::kNoLimit, config);
  const Ino scattered = spaced.create("scattered");
  const Ino other = spaced.create("other");
  ASSERT_TRUE(spaced.wrote(scattered, 0, kEcc / 3));
  ASSERT_TRUE(spaced.wrote(scattered, 3 * kEcc, kEcc / 3));
  start(spaced);
  ASSERT_TRUE(fails(spaced));
  std::this_thread::sleep_for(std::chrono::milliseconds{200});
  const std::uint64_t before = spaced.harness->statistics.snapshot().flush_rounds_started;

  // When
  ASSERT_TRUE(spaced.wrote(other, 0, 100));
  spaced.harness->wake();
  std::this_thread::sleep_for(std::chrono::milliseconds{200});

  // Then
  EXPECT_EQ(spaced.harness->statistics.snapshot().flush_rounds_started, before);
}

// 書き出しの失敗の ERROR だけを数える
class ErrorCount final : public Sink {
 public:
  explicit ErrorCount(std::atomic<int>& errors) : errors_(errors) {}

  void write(LogLevel level, std::string_view message) override {
    if (level == LogLevel::kError &&
        message.find("flushing written data failed") != std::string_view::npos) {
      ++errors_;
    }
  }

 private:
  std::atomic<int>& errors_;
};

// TU-86-285
TEST(FlusherFailureTest, PutsOffAnUnreadableFileThatWasEditedWhileOthersAreWritten) {
  // Given
  constexpr int kOthers = 12;
  Flusher::Config config = with_limit(kEcc);
  config.max_files_per_round = 4;
  std::atomic<int> errors = 0;
  Unreadable spaced(config, kForever);
  ASSERT_NE(spaced.old, 0U);
  spaced.volume.logger().add_sink(std::make_unique<ErrorCount>(errors));
  ASSERT_TRUE(spaced.wrote(spaced.old, 100, 10));
  for (int index = 0; index < kOthers; ++index) {
    ASSERT_TRUE(spaced.wrote(spaced.create("other" + std::to_string(index)), 0, kEcc));
  }

  // When
  {
    fixture::StageHold hold(*spaced.harness);
    start(spaced);
    hold.until_data_stage();
    AttrChange change;
    change.size = kEcc / 2;
    ASSERT_TRUE(succeeded(spaced.files->set_attributes(spaced.old, change)));
  }

  // Then
  ASSERT_TRUE(leaves_dirty(spaced, 10));
  EXPECT_EQ(errors, 1);
}

// TU-86-286
TEST(FlusherFailureTest, WritesALittleDataWhenUnreadableDataFillsTheLimit) {
  // Given
  Unreadable spaced(with_limit(kEcc), kForever);
  ASSERT_NE(spaced.old, 0U);
  const Ino other = spaced.create("other");
  ASSERT_TRUE(spaced.wrote(spaced.old, 100, std::size_t{50} * 1024));
  start(spaced);
  ASSERT_TRUE(fails(spaced));
  ASSERT_TRUE(spaced.wrote(other, 0, std::size_t{20} * 1024));
  ReplyProbe probe;

  // When
  spaced.harness->flusher.reply_when_admitted(probe.make());

  // Then
  EXPECT_TRUE(probe.wait_for(kReplyTimeout));
  EXPECT_TRUE(leaves_dirty(spaced, std::uint64_t{50} * 1024));
}

// TU-86-287
TEST(FlusherFailureTest, WritesNoMoreOfAFileThatCannotBeRead) {
  // Given
  Unreadable spaced(Flusher::Config{}, kForever);
  ASSERT_NE(spaced.old, 0U);
  ASSERT_TRUE(spaced.wrote(spaced.old, 100, 9 * kEcc));
  spaced.volume.device().add_injection_rule(
      failing(fixture::kWrite12, next_data_lba(spaced), kForever));

  // When
  const bool is_flushed = spaced.flushed();

  // Then
  EXPECT_FALSE(is_flushed);
  EXPECT_FALSE(spaced.harness->flusher.refuses_changes());
}

// TU-86-288
TEST(FlusherFailureTest, KeepsAcceptingChangesWithoutSpaceForMetadata) {
  // Given
  Spaced spaced(kUsable, 0);
  ASSERT_NE(spaced.create("a"), 0U);
  {
    const EditGuard edits = spaced.harness->writer.hold_edits();
    const std::uint64_t free = spaced.harness->committer.free_space().physical.free_ecc_blocks();
    ASSERT_TRUE(
        succeeded(spaced.harness->committer.allocate_data(static_cast<std::uint32_t>(free))));
  }

  // When
  const Result<void> finished = spaced.harness->flusher.finish();

  // Then
  ASSERT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(finished.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_TRUE(spaced.harness->flusher.has_failed());
  EXPECT_FALSE(spaced.harness->flusher.refuses_changes());
}

}  // namespace
}  // namespace rurifs
