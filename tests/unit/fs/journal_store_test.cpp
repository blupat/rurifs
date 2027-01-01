#include "rurifs/fs/journal_store.hpp"

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "support/fixture/faulty_file_calls.hpp"

namespace rurifs {
namespace {

using fixture::FaultyFileCalls;
using Call = FaultyFileCalls::Call;

constexpr std::uint64_t kLarge = std::uint64_t{1} << 40U;
constexpr std::uint64_t kSmallSegment = 256;

JournalKey key_of(std::uint8_t value) {
  JournalKey key{};
  key.fill(std::byte{value});
  return key;
}

std::vector<std::byte> record_of(std::size_t size) {
  return std::vector<std::byte>(size, std::byte{7});
}

// `size` バイトのレコード 1 件を追記する
Result<bool> append_to(JournalStore& journal, JournalLog log, std::size_t size,
                       std::uint64_t sequence) {
  const std::vector<std::byte> record = record_of(size);
  return journal.append(log, std::array{std::span<const std::byte>{record}}, sequence);
}

template <typename Value>
bool succeeded(const Result<Value>& result) {
  return result.error_if_failed() == nullptr;
}

template <typename Value>
bool failed(const Result<Value>& result) {
  return result.error_if_failed() != nullptr;
}

class JournalStoreTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-journal-store-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    base_ = pattern;
    root_ = (base_ / "state" / "rurifs").string();
  }

  void TearDown() override {
    std::filesystem::permissions(base_, std::filesystem::perms::owner_all);
    std::filesystem::remove_all(base_);
  }

  [[nodiscard]] JournalStore store(std::uint64_t limit = kLarge,
                                   std::uint64_t segment = kSmallSegment) {
    return {calls_, logger_, root_, limit, segment};
  }

  [[nodiscard]] std::filesystem::path journal_of(const JournalKey& key) const {
    return std::filesystem::path(root_) / journal_key_name(key);
  }

  // 置き場所を用意し、識別鍵 1 のジャーナルを開いて変更のログを始めたもの
  static void open_started(JournalStore& opened) {
    ASSERT_TRUE(succeeded(opened.prepare_root()));
    ASSERT_TRUE(succeeded(opened.open(key_of(1), true)));
    const Result<bool> started = opened.start_log(JournalLog::kChanges, 1);
    ASSERT_NE(started.value_or_null(), nullptr);
    ASSERT_TRUE(*started.value_or_null());
  }

  // 使っていないジャーナルを置く（`bytes` バイトのファイル 1 つ）
  void place_unused(const JournalKey& key, std::size_t bytes) {
    std::filesystem::create_directories(journal_of(key));
    std::ofstream(journal_of(key) / "changes-00000001.seg") << std::string(bytes, 'x');
  }

  FaultyFileCalls calls_;
  Logger logger_;
  std::filesystem::path base_;
  std::string root_;
};

// TU-101-01
TEST_F(JournalStoreTest, CreatesAMissingRootAndItsParents) {
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  const auto perms = std::filesystem::status(root_).permissions();
  EXPECT_EQ(perms & std::filesystem::perms::all, std::filesystem::perms::owner_all);
}

// TU-101-02
TEST_F(JournalStoreTest, KeepsARootWritableOnlyByItsOwner) {
  std::filesystem::create_directories(root_);
  std::filesystem::permissions(
      root_, std::filesystem::perms::owner_all | std::filesystem::perms::group_read);
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  EXPECT_EQ(std::filesystem::status(root_).permissions() & std::filesystem::perms::group_read,
            std::filesystem::perms::group_read);
  EXPECT_EQ(calls_.count(Call::kChangeMode), 0U);
}

// TU-101-03
TEST_F(JournalStoreTest, RestrictsARootWritableByOthers) {
  std::filesystem::create_directories(root_);
  std::filesystem::permissions(root_, std::filesystem::perms::all);
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  EXPECT_EQ(std::filesystem::status(root_).permissions() & std::filesystem::perms::all,
            std::filesystem::perms::owner_all);
}

// TU-101-04
TEST_F(JournalStoreTest, RefusesARootOwnedByAnotherUser) {
  std::filesystem::create_directories(root_);
  calls_.pretend_uid(::geteuid() + 1);
  JournalStore journal = store();
  const Result<void> prepared = journal.prepare_root();
  const Error* error = prepared.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kPermissionDenied);
}

// TU-101-05
TEST_F(JournalStoreTest, RefusesARootThatIsAFile) {
  std::filesystem::create_directories(std::filesystem::path(root_).parent_path());
  std::ofstream(root_) << "x";
  JournalStore journal = store();
  const Result<void> prepared = journal.prepare_root();
  const Error* error = prepared.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kHostIo);
}

// TU-101-06
TEST_F(JournalStoreTest, FailsWhenTheRootCannotBeCreated) {
  calls_.fail(Call::kMakeDirectory);
  JournalStore journal = store();
  const Result<void> prepared = journal.prepare_root();
  const Error* error = prepared.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kHostIo);
}

// TU-101-07
TEST_F(JournalStoreTest, FailsWhenTheRootCannotBeRestricted) {
  std::filesystem::create_directories(root_);
  std::filesystem::permissions(root_, std::filesystem::perms::all);
  calls_.fail(Call::kChangeMode);
  JournalStore journal = store();
  const Result<void> prepared = journal.prepare_root();
  EXPECT_NE(prepared.error_if_failed(), nullptr);
}

// TU-101-08
TEST_F(JournalStoreTest, ReportsWhetherAJournalExists) {
  place_unused(key_of(2), 1);
  JournalStore journal = store();
  EXPECT_TRUE(journal.has_journal(key_of(2)));
  EXPECT_FALSE(journal.has_journal(key_of(3)));
}

// TU-101-09
TEST_F(JournalStoreTest, ReadsBackWhatWasAppended) {
  JournalStore journal = store();
  open_started(journal);
  const Result<bool> appended = append_to(journal, JournalLog::kChanges, 16, 1);
  ASSERT_NE(appended.value_or_null(), nullptr);
  EXPECT_TRUE(*appended.value_or_null());
  Result<std::vector<std::vector<std::byte>>> read = journal.read_log(JournalLog::kChanges);
  const std::vector<std::vector<std::byte>>* segments = read.value_or_null();
  ASSERT_NE(segments, nullptr);
  ASSERT_EQ(segments->size(), 1U);
  EXPECT_EQ(segments->front().size(), kSegmentHeaderBytes + 16);
  const auto perms = std::filesystem::status(journal_of(key_of(1))).permissions();
  EXPECT_EQ(perms & std::filesystem::perms::all, std::filesystem::perms::owner_all);
}

// TU-101-10
TEST_F(JournalStoreTest, RefusesAJournalThatAnotherMountUses) {
  JournalStore first = store();
  open_started(first);
  JournalStore second = store();
  const Result<void> opened = second.open(key_of(1), false);
  const Error* error = opened.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kHostIo);
}

// TU-101-11
TEST_F(JournalStoreTest, FailsToOpenAMissingJournalWithoutCreatingIt) {
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  const Result<void> opened = journal.open(key_of(1), false);
  EXPECT_NE(opened.error_if_failed(), nullptr);
}

// TU-101-12
TEST_F(JournalStoreTest, FailsWhenTheJournalDirectoryCannotBeCreated) {
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  calls_.fail(Call::kMakeDirectory);
  const Result<void> opened = journal.open(key_of(1), true);
  EXPECT_NE(opened.error_if_failed(), nullptr);
}

// TU-101-13
TEST_F(JournalStoreTest, MovesToTheNextSegmentWhenTheSegmentIsFull) {
  JournalStore journal = store();
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 1)));
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 2)));
  EXPECT_EQ(journal.current_segment(JournalLog::kChanges), 2U);
  EXPECT_TRUE(std::filesystem::exists(journal_of(key_of(1)) / "changes-00000002.seg"));
}

// TU-101-14
TEST_F(JournalStoreTest, RefusesToAppendBeyondTheLimit) {
  JournalStore journal = store(200);
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 1)));
  const Result<bool> appended = append_to(journal, JournalLog::kChanges, 160, 2);
  ASSERT_NE(appended.value_or_null(), nullptr);
  EXPECT_FALSE(*appended.value_or_null());
}

// TU-101-15
TEST_F(JournalStoreTest, RemovesTheOldestUnusedJournalToMakeRoom) {
  place_unused(key_of(2), 400);
  std::filesystem::last_write_time(
      journal_of(key_of(2)) / "changes-00000001.seg",
      std::filesystem::file_time_type::clock::now() - std::chrono::hours{2});
  place_unused(key_of(3), 400);
  JournalStore journal = store(1000);
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 1)));
  const Result<bool> appended = append_to(journal, JournalLog::kChanges, 160, 2);
  ASSERT_NE(appended.value_or_null(), nullptr);
  EXPECT_TRUE(*appended.value_or_null());
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(2))));
  EXPECT_TRUE(std::filesystem::exists(journal_of(key_of(3))));
}

// TU-101-16
TEST_F(JournalStoreTest, KeepsAJournalThatAnotherMountUses) {
  JournalStore other = store();
  ASSERT_TRUE(succeeded(other.prepare_root()));
  ASSERT_TRUE(succeeded(other.open(key_of(2), true)));
  ASSERT_TRUE(succeeded(other.start_log(JournalLog::kChanges, 1)));
  ASSERT_TRUE(succeeded(append_to(other, JournalLog::kChanges, 150, 1)));
  JournalStore journal = store(250);
  open_started(journal);
  const Result<bool> appended = append_to(journal, JournalLog::kChanges, 240, 1);
  ASSERT_NE(appended.value_or_null(), nullptr);
  EXPECT_FALSE(*appended.value_or_null());
  EXPECT_TRUE(std::filesystem::exists(journal_of(key_of(2))));
}

// TU-101-17
TEST_F(JournalStoreTest, MakesRoomWhenTheJournalStarts) {
  place_unused(key_of(2), 400);
  JournalStore journal = store(300);
  open_started(journal);
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(2))));
}

// TU-101-18
TEST_F(JournalStoreTest, FailsWhenAnUnusedJournalCannotBeRemoved) {
  place_unused(key_of(2), 400);
  JournalStore journal = store(300);
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  ASSERT_TRUE(succeeded(journal.open(key_of(1), true)));
  calls_.fail(Call::kRemoveFile);
  EXPECT_TRUE(failed(journal.start_log(JournalLog::kChanges, 1)));
}

// TU-101-39
TEST_F(JournalStoreTest, RefusesToStartBeyondTheLimit) {
  JournalStore other = store();
  ASSERT_TRUE(succeeded(other.prepare_root()));
  ASSERT_TRUE(succeeded(other.open(key_of(2), true)));
  ASSERT_TRUE(succeeded(other.start_log(JournalLog::kChanges, 1)));
  ASSERT_TRUE(succeeded(append_to(other, JournalLog::kChanges, 160, 1)));
  JournalStore journal = store(100);
  ASSERT_TRUE(succeeded(journal.open(key_of(1), true)));
  const Result<bool> started = journal.start_log(JournalLog::kChanges, 1);
  ASSERT_NE(started.value_or_null(), nullptr);
  EXPECT_FALSE(*started.value_or_null());
}

// TU-101-19
TEST_F(JournalStoreTest, KeepsTheDiscLogBeyondTheLimit) {
  JournalStore journal = store(300);
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  ASSERT_TRUE(succeeded(journal.open(key_of(1), true)));
  ASSERT_TRUE(succeeded(journal.start_log(JournalLog::kDisc, 1)));
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kDisc, 160, 1)));
  const Result<bool> appended = append_to(journal, JournalLog::kDisc, 160, 2);
  ASSERT_NE(appended.value_or_null(), nullptr);
  EXPECT_TRUE(*appended.value_or_null());
}

// TU-101-20
TEST_F(JournalStoreTest, SynchronizesTheSegmentsAndTheDirectoryOnce) {
  JournalStore journal = store();
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 1)));
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 2)));
  ASSERT_TRUE(succeeded(journal.sync(JournalLog::kChanges)));
  EXPECT_EQ(calls_.count(Call::kSync), 3U);
  ASSERT_TRUE(succeeded(journal.sync(JournalLog::kChanges)));
  EXPECT_EQ(calls_.count(Call::kSync), 3U);
}

// TU-101-21
TEST_F(JournalStoreTest, FailsWhenTheSegmentCannotBeSynchronized) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kSync);
  EXPECT_TRUE(failed(journal.sync(JournalLog::kChanges)));
}

// TU-101-22
TEST_F(JournalStoreTest, FailsWhenTheDirectoryCannotBeSynchronized) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kSync, 1);
  EXPECT_TRUE(failed(journal.sync(JournalLog::kChanges)));
}

// TU-101-23
TEST_F(JournalStoreTest, FailsWhenTheDirectoryCannotBeOpenedToSynchronize) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kOpen);
  EXPECT_TRUE(failed(journal.sync(JournalLog::kChanges)));
}

// TU-101-24
TEST_F(JournalStoreTest, RemovesTheSegmentsBeforeANumber) {
  JournalStore journal = store();
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 1)));
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 2)));
  ASSERT_TRUE(succeeded(journal.remove_segments_before(JournalLog::kChanges, 2)));
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1)) / "changes-00000001.seg"));
  Result<std::vector<std::vector<std::byte>>> read = journal.read_log(JournalLog::kChanges);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(read.value_or_null()->size(), 1U);
}

// TU-101-25
TEST_F(JournalStoreTest, FailsWhenASegmentCannotBeRemoved) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kRemoveFile);
  EXPECT_TRUE(failed(journal.remove_segments_before(JournalLog::kChanges, 2)));
}

// TU-101-26
TEST_F(JournalStoreTest, RenamesARejectedJournal) {
  JournalStore journal = store();
  open_started(journal);
  Result<std::string> rejected = journal.reject(key_of(1));
  const std::string* path = rejected.value_or_null();
  ASSERT_NE(path, nullptr);
  EXPECT_TRUE(std::filesystem::exists(*path));
  EXPECT_NE(path->find(".rejected-"), std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-101-27
TEST_F(JournalStoreTest, FailsWhenARejectedJournalCannotBeRenamed) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kRename);
  EXPECT_TRUE(failed(journal.reject(key_of(1))));
}

// TU-101-28
TEST_F(JournalStoreTest, RemovesTheJournal) {
  JournalStore journal = store();
  open_started(journal);
  ASSERT_TRUE(succeeded(journal.remove()));
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-101-29
TEST_F(JournalStoreTest, FailsWhenTheJournalDirectoryCannotBeRemoved) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kRemoveDirectory);
  EXPECT_TRUE(failed(journal.remove()));
}

// TU-101-30
TEST_F(JournalStoreTest, FailsWhenASegmentCannotBeOpenedToRead) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kOpen);
  EXPECT_TRUE(failed(journal.read_log(JournalLog::kChanges)));
}

// TU-101-31
TEST_F(JournalStoreTest, FailsWhenASegmentCannotBeRead) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kRead);
  EXPECT_TRUE(failed(journal.read_log(JournalLog::kChanges)));
}

// TU-101-32
TEST_F(JournalStoreTest, FailsWhenARecordCannotBeWritten) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kWrite);
  EXPECT_TRUE(failed(append_to(journal, JournalLog::kChanges, 8, 1)));
}

// TU-101-33
TEST_F(JournalStoreTest, FailsWhenANewSegmentCannotBeCreated) {
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  ASSERT_TRUE(succeeded(journal.open(key_of(1), true)));
  calls_.fail(Call::kOpen);
  EXPECT_TRUE(failed(journal.start_log(JournalLog::kChanges, 1)));
}

// TU-101-34
TEST_F(JournalStoreTest, FailsWhenTheNextSegmentCannotBeCreated) {
  JournalStore journal = store();
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 1)));
  calls_.fail(Call::kOpen);
  EXPECT_TRUE(failed(append_to(journal, JournalLog::kChanges, 160, 2)));
}

// TU-101-35
TEST_F(JournalStoreTest, FailsWhenTheLockCannotBeTaken) {
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.prepare_root()));
  calls_.fail(Call::kLock);
  EXPECT_TRUE(failed(journal.open(key_of(1), true)));
}

// TU-101-36
TEST_F(JournalStoreTest, ContinuesAfterTheExistingSegments) {
  {
    JournalStore first = store();
    open_started(first);
  }
  std::ofstream(journal_of(key_of(1)) / "changes-x.seg") << "x";
  std::ofstream(journal_of(key_of(1)) / "changes-.seg") << "x";
  std::ofstream(journal_of(key_of(1)) / "changes-1.tmp") << "x";
  std::ofstream(journal_of(key_of(1)) / "changes-1x.seg") << "x";
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.open(key_of(1), false)));
  EXPECT_EQ(journal.current_segment(JournalLog::kChanges), 1U);
  ASSERT_TRUE(succeeded(journal.start_log(JournalLog::kChanges, 5)));
  EXPECT_EQ(journal.current_segment(JournalLog::kChanges), 2U);
}

// TU-101-37
TEST_F(JournalStoreTest, ReadsAJournalWithoutTakingItsLock) {
  JournalStore first = store();
  open_started(first);
  JournalStore reader = store();
  reader.open_for_reading(journal_of(key_of(1)).string(), key_of(1));
  Result<std::vector<std::vector<std::byte>>> read = reader.read_log(JournalLog::kChanges);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_EQ(read.value_or_null()->size(), 1U);
  EXPECT_EQ(reader.directory(), journal_of(key_of(1)).string());
}

// TU-101-38
TEST_F(JournalStoreTest, FindsNoSegmentsWhenTheDirectoryCannotBeListed) {
  JournalStore first = store();
  open_started(first);
  calls_.fail(Call::kOpenDirectory);
  JournalStore reader = store();
  reader.open_for_reading(journal_of(key_of(1)).string(), key_of(1));
  Result<std::vector<std::vector<std::byte>>> read = reader.read_log(JournalLog::kChanges);
  ASSERT_NE(read.value_or_null(), nullptr);
  EXPECT_TRUE(read.value_or_null()->empty());
}

// このプロセスが開いているファイルの数
std::size_t open_file_count() {
  std::size_t count = 0;
  for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
    static_cast<void>(entry);
    ++count;
  }
  return count;
}

// TU-101-40
TEST_F(JournalStoreTest, ClosesTheSegmentsItRemovesWithoutSynchronizing) {
  JournalStore journal = store();
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 1)));
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 2)));
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 3)));
  ASSERT_EQ(journal.current_segment(JournalLog::kChanges), 3U);
  const std::size_t before = open_file_count();

  ASSERT_TRUE(succeeded(journal.remove_segments_before(JournalLog::kChanges, 3)));

  EXPECT_EQ(open_file_count(), before - 2);
  EXPECT_TRUE(succeeded(journal.sync(JournalLog::kChanges)));
}

// TU-101-41
TEST_F(JournalStoreTest, ClosesTheCurrentSegmentWhenItIsRemoved) {
  JournalStore journal = store();
  open_started(journal);
  const std::size_t before = open_file_count();

  ASSERT_TRUE(succeeded(journal.remove_segments_before(JournalLog::kChanges, 2)));

  EXPECT_EQ(open_file_count(), before - 1);
  EXPECT_TRUE(succeeded(journal.start_log(JournalLog::kChanges, 2)));
}

// TU-101-42
TEST_F(JournalStoreTest, RemovesUnusedJournalsUntilBelowTheLimit) {
  place_unused(key_of(2), 400);
  place_unused(key_of(3), 400);
  JournalStore journal = store(300);

  open_started(journal);

  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(2))));
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(3))));
}

// TU-101-43
TEST_F(JournalStoreTest, RestrictsTheRootWithoutLoggingBelowTheWarningLevel) {
  std::filesystem::create_directories(root_);
  std::filesystem::permissions(root_, std::filesystem::perms::all);
  logger_.set_level(LogLevel::kError);
  JournalStore journal = store();

  ASSERT_TRUE(succeeded(journal.prepare_root()));

  EXPECT_EQ(std::filesystem::status(root_).permissions() & std::filesystem::perms::all,
            std::filesystem::perms::owner_all);
}

// TU-101-44
TEST_F(JournalStoreTest, FailsToMoveToTheNextSegmentWhenAnUnusedJournalCannotBeRemoved) {
  JournalStore journal = store(300);
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 160, 1)));
  place_unused(key_of(2), 400);
  calls_.fail(Call::kRemoveFile);

  const Result<bool> appended = append_to(journal, JournalLog::kChanges, 160, 2);

  EXPECT_TRUE(failed(appended));
}

// TU-101-45
TEST_F(JournalStoreTest, RemovesTheLastSegmentOfAReopenedJournal) {
  {
    JournalStore first = store();
    open_started(first);
  }
  JournalStore journal = store();
  ASSERT_TRUE(succeeded(journal.open(key_of(1), false)));

  ASSERT_TRUE(succeeded(journal.remove_segments_before(JournalLog::kChanges, 2)));

  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1)) / "changes-00000001.seg"));
}

// TU-101-46
TEST_F(JournalStoreTest, FindsAnyJournalOfTheRoot) {
  place_unused(key_of(2), 10);

  EXPECT_TRUE(store().has_any_journal());
}

// TU-101-47
TEST_F(JournalStoreTest, IgnoresNamesThatAreNotAKey) {
  std::filesystem::create_directories(journal_of(key_of(2)).string() + ".rejected-20261228");
  std::ofstream(std::filesystem::path(root_) / std::string(32, 'z')) << "x";

  EXPECT_FALSE(store().has_any_journal());
}

// TU-101-48
TEST_F(JournalStoreTest, FindsNoJournalWithoutARoot) { EXPECT_FALSE(store().has_any_journal()); }

// TU-101-49
TEST_F(JournalStoreTest, TellsThatAnotherMountUsesTheJournal) {
  JournalStore holder = store();
  open_started(holder);
  JournalStore journal = store();

  ASSERT_TRUE(failed(journal.open(key_of(1), false)));

  EXPECT_TRUE(journal.is_used_elsewhere());
}

// TU-101-50
TEST_F(JournalStoreTest, TellsAnUnopenableLockFromAUsedOne) {
  place_unused(key_of(1), 10);
  calls_.fail(Call::kOpen);
  JournalStore journal = store();

  ASSERT_TRUE(failed(journal.open(key_of(1), false)));

  EXPECT_FALSE(journal.is_used_elsewhere());
}

// TU-101-51
TEST_F(JournalStoreTest, KeepsACopyOfBothLogs) {
  JournalStore journal = store();
  open_started(journal);
  ASSERT_TRUE(succeeded(journal.start_log(JournalLog::kDisc, 1)));

  const Result<std::string> kept = journal.keep_copy();

  const std::string* name = kept.value_or_null();
  ASSERT_NE(name, nullptr);
  EXPECT_EQ(std::filesystem::status(*name).permissions() & std::filesystem::perms::all,
            std::filesystem::perms::owner_all);
  for (const std::string segment : {"changes-00000001.seg", "disc-00000001.seg"}) {
    EXPECT_TRUE(std::filesystem::equivalent(std::filesystem::path(*name) / segment,
                                            journal_of(key_of(1)) / segment));
  }
}

// TU-101-52
TEST_F(JournalStoreTest, FailsToKeepACopyWithoutADirectory) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kMakeDirectory);

  EXPECT_TRUE(failed(journal.keep_copy()));
}

// TU-101-53
TEST_F(JournalStoreTest, FailsToKeepACopyThatCannotBeLinked) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kLink);

  EXPECT_TRUE(failed(journal.keep_copy()));
}

// TU-101-54
TEST_F(JournalStoreTest, CountsAKeptCopyOnceForTheLimit) {
  JournalStore journal = store(1000, 4096);
  open_started(journal);
  ASSERT_TRUE(succeeded(append_to(journal, JournalLog::kChanges, 700, 1)));
  const Result<std::string> kept = journal.keep_copy();
  ASSERT_NE(kept.value_or_null(), nullptr);

  const Result<bool> started = journal.start_log(JournalLog::kChanges, 2);

  ASSERT_NE(started.value_or_null(), nullptr);
  EXPECT_TRUE(*started.value_or_null());
  EXPECT_TRUE(std::filesystem::exists(*kept.value_or_null()));
}

// TU-101-55
TEST_F(JournalStoreTest, ContinuesARecordThatWasWrittenPartly) {
  // Given
  JournalStore journal = store();
  open_started(journal);
  const std::array<std::byte, 4> first{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
  const std::array<std::byte, 1> second{std::byte{5}};
  const std::array<std::byte, 5> third{std::byte{6}, std::byte{7}, std::byte{8}, std::byte{9},
                                       std::byte{10}};
  calls_.limit_write(3);

  // When
  ASSERT_TRUE(succeeded(journal.append(
      JournalLog::kChanges, std::array<std::span<const std::byte>, 3>{first, second, third}, 1)));

  // Then
  Result<std::vector<std::vector<std::byte>>> read = journal.read_log(JournalLog::kChanges);
  const std::vector<std::vector<std::byte>>* segments = read.value_or_null();
  ASSERT_NE(segments, nullptr);
  ASSERT_EQ(segments->front().size(), kSegmentHeaderBytes + 10);
  for (std::size_t index = 0; index < 10; ++index) {
    EXPECT_EQ(segments->front()[kSegmentHeaderBytes + index], static_cast<std::byte>(index + 1));
  }
}

// TU-101-56
TEST_F(JournalStoreTest, FailsWhenTheSecondPartCannotBeWritten) {
  JournalStore journal = store();
  open_started(journal);
  calls_.fail(Call::kWrite, calls_.count(Call::kWrite) + 1);
  const std::vector<std::byte> part = record_of(8);
  const Result<bool> appended = journal.append(
      JournalLog::kChanges, std::array<std::span<const std::byte>, 2>{part, part}, 1);
  const Error* error = appended.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kHostIo);
}

// TU-101-57
TEST_F(JournalStoreTest, MovesToTheNextSegmentByTheTotalOfTheParts) {
  JournalStore journal = store();
  open_started(journal);
  const std::vector<std::byte> part = record_of(100);
  ASSERT_TRUE(succeeded(journal.append(JournalLog::kChanges,
                                       std::array<std::span<const std::byte>, 2>{part, part}, 1)));
  EXPECT_EQ(journal.segments(JournalLog::kChanges).size(), 2U);
}

}  // namespace
}  // namespace rurifs
