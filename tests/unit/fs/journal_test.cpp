#include "rurifs/fs/journal.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "rurifs/common/checksum.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "support/fixture/faulty_file_calls.hpp"

namespace rurifs {
namespace {

using fixture::FaultyFileCalls;
using Call = FaultyFileCalls::Call;
using Clock = Journal::Clock;

constexpr std::uint64_t kLarge = std::uint64_t{1} << 40U;
constexpr std::uint64_t kSmallSegment = 256;
constexpr Lba kWatched = 64;

JournalKey key_of(std::uint8_t value) {
  JournalKey key{};
  key.fill(std::byte{value});
  return key;
}

std::vector<std::byte> image_of(std::byte fill) {
  return std::vector<std::byte>(kEccBlockSize, fill);
}

StateRecord mount_state() {
  return StateRecord{
      .blocks = {WatchedBlock{.lba = kWatched, .crc = crc64(image_of(std::byte{1}))}},
      .recorded_blocks = std::nullopt,
      .is_applicable = true};
}

template <typename Value>
bool succeeded(const Result<Value>& result) {
  return result.error_if_failed() == nullptr;
}

// 識別鍵を受け取って残す KeyRecorder。記録している間に `during` を呼ぶ
class FakeRecorder final : public KeyRecorder {
 public:
  Result<void> record_journal_key(const JournalKey& key) override {
    keys.push_back(key);
    if (during != nullptr) {
      during->run();
    }
    if (fails) {
      return Error{.code = ErrorCode::kDeviceIo,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "the key cannot be recorded"};
    }
    return {};
  }

  // 記録している間に行うこと
  class During {
   public:
    During() = default;
    During(const During&) = delete;
    During& operator=(const During&) = delete;
    During(During&&) = delete;
    During& operator=(During&&) = delete;
    virtual ~During() = default;
    virtual void run() = 0;
  };

  std::vector<JournalKey> keys;
  bool fails = false;
  During* during = nullptr;
};

// 通し番号 `through` までに、記録していない変更が無い
Journal::Unrecorded nothing_unrecorded(std::uint64_t through = 0) {
  return Journal::Unrecorded{.gathered_at = Clock::now(), .through = through, .since = {}};
}

// inode 番号 20 の、`since` からの変更が残っている
Journal::Unrecorded unrecorded_since(Clock::time_point since, std::uint64_t through = 0) {
  return Journal::Unrecorded{
      .gathered_at = Clock::now(), .through = through, .since = {{20, since}}};
}

class JournalTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-journal-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    base_ = pattern;
    root_ = (base_ / "rurifs").string();
  }

  void TearDown() override { std::filesystem::remove_all(base_); }

  // 置き場所を用意した保存先
  [[nodiscard]] JournalStore& store(std::uint64_t limit = kLarge,
                                    std::uint64_t segment = kSmallSegment) {
    stores_.push_back(std::make_unique<JournalStore>(calls_, logger_, root_, limit, segment));
    EXPECT_TRUE(succeeded(stores_.back()->prepare_root()));
    return *stores_.back();
  }

  [[nodiscard]] std::filesystem::path journal_of(const JournalKey& key) const {
    return std::filesystem::path(root_) / journal_key_name(key);
  }

  // 識別鍵 1 の、始めたジャーナル
  [[nodiscard]] Journal& started(JournalStore& opened, bool keeps = false,
                                 std::uint64_t next_sequence = 1) {
    journals_.push_back(
        std::make_unique<Journal>(opened, calls_, logger_, mount_state(), key_of(1)));
    EXPECT_TRUE(succeeded(journals_.back()->start(key_of(1), keeps, next_sequence)));
    return *journals_.back();
  }

  [[nodiscard]] Journal& waiting(JournalStore& opened) {
    journals_.push_back(
        std::make_unique<Journal>(opened, calls_, logger_, mount_state(), std::nullopt));
    return *journals_.back();
  }

  // ジャーナルの変更のログを、別の読み手で読んだレコード
  [[nodiscard]] std::vector<ChangeRecord> changes(const JournalKey& key = key_of(1)) {
    JournalStore reader(calls_, logger_, root_, kLarge);
    reader.open_for_reading(journal_of(key).string(), key);
    std::vector<ChangeRecord> records;
    Result<std::vector<std::vector<std::byte>>> read = reader.read_log(JournalLog::kChanges);
    for (const std::vector<std::byte>& segment : *read.value_or_null()) {
      Result<std::vector<Sequenced<ChangeRecord>>> decoded = decode_changes(segment, key);
      for (const Sequenced<ChangeRecord>& record : *decoded.value_or_null()) {
        records.push_back(record.record);
        sequences_.push_back(record.sequence);
      }
    }
    return records;
  }

  [[nodiscard]] std::vector<DiscRecord> discs(const JournalKey& key = key_of(1)) {
    JournalStore reader(calls_, logger_, root_, kLarge);
    reader.open_for_reading(journal_of(key).string(), key);
    std::vector<DiscRecord> records;
    Result<std::vector<std::vector<std::byte>>> read = reader.read_log(JournalLog::kDisc);
    for (const std::vector<std::byte>& segment : *read.value_or_null()) {
      Result<std::vector<Sequenced<DiscRecord>>> decoded = decode_discs(segment, key);
      for (const Sequenced<DiscRecord>& record : *decoded.value_or_null()) {
        records.push_back(record.record);
      }
    }
    return records;
  }

  [[nodiscard]] std::size_t segment_count(const std::string& prefix,
                                          const JournalKey& key = key_of(1)) const {
    std::size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(journal_of(key))) {
      count += entry.path().filename().string().starts_with(prefix) ? 1U : 0U;
    }
    return count;
  }

  // ジャーナルの .seg を 1 つ埋める大きさのデータ
  static std::vector<std::byte> filling() { return std::vector<std::byte>(150, std::byte{3}); }

  FaultyFileCalls calls_;
  Logger logger_;
  std::filesystem::path base_;
  std::string root_;
  std::vector<std::unique_ptr<JournalStore>> stores_;
  std::vector<std::unique_ptr<Journal>> journals_;
  std::vector<std::uint64_t> sequences_;
};

template <typename Record>
std::size_t count_of(const std::vector<ChangeRecord>& records) {
  std::size_t count = 0;
  for (const ChangeRecord& record : records) {
    count += std::holds_alternative<Record>(record) ? 1U : 0U;
  }
  return count;
}

template <typename Record>
const Record* last_of(const std::vector<DiscRecord>& records) {
  const Record* last = nullptr;
  for (const DiscRecord& record : records) {
    if (const auto* value = std::get_if<Record>(&record)) {
      last = value;
    }
  }
  return last;
}

// TU-103-01
TEST_F(JournalTest, StartsBothLogs) {
  Journal& journal = started(store());

  EXPECT_EQ(journal.state(), Journal::State::kActive);
  const std::vector<ChangeRecord> records = changes();
  ASSERT_EQ(records.size(), 1U);
  ASSERT_TRUE(std::holds_alternative<BeginMarker>(records[0]));
  EXPECT_FALSE(std::get<BeginMarker>(records[0]).is_resumed);
  const std::vector<DiscRecord> disc_records = discs();
  const auto* state = last_of<StateRecord>(disc_records);
  ASSERT_NE(state, nullptr);
  EXPECT_TRUE(state->is_applicable);
  EXPECT_EQ(state->blocks[0].crc, mount_state().blocks[0].crc);
}

// TU-103-02
TEST_F(JournalTest, KeepsTheOldChangesAndContinuesTheSequence) {
  {
    JournalStore& first = store(kLarge, kLarge);
    Journal& journal = started(first);
    journal.on_write(20, 0, filling());
    first.close();
  }
  JournalStore& second = store(kLarge, kLarge);
  ASSERT_TRUE(succeeded(second.open(key_of(1), false)));

  static_cast<void>(started(second, true, 5));

  EXPECT_EQ(segment_count("changes-"), 2U);
  const std::vector<ChangeRecord> records = changes();
  EXPECT_EQ(count_of<DataRecord>(records), 1U);
  EXPECT_EQ(sequences_.back(), 5U);
}

// TU-103-03
TEST_F(JournalTest, TurnsOffWhenAnotherMountUsesTheJournal) {
  JournalStore& first = store();
  static_cast<void>(started(first));
  JournalStore& second = store();
  Journal journal(second, calls_, logger_, mount_state(), key_of(1));

  EXPECT_FALSE(succeeded(journal.start(key_of(1), false, 1)));
  EXPECT_EQ(journal.state(), Journal::State::kOff);
}

// TU-103-04
TEST_F(JournalTest, StartsStoppedBeyondTheLimit) {
  {
    JournalStore& other = store();
    ASSERT_TRUE(succeeded(other.open(key_of(2), true)));
    ASSERT_TRUE(succeeded(other.start_log(JournalLog::kChanges, 1)));
    const std::vector<std::byte> record = filling();
    ASSERT_TRUE(succeeded(
        other.append(JournalLog::kChanges, std::array{std::span<const std::byte>{record}}, 1)));
  }
  JournalStore& limited = store(100);
  Journal& journal = started(limited);

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
  const std::vector<DiscRecord> disc_records = discs();
  const auto* state = last_of<StateRecord>(disc_records);
  ASSERT_NE(state, nullptr);
  EXPECT_FALSE(state->is_applicable);
}

// TU-103-05
TEST_F(JournalTest, FailsWhenTheChangeLogCannotBeCreated) {
  JournalStore& opened = store();
  calls_.fail(Call::kOpen, 1);
  Journal journal(opened, calls_, logger_, mount_state(), key_of(1));

  EXPECT_FALSE(succeeded(journal.start(key_of(1), false, 1)));
  EXPECT_EQ(journal.state(), Journal::State::kOff);
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-103-06
TEST_F(JournalTest, FailsWhenTheDiscLogCannotBeSynchronized) {
  JournalStore& opened = store();
  calls_.fail(Call::kSync);
  Journal journal(opened, calls_, logger_, mount_state(), key_of(1));

  EXPECT_FALSE(succeeded(journal.start(key_of(1), false, 1)));
  EXPECT_EQ(journal.state(), Journal::State::kOff);
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-103-07
TEST_F(JournalTest, AppendsTheWrittenDataAndTheChanges) {
  Journal& journal = started(store());

  journal.on_write(20, 7, filling());
  journal.on_change(AttributeRecord{.ino = 20, .change = AttrChange{}});

  const std::vector<ChangeRecord> records = changes();
  EXPECT_EQ(count_of<DataRecord>(records), 1U);
  EXPECT_EQ(count_of<AttributeRecord>(records), 1U);
}

// TU-103-09
TEST_F(JournalTest, AppendsNothingBeforeStarting) {
  JournalStore& opened = store();
  Journal journal(opened, calls_, logger_, mount_state(), key_of(1));

  journal.on_write(20, 7, filling());

  EXPECT_EQ(journal.state(), Journal::State::kOff);
  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-103-10
TEST_F(JournalTest, StopsAtTheLimitWithAStopMarker) {
  Journal& journal = started(store(400));

  journal.on_write(20, 0, filling());
  journal.on_write(20, 0, filling());
  journal.on_write(20, 0, filling());

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
  const std::vector<ChangeRecord> records = changes();
  ASSERT_TRUE(std::holds_alternative<StopMarker>(records.back()));
  EXPECT_EQ(std::get<StopMarker>(records.back()).reason, StopReason::kLimit);
}

// TU-103-11
TEST_F(JournalTest, StopsWhenTheChangeLogCannotBeWritten) {
  Journal& journal = started(store());
  const std::size_t before = calls_.count(Call::kWrite);
  calls_.fail(Call::kWrite);

  journal.on_write(20, 0, filling());
  journal.on_write(20, 0, filling());

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
  EXPECT_EQ(calls_.count(Call::kWrite), before + 2);
}

// TU-103-12
TEST_F(JournalTest, SynchronizesOnlyWhatWasWritten) {
  Journal& journal = started(store());
  journal.sync();
  const std::size_t before = calls_.count(Call::kSync);
  journal.on_write(20, 0, filling());

  journal.sync();
  const std::size_t after = calls_.count(Call::kSync);
  journal.sync();

  EXPECT_GT(after, before);
  EXPECT_EQ(calls_.count(Call::kSync), after);
}

// TU-103-13
TEST_F(JournalTest, StopsWhenTheChangeLogCannotBeSynchronized) {
  Journal& journal = started(store());
  journal.on_write(20, 0, filling());
  calls_.fail(Call::kSync);

  journal.sync();

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
}

// TU-103-14
TEST_F(JournalTest, DoesNotSynchronizeWhileStopped) {
  Journal& journal = started(store(400));
  for (int index = 0; index < 3; ++index) {
    journal.on_write(20, 0, filling());
  }
  const std::size_t before = calls_.count(Call::kSync);

  journal.sync();

  EXPECT_EQ(calls_.count(Call::kSync), before);
}

// TU-103-15
TEST_F(JournalTest, SynchronizesConcurrentCallsTogether) {
  Journal& journal = started(store());
  journal.on_write(20, 0, filling());
  calls_.pause_syncs();
  std::thread first([&journal] { journal.sync(); });
  calls_.wait_until_paused();
  const std::size_t while_first = calls_.count(Call::kSync);

  std::thread second([&journal] { journal.sync(); });
  std::this_thread::sleep_for(std::chrono::milliseconds{50});
  const std::size_t while_second = calls_.count(Call::kSync);
  calls_.resume_syncs();
  first.join();
  second.join();
  const std::size_t after = calls_.count(Call::kSync);
  journal.sync();

  EXPECT_EQ(while_second, while_first);
  EXPECT_EQ(calls_.count(Call::kSync), after);
}

// TU-103-16
TEST_F(JournalTest, RemovesTheSegmentsOlderThanTheOldestUnrecordedChange) {
  Journal& journal = started(store());
  journal.on_write(20, 0, filling());
  journal.on_write(20, 0, filling());
  ASSERT_EQ(segment_count("changes-"), 3U);

  journal.prune(nothing_unrecorded(), false);

  EXPECT_EQ(segment_count("changes-"), 1U);
}

// TU-103-17
TEST_F(JournalTest, KeepsTheSegmentsOfUnrecordedChanges) {
  Journal& journal = started(store());
  const Clock::time_point oldest = Clock::now();
  journal.on_write(20, 0, filling());
  journal.on_write(20, 0, filling());

  journal.prune(unrecorded_since(oldest), false);

  EXPECT_EQ(segment_count("changes-"), 2U);
}

// TU-103-18
TEST_F(JournalTest, ResumesAfterARecordingWhileStopped) {
  Journal& journal = started(store(600));
  for (int index = 0; index < 4; ++index) {
    journal.on_write(20, 0, filling());
  }
  ASSERT_EQ(journal.state(), Journal::State::kStopped);
  journal.after_commit(std::nullopt, {});

  journal.prune(nothing_unrecorded(), true);

  EXPECT_EQ(journal.state(), Journal::State::kResuming);
  EXPECT_EQ(segment_count("changes-"), 1U);
  const std::vector<ChangeRecord> records = changes();
  ASSERT_EQ(records.size(), 1U);
  ASSERT_TRUE(std::holds_alternative<BeginMarker>(records[0]));
  EXPECT_TRUE(std::get<BeginMarker>(records[0]).is_resumed);
}

// TU-103-19
TEST_F(JournalTest, StaysStoppedWithoutARecording) {
  Journal& journal = started(store(400));
  for (int index = 0; index < 3; ++index) {
    journal.on_write(20, 0, filling());
  }

  journal.prune(nothing_unrecorded(), false);

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
}

// TU-103-20
TEST_F(JournalTest, StaysStoppedWhenItCannotResume) {
  Journal& journal = started(store(400));
  for (int index = 0; index < 3; ++index) {
    journal.on_write(20, 0, filling());
  }
  journal.after_commit(std::nullopt, {});
  calls_.fail(Call::kOpen);

  journal.prune(nothing_unrecorded(), true);

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
}

// TU-103-21
TEST_F(JournalTest, BecomesActiveWhenTheChangesBeforeResumingAreRecorded) {
  Journal& journal = started(store(600));
  for (int index = 0; index < 4; ++index) {
    journal.on_write(20, 0, filling());
  }
  journal.after_commit(std::nullopt, {});
  journal.prune(nothing_unrecorded(), true);
  const Clock::time_point before_resuming = Clock::now() - std::chrono::hours{1};

  journal.prune(unrecorded_since(before_resuming), true);
  const Journal::State still = journal.state();
  journal.prune(nothing_unrecorded(), true);

  EXPECT_EQ(still, Journal::State::kResuming);
  EXPECT_EQ(journal.state(), Journal::State::kActive);
}

// TU-103-22
TEST_F(JournalTest, RecordsTheKeyBeforeTheFirstChange) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);
  FakeRecorder recorder;
  journal.set_key_recorder(&recorder);

  journal.prepare_for_change();

  ASSERT_EQ(recorder.keys.size(), 1U);
  EXPECT_EQ(journal.state(), Journal::State::kActive);
  EXPECT_TRUE(std::filesystem::exists(journal_of(recorder.keys[0])));
}

// TU-103-23
TEST_F(JournalTest, TurnsOffWhenTheKeyCannotBeRecorded) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);
  FakeRecorder recorder;
  recorder.fails = true;
  journal.set_key_recorder(&recorder);

  journal.prepare_for_change();

  EXPECT_EQ(journal.state(), Journal::State::kOff);
  EXPECT_TRUE(std::filesystem::is_empty(root_));
}

// TU-103-24
TEST_F(JournalTest, TurnsOffWhenNoRandomKeyIsAvailable) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);
  FakeRecorder recorder;
  journal.set_key_recorder(&recorder);
  calls_.fail(Call::kRandom);

  journal.prepare_for_change();

  EXPECT_EQ(journal.state(), Journal::State::kOff);
  EXPECT_TRUE(recorder.keys.empty());
}

// TU-103-25
TEST_F(JournalTest, TurnsOffWithoutAKeyRecorder) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);

  journal.prepare_for_change();

  EXPECT_EQ(journal.state(), Journal::State::kOff);
}

// TU-103-26
TEST_F(JournalTest, TurnsOffWhenTheJournalCannotBeCreatedAfterTheKey) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);
  FakeRecorder recorder;
  journal.set_key_recorder(&recorder);
  calls_.fail(Call::kMakeDirectory);

  journal.prepare_for_change();

  EXPECT_EQ(recorder.keys.size(), 1U);
  EXPECT_EQ(journal.state(), Journal::State::kOff);
}

// TU-103-27
TEST_F(JournalTest, RecordsTheKeyOnlyOnce) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);
  FakeRecorder recorder;
  journal.set_key_recorder(&recorder);
  journal.prepare_for_change();

  journal.prepare_for_change();

  EXPECT_EQ(recorder.keys.size(), 1U);
}

// 記録している間に別のスレッドで prepare_for_change() を呼び、まだ戻らないことを確かめる
class Overlapping final : public FakeRecorder::During {
 public:
  explicit Overlapping(Journal& journal) noexcept : journal_(journal) {}
  ~Overlapping() override {
    if (other_.joinable()) {
      other_.join();
    }
  }
  Overlapping(const Overlapping&) = delete;
  Overlapping& operator=(const Overlapping&) = delete;
  Overlapping(Overlapping&&) = delete;
  Overlapping& operator=(Overlapping&&) = delete;

  void run() override {
    other_ = std::thread(&Overlapping::prepare, this);
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    returned_while_recording = is_returned_.load();
  }

  void join() { other_.join(); }

  bool returned_while_recording = true;

 private:
  void prepare() {
    journal_.prepare_for_change();
    is_returned_ = true;
  }

  Journal& journal_;
  std::thread other_;
  std::atomic<bool> is_returned_{false};
};

// TU-103-28
TEST_F(JournalTest, MakesOtherChangesWaitWhileRecordingTheKey) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);
  FakeRecorder recorder;
  Overlapping overlapping(journal);
  recorder.during = &overlapping;
  journal.set_key_recorder(&recorder);

  journal.prepare_for_change();
  overlapping.join();

  EXPECT_FALSE(overlapping.returned_while_recording);
  EXPECT_EQ(recorder.keys.size(), 1U);
}

// 記録している間に、LVID の ECC ブロックを上書きする
class OverwritingLvid final : public FakeRecorder::During {
 public:
  explicit OverwritingLvid(Journal& journal) noexcept : journal_(journal) {}
  void run() override {
    const std::vector<EccImage> images{EccImage{.lba = kWatched, .bytes = image_}};
    journal_.before_overwrite(images);
  }

 private:
  Journal& journal_;
  std::vector<std::byte> image_ = image_of(std::byte{9});
};

// TU-103-29
TEST_F(JournalTest, StartsWithTheStateAfterRecordingTheKey) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);
  FakeRecorder recorder;
  OverwritingLvid overwriting(journal);
  recorder.during = &overwriting;
  journal.set_key_recorder(&recorder);

  journal.prepare_for_change();

  const std::vector<DiscRecord> records = discs(recorder.keys[0]);
  const auto* state = last_of<StateRecord>(records);
  ASSERT_NE(state, nullptr);
  EXPECT_EQ(state->blocks[0].crc, crc64(image_of(std::byte{9})));
  EXPECT_EQ(last_of<OverwriteRecord>(records), nullptr);
}

// 見張る ECC ブロックのメタデータの上書きのレコードを書かせる
void overwrite(Journal& journal) {
  const std::vector<std::byte> image(kEccBlockSize, std::byte{9});
  const std::vector<EccImage> images{EccImage{.lba = kWatched, .bytes = image}};
  journal.before_overwrite(images);
}

// TU-103-31
TEST_F(JournalTest, WritesTheOverwriteImageAndUpdatesTheState) {
  Journal& journal = started(store());
  const std::vector<std::byte> image = image_of(std::byte{7});
  const std::vector<EccImage> images{EccImage{.lba = kWatched, .bytes = image}};

  journal.before_overwrite(images);
  journal.after_commit(std::nullopt, {});

  const std::vector<DiscRecord> records = discs();
  const auto* state = last_of<StateRecord>(records);
  ASSERT_NE(state, nullptr);
  EXPECT_EQ(state->blocks[0].crc, crc64(image));
}

// TU-103-32
TEST_F(JournalTest, WritesTheStateAfterACommitAndRemovesTheOlderDiscLog) {
  Journal& journal = started(store());

  journal.after_commit(std::optional<std::uint64_t>{1032}, {});

  EXPECT_EQ(segment_count("disc-"), 1U);
  const std::vector<DiscRecord> records = discs();
  ASSERT_EQ(records.size(), 1U);
  const auto* state = last_of<StateRecord>(records);
  ASSERT_NE(state, nullptr);
  EXPECT_EQ(state->recorded_blocks, std::optional<std::uint64_t>{1032});
  EXPECT_TRUE(state->is_applicable);
}

// TU-103-33
TEST_F(JournalTest, WritesThatTheChangesDoNotApplyAfterStopping) {
  Journal& journal = started(store(400));
  for (int index = 0; index < 3; ++index) {
    journal.on_write(20, 0, filling());
  }

  journal.after_commit(std::nullopt, {});

  const std::vector<DiscRecord> disc_records = discs();
  const auto* state = last_of<StateRecord>(disc_records);
  ASSERT_NE(state, nullptr);
  EXPECT_FALSE(state->is_applicable);
}

// TU-103-34
TEST_F(JournalTest, StopsTheDiscLogWhenItCannotBeWritten) {
  Journal& journal = started(store());
  calls_.fail(Call::kSync);
  overwrite(journal);
  const std::size_t syncs = calls_.count(Call::kSync);

  journal.after_commit(std::nullopt, {});

  EXPECT_EQ(calls_.count(Call::kSync), syncs);
}

// TU-103-35
TEST_F(JournalTest, IgnoresTheDiscRecordsBeforeStarting) {
  JournalStore& opened = store();
  Journal journal(opened, calls_, logger_, mount_state(), key_of(1));

  overwrite(journal);
  journal.after_commit(std::nullopt, {});

  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-103-36
TEST_F(JournalTest, RemovesTheJournalAtACleanFinish) {
  Journal& journal = started(store());

  ASSERT_TRUE(succeeded(journal.finish_clean()));

  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-103-37
TEST_F(JournalTest, FinishesCleanWithoutAJournal) {
  JournalStore& opened = store();
  Journal& journal = waiting(opened);

  EXPECT_TRUE(succeeded(journal.finish_clean()));
}

// TU-103-38
TEST_F(JournalTest, TimesTheOldSegmentsWhenItStarts) {
  {
    JournalStore& first = store(kLarge, kLarge);
    Journal& journal = started(first);
    journal.on_write(20, 0, filling());
    first.close();
  }
  JournalStore& second = store(kLarge, kLarge);
  ASSERT_TRUE(succeeded(second.open(key_of(1), false)));
  const Clock::time_point replayed = Clock::now();

  Journal& journal = started(second, true, 5);
  journal.prune(unrecorded_since(replayed), true);

  EXPECT_EQ(segment_count("changes-"), 2U);
}

// 置き場所の上限を超えるように、別のマウントが使っているジャーナル（識別鍵 2）を置く
void occupy(JournalStore& other, std::size_t bytes) {
  ASSERT_TRUE(succeeded(other.open(key_of(2), true)));
  ASSERT_TRUE(succeeded(other.start_log(JournalLog::kChanges, 1)));
  const std::vector<std::byte> record(bytes);
  ASSERT_TRUE(succeeded(
      other.append(JournalLog::kChanges, std::array{std::span<const std::byte>{record}}, 1)));
}

// TU-103-39
TEST_F(JournalTest, RemovesAStoppedJournalAtACleanFinish) {
  Journal& journal = started(store(400));
  for (int index = 0; index < 3; ++index) {
    journal.on_write(20, 0, filling());
  }
  ASSERT_EQ(journal.state(), Journal::State::kStopped);

  ASSERT_TRUE(succeeded(journal.finish_clean()));

  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-103-40
TEST_F(JournalTest, RemovesAResumedJournalAtACleanFinish) {
  Journal& journal = started(store(600));
  for (int index = 0; index < 4; ++index) {
    journal.on_write(20, 0, filling());
  }
  journal.after_commit(std::nullopt, {});
  journal.prune(nothing_unrecorded(), true);
  ASSERT_EQ(journal.state(), Journal::State::kResuming);

  ASSERT_TRUE(succeeded(journal.finish_clean()));

  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-103-41
TEST_F(JournalTest, StopsWithoutLoggingBelowTheWarningLevel) {
  logger_.set_level(LogLevel::kError);
  Journal& journal = started(store(400));

  for (int index = 0; index < 3; ++index) {
    journal.on_write(20, 0, filling());
  }

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
}

// TU-103-42
TEST_F(JournalTest, StopsTheDiscLogWhenItsNextSegmentCannotBeCreated) {
  Journal& journal = started(store());
  calls_.fail(Call::kOpen);

  journal.after_commit(std::nullopt, {});
  const std::size_t writes = calls_.count(Call::kWrite);
  overwrite(journal);

  EXPECT_EQ(calls_.count(Call::kWrite), writes);
}

// TU-103-43
TEST_F(JournalTest, StopsTheDiscLogWhenItCannotBeAppended) {
  Journal& journal = started(store());
  calls_.fail(Call::kWrite);

  overwrite(journal);
  const std::size_t syncs = calls_.count(Call::kSync);
  journal.after_commit(std::nullopt, {});

  EXPECT_EQ(calls_.count(Call::kSync), syncs);
}

// TU-103-44
TEST_F(JournalTest, FailsWhenTheBeginMarkerCannotBeWritten) {
  JournalStore& opened = store();
  ASSERT_TRUE(succeeded(opened.open(key_of(1), true)));
  calls_.fail(Call::kWrite, calls_.count(Call::kWrite) + 1);
  Journal journal(opened, calls_, logger_, mount_state(), key_of(1));

  EXPECT_FALSE(succeeded(journal.start(key_of(1), false, 1)));
  EXPECT_EQ(journal.state(), Journal::State::kOff);
}

// TU-103-45
TEST_F(JournalTest, KeepsThePreviousJournalWhenItCannotStart) {
  {
    JournalStore& first = store(kLarge, kLarge);
    Journal& journal = started(first);
    journal.on_write(20, 0, filling());
    first.close();
  }
  JournalStore& second = store(kLarge, kLarge);
  ASSERT_TRUE(succeeded(second.open(key_of(1), false)));
  // 次に開くのは変更のログの .seg、その次がディスクのログの .seg である
  calls_.fail(Call::kOpen, calls_.count(Call::kOpen) + 1);
  Journal journal(second, calls_, logger_, mount_state(), key_of(1));

  EXPECT_FALSE(succeeded(journal.start(key_of(1), true, 5)));
  EXPECT_TRUE(std::filesystem::exists(journal_of(key_of(1)) / "changes-00000001.seg"));
}

// TU-103-46
TEST_F(JournalTest, StaysStoppedWhenTheLimitStillLeavesNoRoom) {
  JournalStore& other = store();
  occupy(other, 450);
  Journal& journal = started(store(400));
  ASSERT_EQ(journal.state(), Journal::State::kStopped);

  journal.prune(nothing_unrecorded(), true);

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
}

// TU-103-48
TEST_F(JournalTest, DoesNotResumeWhenTheDiscLogLastSaidTheChangesApply) {
  Journal& journal = started(store(600));
  journal.after_commit(std::nullopt, {});
  for (int index = 0; index < 4; ++index) {
    journal.on_write(20, 0, filling());
  }
  ASSERT_EQ(journal.state(), Journal::State::kStopped);

  journal.prune(nothing_unrecorded(), true);
  const Journal::State first = journal.state();
  journal.after_commit(std::nullopt, {});
  journal.prune(nothing_unrecorded(), true);

  EXPECT_EQ(first, Journal::State::kStopped);
  EXPECT_EQ(journal.state(), Journal::State::kResuming);
}

// TU-103-49
TEST_F(JournalTest, SynchronizesOnlyAfterTheDiscLogSaysTheChangesApply) {
  Journal& journal = started(store(600));
  for (int index = 0; index < 4; ++index) {
    journal.on_write(20, 0, filling());
  }
  journal.after_commit(std::nullopt, {});
  journal.prune(nothing_unrecorded(), true);
  journal.prune(nothing_unrecorded(), true);
  ASSERT_EQ(journal.state(), Journal::State::kActive);

  journal.on_write(21, 0, std::vector<std::byte>(5, std::byte{1}));
  const std::size_t before = calls_.count(Call::kSync);
  journal.sync();
  const std::size_t unapplicable = calls_.count(Call::kSync) - before;
  journal.after_commit(std::nullopt, {});
  journal.on_write(21, 0, std::vector<std::byte>(5, std::byte{2}));
  const std::size_t after = calls_.count(Call::kSync);
  journal.sync();
  const std::size_t applicable = calls_.count(Call::kSync) - after;

  EXPECT_EQ(unapplicable, 0U);
  EXPECT_GT(applicable, 0U);
}

// TU-103-50
TEST_F(JournalTest, DoesNotSynchronizeAfterTheDiscLogStopped) {
  Journal& journal = started(store());
  calls_.fail(Call::kOpen);
  journal.after_commit(std::nullopt, {});
  journal.on_write(21, 0, image_of(std::byte{3}));
  const std::size_t before = calls_.count(Call::kSync);

  journal.sync();

  EXPECT_EQ(calls_.count(Call::kSync), before);
}

// TU-103-51
TEST_F(JournalTest, WarnsWhenTheNextDiscSegmentCannotBeCreated) {
  Journal& journal = started(store());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  logger_.add_sink(std::move(sink));
  calls_.fail(Call::kOpen);

  journal.after_commit(std::nullopt, {});

  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_TRUE(records.records()[0].starts_with("WARN"));
}

// TU-103-52
TEST_F(JournalTest, StopsAfterAPartialReplayWithAStopMarker) {
  Journal& journal = started(store());
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  logger_.add_sink(std::move(sink));

  journal.stop_after_partial_replay();

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
  const std::vector<ChangeRecord> written = changes();
  ASSERT_TRUE(std::holds_alternative<StopMarker>(written.back()));
  EXPECT_EQ(std::get<StopMarker>(written.back()).reason, StopReason::kNotReplayed);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_TRUE(records.records()[0].starts_with("WARN"));
}

// TU-103-53
TEST_F(JournalTest, DoesNotStopAJournalThatWasNotStarted) {
  Journal& journal = waiting(store());

  journal.stop_after_partial_replay();

  EXPECT_EQ(journal.state(), Journal::State::kWaitingKey);
}

// TU-103-54
TEST_F(JournalTest, DoesNotStopAStoppedJournalAgain) {
  Journal& journal = started(store(400));
  while (journal.state() == Journal::State::kActive) {
    journal.on_write(20, 0, filling());
  }
  const std::size_t before = changes().size();

  journal.stop_after_partial_replay();

  EXPECT_EQ(journal.state(), Journal::State::kStopped);
  EXPECT_EQ(changes().size(), before);
}

// TU-103-55
TEST_F(JournalTest, WritesWhatIsLeftUnrecordedAfterARecording) {
  // Given
  Journal& journal = started(store(kLarge, 4096));
  journal.on_write(20, 0, filling());
  journal.on_write(21, 0, filling());
  const Clock::time_point since = Clock::now();
  journal.on_write(20, 0, filling());

  // When
  journal.prune(unrecorded_since(since, journal.position()), true);

  // Then
  const std::vector<ChangeRecord> written = changes();
  const auto* marker = std::get_if<RecordedMarker>(&written.back());
  ASSERT_NE(marker, nullptr);
  EXPECT_EQ(marker->through, 4U);
  ASSERT_EQ(marker->unrecorded.size(), 1U);
  EXPECT_EQ(marker->unrecorded[0].ino, 20U);
  EXPECT_EQ(marker->unrecorded[0].first, 4U);
}

// TU-103-56
TEST_F(JournalTest, WritesNoRecordedMarkerWithoutARecording) {
  Journal& journal = started(store(kLarge, 4096));
  journal.on_write(20, 0, filling());

  journal.prune(nothing_unrecorded(journal.position()), false);

  EXPECT_TRUE(std::holds_alternative<DataRecord>(changes().back()));
}

// TU-103-57
TEST_F(JournalTest, KeepsEveryRecordOfAReplayedInode) {
  // Given
  JournalStore& opened = store(kLarge, 4096);
  const Clock::time_point replayed = Clock::now();
  Journal& journal = started(opened, true, 8);

  // When
  journal.prune(unrecorded_since(replayed, journal.position()), true);

  // Then
  const std::vector<ChangeRecord> written = changes();
  const auto* marker = std::get_if<RecordedMarker>(&written.back());
  ASSERT_NE(marker, nullptr);
  ASSERT_EQ(marker->unrecorded.size(), 1U);
  EXPECT_EQ(marker->unrecorded[0].first, 0U);
}

// TU-103-58
TEST_F(JournalTest, KeepsNoOlderRecordOfAnInodeWhoseChangeIsNotWrittenYet) {
  // Given
  Journal& journal = started(store(kLarge, 4096));
  journal.on_write(20, 0, filling());

  // When
  journal.prune(unrecorded_since(Clock::now() + std::chrono::hours{1}, journal.position()), true);

  // Then
  const std::vector<ChangeRecord> written = changes();
  const auto* marker = std::get_if<RecordedMarker>(&written.back());
  ASSERT_NE(marker, nullptr);
  ASSERT_EQ(marker->unrecorded.size(), 1U);
  EXPECT_EQ(marker->unrecorded[0].first, 3U);
}

// TU-103-59
TEST_F(JournalTest, KeepsAChangeThatArrivedWhileGathering) {
  // Given
  Journal& journal = started(store(kLarge, 4096));
  journal.on_write(30, 0, filling());
  const Journal::Unrecorded gathered = nothing_unrecorded(journal.position());
  const Clock::time_point since = Clock::now();
  journal.on_write(20, 0, filling());
  journal.prune(gathered, true);
  journal.on_write(21, 0, filling());

  // When
  journal.prune(unrecorded_since(since, journal.position()), true);

  // Then
  const std::vector<ChangeRecord> written = changes();
  const auto* marker = std::get_if<RecordedMarker>(&written.back());
  ASSERT_NE(marker, nullptr);
  ASSERT_EQ(marker->unrecorded.size(), 1U);
  EXPECT_EQ(marker->unrecorded[0].first, 3U);
}

// TU-103-60
TEST_F(JournalTest, KeepsTheSegmentOfAChangeThatArrivedWhileGathering) {
  // Given
  Journal& journal = started(store());
  const Journal::Unrecorded gathered = nothing_unrecorded(journal.position());
  journal.on_write(20, 0, filling());
  journal.on_write(21, 0, filling());

  // When
  journal.prune(gathered, false);

  // Then
  EXPECT_EQ(count_of<DataRecord>(changes()), 2U);
}

// TU-103-61
TEST_F(JournalTest, RemovesNothingWithoutTheTimeOfGathering) {
  // Given
  Journal& journal = started(store());
  journal.on_write(20, 0, filling());
  journal.on_write(20, 0, filling());
  ASSERT_EQ(segment_count("changes-"), 3U);
  Journal::Unrecorded unrecorded;
  unrecorded.through = journal.position();

  // When
  journal.prune(unrecorded, false);

  // Then
  EXPECT_EQ(segment_count("changes-"), 3U);
}

BlockCandidates some_candidates() {
  return BlockCandidates{.physical = {{10, 5}}, .metadata = {{7, 3}}};
}

// TU-103-62
TEST_F(JournalTest, WritesAndSyncsCandidates) {
  Journal& journal = started(store());
  const std::size_t syncs = calls_.count(Call::kSync);

  journal.before_reclaimable(some_candidates());

  EXPECT_EQ(calls_.count(Call::kSync), syncs + 1);
  const std::vector<DiscRecord> records = discs();
  const auto* candidates = last_of<CandidateRecord>(records);
  ASSERT_NE(candidates, nullptr);
  EXPECT_EQ(candidates->added, some_candidates());
}

// TU-103-63
TEST_F(JournalTest, WritesTheRemainingCandidatesIntoTheState) {
  Journal& journal = started(store());

  journal.after_commit(std::nullopt, some_candidates());

  const std::vector<DiscRecord> records = discs();
  const auto* state = last_of<StateRecord>(records);
  ASSERT_NE(state, nullptr);
  EXPECT_EQ(state->candidates, some_candidates());
}

// TU-103-64
TEST_F(JournalTest, StartsWithTheCandidatesOfTheMount) {
  StateRecord state = mount_state();
  state.candidates = some_candidates();
  Journal journal(store(), calls_, logger_, state, key_of(1));

  ASSERT_TRUE(succeeded(journal.start(key_of(1), false, 1)));

  const std::vector<DiscRecord> records = discs();
  const auto* written = last_of<StateRecord>(records);
  ASSERT_NE(written, nullptr);
  EXPECT_EQ(written->candidates, some_candidates());
}

// TU-103-65
TEST_F(JournalTest, IgnoresCandidatesBeforeStarting) {
  Journal journal(store(), calls_, logger_, mount_state(), key_of(1));

  journal.before_reclaimable(some_candidates());

  EXPECT_FALSE(std::filesystem::exists(journal_of(key_of(1))));
}

// TU-103-66
TEST_F(JournalTest, WritesThatTheChangesMustNotBeAppliedAfterAnIncompleteCommitWhileStopped) {
  Journal& journal = started(store(600));
  for (int index = 0; index < 4; ++index) {
    journal.on_write(20, 0, filling());
  }
  ASSERT_EQ(journal.state(), Journal::State::kStopped);

  journal.after_incomplete_commit();

  const std::vector<DiscRecord> records = discs();
  const auto* state = last_of<StateRecord>(records);
  ASSERT_NE(state, nullptr);
  EXPECT_FALSE(state->is_applicable);
}

// TU-103-67
TEST_F(JournalTest, KeepsTheDiscLogAfterAnIncompleteCommitWhileActive) {
  Journal& journal = started(store());
  journal.before_reclaimable(some_candidates());
  const std::size_t written = discs().size();

  journal.after_incomplete_commit();

  EXPECT_EQ(discs().size(), written);
}

// TU-103-68
TEST_F(JournalTest, ResumesAfterAnIncompleteCommitWhileStopped) {
  Journal& journal = started(store(600));
  for (int index = 0; index < 4; ++index) {
    journal.on_write(20, 0, filling());
  }
  ASSERT_EQ(journal.state(), Journal::State::kStopped);
  journal.after_incomplete_commit();

  journal.prune(nothing_unrecorded(), true);

  EXPECT_EQ(journal.state(), Journal::State::kResuming);
}

// TU-103-69
TEST_F(JournalTest, LeavesTheDiscLogOfTheLastMountWhenItContinues) {
  JournalStore& first = store();
  static_cast<void>(started(first));
  first.close();
  JournalStore& second = store();
  ASSERT_TRUE(succeeded(second.open(key_of(1), false)));

  static_cast<void>(started(second, true, 5));

  EXPECT_EQ(segment_count("disc-"), 2U);
  EXPECT_EQ(discs().size(), 1U);
}

// TU-103-70
TEST_F(JournalTest, ReplacesTheDiscLogAfterTheRecovery) {
  JournalStore& first = store();
  static_cast<void>(started(first));
  first.close();
  JournalStore& second = store();
  ASSERT_TRUE(succeeded(second.open(key_of(1), false)));
  Journal& journal = started(second, true, 5);
  const BlockCandidates remaining{.physical = {{10, 5}}, .metadata = {}};

  journal.after_recovery(remaining);

  EXPECT_EQ(segment_count("disc-"), 1U);
  const std::vector<DiscRecord> records = discs();
  ASSERT_EQ(records.size(), 1U);
  const auto* state = std::get_if<StateRecord>(&records.front());
  ASSERT_NE(state, nullptr);
  EXPECT_TRUE(state->is_applicable);
  EXPECT_EQ(state->candidates, remaining);
}

// TU-103-71
TEST_F(JournalTest, StillAppliesTheOldChangesWhenItStopsBeforeTheRecovery) {
  JournalStore& first = store();
  static_cast<void>(started(first));
  first.close();
  JournalStore& second = store();
  ASSERT_TRUE(succeeded(second.open(key_of(1), false)));
  Journal& journal = started(second, true, 5);
  journal.stop_after_partial_replay();
  ASSERT_EQ(journal.state(), Journal::State::kStopped);

  journal.after_recovery({});

  const std::vector<DiscRecord> records = discs();
  const auto* state = last_of<StateRecord>(records);
  ASSERT_NE(state, nullptr);
  EXPECT_TRUE(state->is_applicable);
}

// TU-103-72
TEST_F(JournalTest, FailsToContinueWhenTheDiscLogCannotBeSynchronized) {
  JournalStore& first = store();
  static_cast<void>(started(first));
  first.close();
  JournalStore& second = store();
  ASSERT_TRUE(succeeded(second.open(key_of(1), false)));
  calls_.fail(Call::kSync);
  Journal journal(second, calls_, logger_, mount_state(), key_of(1));

  EXPECT_FALSE(succeeded(journal.start(key_of(1), true, 5)));
  EXPECT_EQ(journal.state(), Journal::State::kOff);
  EXPECT_TRUE(std::filesystem::exists(journal_of(key_of(1)) / "disc-00000001.seg"));
}

// TU-103-73
TEST_F(JournalTest, StopsTheDiscLogWhenARecordIsWrittenPartly) {
  // Given
  Journal& journal = started(store(kLarge, kLarge));
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  logger_.add_sink(std::move(sink));
  calls_.fail(Call::kWrite, calls_.count(Call::kWrite) + 1);

  // When
  overwrite(journal);
  const std::size_t writes = calls_.count(Call::kWrite);
  journal.before_reclaimable(BlockCandidates{.physical = {{1, 1}}, .metadata = {}});

  // Then
  EXPECT_EQ(calls_.count(Call::kWrite), writes);
  ASSERT_EQ(records.records().size(), 1U);
  EXPECT_TRUE(records.records()[0].starts_with("WARN"));
  const std::vector<DiscRecord> written = discs();
  EXPECT_EQ(last_of<OverwriteRecord>(written), nullptr);
}

// TU-103-74
TEST_F(JournalTest, DoesNotReferToTheOverwrittenBlocksAfterReturning) {
  // Given
  Journal& journal = started(store(kLarge, kLarge));
  std::vector<std::byte> first = image_of(std::byte{5});
  std::vector<std::byte> second = image_of(std::byte{6});
  const std::vector<EccImage> images{EccImage{.lba = kWatched, .bytes = first},
                                     EccImage{.lba = 640, .bytes = second}};

  // When
  journal.before_overwrite(images);
  std::ranges::fill(first, std::byte{0});
  std::ranges::fill(second, std::byte{0});

  // Then
  const std::vector<DiscRecord> records = discs();
  const auto* record = last_of<OverwriteRecord>(records);
  ASSERT_NE(record, nullptr);
  ASSERT_EQ(record->images.size(), 2U);
  EXPECT_EQ(record->images[0].bytes, image_of(std::byte{5}));
  EXPECT_EQ(record->images[1].bytes, image_of(std::byte{6}));
}

// TU-103-75
TEST_F(JournalTest, DoesNotRecordTheOverwritesBeforeStarting) {
  JournalStore& opened = store();
  const Journal journal(opened, calls_, logger_, mount_state(), key_of(1));

  EXPECT_FALSE(journal.is_recording_overwrites());
}

// TU-103-76
TEST_F(JournalTest, RecordsTheOverwritesAfterStarting) {
  EXPECT_TRUE(started(store()).is_recording_overwrites());
}

// TU-103-77
TEST_F(JournalTest, DoesNotRecordTheOverwritesAfterTheDiscLogFailed) {
  Journal& journal = started(store());
  calls_.fail(Call::kWrite);

  overwrite(journal);

  EXPECT_FALSE(journal.is_recording_overwrites());
}

}  // namespace
}  // namespace rurifs
