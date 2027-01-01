#include "rurifs/fs/journal_recovery.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/checksum.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/faulty_file_calls.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kImageBlocks = 256;
constexpr Lba kWatched = 64;
constexpr std::uint64_t kLarge = std::uint64_t{1} << 40U;

JournalKey key_of(std::uint8_t value) {
  JournalKey key{};
  key.fill(std::byte{value});
  return key;
}

std::vector<std::byte> image_of(std::byte fill) {
  return std::vector<std::byte>(kEccBlockSize, fill);
}

std::vector<std::byte> disc_image() {
  std::vector<std::byte> image(kImageBlocks * kLogicalBlockSize);
  std::fill_n(image.begin() + static_cast<std::ptrdiff_t>(kWatched * kLogicalBlockSize),
              kEccBlockSize, std::byte{1});
  return image;
}

template <typename Value>
bool succeeded(const Result<Value>& result) {
  return result.error_if_failed() == nullptr;
}

const DiscStateSource kSource{
    .integrity_lba = kWatched, .bitmaps = {{kWatched + 32, 32}}, .recorded_blocks = {}};

class JournalRecoveryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-recovery-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    base_ = pattern;
    root_ = (base_ / "rurifs").string();
  }

  void TearDown() override { std::filesystem::remove_all(base_); }

  [[nodiscard]] JournalStore& store() {
    stores_.push_back(std::make_unique<JournalStore>(calls_, logger_, root_, kLarge));
    static_cast<void>(stores_.back()->prepare_root());
    return *stores_.back();
  }

  // 今のディスクの状態で始めたジャーナル（識別鍵 1）。書いた後に閉じる
  [[nodiscard]] Journal& written(std::optional<std::uint64_t> recorded_blocks = std::nullopt) {
    DeviceSession session = lock_.begin_session("capture");
    DiscStateSource source = kSource;
    source.recorded_blocks = recorded_blocks;
    const CapturedState captured = capture_disc_state(session, source);
    journals_.push_back(
        std::make_unique<Journal>(store(), calls_, logger_, captured.state, key_of(1)));
    EXPECT_TRUE(succeeded(journals_.back()->start(key_of(1), false, 1)));
    return *journals_.back();
  }

  void close_writers() {
    for (const auto& opened : stores_) {
      opened->close();
    }
  }

  // `recorded_blocks` があれば BD-R として復旧する
  [[nodiscard]] Result<RecoveryResult> recover(
      std::optional<std::uint64_t> recorded_blocks = std::nullopt) {
    close_writers();
    DeviceSession session = lock_.begin_session("recover");
    return recover_journal(store(), key_of(1), session, recorded_blocks, logger_);
  }

  // 当てられないという `Error` を返したか
  [[nodiscard]] bool is_not_applied() {
    const Result<RecoveryResult> recovered = recover();
    const Error* error = recovered.error_if_failed();
    return error != nullptr && error->code == ErrorCode::kJournalNotApplied;
  }

  // 見張る ECC ブロックを、ほかの実装が書き換えたようにする
  void change_disc() {
    DeviceSession session = lock_.begin_session("change");
    ASSERT_TRUE(succeeded(session.write12(kWatched, image_of(std::byte{8}))));
    ASSERT_TRUE(succeeded(session.synchronize_cache()));
  }

  [[nodiscard]] bool is_renamed() const {
    for (const auto& entry : std::filesystem::directory_iterator(root_)) {
      if (entry.path().filename().string().find(".rejected-") != std::string::npos) {
        return true;
      }
    }
    return false;
  }

  [[nodiscard]] std::vector<std::byte> watched_block() {
    std::vector<std::byte> block(kEccBlockSize);
    DeviceSession session = lock_.begin_session("read");
    static_cast<void>(session.read10(kWatched, kLogicalBlocksPerEccBlock, block));
    return block;
  }

  fixture::FaultyFileCalls calls_;
  Logger logger_;
  Statistics statistics_;
  ImageOpticalDevice device_{disc_image()};
  DeviceIoLock lock_{device_, statistics_, logger_};
  std::filesystem::path base_;
  std::string root_;
  std::vector<std::unique_ptr<JournalStore>> stores_;
  std::vector<std::unique_ptr<Journal>> journals_;
};

void overwrite(Journal& journal, Lba lba, std::byte fill) {
  const std::vector<std::byte> bytes = image_of(fill);
  const std::vector<EccImage> images{EccImage{.lba = lba, .bytes = bytes}};
  journal.before_overwrite(images);
}

// 上書きの中身の、位置と先頭のバイト
std::vector<std::pair<Lba, std::byte>> summary_of(const std::vector<OverwriteImage>& images) {
  std::vector<std::pair<Lba, std::byte>> summary;
  summary.reserve(images.size());
  for (const OverwriteImage& image : images) {
    summary.emplace_back(image.lba, image.bytes.front());
  }
  return summary;
}

using Summary = std::vector<std::pair<Lba, std::byte>>;

// TU-104-01
TEST_F(JournalRecoveryTest, ReturnsNothingWithoutAJournal) {
  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_FALSE(recovered.value_or_null()->had_leftover);
  EXPECT_TRUE(recovered.value_or_null()->changes.empty());
}

// TU-104-02
TEST_F(JournalRecoveryTest, ReturnsTheChangesOfAMatchingDisc) {
  Journal& journal = written();
  journal.on_write(20, 4, image_of(std::byte{5}));

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  const RecoveryResult& result = *recovered.value_or_null();
  EXPECT_TRUE(result.had_leftover);
  ASSERT_EQ(result.changes.size(), 1U);
  EXPECT_TRUE(std::holds_alternative<DataRecord>(result.changes[0].record));
  EXPECT_EQ(result.next_sequence, 3U);
  EXPECT_FALSE(is_renamed());
}

// TU-104-03
TEST_F(JournalRecoveryTest, RejectsAJournalOfAChangedDisc) {
  written().on_write(20, 4, image_of(std::byte{5}));
  change_disc();

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_TRUE(recovered.value_or_null()->had_leftover);
  EXPECT_TRUE(recovered.value_or_null()->is_rejected);
  EXPECT_TRUE(recovered.value_or_null()->changes.empty());
  EXPECT_FALSE(is_renamed());
}

// TU-104-04
TEST_F(JournalRecoveryTest, DoesNotApplyADiscLogWithoutADiscState) {
  JournalStore& raw = store();
  ASSERT_TRUE(succeeded(raw.open(key_of(1), true)));
  ASSERT_TRUE(succeeded(raw.start_log(JournalLog::kDisc, 1)));

  EXPECT_TRUE(is_not_applied());
  EXPECT_FALSE(is_renamed());
}

// TU-104-05
TEST_F(JournalRecoveryTest, DoesNotApplyAStoppedJournal) {
  Journal& journal = written();
  journal.on_write(20, 4, image_of(std::byte{5}));
  StateRecord stopped;
  {
    DeviceSession session = lock_.begin_session("capture");
    stopped = capture_disc_state(session, kSource).state;
  }
  stopped.is_applicable = false;
  // 停止の後の記録と同じく、当ててよくない状態を書く
  journal.on_change(StopMarker{.reason = StopReason::kLimit});
  JournalStore& raw = *stores_.back();
  ASSERT_TRUE(succeeded(raw.start_log(JournalLog::kDisc, 9)));
  const DiscRecord record = stopped;
  const EncodedRecord encoded = encode_disc(9, record);
  ASSERT_TRUE(succeeded(raw.append(JournalLog::kDisc, encoded.pieces(), 9)));

  EXPECT_TRUE(is_not_applied());
  EXPECT_FALSE(is_renamed());
}

// TU-104-06
TEST_F(JournalRecoveryTest, ReturnsTheOverwriteWithoutWritingIt) {
  overwrite(written(), kWatched, std::byte{7});

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_EQ(summary_of(recovered.value_or_null()->images), (Summary{{kWatched, std::byte{7}}}));
  EXPECT_EQ(watched_block(), image_of(std::byte{1}));
}

// TU-104-07
TEST_F(JournalRecoveryTest, ReturnsTheOverwriteOfAWriteOnceDiscWithoutCandidates) {
  Journal& journal = written(100);
  journal.before_reclaimable(BlockCandidates{.physical = {{15, 5}}, .metadata = {}});
  overwrite(journal, kWatched, std::byte{7});

  Result<RecoveryResult> recovered = recover(100);

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_EQ(summary_of(recovered.value_or_null()->images), (Summary{{kWatched, std::byte{7}}}));
  EXPECT_TRUE(recovered.value_or_null()->candidates.empty());
}

// TU-104-09
TEST_F(JournalRecoveryTest, StopsAtTheStopMarker) {
  Journal& journal = written();
  journal.on_write(20, 4, image_of(std::byte{5}));
  journal.on_change(StopMarker{.reason = StopReason::kHostIo});
  journal.on_write(20, 8, image_of(std::byte{6}));

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_EQ(recovered.value_or_null()->changes.size(), 1U);
}

// TU-104-10
TEST_F(JournalRecoveryTest, FailsWhenAnotherMountUsesTheJournal) {
  static_cast<void>(written());
  JournalStore& reader = store();
  DeviceSession session = lock_.begin_session("recover");

  const Result<RecoveryResult> recovered =
      recover_journal(reader, key_of(1), session, std::nullopt, logger_);

  const Error* error = recovered.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kHostIo);
}

// TU-104-11
TEST_F(JournalRecoveryTest, DoesNotApplyADiscLogOfAnotherKey) {
  JournalStore& raw = store();
  ASSERT_TRUE(succeeded(raw.open(key_of(2), true)));
  ASSERT_TRUE(succeeded(raw.start_log(JournalLog::kDisc, 1)));
  raw.close();
  std::filesystem::rename(std::filesystem::path(root_) / journal_key_name(key_of(2)),
                          std::filesystem::path(root_) / journal_key_name(key_of(1)));

  EXPECT_TRUE(is_not_applied());
  EXPECT_FALSE(is_renamed());
}

// TU-104-12
TEST_F(JournalRecoveryTest, FailsWhenTheDiscLogCannotBeRead) {
  static_cast<void>(written());
  calls_.fail(fixture::FaultyFileCalls::Call::kRead);

  EXPECT_TRUE(is_not_applied());
}

// TU-104-13
TEST_F(JournalRecoveryTest, FailsWhenTheChangeLogCannotBeRead) {
  static_cast<void>(written());
  calls_.fail(fixture::FaultyFileCalls::Call::kRead, 2);

  EXPECT_TRUE(is_not_applied());
}

// TU-104-14
TEST_F(JournalRecoveryTest, AppliesTheChangesAfterTheNextBeginMarker) {
  Journal& journal = written();
  journal.on_write(20, 4, image_of(std::byte{5}));
  journal.on_change(StopMarker{.reason = StopReason::kHostIo});
  journal.on_write(20, 8, image_of(std::byte{6}));
  journal.on_change(BeginMarker{.is_resumed = false});
  journal.on_write(20, 12, image_of(std::byte{7}));

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  const std::vector<Sequenced<ChangeRecord>>& changes = recovered.value_or_null()->changes;
  ASSERT_EQ(changes.size(), 2U);
  EXPECT_EQ(std::get<DataRecord>(changes[1].record).offset, 12U);
  EXPECT_EQ(recovered.value_or_null()->next_sequence, 7U);
}

// TU-104-15
TEST_F(JournalRecoveryTest, DoesNotApplyAJournalThatCannotBeOpened) {
  static_cast<void>(written());
  calls_.fail(fixture::FaultyFileCalls::Call::kOpen);

  EXPECT_TRUE(is_not_applied());
}

// TU-104-16
TEST_F(JournalRecoveryTest, SkipsAChangeSegmentOfAnotherKey) {
  Journal& journal = written();
  journal.on_write(20, 4, image_of(std::byte{5}));
  close_writers();
  const std::filesystem::path segment =
      std::filesystem::path(root_) / journal_key_name(key_of(1)) / "changes-00000001.seg";
  std::vector<char> bytes;
  {
    std::ifstream in(segment, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  bytes.at(16) = static_cast<char>(0x00);
  {
    std::ofstream out(segment, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_TRUE(recovered.value_or_null()->changes.empty());
  EXPECT_TRUE(recovered.value_or_null()->had_leftover);
}

// TU-104-17
TEST_F(JournalRecoveryTest, ReturnsEveryOverwriteInOrder) {
  Journal& journal = written();
  overwrite(journal, kWatched + 32, std::byte{8});
  overwrite(journal, kWatched, std::byte{7});

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_EQ(summary_of(recovered.value_or_null()->images),
            (Summary{{kWatched + 32, std::byte{8}}, {kWatched, std::byte{7}}}));
}

// TU-104-18
TEST_F(JournalRecoveryTest, ContinuesWithTheStateOfTheLastOverwrite) {
  Journal& journal = written();
  overwrite(journal, kWatched, std::byte{7});
  overwrite(journal, kWatched, std::byte{8});

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  const std::optional<StateRecord>& state = recovered.value_or_null()->disc_state;
  ASSERT_TRUE(state.has_value());
  EXPECT_EQ(state->blocks.front().crc, crc64(image_of(std::byte{8})));
}

// TU-104-19
TEST_F(JournalRecoveryTest, SkipsAnAppendNoticeLeftByAnEarlierVersion) {
  overwrite(written(), kWatched, std::byte{7});
  JournalStore& writer = *stores_.back();
  const DiscRecord record = AppendNotice{.first = 200, .blocks = 32};
  const EncodedRecord encoded = encode_disc(3, record);
  const Result<bool> notice = writer.append(JournalLog::kDisc, encoded.pieces(), 3);
  ASSERT_NE(notice.value_or_null(), nullptr);

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_EQ(summary_of(recovered.value_or_null()->images), (Summary{{kWatched, std::byte{7}}}));
}

// TU-104-20
TEST_F(JournalRecoveryTest, LeavesOutTheRecordedChanges) {
  Journal& journal = written();
  journal.on_write(20, 0, image_of(std::byte{5}));
  journal.prune(
      Journal::Unrecorded{
          .gathered_at = Journal::Clock::now(), .through = journal.position(), .since = {}},
      true);
  journal.on_write(21, 0, image_of(std::byte{6}));

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  const std::vector<Sequenced<ChangeRecord>>& changes = recovered.value_or_null()->changes;
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_EQ(std::get<DataRecord>(changes[0].record).ino, 21U);
}

// TU-104-21
TEST_F(JournalRecoveryTest, JoinsTheCandidatesOfTheStateAndTheTail) {
  Journal& journal = written();
  journal.after_commit(std::nullopt, BlockCandidates{.physical = {{10, 5}}, .metadata = {}});
  journal.before_reclaimable(BlockCandidates{.physical = {{15, 5}}, .metadata = {{7, 3}}});

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_EQ(recovered.value_or_null()->candidates,
            (BlockCandidates{.physical = {{10, 10}}, .metadata = {{7, 3}}}));
}

// TU-104-24
TEST_F(JournalRecoveryTest, ReturnsNoCandidatesOfARejectedJournal) {
  written().before_reclaimable(BlockCandidates{.physical = {{15, 5}}, .metadata = {}});
  change_disc();

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_TRUE(recovered.value_or_null()->is_rejected);
  EXPECT_TRUE(recovered.value_or_null()->candidates.empty());
}

// TU-104-26
TEST_F(JournalRecoveryTest, ContinuesWithTheStateOfAnUnchangedDisc) {
  static_cast<void>(written());

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  const std::optional<StateRecord>& state = recovered.value_or_null()->disc_state;
  ASSERT_TRUE(state.has_value());
  EXPECT_EQ(state->blocks.front().crc, crc64(image_of(std::byte{1})));
}

// TU-104-27
TEST_F(JournalRecoveryTest, ContinuesWithTheOverwriteAndTheRecordedBlocksOfAWriteOnceDisc) {
  overwrite(written(100), kWatched, std::byte{7});

  Result<RecoveryResult> recovered = recover(132);

  ASSERT_NE(recovered.value_or_null(), nullptr);
  const std::optional<StateRecord>& state = recovered.value_or_null()->disc_state;
  ASSERT_TRUE(state.has_value());
  EXPECT_EQ(state->recorded_blocks, std::optional<std::uint64_t>{132});
  EXPECT_EQ(state->blocks.front().crc, crc64(image_of(std::byte{7})));
}

// TU-104-28
TEST_F(JournalRecoveryTest, ContinuesWithTheOverwriteOfAnUnreadableWriteOnceBlock) {
  overwrite(written(100), kWatched, std::byte{7});
  device_.inject_read_error(kWatched, SenseData{3, 0x11, 0});

  Result<RecoveryResult> recovered = recover(100);

  ASSERT_NE(recovered.value_or_null(), nullptr);
  const std::optional<StateRecord>& state = recovered.value_or_null()->disc_state;
  ASSERT_TRUE(state.has_value());
  EXPECT_EQ(state->blocks.front().crc, crc64(image_of(std::byte{7})));
}

// TU-104-29
TEST_F(JournalRecoveryTest, WritesNothingWhenTheChangesCannotBeRead) {
  overwrite(written(), kWatched, std::byte{7});
  // ディスクのログの .seg を読み終えた後の読み出しを失敗させる
  close_writers();
  const std::size_t before = calls_.count(fixture::FaultyFileCalls::Call::kRead);
  ASSERT_TRUE(succeeded(recover()));
  const std::size_t reads = calls_.count(fixture::FaultyFileCalls::Call::kRead) - before;
  calls_.fail(fixture::FaultyFileCalls::Call::kRead, before + (2 * reads) - 1);

  EXPECT_TRUE(is_not_applied());
  EXPECT_EQ(watched_block(), image_of(std::byte{1}));
}

// TU-104-30
TEST_F(JournalRecoveryTest, SkipsADiscSegmentThatStoppedBeforeItsHeader) {
  Journal& journal = written();
  journal.on_write(20, 4, image_of(std::byte{5}));
  close_writers();
  std::ofstream(std::filesystem::path(root_) / journal_key_name(key_of(1)) / "disc-00000009.seg")
      << "";

  Result<RecoveryResult> recovered = recover();

  ASSERT_NE(recovered.value_or_null(), nullptr);
  EXPECT_FALSE(recovered.value_or_null()->is_rejected);
  EXPECT_EQ(recovered.value_or_null()->changes.size(), 1U);
}

}  // namespace
}  // namespace rurifs
