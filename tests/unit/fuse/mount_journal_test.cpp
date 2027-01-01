#include "rurifs/fuse/mount_journal.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/device/media_probe.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/faulty_file_calls.hpp"
#include "support/fixture/recovery_disc.hpp"
#include "support/fixture/writable_volume.hpp"
#include "support/image/image_builder.hpp"

namespace rurifs {
namespace {

using fixture::FaultyFileCalls;
using fixture::RecoveryDisc;
using fixture::RecoveryMount;

constexpr std::uint8_t kReadTrackInformation = 0x52;

// ボリュームを読む前の照合だけを行う
struct Leftover {
  explicit Leftover(OpticalDevice& device) : lock(device, statistics, logger) {}

  [[nodiscard]] JournalAttempt recover(
      const MountOptions& opts,
      std::unique_ptr<FileCalls> calls = std::make_unique<PosixFileCalls>()) {
    const Result<MediaInfo> media = identify_media(lock, logger);
    const MediaInfo* identified = media.value_or_null();
    if (identified == nullptr) {
      return {};
    }
    RecordedRangeMap range(*identified);
    {
      DeviceSession session = lock.begin_session("range");
      static_cast<void>(range.refresh(session));
    }
    commands_before = statistics.snapshot().commands_issued;
    return recover_leftover_journal(std::move(calls), lock, *identified, range, opts, logger);
  }

  // 照合が発行したコマンドの数
  [[nodiscard]] std::uint64_t commands() const {
    return statistics.snapshot().commands_issued - commands_before;
  }

  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  std::uint64_t commands_before = 0;
};

// マウントしてすぐに止め、ジャーナルを残す
[[nodiscard]] bool leave_journal(RecoveryMount& mount) {
  const Result<FileSystemHandle> mounted = mount.start();
  const FileSystemHandle* handle = mounted.value_or_null();
  return handle != nullptr && handle->journal != nullptr &&
         handle->journal->state() == Journal::State::kActive;
}

// ジャーナルのディスクのログを、読めない中身にする
void damage(const RecoveryMount& mount) {
  std::ofstream(mount.root() / mount.journals().front() / "disc-00000001.seg", std::ios::trunc)
      << "damaged";
}

// ほかの実装が LVID の ECC ブロックを書き換えたディスクにする
[[nodiscard]] bool change_disc(RecoveryDisc& disc) {
  DeviceSession session = disc.volume.lock().begin_session("change");
  return static_cast<bool>(
             session.write12(fixture::kIntegrityLba + kLogicalBlocksPerEccBlock - 1,
                             std::vector<std::byte>(kLogicalBlockSize, std::byte{1}))) &&
         static_cast<bool>(session.synchronize_cache());
}

bool is_not_applied(const Error* error) {
  return error != nullptr && error->code == ErrorCode::kJournalNotApplied;
}

// 置き場所に、ディスクと関係の無い識別鍵のジャーナルを置く
void place_other_journal(const RecoveryMount& mount) {
  std::filesystem::create_directories(mount.root() / std::string(32, '1'));
}

// TU-113-01
TEST(MountJournalTest, ReadsNothingWithoutAnyJournal) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  std::filesystem::create_directories(disc.root());
  Leftover leftover(disc.volume.device());

  const JournalAttempt attempt = leftover.recover(disc.options(AccessMode::kReadWrite));

  EXPECT_FALSE(attempt.journal.has_value());
  EXPECT_EQ(leftover.commands(), 0U);
}

// TU-113-02
TEST(MountJournalTest, FindsNoJournalOfADiscWithoutAVolume) {
  fixture::WritableVolume blank;
  const RecoveryMount mount(blank.device());
  place_other_journal(mount);
  Leftover leftover(blank.device());

  const JournalAttempt attempt = leftover.recover(mount.options(AccessMode::kReadWrite));

  EXPECT_FALSE(attempt.entries.has_value());
  EXPECT_FALSE(attempt.failure.has_value());
}

// TU-113-03
TEST(MountJournalTest, FindsNoJournalOfADiscWithoutAMetadataPartition) {
  ImageOpticalDevice device(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kPhysical).build());
  const RecoveryMount mount(device);
  place_other_journal(mount);
  Leftover leftover(device);

  const JournalAttempt attempt = leftover.recover(mount.options(AccessMode::kReadWrite));

  EXPECT_FALSE(attempt.entries.has_value());
  EXPECT_FALSE(attempt.failure.has_value());
}

// Metadata File と、`both` なら Mirror も読めなくする
[[nodiscard]] bool break_metadata_files(RecoveryDisc& disc, bool both) {
  const std::optional<fixture::MountedVolume> read = disc.volume.mount();
  if (!read.has_value()) {
    return false;
  }
  const MetadataEntries entries = metadata_entries_of(read->layout).value_or(MetadataEntries{});
  ImageOpticalDevice& device = disc.volume.device();
  device.inject_read_error(entries.partition_start + entries.file_block, SenseData{3, 0x11, 0});
  if (both) {
    device.inject_read_error(entries.partition_start + entries.mirror_block, SenseData{3, 0x11, 0});
  }
  return true;
}

// TU-113-04
TEST(MountJournalTest, FindsTheKeyInTheMirror) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  ASSERT_TRUE(break_metadata_files(disc, false));
  Leftover leftover(disc.volume.device());

  const JournalAttempt attempt = leftover.recover(disc.options(AccessMode::kReadWrite));

  ASSERT_TRUE(attempt.journal.has_value());
  EXPECT_TRUE(attempt.journal->recovered.had_leftover);
}

// TU-113-05
TEST(MountJournalTest, FindsNoJournalWithoutAReadableKey) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  ASSERT_TRUE(break_metadata_files(disc, true));
  Leftover leftover(disc.volume.device());

  const JournalAttempt attempt = leftover.recover(disc.options(AccessMode::kReadWrite));

  EXPECT_FALSE(attempt.journal.has_value());
  EXPECT_FALSE(attempt.failure.has_value());
}

// TU-113-06
TEST(MountJournalTest, IgnoresTheJournalOfAnotherDisc) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  place_other_journal(disc);
  Leftover leftover(disc.volume.device());

  const JournalAttempt attempt = leftover.recover(disc.options(AccessMode::kReadWrite));

  EXPECT_TRUE(attempt.entries.has_value());
  EXPECT_FALSE(attempt.journal.has_value());
}

// TU-113-07
TEST(MountJournalTest, PutsTheOverwrittenBlocksIntoTheTable) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  {
    const Result<FileSystemHandle> mounted = disc.start();
    const FileSystemHandle* handle = mounted.value_or_null();
    ASSERT_NE(handle, nullptr);
    const std::vector<std::byte> bytes(kEccBlockSize, std::byte{0xEE});
    const std::vector<EccImage> images{EccImage{.lba = fixture::kMetadataLba, .bytes = bytes}};
    handle->journal->before_overwrite(images);
  }
  Leftover leftover(disc.volume.device());

  const JournalAttempt attempt = leftover.recover(disc.options(AccessMode::kReadWrite));

  ASSERT_TRUE(attempt.journal.has_value());
  DeviceSession session = leftover.lock.begin_session("table");
  ASSERT_EQ(session.recovered().in_order().size(), 1U);
  EXPECT_EQ(session.recovered().in_order().front().lba, fixture::kMetadataLba);
}

// TU-113-27
TEST(MountJournalTest, DoesNotKeepTheRecoveredBlocksOutsideTheTable) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  {
    const Result<FileSystemHandle> mounted = disc.start();
    const FileSystemHandle* handle = mounted.value_or_null();
    ASSERT_NE(handle, nullptr);
    const std::vector<std::byte> bytes(kEccBlockSize, std::byte{0xEE});
    const std::vector<EccImage> images{EccImage{.lba = fixture::kMetadataLba, .bytes = bytes}};
    handle->journal->before_overwrite(images);
  }
  Leftover leftover(disc.volume.device());

  const JournalAttempt attempt = leftover.recover(disc.options(AccessMode::kReadWrite));

  ASSERT_TRUE(attempt.journal.has_value());
  EXPECT_TRUE(attempt.journal->recovered.had_leftover);
  EXPECT_TRUE(attempt.journal->recovered.images.empty());
}

// TU-113-08
TEST(MountJournalTest, RefusesTheJournalInADirectoryOfAnotherUser) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  auto calls = std::make_unique<FaultyFileCalls>();
  calls->pretend_uid(::geteuid() + 1);
  Leftover leftover(disc.volume.device());

  const JournalAttempt attempt =
      leftover.recover(disc.options(AccessMode::kReadWrite), std::move(calls));

  ASSERT_TRUE(attempt.failure.has_value());
  EXPECT_EQ(attempt.failure->code, ErrorCode::kPermissionDenied);
}

// TU-113-09
TEST(MountJournalTest, DoesNotApplyTheJournalInADirectoryItCannotRestrict) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  std::filesystem::permissions(disc.root(), std::filesystem::perms::all);
  auto calls = std::make_unique<FaultyFileCalls>();
  calls->fail(FaultyFileCalls::Call::kChangeMode);
  Leftover leftover(disc.volume.device());

  const JournalAttempt attempt =
      leftover.recover(disc.options(AccessMode::kReadWrite), std::move(calls));

  ASSERT_TRUE(attempt.failure.has_value());
  EXPECT_EQ(attempt.failure->code, ErrorCode::kJournalNotApplied);
}

// TU-113-10
TEST(MountJournalTest, RecoversTheJournalOfABdR) {
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  RecoveryMount mount(volume.device());
  ASSERT_TRUE(leave_journal(mount));
  Leftover leftover(volume.device());

  const JournalAttempt attempt = leftover.recover(mount.options(AccessMode::kReadWrite));

  EXPECT_FALSE(attempt.failure.has_value());
  ASSERT_TRUE(attempt.journal.has_value());
  ASSERT_TRUE(attempt.journal->recovered.disc_state.has_value());
  EXPECT_TRUE(attempt.journal->recovered.disc_state->recorded_blocks.has_value());
}

// TU-113-11
TEST(MountJournalTest, DoesNotApplyTheJournalOfABdRWhoseTracksCannotBeRead) {
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  RecoveryMount mount(volume.device());
  ASSERT_TRUE(leave_journal(mount));
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kReadTrackInformation,
                                                         .lba = std::nullopt,
                                                         .skip_count = 0,
                                                         .fire_count = 1000,
                                                         .sense = SenseData{3, 0x11, 0}});
  Leftover leftover(volume.device());

  const JournalAttempt attempt = leftover.recover(mount.options(AccessMode::kReadWrite));

  ASSERT_TRUE(attempt.failure.has_value());
  EXPECT_EQ(attempt.failure->code, ErrorCode::kJournalNotApplied);
}

// TU-113-12
TEST(MountJournalTest, FailsToMountWithADamagedJournal) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  damage(disc);
  const std::vector<std::string> before = disc.journals();
  disc.faults = {};

  const Result<FileSystemHandle> mounted = disc.start();

  EXPECT_TRUE(is_not_applied(mounted.error_if_failed()));
  EXPECT_EQ(disc.journals(), before);
  EXPECT_EQ(disc.faults.writes, 0U);
}

// TU-113-13
TEST(MountJournalTest, SetsADamagedJournalAsideWithPartialRecovery) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  damage(disc);

  const Result<FileSystemHandle> mounted = disc.start(disc.options(AccessMode::kReadWrite, true));

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  ASSERT_NE(handle->journal, nullptr);
  EXPECT_EQ(handle->journal->state(), Journal::State::kActive);
  EXPECT_EQ(disc.rejected(), 1U);
  EXPECT_EQ(disc.journals().size(), 2U);
  EXPECT_EQ(disc.logged("The journal is kept as"), 1U);
}

// TU-113-14
TEST(MountJournalTest, FailsWhenADamagedJournalCannotBeSetAside) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root ignores the permissions";
  }
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  damage(disc);
  RecoveryMount::protect(disc.root());

  const Result<FileSystemHandle> mounted = disc.start(disc.options(AccessMode::kReadWrite, true));

  EXPECT_TRUE(is_not_applied(mounted.error_if_failed()));
}

// TU-113-15
TEST(MountJournalTest, RefusesADirectoryOfAnotherUserWithPartialRecovery) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  auto calls = std::make_unique<FaultyFileCalls>();
  calls->pretend_uid(::geteuid() + 1);
  Leftover leftover(disc.volume.device());
  const MountOptions opts = disc.options(AccessMode::kReadWrite, true);
  JournalAttempt attempt = leftover.recover(opts, std::move(calls));

  const Result<std::optional<PreparedJournal>> settled =
      settle_journal(std::move(attempt), leftover.lock, opts, VolumeLayout{}, false, disc.logger());

  const Error* error = settled.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kPermissionDenied);
  EXPECT_EQ(disc.rejected(), 0U);
}

// TU-113-24
TEST(MountJournalTest, SetsAsideAJournalThatWasNotOpened) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  const std::optional<fixture::MountedVolume> read = disc.volume.mount();
  ASSERT_TRUE(read.has_value());
  std::filesystem::permissions(disc.root(), std::filesystem::perms::all);
  auto calls = std::make_unique<FaultyFileCalls>();
  calls->fail(FaultyFileCalls::Call::kChangeMode);
  Leftover leftover(disc.volume.device());
  const MountOptions opts = disc.options(AccessMode::kReadWrite, true);
  JournalAttempt attempt = leftover.recover(opts, std::move(calls));
  ASSERT_TRUE(attempt.failure.has_value());

  const Result<std::optional<PreparedJournal>> settled =
      settle_journal(std::move(attempt), leftover.lock, opts, read->layout, false, disc.logger());

  const std::optional<PreparedJournal>* journal = settled.value_or_null();
  ASSERT_NE(journal, nullptr);
  EXPECT_TRUE(journal->has_value());
  EXPECT_EQ(disc.rejected(), 1U);
}

// TU-113-16
TEST(MountJournalTest, SetsTheJournalOfAChangedDiscAside) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  ASSERT_TRUE(change_disc(disc));

  const Result<FileSystemHandle> mounted = disc.start();

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_FALSE(handle->continues_journal);
  ASSERT_NE(handle->journal, nullptr);
  EXPECT_EQ(handle->journal->state(), Journal::State::kActive);
  EXPECT_EQ(disc.rejected(), 1U);
}

// TU-113-17
TEST(MountJournalTest, MountsWithoutAJournalWhenThatOfAChangedDiscCannotBeSetAside) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root ignores the permissions";
  }
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  ASSERT_TRUE(change_disc(disc));
  RecoveryMount::protect(disc.root());

  const Result<FileSystemHandle> mounted = disc.start();

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_TRUE(handle->is_writable);
  EXPECT_EQ(handle->journal, nullptr);
  EXPECT_EQ(disc.logged("cannot be set aside"), 1U);
}

// TU-113-18
TEST(MountJournalTest, FailsWhenAJournalWasNotCheckedBeforeTheVolumeWasRead) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  const std::optional<fixture::MountedVolume> read = disc.volume.mount();
  ASSERT_TRUE(read.has_value());

  const Result<std::optional<PreparedJournal>> settled =
      settle_journal(JournalAttempt{}, disc.volume.lock(), disc.options(AccessMode::kReadWrite),
                     read->layout, false, disc.logger());

  EXPECT_TRUE(is_not_applied(settled.error_if_failed()));
}

const ReplayOutcome kOneFailed{.is_complete = true,
                               .failed = 1,
                               .first_failure = "cannot replay the journal record 7",
                               .second_names = {}};

// TU-113-19
TEST(MountJournalTest, FailsWhenARecordCannotBeReplayed) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  const std::filesystem::path journal = disc.root() / disc.journals().front();
  const auto files = [&journal] {
    return std::distance(std::filesystem::directory_iterator(journal),
                         std::filesystem::directory_iterator{});
  };
  const std::ptrdiff_t before = files();

  const Result<FileSystemHandle> mounted =
      disc.start(disc.options(AccessMode::kReadWrite), kOneFailed);

  const Error* error = mounted.error_if_failed();
  ASSERT_TRUE(is_not_applied(error));
  EXPECT_NE(error->detail.find("journal record 7"), std::string::npos);
  EXPECT_NE(error->detail.find(disc.root().string()), std::string::npos);
  EXPECT_EQ(files(), before);
  EXPECT_EQ(disc.journals().size(), 1U);
}

// TU-113-20
TEST(MountJournalTest, KeepsTheJournalAndContinuesWithPartialRecovery) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));

  const Result<FileSystemHandle> mounted =
      disc.start(disc.options(AccessMode::kReadWrite, true), kOneFailed);

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->journal->state(), Journal::State::kActive);
  EXPECT_TRUE(handle->continues_journal);
  EXPECT_EQ(disc.rejected(), 1U);
  EXPECT_EQ(disc.logged("the journal is kept as"), 1U);
}

// TU-113-21
TEST(MountJournalTest, FailsWhenTheJournalCannotBeKept) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root ignores the permissions";
  }
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  RecoveryMount::protect(disc.root());

  const Result<FileSystemHandle> mounted =
      disc.start(disc.options(AccessMode::kReadWrite, true), kOneFailed);

  EXPECT_TRUE(is_not_applied(mounted.error_if_failed()));
}

// TU-113-22
TEST(MountJournalTest, StopsTheJournalAfterAPartialReplay) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));

  const Result<FileSystemHandle> mounted = disc.start(
      disc.options(AccessMode::kReadWrite, true),
      ReplayOutcome{
          .is_complete = false, .failed = 1, .first_failure = "no room", .second_names = {}});

  const FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->journal->state(), Journal::State::kStopped);
}

// TU-113-23
TEST(MountJournalTest, DoesNotStartAJournalWithoutAKey) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  Result<FileSystemHandle> mounted = disc.open(disc.options(AccessMode::kReadWrite));
  FileSystemHandle* handle = mounted.value_or_null();
  ASSERT_NE(handle, nullptr);
  handle->journal_key.reset();

  const Result<void> started =
      start_journal(*handle, {}, disc.options(AccessMode::kReadWrite), disc.logger());

  EXPECT_TRUE(static_cast<bool>(started));
  EXPECT_TRUE(disc.journals().empty());
}

// 変更を戻した後も、ルートの "second" が 2 つ目の名前のまま残った結果
ReplayOutcome with_a_second_name() {
  ReplayOutcome outcome;
  outcome.second_names = {DirectoryName{.directory = kRootIno, .name = "second"}};
  return outcome;
}

void expect_not_recovered(bool recovers_partially) {
  RecoveryDisc disc;
  ASSERT_TRUE(disc.is_ready());
  ASSERT_TRUE(leave_journal(disc));
  const std::map<std::string, std::string> before = disc.contents();

  const Result<FileSystemHandle> mounted =
      disc.start(disc.options(AccessMode::kReadWrite, recovers_partially), with_a_second_name());

  const Error* error = mounted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDiscNotRecovered);
  EXPECT_NE(error->detail.find(disc.root().string()), std::string::npos);
  EXPECT_EQ(disc.contents(), before);
}

// TU-113-25
TEST(MountJournalTest, FailsWhenASecondNameIsLeftAfterReplaying) { expect_not_recovered(false); }

// TU-113-26
TEST(MountJournalTest, FailsWithPartialRecoveryWhenASecondNameIsLeft) {
  expect_not_recovered(true);
}

}  // namespace
}  // namespace rurifs
