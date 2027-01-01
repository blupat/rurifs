#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/bdr_flush_harness.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/space_harness.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::BdrHarness;
using fixture::BdrVolume;
using fixture::eager;
using fixture::Harness;
using fixture::MountedVolume;
using fixture::pattern_of;
using fixture::WritableVolume;

constexpr std::size_t kFiles = 3;
constexpr NewOwner kOwner{.mode = 0644, .uid = 0, .gid = 0};
constexpr std::size_t kPart = 100;

constexpr SenseData kWriteError{
    .sense_key = kSenseKeyMediumError, .asc = kAscWriteError, .ascq = 0};
constexpr SenseData kDeferredWriteError{
    .sense_key = kSenseKeyMediumError, .asc = kAscWriteError, .ascq = 0, .is_deferred = true};

// skip_count 回の後の WRITE(12) を 1 回失わせ、reported_by が sense を返す。
InjectionRule losing(std::optional<std::uint8_t> reported_by,
                     const SenseData& sense = kDeferredWriteError, std::uint32_t skip_count = 0) {
  return InjectionRule{.opcode = kOpcodeWrite12,
                       .lba = std::nullopt,
                       .skip_count = skip_count,
                       .fire_count = 1,
                       .sense = sense,
                       .loses_write = true,
                       .reported_by = reported_by};
}

// fire_count が 0 なら失敗し続ける。
InjectionRule failing_writes(std::uint32_t skip_count, std::uint32_t fire_count) {
  return InjectionRule{.opcode = kOpcodeWrite12,
                       .lba = std::nullopt,
                       .skip_count = skip_count,
                       .fire_count = fire_count,
                       .sense = kWriteError};
}

struct BdRe {
  using FlushHarness = Harness;

  [[nodiscard]] bool prepare() { return volume.format() && volume.populate(); }

  [[nodiscard]] std::unique_ptr<Harness> open(Flusher::Config config = Flusher::Config{}) {
    std::optional<MountedVolume> mounted = volume.mount();
    if (!mounted.has_value() || !mounted->layout.integrity.has_value()) {
      return nullptr;
    }
    const std::uint64_t next_unique_id = mounted->layout.integrity->next_unique_id;
    return std::make_unique<Harness>(volume, std::move(*mounted), config, next_unique_id);
  }

  [[nodiscard]] ImageOpticalDevice& device() { return volume.device(); }

  WritableVolume volume{fixture::kRoomyDiscBlocks};
};

struct BdR {
  using FlushHarness = BdrHarness;

  [[nodiscard]] bool prepare() { return BdrHarness::make(volume) != nullptr; }

  [[nodiscard]] std::unique_ptr<BdrHarness> open(Flusher::Config config = Flusher::Config{}) {
    std::optional<fixture::Mounted> mounted = volume.mount();
    if (!mounted.has_value()) {
      return nullptr;
    }
    std::optional<TrackSpace> tracks = fixture::load_tracks(volume, *mounted);
    const DirEntry* file = fixture::child_of(*mounted->tree.root(), "file");
    if (!tracks.has_value() || file == nullptr) {
      return nullptr;
    }
    const Ino ino = file->ino;
    return std::make_unique<BdrHarness>(volume, std::move(*mounted), std::move(*tracks), ino,
                                        config);
  }

  [[nodiscard]] ImageOpticalDevice& device() { return volume.device().inner; }

  BdrVolume volume;
};

// 記録済みのファイル a・b・c を持つディスク。b だけは old_length の内容を持てる。
template <typename Disc>
struct ThreeFiles {
  using FlushHarness = typename Disc::FlushHarness;

  explicit ThreeFiles(std::size_t old_length = 0, Flusher::Config config = Flusher::Config{}) {
    if (!disc.prepare()) {
      return;
    }
    const std::unique_ptr<FlushHarness> first = disc.open();
    if (first == nullptr || !created_in(*first)) {
      return;
    }
    contents[1] = pattern_of(old_length, 0x77);
    const bool has_old =
        old_length == 0 || fixture::succeeded(first->fs.write_file(inos[1], 0, contents[1]));
    if (!has_old || !fixture::succeeded(first->flusher.finish())) {
      return;
    }
    harness = disc.open(config);
  }

  [[nodiscard]] bool created_in(FlushHarness& first) {
    NamespaceEditor names(first.source, first.dirty, first.writer, first.space, first.fs);
    for (std::size_t index = 0; index < kFiles; ++index) {
      const Result<InodeAttr> made =
          names.create(kRootIno, std::string(1, static_cast<char>('a' + index)), kOwner);
      if (made.value_or_null() == nullptr) {
        return false;
      }
      inos[index] = made.value_or_null()->ino;
    }
    return true;
  }

  [[nodiscard]] bool wrote(std::size_t index, std::size_t length) {
    const std::vector<std::byte> data = pattern_of(length, static_cast<std::uint8_t>(index + 1));
    if (contents[index].size() < length) {
      contents[index].resize(length);
    }
    std::ranges::copy(data, contents[index].begin());
    return fixture::succeeded(harness->fs.write_file(inos[index], 0, data));
  }

  [[nodiscard]] bool wrote_all(std::size_t length = kEccBlockSize) {
    return harness != nullptr && wrote(0, length) && wrote(1, length) && wrote(2, length);
  }

  [[nodiscard]] bool finished() { return fixture::succeeded(harness->flusher.finish()); }

  // 読み直したディスクの 3 つのファイルが、書いた内容を持つか。
  void expect_contents() {
    const std::unique_ptr<FlushHarness> after = disc.open();
    ASSERT_NE(after, nullptr);
    for (std::size_t index = 0; index < kFiles; ++index) {
      std::vector<std::byte> read(contents[index].size());
      ASSERT_TRUE(fixture::succeeded(after->fs.read_file(inos[index], 0, read)));
      EXPECT_TRUE(read == contents[index]) << "file " << index;
    }
  }

  Disc disc;
  std::array<Ino, kFiles> inos{};
  std::array<std::vector<std::byte>, kFiles> contents;
  std::unique_ptr<FlushHarness> harness;
};

template <typename Disc>
void expect_nothing_lost(const std::vector<InjectionRule>& rules) {
  // Given
  ThreeFiles<Disc> files;
  ASSERT_TRUE(files.wrote_all());
  for (const InjectionRule& rule : rules) {
    files.disc.device().add_injection_rule(rule);
  }

  // When
  ASSERT_TRUE(files.finished());

  // Then
  files.expect_contents();
}

// 2 つ目のファイルの残りを読む READ(10) が、1 つ目のファイルのエラーを返す。
template <typename Disc>
void expect_nothing_lost_when_a_read_reports() {
  // Given
  ThreeFiles<Disc> files(kEccBlockSize);
  ASSERT_NE(files.harness, nullptr);
  ASSERT_TRUE(files.wrote(0, kEccBlockSize) && files.wrote(1, kPart) &&
              files.wrote(2, kEccBlockSize));
  files.disc.device().add_injection_rule(losing(kOpcodeRead10));

  // When
  ASSERT_TRUE(files.finished());

  // Then
  files.expect_contents();
}

// TU-86-233
TEST(FlusherLostWriteTest, WritesAgainWhenTheNextWriteReportsOnBdRe) {
  expect_nothing_lost<BdRe>({losing(kOpcodeWrite12)});
}

// TU-86-234
TEST(FlusherLostWriteTest, WritesAgainWhenAReadReportsOnBdRe) {
  expect_nothing_lost_when_a_read_reports<BdRe>();
}

// TU-86-235
TEST(FlusherLostWriteTest, WritesAgainWhenSynchronizeCacheReportsOnBdRe) {
  expect_nothing_lost<BdRe>({losing(kOpcodeSynchronizeCache)});
}

// TU-86-236
TEST(FlusherLostWriteTest, WritesAgainWhenSynchronizeCacheFailsOnBdRe) {
  expect_nothing_lost<BdRe>({losing(kOpcodeSynchronizeCache, kWriteError)});
}

// TU-86-237
TEST(FlusherLostWriteTest, WritesAgainWhenTheNextWriteReportsOnBdR) {
  expect_nothing_lost<BdR>({losing(kOpcodeWrite12)});
}

// TU-86-238
TEST(FlusherLostWriteTest, WritesAgainWhenAReadReportsOnBdR) {
  expect_nothing_lost_when_a_read_reports<BdR>();
}

// TU-86-239
TEST(FlusherLostWriteTest, WritesAgainWhenReadTrackInformationReportsOnBdR) {
  expect_nothing_lost<BdR>({losing(kOpcodeReadTrackInformation)});
}

// TU-86-240
TEST(FlusherLostWriteTest, WritesAgainWhenSynchronizeCacheReportsOnBdR) {
  expect_nothing_lost<BdR>({losing(kOpcodeSynchronizeCache)});
}

// TU-86-241
TEST(FlusherLostWriteTest, WritesAgainWhenSynchronizeCacheFailsOnBdR) {
  expect_nothing_lost<BdR>({losing(kOpcodeSynchronizeCache, kWriteError)});
}

// TU-86-242
TEST(FlusherLostWriteTest, WritesBothAgainWhenALaterWriteFailsOnBdRe) {
  expect_nothing_lost<BdRe>({losing(kOpcodeSynchronizeCache), failing_writes(0, 1)});
}

// TU-86-243
TEST(FlusherLostWriteTest, WritesBothAgainWhenALaterWriteFailsOnBdR) {
  expect_nothing_lost<BdR>({losing(kOpcodeSynchronizeCache), failing_writes(0, 1)});
}

// TU-86-244
TEST(FlusherLostWriteTest, WritesAgainWhenTheLastWriteIsLostOnBdR) {
  expect_nothing_lost<BdR>({losing(kOpcodeSynchronizeCache, kDeferredWriteError, 2)});
}

// TU-86-245
TEST(FlusherLostWriteTest, WritesPackedTailsAgain) {
  // Given
  ThreeFiles<BdRe> files;
  ASSERT_TRUE(files.wrote_all(10));
  files.disc.device().add_injection_rule(losing(kOpcodeSynchronizeCache));

  // When
  ASSERT_TRUE(files.finished());

  // Then
  files.expect_contents();
}

// TU-86-246
TEST(FlusherLostWriteTest, WritesAReservedRangeAgain) {
  // Given
  ThreeFiles<BdRe> files;
  ASSERT_NE(files.harness, nullptr);
  Harness& harness = *files.harness;
  FileEditor editor(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                    harness.fs, harness.statistics, 65536);
  ASSERT_TRUE(fixture::succeeded(
      editor.allocate(files.inos[0], FallocateMode::kReserve, 0, kEccBlockSize)));
  ASSERT_TRUE(files.wrote(0, kEccBlockSize));
  files.disc.device().add_injection_rule(losing(kOpcodeSynchronizeCache));

  // When
  ASSERT_TRUE(files.finished());

  // Then
  files.expect_contents();
}

// TU-86-247
TEST(FlusherLostWriteTest, WritesAgainInARoundOfTheFlushThread) {
  // Given
  ThreeFiles<BdRe> files(0, eager());
  ASSERT_TRUE(files.wrote_all());
  files.disc.device().add_injection_rule(losing(kOpcodeSynchronizeCache));

  // When
  files.harness->flusher.start();
  files.harness->wake();
  ASSERT_TRUE(files.harness->flushed());

  // Then
  EXPECT_FALSE(files.harness->flusher.has_failed());
  files.expect_contents();
}

// TU-86-248
TEST(FlusherLostWriteTest, FailsWhenTheDataCannotBeWrittenAgain) {
  // Given
  ThreeFiles<BdRe> files;
  ASSERT_TRUE(files.wrote_all());
  files.disc.device().add_injection_rule(losing(kOpcodeSynchronizeCache));
  files.disc.device().add_injection_rule(failing_writes(kFiles - 1, 0));

  // When
  const Result<void> finished = files.harness->flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
}

// TU-86-253
TEST(FlusherLostWriteTest, KeepsTheDirtyDataAndFreesTheSpaceWhenWritingAgainFails) {
  // Given
  ThreeFiles<BdRe> files;
  ASSERT_TRUE(files.wrote_all());
  Harness& harness = *files.harness;
  const std::uint64_t dirty_before = harness.dirty.total_bytes();
  const std::uint64_t free_before = harness.committer.free_blocks();
  files.disc.device().add_injection_rule(losing(kOpcodeSynchronizeCache));
  files.disc.device().add_injection_rule(failing_writes(kFiles - 1, 0));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(harness.dirty.total_bytes(), dirty_before);
  EXPECT_EQ(harness.committer.free_blocks(), free_before);
}

// 書き出しのスレッドが dirty をすべて書くまで待つ。
bool writes_everything(const BdrHarness& harness) {
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (harness.dirty.total_bytes() != 0) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  return true;
}

// TU-86-249
TEST(FlusherLostWriteTest, RecordsTheDataInTheRoundAfterAFailedOne) {
  // Given
  Flusher::Config config;
  config.dirty_limit = std::uint64_t{2} * kEccBlockSize;
  // 論理フォーマットの直後のデータ用トラックは小さいので、次のラウンドも同じトラックに書けるよう、
  // 先に使い切って広いトラックを作らせる。
  ThreeFiles<BdR> files(std::size_t{4} * kEccBlockSize, config);
  ASSERT_NE(files.harness, nullptr);
  ASSERT_TRUE(files.wrote(0, kEccBlockSize) && files.wrote(1, kPart) &&
              files.wrote(2, kEccBlockSize));
  files.disc.device().add_injection_rule(failing_writes(0, 3));

  // When
  files.harness->flusher.start();
  files.harness->flusher.on_written(DirtyLayer::WriteEffect{.starts_dirty = true});
  ASSERT_TRUE(writes_everything(*files.harness));

  // Then
  EXPECT_TRUE(files.finished());
  files.expect_contents();
}

// TU-86-250
TEST(FlusherLostWriteTest, WritesARangeSplitIntoTwoRunsAgain) {
  // Given
  ThreeFiles<BdR> files;
  ASSERT_TRUE(files.wrote_all((std::size_t{4} * kEccBlockSize) + 5000));
  files.disc.device().add_injection_rule(losing(kOpcodeSynchronizeCache));

  // When
  ASSERT_TRUE(files.finished());

  // Then
  files.expect_contents();
}

// TU-86-251
TEST(FlusherLostWriteTest, WritesAgainInSeparateTurns) {
  // Given
  Flusher::Config config;
  config.hold_limit = std::chrono::milliseconds{0};
  ThreeFiles<BdRe> files(0, config);
  ASSERT_TRUE(files.wrote_all());
  files.disc.device().add_injection_rule(losing(kOpcodeSynchronizeCache));

  // When
  ASSERT_TRUE(files.finished());

  // Then
  files.expect_contents();
}

// TU-86-252
TEST(FlusherLostWriteTest, WritesAgainWhenOnlyTheLastSynchronizeCacheFails) {
  // Given
  ThreeFiles<BdR> files;
  ASSERT_NE(files.harness, nullptr);
  ASSERT_TRUE(files.wrote(0, kEccBlockSize));
  files.disc.device().add_injection_rule(failing_writes(0, 1));
  // 記録し直しの前と、記録し直した ECC ブロックの後の 2 回は成功させる。
  files.disc.device().add_injection_rule(InjectionRule{.opcode = kOpcodeSynchronizeCache,
                                                       .lba = std::nullopt,
                                                       .skip_count = 2,
                                                       .fire_count = 1,
                                                       .sense = kWriteError});
  const std::vector<Lba>& writes = files.disc.volume.device().writes;
  const std::size_t before = writes.size();

  // When
  ASSERT_TRUE(files.finished());

  // Then
  ASSERT_GT(writes.size(), before);
  EXPECT_EQ(std::count(writes.begin() + static_cast<std::ptrdiff_t>(before), writes.end(),
                       writes[before]),
            3);
}

}  // namespace
}  // namespace rurifs
