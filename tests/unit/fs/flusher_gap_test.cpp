#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/flush_plan.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/overwrite_observer.hpp"
#include "rurifs/udf/track_space.hpp"
#include "support/fixture/bdr_flush_harness.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::Harness;
using fixture::kFirstGapBlock;
using fixture::MountedVolume;
using fixture::succeeded;
using fixture::WritableVolume;

constexpr std::uint64_t kFirstGapEcc =
    (fixture::kMetadataLba + kFirstGapBlock) / kLogicalBlocksPerEccBlock;

// 記録 1 回の間の、Metadata Partition の ECC ブロックの上書き
class RecordCounter final : public OverwriteObserver {
 public:
  explicit RecordCounter(bool is_recording) : is_recording_(is_recording) {}
  void before_overwrite(std::span<const EccImage> images) override {
    for (const EccImage& image : images) {
      if (image.lba >= fixture::kMetadataLba) {
        current_.push_back(image.lba);
      }
    }
  }
  void before_reclaimable(const BlockCandidates& /*added*/) override {}
  void after_commit(std::optional<std::uint64_t> /*recorded_blocks*/,
                    const BlockCandidates& /*remaining*/) override {
    const std::scoped_lock guard(mutex_);
    commits_.push_back(std::exchange(current_, {}));
  }
  void after_incomplete_commit() override {}
  void after_recovery(const BlockCandidates& /*remaining*/) override {}
  [[nodiscard]] bool is_recording_overwrites() const noexcept override { return is_recording_; }

  // 記録ごとの、上書きした ECC ブロックの位置
  [[nodiscard]] std::vector<std::vector<Lba>> commits() const {
    const std::scoped_lock guard(mutex_);
    return commits_;
  }

 private:
  bool is_recording_;
  std::vector<Lba> current_;
  mutable std::mutex mutex_;
  std::vector<std::vector<Lba>> commits_;
};

// 隙間の多い BD-RE の上の部品
struct Gapped {
  explicit Gapped(bool is_recording, const Flusher::Config& config = Flusher::Config{})
      : volume(fixture::kRoomyDiscBlocks), observer(is_recording) {
    std::optional<MountedVolume> mounted = fixture::prepared(volume);
    if (!mounted.has_value()) {
      return;
    }
    fixture::leave_many_gaps(mounted->free_space->metadata);
    harness = std::make_unique<Harness>(volume, std::move(*mounted), config);
    names = std::make_unique<NamespaceEditor>(harness->source, harness->dirty, harness->writer,
                                              harness->space, harness->fs);
    files = std::make_unique<FileEditor>(harness->source, harness->dirty, harness->writer,
                                         harness->committer, harness->space, harness->fs,
                                         harness->statistics, kMaxExtentsPerFile);
  }

  void observe() { harness->committer.set_observer(&observer); }

  [[nodiscard]] Ino create(const std::string& name) const {
    const Result<InodeAttr> made = names->make_file(kRootIno, name, fixture::kOwner);
    const InodeAttr* attr = made.value_or_null();
    return attr == nullptr ? 0 : attr->ino;
  }

  // 作ったファイル。1 つでも作れなければ空
  [[nodiscard]] std::vector<Ino> create_many(std::uint32_t count) const {
    std::vector<Ino> inos;
    inos.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
      inos.push_back(create("n" + std::to_string(index)));
    }
    return std::ranges::find(inos, Ino{0}) != inos.end() ? std::vector<Ino>{} : inos;
  }

  [[nodiscard]] bool set_mode(Ino ino) const {
    AttrChange change;
    change.mode = 0600;
    return succeeded(files->set_attributes(ino, change));
  }

  [[nodiscard]] bool finished() const { return succeeded(harness->flusher.finish()); }

  // 記録した File Entry がある ECC ブロックの番号
  [[nodiscard]] std::uint64_t ecc_block_of(Ino ino) const {
    const EditGuard edits = harness->writer.hold_edits();
    return harness->writer.entry_ecc_block(edits, ino).value_or(0);
  }

  // 1 つおきに離れた ECC ブロックにある File Entry の属性を `count` 個変え、書き出しに 1
  // 度に知らせる。 知らせる前に `extra` のファイルも作る
  [[nodiscard]] bool change_distant_entries(std::uint32_t count, std::uint32_t extra = 0) {
    std::vector<Ino> distant;
    for (std::uint32_t index = 0; index < count * 2; ++index) {
      const Ino ino = create("old" + std::to_string(index));
      harness->flusher.on_edited(ino);
      if (ino == 0 || !harness->flushed()) {
        return false;
      }
      if (index % 2 == 0) {
        distant.push_back(ino);
      }
    }
    observe();
    std::vector<Ino> edited = create_many(extra);
    for (const Ino ino : distant) {
      if (!set_mode(ino)) {
        return false;
      }
      edited.push_back(ino);
    }
    {
      // 知らせている間に、書き出しが一部だけを選ばないようにする
      const EditGuard edits = harness->writer.hold_edits();
      for (const Ino ino : edited) {
        harness->flusher.on_edited(ino);
      }
    }
    return harness->flushed();
  }

  WritableVolume volume;
  RecordCounter observer;
  std::unique_ptr<Harness> harness;
  std::unique_ptr<NamespaceEditor> names;
  std::unique_ptr<FileEditor> files;
};

// TU-86-254
TEST(FlusherGapTest, PlacesANewEntryInAGap) {
  // Given
  Gapped disc(true);
  ASSERT_NE(disc.harness, nullptr);
  disc.observe();
  const Ino ino = disc.create("new");

  // When
  ASSERT_TRUE(disc.finished());

  // Then
  EXPECT_EQ(disc.ecc_block_of(ino), kFirstGapEcc);
}

// TU-86-255
TEST(FlusherGapTest, UsesAFreeEccBlockWhenTheJournalCannotRecordTheOverwrites) {
  // Given
  Gapped disc(false);
  ASSERT_NE(disc.harness, nullptr);
  disc.observe();
  const Ino ino = disc.create("new");

  // When
  ASSERT_TRUE(disc.finished());

  // Then
  EXPECT_EQ(disc.ecc_block_of(ino), (fixture::kMetadataLba / kLogicalBlocksPerEccBlock) + 1);
}

// TU-86-256
TEST(FlusherGapTest, RewritesEveryPlaceWhileFillingTheGaps) {
  // Given
  Gapped disc(true, fixture::eager());
  ASSERT_NE(disc.harness, nullptr);
  disc.harness->flusher.start();

  // When
  ASSERT_TRUE(disc.change_distant_entries(5));

  // Then
  const std::vector<std::vector<Lba>> commits = disc.observer.commits();
  ASSERT_EQ(commits.size(), 1U);
  EXPECT_EQ(commits.front().size(), 5U);
}

// TU-86-257
TEST(FlusherGapTest, RewritesEveryPlaceWhenNotFillingTheGaps) {
  // Given
  Gapped disc(false, fixture::eager());
  ASSERT_NE(disc.harness, nullptr);
  disc.harness->flusher.start();

  // When
  ASSERT_TRUE(disc.change_distant_entries(5));

  // Then
  EXPECT_EQ(disc.observer.commits().size(), 1U);
}

// 書いた順に続く ECC ブロックを 1 つと数えた、書いた場所の数
std::size_t runs_in(const std::vector<Lba>& ecc_blocks) {
  std::size_t runs = 0;
  std::optional<Lba> next;
  for (const Lba lba : ecc_blocks) {
    runs += lba == next ? 0U : 1U;
    next = lba + kLogicalBlocksPerEccBlock;
  }
  return runs;
}

// TU-86-258
TEST(FlusherGapTest, CountsTheGapsWithTheRewrittenPlaces) {
  // Given
  constexpr std::uint32_t kMoreThanAdjacentGaps = 160;
  Flusher::Config config = fixture::eager();
  config.max_writes = 2;
  Gapped disc(true, config);
  ASSERT_NE(disc.harness, nullptr);
  disc.harness->flusher.start();

  // When
  ASSERT_TRUE(disc.change_distant_entries(2, kMoreThanAdjacentGaps));

  // Then
  const std::vector<std::vector<Lba>> commits = disc.observer.commits();
  ASSERT_FALSE(commits.empty());
  EXPECT_GT(disc.harness->committer.filled_ecc_blocks(), 0U);
  EXPECT_TRUE(std::ranges::all_of(
      commits, [](const std::vector<Lba>& commit) { return runs_in(commit) <= 2; }));
}

// TU-86-262
TEST(FlusherGapTest, KeepsEveryRecordWithinTheLimitOfWrites) {
  // Given
  constexpr std::uint32_t kNewFiles = 100;
  Gapped disc(true, fixture::eager());
  ASSERT_NE(disc.harness, nullptr);
  disc.harness->flusher.start();

  // When
  ASSERT_TRUE(disc.change_distant_entries(12, kNewFiles));

  // Then
  const std::vector<std::vector<Lba>> commits = disc.observer.commits();
  EXPECT_GT(commits.size(), 1U);
  EXPECT_TRUE(std::ranges::all_of(
      commits, [](const std::vector<Lba>& commit) { return runs_in(commit) <= kMaxCommitWrites; }));
}

// TU-86-259
TEST(FlusherGapTest, LogsTheGapsAndTheFilledEccBlocks) {
  // Given
  Gapped disc(true);
  ASSERT_NE(disc.harness, nullptr);
  disc.observe();
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  disc.volume.logger().add_sink(std::move(sink));
  disc.volume.logger().set_level(LogLevel::kDebug);
  ASSERT_NE(disc.create("new"), 0U);
  ASSERT_TRUE(disc.harness->wrote(0, fixture::pattern_of(100, 1)));

  // When
  ASSERT_TRUE(disc.finished());

  // Then
  EXPECT_TRUE(std::ranges::any_of(records.records(), [](const std::string& record) {
    return record.find(" metadata_gap_percent=55 ") != std::string::npos &&
           record.find(" filled_metadata_ecc_blocks=1 ") != std::string::npos;
  }));
}

// TU-86-260
TEST(FlusherGapTest, LimitsTheGapsAtTheUnmount) {
  // Given
  constexpr std::uint32_t kInTwoGaps = 62;
  Flusher::Config config;
  config.max_writes = 2;
  Gapped disc(true, config);
  ASSERT_NE(disc.harness, nullptr);
  disc.observe();
  const std::vector<Ino> inos = disc.create_many(70);
  ASSERT_EQ(inos.size(), 70U);

  // When
  ASSERT_TRUE(disc.finished());

  // Then
  EXPECT_EQ(disc.harness->committer.filled_ecc_blocks(), 2U);
  EXPECT_EQ(std::ranges::count_if(
                inos, [&disc](Ino ino) { return disc.ecc_block_of(ino) >= kFirstGapEcc; }),
            kInTwoGaps);
}

// 同じブロックを、ECC ブロックの半分ずつのエクステントに分けた Metadata File
FreeSpaceMap in_short_extents(const FreeSpaceMap& metadata) {
  constexpr std::uint32_t kHalf = kLogicalBlocksPerEccBlock / 2;
  std::vector<FreeSpaceSpan> spans;
  for (std::uint32_t block = 0; block < metadata.block_count(); block += kHalf) {
    spans.push_back(FreeSpaceSpan{.first_block = block,
                                  .block_count = std::min(kHalf, metadata.block_count() - block),
                                  .first_lba = metadata.lba_of(block).value_or(0)});
  }
  return {{}, metadata.block_count(), std::move(spans)};
}

// TU-86-261
TEST(FlusherGapTest, LogsNoGapsWhenTheExtentsAreShorterThanAnEccBlock) {
  // Given
  fixture::BdrVolume volume;
  std::optional<fixture::Mounted> mounted = fixture::mounted_with_file(volume);
  ASSERT_TRUE(mounted.has_value());
  std::optional<TrackSpace> tracks = fixture::load_tracks(volume, *mounted);
  const DirEntry* file = fixture::child_of(*mounted->tree.root(), "file");
  ASSERT_TRUE(tracks.has_value());
  ASSERT_NE(file, nullptr);
  const Ino ino = file->ino;
  mounted->free_space.metadata = in_short_extents(mounted->free_space.metadata);
  fixture::BdrHarness harness(volume, std::move(*mounted), std::move(*tracks), ino,
                              Flusher::Config{});
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  volume.logger().add_sink(std::move(sink));
  volume.logger().set_level(LogLevel::kDebug);
  ASSERT_TRUE(harness.wrote(0, fixture::pattern_of(100, 1)));

  // When
  ASSERT_TRUE(succeeded(harness.flusher.finish()));

  // Then
  EXPECT_TRUE(std::ranges::any_of(records.records(), [](const std::string& record) {
    return record.find(" metadata_gap_percent=0 ") != std::string::npos;
  }));
}

}  // namespace
}  // namespace rurifs
