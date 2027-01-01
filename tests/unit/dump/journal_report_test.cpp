#include "rurifs/dump/journal_report.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/dump/dump_cli.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/journal_store.hpp"
#include "rurifs/udf/journal_key.hpp"

namespace rurifs {
namespace {

JournalKey key_of(std::uint8_t value) {
  JournalKey key{};
  key.fill(std::byte{value});
  return key;
}

bool contains(std::string_view text, std::string_view needle) {
  return text.find(needle) != std::string_view::npos;
}

// 一時ディレクトリに、識別鍵 0xAB のジャーナルを書く
class JournalReportTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-journal-report-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    base_ = pattern;
    store_ =
        std::make_unique<JournalStore>(calls_, logger_, base_.string(), std::uint64_t{1} << 40U);
    const Result<void> prepared = store_->prepare_root();
    ASSERT_EQ(prepared.error_if_failed(), nullptr);
    journal_ = std::make_unique<Journal>(*store_, calls_, logger_,
                                         StateRecord{.blocks = {WatchedBlock{.lba = 64, .crc = 1}},
                                                     .recorded_blocks = 600000,
                                                     .is_applicable = true},
                                         key_of(0xAB));
    const Result<void> started = journal_->start(key_of(0xAB), false, 1);
    ASSERT_EQ(started.error_if_failed(), nullptr);
  }

  void TearDown() override {
    journal_.reset();
    store_.reset();
    std::filesystem::remove_all(base_);
  }

  [[nodiscard]] std::string directory() const {
    return (base_ / journal_key_name(key_of(0xAB))).string();
  }

  struct Output {
    int status = 0;
    std::string out;
    std::string err;
  };

  [[nodiscard]] Output report(Format format, const std::string& target) {
    store_->close();
    std::ostringstream out;
    std::ostringstream err;
    const int status = report_journal(target, format, out, err);
    return Output{.status = status, .out = out.str(), .err = err.str()};
  }

  PosixFileCalls calls_;
  Logger logger_;
  std::filesystem::path base_;
  std::unique_ptr<JournalStore> store_;
  std::unique_ptr<Journal> journal_;
};

// TU-107-01
TEST_F(JournalReportTest, ListsEveryKindOfRecordAsText) {
  const std::vector<std::byte> secret(5, std::byte{'s'});
  journal_->on_write(20, 0, secret);
  NamespaceRecord names;
  names.removed = {7};
  journal_->on_change(names);
  AttrChange change;
  change.size = 1;
  change.modify = FileTime{};
  journal_->on_change(AttributeRecord{.ino = 20, .change = change});
  journal_->on_change(
      AllocateRecord{.ino = 20, .mode = FallocateMode::kPunchHole, .offset = 0, .length = 4});
  NodeRecord node;
  node.node.ino = 21;
  journal_->on_change(node);
  journal_->on_change(StopMarker{.reason = StopReason::kHostIo});
  const std::vector<std::byte> image(kEccBlockSize);
  const std::vector<EccImage> images{EccImage{.lba = 25600, .bytes = image}};
  journal_->before_overwrite(images);
  // 以前の版が書いた書き込みの予告
  const DiscRecord record = AppendNotice{.first = 600000, .blocks = 32};
  const EncodedRecord encoded = encode_disc(3, record);
  const Result<bool> notice = store_->append(JournalLog::kDisc, encoded.pieces(), 3);
  ASSERT_NE(notice.value_or_null(), nullptr);

  const Output output = report(Format::kText, directory());

  EXPECT_EQ(output.status, kExitSuccess);
  EXPECT_TRUE(contains(output.out, "journal: " + directory() + "\nchanges:\n"));
  EXPECT_TRUE(contains(output.out, "  #1 begin resumed=no\n"));
  EXPECT_TRUE(contains(output.out, "  #2 data ino=20 offset=0 length=5\n"));
  EXPECT_TRUE(contains(output.out, "  #3 namespace entries=0 nodes=0 removed=1\n"));
  EXPECT_TRUE(contains(output.out, "  #4 attributes ino=20 changed=size,mtime\n"));
  EXPECT_TRUE(contains(output.out, "  #5 allocate ino=20 mode=punch_hole offset=0 length=4\n"));
  EXPECT_TRUE(contains(output.out, "  #6 node ino=21\n"));
  EXPECT_TRUE(contains(output.out, "  #7 stop reason=host_io\n"));
  EXPECT_TRUE(
      contains(output.out, "disc:\n  #1 state blocks=1 recorded_blocks=600000 applicable=yes\n"));
  EXPECT_TRUE(contains(output.out, "  #2 overwrite ecc_blocks=1 lba=25600\n"));
  EXPECT_TRUE(contains(output.out, "  #3 append lba=600000 blocks=32\n"));
  EXPECT_FALSE(contains(output.out, "sssss"));
}

// TU-107-02
TEST_F(JournalReportTest, ListsTheRecordsAsJson) {
  AttrChange change;
  change.mode = 0600;
  journal_->on_change(AttributeRecord{.ino = 20, .change = change});

  const Output output = report(Format::kJson, directory());

  EXPECT_EQ(output.status, kExitSuccess);
  EXPECT_TRUE(contains(output.out, R"("journal":)"));
  EXPECT_TRUE(contains(output.out, R"("kind":"attributes")"));
  EXPECT_TRUE(contains(output.out, R"("changed":["mode"])"));
  EXPECT_TRUE(contains(output.out, R"("resumed":false)"));
  EXPECT_TRUE(contains(output.out, R"("recorded_blocks":600000)"));
  EXPECT_TRUE(contains(output.out, R"("applicable":true)"));
}

// TU-107-03
TEST_F(JournalReportTest, OmitsTheRecordedBlocksOfABdReState) {
  journal_->after_commit(std::nullopt, {});

  const Output output = report(Format::kText, directory());

  EXPECT_TRUE(contains(output.out, "state blocks=1 applicable=yes\n"));
}

// TU-107-04
TEST_F(JournalReportTest, ReadsARejectedJournal) {
  const std::string rejected = directory() + ".rejected-20261220T000000";
  store_->close();
  std::filesystem::rename(directory(), rejected);

  const Output output = report(Format::kText, rejected);

  EXPECT_EQ(output.status, kExitSuccess);
  EXPECT_TRUE(contains(output.out, "begin resumed=no"));
}

// TU-107-05
TEST_F(JournalReportTest, FailsForAMissingDirectory) {
  const Output output = report(Format::kText, directory() + "-missing");

  EXPECT_EQ(output.status, kExitFailure);
}

// TU-107-06
TEST_F(JournalReportTest, FailsForADirectoryNotNamedAfterAKey) {
  const Output output = report(Format::kText, base_.string());

  EXPECT_EQ(output.status, kExitFailure);
  EXPECT_TRUE(contains(output.err, "not a journal directory"));
}

// TU-107-07
TEST_F(JournalReportTest, FailsForSegmentsOfAnotherKey) {
  store_->close();
  const std::string other = (base_ / journal_key_name(key_of(0xCD))).string();
  std::filesystem::rename(directory(), other);

  const Output output = report(Format::kText, other);

  EXPECT_EQ(output.status, kExitFailure);
  EXPECT_TRUE(contains(output.err, "cannot be read"));
}

// TU-107-08
TEST_F(JournalReportTest, AcceptsATrailingSlash) {
  const Output output = report(Format::kText, directory() + "/");

  EXPECT_EQ(output.status, kExitSuccess);
}

// TU-107-09
TEST(JournalKeyOfDirectoryTest, RejectsANameThatIsNotHexadecimal) {
  EXPECT_FALSE(journal_key_of_directory("zz000000000000000000000000000000").has_value());
}

// TU-107-10
TEST(JournalKeyOfDirectoryTest, ReadsTheKeyFromTheName) {
  EXPECT_EQ(journal_key_of_directory("abababababababababababababababab"),
            std::optional<JournalKey>{key_of(0xAB)});
}

// TU-107-11
TEST_F(JournalReportTest, NamesEveryAllocateMode) {
  for (const FallocateMode mode :
       {FallocateMode::kReserve, FallocateMode::kReserveKeepSize, FallocateMode::kZeroRange,
        FallocateMode::kZeroRangeKeepSize, FallocateMode::kUnsupported}) {
    journal_->on_change(AllocateRecord{.ino = 20, .mode = mode, .offset = 0, .length = 1});
  }

  const Output output = report(Format::kText, directory());

  for (const std::string_view name : {"mode=reserve ", "mode=reserve_keep_size ", "mode=zero ",
                                      "mode=zero_keep_size ", "mode=unsupported "}) {
    EXPECT_TRUE(contains(output.out, name)) << name;
  }
}

// TU-107-12
TEST_F(JournalReportTest, NamesTheOwnerGroupAndAccessTimeChanges) {
  AttrChange change;
  change.uid = 1;
  change.gid = 2;
  change.access = FileTime{};
  journal_->on_change(AttributeRecord{.ino = 20, .change = change});

  const Output output = report(Format::kText, directory());

  EXPECT_TRUE(contains(output.out, "changed=uid,gid,atime\n"));
}

// TU-107-13
TEST_F(JournalReportTest, NamesTheLimitAsTheStopReason) {
  journal_->on_change(StopMarker{.reason = StopReason::kLimit});

  const Output output = report(Format::kText, directory());

  EXPECT_TRUE(contains(output.out, "stop reason=limit\n"));
}

// TU-107-14
TEST_F(JournalReportTest, OmitsTheLbaOfAnOverwriteWithoutImages) {
  journal_->before_overwrite({});

  const Output output = report(Format::kText, directory());

  EXPECT_TRUE(contains(output.out, "overwrite ecc_blocks=0\n"));
}

// TU-107-15
TEST_F(JournalReportTest, WritesTheAllocateModeAsAJsonString) {
  journal_->on_change(
      AllocateRecord{.ino = 20, .mode = FallocateMode::kPunchHole, .offset = 0, .length = 1});

  const Output output = report(Format::kJson, directory());

  EXPECT_TRUE(contains(output.out, R"("mode":"punch_hole")"));
}

// TU-107-16
TEST_F(JournalReportTest, FailsWhenASegmentCannotBeRead) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root reads files without permission";
  }
  store_->close();
  std::filesystem::permissions(std::filesystem::path(directory()) / "changes-00000001.seg",
                               std::filesystem::perms::none);

  const Output output = report(Format::kText, directory());

  EXPECT_EQ(output.status, kExitFailure);
}

// TU-107-17
TEST(JournalKeyOfDirectoryTest, RejectsANameWithAPartialHexPair) {
  EXPECT_FALSE(journal_key_of_directory("azababababababababababababababab").has_value());
}

// TU-107-18
TEST_F(JournalReportTest, FailsForADiscLogOfAnotherKey) {
  store_->close();
  const std::filesystem::path disc = std::filesystem::path(directory()) / "disc-00000001.seg";
  std::vector<char> bytes;
  {
    std::ifstream in(disc, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  bytes.at(16) = static_cast<char>(0x00);
  {
    std::ofstream out(disc, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

  const Output output = report(Format::kText, directory());

  EXPECT_EQ(output.status, kExitFailure);
}

// TU-107-19
TEST_F(JournalReportTest, FailsWhenADiscSegmentCannotBeRead) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root reads files without permission";
  }
  store_->close();
  std::filesystem::permissions(std::filesystem::path(directory()) / "disc-00000001.seg",
                               std::filesystem::perms::none);

  const Output output = report(Format::kText, directory());

  EXPECT_EQ(output.status, kExitFailure);
}

// TU-107-20
TEST_F(JournalReportTest, NamesThePartialReplayAsTheStopReason) {
  journal_->on_change(StopMarker{.reason = StopReason::kNotReplayed});

  const Output output = report(Format::kText, directory());

  EXPECT_TRUE(contains(output.out, "stop reason=not_replayed\n"));
}

// TU-107-21
TEST_F(JournalReportTest, ShowsWhatTheRecordedMarkerLeavesUnrecorded) {
  journal_->on_change(RecordedMarker{.through = 9, .unrecorded = {{.ino = 20, .first = 4}}});

  const Output output = report(Format::kText, directory());

  EXPECT_TRUE(contains(output.out, "recorded through=9 unrecorded=1\n"));
}

// TU-107-22
TEST_F(JournalReportTest, ListsCandidates) {
  journal_->before_reclaimable(
      BlockCandidates{.physical = {{10, 2}, {20, 1}}, .metadata = {{7, 2}}});

  const Output output = report(Format::kText, directory());

  EXPECT_TRUE(contains(output.out, "candidates physical_blocks=3 metadata_blocks=2\n"));
}

// TU-107-23
TEST_F(JournalReportTest, ListsTheCandidatesOfAState) {
  journal_->after_commit(std::nullopt,
                         BlockCandidates{.physical = {{10, 3}}, .metadata = {{7, 2}}});

  const Output output = report(Format::kText, directory());

  EXPECT_TRUE(
      contains(output.out, "state blocks=1 applicable=yes physical_blocks=3 metadata_blocks=2\n"));
}

}  // namespace
}  // namespace rurifs
