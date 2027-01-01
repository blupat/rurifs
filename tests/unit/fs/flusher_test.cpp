#include "rurifs/fs/flusher.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/block/block_cache.hpp"
#include "rurifs/block/read_order.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/fs/tree_writer.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "support/fixture/bdr_flush_harness.hpp"
#include "support/fixture/faulty_file_calls.hpp"
#include "support/fixture/flush_harness.hpp"
#include "support/fixture/scattered_volume.hpp"
#include "support/fixture/temporary_journal.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

template <typename T>
bool succeeded(const Result<T>& result) {
  return result.error_if_failed() == nullptr;
}

using fixture::ErrorCountingSink;
using fixture::MountedVolume;
using fixture::WritableVolume;

using fixture::BdrHarness;
using fixture::BdrVolume;
using fixture::fail_writes;
using fixture::Harness;
using fixture::kFileIno;
using fixture::kWrite12;
using fixture::nwa_of;
using fixture::pattern_of;
using fixture::prepared;
using fixture::read_blocks;
using fixture::ReplyProbe;
using fixture::StageHold;
using fixture::TemporaryJournal;

bool is_free(const FreeSpaceMap& map, std::uint32_t block) {
  const std::vector<std::byte> bitmap = map.to_bitmap();
  return ((std::to_integer<unsigned>(bitmap[block / 8]) >> (block % 8)) & 1U) != 0;
}

// wrote() で書いた dirty を書き出しに知らせ、書き出しが落ち着くまで待つ。
bool woken_and_flushed(Harness& harness) {
  harness.wake();
  return harness.flushed();
}

// 書き出しのスレッドを起こし、flush_interval の後の書き出しが失敗するまで待つ。
bool failed_after_the_interval(Harness& harness) {
  harness.wake();
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (!harness.flusher.has_failed() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  return harness.flusher.has_failed();
}

// TU-86-01
TEST(FlusherTest, WritesAFileThatReadsBackAfterRemount) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  const std::vector<std::byte> data = pattern_of(std::size_t{100} * 1024, 0x11);
  ASSERT_TRUE(harness.wrote(0, data));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(harness.dirty.total_bytes(), 0U);
  EXPECT_EQ(harness.read(0, data.size()), data);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* file = after->tree.node(kFileIno);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file->attr().size, data.size());
  const auto* extents = std::get_if<std::vector<FileExtent>>(&file->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_FALSE(extents->empty());
  const Lba first = harness.committer.free_space()
                        .physical.lba_of(extents->front().location.logical_block_number)
                        .value_or(0);
  EXPECT_EQ(volume.read_lba(first),
            std::vector<std::byte>(data.begin(), data.begin() + kLogicalBlockSize));
}

// TU-86-02
TEST(FlusherTest, WritesEveryDirtyFileOnFinish) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(5000, 0x22)));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.dirty.dirty_files().empty());
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(kFileIno)->attr().size, 5000U);
}

// TU-86-03
TEST(FlusherTest, WritesNothingForAFileWithoutDirtyData) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const std::vector<std::byte> integrity = volume.read_lba(fixture::kIntegrityLba);
  Harness harness(volume, std::move(*before));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(volume.read_lba(fixture::kIntegrityLba), integrity);
}

// TU-86-04
TEST(FlusherTest, KeepsTheDataDirtyWhenTheWriteFails) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(5000, 0x33)));
  const std::uint64_t free_before = harness.committer.free_space().physical.free_ecc_blocks();
  volume.device().add_injection_rule(fail_writes(10));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(finished.error_if_failed()->code, ErrorCode::kDeviceIo);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 5000U);
  EXPECT_EQ(harness.committer.free_space().physical.free_ecc_blocks(), free_before);
}

// TU-86-160
TEST(FlusherTest, WritesTheDataAgainWhenSynchronizingItFails) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(5000, 0x35)));
  volume.device().add_injection_rule(
      InjectionRule{.opcode = kOpcodeSynchronizeCache,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 1,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_FALSE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 0U);
  std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  Harness reader(volume, std::move(*after));
  EXPECT_EQ(reader.read(0, 5000), pattern_of(5000, 0x35));
}

// TU-86-05
TEST(FlusherTest, ReportsAFailedFlushOnFinish) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(5000, 0x44)));
  volume.device().add_injection_rule(fail_writes(10));
  harness.flusher.start();

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(harness.dirty.total_bytes(), 5000U);
}

// TU-86-06
TEST(FlusherTest, WaitsForTheTurnOfAnEarlierRequest) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before), fixture::eager());
  ASSERT_TRUE(harness.wrote(0, pattern_of(5000, 0x55)));
  std::uint64_t dirty_while_waiting = 0;

  // When
  {
    const ReadOrder::Turn earlier = harness.order.begin();
    harness.flusher.start();
    harness.wake();
    while (harness.order.active() < 2U) {
      std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    dirty_while_waiting = harness.dirty.total_bytes();
  }
  const bool is_flushed = harness.flushed();

  // Then
  EXPECT_EQ(dirty_while_waiting, 5000U);
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(harness.dirty.total_bytes(), 0U);
}

// TU-86-07
TEST(FlusherTest, RewritesTheMiddleOfAFileAndReleasesTheOldBlock) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before), fixture::eager());
  std::vector<std::byte> expected = pattern_of(std::size_t{3} * kEccBlockSize, 0x66);
  ASSERT_TRUE(harness.wrote(0, expected));
  harness.flusher.start();
  ASSERT_TRUE(woken_and_flushed(harness));
  ASSERT_NE(harness.extents(), nullptr);
  const std::uint32_t old_middle =
      harness.extents()->front().location.logical_block_number + kLogicalBlocksPerEccBlock;
  const std::vector<std::byte> patch = pattern_of(10, 0x99);
  ASSERT_TRUE(harness.wrote(kEccBlockSize + 5, patch));
  std::ranges::copy(patch, expected.begin() + kEccBlockSize + 5);

  // When
  const bool is_flushed = woken_and_flushed(harness);

  // Then
  ASSERT_TRUE(is_flushed);
  EXPECT_TRUE(is_free(harness.committer.free_space().physical, old_middle));
  EXPECT_EQ(harness.read(0, expected.size()), expected);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

// TU-86-08
TEST(FlusherTest, ReadsTheNewContentOfABlockThatWasCachedBeforeTheRewrite) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before), fixture::eager());
  ASSERT_TRUE(harness.wrote(0, pattern_of(kEccBlockSize, 0x77)));
  harness.flusher.start();
  ASSERT_TRUE(woken_and_flushed(harness));
  ASSERT_EQ(harness.read(0, kEccBlockSize).size(), kEccBlockSize);
  const std::vector<std::byte> replacement = pattern_of(kEccBlockSize, 0x78);
  ASSERT_TRUE(harness.wrote(0, replacement));
  ASSERT_TRUE(woken_and_flushed(harness));
  const std::vector<std::byte> latest = pattern_of(kEccBlockSize, 0x79);
  ASSERT_TRUE(harness.wrote(0, latest));

  // When
  // 1 回目に書いて読んだ ECC ブロックは 2 回目で空きに戻り、3 回目でまた割り当てられる。
  const bool is_flushed = woken_and_flushed(harness);

  // Then
  ASSERT_TRUE(is_flushed);
  EXPECT_EQ(harness.read(0, kEccBlockSize), latest);
}

// TU-86-09
TEST(FlusherTest, RefusesAFlushThatExceedsTheExtentLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.max_extents = 1;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(10, 0x88)));
  ASSERT_TRUE(harness.wrote(std::uint64_t{3} * kEccBlockSize, pattern_of(10, 0x89)));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 20U);
}

// TU-86-10
TEST(FlusherTest, WritesNothingWhenDestroyedWithoutFinishing) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const std::vector<std::byte> integrity = volume.read_lba(fixture::kIntegrityLba);

  // When
  {
    Harness harness(volume, std::move(*before));
    ASSERT_TRUE(harness.wrote(0, pattern_of(10, 0x90)));
    harness.flusher.start();
  }

  // Then
  EXPECT_EQ(volume.read_lba(fixture::kIntegrityLba), integrity);
}

// file のノードを、拡張属性を持つノードに差し替えた木。
MetadataTree with_xattr_spaces(const MetadataTree& tree,
                               std::shared_ptr<const ExtendedAttributeSpaces> spaces) {
  const Node& node = *tree.node(kFileIno);
  const std::array<std::shared_ptr<const Node>, 1> replaced{std::make_shared<const Node>(
      node.attr(), std::vector<DirEntry>{}, node.content(), node.covered_length(),
      node.has_named_streams(), std::move(spaces), node.icb())};
  return tree.with_nodes(replaced);
}

constexpr AllocationWindow kEverywhere{
    .first_block = 0, .end_block = 0xFFFFFFFF, .direction = AllocationDirection::kForward};

// TU-86-11
TEST(FlusherTest, WritesAFileWithAHole) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(10, 0xA1)));
  ASSERT_TRUE(harness.wrote(std::uint64_t{3} * kEccBlockSize, pattern_of(10, 0xA2)));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  const std::vector<FileExtent>* extents = harness.extents();
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 3U);
  EXPECT_EQ(extents->at(1).kind, ExtentKind::kNotAllocated);
  EXPECT_EQ(harness.source.acquire().node(kFileIno)->attr().blocks, 129U);
  EXPECT_EQ(harness.read(kEccBlockSize, 10), std::vector<std::byte>(10));
}

// TU-86-12
TEST(FlusherTest, KeepsTheExtendedAttributesOfAFile) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const std::vector<std::byte> embedded{std::byte{0x41}, std::byte{0x42}};
  before->tree = with_xattr_spaces(before->tree,
                                   std::make_shared<const ExtendedAttributeSpaces>(
                                       ExtendedAttributeSpaces{.embedded = embedded, .icb = {}}));
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(10, 0xB1)));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  const ExtendedAttributeSpaces* spaces = harness.source.acquire().node(kFileIno)->xattr_spaces();
  ASSERT_NE(spaces, nullptr);
  EXPECT_EQ(spaces->embedded, embedded);
}

// TU-86-14
TEST(FlusherTest, SkipsADirtyFileWithoutANode) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  const std::vector<std::byte> integrity = volume.read_lba(fixture::kIntegrityLba);
  Harness harness(volume, std::move(*before));
  constexpr Ino kMissing = 999;
  static_cast<void>(harness.dirty.write(kMissing, 0, pattern_of(10, 0xD1)));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(volume.read_lba(fixture::kIntegrityLba), integrity);
  EXPECT_EQ(harness.dirty.total_bytes(), 10U);
}

// TU-86-16
TEST(FlusherTest, KeepsTheDataDirtyWhenTheMetadataCannotBeRecorded) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(5000, 0xF1)));
  InjectionRule rule = fail_writes(10);
  rule.lba = fixture::kMetadataLba;
  volume.device().add_injection_rule(rule);

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 5000U);
}

// TU-86-17
TEST(FlusherTest, KeepsTheDataDirtyWhenTheCurrentContentCannotBeRead) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(kEccBlockSize, 0x12)));
  ASSERT_TRUE(succeeded(harness.flusher.finish()));
  ASSERT_NE(harness.extents(), nullptr);
  const Lba first = harness.committer.free_space()
                        .physical.lba_of(harness.extents()->front().location.logical_block_number)
                        .value_or(0);
  ASSERT_TRUE(harness.wrote(100, pattern_of(10, 0x13)));
  volume.device().add_injection_rule(
      InjectionRule{.opcode = std::uint8_t{0x28},
                    .lba = first,
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{kSenseKeyMediumError, 0x11, 0x00}});

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 10U);
}

// TU-86-18
TEST(FlusherTest, KeepsTheDataDirtyWhenThereIsNoSpace) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  while (before->free_space->physical.allocate(1, 0, kEverywhere).has_value()) {
  }
  Harness harness(volume, std::move(*before));
  // 空きの判定を通らないデータ（ジャーナルから戻したもの）として載せる。
  harness.fs.set_space(nullptr);
  ASSERT_TRUE(harness.wrote(0, pattern_of(5000, 0x14)));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 5000U);
}

// TU-86-19
TEST(FlusherTest, KeepsTheDataDirtyWhenTheRangeCannotBeReadToTheEnd) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{2} * kEccBlockSize, 0x15)));
  ASSERT_TRUE(succeeded(harness.flusher.finish()));
  ASSERT_NE(harness.extents(), nullptr);
  const Lba second = harness.committer.free_space()
                         .physical
                         .lba_of(harness.extents()->front().location.logical_block_number +
                                 kLogicalBlocksPerEccBlock)
                         .value_or(0);
  ASSERT_TRUE(harness.wrote(0, pattern_of(10, 0x16)));
  ASSERT_TRUE(harness.wrote(kEccBlockSize, pattern_of(10, 0x17)));
  volume.device().add_injection_rule(
      InjectionRule{.opcode = std::uint8_t{0x28},
                    .lba = second,
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{kSenseKeyMediumError, 0x11, 0x00}});

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 20U);
}

// TU-86-20
TEST(FlusherTest, ReducesTheFreeBlocksOfStatfsByTheWrittenEccBlocks) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  const std::uint64_t free_before = harness.fs.statfs().free_blocks;
  ASSERT_TRUE(harness.wrote(0, pattern_of(kEccBlockSize, 0x44)));

  // When
  const bool finished = succeeded(harness.flusher.finish());

  // Then
  ASSERT_TRUE(finished);
  EXPECT_EQ(harness.fs.statfs().free_blocks, free_before - kLogicalBlocksPerEccBlock);
}

bool reaches_total(const DirtyLayer& dirty, std::uint64_t total) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (dirty.total_bytes() != total) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  return true;
}

constexpr Ino kInnerIno = fixture::kInnerUniqueId + 2;

void notify_written(Harness& harness, Ino ino, std::uint64_t offset,
                    const std::vector<std::byte>& data) {
  const Result<FileSystem::WriteOutcome> written = harness.fs.write_file(ino, offset, data);
  ASSERT_NE(written.value_or_null(), nullptr);
  harness.flusher.on_written(written.value_or_null()->effect);
}

// TU-86-22
TEST(FlusherTest, WritesAfterTheFlushInterval) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Harness harness(volume, std::move(*before), config);
  harness.flusher.start();
  const auto started = std::chrono::steady_clock::now();

  // When
  notify_written(harness, kFileIno, 0, pattern_of(100, 0x52));

  // Then
  EXPECT_TRUE(reaches_total(harness.dirty, 0));
  EXPECT_GE(std::chrono::steady_clock::now() - started, std::chrono::milliseconds{900});
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* file = after->tree.node(kFileIno);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file->attr().size, 100U);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&file->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_FALSE(extents->empty());
  const Lba first = harness.committer.free_space()
                        .physical.lba_of(extents->front().location.logical_block_number)
                        .value_or(0);
  const std::vector<std::byte> recorded = volume.read_lba(first);
  const std::vector<std::byte> written = pattern_of(100, 0x52);
  EXPECT_TRUE(std::equal(written.begin(), written.end(), recorded.begin()));
}

class TotalRecordingReply final : public ThrottledReply {
 public:
  TotalRecordingReply(std::mutex& lock, std::vector<std::uint64_t>& totals, const DirtyLayer& dirty)
      : lock_(lock), totals_(totals), dirty_(dirty) {}
  void complete() override {
    const std::scoped_lock guard(lock_);
    totals_.push_back(dirty_.total_bytes());
  }
  void refuse() override {}

 private:
  std::mutex& lock_;
  std::vector<std::uint64_t>& totals_;
  const DirtyLayer& dirty_;
};

std::vector<std::uint64_t> recorded_totals(std::mutex& lock, std::vector<std::uint64_t>& totals) {
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    {
      const std::scoped_lock guard(lock);
      if (!totals.empty()) {
        return totals;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  const std::scoped_lock guard(lock);
  return totals;
}

// TU-86-24
TEST(FlusherTest, RepliesToAThrottledWriteAfterTheDirtyDataIsWritten) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{120} * 1024, 0x55)));
  harness.flusher.start();
  std::mutex lock;
  std::vector<std::uint64_t> totals;

  // When
  harness.flusher.reply_when_admitted(
      std::make_unique<TotalRecordingReply>(lock, totals, harness.dirty));
  const std::vector<std::uint64_t> recorded = recorded_totals(lock, totals);

  // Then
  ASSERT_EQ(recorded.size(), 1U);
  EXPECT_LE(recorded.front(), kEccBlockSize);
  EXPECT_EQ(harness.statistics.snapshot().flush_throttles, 1U);
}

// TU-86-25
TEST(FlusherTest, HoldsTheReplyToASingleWriteOverTheLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{2} * kEccBlockSize, 0x57)));
  ReplyProbe probe;

  // When
  harness.flusher.reply_when_admitted(probe.make());
  const std::size_t before_start = probe.count();
  harness.flusher.start();
  const bool is_replied = probe.wait_for(fixture::kReplyTimeout);

  // Then
  EXPECT_EQ(before_start, 0U);
  ASSERT_TRUE(is_replied);
}

// TU-86-26
TEST(FlusherTest, RepliesToAWriteOverTheLimitAfterARetryFollowingAFailedFlush) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{120} * 1024, 0x56)));
  volume.device().add_injection_rule(fail_writes(3));
  harness.flusher.start();
  ReplyProbe probe;

  // When
  harness.flusher.reply_when_admitted(probe.make());
  const bool is_replied = probe.wait_for(fixture::kReplyTimeout);

  // Then
  ASSERT_TRUE(is_replied);
  EXPECT_LE(harness.dirty.total_bytes(), kEccBlockSize);
}

bool finished_without_error(Harness& harness) {
  const Result<void> finished = harness.flusher.finish();
  return finished.error_if_failed() == nullptr;
}

std::uint64_t used_when_the_next_turn_comes(Harness& harness,
                                            bool (*flush)(Harness&) = woken_and_flushed) {
  const std::uint64_t free_before = harness.committer.free_space().physical.free_blocks();
  std::atomic<bool> is_flushed = false;
  std::atomic<std::uint64_t> used = 0;
  std::atomic<bool> may_finish = false;
  std::thread flusher_thread;
  std::thread behind;
  {
    ReadOrder::Turn first = harness.order.begin();
    first.wait();
    harness.flusher.start();
    flusher_thread = std::thread([&harness, &is_flushed, flush] { is_flushed = flush(harness); });
    while (harness.order.active() < 2U) {
      std::this_thread::yield();
    }
    std::atomic<bool> is_queued = false;
    behind = std::thread([&harness, &used, &may_finish, &is_queued, free_before] {
      ReadOrder::Turn turn = harness.order.begin();
      is_queued = true;
      turn.wait();
      used = free_before - harness.committer.free_space().physical.free_blocks();
      while (!may_finish) {
        std::this_thread::yield();
      }
    });
    while (!is_queued) {
      std::this_thread::yield();
    }
  }
  while (used == 0) {
    std::this_thread::yield();
  }
  may_finish = true;
  behind.join();
  flusher_thread.join();
  EXPECT_TRUE(is_flushed);
  return used;
}

// TU-86-27
TEST(FlusherTest, RequeuesAfterEveryBundleWithoutAHoldLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.hold_limit = std::chrono::milliseconds{0};
  Harness harness(volume, std::move(*before), fixture::eager(config));
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{8} * kEccBlockSize, 0x57)));

  // When
  const std::uint64_t used = used_when_the_next_turn_comes(harness);

  // Then
  EXPECT_EQ(used, std::uint64_t{4} * kLogicalBlocksPerEccBlock);
}

// TU-86-28
TEST(FlusherTest, WritesEveryBundleWithinTheHoldLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.hold_limit = std::chrono::milliseconds{1000};
  Harness harness(volume, std::move(*before), fixture::eager(config));
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{8} * kEccBlockSize, 0x58)));

  // When
  const std::uint64_t used = used_when_the_next_turn_comes(harness);

  // Then
  EXPECT_EQ(used, std::uint64_t{8} * kLogicalBlocksPerEccBlock);
}

Ino extra_ino(std::uint32_t index) { return fixture::kNextUniqueId + index + 2; }

struct Editing {
  explicit Editing(Flusher::Config config = Flusher::Config{}, std::uint32_t extra_files = 0)
      : volume(fixture::kRoomyDiscBlocks),
        mounted(prepared_with(volume, extra_files)),
        next_unique_id(next_unique_id_of(mounted)),
        harness(std::make_unique<Harness>(volume, std::move(*mounted), config, next_unique_id)),
        editor(harness->source, harness->dirty, harness->writer, harness->committer, harness->space,
               harness->fs, harness->statistics, config.max_extents),
        names(harness->source, harness->dirty, harness->writer, harness->space, harness->fs) {}

  [[nodiscard]] static std::uint64_t next_unique_id_of(const std::optional<MountedVolume>& target) {
    if (!target.has_value() || !target->layout.integrity.has_value()) {
      return fixture::kNextUniqueId;
    }
    return target->layout.integrity->next_unique_id;
  }

  [[nodiscard]] static std::optional<MountedVolume> prepared_with(WritableVolume& target,
                                                                  std::uint32_t extra_files) {
    if (!target.format() || !target.populate(extra_files)) {
      return std::nullopt;
    }
    return target.mount();
  }

  [[nodiscard]] bool resized(std::uint64_t size) {
    AttrChange change;
    change.size = size;
    return changed(kFileIno, change);
  }

  [[nodiscard]] bool made_mode(Ino ino, std::uint32_t mode) {
    AttrChange change;
    change.mode = mode;
    return changed(ino, change);
  }

  [[nodiscard]] bool wrote_inner() const {
    const Result<FileSystem::WriteOutcome> written =
        harness->fs.write_file(kInnerIno, 0, pattern_of(10, 0x72));
    return written.value_or_null() != nullptr;
  }

  [[nodiscard]] bool changed(Ino ino, const AttrChange& change) {
    const Result<InodeAttr> result = editor.set_attributes(ino, change);
    harness->flusher.on_edited(ino);
    return result.value_or_null() != nullptr;
  }

  [[nodiscard]] bool allocated(FallocateMode mode, std::uint64_t offset, std::uint64_t length) {
    const Result<void> result = editor.allocate(kFileIno, mode, offset, length);
    harness->flusher.on_edited(kFileIno);
    return result.error_if_failed() == nullptr;
  }

  [[nodiscard]] bool finished() const {
    const Result<void> result = harness->flusher.finish();
    return result.error_if_failed() == nullptr;
  }

  [[nodiscard]] Result<void> finish_result() const { return harness->flusher.finish(); }

  [[nodiscard]] std::uint64_t free_blocks() const {
    return harness->committer.free_space().physical.free_blocks();
  }

  // 公開したバージョンの file の属性。
  [[nodiscard]] InodeAttr attr_now() const {
    return harness->source.acquire().node(kFileIno)->attr();
  }

  // 読み直したボリュームの属性。
  [[nodiscard]] InodeAttr attr_on_disc(Ino ino = kFileIno) {
    const std::optional<MountedVolume> after = volume.mount();
    return after.has_value() ? after->tree.node(ino)->attr() : InodeAttr{};
  }

  // 読み直したボリュームから読んだ file の内容。
  [[nodiscard]] std::vector<std::byte> content_on_disc(std::size_t length) {
    std::optional<MountedVolume> after = volume.mount();
    if (!after.has_value()) {
      return {};
    }
    Harness reader(volume, std::move(*after));
    return reader.read(0, length);
  }

  WritableVolume volume;
  std::optional<MountedVolume> mounted;
  // 置いたファイルの UniqueID と重ねないように、LVID の Next UniqueID から振る。
  std::uint64_t next_unique_id;
  std::unique_ptr<Harness> harness;
  FileEditor editor;
  NamespaceEditor names;
};

std::uint64_t dirty_bytes_of(const Editing& editing, Ino ino) {
  for (const DirtyLayer::DirtyFile& file : editing.harness->dirty.dirty_files()) {
    if (file.ino == ino) {
      return file.bytes;
    }
  }
  return 0;
}

std::uint64_t rounds_started(const Editing& editing) {
  return editing.harness->statistics.snapshot().flush_rounds_started;
}

// flush_rounds_started が quiet の間変わらなくなるまで待つ。limit のうちに変わらなくなったか。
bool settles(const Editing& editing, std::chrono::milliseconds quiet,
             std::chrono::milliseconds limit) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  std::uint64_t before = rounds_started(editing);
  while (std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(quiet);
    const std::uint64_t after = rounds_started(editing);
    if (after == before) {
      return true;
    }
    before = after;
  }
  return false;
}

// ino の offset から 1 ECC ブロックを書いて書き出しに知らせ、書き出しが落ち着くまで待つ。
bool filled_and_settled(Editing& editing, Ino ino, std::uint64_t offset) {
  const Result<FileSystem::WriteOutcome> written =
      editing.harness->fs.write_file(ino, offset, pattern_of(kEccBlockSize, 0x31));
  if (written.value_or_null() == nullptr) {
    return false;
  }
  editing.harness->flusher.on_written(written.value_or_null()->effect);
  return settles(editing, std::chrono::milliseconds{300}, std::chrono::milliseconds{5000});
}

Flusher::Config four_files_at_once() {
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{0};
  config.max_files_per_round = 4;
  return config;
}

// 4 つのファイル（inner か file と、足した 3 つ）に 10 バイトずつ書く。
bool wrote_four(Editing& editing, Ino first) {
  for (const Ino ino : {first, extra_ino(0), extra_ino(1), extra_ino(2)}) {
    if (!succeeded(editing.harness->fs.write_file(ino, 0, pattern_of(10, 0x31)))) {
      return false;
    }
  }
  return true;
}

// TU-86-29
TEST(FlusherTest, WritesEveryFileInOneRoundOnFinish) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 4;
  Editing editing(config, 3);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x59)));
  for (const Ino ino : {kInnerIno, extra_ino(0), extra_ino(1), extra_ino(2)}) {
    ASSERT_TRUE(succeeded(editing.harness->fs.write_file(ino, 0, pattern_of(100, 0x5A))));
  }

  // When
  const Result<void> finished = editing.harness->flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(editing.harness->dirty.total_bytes(), 0U);
  EXPECT_EQ(editing.harness->statistics.snapshot().flush_rounds, 1U);
}

// TU-86-30
TEST(FlusherTest, WaitsUntilTheRetryTimeAfterAFailedFlush) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  std::atomic<int> errors = 0;
  volume.logger().add_sink(std::make_unique<ErrorCountingSink>(errors));
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  config.max_extents = 0;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x5B)));
  harness.flusher.start();
  ASSERT_TRUE(failed_after_the_interval(harness));
  const auto failed_at = std::chrono::steady_clock::now();

  // When
  notify_written(harness, kFileIno, kEccBlockSize, pattern_of(kEccBlockSize, 0x5C));
  std::this_thread::sleep_for(std::chrono::milliseconds{300});
  const int soon_after = errors;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (errors < 2 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }

  // Then
  EXPECT_EQ(soon_after, 1);
  EXPECT_EQ(errors, 2);
  EXPECT_GE(std::chrono::steady_clock::now() - failed_at, std::chrono::milliseconds{900});
}

// TU-86-31
TEST(FlusherTest, LogsTheStatisticsAfterARound) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  volume.logger().add_sink(std::move(sink));
  volume.logger().set_level(LogLevel::kDebug);
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x5D)));

  // When
  ASSERT_TRUE(succeeded(harness.flusher.finish()));

  // Then
  EXPECT_EQ(std::ranges::count_if(records.records(),
                                  [](const std::string& record) {
                                    return record.starts_with("DEBUG") &&
                                           record.find(
                                               "flush statistics: dirty_bytes=0 rounds=1 "
                                               "throttles=0 oldest_dirty_age_ms=") !=
                                               std::string::npos;
                                  }),
            1);
}

// TU-86-32
TEST(FlusherTest, StopsWithoutWorkWhenTheFilledFileWasAlreadyWritten) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  auto harness = std::make_unique<Harness>(volume, std::move(*before), config);
  harness->flusher.start();

  // When
  notify_written(*harness, kFileIno, 0, pattern_of(kEccBlockSize, 0x5E));
  const bool is_written = reaches_total(harness->dirty, 0);
  std::this_thread::sleep_for(std::chrono::milliseconds{100});
  const auto destroying = std::chrono::steady_clock::now();
  harness.reset();

  // Then
  EXPECT_TRUE(is_written);
  EXPECT_LT(std::chrono::steady_clock::now() - destroying, std::chrono::seconds{5});
}

// TU-86-33
TEST(FlusherTest, WaitsUntilTheRetryTimeAfterRefusingAFileOverTheExtentLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  std::atomic<int> errors = 0;
  volume.logger().add_sink(std::make_unique<ErrorCountingSink>(errors));
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  config.max_extents = 0;
  Harness harness(volume, std::move(*before), config);
  harness.flusher.start();
  notify_written(harness, kFileIno, 0, pattern_of(100, 0x5F));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (errors < 1 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }

  // When
  std::this_thread::sleep_for(std::chrono::milliseconds{300});

  // Then
  EXPECT_EQ(errors, 1);
  EXPECT_EQ(harness.statistics.snapshot().flush_rounds, 0U);
}

// TU-86-35
TEST(FlusherTest, HoldsAThrottledReplyWhenThereIsNoSpace) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  while (before->free_space->physical.allocate(1, 0, kEverywhere).has_value()) {
  }
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  harness.fs.set_space(nullptr);
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{120} * 1024, 0x62)));
  harness.flusher.start();
  ReplyProbe probe;

  // When
  harness.flusher.reply_when_admitted(probe.make());
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (!harness.flusher.has_failed() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  const bool is_replied = probe.wait_for(std::chrono::milliseconds{200});

  // Then
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_FALSE(is_replied);
  EXPECT_FALSE(probe.is_refused_in(std::chrono::milliseconds{0}));
  EXPECT_FALSE(harness.flusher.refuses_changes());
  EXPECT_EQ(harness.statistics.snapshot().flush_throttles, 1U);
}

// TU-86-36
TEST(FlusherTest, RepliesAtOnceToAWriteWithinTheDirtyLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x63)));
  ReplyProbe probe;

  // When
  harness.flusher.reply_when_admitted(probe.make());

  // Then
  ASSERT_EQ(probe.count(), 1U);
  EXPECT_EQ(harness.statistics.snapshot().flush_throttles, 0U);
}

// TU-86-39
TEST(FlusherTest, WritesOnlyTheFilesPastTheFlushInterval) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Harness harness(volume, std::move(*before), config);
  harness.flusher.start();
  notify_written(harness, kFileIno, 0, pattern_of(100, 0x67));
  std::this_thread::sleep_for(std::chrono::milliseconds{600});
  notify_written(harness, kInnerIno, 0, pattern_of(100, 0x68));

  // When
  const bool is_older_written = reaches_total(harness.dirty, 100);

  // Then
  EXPECT_TRUE(is_older_written);
  const std::vector<DirtyLayer::DirtyFile> remaining = harness.dirty.dirty_files();
  ASSERT_EQ(remaining.size(), 1U);
  EXPECT_EQ(remaining.front().ino, kInnerIno);
}

class StatisticsLineSink final : public Sink {
 public:
  explicit StatisticsLineSink(std::atomic<int>& lines) : lines_(lines) {}

  void write(LogLevel level, std::string_view message) override {
    if (level == LogLevel::kDebug &&
        message.find("flush statistics: dirty_bytes=100 ") != std::string_view::npos) {
      ++lines_;
    }
  }

 private:
  std::atomic<int>& lines_;
};

// TU-86-40
TEST(FlusherTest, LogsTheAgeOfTheOldestDirtyDataLeftAfterARound) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = Editing::prepared_with(volume, 3);
  ASSERT_TRUE(before.has_value());
  std::atomic<int> lines = 0;
  volume.logger().add_sink(std::make_unique<StatisticsLineSink>(lines));
  volume.logger().set_level(LogLevel::kDebug);
  Harness harness(volume, std::move(*before), four_files_at_once());
  for (const Ino ino : {kFileIno, extra_ino(0), extra_ino(1), extra_ino(2)}) {
    ASSERT_TRUE(succeeded(harness.fs.write_file(ino, 0, pattern_of(10, 0x69))));
  }
  ASSERT_TRUE(succeeded(harness.fs.write_file(kInnerIno, 0, pattern_of(100, 0x6A))));

  // When
  harness.flusher.start();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (lines == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }

  // Then
  EXPECT_EQ(lines, 1);
}

class OrderedReply final : public ThrottledReply {
 public:
  OrderedReply(std::mutex& lock, std::vector<int>& order, int id)
      : lock_(lock), order_(order), id_(id) {}
  void complete() override {
    const std::scoped_lock guard(lock_);
    order_.push_back(id_);
  }
  void refuse() override {}

 private:
  std::mutex& lock_;
  std::vector<int>& order_;
  int id_;
};

std::vector<int> replied_order(std::mutex& lock, std::vector<int>& order, std::size_t expected) {
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    {
      const std::scoped_lock guard(lock);
      if (order.size() >= expected) {
        return order;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  const std::scoped_lock guard(lock);
  return order;
}

// TU-86-41
TEST(FlusherTest, RepliesToThrottledWritesInTheOrderTheyCame) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{120} * 1024, 0x71)));
  std::mutex lock;
  std::vector<int> order;
  harness.flusher.reply_when_admitted(std::make_unique<OrderedReply>(lock, order, 1));
  harness.flusher.reply_when_admitted(std::make_unique<OrderedReply>(lock, order, 2));

  // When
  harness.flusher.start();

  // Then
  EXPECT_EQ(replied_order(lock, order, 2), (std::vector<int>{1, 2}));
}

// TU-86-42
TEST(FlusherTest, QueuesAWriteWithinTheLimitBehindAThrottledWrite) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  const std::vector<std::byte> data = pattern_of(std::size_t{120} * 1024, 0x72);
  ASSERT_TRUE(harness.wrote(0, data));
  std::mutex lock;
  std::vector<int> order;
  harness.flusher.reply_when_admitted(std::make_unique<OrderedReply>(lock, order, 1));
  harness.dirty.forget(kFileIno, 0, std::span{data}.first(kEccBlockSize), DirtyLayer::Clock::now(),
                       0);
  ASSERT_LE(harness.dirty.total_bytes(), kEccBlockSize);

  // When
  harness.flusher.reply_when_admitted(std::make_unique<OrderedReply>(lock, order, 2));
  const std::vector<int> at_once = replied_order(lock, order, 0);
  harness.flusher.start();

  // Then
  EXPECT_TRUE(at_once.empty());
  EXPECT_EQ(replied_order(lock, order, 2), (std::vector<int>{1, 2}));
}

// TU-86-43
TEST(FlusherTest, DropsThrottledRepliesAtUnmount) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{120} * 1024, 0x73)));
  ReplyProbe probe;
  harness.flusher.reply_when_admitted(probe.make());

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(harness.dirty.total_bytes(), 0U);
  EXPECT_EQ(probe.count(), 0U);
}

bool replied_after_a_dirty_limit_round(Harness& harness) {
  ReplyProbe probe;
  harness.flusher.reply_when_admitted(probe.make());
  harness.flusher.start();
  return probe.wait_for(fixture::kReplyTimeout);
}

// TU-86-45
TEST(FlusherTest, WritesATailWhenTheDirtyDataIsOnlyTails) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = 50;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x75)));

  // When
  const bool replied = replied_after_a_dirty_limit_round(harness);

  // Then
  EXPECT_TRUE(replied);
  EXPECT_EQ(harness.dirty.total_bytes(), 0U);
}

// TU-86-48
TEST(FlusherTest, StopsReplyingAfterRepliesAreClosed) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(std::size_t{120} * 1024, 0x7A)));
  ReplyProbe probe;
  harness.flusher.reply_when_admitted(probe.make());

  // When
  harness.flusher.close_replies();
  harness.flusher.start();
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (harness.dirty.total_bytes() > kEccBlockSize &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  const bool is_replied = probe.wait_for(std::chrono::milliseconds{200});

  // Then
  EXPECT_LE(harness.dirty.total_bytes(), kEccBlockSize);
  EXPECT_FALSE(is_replied);
}

bool written_and_notified(Harness& harness, std::uint64_t offset, std::size_t length) {
  const Result<FileSystem::WriteOutcome> written =
      harness.fs.write_file(kFileIno, offset, pattern_of(length, 0x80));
  const FileSystem::WriteOutcome* outcome = written.value_or_null();
  if (outcome == nullptr) {
    return false;
  }
  harness.flusher.on_written(outcome->effect);
  return true;
}

// TU-86-51
TEST(FlusherTest, WakesTheWorkerWhenAWriteReachesHalfOfTheDirtyLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.dirty_limit = 200;
  Harness harness(volume, std::move(*before), config);
  harness.flusher.start();
  ASSERT_TRUE(written_and_notified(harness, 0, 50));

  // When
  ASSERT_TRUE(written_and_notified(harness, 50, 50));

  // Then
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (harness.dirty.total_bytes() != 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  EXPECT_EQ(harness.dirty.total_bytes(), 0U);
}

// TU-86-52
TEST(FlusherTest, DoesNotWakeTheWorkerForAWriteWithoutATrigger) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Harness harness(volume, std::move(*before), config);
  harness.flusher.start();
  std::this_thread::sleep_for(std::chrono::milliseconds{100});
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x81)));
  std::this_thread::sleep_for(std::chrono::milliseconds{1200});

  // When
  ASSERT_TRUE(written_and_notified(harness, 100, 100));
  std::this_thread::sleep_for(std::chrono::milliseconds{500});

  // Then
  EXPECT_EQ(harness.dirty.total_bytes(), 200U);
  EXPECT_EQ(harness.statistics.snapshot().flush_rounds, 0U);
}

std::optional<Lba> first_lba_of(const Harness& harness, const MetadataTree& tree, Ino ino) {
  const Node* node = tree.node(ino);
  const auto* extents =
      node == nullptr ? nullptr : std::get_if<std::vector<FileExtent>>(&node->content());
  if (extents == nullptr || extents->empty()) {
    return std::nullopt;
  }
  return harness.committer.free_space().physical.lba_of(
      extents->front().location.logical_block_number);
}

std::optional<Lba> first_lba_of(const Harness& harness, Ino ino) {
  return first_lba_of(harness, *harness.source.acquire().version(), ino);
}

std::optional<bool> shares_an_ecc_block(const Harness& harness) {
  const std::optional<Lba> file = first_lba_of(harness, kFileIno);
  const std::optional<Lba> inner = first_lba_of(harness, kInnerIno);
  if (!file.has_value() || !inner.has_value()) {
    return std::nullopt;
  }
  return *file / kLogicalBlocksPerEccBlock == *inner / kLogicalBlocksPerEccBlock;
}

// 書き出しを始めずに、file と inner を含む dirty をすべて 1 回の書き出しで書く。
Result<void> finished_both(Harness& harness) { return harness.flusher.finish(); }

std::vector<std::byte> head_of(const std::vector<std::byte>& block, std::size_t length) {
  return {block.begin(), block.begin() + static_cast<std::ptrdiff_t>(length)};
}

bool wrote_both_tails(Harness& harness) {
  const Result<FileSystem::WriteOutcome> inner =
      harness.fs.write_file(kInnerIno, 0, pattern_of(200, 0x82));
  return harness.wrote(0, pattern_of(100, 0x81)) && inner.value_or_null() != nullptr;
}

// TU-86-53
TEST(FlusherTest, PacksTheTailsOfFilesWrittenInTheSameRound) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(wrote_both_tails(harness));

  // When
  const Result<void> finished = finished_both(harness);

  // Then
  EXPECT_TRUE(succeeded(finished));
  EXPECT_EQ(shares_an_ecc_block(harness), std::optional<bool>{true});
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const std::optional<Lba> file = first_lba_of(harness, after->tree, kFileIno);
  const std::optional<Lba> inner = first_lba_of(harness, after->tree, kInnerIno);
  ASSERT_TRUE(file.has_value());
  ASSERT_TRUE(inner.has_value());
  EXPECT_EQ(head_of(volume.read_lba(*file), 100), pattern_of(100, 0x81));
  EXPECT_EQ(head_of(volume.read_lba(*inner), 200), pattern_of(200, 0x82));
}

// TU-86-54
TEST(FlusherTest, DoesNotPackTailsWhenPackingIsOff) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.packs_tails = false;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(wrote_both_tails(harness));

  // When
  const Result<void> finished = finished_both(harness);

  // Then
  EXPECT_TRUE(succeeded(finished));
  EXPECT_EQ(shares_an_ecc_block(harness), std::optional<bool>{false});
}

// TU-86-55
TEST(FlusherTest, DoesNotPackTheTailOfAFileWithManyExtents) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.max_extents = 2;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x80)));
  ASSERT_TRUE(succeeded(harness.flusher.finish()));
  ASSERT_TRUE(harness.extents() != nullptr && harness.extents()->size() == 1);
  ASSERT_TRUE(wrote_both_tails(harness));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(shares_an_ecc_block(harness), std::optional<bool>{false});
}

// TU-86-56
TEST(FlusherTest, ReleasesThePackedBlockWhenItsWriteFails) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(wrote_both_tails(harness));
  const std::uint64_t free_before = harness.committer.free_space().physical.free_blocks();
  volume.device().add_injection_rule(fail_writes(1000));

  // When
  const Result<void> finished = finished_both(harness);

  // Then
  ASSERT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(finished.error_if_failed()->code, ErrorCode::kDeviceIo);
  EXPECT_EQ(harness.committer.free_space().physical.free_blocks(), free_before);
  EXPECT_EQ(harness.dirty.total_bytes(), 300U);
}

// TU-86-57
TEST(FlusherTest, CountsTheDataAndThePaddingOfARound) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(kEccBlockSize + 100, 0x83)));

  // When
  ASSERT_TRUE(succeeded(harness.flusher.finish()));

  // Then
  const StatisticsView view = harness.statistics.snapshot();
  EXPECT_EQ(view.flushed_ecc_blocks, 2U);
  EXPECT_EQ(view.flushed_data_bytes, kEccBlockSize + 100);
  EXPECT_EQ(view.padding_unmount, kEccBlockSize - 100);
  EXPECT_EQ(view.padding_flush_interval + view.padding_dirty_limit, 0U);
}

std::size_t padding_warnings(const MemorySink& records) {
  return static_cast<std::size_t>(
      std::ranges::count_if(records.records(), [](const std::string& record) {
        return record.starts_with("WARN") &&
               record.find("zero padding wasted") != std::string::npos &&
               record.find("(65436%,") != std::string::npos &&
               record.find("threshold 25%") != std::string::npos &&
               record.find("unmount=") != std::string::npos;
      }));
}

// TU-86-58
TEST(FlusherTest, WarnsWhenThePaddingRatioIsOverTheThreshold) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  volume.logger().add_sink(std::move(sink));
  volume.logger().set_level(LogLevel::kWarn);
  Flusher::Config config;
  config.warning_interval_bytes = 100;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x84)));

  // When
  ASSERT_TRUE(succeeded(harness.flusher.finish()));

  // Then
  EXPECT_EQ(padding_warnings(records), 1U);
}

// TU-86-59
TEST(FlusherTest, DoesNotWarnWithoutPadding) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  volume.logger().add_sink(std::move(sink));
  volume.logger().set_level(LogLevel::kWarn);
  Flusher::Config config;
  config.warning_interval_bytes = 100;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(kEccBlockSize, 0x85)));

  // When
  ASSERT_TRUE(succeeded(harness.flusher.finish()));

  // Then
  EXPECT_EQ(padding_warnings(records), 0U);
}

bool wrote_tails_of(Harness& harness, std::size_t file_length, std::size_t inner_length) {
  const Result<FileSystem::WriteOutcome> inner =
      harness.fs.write_file(kInnerIno, 0, pattern_of(inner_length, 0x83));
  return harness.wrote(0, pattern_of(file_length, 0x84)) && inner.value_or_null() != nullptr;
}

// TU-86-60
TEST(FlusherTest, RequeuesAfterEveryPackedBlockWithoutAHoldLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.hold_limit = std::chrono::milliseconds{0};
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(wrote_tails_of(harness, 40000, 40000));

  // When
  const std::uint64_t used = used_when_the_next_turn_comes(harness, finished_without_error);

  // Then
  EXPECT_EQ(used, kLogicalBlocksPerEccBlock);
}

// TU-86-61
TEST(FlusherTest, WritesEveryPackedBlockWithinTheHoldLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.hold_limit = std::chrono::milliseconds{1000};
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(wrote_tails_of(harness, 40000, 40000));

  // When
  const std::uint64_t used = used_when_the_next_turn_comes(harness, finished_without_error);

  // Then
  EXPECT_EQ(used, std::uint64_t{2} * kLogicalBlocksPerEccBlock);
}

std::uint64_t used_blocks_since(const Harness& harness, std::uint64_t free_before) {
  return free_before - harness.committer.free_space().physical.free_blocks();
}

// TU-86-63
TEST(FlusherTest, KeepsThePackedBlockSharedWithAFileThatWasSwitched) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.max_extents = 1;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(wrote_tails_of(harness, kEccBlockSize + 100, 30000));
  const std::uint64_t free_before = harness.committer.free_space().physical.free_blocks();

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(finished.error_if_failed()->code, ErrorCode::kNoSpace);
  const std::vector<DirtyLayer::DirtyFile> remaining = harness.dirty.dirty_files();
  ASSERT_EQ(remaining.size(), 1U);
  EXPECT_EQ(remaining.front().ino, kFileIno);
  EXPECT_EQ(used_blocks_since(harness, free_before), 15U);
}

// TU-86-64
TEST(FlusherTest, ReleasesThePackedBlockOnlyTheRefusedFileUsed) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.max_extents = 1;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(wrote_tails_of(harness, kEccBlockSize + 100, std::size_t{63} * 1024));
  const std::uint64_t free_before = harness.committer.free_space().physical.free_blocks();

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_NE(finished.error_if_failed(), nullptr);
  EXPECT_EQ(finished.error_if_failed()->code, ErrorCode::kNoSpace);
  EXPECT_EQ(used_blocks_since(harness, free_before), kLogicalBlocksPerEccBlock);
}

std::optional<Lba> rewrote_a_flushed_tail(Harness& harness, std::uint64_t offset) {
  if (!harness.wrote(0, pattern_of(1000, 0x88))) {
    return std::nullopt;
  }
  if (!succeeded(harness.flusher.finish()) || harness.extents() == nullptr ||
      harness.extents()->empty() || !harness.wrote(offset, pattern_of(10, 0x89))) {
    return std::nullopt;
  }
  return harness.committer.free_space().physical.lba_of(
      harness.extents()->front().location.logical_block_number);
}

void fail_reads_at(WritableVolume& volume, Lba lba) {
  volume.device().add_injection_rule(
      InjectionRule{.opcode = std::uint8_t{0x28},
                    .lba = lba,
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{kSenseKeyMediumError, 0x11, 0x00}});
}

// TU-86-65
TEST(FlusherTest, KeepsTheTailDirtyWhenItsCurrentContentCannotBeRead) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  const std::optional<Lba> first = rewrote_a_flushed_tail(harness, 100);
  ASSERT_TRUE(first.has_value());
  fail_reads_at(volume, *first);

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 10U);
}

// TU-86-66
TEST(FlusherTest, KeepsTheTailDirtyWhenItCannotBeReadToTheEnd) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  const std::optional<Lba> first = rewrote_a_flushed_tail(harness, 0);
  ASSERT_TRUE(first.has_value());
  fail_reads_at(volume, *first);

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), 10U);
}

// TU-86-67
TEST(FlusherTest, KeepsAFilledBlockDirtyWhenThereIsNoSpace) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  while (before->free_space->physical.allocate(1, 0, kEverywhere).has_value()) {
  }
  Harness harness(volume, std::move(*before));
  // 空きの判定を通らないデータ（ジャーナルから戻したもの）として載せる。
  harness.fs.set_space(nullptr);
  ASSERT_TRUE(harness.wrote(0, pattern_of(kEccBlockSize, 0x8A)));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  EXPECT_EQ(harness.dirty.total_bytes(), kEccBlockSize);
}

std::uint32_t free_blocks_in(const FreeSpaceMap& map, std::uint32_t ecc_first) {
  std::uint32_t count = 0;
  for (std::uint32_t block = ecc_first; block < ecc_first + kLogicalBlocksPerEccBlock; ++block) {
    count += is_free(map, block) ? 1U : 0U;
  }
  return count;
}

std::optional<std::uint32_t> first_block_of(const Harness& harness, Ino ino) {
  const Node* node = harness.source.acquire().version()->node(ino);
  const auto* extents =
      node == nullptr ? nullptr : std::get_if<std::vector<FileExtent>>(&node->content());
  if (extents == nullptr || extents->empty()) {
    return std::nullopt;
  }
  return extents->front().location.logical_block_number;
}

// TU-86-68
TEST(FlusherTest, FreesThePackedBlockWhenAllItsTailsMoveOut) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(wrote_both_tails(harness));
  ASSERT_TRUE(succeeded(finished_both(harness)));
  const std::optional<std::uint32_t> packed = first_block_of(harness, kInnerIno);
  ASSERT_TRUE(packed.has_value());
  ASSERT_EQ(*packed % kLogicalBlocksPerEccBlock, 0U);
  ASSERT_TRUE(wrote_tails_of(harness, kEccBlockSize, kEccBlockSize));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(free_blocks_in(harness.committer.free_space().physical, *packed),
            kLogicalBlocksPerEccBlock);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  EXPECT_EQ(free_blocks_in(after->free_space->physical, *packed), kLogicalBlocksPerEccBlock);
}

// TU-86-69
TEST(FlusherTest, FreesTheBlockOfAnUnpackedTailWhenItMovesOut) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.packs_tails = false;
  Harness harness(volume, std::move(*before), config);
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x8B)));
  ASSERT_TRUE(succeeded(harness.flusher.finish()));
  const std::optional<std::uint32_t> previous = first_block_of(harness, kFileIno);
  ASSERT_TRUE(previous.has_value());
  ASSERT_TRUE(harness.wrote(0, pattern_of(kEccBlockSize, 0x8C)));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(free_blocks_in(harness.committer.free_space().physical, *previous),
            kLogicalBlocksPerEccBlock);
}

// TU-86-70
TEST(FlusherTest, RecordsTheTimeOfTheWriteInTheFileEntry) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  ASSERT_TRUE(harness.wrote(0, pattern_of(100, 0x21)));
  const std::optional<FileTime> written = harness.dirty.modified_of(kFileIno);
  ASSERT_TRUE(written.has_value());

  // When
  const Result<void> finished = harness.flusher.finish();
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();

  // Then
  ASSERT_TRUE(after.has_value());
  const Node* file = after->tree.node(kFileIno);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file->attr().times.modify, *written);
  EXPECT_EQ(file->attr().times.access, *written);
  EXPECT_EQ(file->attr().times.attribute, *written);
}

// 書き出しのスレッドが、記録していない編集を 10 秒以内に記録したか。
bool becomes_recorded(TreeWriter& writer) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (std::chrono::steady_clock::now() < deadline) {
    {
      const EditGuard edits = writer.hold_edits();
      if (writer.unrecorded_inos(edits).empty()) {
        return true;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
  }
  return false;
}

// TU-86-71
TEST(FlusherTest, RecordsAnEditWithoutDirtyDataAfterTheFlushInterval) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Harness harness(volume, std::move(*before), config);
  FileEditor editor(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                    harness.fs, harness.statistics, config.max_extents);
  harness.flusher.start();
  AttrChange change;
  change.uid = 4321;

  // When
  const Result<InodeAttr> changed = editor.set_attributes(kFileIno, change);
  ASSERT_NE(changed.value_or_null(), nullptr);
  harness.flusher.on_edited(kFileIno);

  // Then
  EXPECT_TRUE(becomes_recorded(harness.writer));
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(kFileIno)->attr().uid, 4321U);
}

// TU-86-72
TEST(FlusherTest, RecordsAnEditOnFinish) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  FileEditor editor(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                    harness.fs, harness.statistics, Flusher::Config{}.max_extents);
  const Result<void> reserved =
      editor.allocate(kFileIno, FallocateMode::kReserve, 0, kEccBlockSize);
  ASSERT_EQ(reserved.error_if_failed(), nullptr);
  harness.flusher.on_edited(kFileIno);

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const Node* file = after->tree.node(kFileIno);
  ASSERT_NE(file, nullptr);
  EXPECT_EQ(file->attr().size, kEccBlockSize);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&file->content());
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 1U);
  EXPECT_EQ(extents->front().kind, ExtentKind::kNotRecorded);
  EXPECT_FALSE(
      is_free(after->free_space->physical, extents->front().location.logical_block_number));
}

// TU-86-73
TEST(FlusherTest, LeavesTheDiscUnchangedUntilAnEditIsRecorded) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  FileEditor editor(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                    harness.fs, harness.statistics, Flusher::Config{}.max_extents);
  harness.flusher.start();
  AttrChange change;
  change.size = 300;

  // When
  const Result<InodeAttr> changed = editor.set_attributes(kFileIno, change);
  ASSERT_NE(changed.value_or_null(), nullptr);
  harness.flusher.on_edited(kFileIno);

  // Then
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(kFileIno)->attr().size, 0U);
}

// TU-86-74
TEST(FlusherTest, KeepsAnEditUnrecordedWhenRecordingFails) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Harness harness(volume, std::move(*before));
  FileEditor editor(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                    harness.fs, harness.statistics, Flusher::Config{}.max_extents);
  AttrChange change;
  change.uid = 77;
  const Result<InodeAttr> changed = editor.set_attributes(kFileIno, change);
  ASSERT_NE(changed.value_or_null(), nullptr);
  harness.flusher.on_edited(kFileIno);
  volume.device().add_injection_rule(fail_writes(10));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(harness.flusher.has_failed());
  const EditGuard edits = harness.writer.hold_edits();
  EXPECT_FALSE(harness.writer.unrecorded_inos(edits).empty());
}

// TU-86-75
TEST(FlusherTest, RecordsAnEditOlderThanTheDirtyDataAfterTheFlushInterval) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Harness harness(volume, std::move(*before), config);
  FileEditor editor(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                    harness.fs, harness.statistics, config.max_extents);
  harness.flusher.start();
  AttrChange change;
  change.gid = 55;
  const Result<InodeAttr> changed = editor.set_attributes(kInnerIno, change);
  ASSERT_NE(changed.value_or_null(), nullptr);
  harness.flusher.on_edited(kInnerIno);
  std::this_thread::sleep_for(std::chrono::milliseconds{10});

  // When
  notify_written(harness, kFileIno, 0, pattern_of(100, 0x5A));

  // Then
  EXPECT_TRUE(reaches_total(harness.dirty, 0));
  EXPECT_TRUE(becomes_recorded(harness.writer));
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(kInnerIno)->attr().gid, 55U);
  EXPECT_EQ(after->tree.node(kFileIno)->attr().size, 100U);
}

// TU-86-76
TEST(FlusherTest, RecordsAnEditWhenEveryWrittenFileExceedsTheExtentLimit) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> before = prepared(volume);
  ASSERT_TRUE(before.has_value());
  Flusher::Config config;
  config.max_extents = 1;
  Harness harness(volume, std::move(*before), config);
  FileEditor editor(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                    harness.fs, harness.statistics, config.max_extents);
  ASSERT_TRUE(harness.wrote(0, pattern_of(10, 0x5B)));
  ASSERT_TRUE(harness.wrote(std::uint64_t{3} * kEccBlockSize, pattern_of(10, 0x5C)));
  AttrChange change;
  change.uid = 66;
  const Result<InodeAttr> changed = editor.set_attributes(kInnerIno, change);
  ASSERT_NE(changed.value_or_null(), nullptr);
  harness.flusher.on_edited(kInnerIno);

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(kInnerIno)->attr().uid, 66U);
}

// 書き出しの部品と、編集の部品を組み立てたもの。

constexpr Ino kDirIno = fixture::kDirUniqueId + 2;

std::size_t nonzero_count(const std::vector<std::byte>& bytes, std::size_t first) {
  return static_cast<std::size_t>(
      std::count_if(bytes.begin() + static_cast<std::ptrdiff_t>(first), bytes.end(),
                    [](std::byte value) { return value != std::byte{0}; }));
}

std::vector<std::byte> letters_a(std::size_t length) {
  return std::vector<std::byte>(length, std::byte{'A'});
}

// flush_interval 0 で動いている書き出しで、'A' の 2,048 バイトを記録してから、サイズを 100
// にして記録する。
bool shrank_on_disc(Editing& editing) {
  if (!editing.harness->wrote(0, letters_a(kLogicalBlockSize))) {
    return false;
  }
  editing.harness->wake();
  return editing.harness->flushed() && editing.resized(100) && editing.harness->flushed();
}

// TU-86-77
TEST(FlusherTest, DoesNotRecordAGrownSizeBeforeItsZeros) {
  // Given
  Editing editing(four_files_at_once(), 3);
  editing.harness->flusher.start();
  ASSERT_TRUE(filled_and_settled(editing, kFileIno, 0));
  ASSERT_TRUE(editing.resized(100));
  ASSERT_TRUE(settles(editing, std::chrono::milliseconds{300}, std::chrono::milliseconds{5000}));
  ASSERT_EQ(editing.attr_on_disc().size, 100U);
  StageHold hold(*editing.harness);
  ASSERT_TRUE(wrote_four(editing, kInnerIno));
  ASSERT_TRUE(editing.resized(kLogicalBlockSize));
  editing.harness->flusher.on_written(DirtyLayer::WriteEffect{.starts_dirty = true});

  // When
  hold.until_data_stage();
  hold.until_record_stage();
  hold.until_next_stage();

  // Then
  EXPECT_EQ(editing.attr_on_disc().size, 100U);
  EXPECT_EQ(dirty_bytes_of(editing, kInnerIno), 0U);
  EXPECT_NE(dirty_bytes_of(editing, kFileIno), 0U);
}

// TU-86-78
TEST(FlusherTest, RecordsATruncationOnFinish) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x32)));
  ASSERT_TRUE(editing.finished());
  ASSERT_TRUE(editing.resized(0));

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  EXPECT_EQ(editing.attr_on_disc().size, 0U);
}

// TU-86-79
TEST(FlusherTest, RecordsAModeOnFinish) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.made_mode(kFileIno, 0640));

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  EXPECT_EQ(editing.attr_on_disc().mode & 0777U, 0640U);
}

// TU-86-80
TEST(FlusherTest, RecordsTheModeOfADirectoryOnFinish) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.made_mode(kDirIno, 0710));

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  EXPECT_EQ(editing.attr_on_disc(kDirIno).mode & 0777U, 0710U);
}

// TU-86-81
TEST(FlusherTest, EditsWhileARoundWaitsForItsTurn) {
  // Given
  Editing editing(fixture::eager());
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x33)));
  std::future<bool> edited;
  std::future_status status = std::future_status::timeout;

  // When
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    editing.harness->wake();
    hold.until_data_stage();
    edited = std::async(std::launch::async, &Editing::made_mode, &editing, kFileIno, 0640U);
    status = edited.wait_for(std::chrono::seconds{10});
  }

  // Then
  EXPECT_EQ(status, std::future_status::ready);
  EXPECT_TRUE(edited.get());
  EXPECT_TRUE(editing.harness->flushed());
}

// TU-86-83
TEST(FlusherTest, KeepsATruncationMadeWhileTheDataIsWritten) {
  // Given
  Editing editing(fixture::eager());
  const std::vector<std::byte> data = pattern_of(kEccBlockSize, 0x35);
  ASSERT_TRUE(editing.harness->wrote(0, data));

  // When
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    editing.harness->wake();
    hold.until_data_stage();
    ASSERT_TRUE(editing.resized(100));
  }
  const bool is_flushed = editing.harness->flushed();

  // Then
  ASSERT_TRUE(is_flushed);
  EXPECT_FALSE(editing.harness->flusher.has_failed());
  EXPECT_EQ(editing.content_on_disc(kEccBlockSize),
            std::vector<std::byte>(data.begin(), data.begin() + 100));
}

// TU-86-84
TEST(FlusherTest, WritesTheZerosOfAGrowthMadeWhileTheDataIsWritten) {
  // Given
  Editing editing(fixture::eager());
  constexpr std::uint64_t kFarOffset = std::uint64_t{1} << 20U;
  editing.harness->flusher.start();
  ASSERT_TRUE(shrank_on_disc(editing));

  // When
  {
    StageHold hold(*editing.harness);
    ASSERT_TRUE(editing.harness->wrote(kFarOffset, pattern_of(10, 0x36)));
    editing.harness->wake();
    hold.until_data_stage();
    ASSERT_TRUE(editing.resized(1'200'000));
  }
  const bool is_flushed = editing.harness->flushed();

  // Then
  ASSERT_TRUE(is_flushed);
  EXPECT_EQ(editing.attr_on_disc().size, 1'200'000U);
  EXPECT_EQ(nonzero_count(editing.content_on_disc(kLogicalBlockSize), 100), 0U);
}

// TU-86-85
TEST(FlusherTest, RecordsAModeChangedDuringTheRecording) {
  // Given
  Editing editing(fixture::eager());
  const std::vector<std::byte> data = pattern_of(kEccBlockSize, 0x37);
  ASSERT_TRUE(editing.harness->wrote(0, data));
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    editing.harness->wake();
    hold.until_record_stage();
    ASSERT_TRUE(editing.made_mode(kFileIno, 0640));
  }

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  EXPECT_EQ(editing.attr_on_disc().mode & 0777U, 0640U);
  EXPECT_EQ(editing.content_on_disc(kEccBlockSize), data);
}

// TU-86-86
TEST(FlusherTest, KeepsTheBytesRewrittenDuringTheRecording) {
  // Given
  Editing editing(fixture::eager());
  const std::vector<std::byte> data = pattern_of(kEccBlockSize, 0x38);
  ASSERT_TRUE(editing.harness->wrote(0, data));
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    editing.harness->wake();
    hold.until_record_stage();
    ASSERT_TRUE(editing.resized(0));
    ASSERT_TRUE(editing.harness->wrote(0, data));
  }

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  EXPECT_EQ(editing.content_on_disc(kEccBlockSize), data);
}

// TU-86-87
TEST(FlusherTest, ReleasesAReservationDroppedDuringTheRecording) {
  // Given
  Editing editing(fixture::eager());
  const std::uint64_t free_before = editing.free_blocks();
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x39)));
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    editing.harness->wake();
    hold.until_record_stage();
    ASSERT_TRUE(editing.allocated(FallocateMode::kReserve, kEccBlockSize, kEccBlockSize));
    ASSERT_TRUE(editing.resized(0));
  }

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  EXPECT_EQ(editing.free_blocks(), free_before);
}

// TU-86-89
TEST(FlusherTest, WritesIntoAReservationWithoutFreeSpace) {
  // Given
  Editing editing;
  std::uint64_t ecc_blocks = editing.harness->committer.free_space().physical.free_ecc_blocks();
  while (ecc_blocks > 0 &&
         !editing.allocated(FallocateMode::kReserve, 0, ecc_blocks * kEccBlockSize)) {
    --ecc_blocks;
  }
  ASSERT_GT(ecc_blocks, 0U);
  const std::uint32_t reserved = editing.harness->extents()->front().location.logical_block_number;
  const std::vector<std::byte> data = pattern_of(kEccBlockSize, 0x3B);
  ASSERT_TRUE(editing.harness->wrote(0, data));

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  const FileExtent written = editing.harness->extents()->front();
  EXPECT_EQ(written.kind, ExtentKind::kRecorded);
  EXPECT_EQ(written.location.logical_block_number, reserved);
  EXPECT_EQ(editing.content_on_disc(kEccBlockSize), data);
}

// TU-86-90
TEST(FlusherTest, WritesATailIntoItsReservation) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.allocated(FallocateMode::kReserveKeepSize, 0, kEccBlockSize));
  const std::uint32_t reserved = editing.harness->extents()->front().location.logical_block_number;
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x3C)));

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  const std::vector<FileExtent>& extents = *editing.harness->extents();
  ASSERT_EQ(extents.size(), 2U);
  EXPECT_EQ(extents[0].location.logical_block_number, reserved);
  EXPECT_EQ(extents[1].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(extents[1].length, std::uint64_t{31} * kLogicalBlockSize);
}

// TU-86-91
TEST(FlusherTest, KeepsAReservationWhenWritingIntoItFails) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.allocated(FallocateMode::kReserve, 0, kEccBlockSize));
  ASSERT_TRUE(editing.finished());
  const std::uint32_t reserved = editing.harness->extents()->front().location.logical_block_number;
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x3D)));
  editing.volume.device().add_injection_rule(fail_writes(10));

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_FALSE(is_finished);
  EXPECT_FALSE(is_free(editing.harness->committer.free_space().physical, reserved));
}

// TU-86-92
TEST(FlusherTest, RecordsEveryEditOverSeveralRecordings) {
  // Given
  constexpr std::uint32_t kFiles = 300;
  Editing editing(Flusher::Config{}, kFiles);
  for (std::uint32_t index = 0; index < kFiles; ++index) {
    ASSERT_TRUE(editing.made_mode(fixture::kNextUniqueId + index + 2, 0600));
  }

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  std::uint32_t recorded = 0;
  for (std::uint32_t index = 0; index < kFiles; ++index) {
    if ((after->tree.node(fixture::kNextUniqueId + index + 2)->attr().mode & 0777U) == 0600U) {
      ++recorded;
    }
  }
  EXPECT_EQ(recorded, kFiles);
}

// TU-86-94
TEST(FlusherTest, WritesTheNewerDataOfAFileWhoseEditReachedTheInterval) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  editing.harness->flusher.start();
  ASSERT_TRUE(editing.made_mode(kFileIno, 0640));
  std::this_thread::sleep_for(std::chrono::milliseconds{600});
  notify_written(*editing.harness, kFileIno, 0, pattern_of(100, 0x3E));

  // When
  const bool is_recorded = becomes_recorded(editing.harness->writer);

  // Then
  EXPECT_TRUE(is_recorded);
  const InodeAttr attr = editing.attr_on_disc();
  EXPECT_EQ(attr.mode & 0777U, 0640U);
  EXPECT_EQ(attr.size, 100U);
}

// TU-86-97
TEST(FlusherTest, CountsTheEccBlocksWrittenIntoAReservation) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.allocated(FallocateMode::kReserve, 0, kEccBlockSize));
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x41)));

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  EXPECT_EQ(editing.harness->statistics.snapshot().flushed_ecc_blocks, 1U);
}

// TU-86-98
TEST(FlusherTest, KeepsATruncationOfAPackedTailMadeWhileTheDataIsWritten) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x42)));
  const Result<FileSystem::WriteOutcome> inner =
      editing.harness->fs.write_file(kInnerIno, 0, pattern_of(200, 0x43));
  ASSERT_NE(inner.value_or_null(), nullptr);
  std::future<bool> finished;

  // When
  {
    StageHold hold(*editing.harness);
    finished = std::async(std::launch::async, &Editing::finished, &editing);
    hold.until_data_stage();
    ASSERT_TRUE(editing.resized(10));
  }

  // Then
  EXPECT_TRUE(finished.get());
  EXPECT_EQ(editing.attr_on_disc().size, 10U);
  EXPECT_EQ(editing.attr_on_disc(kInnerIno).size, 200U);
}

// file のサイズを、応答を待ちながら 1 バイトずつ伸ばし続ける。
class SteadyResizer {
 public:
  explicit SteadyResizer(Editing& editing)
      : editing_(editing),
        thread_(&SteadyResizer::run, this,
                std::max<std::uint64_t>(
                    editing.attr_now().size,
                    editing.harness->dirty.end_of(kFileIno, editing.harness->source).end)) {}
  SteadyResizer(const SteadyResizer&) = delete;
  SteadyResizer& operator=(const SteadyResizer&) = delete;
  SteadyResizer(SteadyResizer&&) = delete;
  SteadyResizer& operator=(SteadyResizer&&) = delete;
  ~SteadyResizer() {
    is_stopped_ = true;
    thread_.join();
  }

 private:
  void run(std::uint64_t size) {
    while (!is_stopped_) {
      ReplyProbe probe;
      ++size;
      static_cast<void>(editing_.resized(size));
      editing_.harness->flusher.reply_to_edit(kFileIno, probe.make());
      static_cast<void>(probe.wait_for(fixture::kReplyTimeout));
    }
  }

  Editing& editing_;
  std::atomic<bool> is_stopped_{false};
  std::thread thread_;
};

// 書き出しの範囲を編集で捨てさせて、次のラウンドがデータを書く段の Turn を待つ所まで進める。
void drop_the_first_round(Editing& editing, StageHold& hold) {
  editing.harness->wake();
  hold.until_data_stage();
  ASSERT_TRUE(editing.resized(100));
  hold.until_record_stage();
}

// TU-86-102
TEST(FlusherTest, WritesAFileEditedContinuouslyAfterTheFlushInterval) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  editing.harness->flusher.start();
  notify_written(*editing.harness, kFileIno, 0,
                 pattern_of((std::size_t{4} * kEccBlockSize) - 1, 0x62));
  std::uint64_t rounds = 0;

  // When
  {
    const SteadyResizer resizer(editing);
    const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
    while (rounds == 0 && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds{10});
      rounds = editing.harness->statistics.snapshot().flush_rounds;
    }
  }

  // Then
  EXPECT_GT(rounds, 0U);
}

// TU-86-103
TEST(FlusherTest, RepliesToAnEditOnTheCallingThread) {
  // Given
  Editing editing;
  ReplyProbe probe;
  ASSERT_TRUE(editing.resized(100));

  // When
  editing.harness->flusher.reply_to_edit(kFileIno, probe.make());

  // Then
  ASSERT_EQ(probe.count(), 1U);
}

// TU-86-104
TEST(FlusherTest, RepliesToAHeldEditWhenNoRoundFollows) {
  // Given
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Editing editing(config);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x63)));
  ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));
  ReplyProbe probe;
  std::size_t replies_before_the_record = 1;

  // When
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    hold.until_data_stage();
    ASSERT_TRUE(editing.resized(100));
    hold.until_record_stage();
    editing.harness->flusher.reply_to_edit(kFileIno, probe.make());
    replies_before_the_record = probe.count();
  }

  // Then
  EXPECT_EQ(replies_before_the_record, 0U);
  const bool is_replied = probe.wait_for(fixture::kReplyTimeout);
  ASSERT_TRUE(is_replied);
  EXPECT_EQ(editing.harness->dirty.total_bytes(), 100U);
}

// TU-86-105
TEST(FlusherTest, RepliesToAHeldEditAfterAFailedRound) {
  // Given
  Editing editing(fixture::eager());
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x64)));
  ReplyProbe probe;
  std::size_t replies_before_the_failure = 1;

  // When
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    drop_the_first_round(editing, hold);
    editing.harness->flusher.reply_to_edit(kFileIno, probe.make());
    replies_before_the_failure = probe.count();
    editing.volume.device().add_injection_rule(fail_writes(1000));
  }

  // Then
  EXPECT_EQ(replies_before_the_failure, 0U);
  const bool is_replied = probe.wait_for(fixture::kReplyTimeout);
  ASSERT_TRUE(is_replied);
  EXPECT_TRUE(editing.harness->flusher.has_failed());
}

// TU-86-106
TEST(FlusherTest, WaitsTheIntervalForAnEditMadeDuringTheRecording) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  std::chrono::steady_clock::time_point selected;
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));
    // dirty が無いので、最初の Turn が記録する段になる。
    hold.until_data_stage();
    selected = std::chrono::steady_clock::now();
    ASSERT_TRUE(editing.made_mode(kDirIno, 0700));
  }

  // When
  const bool is_recorded = becomes_recorded(editing.harness->writer);
  const auto elapsed = std::chrono::steady_clock::now() - selected;

  // Then
  EXPECT_TRUE(is_recorded);
  EXPECT_GE(elapsed, std::chrono::milliseconds{500});
}

// TU-86-107
TEST(FlusherTest, RecordsEveryEditOnFinishWhenAFileExceedsTheExtentLimit) {
  // Given
  Flusher::Config config;
  config.max_extents = 1;
  Editing editing(config, 3);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(10, 0x65)));
  ASSERT_TRUE(editing.harness->wrote(std::uint64_t{3} * kEccBlockSize, pattern_of(10, 0x66)));
  const std::array<Ino, 5> edited{kInnerIno, kDirIno, extra_ino(0), extra_ino(1), extra_ino(2)};
  for (const Ino ino : edited) {
    ASSERT_TRUE(editing.made_mode(ino, 0700));
  }

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_FALSE(is_finished);
  for (const Ino ino : edited) {
    EXPECT_EQ(editing.attr_on_disc(ino).mode & 0777U, 0700U);
  }
}

// TU-86-108
TEST(FlusherTest, DiscardsAHeldEditOnFinish) {
  // Given
  Editing editing(fixture::eager());
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x67)));
  ReplyProbe probe;
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    drop_the_first_round(editing, hold);
    editing.harness->flusher.reply_to_edit(kFileIno, probe.make());
    editing.harness->flusher.close_replies();
  }

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  EXPECT_EQ(probe.count(), 0U);
}

// TU-86-109
TEST(FlusherTest, RepliesToAnEditOfAnotherFileWhileAnEditIsHeld) {
  // Given
  Editing editing(fixture::eager());
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x68)));
  ReplyProbe held;
  ReplyProbe other;
  std::size_t held_replies = 1;
  std::size_t other_replies = 0;

  // When
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    drop_the_first_round(editing, hold);
    editing.harness->flusher.reply_to_edit(kFileIno, held.make());
    editing.harness->flusher.reply_to_edit(kInnerIno, other.make());
    held_replies = held.count();
    other_replies = other.count();
  }

  // Then
  EXPECT_EQ(held_replies, 0U);
  EXPECT_EQ(other_replies, 1U);
  EXPECT_TRUE(held.wait_for(fixture::kReplyTimeout));
  EXPECT_TRUE(editing.harness->flushed());
}

// TU-86-110
TEST(FlusherTest, WritesTheOtherFilesOnFinishWhenAFileExceedsTheExtentLimit) {
  // Given
  Flusher::Config config;
  config.max_extents = 1;
  Editing editing(config, 3);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(10, 0x69)));
  ASSERT_TRUE(editing.harness->wrote(std::uint64_t{3} * kEccBlockSize, pattern_of(10, 0x6A)));
  const std::array<Ino, 4> written{kInnerIno, extra_ino(0), extra_ino(1), extra_ino(2)};
  for (const Ino ino : written) {
    ASSERT_TRUE(succeeded(editing.harness->fs.write_file(ino, 0, pattern_of(100, 0x6B))));
  }

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_FALSE(is_finished);
  for (const Ino ino : written) {
    EXPECT_EQ(editing.attr_on_disc(ino).size, 100U);
  }
}

// TU-86-111
TEST(FlusherTest, RewritesADroppedFileInARoundForAnotherFile) {
  // Given
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Editing editing(fixture::eager(config));
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x6C)));
  ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));

  // When
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    hold.until_data_stage();
    ASSERT_TRUE(editing.resized(100));
    hold.until_record_stage();
    notify_written(*editing.harness, kInnerIno, 0, pattern_of(100, 0x6D));
  }
  const bool is_flushed = editing.harness->flushed();

  // Then
  ASSERT_TRUE(is_flushed);
  EXPECT_FALSE(editing.harness->flusher.has_failed());
  EXPECT_EQ(editing.harness->dirty.total_bytes(), 0U);
}

// TU-86-112
TEST(FlusherTest, DoesNotCountARoundThatRefusedAFileAsASuccess) {
  // Given
  Flusher::Config config;
  config.max_extents = 1;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(10, 0x6E)));
  ASSERT_TRUE(editing.harness->wrote(std::uint64_t{3} * kEccBlockSize, pattern_of(10, 0x6F)));
  notify_written(*editing.harness, kInnerIno, 0, pattern_of(100, 0x70));

  // When
  editing.harness->flusher.start();

  // Then
  EXPECT_TRUE(reaches_total(editing.harness->dirty, 20));
  EXPECT_TRUE(editing.harness->flusher.has_failed());
  EXPECT_EQ(editing.harness->statistics.snapshot().flush_rounds, 0U);
}

// TU-86-113
TEST(FlusherTest, WaitsTheIntervalForADirtyFileEditedDuringTheRound) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  std::chrono::steady_clock::time_point edited;
  {
    StageHold hold(*editing.harness);
    ASSERT_TRUE(editing.harness->wrote(0, pattern_of(10, 0x71)));
    ASSERT_TRUE(editing.made_mode(kFileIno, 0600));
    editing.harness->flusher.start();
    hold.until_data_stage();
    edited = std::chrono::steady_clock::now();
    ASSERT_TRUE(editing.wrote_inner());
    ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));
  }

  // When
  const bool is_recorded = becomes_recorded(editing.harness->writer);
  const auto elapsed = std::chrono::steady_clock::now() - edited;

  // Then
  EXPECT_TRUE(is_recorded);
  EXPECT_GE(elapsed, std::chrono::milliseconds{1000});
}

// TU-86-114
TEST(FlusherTest, WaitsTheIntervalForAnEditedFileWrittenDuringTheRound) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  std::chrono::steady_clock::time_point edited;
  {
    StageHold hold(*editing.harness);
    ASSERT_TRUE(editing.harness->wrote(0, pattern_of(10, 0x71)));
    ASSERT_TRUE(editing.made_mode(kFileIno, 0600));
    std::this_thread::sleep_for(std::chrono::milliseconds{700});
    edited = std::chrono::steady_clock::now();
    ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));
    editing.harness->flusher.start();
    hold.until_data_stage();
    ASSERT_TRUE(editing.wrote_inner());
  }

  // When
  const bool is_recorded = becomes_recorded(editing.harness->writer);
  const auto elapsed = std::chrono::steady_clock::now() - edited;

  // Then
  EXPECT_TRUE(is_recorded);
  EXPECT_GE(elapsed, std::chrono::milliseconds{1000});
}

// TU-86-115
TEST(FlusherTest, RecordsTheOldestEditFirst) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  config.max_files_per_round = 4;
  Editing editing(config, 3);
  TreeWriter& writer = editing.harness->writer;
  const std::array<Ino, 4> older{kInnerIno, extra_ino(0), extra_ino(1), extra_ino(2)};
  for (const Ino ino : older) {
    ASSERT_TRUE(editing.made_mode(ino, 0600));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds{700});
  ASSERT_TRUE(editing.made_mode(kDirIno, 0600));

  // When
  editing.harness->flusher.start();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  bool is_older_recorded = false;
  bool is_newer_recorded = false;
  while (!is_older_recorded && std::chrono::steady_clock::now() < deadline) {
    {
      const EditGuard edits = writer.hold_edits();
      is_older_recorded = std::ranges::none_of(
          older, [&writer, &edits](Ino ino) { return writer.is_unrecorded(edits, ino); });
      is_newer_recorded = !writer.is_unrecorded(edits, kDirIno);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
  }

  // Then
  EXPECT_TRUE(is_older_recorded);
  EXPECT_FALSE(is_newer_recorded);
}

// TU-86-116
TEST(FlusherTest, WaitsTheIntervalForAnEditMadeToTheFileBeingRecorded) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  std::chrono::steady_clock::time_point selected;
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));
    // dirty が無いので、最初の Turn が記録する段になる。
    hold.until_data_stage();
    selected = std::chrono::steady_clock::now();
    ASSERT_TRUE(editing.made_mode(kInnerIno, 0640));
  }

  // When
  const bool is_recorded = becomes_recorded(editing.harness->writer);
  const auto elapsed = std::chrono::steady_clock::now() - selected;

  // Then
  EXPECT_TRUE(is_recorded);
  EXPECT_GE(elapsed, std::chrono::milliseconds{500});
}

// TU-86-117
TEST(FlusherTest, RecordsAnOverdueEditWhileWrittenFilesFillTheRounds) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  config.max_files_per_round = 4;
  Editing editing(config, 4);
  TreeWriter& writer = editing.harness->writer;
  ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));
  editing.harness->flusher.start();
  const std::array<Ino, 5> written{kFileIno, extra_ino(0), extra_ino(1), extra_ino(2),
                                   extra_ino(3)};

  // When
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  bool is_recorded = false;
  for (std::uint32_t round = 0; !is_recorded && std::chrono::steady_clock::now() < deadline;
       ++round) {
    for (const Ino ino : written) {
      ASSERT_TRUE(succeeded(editing.harness->fs.write_file(ino, 0, pattern_of(10, 0x73))));
    }
    ASSERT_TRUE(editing.made_mode(kFileIno, 0600 + (round % 8)));
    const EditGuard edits = writer.hold_edits();
    is_recorded = !writer.is_unrecorded(edits, kInnerIno);
  }

  // Then
  EXPECT_TRUE(is_recorded);
}

// TU-86-118
TEST(FlusherTest, RecordsARecentEditOfAWrittenFileTogether) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{2};
  Editing editing(config);
  ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));
  std::this_thread::sleep_for(std::chrono::milliseconds{1700});
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(10, 0x74)));
  ASSERT_TRUE(editing.made_mode(kFileIno, 0600));

  // When
  const auto started = std::chrono::steady_clock::now();
  editing.harness->flusher.start();
  const bool is_recorded = becomes_recorded(editing.harness->writer);
  const auto elapsed = std::chrono::steady_clock::now() - started;

  // Then
  EXPECT_TRUE(is_recorded);
  EXPECT_LT(elapsed, std::chrono::milliseconds{1500});
}

// TU-86-119
TEST(FlusherTest, RecordsAnOverdueEditWhileTheDirtyLimitFillsTheRounds) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  config.dirty_limit = 1;
  config.max_files_per_round = 4;
  Editing editing(config, 4);
  TreeWriter& writer = editing.harness->writer;
  ASSERT_TRUE(editing.made_mode(kInnerIno, 0600));
  editing.harness->flusher.start();
  const std::array<Ino, 5> written{kFileIno, extra_ino(0), extra_ino(1), extra_ino(2),
                                   extra_ino(3)};

  // When
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  bool is_recorded = false;
  for (std::uint32_t round = 0; !is_recorded && std::chrono::steady_clock::now() < deadline;
       ++round) {
    for (const Ino ino : written) {
      const Result<FileSystem::WriteOutcome> outcome =
          editing.harness->fs.write_file(ino, 0, pattern_of(10, static_cast<std::uint8_t>(round)));
      ASSERT_NE(outcome.value_or_null(), nullptr);
      editing.harness->flusher.on_written(outcome.value_or_null()->effect);
    }
    const EditGuard edits = writer.hold_edits();
    is_recorded = !writer.is_unrecorded(edits, kInnerIno);
  }

  // Then
  EXPECT_TRUE(is_recorded);
}

// TU-86-120
TEST(FlusherTest, RewritesADroppedFileBeforeRecordingEveryOverdueEdit) {
  // Given
  constexpr std::uint32_t kEditedFiles = 120;
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  config.dirty_limit = kEccBlockSize;
  config.max_files_per_round = 4;
  Editing editing(config, kEditedFiles);
  for (std::uint32_t index = 0; index < kEditedFiles; ++index) {
    ASSERT_TRUE(editing.made_mode(fixture::kNextUniqueId + index + 2, 0600));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds{1100});
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x74)));
  ReplyProbe probe;

  // When
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    hold.until_data_stage();
    ASSERT_TRUE(editing.resized(100));
    hold.until_record_stage();
    editing.harness->flusher.reply_to_edit(kFileIno, probe.make());
  }
  const bool is_replied = probe.wait_for(fixture::kReplyTimeout);
  std::size_t unrecorded = 0;
  {
    const EditGuard edits = editing.harness->writer.hold_edits();
    unrecorded = editing.harness->writer.unrecorded_inos(edits).size();
  }

  // Then
  EXPECT_TRUE(is_replied);
  EXPECT_GT(unrecorded, std::size_t{kEditedFiles} / 2);
}

constexpr NewOwner kOwner{.mode = 0644, .uid = 1000, .gid = 100};

// 作ってすぐ閉じたファイルの inode 番号。
Ino created(Editing& editing, Ino parent, std::string_view name) {
  const Result<InodeAttr> made = editing.names.create(parent, name, kOwner);
  const InodeAttr* attr = made.value_or_null();
  if (attr == nullptr) {
    return 0;
  }
  static_cast<void>(editing.names.release(attr->ino));
  editing.harness->flusher.on_edited(parent);
  return attr->ino;
}

std::size_t unrecorded_count(Editing& editing, std::span<const Ino> inos) {
  const EditGuard edits = editing.harness->writer.hold_edits();
  return static_cast<std::size_t>(std::ranges::count_if(inos, [&editing, &edits](Ino ino) {
    return editing.harness->writer.is_unrecorded(edits, ino);
  }));
}

// 読み直した木で、どの名前も読める File Entry を指すか。
bool is_consistent(const MountedVolume& mounted) {
  if (mounted.failures != 0) {
    return false;
  }
  return std::ranges::all_of(mounted.tree.root()->children(), [&mounted](const DirEntry& entry) {
    return mounted.tree.node(entry.ino) != nullptr;
  });
}

std::size_t created_names(const MetadataTree& tree) {
  return static_cast<std::size_t>(std::ranges::count_if(
      tree.root()->children(), [](const DirEntry& entry) { return entry.name.starts_with("n"); }));
}

// TU-86-121
TEST(FlusherTest, TreatsAFileLimitBelowFourAsFour) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 1;
  Editing editing(fixture::eager(config), 3);
  const std::array<Ino, 5> edited{kFileIno, kInnerIno, extra_ino(0), extra_ino(1), extra_ino(2)};
  for (const Ino ino : edited) {
    ASSERT_TRUE(editing.made_mode(ino, 0640));
  }
  std::size_t left = 0;

  // When
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    hold.until_data_stage();
    hold.until_next_stage();
    left = unrecorded_count(editing, edited);
  }

  // Then
  EXPECT_EQ(left, 1U);
  EXPECT_TRUE(editing.harness->flushed());
}

// flush_interval 0 の書き出しを起こし、最初のラウンドを記録させて、次のラウンドがあればその
// 記録の前に読み直す。呼ぶ側は、最初のラウンドがデータを書かない状態にする。
std::optional<MountedVolume> after_the_first_interval_round(Editing& editing) {
  std::optional<MountedVolume> mounted;
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    // 最初の記録の後ろに Turn を取るので、次のラウンドは記録できない。
    hold.pass_stage();
    mounted = editing.volume.mount();
  }
  return mounted;
}

// finish() で書き出しを起こし、最初のラウンドを記録させて、次のラウンドの記録の前（次のラウンド
// が無ければ finish() の後）に読み直す。どのテストも最初のラウンドはデータを書かず、書き出しが
// 最初に取る Turn は記録する段のものである。
std::optional<MountedVolume> after_the_first_round(Editing& editing) {
  std::optional<MountedVolume> mounted;
  std::future<Result<void>> finished;
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    finished = std::async(std::launch::async, &Editing::finish_result, &editing);
    hold.pass_stage();
    while (editing.harness->order.active() < 2U &&
           finished.wait_for(std::chrono::milliseconds{1}) != std::future_status::ready) {
    }
    mounted = editing.volume.mount();
  }
  static_cast<void>(finished.wait_for(fixture::kReplyTimeout));
  return mounted;
}

// TU-86-122
TEST(FlusherTest, LeavesAConsistentTreeAfterEachRoundOfCreations) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 4;
  Editing editing(fixture::eager(config));
  for (int index = 0; index < 10; ++index) {
    ASSERT_NE(created(editing, kRootIno, "n" + std::to_string(index)), 0U);
  }

  // When
  const std::optional<MountedVolume> after = after_the_first_interval_round(editing);

  // Then
  ASSERT_TRUE(after.has_value());
  EXPECT_TRUE(is_consistent(*after));
  EXPECT_GE(created_names(after->tree), 1U);
  EXPECT_LE(created_names(after->tree), 9U);
}

constexpr std::uint32_t kManyFiles = 1000;

// TU-86-289
TEST(FlusherTest, RecordsManyCreationsInOneRound) {
  // Given
  Editing editing(fixture::eager());
  for (std::uint32_t index = 0; index < kManyFiles; ++index) {
    ASSERT_NE(created(editing, kRootIno, "n" + std::to_string(index)), 0U);
  }

  // When
  const std::optional<MountedVolume> after = after_the_first_interval_round(editing);

  // Then
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(created_names(after->tree), kManyFiles);
}

// TU-86-290
TEST(FlusherTest, RecordsManyCreationsInOneRoundOnAWriteOnceDisc) {
  // Given
  fixture::BdrVolume volume;
  const std::unique_ptr<fixture::BdrHarness> harness =
      fixture::BdrHarness::make(volume, fixture::eager());
  ASSERT_NE(harness, nullptr);
  NamespaceEditor names(harness->source, harness->dirty, harness->writer, harness->space,
                        harness->fs);
  for (std::uint32_t index = 0; index < kManyFiles; ++index) {
    ASSERT_TRUE(succeeded(names.make_file(kRootIno, "n" + std::to_string(index), kOwner)));
  }
  harness->flusher.on_edited(kRootIno);

  // When
  std::optional<fixture::Mounted> after;
  {
    StageHold hold(harness->order);
    harness->flusher.start();
    hold.pass_stage();
    after = volume.mount();
  }

  // Then
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(created_names(after->tree), kManyFiles);
}

// Metadata Partition の空きが 1 つおきの ECC ブロックだけのボリュームに、ファイルを作る
struct ScatteredEditing {
  explicit ScatteredEditing(std::optional<std::uint32_t> free_ecc_blocks = std::nullopt,
                            std::uint32_t files = kManyFiles, const std::string& prefix = "n")
      : volume(fixture::kRoomyDiscBlocks) {
    std::optional<MountedVolume> mounted = fixture::mount_scattered(volume, 120);
    if (!mounted.has_value() || !mounted->free_space.has_value()) {
      return;
    }
    if (free_ecc_blocks.has_value()) {
      FreeSpaceMap& physical = mounted->free_space->physical;
      physical.mark_used(0, physical.block_count());
      physical.release(fixture::kMetadataExtentBlock * 2,
                       *free_ecc_blocks * kLogicalBlocksPerEccBlock);
    }
    old_blocks = mounted->free_space->metadata.block_count();
    harness = std::make_unique<Harness>(volume, std::move(*mounted), fixture::eager());
    NamespaceEditor names(harness->source, harness->dirty, harness->writer, harness->space,
                          harness->fs);
    for (std::uint32_t index = 0; index < files; ++index) {
      if (!succeeded(names.make_file(kRootIno, prefix + std::to_string(index), kOwner))) {
        return;
      }
    }
    is_ready = true;
  }

  [[nodiscard]] std::uint32_t metadata_blocks() const {
    return harness->committer.free_space().metadata.block_count();
  }

  WritableVolume volume;
  std::unique_ptr<Harness> harness;
  std::uint32_t old_blocks = 0;
  bool is_ready = false;
};

// TU-86-291
TEST(FlusherTest, ExtendsTheMetadataFileWhenTheFreeEccBlocksAreApart) {
  // Given
  const ScatteredEditing editing;
  ASSERT_TRUE(editing.is_ready);

  // When
  editing.harness->flusher.on_edited(kRootIno);
  editing.harness->flusher.start();
  ASSERT_TRUE(editing.harness->flushed());

  // Then
  EXPECT_GT(editing.metadata_blocks(), editing.old_blocks);
}

// TU-86-292
TEST(FlusherTest, ExtendsTheMetadataFileAtUnmountWhenTheFreeEccBlocksAreApart) {
  // Given
  const ScatteredEditing editing;
  ASSERT_TRUE(editing.is_ready);

  // When
  ASSERT_TRUE(succeeded(editing.harness->flusher.finish()));

  // Then
  EXPECT_GT(editing.metadata_blocks(), editing.old_blocks);
}

// TU-86-293
TEST(FlusherTest, KeepsTheMetadataFileWhenLittleSpaceIsUsable) {
  // Given
  const ScatteredEditing editing(4000);
  ASSERT_TRUE(editing.is_ready);

  // When
  ASSERT_TRUE(succeeded(editing.harness->flusher.finish()));

  // Then
  EXPECT_EQ(editing.metadata_blocks(), editing.old_blocks);
}

// TU-86-294
TEST(FlusherTest, KeepsTheMetadataFileAtUnmountAfterAFewEditsInALargeDirectory) {
  // Given
  constexpr std::uint32_t kEntries = 2000;
  const std::string prefix(240, 'x');
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  std::optional<MountedVolume> mounted = fixture::mount_scattered(volume, 120);
  ASSERT_TRUE(mounted.has_value());
  {
    Harness filling(volume, std::move(*mounted), fixture::eager());
    NamespaceEditor names(filling.source, filling.dirty, filling.writer, filling.space, filling.fs);
    for (std::uint32_t index = 0; index < kEntries; ++index) {
      ASSERT_TRUE(
          succeeded(names.make_file(kRootIno, prefix + std::to_string(10000 + index), kOwner)));
    }
    ASSERT_TRUE(succeeded(filling.flusher.finish()));
  }
  mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  fixture::leave_scattered(mounted->free_space->metadata, 60, 0);
  const std::uint32_t old_blocks = mounted->free_space->metadata.block_count();
  Harness harness(volume, std::move(*mounted), fixture::eager());
  NamespaceEditor names(harness.source, harness.dirty, harness.writer, harness.space, harness.fs);

  // When
  ASSERT_TRUE(succeeded(names.unlink(kRootIno, prefix + "10000")));
  ASSERT_TRUE(succeeded(harness.flusher.finish()));

  // Then
  EXPECT_EQ(harness.committer.free_space().metadata.block_count(), old_blocks);
}

// TU-86-295
TEST(FlusherTest, CountsTheDirectoryContentAtUnmount) {
  // Given
  const ScatteredEditing editing(std::nullopt, 250, std::string(200, 'x'));
  ASSERT_TRUE(editing.is_ready);

  // When
  ASSERT_TRUE(succeeded(editing.harness->flusher.finish()));

  // Then
  EXPECT_GT(editing.metadata_blocks(), editing.old_blocks);
}

// TU-86-123
TEST(FlusherTest, RecordsEveryCreationOnFinish) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 4;
  Editing editing(fixture::eager(config));
  for (int index = 0; index < 10; ++index) {
    ASSERT_NE(created(editing, kRootIno, "n" + std::to_string(index)), 0U);
  }

  // When
  ASSERT_TRUE(editing.finished());

  // Then
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(created_names(after->tree), 10U);
}

// TU-86-124
TEST(FlusherTest, LeavesAConsistentTreeAfterEachRoundOfRemovals) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 4;
  Editing editing(fixture::eager(config), 10);
  for (std::uint32_t index = 0; index < 10; ++index) {
    ASSERT_TRUE(succeeded(editing.names.unlink(kRootIno, WritableVolume::extra_name(index))));
  }
  editing.harness->flusher.on_edited(kRootIno);

  // When
  const std::optional<MountedVolume> after = after_the_first_interval_round(editing);

  // Then
  ASSERT_TRUE(after.has_value());
  EXPECT_TRUE(is_consistent(*after));
}

// TU-86-125
TEST(FlusherTest, RecordsAMoveWithoutSplittingIt) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 4;
  Editing editing(fixture::eager(config), 4);
  ASSERT_TRUE(
      succeeded(editing.names.rename(kRootIno, "file", kDirIno, "file", RenameMode::kReplace)));
  const std::array<Ino, 4> edited{extra_ino(0), extra_ino(1), extra_ino(2), extra_ino(3)};
  for (const Ino ino : edited) {
    ASSERT_TRUE(editing.made_mode(ino, 0600));
  }

  // When
  const std::optional<MountedVolume> after = after_the_first_interval_round(editing);

  // Then
  ASSERT_TRUE(after.has_value());
  bool is_moved = false;
  for (const DirEntry& entry : after->tree.node(kDirIno)->children()) {
    is_moved = is_moved || entry.name == "file";
  }
  EXPECT_TRUE(is_moved);
  const auto recorded = std::ranges::count_if(
      edited, [&after](Ino ino) { return (after->tree.node(ino)->attr().mode & 0777U) == 0600U; });
  EXPECT_EQ(recorded, 1);
}

// TU-86-126
TEST(FlusherTest, RecordsACreatedFileWithItsData) {
  // Given
  Editing editing;
  const Ino ino = created(editing, kRootIno, "x");
  ASSERT_TRUE(succeeded(editing.harness->fs.write_file(ino, 0, pattern_of(100, 0x75))));

  // When
  const bool is_finished = editing.finished();

  // Then
  EXPECT_TRUE(is_finished);
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_NE(after->tree.node(ino), nullptr);
  EXPECT_EQ(after->tree.node(ino)->attr().size, 100U);
  Harness reader(editing.volume, std::move(*editing.volume.mount()));
  std::vector<std::byte> content(100);
  const Result<std::size_t> read = reader.fs.read_file(ino, 0, content);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(content, pattern_of(100, 0x75));
}

// TU-86-127
TEST(FlusherTest, WritesTheDataOfAnUnlinkedOpenFileUnderTheDirtyLimit) {
  // Given
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Editing editing(config);
  const Result<InodeAttr> made = editing.names.create(kRootIno, "x", kOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  const Ino ino = made.value_or_null()->ino;
  ASSERT_TRUE(succeeded(editing.names.unlink(kRootIno, "x")));
  editing.harness->flusher.start();

  // When
  const Result<FileSystem::WriteOutcome> written =
      editing.harness->fs.write_file(ino, 0, pattern_of(std::size_t{4} * kEccBlockSize, 0x76));
  ASSERT_NE(written.value_or_null(), nullptr);
  editing.harness->flusher.on_written(written.value_or_null()->effect);
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (editing.harness->dirty.total_bytes() > kEccBlockSize &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }

  // Then
  EXPECT_LE(editing.harness->dirty.total_bytes(), kEccBlockSize);
}

// TU-86-129
TEST(FlusherTest, RecordsACreationWhoseFileEntryWasRecordedFirst) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 4;
  Editing editing(fixture::eager(config));
  std::vector<Ino> made;
  for (int index = 0; index < 5; ++index) {
    made.push_back(created(editing, kRootIno, "n" + std::to_string(index)));
    ASSERT_NE(made.back(), 0U);
  }
  ASSERT_TRUE(succeeded(editing.harness->fs.write_file(made.back(), 0, pattern_of(100, 0x77))));

  // When
  editing.harness->flusher.start();
  ASSERT_TRUE(editing.harness->flushed());

  // Then
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(created_names(after->tree), 5U);
  Harness reader(editing.volume, std::move(*editing.volume.mount()));
  std::vector<std::byte> content(100);
  const Result<std::size_t> read = reader.fs.read_file(made.back(), 0, content);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(content, pattern_of(100, 0x77));
}

// TU-86-130
TEST(FlusherTest, RecordsAChangeWithoutMembers) {
  // Given
  Editing editing;
  ASSERT_TRUE(succeeded(editing.names.open(kFileIno)));
  ASSERT_TRUE(succeeded(editing.names.unlink(kRootIno, "file")));
  editing.harness->flusher.on_edited(kRootIno);
  ASSERT_TRUE(editing.finished());
  ASSERT_TRUE(editing.names.release(kFileIno));
  editing.harness->flusher.on_edited(kFileIno);

  // When
  ASSERT_TRUE(editing.finished());

  // Then
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_TRUE(after->free_space.has_value());
  const std::vector<std::byte> bitmap = after->free_space->metadata.to_bitmap();
  EXPECT_NE(
      std::to_integer<unsigned>(bitmap[fixture::kFileBlock / 8]) >> (fixture::kFileBlock % 8) & 1U,
      0U);
}

// TU-86-131
TEST(FlusherTest, KeepsPickingSingleEditsAfterAChangeDoesNotFit) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 4;
  Editing editing(fixture::eager(config), 4);
  for (const Ino ino : {extra_ino(0), extra_ino(1), extra_ino(2)}) {
    ASSERT_TRUE(editing.made_mode(ino, 0600));
  }
  ASSERT_TRUE(
      succeeded(editing.names.rename(kRootIno, "file", kDirIno, "file", RenameMode::kReplace)));
  editing.harness->flusher.on_edited(kRootIno);
  ASSERT_TRUE(editing.made_mode(extra_ino(3), 0600));

  // When
  editing.harness->flusher.start();
  ASSERT_TRUE(editing.harness->flushed());

  // Then
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  for (const Ino ino : {extra_ino(0), extra_ino(1), extra_ino(2), extra_ino(3)}) {
    EXPECT_EQ(after->tree.node(ino)->attr().mode & 0777U, 0600U);
  }
  bool is_moved = false;
  for (const DirEntry& entry : after->tree.node(kDirIno)->children()) {
    is_moved = is_moved || entry.name == "file";
  }
  EXPECT_TRUE(is_moved);
}

// TU-86-132
TEST(FlusherTest, LeavesAChangeWithAnUnwrittenDirtyMember) {
  // Given
  Editing editing(four_files_at_once(), 3);
  ASSERT_TRUE(wrote_four(editing, kFileIno));
  ASSERT_TRUE(succeeded(editing.harness->fs.write_file(kInnerIno, 0, pattern_of(10, 0x78))));
  ASSERT_TRUE(
      succeeded(editing.names.rename(kDirIno, "inner", kRootIno, "inner", RenameMode::kReplace)));
  ASSERT_TRUE(editing.made_mode(kFileIno, 0600));
  StageHold hold(*editing.harness);

  // When
  editing.harness->flusher.start();
  hold.until_data_stage();
  hold.until_record_stage();
  hold.until_next_stage();

  // Then
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->tree.node(kFileIno)->attr().mode & 0777U, 0600U);
  bool is_in_dir = false;
  for (const DirEntry& entry : after->tree.node(kDirIno)->children()) {
    is_in_dir = is_in_dir || entry.name == "inner";
  }
  EXPECT_TRUE(is_in_dir);
}

// TU-86-138
TEST(FlusherTest, CountsARoundThatWritesNothing) {
  // Given
  Editing editing(fixture::eager());
  ASSERT_TRUE(editing.made_mode(kFileIno, 0600));
  const StatisticsView before = editing.harness->statistics.snapshot();
  editing.harness->flusher.start();

  // When
  const bool is_flushed = editing.harness->flushed();

  // Then
  ASSERT_TRUE(is_flushed);
  const StatisticsView after = editing.harness->statistics.snapshot();
  EXPECT_EQ(after.flush_rounds_started, before.flush_rounds_started + 1);
  EXPECT_EQ(after.flush_rounds, before.flush_rounds);
}

// 木の 1 つの名前。
struct Listed {
  std::string path;
  Ino parent = 0;
  std::string name;
  Ino ino = 0;
  FileKind kind = FileKind::kUnsupported;
  std::uint64_t size = 0;
};

void list_into(const MetadataTree& tree, Ino directory, const std::string& prefix,
               std::vector<Listed>& out) {
  const Node* node = tree.node(directory);
  if (node == nullptr) {
    return;
  }
  for (const DirEntry& entry : node->children()) {
    const Node* child = tree.node(entry.ino);
    if (child == nullptr) {
      continue;
    }
    const std::string path = prefix + "/" + entry.name;
    out.push_back(Listed{.path = path,
                         .parent = directory,
                         .name = entry.name,
                         .ino = entry.ino,
                         .kind = child->attr().kind,
                         .size = child->attr().size});
    if (child->attr().kind == FileKind::kDirectory) {
      list_into(tree, entry.ino, path, out);
    }
  }
}

std::vector<Listed> listed(const MetadataTree& tree) {
  std::vector<Listed> out;
  list_into(tree, kRootIno, "", out);
  std::ranges::sort(out, {}, &Listed::path);
  return out;
}

// 2 つの木の名前・inode 番号・種類・サイズの食い違いを 1 行ずつ返す。
std::vector<std::string> differences(std::span<const Listed> expected,
                                     std::span<const Listed> actual) {
  std::vector<std::string> found;
  if (expected.size() != actual.size()) {
    found.push_back("entries: " + std::to_string(expected.size()) + " vs " +
                    std::to_string(actual.size()));
  }
  for (std::size_t index = 0; index < std::min(expected.size(), actual.size()); ++index) {
    const Listed& want = expected[index];
    const Listed& got = actual[index];
    // RAM 上のディレクトリのサイズは File Identifier Descriptor の長さを反映しないので比べない。
    const bool sizes_differ = want.kind != FileKind::kDirectory && want.size != got.size;
    if (want.path != got.path || want.ino != got.ino || want.kind != got.kind || sizes_differ) {
      found.push_back(want.path + " (" + std::to_string(want.size) + ") vs " + got.path + " (" +
                      std::to_string(got.size) + ")");
    }
  }
  return found;
}

std::vector<std::byte> read_whole(FileSystem& fs, Ino ino, std::uint64_t size) {
  std::vector<std::byte> content(size);
  const Result<std::size_t> read = fs.read_file(ino, 0, content);
  const std::size_t* filled = read.value_or_null();
  content.resize(filled == nullptr ? 0 : *filled);
  return content;
}

// 名前空間の操作・書き込み・許可の変更を乱数で並べる。FuseAdapter と同じく、
// 名前空間の操作の後に親を、書き込みの後にファイルを書き出しに知らせる。
class RandomOperations {
 public:
  RandomOperations(Editing& editing, std::uint32_t seed) : editing_(editing), random_(seed) {}

  // count 回行う。
  void run(int count) {
    for (int step = 0; step < count; ++step) {
      step_once();
    }
  }

 private:
  static constexpr int kOperations = 10;

  void step_once() {
    const std::vector<Listed> entries = listed(*editing_.harness->source.acquire().version());
    switch (pick(kOperations)) {
      case 0:
        make_file(entries);
        break;
      case 1:
        make_directory(entries);
        break;
      case 2:
        write_to(entries, 1 + pick(300));
        break;
      case 3:
        write_to(entries, kEccBlockSize + pick(kEccBlockSize));
        break;
      case 4:
        change_mode(entries);
        break;
      case 5:
        remove_file(entries);
        break;
      case 6:
        remove_directory(entries);
        break;
      case 7:
        move(entries);
        break;
      case 8:
        link_file(entries);
        break;
      default:
        make_symlink(entries);
        break;
    }
  }

  std::size_t pick(std::size_t count) {
    return std::uniform_int_distribution<std::size_t>{0, count - 1}(random_);
  }

  [[nodiscard]] std::string fresh_name() { return "r" + std::to_string(next_name_++); }

  // kind のエントリから 1 つ選ぶ。無ければ std::nullopt。
  std::optional<Listed> any_of_kind(std::span<const Listed> entries, FileKind kind) {
    std::vector<Listed> matched;
    for (const Listed& entry : entries) {
      if (entry.kind == kind) {
        matched.push_back(entry);
      }
    }
    if (matched.empty()) {
      return std::nullopt;
    }
    return matched[pick(matched.size())];
  }

  Ino any_directory(std::span<const Listed> entries) {
    const std::optional<Listed> directory = any_of_kind(entries, FileKind::kDirectory);
    return (!directory.has_value() || pick(3) == 0) ? kRootIno : directory->ino;
  }

  void edited(Ino ino) const { editing_.harness->flusher.on_edited(ino); }

  void make_file(std::span<const Listed> entries) {
    const Ino parent = any_directory(entries);
    static_cast<void>(created(editing_, parent, fresh_name()));
  }

  void make_directory(std::span<const Listed> entries) {
    const Ino parent = any_directory(entries);
    static_cast<void>(editing_.names.make_directory(parent, fresh_name(), kOwner));
    edited(parent);
  }

  void write_to(std::span<const Listed> entries, std::size_t length) {
    const std::optional<Listed> file = any_of_kind(entries, FileKind::kRegular);
    if (!file.has_value()) {
      return;
    }
    const std::uint64_t offset = pick(2) == 0 ? 0 : file->size;
    const Result<FileSystem::WriteOutcome> written = editing_.harness->fs.write_file(
        file->ino, offset, pattern_of(length, static_cast<std::uint8_t>(pick(256))));
    const FileSystem::WriteOutcome* outcome = written.value_or_null();
    if (outcome != nullptr) {
      editing_.harness->flusher.on_written(outcome->effect);
    }
  }

  void change_mode(std::span<const Listed> entries) {
    if (entries.empty()) {
      return;
    }
    const Listed& entry = entries[pick(entries.size())];
    if (entry.kind != FileKind::kSymlink) {
      static_cast<void>(editing_.made_mode(entry.ino, pick(2) == 0 ? 0600 : 0644));
    }
  }

  void remove_file(std::span<const Listed> entries) {
    const std::optional<Listed> file = any_of_kind(entries, FileKind::kRegular);
    if (file.has_value() && succeeded(editing_.names.unlink(file->parent, file->name))) {
      edited(file->parent);
    }
  }

  void remove_directory(std::span<const Listed> entries) {
    const std::optional<Listed> directory = any_of_kind(entries, FileKind::kDirectory);
    if (directory.has_value() &&
        succeeded(editing_.names.remove_directory(directory->parent, directory->name))) {
      edited(directory->parent);
    }
  }

  // ディレクトリを自分の下へは移さない（カーネルの VFS が FUSE に渡さない）。
  void move(std::span<const Listed> entries) {
    if (entries.empty()) {
      return;
    }
    const Listed& moved = entries[pick(entries.size())];
    const Ino parent = any_directory(entries);
    for (const Listed& entry : entries) {
      if (entry.ino == parent && entry.path.starts_with(moved.path + "/")) {
        return;
      }
    }
    if (parent == moved.ino) {
      return;
    }
    const std::optional<Listed> target = any_of_kind(entries, moved.kind);
    const bool replaces = target.has_value() && target->parent == parent && pick(2) == 0;
    const std::string name = replaces ? target->name : fresh_name();
    if (succeeded(
            editing_.names.rename(moved.parent, moved.name, parent, name, RenameMode::kReplace))) {
      edited(moved.parent);
      edited(parent);
    }
  }

  void link_file(std::span<const Listed> entries) {
    const std::optional<Listed> file = any_of_kind(entries, FileKind::kRegular);
    const Ino parent = any_directory(entries);
    if (file.has_value() && succeeded(editing_.names.link(file->ino, parent, fresh_name()))) {
      edited(parent);
    }
  }

  void make_symlink(std::span<const Listed> entries) {
    const Ino parent = any_directory(entries);
    if (succeeded(editing_.names.make_symlink(parent, fresh_name(), "target", kOwner))) {
      edited(parent);
    }
  }

  Editing& editing_;
  std::mt19937 random_;
  int next_name_ = 0;
};

// 乱数の種と max_files_per_round。
struct RandomCase {
  std::uint32_t seed = 0;
  std::uint32_t max_files = 0;
};

std::ostream& operator<<(std::ostream& out, const RandomCase& random_case) {
  return out << "seed=" << random_case.seed << " max_files=" << random_case.max_files;
}

class FlusherRandomTest : public ::testing::TestWithParam<RandomCase> {};

constexpr int kRandomSteps = 60;

// RAM 上の木と、読み直した木の食い違い（内容を含む）。
std::vector<std::string> differences_on_disc(
    Editing& editing, std::span<const Listed> expected,
    const std::map<Ino, std::vector<std::byte>>& contents) {
  std::optional<MountedVolume> after = editing.volume.mount();
  if (!after.has_value()) {
    return {"the volume could not be mounted"};
  }
  std::vector<std::string> found = differences(expected, listed(after->tree));
  if (after->failures != 0) {
    found.push_back("failures: " + std::to_string(after->failures));
  }
  Harness reader(editing.volume, std::move(*after));
  for (const auto& [ino, content] : contents) {
    if (read_whole(reader.fs, ino, content.size()) != content) {
      found.push_back("content of ino " + std::to_string(ino));
    }
  }
  return found;
}

// RAM 上の木。通常のファイルのサイズは dirty 層を含めた getattr() の値にする。
std::vector<Listed> listed_now(Editing& editing) {
  const Snapshot snap = editing.harness->source.acquire();
  std::vector<Listed> entries = listed(*snap.version());
  for (Listed& entry : entries) {
    if (entry.kind != FileKind::kRegular) {
      continue;
    }
    const Result<InodeAttr> attr = editing.harness->fs.getattr(snap, entry.ino);
    const InodeAttr* found = attr.value_or_null();
    if (found != nullptr) {
      entry.size = found->size;
    }
  }
  return entries;
}

// RAM 上の木の通常のファイルの内容。
std::map<Ino, std::vector<std::byte>> contents_of(Editing& editing,
                                                  std::span<const Listed> entries) {
  std::map<Ino, std::vector<std::byte>> contents;
  for (const Listed& entry : entries) {
    if (entry.kind == FileKind::kRegular) {
      contents.try_emplace(entry.ino, read_whole(editing.harness->fs, entry.ino, entry.size));
    }
  }
  return contents;
}

bool is_all_recorded(const Editing& editing) {
  if (editing.harness->dirty.total_bytes() != 0) {
    return false;
  }
  const EditGuard edits = editing.harness->writer.hold_edits();
  return editing.harness->writer.unrecorded_inos(edits).empty() &&
         editing.harness->writer.pending_changes(edits).empty();
}

// TU-86-139
TEST_P(FlusherRandomTest, RecordsTheTreeOnFinish) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = GetParam().max_files;
  Editing editing(config, 4);
  editing.harness->flusher.start();
  RandomOperations operations(editing, GetParam().seed);

  // When
  operations.run(kRandomSteps);
  const bool is_settled =
      settles(editing, std::chrono::milliseconds{200}, std::chrono::milliseconds{30000});
  const std::vector<Listed> expected = listed_now(editing);
  const std::map<Ino, std::vector<std::byte>> contents = contents_of(editing, expected);
  const Result<void> finished = editing.harness->flusher.finish();
  ASSERT_TRUE(succeeded(finished)) << finished.error_if_failed()->detail;

  // Then
  EXPECT_TRUE(is_settled);
  EXPECT_EQ(differences_on_disc(editing, expected, contents), std::vector<std::string>{});
}

// TU-86-140
TEST_P(FlusherRandomTest, RecordsTheTreeWithoutUnmounting) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = GetParam().max_files;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config, 4);
  editing.harness->flusher.start();
  RandomOperations operations(editing, GetParam().seed);
  operations.run(kRandomSteps);

  // When
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{60};
  while (!is_all_recorded(editing) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
  }
  const bool is_recorded = is_all_recorded(editing);
  const std::uint64_t started = rounds_started(editing);
  std::this_thread::sleep_for(std::chrono::milliseconds{1500});

  // Then
  EXPECT_TRUE(is_recorded);
  EXPECT_EQ(rounds_started(editing), started);
  const std::vector<Listed> expected = listed_now(editing);
  EXPECT_EQ(differences_on_disc(editing, expected, contents_of(editing, expected)),
            std::vector<std::string>{});
}

// TU-86-142
TEST(FlusherTest, EndsAnUnmountThatCannotRecordARefusedChange) {
  // Given
  Flusher::Config config;
  config.max_extents = 1;
  Editing editing(config);
  const Ino y = created(editing, kRootIno, "y");
  ASSERT_NE(y, 0U);
  const Ino z = created(editing, kRootIno, "z");
  ASSERT_NE(z, 0U);
  ASSERT_TRUE(succeeded(editing.harness->fs.write_file(z, 0, pattern_of(10, 0x91))));
  ASSERT_TRUE(succeeded(
      editing.harness->fs.write_file(z, std::uint64_t{3} * kEccBlockSize, pattern_of(10, 0x92))));

  // When
  std::future<Result<void>> finished =
      std::async(std::launch::async, &Editing::finish_result, &editing);
  const std::future_status status = finished.wait_for(std::chrono::seconds{5});

  // Then
  ASSERT_EQ(status, std::future_status::ready);
  const Result<void> result = finished.get();
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoSpace);
  EXPECT_LE(rounds_started(editing), 2U);
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  EXPECT_NE(after->tree.node(y), nullptr);
  EXPECT_EQ(after->tree.node(z), nullptr);
}

// TU-86-145
TEST(FlusherTest, KeepsFlushingAfterDroppingAFileWithoutWriting) {
  // Given
  Editing editing(fixture::eager());
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(std::size_t{2} * kEccBlockSize, 0x94)));
  ASSERT_TRUE(editing.made_mode(kFileIno, 0600));
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    editing.harness->wake();
    hold.until_data_stage();
    ASSERT_TRUE(editing.resized(100));

    // When
    hold.pass_stage();
  }
  const bool is_flushed = editing.harness->flushed();

  // Then
  EXPECT_TRUE(is_flushed);
  EXPECT_EQ(editing.harness->dirty.total_bytes(), 0U);
}

// TU-86-144
TEST_P(FlusherRandomTest, EndsEveryRoundWithASmallExtentLimit) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = GetParam().max_files;
  config.max_extents = 2;
  Editing editing(config, 4);
  editing.harness->flusher.start();
  RandomOperations operations(editing, GetParam().seed);

  // When
  operations.run(kRandomSteps);
  const bool is_settled =
      settles(editing, std::chrono::milliseconds{200}, std::chrono::milliseconds{30000});
  std::future<Result<void>> finished =
      std::async(std::launch::async, &Editing::finish_result, &editing);
  const std::future_status status = finished.wait_for(std::chrono::seconds{30});

  // Then
  EXPECT_TRUE(is_settled);
  ASSERT_EQ(status, std::future_status::ready);
  const Result<void> result = finished.get();
  const Error* error = result.error_if_failed();
  if (error != nullptr) {
    EXPECT_EQ(error->code, ErrorCode::kNoSpace) << error->detail;
  }
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
}

INSTANTIATE_TEST_SUITE_P(Seeds, FlusherRandomTest,
                         ::testing::Values(RandomCase{.seed = 1, .max_files = 4},
                                           RandomCase{.seed = 2, .max_files = 4},
                                           RandomCase{.seed = 3, .max_files = 4},
                                           RandomCase{.seed = 1, .max_files = 32},
                                           RandomCase{.seed = 2, .max_files = 32},
                                           RandomCase{.seed = 3, .max_files = 32}));

constexpr std::uint16_t kBdrDataTrack = 3;

Lba lba_of_extent(const FileExtent& extent, Lba partition_start) {
  return partition_start + extent.location.logical_block_number;
}

// TU-86-146
TEST(FlusherBdrTest, WritesFileDataAtTheDataTrackNwaAndReadsItBack) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const std::unique_ptr<BdrHarness> made = BdrHarness::make(volume);
  ASSERT_NE(made, nullptr);
  BdrHarness& harness = *made;
  const Lba partition_start = harness.partition_start;
  const Lba nwa = nwa_of(volume, kBdrDataTrack);
  const std::vector<std::byte> data = pattern_of(5000, 0x21);
  ASSERT_TRUE(harness.wrote(0, data));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_EQ(harness.dirty.total_bytes(), 0U);
  const std::vector<FileExtent>* extents = harness.extents();
  ASSERT_NE(extents, nullptr);
  ASSERT_FALSE(extents->empty());
  EXPECT_EQ(lba_of_extent(extents->front(), partition_start), nwa);
  EXPECT_EQ(harness.read(0, data.size()), data);
  std::vector<std::byte> on_disc = read_blocks(volume, nwa, 3);
  on_disc.resize(data.size());
  EXPECT_EQ(on_disc, data);
}

// TU-86-161
TEST(FlusherBdrTest, SynchronizesTheCacheOnceAfterTheBundlesAndTheTails) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const std::unique_ptr<BdrHarness> made = BdrHarness::make(volume);
  ASSERT_NE(made, nullptr);
  BdrHarness& harness = *made;
  ASSERT_TRUE(harness.wrote(0, pattern_of(kEccBlockSize + 5000, 0x36)));
  const std::size_t mark = volume.device().opcodes.size();

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  const std::vector<std::uint8_t>& opcodes = volume.device().opcodes;
  const auto first = opcodes.begin() + static_cast<std::ptrdiff_t>(mark);
  const auto synchronized = std::find(first, opcodes.end(), kOpcodeSynchronizeCache);
  ASSERT_NE(synchronized, opcodes.end());
  EXPECT_EQ(std::count(first, synchronized, kOpcodeWrite12), 2);
}

// TU-86-147
TEST(FlusherBdrTest, WritesTheNextRoundAfterThePreviousOne) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const std::unique_ptr<BdrHarness> made = BdrHarness::make(volume);
  ASSERT_NE(made, nullptr);
  BdrHarness& harness = *made;
  const Lba partition_start = harness.partition_start;
  const std::vector<std::byte> first = pattern_of(kEccBlockSize, 0x31);
  const std::vector<std::byte> second = pattern_of(kEccBlockSize, 0x32);
  ASSERT_TRUE(harness.wrote(0, first));
  const Result<void> first_finished = harness.flusher.finish();
  ASSERT_EQ(first_finished.error_if_failed(), nullptr);
  const Lba after_first = nwa_of(volume, kBdrDataTrack);
  ASSERT_TRUE(harness.wrote(first.size(), second));

  // When
  const Result<void> finished = harness.flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  const std::vector<FileExtent>* extents = harness.extents();
  ASSERT_NE(extents, nullptr);
  ASSERT_FALSE(extents->empty());
  EXPECT_EQ(lba_of_extent(extents->back(), partition_start) +
                (extents->back().length / kLogicalBlockSize),
            after_first + kLogicalBlocksPerEccBlock);
  std::vector<std::byte> expected = first;
  expected.insert(expected.end(), second.begin(), second.end());
  EXPECT_EQ(harness.read(0, expected.size()), expected);
}

// TU-86-148
TEST(FlusherTest, RecordsEveryEditedNodeInTheFirstRoundOnFinish) {
  // Given
  Flusher::Config config;
  config.max_files_per_round = 4;
  Editing editing(config, 3);
  const std::array<Ino, 5> edited{kFileIno, kInnerIno, extra_ino(0), extra_ino(1), extra_ino(2)};
  for (const Ino ino : edited) {
    ASSERT_TRUE(editing.made_mode(ino, 0600));
  }

  // When
  const std::optional<MountedVolume> after = after_the_first_round(editing);

  // Then
  ASSERT_TRUE(after.has_value());
  for (const Ino ino : edited) {
    EXPECT_EQ(after->tree.node(ino)->attr().mode & 0777U, 0600U);
  }
}

bool is_closed_on_disc(WritableVolume& volume) {
  const std::optional<MountedVolume> after = volume.mount();
  return after.has_value() && after->layout.integrity.has_value() &&
         after->layout.integrity->integrity_type == 1U;
}

// TU-86-149
TEST(FlusherTest, ClosesTheIntegrityDescriptorOnFinish) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x41)));

  // When
  const Result<void> finished = editing.harness->flusher.finish();

  // Then
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(is_closed_on_disc(editing.volume));
}

// TU-86-150
TEST(FlusherTest, LeavesTheDescriptorOpenWhenTheRecordOnFinishFails) {
  // Given
  Editing editing;
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x42)));
  editing.volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = fixture::kMetadataLba,
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});

  // When
  const Result<void> finished = editing.harness->flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_FALSE(is_closed_on_disc(editing.volume));
}

// TU-86-151
TEST(FlusherTest, WritesEveryDirtyByteAtHalfOfTheDirtyLimit) {
  // Given
  Flusher::Config config;
  config.dirty_limit = std::uint64_t{4} * kEccBlockSize;
  Editing editing(config);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize + 100, 0x43)));
  ASSERT_TRUE(succeeded(
      editing.harness->fs.write_file(kInnerIno, 0, pattern_of(kEccBlockSize + 100, 0x44))));
  editing.harness->flusher.start();

  // When
  editing.harness->flusher.on_written(DirtyLayer::WriteEffect{.starts_dirty = true});

  // Then
  EXPECT_TRUE(reaches_total(editing.harness->dirty, 0));
}

// TU-86-152
TEST(FlusherTest, KeepsDirtyBytesBelowHalfOfTheDirtyLimit) {
  // Given
  Flusher::Config config;
  config.dirty_limit = std::uint64_t{8} * kEccBlockSize;
  Editing editing(config);
  editing.harness->flusher.start();

  // When
  const bool is_settled = filled_and_settled(editing, kFileIno, 0);

  // Then
  EXPECT_TRUE(is_settled);
  EXPECT_EQ(editing.harness->dirty.total_bytes(), kEccBlockSize);
}

// TU-86-153
TEST(FlusherTest, AdmitsAWriteAtTheDirtyLimitAtOnce) {
  // Given
  Flusher::Config config;
  config.dirty_limit = kEccBlockSize;
  Editing editing(config);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(kEccBlockSize, 0x45)));
  ReplyProbe probe;

  // When
  editing.harness->flusher.reply_when_admitted(probe.make());

  // Then
  EXPECT_EQ(probe.count(), 1U);
}

// TU-86-154
TEST(FlusherTest, SucceedsAndWarnsWhenTheCloseCannotBeWritten) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{0};
  Editing editing(config);
  auto sink = std::make_unique<MemorySink>(64);
  const MemorySink& records = *sink;
  editing.volume.logger().add_sink(std::move(sink));
  editing.volume.logger().set_level(LogLevel::kWarn);
  editing.harness->flusher.start();
  ASSERT_TRUE(filled_and_settled(editing, kFileIno, 0));
  editing.volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = fixture::kIntegrityLba,
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});

  // When
  const Result<void> finished = editing.harness->flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_FALSE(is_closed_on_disc(editing.volume));
  EXPECT_TRUE(std::ranges::any_of(records.records(), [](const std::string& record) {
    return record.find("left open") != std::string::npos;
  }));
}

// TU-86-155
TEST(FlusherTest, WritesTheFilesLeftByTheLimitWithoutWaitingForTheInterval) {
  // Given
  Flusher::Config config;
  config.dirty_limit = 1024;
  config.max_files_per_round = 4;
  Editing editing(config, 3);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(110, 0x47)));
  for (const Ino ino : {kInnerIno, extra_ino(0), extra_ino(1), extra_ino(2)}) {
    ASSERT_TRUE(succeeded(editing.harness->fs.write_file(ino, 0, pattern_of(110, 0x48))));
  }

  // When
  editing.harness->flusher.start();

  // Then
  EXPECT_TRUE(reaches_total(editing.harness->dirty, 0));
}

// TU-86-156
TEST(FlusherTest, SucceedsWithoutWarningsWhenTheCloseCannotBeWritten) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{0};
  Editing editing(config);
  editing.volume.logger().set_level(LogLevel::kError);
  editing.harness->flusher.start();
  ASSERT_TRUE(filled_and_settled(editing, kFileIno, 0));
  editing.volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = fixture::kIntegrityLba,
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});

  // When
  const Result<void> finished = editing.harness->flusher.finish();

  // Then
  EXPECT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_FALSE(is_closed_on_disc(editing.volume));
}

// TU-86-157
TEST(FlusherTest, RemovesTheRecordedPartOfTheJournalAfterARound) {
  // Given
  TemporaryJournal temporary;
  Journal journal(temporary.store, temporary.calls, temporary.logger, StateRecord{}, temporary.key);
  const Result<void> started = journal.start(temporary.key, false, 1);
  ASSERT_EQ(started.error_if_failed(), nullptr);
  Editing editing(fixture::eager());
  editing.harness->dirty.set_journal(&journal);
  editing.harness->flusher.set_journal(&journal);
  for (std::uint64_t index = 0; index < 3; ++index) {
    ASSERT_TRUE(editing.harness->wrote(index * 200, pattern_of(200, 0x51)));
  }
  ASSERT_GE(temporary.change_segments(), 3U);

  // When
  editing.harness->flusher.start();

  // Then
  ASSERT_TRUE(editing.harness->flushed());
  // 古い .seg は、記録していない編集が無くなった後に消える
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (temporary.change_segments() > 2U && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
  EXPECT_LE(temporary.change_segments(), 2U);
}

// TU-86-158
TEST(FlusherTest, RecordsTheJournalKeyInItsTurn) {
  // Given
  Editing editing;
  JournalKey key{};
  key.fill(std::byte{0x6D});

  // When
  const Result<void> recorded = editing.harness->flusher.record_journal_key(key);

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  const Result<void> finished = editing.harness->flusher.finish();
  ASSERT_EQ(finished.error_if_failed(), nullptr);
  EXPECT_TRUE(is_closed_on_disc(editing.volume));
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  const std::optional<MetadataEntries> entries = metadata_entries_of(after->layout);
  ASSERT_TRUE(entries.has_value());
  DeviceSession session = editing.volume.lock().begin_session("read-key");
  const Result<std::optional<JournalKey>> read = read_journal_key(session, *entries, false);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(*read.value_or_null(), std::optional<JournalKey>{key});
}

// TU-86-159
TEST(FlusherTest, KeepsTheJournalOfANamespaceChangeAfterAFailedRound) {
  // Given
  TemporaryJournal temporary;
  Journal journal(temporary.store, temporary.calls, temporary.logger, StateRecord{}, temporary.key);
  const Result<void> started = journal.start(temporary.key, false, 1);
  ASSERT_EQ(started.error_if_failed(), nullptr);
  Flusher::Config config = fixture::eager();
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  editing.names.set_journal(&journal);
  editing.harness->flusher.set_journal(&journal);
  const Result<InodeAttr> created = editing.names.create(kRootIno, "n", kOwner);
  ASSERT_NE(created.value_or_null(), nullptr);
  editing.harness->flusher.on_edited(kRootIno);
  const std::size_t before = temporary.change_segments();
  editing.volume.device().add_injection_rule(fixture::fail_writes(1000));

  // When
  editing.harness->flusher.start();
  const auto deadline = std::chrono::steady_clock::now() + fixture::kReplyTimeout;
  while (!editing.harness->flusher.has_failed() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }

  // Then
  // 書き始めた印だけの .seg は消え、名前空間の変更を書いた .seg は残る
  ASSERT_TRUE(editing.harness->flusher.has_failed());
  static_cast<void>(editing.harness->flusher.finish());
  ASSERT_EQ(before, 2U);
  EXPECT_EQ(temporary.change_segments(), 1U);
}

// 変更のログの最後のレコード
std::optional<ChangeRecord> last_change(TemporaryJournal& temporary) {
  Result<std::vector<std::vector<std::byte>>> read = temporary.store.read_log(JournalLog::kChanges);
  if (read.value_or_null() == nullptr || read.value_or_null()->empty()) {
    return std::nullopt;
  }
  Result<std::vector<Sequenced<ChangeRecord>>> decoded =
      decode_changes(read.value_or_null()->back(), temporary.key);
  if (decoded.value_or_null() == nullptr || decoded.value_or_null()->empty()) {
    return std::nullopt;
  }
  return decoded.value_or_null()->back().record;
}

// ジャーナルにつないだ書き出し
struct Journaled {
  Journaled()
      : journal(temporary.store, temporary.calls, temporary.logger, StateRecord{}, temporary.key) {
    const Result<void> started = journal.start(temporary.key, false, 1);
    EXPECT_EQ(started.error_if_failed(), nullptr);
    editing.harness->dirty.set_journal(&journal);
    editing.names.set_journal(&journal);
    editing.harness->flusher.set_journal(&journal);
  }

  TemporaryJournal temporary;
  Journal journal;
  Editing editing;
};

// TU-86-221
TEST(FlusherTest, MarksEverythingAsRecordedAfterTheLastRound) {
  // Given
  Journaled journaled;
  ASSERT_TRUE(journaled.editing.harness->wrote(0, pattern_of(200, 0x51)));
  const std::uint64_t written = journaled.journal.position();

  // When
  ASSERT_TRUE(succeeded(journaled.editing.harness->flusher.finish()));

  // Then
  const std::optional<ChangeRecord> last = last_change(journaled.temporary);
  ASSERT_TRUE(last.has_value());
  const auto* marker = std::get_if<RecordedMarker>(&*last);
  ASSERT_NE(marker, nullptr);
  EXPECT_EQ(marker->through, written);
  EXPECT_TRUE(marker->unrecorded.empty());
}

// TU-86-222
TEST(FlusherTest, ListsTheChangesThatCameWhileRecordingAsUnrecorded) {
  // Given
  Journaled journaled;
  fixture::Harness& harness = *journaled.editing.harness;
  ASSERT_TRUE(harness.wrote(0, pattern_of(200, 0x51)));
  std::future<Result<void>> finished;
  Ino created = 0;
  std::uint64_t first = 0;
  std::optional<ChangeRecord> last;

  // When
  {
    fixture::StageHold hold(harness);
    finished = std::async(std::launch::async, &Flusher::finish, &harness.flusher);
    hold.until_record_stage();
    first = journaled.journal.position() + 1;
    const Result<InodeAttr> made = journaled.editing.names.create(kRootIno, "n", kOwner);
    ASSERT_NE(made.value_or_null(), nullptr);
    created = made.value_or_null()->ino;
    hold.until_next_stage();
    last = last_change(journaled.temporary);
  }
  ASSERT_TRUE(succeeded(finished.get()));

  // Then
  ASSERT_TRUE(last.has_value());
  const auto* marker = std::get_if<RecordedMarker>(&*last);
  ASSERT_NE(marker, nullptr);
  ASSERT_EQ(marker->unrecorded.size(), 2U);
  EXPECT_EQ(marker->unrecorded[0].ino, kRootIno);
  EXPECT_EQ(marker->unrecorded[0].first, first);
  EXPECT_EQ(marker->unrecorded[1].ino, created);
  EXPECT_EQ(marker->unrecorded[1].first, first);
}

// TU-86-223
TEST(FlusherTest, ListsADiscardedWriteThatExtendedTheFile) {
  // Given
  Journaled journaled;
  fixture::Harness& harness = *journaled.editing.harness;
  const Result<InodeAttr> made = journaled.editing.names.create(kRootIno, "n", kOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  const Ino created = made.value_or_null()->ino;
  ASSERT_TRUE(harness.wrote(0, pattern_of(200, 0x51)));
  std::future<Result<void>> finished;
  std::uint64_t first = 0;
  std::optional<ChangeRecord> last;

  // When
  {
    fixture::StageHold hold(harness);
    finished = std::async(std::launch::async, &Flusher::finish, &harness.flusher);
    hold.until_record_stage();
    first = journaled.journal.position() + 1;
    ASSERT_TRUE(succeeded(harness.fs.write_file(created, 0, pattern_of(kEccBlockSize, 0x52))));
    ASSERT_TRUE(succeeded(
        journaled.editing.editor.allocate(created, FallocateMode::kPunchHole, 0, kEccBlockSize)));
    hold.until_next_stage();
    last = last_change(journaled.temporary);
  }
  ASSERT_TRUE(succeeded(finished.get()));

  // Then
  ASSERT_TRUE(last.has_value());
  const auto* marker = std::get_if<RecordedMarker>(&*last);
  ASSERT_NE(marker, nullptr);
  ASSERT_EQ(marker->unrecorded.size(), 1U);
  EXPECT_EQ(marker->unrecorded[0].ino, created);
  EXPECT_EQ(marker->unrecorded[0].first, first);
}

// TU-86-224
TEST(FlusherTest, ListsAFileRemovedWhileRecordingAsUnrecorded) {
  // Given
  Journaled journaled;
  fixture::Harness& harness = *journaled.editing.harness;
  const Result<InodeAttr> made = journaled.editing.names.create(kRootIno, "n", kOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  const Ino created = made.value_or_null()->ino;
  static_cast<void>(journaled.editing.names.release(created));
  ASSERT_TRUE(harness.wrote(0, pattern_of(200, 0x51)));
  std::future<Result<void>> finished;
  std::optional<ChangeRecord> last;

  // When
  {
    fixture::StageHold hold(harness);
    finished = std::async(std::launch::async, &Flusher::finish, &harness.flusher);
    hold.until_record_stage();
    ASSERT_TRUE(succeeded(journaled.editing.names.unlink(kRootIno, "n")));
    hold.until_next_stage();
    last = last_change(journaled.temporary);
  }
  ASSERT_TRUE(succeeded(finished.get()));

  // Then
  ASSERT_TRUE(last.has_value());
  const auto* marker = std::get_if<RecordedMarker>(&*last);
  ASSERT_NE(marker, nullptr);
  ASSERT_EQ(marker->unrecorded.size(), 2U);
  EXPECT_EQ(marker->unrecorded[0].ino, kRootIno);
  EXPECT_EQ(marker->unrecorded[1].ino, created);
}

// TU-86-225
TEST(FlusherTest, RecordsANewSymlinkWithAnAttribute) {
  // Given
  Editing editing;
  XattrEditor xattrs(editing.harness->source, editing.harness->writer, editing.harness->space,
                     editing.volume.logger());
  const Result<InodeAttr> made = editing.names.make_symlink(kRootIno, "link", "file", kOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  ASSERT_TRUE(succeeded(
      xattrs.set(made.value_or_null()->ino, "trusted.a", pattern_of(5, 0x41), XattrSetMode::kAny)));

  // When
  ASSERT_TRUE(succeeded(editing.harness->flusher.finish()));

  // Then
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  const auto found = std::ranges::find(after->tree.root()->children(), "link", &DirEntry::name);
  ASSERT_NE(found, after->tree.root()->children().end());
  const ExtendedAttributeSpaces* spaces = after->tree.node(found->ino)->xattr_spaces();
  ASSERT_NE(spaces, nullptr);
  EXPECT_FALSE(spaces->icb.empty());
}

// 空きの ECC ブロックの位置
constexpr Lba kRecoveredLba = fixture::kPartitionStartLba + fixture::kDataStartBlock;

void put_recovered(WritableVolume& volume) {
  DeviceSession session = volume.lock().begin_session("put");
  session.recovered().put(kRecoveredLba, std::vector<std::byte>(kEccBlockSize, std::byte{0xEE}));
}

// TU-86-226
TEST(FlusherTest, LeavesTheVolumeOpenWhenTheRecoveredBlocksCannotBeWritten) {
  // Given: 識別鍵の記録で LVID が Open になっている
  Editing editing;
  ASSERT_TRUE(succeeded(editing.harness->flusher.record_journal_key(JournalKey{})));
  put_recovered(editing.volume);
  editing.volume.device().add_injection_rule(
      InjectionRule{.opcode = kWrite12,
                    .lba = kRecoveredLba,
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});

  // When
  const Result<void> finished = editing.harness->flusher.finish();

  // Then
  EXPECT_NE(finished.error_if_failed(), nullptr);
  EXPECT_FALSE(is_closed_on_disc(editing.volume));
}

// TU-86-227
TEST(FlusherTest, WritesTheRecoveredBlocksAtTheEnd) {
  // Given
  Editing editing;
  put_recovered(editing.volume);

  // When
  ASSERT_TRUE(succeeded(editing.harness->flusher.finish()));

  // Then
  DeviceSession session = editing.volume.lock().begin_session("read");
  std::vector<std::byte> block(kLogicalBlockSize);
  ASSERT_TRUE(succeeded(session.read10_from_medium(kRecoveredLba, 1, block)));
  EXPECT_EQ(block.front(), std::byte{0xEE});
}

AttrChange past_times_and_owner() {
  AttrChange change;
  change.access = FileTime{std::chrono::microseconds{1'500'000'000'000'001}};
  change.modify = FileTime{std::chrono::microseconds{1'400'000'000'000'002}};
  change.uid = 1234;
  change.gid = 5678;
  return change;
}

// 読み直したシンボリックリンクが、past_times_and_owner() の値とリンク先 file を持つか。
void expect_changed_link(const std::optional<MountedVolume>& after, Ino ino) {
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* node = after->tree.node(ino);
  ASSERT_NE(node, nullptr);
  const AttrChange expected = past_times_and_owner();
  EXPECT_EQ(node->attr().times.access, expected.access);
  EXPECT_EQ(node->attr().times.modify, expected.modify);
  EXPECT_EQ(node->attr().uid, expected.uid);
  EXPECT_EQ(node->attr().gid, expected.gid);
  const auto* target = std::get_if<SymlinkTarget>(&node->content());
  ASSERT_NE(target, nullptr);
  EXPECT_EQ(*target, "file");
}

// TU-86-228
TEST(FlusherTest, RecordsTheChangedAttributesOfARecordedSymlink) {
  // Given
  Editing editing;
  const Result<InodeAttr> made = editing.names.make_symlink(kRootIno, "link", "file", kOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  const Ino ino = made.value_or_null()->ino;
  ASSERT_TRUE(editing.finished());

  // When
  ASSERT_TRUE(editing.changed(ino, past_times_and_owner()));
  ASSERT_TRUE(editing.finished());

  // Then
  expect_changed_link(editing.volume.mount(), ino);
}

// TU-86-229
TEST(FlusherTest, RecordsTheChangedAttributesOfANewSymlink) {
  // Given
  Editing editing;
  const Result<InodeAttr> made = editing.names.make_symlink(kRootIno, "link", "file", kOwner);
  ASSERT_NE(made.value_or_null(), nullptr);
  const Ino ino = made.value_or_null()->ino;

  // When
  ASSERT_TRUE(editing.changed(ino, past_times_and_owner()));
  ASSERT_TRUE(editing.finished());

  // Then
  expect_changed_link(editing.volume.mount(), ino);
}

// file の File Entry を、デバイス番号 8:3 のキャラクタデバイスにする。
bool make_file_a_device(WritableVolume& volume) {
  std::vector<std::byte> attributes =
      image::build_extended_attribute_header(fixture::kFileBlock, 0, 0);
  const std::vector<std::byte> device = image::encode_device_specification_attribute(8, 3);
  attributes.insert(attributes.end(), device.begin(), device.end());
  return volume.write_metadata_block(
      fixture::kFileBlock,
      image::build_extended_file_entry({.tag_location = fixture::kFileBlock,
                                        .file_type = 7,
                                        .icb_flags = 3,
                                        .allocation_descriptors = {},
                                        .permissions = image::kAllPermissionsGranted,
                                        .extended_attributes = attributes,
                                        .unique_id = fixture::kFileUniqueId}));
}

// TU-86-230
TEST(FlusherTest, KeepsTheDeviceNumberWhenTheOwnerOfADeviceChanges) {
  // Given
  WritableVolume volume(fixture::kRoomyDiscBlocks);
  ASSERT_TRUE(volume.format() && volume.populate() && make_file_a_device(volume));
  std::optional<MountedVolume> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  const std::uint64_t rdev = mounted->tree.node(kFileIno)->attr().rdev;
  ASSERT_NE(rdev, 0U);
  Harness harness(volume, std::move(*mounted));
  FileEditor editor(harness.source, harness.dirty, harness.writer, harness.committer, harness.space,
                    harness.fs, harness.statistics, 65536);
  AttrChange change;
  change.uid = 1234;

  // When
  ASSERT_TRUE(succeeded(editor.set_attributes(kFileIno, change)));
  ASSERT_TRUE(succeeded(harness.flusher.finish()));

  // Then
  const std::optional<MountedVolume> after = volume.mount();
  ASSERT_TRUE(after.has_value());
  const InodeAttr& attr = after->tree.node(kFileIno)->attr();
  EXPECT_EQ(attr.uid, 1234U);
  EXPECT_EQ(attr.kind, FileKind::kCharDevice);
  EXPECT_EQ(attr.rdev, rdev);
}

// TU-86-231
TEST(FlusherTest, KeepsAFileHiddenAfterWritingItOut) {
  // Given
  Editing editing;
  fixture::hide_file(*editing.harness);

  // When
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x11)));
  ASSERT_TRUE(editing.finished());

  // Then
  EXPECT_TRUE(editing.harness->source.acquire().node(kFileIno)->attr().is_hidden);
}

// TU-86-232
TEST(FlusherTest, RecordsAHiddenFileAsHidden) {
  // Given
  Editing editing;
  fixture::hide_file(*editing.harness);

  // When
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x11)));
  ASSERT_TRUE(editing.finished());

  // Then
  const std::optional<MountedVolume> after = editing.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_TRUE(after->tree.node(kFileIno)->attr().is_hidden);
}

// TU-86-263
TEST(FlusherTest, RecordsTheRestOfADirectoryWithoutWaitingTheInterval) {
  // Given
  constexpr std::uint32_t kNames = 10;
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{2};
  config.max_files_per_round = 4;
  Editing editing(config, kNames);
  for (std::uint32_t index = 0; index < kNames; ++index) {
    ASSERT_TRUE(
        succeeded(editing.names.rename(kRootIno, WritableVolume::extra_name(index), kRootIno,
                                       "m" + std::to_string(index), RenameMode::kReplace)));
  }
  editing.harness->flusher.on_edited(kRootIno);
  const auto renamed = std::chrono::steady_clock::now();

  // When
  editing.harness->flusher.start();
  const bool is_recorded = becomes_recorded(editing.harness->writer);
  const auto elapsed = std::chrono::steady_clock::now() - renamed;

  // Then
  EXPECT_TRUE(is_recorded);
  EXPECT_LT(elapsed, std::chrono::milliseconds{3500});
}

// TU-86-264
TEST(FlusherTest, WaitsTheIntervalForAFileCreatedDuringTheRound) {
  // Given
  Flusher::Config config;
  config.flush_interval = std::chrono::seconds{1};
  Editing editing(config);
  ASSERT_TRUE(editing.harness->wrote(0, pattern_of(100, 0x31)));
  ASSERT_TRUE(
      succeeded(editing.names.rename(kRootIno, "file", kRootIno, "moved", RenameMode::kReplace)));
  editing.harness->flusher.on_edited(kRootIno);
  std::chrono::steady_clock::time_point made;
  {
    StageHold hold(*editing.harness);
    editing.harness->flusher.start();
    hold.until_data_stage();
    made = std::chrono::steady_clock::now();
    const Ino ino = created(editing, kRootIno, "new");
    const Result<FileSystem::WriteOutcome> written =
        editing.harness->fs.write_file(ino, 0, pattern_of(100, 0x32));
    const FileSystem::WriteOutcome* outcome = written.value_or_null();
    ASSERT_NE(outcome, nullptr);
    editing.harness->flusher.on_written(outcome->effect);
  }

  // When
  const bool is_recorded = becomes_recorded(editing.harness->writer);
  const auto elapsed = std::chrono::steady_clock::now() - made;

  // Then
  EXPECT_TRUE(is_recorded);
  EXPECT_GE(elapsed, std::chrono::milliseconds{500});
}

}  // namespace
}  // namespace rurifs
