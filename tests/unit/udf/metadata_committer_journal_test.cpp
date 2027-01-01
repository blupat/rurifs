#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/overwrite_observer.hpp"
#include "rurifs/udf/xattr_space.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/fixture/writable_volume.hpp"
#include "support/image/udf_crc.hpp"

namespace rurifs {
namespace {

using fixture::BdrVolume;
using fixture::creating_in;
using fixture::directory_rewrite;
using fixture::kBdrRootBlock;
using fixture::metadata_block;
using fixture::MountedVolume;
using fixture::record_of;
using fixture::Recording;
using fixture::WritableVolume;

constexpr Lba kLvidEccLba = 64;
constexpr std::uint64_t kDirId = 200;

// 受けた知らせを覚える OverwriteObserver
class RecordedNotices final : public OverwriteObserver {
 public:
  void before_overwrite(std::span<const EccImage> images) override {
    for (const EccImage& image : images) {
      overwritten.push_back(image.lba);
      contents.emplace_back(image.bytes.begin(), image.bytes.end());
    }
  }
  void before_reclaimable(const BlockCandidates& /*added*/) override {}
  void after_commit(std::optional<std::uint64_t> recorded_blocks,
                    const BlockCandidates& /*remaining*/) override {
    commits.push_back(recorded_blocks);
  }
  void after_incomplete_commit() override {}
  void after_recovery(const BlockCandidates& /*remaining*/) override {}
  [[nodiscard]] bool is_recording_overwrites() const noexcept override { return true; }

  std::vector<Lba> overwritten;
  std::vector<std::vector<std::byte>> contents;
  std::vector<std::optional<std::uint64_t>> commits;
};

// BD-RE の仮想ディスクと、その上の MetadataCommitter
struct Rewritable {
  Rewritable() : is_ready(volume.format() && volume.populate(0)) {
    if (!is_ready) {
      return;
    }
    mounted = volume.mount();
    if (!mounted.has_value()) {
      return;
    }
    targets = *commit_targets_of(mounted->layout, fixture::kDataStartBlock);
    committer.emplace(targets, std::move(*mounted->free_space), volume.logger(),
                      DataWriteMode::kVerified, 0);
  }

  [[nodiscard]] Result<void> record_key(const JournalKey& key) {
    DeviceSession session = volume.lock().begin_session("key");
    return committer->record_journal_key(session, key, IntegrityValues{});
  }

  [[nodiscard]] std::optional<JournalKey> key_at(std::uint32_t block) {
    DeviceSession session = volume.lock().begin_session("read");
    const MetadataEntries entries =
        metadata_entries_of(mounted->layout).value_or(MetadataEntries{});
    const Result<std::optional<JournalKey>> read =
        read_journal_key(session, entries, block == targets.metadata_mirror_block);
    const std::optional<JournalKey>* key = read.value_or_null();
    return key == nullptr ? std::nullopt : *key;
  }

  WritableVolume volume;
  bool is_ready;
  std::optional<MountedVolume> mounted;
  CommitTargets targets;
  std::optional<MetadataCommitter> committer;
};

Result<void> close_of(Rewritable& disc) {
  DeviceSession session = disc.volume.lock().begin_session("close");
  return disc.committer->close_integrity(session);
}

JournalKey key_of(std::uint8_t value) {
  JournalKey key{};
  key.fill(std::byte{value});
  return key;
}

// LVID の Integrity Type（Descriptor Tag と記録日時の後ろ）
std::uint32_t integrity_type_at(WritableVolume& volume) {
  constexpr std::size_t kIntegrityTypeOffset = 28;
  const std::vector<std::byte> block = volume.read_lba(kLvidEccLba);
  return std::to_integer<std::uint32_t>(block[kIntegrityTypeOffset]);
}

// TU-83-313
TEST(MetadataCommitterJournalTest, RecordsTheJournalKeyInBothEntries) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const Result<void> recorded = disc.record_key(key_of(0x42));

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  EXPECT_EQ(disc.key_at(disc.targets.metadata_file_block), key_of(0x42));
  EXPECT_EQ(disc.key_at(disc.targets.metadata_mirror_block), key_of(0x42));
}

// TU-83-314
TEST(MetadataCommitterJournalTest, OpensTheLogicalVolumeBeforeRecordingTheKey) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());

  // When
  const Result<void> recorded = disc.record_key(key_of(1));

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  EXPECT_EQ(integrity_type_at(disc.volume), 0U);
}

// TU-83-315
TEST(MetadataCommitterJournalTest, ClosesTheLogicalVolumeWithTheGivenValuesAfterTheKey) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Result<void> keyed = disc.record_key(key_of(1));
  ASSERT_EQ(keyed.error_if_failed(), nullptr);

  // When
  const Result<void> closed = close_of(disc);

  // Then
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  EXPECT_EQ(integrity_type_at(disc.volume), 1U);
}

// TU-83-316
TEST(MetadataCommitterJournalTest, NotifiesTheKeyOverwritesAndTheCommit) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  RecordedNotices notices;
  disc.committer->set_observer(&notices);

  // When
  const Result<void> recorded = disc.record_key(key_of(1));

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  const Lba metadata_ecc = disc.targets.partition_start + disc.targets.metadata_file_block -
                           ((disc.targets.partition_start + disc.targets.metadata_file_block) % 32);
  EXPECT_NE(std::ranges::find(notices.overwritten, kLvidEccLba), notices.overwritten.end());
  EXPECT_NE(std::ranges::find(notices.overwritten, metadata_ecc), notices.overwritten.end());
  ASSERT_EQ(notices.commits.size(), 1U);
  EXPECT_FALSE(notices.commits.front().has_value());
}

// TU-83-317
TEST(MetadataCommitterJournalTest, PassesTheBytesItOverwrites) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  RecordedNotices notices;
  disc.committer->set_observer(&notices);

  // When
  const Result<void> keyed = disc.record_key(key_of(1));
  ASSERT_EQ(keyed.error_if_failed(), nullptr);

  // Then
  ASSERT_FALSE(notices.overwritten.empty());
  const Lba last = notices.overwritten.back();
  std::vector<std::byte> on_disc;
  for (std::uint32_t block = 0; block < 32; ++block) {
    const std::vector<std::byte> read = disc.volume.read_lba(last + block);
    on_disc.insert(on_disc.end(), read.begin(), read.end());
  }
  EXPECT_EQ(notices.contents.back(), on_disc);
}

// TU-83-318
TEST(MetadataCommitterJournalTest, FailsToRecordTheKeyWhenTheEntryCannotBeRead) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.volume.device().add_injection_rule(
      InjectionRule{.opcode = std::nullopt,
                    .lba = disc.targets.partition_start + disc.targets.metadata_file_block,
                    .skip_count = 0,
                    .fire_count = 100,
                    .sense = SenseData{3, 0x11, 0}});

  // When
  const Result<void> recorded = disc.record_key(key_of(1));

  // Then
  EXPECT_NE(recorded.error_if_failed(), nullptr);
}

// TU-83-319
TEST(MetadataCommitterJournalTest, ClosesALogicalVolumeExpectedToBeClosedWithoutARecord) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  disc.committer->expect_close(IntegrityValues{});

  // When
  const Result<void> closed = close_of(disc);

  // Then
  ASSERT_EQ(closed.error_if_failed(), nullptr);
  EXPECT_EQ(integrity_type_at(disc.volume), 1U);
}

// TU-83-320
TEST(MetadataCommitterJournalTest, NotifiesTheOverwritesAndTheRecordedBlocksOnABdR) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  RecordedNotices notices;
  recording.committer->set_observer(&notices);

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_EQ(committed.error_if_failed(), nullptr);
  EXPECT_FALSE(notices.overwritten.empty());
  ASSERT_EQ(notices.commits.size(), 1U);
  ASSERT_TRUE(notices.commits.front().has_value());
  EXPECT_EQ(*notices.commits.front(), recording.committer->recorded_blocks());
}

// TU-83-321
TEST(MetadataCommitterJournalTest, DoesNotNotifyACommitThatFailed) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  RecordedNotices notices;
  recording.committer->set_observer(&notices);
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = kOpcodeWrite12,
                                                         .lba = fixture::nwa_of(volume, 2),
                                                         .skip_count = 0,
                                                         .fire_count = 2,
                                                         .sense = SenseData{3, 0x0C, 0}});

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  EXPECT_NE(committed.error_if_failed(), nullptr);
  EXPECT_TRUE(notices.commits.empty());
}

// TU-83-322
TEST(MetadataCommitterJournalTest, HasNoRecordedBlocksOnABdRe) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());

  // Then
  EXPECT_FALSE(disc.committer->recorded_blocks().has_value());
}

// Extended File Entry の欄の位置
constexpr std::size_t kTagCrcOffset = 8;
constexpr std::size_t kTagCrcLengthOffset = 10;
constexpr std::size_t kAttributesLengthOffset = 208;
constexpr std::size_t kDescriptorsLengthOffset = 212;
constexpr std::size_t kEntryHead = 216;

std::uint32_t le32_of(std::span<const std::byte> bytes, std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t index = 0; index < 4; ++index) {
    value |= std::to_integer<std::uint32_t>(bytes[offset + index]) << (8U * index);
  }
  return value;
}

void put_le(std::span<std::byte> bytes, std::size_t offset, std::uint32_t value,
            std::size_t width) {
  for (std::size_t index = 0; index < width; ++index) {
    bytes[offset + index] = static_cast<std::byte>((value >> (8U * index)) & 0xFFU);
  }
}

// Metadata File の Extended File Entry の Extended Attributes 欄を `space` に書き換え、Tag
// を入れ直す
bool rewrite_metadata_space(Rewritable& disc, std::vector<std::byte> space) {
  const Lba lba = disc.targets.partition_start + disc.targets.metadata_file_block;
  const std::vector<std::byte> entry = disc.volume.read_lba(lba);
  const std::uint32_t attributes = le32_of(entry, kAttributesLengthOffset);
  const std::uint32_t descriptors = le32_of(entry, kDescriptorsLengthOffset);
  const auto first_descriptor =
      entry.begin() + static_cast<std::ptrdiff_t>(kEntryHead + attributes);
  std::vector<std::byte> block(entry.begin(), entry.begin() + kEntryHead);
  if (space.size() >= 16) {
    stamp_attribute_header(space, disc.targets.metadata_file_block);
  }
  block.insert(block.end(), space.begin(), space.end());
  block.insert(block.end(), first_descriptor, first_descriptor + descriptors);
  const std::size_t used = block.size();
  if (used > kLogicalBlockSize) {
    return false;
  }
  block.resize(kLogicalBlockSize);
  put_le(block, kAttributesLengthOffset, static_cast<std::uint32_t>(space.size()), 4);
  put_le(block, kTagCrcLengthOffset, static_cast<std::uint32_t>(used - image::kTagSize), 2);
  put_le(block, kTagCrcOffset,
         image::crc_ccitt(std::span{block}.subspan(image::kTagSize, used - image::kTagSize)), 2);
  block[image::kTagChecksumOffset] = std::byte{image::tag_checksum(block)};
  return disc.volume.write_lba(lba, block);
}

// TU-83-323
TEST(MetadataCommitterJournalTest, FailsToRecordTheKeyInABrokenAttributesSpace) {
  // Given
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  ASSERT_TRUE(rewrite_metadata_space(disc, std::vector<std::byte>(8, std::byte{1})));

  // When
  const Result<void> recorded = disc.record_key(key_of(1));

  // Then
  const Error* error = recorded.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-83-324
TEST(MetadataCommitterJournalTest, FailsToRecordTheKeyWhenTheEntryHasNoRoomForIt) {
  // Given: 識別鍵の無い Extended Attributes 欄に属性を置き、識別鍵を足すと欄（2048 − 216）には
  // 収まるが、Allocation Descriptor と合わせると File Entry に収まらない大きさにする
  Rewritable disc;
  ASSERT_TRUE(disc.committer.has_value());
  const Lba lba = disc.targets.partition_start + disc.targets.metadata_file_block;
  const std::uint32_t descriptors = le32_of(disc.volume.read_lba(lba), kDescriptorsLengthOffset);
  constexpr std::size_t kRoom = kLogicalBlockSize - kEntryHead;
  std::optional<std::vector<std::byte>> tight;
  for (std::size_t length = 1; length < kRoom && !tight.has_value(); ++length) {
    const std::vector<XattrEntry> entries{XattrEntry{
        .name = "user.pad", .value = std::vector<std::byte>(length), .read_only = false}};
    const std::vector<std::byte> space = new_xattr_spaces(entries, kRoom).embedded;
    const Result<std::vector<std::byte>> keyed = with_journal_key(space, key_of(1));
    const std::vector<std::byte>* with_key = keyed.value_or_null();
    const bool is_tight =
        with_key != nullptr && with_key->size() <= kRoom && with_key->size() + descriptors > kRoom;
    if (is_tight) {
      tight = space;
    }
  }
  ASSERT_TRUE(tight.has_value());
  ASSERT_TRUE(rewrite_metadata_space(disc, *tight));

  // When
  const Result<void> recorded = disc.record_key(key_of(1));

  // Then
  const Error* error = recorded.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNoSpace);
}

// TU-83-325
TEST(MetadataCommitterJournalTest, RecordsTheJournalKeyOnABdRAndNotifiesTheRecordedBlocks) {
  // Given
  BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  RecordedNotices notices;
  recording.committer->set_observer(&notices);

  // When
  Result<void> recorded = Result<void>{};
  {
    DeviceSession session = volume.lock().begin_session("key");
    recorded = recording.committer->record_journal_key(session, key_of(3), IntegrityValues{});
  }

  // Then
  ASSERT_EQ(recorded.error_if_failed(), nullptr);
  ASSERT_EQ(notices.commits.size(), 1U);
  ASSERT_TRUE(notices.commits.front().has_value());
  EXPECT_EQ(*notices.commits.front(), recording.committer->recorded_blocks());
}

// Metadata Partition の `block` を含む ECC ブロックの LBA
Lba ecc_of(BdrVolume& volume, std::uint32_t block) {
  const std::optional<fixture::Mounted> mounted = volume.mount();
  const Lba lba =
      mounted.has_value() ? mounted->free_space.metadata.lba_of(block).value_or(0) : Lba{0};
  return lba - (lba % kLogicalBlocksPerEccBlock);
}

// 上書きを知らせた時点までに、デバイスが受けた書き込みの数を覚える
class WritesAtOverwrite final : public OverwriteObserver {
 public:
  explicit WritesAtOverwrite(const std::vector<Lba>& writes) : writes_(writes) {}

  void before_overwrite(std::span<const EccImage> images) override {
    overwritten.clear();
    for (const EccImage& image : images) {
      overwritten.push_back(image.lba);
    }
    writes_before = writes_.size();
  }
  void before_reclaimable(const BlockCandidates& /*added*/) override {}
  void after_commit(std::optional<std::uint64_t> /*recorded_blocks*/,
                    const BlockCandidates& /*remaining*/) override {}
  void after_incomplete_commit() override {}
  void after_recovery(const BlockCandidates& /*remaining*/) override {}
  [[nodiscard]] bool is_recording_overwrites() const noexcept override { return true; }

  std::vector<Lba> overwritten;  // 最後の知らせ
  std::size_t writes_before = 0;

 private:
  const std::vector<Lba>& writes_;
};

// TU-83-383
TEST(MetadataCommitterJournalTest, NotifiesEveryBlockToSwitchOnAWriteOnceDisc) {
  // Given: ルートと、後で記録したディレクトリの File Entry は、別の ECC ブロックにある
  BdrVolume volume;
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const LogicalBlockAddress root = metadata_block(kBdrRootBlock);
  const Result<std::vector<LogicalBlockAddress>> created =
      recording.commit(creating_in(root, {}, "dir", kDirId, true));
  ASSERT_NE(created.value_or_null(), nullptr);
  const LogicalBlockAddress directory = created.value_or_null()->front();
  WritesAtOverwrite observer(volume.device().writes);
  recording.committer->set_observer(&observer);
  CommitRequest request;
  request.directories.push_back(
      directory_rewrite(root, root, {record_of("dir", directory, kDirId, true)}));
  request.directories.push_back(directory_rewrite(directory, root, {}));
  request.directories.back().switches_first = true;

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(request);

  // Then
  ASSERT_NE(committed.value_or_null(), nullptr);
  const Lba directory_ecc = ecc_of(volume, directory.logical_block_number);
  const Lba root_ecc = ecc_of(volume, kBdrRootBlock);
  ASSERT_NE(directory_ecc, root_ecc);
  EXPECT_EQ(observer.overwritten, (std::vector<Lba>{root_ecc, directory_ecc}));
  const std::vector<Lba> after(
      volume.device().writes.begin() + static_cast<std::ptrdiff_t>(observer.writes_before),
      volume.device().writes.end());
  EXPECT_EQ(after, (std::vector<Lba>{directory_ecc, root_ecc}));
}

// TU-83-437
TEST(MetadataCommitterJournalTest, WritesTheParentOfANewDestinationFirstOnAWriteOnceDisc) {
  // Given: ルートと "dir" の File Entry は、別の ECC ブロックにある
  BdrVolume volume;
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const LogicalBlockAddress root = metadata_block(kBdrRootBlock);
  const Result<std::vector<LogicalBlockAddress>> created =
      recording.commit(creating_in(root, {}, "dir", kDirId, true));
  ASSERT_NE(created.value_or_null(), nullptr);
  const LogicalBlockAddress directory = created.value_or_null()->front();
  WritesAtOverwrite observer(volume.device().writes);
  recording.committer->set_observer(&observer);
  CommitRequest request = creating_in(directory, {}, "new", kDirId + 1, true);
  request.directories.back().switches_first = true;
  request.directories.push_back(
      directory_rewrite(root, root, {record_of("dir", directory, kDirId, true)}));

  // When
  const Result<std::vector<LogicalBlockAddress>> committed = recording.commit(request);

  // Then
  ASSERT_NE(committed.value_or_null(), nullptr);
  const std::vector<Lba> after(
      volume.device().writes.begin() + static_cast<std::ptrdiff_t>(observer.writes_before),
      volume.device().writes.end());
  EXPECT_EQ(after, (std::vector<Lba>{ecc_of(volume, directory.logical_block_number),
                                     ecc_of(volume, kBdrRootBlock)}));
}

// TU-83-444
TEST(MetadataCommitterJournalTest, StopsWhenAnEccBlockToSwitchCannotBeReadOnAWriteOnceDisc) {
  // Given
  BdrVolume volume;
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  volume.device().inner.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = ecc_of(volume, kBdrRootBlock),
                    .skip_count = 0,
                    .fire_count = 1000,
                    .sense = SenseData{kSenseKeyMediumError, 0x11, 0x00}});
  const CommitRequest request = creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true);

  // When
  const Result<std::vector<LogicalBlockAddress>> failed = recording.commit(request);

  // Then
  EXPECT_NE(failed.error_if_failed(), nullptr);
  const Result<std::vector<LogicalBlockAddress>> next = recording.commit(request);
  ASSERT_NE(next.error_if_failed(), nullptr);
  EXPECT_EQ(next.error_if_failed()->code, ErrorCode::kReadOnly);
}

// TU-83-384
TEST(MetadataCommitterJournalTest, WritesTheRecoveredBlocksFirstOnAWriteOnceDisc) {
  // Given: 表に、ルートの File Entry のある ECC ブロックの中身を入れる
  BdrVolume volume;
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba root_ecc = ecc_of(volume, kBdrRootBlock);
  {
    DeviceSession session = volume.lock().begin_session("put");
    std::vector<std::byte> block(kEccBlockSize);
    ASSERT_TRUE(static_cast<bool>(session.read10(root_ecc, kLogicalBlocksPerEccBlock, block)));
    session.recovered().put(root_ecc, block);
  }
  const std::size_t before = volume.device().writes.size();

  // When
  const Result<std::vector<LogicalBlockAddress>> committed =
      recording.commit(creating_in(metadata_block(kBdrRootBlock), {}, "dir", kDirId, true));

  // Then
  ASSERT_NE(committed.value_or_null(), nullptr);
  ASSERT_GT(volume.device().writes.size(), before);
  EXPECT_EQ(volume.device().writes[before], root_ecc);
}

// TU-83-386
TEST(MetadataCommitterJournalTest, AsksTheTracksAgainAfterAFailedRecovery) {
  // Given: 表に、ルートの File Entry と LVID の ECC ブロックを入れ、後のほうを書けなくする
  BdrVolume volume;
  Recording recording(volume);
  ASSERT_TRUE(recording.committer.has_value());
  const Lba root_ecc = ecc_of(volume, kBdrRootBlock);
  DeviceSession session = volume.lock().begin_session("recover");
  for (const Lba lba : {root_ecc, kLvidEccLba}) {
    std::vector<std::byte> block(kEccBlockSize);
    ASSERT_TRUE(static_cast<bool>(session.read10(lba, kLogicalBlocksPerEccBlock, block)));
    // 今と同じ中身なら、書けなくても読み直しで書けたとみなす
    block.back() ^= std::byte{1};
    session.recovered().put(lba, block);
  }
  volume.device().inner.add_injection_rule(InjectionRule{.opcode = 0xAA,
                                                         .lba = kLvidEccLba,
                                                         .skip_count = 0,
                                                         .fire_count = 1000,
                                                         .sense = SenseData{3, 0x0C, 0}});
  const Result<std::vector<LogicalBlockAddress>> refused =
      recording.committer->commit(session, CommitRequest{});
  ASSERT_NE(refused.error_if_failed(), nullptr);
  // 上書きのコピーの記録先が決まり、NWA が進む
  ASSERT_TRUE(static_cast<bool>(session.synchronize_cache()));

  // When
  const Result<std::vector<DataRun>> allocated = recording.committer->allocate_data(session, 1);

  // Then
  ASSERT_NE(allocated.value_or_null(), nullptr);
  const Result<TrackSpace> tracks = TrackSpace::load(session, recording.mounted->metadata_last);
  ASSERT_NE(tracks.value_or_null(), nullptr);
  EXPECT_EQ(recording.committer->free_blocks() + kLogicalBlocksPerEccBlock,
            tracks.value_or_null()->free_blocks());
}

}  // namespace
}  // namespace rurifs
