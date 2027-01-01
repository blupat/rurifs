#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/overwrite_observer.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::BdrVolume;
using fixture::creating_in;
using fixture::kBdrRootBlock;
using fixture::metadata_block;
using fixture::MountedVolume;
using fixture::Recording;
using fixture::WritableVolume;

constexpr std::uint64_t kNewId = 200;
constexpr std::uint32_t kAlways = 1000;

bool holds(const std::vector<BlockRange>& ranges, std::uint32_t block) {
  return std::ranges::any_of(ranges, [block](const BlockRange& range) {
    return block >= range.first_block && block - range.first_block < range.block_count;
  });
}

// 受けた知らせを、受けた順に覚える
class NoticeLog final : public OverwriteObserver {
 public:
  struct Notice {
    std::optional<Lba> overwritten;
    BlockCandidates added;
  };

  void before_overwrite(std::span<const EccImage> images) override {
    for (const EccImage& image : images) {
      notices.push_back(Notice{.overwritten = image.lba, .added = {}});
    }
  }
  void before_reclaimable(const BlockCandidates& added) override {
    notices.push_back(Notice{.overwritten = std::nullopt, .added = added});
  }
  void after_commit(std::optional<std::uint64_t> /*recorded_blocks*/,
                    const BlockCandidates& left) override {
    ++commits;
    remaining = left;
  }
  void after_incomplete_commit() override { ++incomplete_commits; }
  void after_recovery(const BlockCandidates& left) override {
    ++recoveries;
    remaining = left;
  }
  [[nodiscard]] bool is_recording_overwrites() const noexcept override { return true; }

  // `lba` を含む ECC ブロックを最初に上書きする前に知らせた候補
  [[nodiscard]] BlockCandidates added_before(Lba lba) const {
    CandidateSet added;
    for (const Notice& notice : notices) {
      if (notice.overwritten == lba - (lba % kLogicalBlocksPerEccBlock)) {
        return added.blocks();
      }
      added.add(notice.added);
    }
    return {};
  }

  std::vector<Notice> notices;
  std::size_t commits = 0;
  std::size_t incomplete_commits = 0;
  std::size_t recoveries = 0;
  BlockCandidates remaining;
};

// BD-RE の仮想ディスクと、その上の MetadataCommitter
struct Rewritable {
  Rewritable() : is_ready(volume.format() && volume.populate(0)) {
    if (is_ready) {
      open();
    }
  }

  void open() {
    committer.reset();
    std::optional<MountedVolume> mounted = volume.mount();
    if (!mounted.has_value()) {
      return;
    }
    targets = *commit_targets_of(mounted->layout, fixture::kDataStartBlock);
    committer.emplace(targets, std::move(*mounted->free_space), volume.logger(),
                      DataWriteMode::kVerified, 0);
    committer->set_observer(&notices);
  }

  [[nodiscard]] bool commit(const CommitRequest& request) {
    DeviceSession session = volume.lock().begin_session("commit");
    return static_cast<bool>(committer->commit(session, request));
  }

  // 候補を空きに戻して、ディスクに書く
  [[nodiscard]] bool reclaim(const BlockCandidates& unreferenced) {
    committer->reclaim(unreferenced);
    return write_recovery();
  }

  [[nodiscard]] bool write_recovery() {
    DeviceSession session = volume.lock().begin_session("recovery");
    return static_cast<bool>(committer->write_recovery(session));
  }

  // 復旧した中身の表に入れる
  void recover(Lba lba, std::byte fill) {
    DeviceSession session = volume.lock().begin_session("put");
    session.recovered().put(lba, std::vector<std::byte>(kEccBlockSize, fill));
  }

  // 表に残っている ECC ブロックの位置
  [[nodiscard]] std::vector<Lba> recovered_lbas() {
    DeviceSession session = volume.lock().begin_session("table");
    std::vector<Lba> lbas;
    for (const RecoveredBlock& block : session.recovered().in_order()) {
      lbas.push_back(block.lba);
    }
    return lbas;
  }

  [[nodiscard]] std::byte first_byte_on_disc(Lba lba) {
    DeviceSession session = volume.lock().begin_session("read");
    std::vector<std::byte> block(kLogicalBlockSize);
    static_cast<void>(session.read10_from_medium(lba, 1, block));
    return block.front();
  }

  // 1 ECC ブロックのデータを割り当てて書いた先頭のブロック
  [[nodiscard]] std::uint32_t written_block() {
    const Result<std::vector<DataRun>> allocated = committer->allocate_data(1);
    const std::vector<DataRun>* runs = allocated.value_or_null();
    if (runs == nullptr) {
      return 0;
    }
    DeviceSession session = volume.lock().begin_session("data");
    const Result<void> written =
        committer->write_data(session, *runs, std::vector<std::byte>(kEccBlockSize));
    return written.error_if_failed() == nullptr ? runs->front().first_block : 0;
  }

  // ディスクの Space Bitmap で空きか
  [[nodiscard]] bool is_physical_free(std::uint32_t block) {
    const std::optional<MountedVolume> mounted = volume.mount();
    return mounted.has_value() && (mounted->free_space->physical.free_mask(block) & 1U) != 0;
  }
  [[nodiscard]] bool is_metadata_free(std::uint32_t block) {
    const std::optional<MountedVolume> mounted = volume.mount();
    return mounted.has_value() && (mounted->free_space->metadata.free_mask(block) & 1U) != 0;
  }

  [[nodiscard]] Lba unallocated_bitmap_lba(std::uint32_t block) const {
    return targets.partition_start + targets.unallocated_space_bitmap_block +
           ((24 + (block / 8)) / kLogicalBlockSize);
  }
  [[nodiscard]] Lba metadata_bitmap_lba() const {
    return committer->free_space().metadata_bitmap_lba;
  }

  void fail_writes(Lba lba, std::uint32_t skip_count = 0, std::uint32_t fire_count = kAlways) {
    volume.device().add_injection_rule(
        InjectionRule{.opcode = std::uint8_t{0xAA},
                      .lba = lba - (lba % kLogicalBlocksPerEccBlock),
                      .skip_count = skip_count,
                      .fire_count = fire_count,
                      .sense = SenseData{kSenseKeyMediumError, 0x0C, 0x00}});
  }

  WritableVolume volume;
  bool is_ready;
  NoticeLog notices;
  CommitTargets targets;
  std::optional<MetadataCommitter> committer;
};

// file を `block` の 1 ECC ブロックのデータへ向ける要求
CommitRequest pointing_file_at(std::uint32_t block, std::vector<BlockRange> released = {}) {
  CommitRequest request;
  request.allocated_data = {BlockRange{.first_block = block, .block_count = 32}};
  request.files.push_back(
      FileRewrite{.icb = metadata_block(fixture::kFileBlock),
                  .extents = {FileExtent{
                      .file_offset = 0,
                      .length = kEccBlockSize,
                      .location = {.logical_block_number = block,
                                   .partition_reference_number = fixture::kPhysicalReference},
                      .kind = ExtentKind::kRecorded}},
                  .information_length = kEccBlockSize,
                  .released = std::move(released),
                  .times = Timestamps{},
                  .owner = std::nullopt,
                  .created = std::nullopt,
                  .link_count = std::nullopt});
  request.next_unique_id = kNewId;
  request.file_count = 2;
  request.directory_count = 2;
  return request;
}

CommitRequest creating_directory() {
  return creating_in(metadata_block(fixture::kDirBlock), {}, "new", kNewId, true);
}

// TU-83-353
TEST(MetadataCommitterReclaimTest, NotifiesTheMetadataBlocksBeforeTheyBecomeUsed) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  DeviceSession session = disc.volume.lock().begin_session("commit");
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.committer->commit(session, creating_directory());

  // Then
  const std::vector<LogicalBlockAddress>* created = committed.value_or_null();
  ASSERT_NE(created, nullptr);
  EXPECT_TRUE(holds(disc.notices.added_before(disc.metadata_bitmap_lba()).metadata,
                    created->front().logical_block_number));
}

// TU-83-354
TEST(MetadataCommitterReclaimTest, NotifiesTheDataBlocksBeforeTheyBecomeUsed) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t block = disc.written_block();
  ASSERT_NE(block, 0U);

  // When
  ASSERT_TRUE(disc.commit(pointing_file_at(block)));

  // Then
  EXPECT_TRUE(holds(disc.notices.added_before(disc.unallocated_bitmap_lba(block)).physical, block));
}

// TU-83-355
TEST(MetadataCommitterReclaimTest, KeepsAnAllocationThatTheRequestDoesNotHave) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t block = disc.written_block();
  const std::uint32_t other = disc.written_block();
  ASSERT_NE(other, 0U);

  // When
  ASSERT_TRUE(disc.commit(pointing_file_at(block)));

  // Then
  EXPECT_TRUE(holds(disc.notices.remaining.physical, other));
}

// TU-83-356
TEST(MetadataCommitterReclaimTest, KeepsACreatedFileThatNoDirectoryNames) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t block = disc.written_block();
  ASSERT_NE(block, 0U);
  CommitRequest request = pointing_file_at(block);
  request.files.front().created = 0;
  request.created.push_back(fixture::created_entry(kNewId, false));

  // When
  DeviceSession session = disc.volume.lock().begin_session("commit");
  const Result<std::vector<LogicalBlockAddress>> committed =
      disc.committer->commit(session, request);

  // Then
  const std::vector<LogicalBlockAddress>* created = committed.value_or_null();
  ASSERT_NE(created, nullptr);
  EXPECT_TRUE(holds(disc.notices.remaining.physical, block));
  EXPECT_TRUE(holds(disc.notices.remaining.metadata, created->front().logical_block_number));
}

// file のデータを前の位置から新しい位置へ書き直す
struct RewrittenFile {
  RewrittenFile() {
    if (!disc.committer.has_value()) {
      return;
    }
    before = disc.written_block();
    is_ready = disc.commit(pointing_file_at(before));
    after = disc.written_block();
    disc.notices.notices.clear();
    disc.notices.remaining = {};
  }

  [[nodiscard]] bool rewrite() {
    return disc.commit(
        pointing_file_at(after, {BlockRange{.first_block = before, .block_count = 32}}));
  }

  Rewritable disc;
  bool is_ready = false;
  std::uint32_t before = 0;
  std::uint32_t after = 0;
};

// TU-83-357
TEST(MetadataCommitterReclaimTest, NotifiesTheOldDataBeforeSwitchingTheEntry) {
  // Given
  RewrittenFile file;
  ASSERT_TRUE(file.is_ready);

  // When
  ASSERT_TRUE(file.rewrite());

  // Then
  const Lba entry = fixture::kMetadataLba + fixture::kFileBlock;
  EXPECT_TRUE(holds(file.disc.notices.added_before(entry).physical, file.before));
}

// TU-83-358
TEST(MetadataCommitterReclaimTest, DropsTheOldDataOnceItIsFree) {
  // Given
  RewrittenFile file;
  ASSERT_TRUE(file.is_ready);

  // When
  ASSERT_TRUE(file.rewrite());

  // Then
  EXPECT_FALSE(holds(file.disc.notices.remaining.physical, file.before));
}

// TU-83-359
TEST(MetadataCommitterReclaimTest, DoesNotNotifyACommitWhoseLastBitmapFailed) {
  // Given
  RewrittenFile file;
  ASSERT_TRUE(file.is_ready);
  file.disc.fail_writes(file.disc.unallocated_bitmap_lba(file.before), 1);
  const std::size_t commits = file.disc.notices.commits;

  // When
  ASSERT_TRUE(file.rewrite());

  // Then
  EXPECT_EQ(file.disc.notices.commits, commits);
}

// TU-83-360
TEST(MetadataCommitterReclaimTest, NotifiesTheBlocksOfANodeThatLosesItsLastName) {
  // Given
  RewrittenFile file;
  ASSERT_TRUE(file.is_ready);
  CommitRequest request;
  request.entries.push_back(EntryRewrite{.icb = metadata_block(fixture::kFileBlock),
                                         .owner = {},
                                         .times = Timestamps{},
                                         .link_count = 0});
  request.orphaned.push_back(
      RemovedEntry{.icb = metadata_block(fixture::kFileBlock),
                   .is_directory = false,
                   .released = {BlockRange{.first_block = file.before, .block_count = 32}}});

  // When
  ASSERT_TRUE(file.disc.commit(request));

  // Then
  const Lba entry = fixture::kMetadataLba + fixture::kFileBlock;
  const BlockCandidates added = file.disc.notices.added_before(entry);
  EXPECT_TRUE(holds(added.physical, file.before));
  EXPECT_TRUE(holds(added.metadata, fixture::kFileBlock));
  EXPECT_FALSE(file.disc.is_physical_free(file.before));
  EXPECT_FALSE(file.disc.is_metadata_free(fixture::kFileBlock));
}

// TU-83-362
TEST(MetadataCommitterReclaimTest, HasNoCandidatesOnABdR) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  NoticeLog notices;
  recording.committer->set_observer(&notices);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kNewId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(std::ranges::all_of(notices.notices, [](const NoticeLog::Notice& notice) {
    return notice.overwritten.has_value();
  }));
  EXPECT_EQ(notices.commits, 1U);
  EXPECT_TRUE(notices.remaining.empty());
}

// TU-83-363
TEST(MetadataCommitterReclaimTest, FreesPhysicalBlocksInMemoryOnly) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t block = disc.written_block();
  ASSERT_TRUE(disc.commit(pointing_file_at(block)));
  disc.open();
  ASSERT_TRUE(disc.committer.has_value());

  // When
  disc.committer->reclaim(BlockCandidates{.physical = {{block, 32}}, .metadata = {}});

  // Then
  EXPECT_NE(disc.committer->free_space().physical.free_mask(block) & 1U, 0U);
  EXPECT_FALSE(disc.is_physical_free(block));
}

// TU-83-364
TEST(MetadataCommitterReclaimTest, FreesMetadataBlocks) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const bool reclaimed =
      disc.reclaim(BlockCandidates{.physical = {}, .metadata = {{fixture::kInnerBlock, 1}}});

  // Then
  EXPECT_TRUE(reclaimed);
  EXPECT_TRUE(disc.is_metadata_free(fixture::kInnerBlock));
}

// TU-83-365
TEST(MetadataCommitterReclaimTest, WritesNothingForFreeBlocks) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const bool reclaimed =
      disc.reclaim(BlockCandidates{.physical = {{fixture::kDataStartBlock, 1}}, .metadata = {}});

  // Then
  EXPECT_TRUE(reclaimed);
  EXPECT_TRUE(disc.notices.notices.empty());
  EXPECT_EQ(disc.notices.recoveries, 0U);
}

// TU-83-366
TEST(MetadataCommitterReclaimTest, IgnoresBlocksOutsideThePartition) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t end = disc.committer->free_space().physical.block_count();

  // When
  const bool reclaimed = disc.reclaim(BlockCandidates{.physical = {{end, 32}}, .metadata = {}});

  // Then
  EXPECT_TRUE(reclaimed);
  EXPECT_TRUE(disc.notices.notices.empty());
}

// TU-83-367
TEST(MetadataCommitterReclaimTest, FailsWhenTheMetadataBitmapCannotBeWritten) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.fail_writes(disc.metadata_bitmap_lba());

  // When
  const bool reclaimed =
      disc.reclaim(BlockCandidates{.physical = {}, .metadata = {{fixture::kInnerBlock, 1}}});

  // Then
  EXPECT_FALSE(reclaimed);
  EXPECT_EQ(disc.notices.recoveries, 0U);
}

// TU-83-368
TEST(MetadataCommitterReclaimTest, FailsWhenTheUnallocatedSpaceBitmapCannotBeWritten) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t used = fixture::kMetadataExtentBlock;
  disc.fail_writes(disc.unallocated_bitmap_lba(used));

  // When
  const bool reclaimed = disc.reclaim(BlockCandidates{.physical = {{used, 1}}, .metadata = {}});

  // Then
  EXPECT_FALSE(reclaimed);
  EXPECT_EQ(disc.notices.recoveries, 0U);
}

// TU-83-369
TEST(MetadataCommitterReclaimTest, NotifiesThatTheLastBitmapFailed) {
  // Given
  RewrittenFile file;
  ASSERT_TRUE(file.is_ready);
  file.disc.fail_writes(file.disc.unallocated_bitmap_lba(file.before), 1);

  // When
  ASSERT_TRUE(file.rewrite());

  // Then
  EXPECT_EQ(file.disc.notices.incomplete_commits, 1U);
}

// TU-83-370
TEST(MetadataCommitterReclaimTest, FreesTheBlocksAtTheNextAttempt) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t block = disc.written_block();
  ASSERT_TRUE(disc.commit(pointing_file_at(block)));
  disc.open();
  ASSERT_TRUE(disc.committer.has_value());
  // 1 回の失敗は記録が書き直すので、2 回失敗させる
  disc.fail_writes(disc.unallocated_bitmap_lba(block), 0, 2);
  ASSERT_FALSE(disc.reclaim(BlockCandidates{.physical = {{block, 32}}, .metadata = {}}));

  // When
  const bool recovered = disc.write_recovery();

  // Then
  EXPECT_TRUE(recovered);
  EXPECT_TRUE(disc.is_physical_free(block));
}

// TU-83-371
TEST(MetadataCommitterReclaimTest, DropsTheMetadataBlocksOnceTheyAreFree) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.committer->reclaim(BlockCandidates{.physical = {}, .metadata = {{fixture::kInnerBlock, 1}}});

  // When
  ASSERT_TRUE(disc.commit(creating_directory()));

  // Then
  EXPECT_EQ(disc.notices.commits, 1U);
  EXPECT_FALSE(holds(disc.notices.remaining.metadata, fixture::kInnerBlock));
}

// TU-83-374
TEST(MetadataCommitterReclaimTest, FailsWhenTheEntryOfANamelessNodeCannotBeRead) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  constexpr std::uint32_t kBlankBlock = 100;
  CommitRequest request = creating_directory();
  request.orphaned.push_back(
      RemovedEntry{.icb = metadata_block(kBlankBlock), .is_directory = false, .released = {}});

  // When
  const bool committed = disc.commit(request);

  // Then
  EXPECT_FALSE(committed);
  EXPECT_TRUE(disc.notices.notices.empty());
}

// TU-83-375
TEST(MetadataCommitterReclaimTest, WritesTheFreedPhysicalBlocks) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const std::uint32_t block = disc.written_block();
  ASSERT_TRUE(disc.commit(pointing_file_at(block)));
  disc.open();
  ASSERT_TRUE(disc.committer.has_value());
  disc.committer->reclaim(BlockCandidates{.physical = {{block, 32}}, .metadata = {}});

  // When
  const bool recovered = disc.write_recovery();

  // Then
  EXPECT_TRUE(recovered);
  EXPECT_EQ(disc.notices.recoveries, 1U);
  EXPECT_TRUE(disc.is_physical_free(block));
}

// 空きの ECC ブロック 2 つの位置
constexpr Lba kFirstEcc = fixture::kPartitionStartLba + fixture::kDataStartBlock;
constexpr Lba kSecondEcc = kFirstEcc + kLogicalBlocksPerEccBlock;

// TU-83-376
TEST(MetadataCommitterReclaimTest, WritesTheRecoveredBlocks) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.recover(kFirstEcc, std::byte{0xEE});

  // When
  const bool recovered = disc.write_recovery();

  // Then
  EXPECT_TRUE(recovered);
  EXPECT_EQ(disc.first_byte_on_disc(kFirstEcc), std::byte{0xEE});
  EXPECT_TRUE(disc.recovered_lbas().empty());
  EXPECT_EQ(disc.notices.recoveries, 1U);
}

// TU-83-377
TEST(MetadataCommitterReclaimTest, KeepsTheRecoveredBlockThatCannotBeWritten) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.recover(kFirstEcc, std::byte{0xEE});
  disc.recover(kSecondEcc, std::byte{0xEF});
  disc.fail_writes(kSecondEcc);

  // When
  const bool recovered = disc.write_recovery();

  // Then
  EXPECT_FALSE(recovered);
  EXPECT_EQ(disc.recovered_lbas(), std::vector<Lba>{kSecondEcc});
  EXPECT_EQ(disc.notices.recoveries, 0U);
}

// TU-83-387
TEST(MetadataCommitterReclaimTest, WritesTheRemainingRecoveredBlocksAfterAFailure) {
  // Given: 記録し直しを含む 2 回の書き込みが失敗した後に書けるようになる
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.recover(kFirstEcc, std::byte{0xEE});
  disc.recover(kSecondEcc, std::byte{0xEF});
  disc.fail_writes(kSecondEcc, 0, 2);
  ASSERT_FALSE(disc.write_recovery());

  // When
  const bool recovered = disc.write_recovery();

  // Then
  EXPECT_TRUE(recovered);
  EXPECT_EQ(disc.first_byte_on_disc(kSecondEcc), std::byte{0xEF});
  EXPECT_TRUE(disc.recovered_lbas().empty());
  EXPECT_EQ(disc.notices.recoveries, 1U);
}

// TU-83-378
TEST(MetadataCommitterReclaimTest, WritesTheRecoveredBlocksBeforeACommit) {
  // Given: 表に、Close の LVID のある ECC ブロックの前の中身を入れる
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Lba integrity = disc.targets.integrity_lba;
  const Lba integrity_ecc = integrity - (integrity % kLogicalBlocksPerEccBlock);
  {
    DeviceSession session = disc.volume.lock().begin_session("put");
    std::vector<std::byte> block(kEccBlockSize);
    ASSERT_TRUE(static_cast<bool>(session.read10(integrity_ecc, kLogicalBlocksPerEccBlock, block)));
    session.recovered().put(integrity_ecc, block);
  }

  // When
  ASSERT_TRUE(disc.commit(creating_directory()));

  // Then
  EXPECT_TRUE(disc.recovered_lbas().empty());
  const std::optional<MountedVolume> after = disc.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->layout.integrity.value_or(LvidState{}).integrity_type,
            LogicalVolumeIntegrityDescriptor::kIntegrityTypeOpen);
}

// TU-83-379
TEST(MetadataCommitterReclaimTest, DoesNotCommitWhenTheRecoveredBlocksCannotBeWritten) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.recover(kFirstEcc, std::byte{0xEE});
  disc.fail_writes(kFirstEcc);

  // When
  const bool committed = disc.commit(creating_directory());

  // Then
  EXPECT_FALSE(committed);
  EXPECT_TRUE(disc.notices.notices.empty());
}

// TU-83-380
TEST(MetadataCommitterReclaimTest, ForgetsARecoveredBlockThatNewDataReplaces) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Result<std::vector<DataRun>> allocated = disc.committer->allocate_data(1);
  const std::vector<DataRun>* runs = allocated.value_or_null();
  ASSERT_NE(runs, nullptr);
  disc.recover(disc.targets.partition_start + runs->front().first_block, std::byte{0xEE});

  // When
  {
    DeviceSession session = disc.volume.lock().begin_session("data");
    ASSERT_TRUE(static_cast<bool>(
        disc.committer->write_data(session, *runs, std::vector<std::byte>(kEccBlockSize))));
  }

  // Then
  EXPECT_TRUE(disc.recovered_lbas().empty());
}

// TU-83-381
TEST(MetadataCommitterReclaimTest, WritesTheRecoveredBlocksWithoutAnObserver) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.committer->set_observer(nullptr);
  disc.recover(kFirstEcc, std::byte{0xEE});

  // When
  const bool recovered = disc.write_recovery();

  // Then
  EXPECT_TRUE(recovered);
}

}  // namespace
}  // namespace rurifs
