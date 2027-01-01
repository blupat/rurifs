#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/dump/journal_report.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/fuse/mount_lifecycle.hpp"
#include "rurifs/fuse/mount_options.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/recovery_disc.hpp"
#include "support/fixture/writable_volume.hpp"

namespace rurifs {
namespace {

using fixture::close_volume;
using fixture::commit;
using fixture::creating_in;
using fixture::kNewId;
using fixture::leave_candidate;
using fixture::metadata_block;
using fixture::MountedVolume;
using fixture::point_file_at;
using fixture::RecoveryDisc;
using fixture::written_block;

constexpr std::uint8_t kGetConfiguration = 0x46;

// file に 1 ECC ブロックのデータを持たせて記録し、正常にアンマウントする。そのブロックを返す
std::uint32_t record_first_data(RecoveryDisc& disc) {
  Result<FileSystemHandle> mounted = disc.start();
  FileSystemHandle* handle = mounted.value_or_null();
  if (handle == nullptr) {
    return 0;
  }
  const std::uint32_t block = written_block(*handle);
  CommitRequest request;
  point_file_at(request, block, {});
  request.next_unique_id = kNewId;
  const bool is_clean = commit(*handle, request) && close_volume(*handle) &&
                        static_cast<bool>(handle->journal->finish_clean());
  return is_clean ? block : 0;
}

// file のデータを書き直し、inner を消して new を作る記録を、`writes` 回の書き込みの後で止める。
// 止まらずに終わったか
bool record_until(RecoveryDisc& disc, std::uint32_t before, std::uint32_t writes) {
  Result<FileSystemHandle> mounted = disc.start();
  FileSystemHandle* handle = mounted.value_or_null();
  if (handle == nullptr) {
    return true;
  }
  const std::uint32_t after = written_block(*handle);
  CommitRequest request = creating_in(metadata_block(fixture::kDirBlock), {}, "new", kNewId, true);
  point_file_at(request, after, {BlockRange{.first_block = before, .block_count = 32}});
  request.removed.push_back(RemovedEntry{
      .icb = metadata_block(fixture::kInnerBlock), .is_directory = false, .released = {}});
  disc.faults.writes_left = writes;
  static_cast<void>(commit(*handle, request));
  return !disc.faults.is_stopped;
}

// TU-52-99
TEST(MountRecoveryTest, LeavesNoUnreferencedBlocksWhereverTheRecordingStops) {
  std::uint32_t stopped = 0;
  bool is_finished = false;
  for (std::uint32_t writes = 0; !is_finished; ++writes) {
    // Given
    RecoveryDisc disc;
    ASSERT_TRUE(disc.is_ready());
    const std::uint32_t before = record_first_data(disc);
    ASSERT_NE(before, 0U);
    const std::optional<std::uint64_t> clean = disc.unreferenced_blocks();
    ASSERT_TRUE(clean.has_value());
    is_finished = record_until(disc, before, writes);
    stopped += is_finished ? 0U : 1U;
    disc.faults = {};

    // When
    {
      Result<FileSystemHandle> mounted = disc.start();
      ASSERT_NE(mounted.value_or_null(), nullptr) << writes;
      ASSERT_TRUE(close_volume(*mounted.value_or_null())) << writes;
    }

    // Then
    EXPECT_EQ(disc.unreferenced_blocks(), clean) << writes;
  }
  EXPECT_GE(stopped, 5U);
}

constexpr std::uint32_t kManyNames = 5000;

// 内容が 512 ブロックを超えるディレクトリを dir の下に作る要求
CommitRequest creating_large_directory(std::string_view name, std::uint64_t unique_id,
                                       std::vector<DirectoryRecord> existing) {
  CommitRequest request =
      creating_in(metadata_block(fixture::kDirBlock), std::move(existing), name, unique_id, true);
  std::vector<DirectoryRecord>& entries = request.directories.back().entries;
  for (std::uint32_t index = 0; index < kManyNames; ++index) {
    entries.push_back(
        DirectoryRecord{.name = std::to_string(index) + std::string(200, 'n'),
                        .icb = metadata_block(fixture::kFileBlock),
                        .unique_id = static_cast<std::uint32_t>(fixture::kFileUniqueId),
                        .is_directory = false,
                        .is_hidden = false,
                        .created = std::nullopt});
  }
  return request;
}

// TU-52-100
TEST(MountRecoveryTest, ExtendsTheMetadataFileFromItsSizeAfterTheRewrite) {
  // Given: Metadata File の File Entry への 2 回目の書き込みで伸びる
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  {
    Result<FileSystemHandle> mounted = disc.start();
    FileSystemHandle* handle = mounted.value_or_null();
    ASSERT_NE(handle, nullptr);
    const std::optional<MountedVolume> read = disc.volume.mount();
    ASSERT_TRUE(read.has_value());
    const CommitTargets targets = *commit_targets_of(read->layout, fixture::kDataStartBlock);
    disc.faults.stop_lba = targets.partition_start + targets.metadata_file_block;
    disc.faults.writes_left = 1;
    EXPECT_FALSE(commit(*handle, creating_large_directory("first", kNewId, {})));
    ASSERT_TRUE(disc.faults.is_stopped);
  }
  disc.faults = {};

  // When
  {
    Result<FileSystemHandle> mounted = disc.start();
    FileSystemHandle* handle = mounted.value_or_null();
    ASSERT_NE(handle, nullptr);
    ASSERT_TRUE(commit(*handle, creating_large_directory("second", kNewId, {})));
  }

  // Then
  const std::optional<MountedVolume> after = disc.volume.mount();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->failures, 0U);
  const Node* directory = after->tree.node(fixture::kDirUniqueId + 2);
  ASSERT_NE(directory, nullptr);
  ASSERT_EQ(directory->children().size(), 1U);
  const Node* second = after->tree.node(directory->children().front().ino);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(second->children().size(), kManyNames);
}

bool is_free(RecoveryDisc& disc, std::uint32_t block) {
  const std::optional<MountedVolume> read = disc.volume.mount();
  return read.has_value() && (read->free_space->physical.free_mask(block) & 1U) != 0;
}

// ディスクの ECC ブロックの `first` から `count` ブロックを 0 にした中身
std::vector<std::byte> broken_image(RecoveryDisc& disc, Lba ecc_lba, std::size_t first,
                                    std::size_t count) {
  std::vector<std::byte> image(kEccBlockSize);
  DeviceSession session = disc.volume.lock().begin_session("read");
  static_cast<void>(session.read10(ecc_lba, kLogicalBlocksPerEccBlock, image));
  std::ranges::fill(std::span{image}.subspan(first * kLogicalBlockSize, count * kLogicalBlockSize),
                    std::byte{0});
  return image;
}

// メタデータの ECC ブロックの `first` から `count` ブロックを 0 にする、
// メタデータの上書きのレコードを、ディスクには書かずにジャーナルに残す
bool leave_overwrite(RecoveryDisc& disc, std::uint32_t first, std::uint32_t count) {
  const std::vector<std::byte> image = broken_image(disc, fixture::kMetadataLba, first, count);
  Result<FileSystemHandle> mounted = disc.start();
  FileSystemHandle* handle = mounted.value_or_null();
  if (handle == nullptr || handle->journal == nullptr) {
    return false;
  }
  const std::vector<EccImage> images{EccImage{.lba = fixture::kMetadataLba, .bytes = image}};
  handle->journal->before_overwrite(images);
  return true;
}

// ディスクの File Entry を 0 にする
bool break_entry(RecoveryDisc& disc, std::uint32_t block) {
  const std::vector<std::byte> image = broken_image(disc, fixture::kMetadataLba, block, 1);
  DeviceSession session = disc.volume.lock().begin_session("break");
  return static_cast<bool>(session.write12(fixture::kMetadataLba, image)) &&
         static_cast<bool>(session.synchronize_cache());
}

// TU-52-101
TEST(MountRecoveryTest, ClosesTheVolumeWithTheFreeSpaceAfterReclaiming) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  const std::uint32_t block = leave_candidate(disc, false);
  ASSERT_NE(block, 0U);

  // When
  {
    Result<FileSystemHandle> mounted = disc.start();
    ASSERT_NE(mounted.value_or_null(), nullptr);
    ASSERT_TRUE(close_volume(*mounted.value_or_null()));
  }

  // Then
  EXPECT_TRUE(is_free(disc, block));
  const std::optional<MountedVolume> after = disc.volume.mount();
  ASSERT_TRUE(after.has_value());
  ASSERT_FALSE(after->layout.partitions.empty());
  EXPECT_EQ(after->layout.partitions.front().free_blocks,
            after->free_space->physical.free_blocks());
}

// TU-52-102
TEST(MountRecoveryTest, DoesNotReclaimOnAClosedVolume) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  const std::uint32_t block = leave_candidate(disc, true);
  ASSERT_NE(block, 0U);
  disc.faults = {};

  // When
  const Result<FileSystemHandle> mounted = disc.start();

  // Then
  ASSERT_NE(mounted.value_or_null(), nullptr);
  EXPECT_FALSE(is_free(disc, block));
}

// TU-52-103
TEST(MountRecoveryTest, FailsWhenTheVolumeCannotBeReadEitherWay) {
  // Given: 表の中身でも、ディスクの中身でも、ルートを読めない
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_overwrite(disc, 0, kLogicalBlocksPerEccBlock));
  disc.faults.unreadable_ecc = fixture::kMetadataLba;

  // When
  const Result<FileSystemHandle> mounted = disc.start();

  // Then
  const Error* error = mounted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_NE(error->code, ErrorCode::kJournalNotApplied);
  EXPECT_EQ(disc.rejected(), 0U);
}

// TU-52-104
TEST(MountRecoveryTest, FailsWhenTheDiscIsNotWritableEitherWay) {
  // Given: ディスクでは inner が壊れていて、表の中身ではルートも読めない
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_overwrite(disc, 0, kLogicalBlocksPerEccBlock));
  ASSERT_TRUE(break_entry(disc, fixture::kInnerBlock));

  // When
  const Result<FileSystemHandle> mounted = disc.start(AccessMode::kDefault);

  // Then
  const Error* error = mounted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDiscNotRecovered);
  EXPECT_EQ(disc.rejected(), 0U);
}

// TU-52-105
TEST(MountRecoveryTest, WritesNothingWhileMounting) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_NE(leave_candidate(disc, false), 0U);
  ASSERT_TRUE(leave_overwrite(disc, 0, 0));
  disc.faults = {};

  // When
  const Result<FileSystemHandle> mounted = disc.start();

  // Then
  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->continues_journal);
  EXPECT_EQ(disc.faults.writes, 0U);
}

// TU-52-106
TEST(MountRecoveryTest, ReadsTheVolumeOnceWithoutARewriteOrCandidates) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  {
    const Result<FileSystemHandle> mounted = disc.start();
    ASSERT_NE(mounted.value_or_null(), nullptr);
  }
  const std::size_t reads = disc.logged("volume recognition sequence");

  // When
  const Result<FileSystemHandle> mounted = disc.start();

  // Then
  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->continues_journal);
  EXPECT_EQ(disc.logged("volume recognition sequence"), 2 * reads);
}

// TU-52-107
TEST(MountRecoveryTest, RecoversWhereverTheStoppedWriteLeftAnUnreadableBlock) {
  std::uint32_t stopped = 0;
  bool is_finished = false;
  for (std::uint32_t writes = 0; !is_finished; ++writes) {
    // Given
    RecoveryDisc disc;
    ASSERT_TRUE(disc.is_ready());
    const std::uint32_t before = record_first_data(disc);
    ASSERT_NE(before, 0U);
    const std::optional<std::uint64_t> clean = disc.unreferenced_blocks();
    ASSERT_TRUE(clean.has_value());
    is_finished = record_until(disc, before, writes);
    stopped += is_finished ? 0U : 1U;
    const Lba refused = disc.faults.last_refused;
    disc.faults = {};
    if (!is_finished) {
      disc.faults.unreadable_ecc = refused;
    }

    // When
    {
      Result<FileSystemHandle> mounted = disc.start();
      ASSERT_NE(mounted.value_or_null(), nullptr) << writes;
      ASSERT_TRUE(close_volume(*mounted.value_or_null())) << writes;
    }

    // Then
    EXPECT_EQ(disc.unreferenced_blocks(), clean) << writes;
  }
  EXPECT_GE(stopped, 5U);
}

// TU-52-108
TEST(MountRecoveryTest, LeavesNoUnreferencedBlocksWhereverTheRecoveryStops) {
  // File Entry を切り替える前に止めると、Physical Partition と Metadata Partition のブロックが残る
  constexpr std::uint32_t kBeforeSwitching = 3;
  std::uint32_t stopped = 0;
  bool is_finished = false;
  for (std::uint32_t writes = 0; !is_finished; ++writes) {
    // Given
    RecoveryDisc disc;
    ASSERT_TRUE(disc.is_ready());
    const std::uint32_t before = record_first_data(disc);
    ASSERT_NE(before, 0U);
    const std::optional<std::uint64_t> clean = disc.unreferenced_blocks();
    ASSERT_TRUE(clean.has_value());
    ASSERT_FALSE(record_until(disc, before, kBeforeSwitching));
    disc.faults = {};
    {
      Result<FileSystemHandle> mounted = disc.start();
      ASSERT_NE(mounted.value_or_null(), nullptr) << writes;
      disc.faults.writes_left = writes;
      static_cast<void>(close_volume(*mounted.value_or_null()));
    }
    is_finished = !disc.faults.is_stopped;
    stopped += is_finished ? 0U : 1U;
    disc.faults = {};

    // When
    {
      Result<FileSystemHandle> mounted = disc.start();
      ASSERT_NE(mounted.value_or_null(), nullptr) << writes;
      ASSERT_TRUE(close_volume(*mounted.value_or_null())) << writes;
    }

    // Then
    EXPECT_EQ(disc.unreferenced_blocks(), clean) << writes;
  }
  EXPECT_GE(stopped, 2U);
}

// TU-52-109
TEST(MountRecoveryTest, FreesTheBlocksWhenTheJournalCannotBeStarted) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root ignores the permissions";
  }
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  const std::uint32_t block = leave_candidate(disc, false);
  ASSERT_NE(block, 0U);
  ASSERT_EQ(disc.journals().size(), 1U);
  RecoveryDisc::protect(disc.root() / disc.journals().front());
  Result<FileSystemHandle> mounted = disc.start();
  FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  ASSERT_NE(handle->journal, nullptr);
  ASSERT_EQ(handle->journal->state(), Journal::State::kOff);

  // When
  ASSERT_TRUE(close_volume(*handle));

  // Then
  EXPECT_TRUE(is_free(disc, block));
}

// TU-52-110
TEST(MountRecoveryTest, StaysWritableOnTheMirrorAfterReadingAgain) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_NE(leave_candidate(disc, false), 0U);
  const std::optional<MountedVolume> read = disc.volume.mount();
  ASSERT_TRUE(read.has_value());
  const CommitTargets targets = *commit_targets_of(read->layout, fixture::kDataStartBlock);
  {
    DeviceSession session = disc.volume.lock().begin_session("break");
    ASSERT_TRUE(
        static_cast<bool>(session.write12(targets.partition_start + targets.metadata_file_block,
                                          std::vector<std::byte>(kLogicalBlockSize))));
    ASSERT_TRUE(static_cast<bool>(session.synchronize_cache()));
  }

  // When
  const Result<FileSystemHandle> mounted = disc.start();

  // Then
  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->continues_journal);
  EXPECT_TRUE(handle->is_writable);
}

// TU-52-111
TEST(MountRecoveryTest, ResolvesBlocksAfterTheReferencesAreCollected) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_NE(leave_candidate(disc, false), 0U);

  // When
  const Result<FileSystemHandle> mounted = disc.start();

  // Then
  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(
      static_cast<bool>(handle->partitions.to_physical(metadata_block(fixture::kFileBlock))));
}

// TU-52-113
TEST(MountRecoveryTest, FailsWhenOnlyTheOverwrittenBlocksMakeTheDiscUnwritable) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_overwrite(disc, fixture::kInnerBlock, 1));

  // When
  const Result<FileSystemHandle> mounted = disc.start(AccessMode::kDefault);

  // Then
  const Error* error = mounted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kJournalNotApplied);
  EXPECT_EQ(disc.rejected(), 0U);
}

// TU-52-114
TEST(MountRecoveryTest, LeavesOutTheOverwrittenBlocksWithPartialRecovery) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_overwrite(disc, fixture::kInnerBlock, 1));

  // When
  Result<FileSystemHandle> mounted = disc.start(disc.options(AccessMode::kDefault, true));

  // Then
  FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
  EXPECT_FALSE(handle->continues_journal);
  EXPECT_EQ(disc.rejected(), 1U);
  ASSERT_TRUE(close_volume(*handle));
  EXPECT_TRUE(disc.unreferenced_blocks().has_value());
}

// TU-52-115
TEST(MountRecoveryTest, KeepsTheNameOfAJournalOfAChangedDiscOnAReadOnlyMount) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(static_cast<bool>(disc.start()));
  {
    const std::vector<std::byte> other(kLogicalBlockSize, std::byte{1});
    DeviceSession session = disc.volume.lock().begin_session("change");
    ASSERT_TRUE(static_cast<bool>(session.write12(fixture::kIntegrityLba + 31, other)));
    ASSERT_TRUE(static_cast<bool>(session.synchronize_cache()));
  }
  ASSERT_TRUE(break_entry(disc, fixture::kInnerBlock));

  // When
  const Result<FileSystemHandle> mounted = disc.start(AccessMode::kDefault);

  // Then
  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_FALSE(handle->is_writable);
  EXPECT_EQ(disc.rejected(), 0U);
}

// ジャーナルを残し、inner の File Entry を壊す
bool leave_journal_on_broken_disc(RecoveryDisc& disc) {
  return static_cast<bool>(disc.start()) && break_entry(disc, fixture::kInnerBlock);
}

// ルートに、"dir" と同じディレクトリを指す "second" を足して記録し、ジャーナルを残す
bool leave_second_name(RecoveryDisc& disc) {
  Result<FileSystemHandle> mounted = disc.start();
  FileSystemHandle* handle = mounted.value_or_null();
  if (handle == nullptr) {
    return false;
  }
  const LogicalBlockAddress root = metadata_block(fixture::kRootBlock);
  const LogicalBlockAddress directory = metadata_block(fixture::kDirBlock);
  CommitRequest request;
  request.directories.push_back(fixture::directory_rewrite(
      root, root,
      {fixture::record_of("dir", directory, fixture::kDirUniqueId, true),
       fixture::record_of("second", directory, fixture::kDirUniqueId, true)}));
  request.next_unique_id = kNewId;
  return commit(*handle, request);
}

ErrorCode code_of(const Result<FileSystemHandle>& mounted) {
  const Error* error = mounted.error_if_failed();
  return error == nullptr ? ErrorCode::kInvalidOption : error->code;
}

// TU-52-117
TEST(MountRecoveryTest, FailsWithoutWritingWhenTheDiscCannotBeWrittenAfterRecovery) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal_on_broken_disc(disc));
  const std::map<std::string, std::string> before = disc.contents();
  disc.faults = {};

  // When
  const Result<FileSystemHandle> mounted = disc.start(AccessMode::kDefault);

  // Then
  const Error* error = mounted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDiscNotRecovered);
  EXPECT_NE(error->detail.find("1 parse failures"), std::string::npos);
  EXPECT_NE(error->detail.find(disc.root().string()), std::string::npos);
  EXPECT_EQ(disc.faults.writes, 0U);
  EXPECT_EQ(disc.contents(), before);
}

// TU-52-118
TEST(MountRecoveryTest, FailsWithTheSameReasonWithReadWrite) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal_on_broken_disc(disc));

  EXPECT_EQ(code_of(disc.start(AccessMode::kReadWrite)), ErrorCode::kDiscNotRecovered);
}

// TU-52-119
TEST(MountRecoveryTest, FailsWithPartialRecoveryWhenTheDiscCannotBeWritten) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal_on_broken_disc(disc));

  EXPECT_EQ(code_of(disc.start(disc.options(AccessMode::kDefault, true))),
            ErrorCode::kDiscNotRecovered);
  EXPECT_EQ(disc.rejected(), 0U);
}

// TU-52-120
TEST(MountRecoveryTest, MountsABrokenDiscReadOnlyOnRequest) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal_on_broken_disc(disc));

  EXPECT_TRUE(static_cast<bool>(disc.start(AccessMode::kReadOnly)));
  EXPECT_EQ(disc.logged("a journal of this disc is left"), 1U);
}

// TU-52-121
TEST(MountRecoveryTest, FailsWhenABrokenJournalIsLeftOnABrokenDisc) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal_on_broken_disc(disc));
  std::ofstream(disc.root() / disc.journals().front() / "disc-00000001.seg", std::ios::trunc)
      << "damaged";

  EXPECT_EQ(code_of(disc.start(AccessMode::kDefault)), ErrorCode::kDiscNotRecovered);
}

// TU-52-122
TEST(MountRecoveryTest, FailsWhenAJournalIsLeftAndTheDriveCannotWrite) {
  // Given: 媒体の種別は答えるが、書き込みの機能を答えないドライブ
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(static_cast<bool>(disc.start()));
  disc.faults.failing_opcode = kGetConfiguration;
  disc.faults.passes_left = 1;

  // When / Then
  EXPECT_EQ(code_of(disc.start(AccessMode::kDefault)), ErrorCode::kDiscNotRecovered);
}

// TU-52-123
TEST(MountRecoveryTest, LeavesASecondNameToBeJudgedAfterReplaying) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_second_name(disc));

  // When
  const Result<FileSystemHandle> mounted = disc.start(AccessMode::kDefault);

  // Then
  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
  ASSERT_EQ(handle->second_names.size(), 1U);
  EXPECT_EQ(handle->second_names.front(), (DirectoryName{.directory = kRootIno, .name = "second"}));
}

// TU-52-124
TEST(MountRecoveryTest, MountsAChangedDiscWithASecondNameReadOnly) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_second_name(disc));
  {
    const std::vector<std::byte> other(kLogicalBlockSize, std::byte{1});
    DeviceSession session = disc.volume.lock().begin_session("change");
    ASSERT_TRUE(static_cast<bool>(session.write12(fixture::kIntegrityLba + 31, other)));
    ASSERT_TRUE(static_cast<bool>(session.synchronize_cache()));
  }

  // When
  const Result<FileSystemHandle> mounted = disc.start(AccessMode::kDefault);

  // Then
  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_FALSE(handle->is_writable);
  EXPECT_EQ(disc.rejected(), 0U);
}

// TU-52-125
TEST(MountRecoveryTest, MountsABrokenDiscReadOnlyWhileAnotherMountUsesTheJournal) {
  // Given
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal_on_broken_disc(disc));
  PosixFileCalls calls;
  Logger quiet;
  JournalStore holder(calls, quiet, disc.root().string(), std::uint64_t{1} << 40U);
  const std::optional<JournalKey> key = journal_key_of_directory(disc.journals().front());
  ASSERT_TRUE(key.has_value());
  const Result<void> held = holder.open(*key, false);
  ASSERT_EQ(held.error_if_failed(), nullptr);

  // When
  const Result<FileSystemHandle> mounted = disc.start(AccessMode::kDefault);

  // Then
  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_FALSE(handle->is_writable);
}

// TU-52-126
TEST(MountRecoveryTest, FailsWhenTheJournalIsFoundOnlyAfterReadingABrokenDisc) {
  // Given: 照合のための読み出しだけが失敗する
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal_on_broken_disc(disc));
  disc.faults.failing_opcode = fixture::kRead10;
  disc.faults.failures_left = 1;

  // When / Then
  EXPECT_EQ(code_of(disc.start(AccessMode::kDefault)), ErrorCode::kDiscNotRecovered);
  EXPECT_EQ(disc.faults.failures_left, 0U);
}

}  // namespace
}  // namespace rurifs
