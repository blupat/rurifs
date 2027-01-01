#include "rurifs/fs/journal_format.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

#include "rurifs/common/checksum.hpp"
#include "support/fixture/journal_bytes.hpp"

namespace rurifs {
namespace {

constexpr std::size_t kCrcOffset = 24;

JournalKey key_of(std::uint8_t value) {
  JournalKey key{};
  key.fill(std::byte{value});
  return key;
}

std::vector<std::byte> segment_of(JournalLog log, std::span<const std::vector<std::byte>> records,
                                  const JournalKey& key = key_of(1)) {
  std::vector<std::byte> segment = encode_segment_header(
      SegmentHeader{.log = log, .number = 3, .key = key, .first_sequence = 10});
  for (const std::vector<std::byte>& record : records) {
    segment.insert(segment.end(), record.begin(), record.end());
  }
  return segment;
}

std::vector<Sequenced<ChangeRecord>> changes_of(std::span<const std::vector<std::byte>> records) {
  const std::vector<std::byte> segment = segment_of(JournalLog::kChanges, records);
  Result<std::vector<Sequenced<ChangeRecord>>> decoded = decode_changes(segment, key_of(1));
  const std::vector<Sequenced<ChangeRecord>>* value = decoded.value_or_null();
  EXPECT_NE(value, nullptr);
  return value == nullptr ? std::vector<Sequenced<ChangeRecord>>{} : *value;
}

std::vector<Sequenced<DiscRecord>> discs_of(std::span<const std::vector<std::byte>> records) {
  const std::vector<std::byte> segment = segment_of(JournalLog::kDisc, records);
  Result<std::vector<Sequenced<DiscRecord>>> decoded = decode_discs(segment, key_of(1));
  const std::vector<Sequenced<DiscRecord>>* value = decoded.value_or_null();
  EXPECT_NE(value, nullptr);
  return value == nullptr ? std::vector<Sequenced<DiscRecord>>{} : *value;
}

ChangeRecord round_trip(const ChangeRecord& record) {
  const std::vector<std::vector<std::byte>> records{fixture::change_bytes(7, record)};
  const std::vector<Sequenced<ChangeRecord>> decoded = changes_of(records);
  EXPECT_EQ(decoded.size(), 1U);
  if (decoded.empty()) {
    return BeginMarker{};
  }
  EXPECT_EQ(decoded.front().sequence, 7U);
  return decoded.front().record;
}

DiscRecord round_trip(const DiscRecord& record) {
  const std::vector<std::vector<std::byte>> records{fixture::disc_bytes(9, record)};
  const std::vector<Sequenced<DiscRecord>> decoded = discs_of(records);
  EXPECT_EQ(decoded.size(), 1U);
  if (decoded.empty()) {
    return AppendNotice{};
  }
  EXPECT_EQ(decoded.front().sequence, 9U);
  return decoded.front().record;
}

void put_le32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
  for (std::size_t index = 0; index < 4; ++index) {
    bytes[offset + index] = static_cast<std::byte>((value >> (8U * index)) & 0xFFU);
  }
}

// CRC を計算し直す
void reseal(std::vector<std::byte>& record) {
  put_le32(record, kCrcOffset, 0);
  put_le32(record, kCrcOffset, crc32c(record));
}

FileTime time_of(std::int64_t microseconds) {
  return FileTime{std::chrono::microseconds{microseconds}};
}

NodeValue sample_node() {
  NodeValue node;
  node.ino = 22;
  node.kind = FileKind::kSymlink;
  node.unique_id = 20;
  node.mode = 0644;
  node.uid = 1000;
  node.gid = 100;
  node.link_count = 2;
  node.size = 5;
  node.times.access = time_of(1);
  node.times.modify = time_of(2);
  node.times.attribute = time_of(3);
  node.times.create = time_of(4);
  node.times.access_invalid = true;
  node.times.modify_invalid = true;
  node.times.attribute_invalid = true;
  node.times.create_invalid = true;
  node.symlink_target = "a/b";
  node.spaces.embedded = {std::byte{1}, std::byte{2}};
  node.spaces.icb = {std::byte{3}};
  return node;
}

void expect_node(const NodeValue& actual, const NodeValue& expected) {
  EXPECT_EQ(actual.ino, expected.ino);
  EXPECT_EQ(actual.kind, expected.kind);
  EXPECT_EQ(actual.unique_id, expected.unique_id);
  EXPECT_EQ(actual.mode, expected.mode);
  EXPECT_EQ(actual.uid, expected.uid);
  EXPECT_EQ(actual.gid, expected.gid);
  EXPECT_EQ(actual.link_count, expected.link_count);
  EXPECT_EQ(actual.size, expected.size);
  EXPECT_EQ(actual.times.access, expected.times.access);
  EXPECT_EQ(actual.times.modify, expected.times.modify);
  EXPECT_EQ(actual.times.attribute, expected.times.attribute);
  EXPECT_EQ(actual.times.create, expected.times.create);
  EXPECT_EQ(actual.times.access_invalid, expected.times.access_invalid);
  EXPECT_EQ(actual.times.modify_invalid, expected.times.modify_invalid);
  EXPECT_EQ(actual.times.attribute_invalid, expected.times.attribute_invalid);
  EXPECT_EQ(actual.times.create_invalid, expected.times.create_invalid);
  EXPECT_EQ(actual.symlink_target, expected.symlink_target);
  EXPECT_EQ(actual.spaces.embedded, expected.spaces.embedded);
  EXPECT_EQ(actual.spaces.icb, expected.spaces.icb);
}

// 中身の先頭の 4 バイト（数）を大きくし、CRC を直したレコード
std::vector<std::byte> with_count_at(std::vector<std::byte> record, std::size_t offset) {
  put_le32(record, 32 + offset, 1000);
  reseal(record);
  return record;
}

ErrorCode header_failure(std::vector<std::byte> header, JournalLog log = JournalLog::kChanges,
                         const JournalKey& key = key_of(1)) {
  Result<SegmentHeader> decoded = decode_segment_header(header, log, key);
  const Error* error = decoded.error_if_failed();
  EXPECT_NE(error, nullptr);
  return error == nullptr ? ErrorCode::kInvalidOption : error->code;
}

std::vector<std::byte> sample_header() {
  return encode_segment_header(SegmentHeader{
      .log = JournalLog::kChanges, .number = 3, .key = key_of(1), .first_sequence = 10});
}

// TU-100-01
TEST(JournalFormatTest, ReadsBackTheSegmentHeader) {
  Result<SegmentHeader> decoded =
      decode_segment_header(sample_header(), JournalLog::kChanges, key_of(1));
  const SegmentHeader* header = decoded.value_or_null();
  ASSERT_NE(header, nullptr);
  EXPECT_EQ(header->number, 3U);
  EXPECT_EQ(header->first_sequence, 10U);
  EXPECT_EQ(sample_header().size(), kSegmentHeaderBytes);
}

// TU-100-02
TEST(JournalFormatTest, RejectsASegmentShorterThanItsHeader) {
  std::vector<std::byte> header = sample_header();
  header.resize(10);
  EXPECT_EQ(header_failure(header), ErrorCode::kUnsupportedFormat);
}

// TU-100-03
TEST(JournalFormatTest, RejectsASegmentWithAnotherMagic) {
  std::vector<std::byte> header = sample_header();
  header[0] = std::byte{'X'};
  EXPECT_EQ(header_failure(header), ErrorCode::kUnsupportedFormat);
}

// TU-100-04
TEST(JournalFormatTest, RejectsASegmentWithAnotherFormatVersion) {
  std::vector<std::byte> header = sample_header();
  header[8] = std::byte{2};
  put_le32(header, 60, crc32c(std::span{header}.first(60)));
  EXPECT_EQ(header_failure(header), ErrorCode::kUnsupportedFormat);
}

// TU-100-05
TEST(JournalFormatTest, RejectsASegmentOfTheOtherLog) {
  EXPECT_EQ(header_failure(sample_header(), JournalLog::kDisc), ErrorCode::kUnsupportedFormat);
}

// TU-100-06
TEST(JournalFormatTest, RejectsASegmentOfAnotherKey) {
  EXPECT_EQ(header_failure(sample_header(), JournalLog::kChanges, key_of(2)),
            ErrorCode::kUnsupportedFormat);
}

// TU-100-07
TEST(JournalFormatTest, RejectsASegmentHeaderWithABadCrc) {
  std::vector<std::byte> header = sample_header();
  header[60] ^= std::byte{1};
  EXPECT_EQ(header_failure(header), ErrorCode::kUnsupportedFormat);
}

// TU-100-08
TEST(JournalFormatTest, ReadsBackADataRecord) {
  const ChangeRecord decoded =
      round_trip(DataRecord{.ino = 20, .offset = 4096, .bytes = {std::byte{'h'}, std::byte{'i'}}});
  const auto* data = std::get_if<DataRecord>(&decoded);
  ASSERT_NE(data, nullptr);
  EXPECT_EQ(data->ino, 20U);
  EXPECT_EQ(data->offset, 4096U);
  EXPECT_EQ(data->bytes.size(), 2U);
}

// TU-100-09
TEST(JournalFormatTest, ReadsBackANamespaceRecord) {
  NamespaceRecord record;
  record.entries.push_back(EntryValue{.directory = 1,
                                      .name = "b.txt",
                                      .entry = DirEntry{.name = "b.txt",
                                                        .ino = 22,
                                                        .kind = FileKind::kRegular,
                                                        .hidden = true,
                                                        .unique_id = 20}});
  record.entries.push_back(EntryValue{.directory = 1, .name = "a.txt", .entry = std::nullopt});
  record.nodes.push_back(sample_node());
  record.removed = {30, 31};
  const ChangeRecord decoded = round_trip(record);
  const auto* value = std::get_if<NamespaceRecord>(&decoded);
  ASSERT_NE(value, nullptr);
  ASSERT_EQ(value->entries.size(), 2U);
  ASSERT_TRUE(value->entries[0].entry.has_value());
  EXPECT_EQ(value->entries[0].entry->name, "b.txt");
  EXPECT_EQ(value->entries[0].entry->ino, 22U);
  EXPECT_EQ(value->entries[0].entry->kind, FileKind::kRegular);
  EXPECT_TRUE(value->entries[0].entry->hidden);
  EXPECT_EQ(value->entries[0].entry->unique_id, 20U);
  EXPECT_EQ(value->entries[1].name, "a.txt");
  EXPECT_FALSE(value->entries[1].entry.has_value());
  ASSERT_EQ(value->nodes.size(), 1U);
  expect_node(value->nodes[0], sample_node());
  EXPECT_EQ(value->removed, (std::vector<Ino>{30, 31}));
}

// TU-100-10
TEST(JournalFormatTest, ReadsBackAnAttributeRecordWithEveryAttribute) {
  AttributeRecord record{.ino = 5,
                         .change = AttrChange{.size = 9,
                                              .mode = 0600,
                                              .uid = 1,
                                              .gid = 2,
                                              .access = time_of(10),
                                              .modify = time_of(11)}};
  const ChangeRecord decoded = round_trip(record);
  const auto* value = std::get_if<AttributeRecord>(&decoded);
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->ino, 5U);
  EXPECT_EQ(value->change.size, std::optional<std::uint64_t>{9});
  EXPECT_EQ(value->change.mode, std::optional<std::uint32_t>{0600});
  EXPECT_EQ(value->change.uid, std::optional<std::uint32_t>{1});
  EXPECT_EQ(value->change.gid, std::optional<std::uint32_t>{2});
  EXPECT_EQ(value->change.access, std::optional<FileTime>{time_of(10)});
  EXPECT_EQ(value->change.modify, std::optional<FileTime>{time_of(11)});
}

// TU-100-11
TEST(JournalFormatTest, ReadsBackAnAttributeRecordWithoutAttributes) {
  const ChangeRecord decoded = round_trip(AttributeRecord{.ino = 5, .change = AttrChange{}});
  const auto* value = std::get_if<AttributeRecord>(&decoded);
  ASSERT_NE(value, nullptr);
  EXPECT_FALSE(value->change.size.has_value());
  EXPECT_FALSE(value->change.mode.has_value());
  EXPECT_FALSE(value->change.uid.has_value());
  EXPECT_FALSE(value->change.gid.has_value());
  EXPECT_FALSE(value->change.access.has_value());
  EXPECT_FALSE(value->change.modify.has_value());
}

// TU-100-12
TEST(JournalFormatTest, ReadsBackAnAllocateRecord) {
  const ChangeRecord decoded = round_trip(
      AllocateRecord{.ino = 6, .mode = FallocateMode::kPunchHole, .offset = 64, .length = 128});
  const auto* value = std::get_if<AllocateRecord>(&decoded);
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->ino, 6U);
  EXPECT_EQ(value->mode, FallocateMode::kPunchHole);
  EXPECT_EQ(value->offset, 64U);
  EXPECT_EQ(value->length, 128U);
}

// TU-100-13
TEST(JournalFormatTest, ReadsBackANodeRecordWithoutACreationTime) {
  NodeValue node = sample_node();
  node.times.create.reset();
  node.times.access_invalid = false;
  node.times.modify_invalid = false;
  node.times.attribute_invalid = false;
  node.times.create_invalid = false;
  const ChangeRecord decoded = round_trip(NodeRecord{.node = node});
  const auto* value = std::get_if<NodeRecord>(&decoded);
  ASSERT_NE(value, nullptr);
  expect_node(value->node, node);
}

// TU-100-14
TEST(JournalFormatTest, ReadsBackABeginMarker) {
  const ChangeRecord decoded = round_trip(BeginMarker{.is_resumed = true});
  const auto* value = std::get_if<BeginMarker>(&decoded);
  ASSERT_NE(value, nullptr);
  EXPECT_TRUE(value->is_resumed);
}

// TU-100-15
TEST(JournalFormatTest, ReadsBackAStopMarker) {
  const ChangeRecord decoded = round_trip(StopMarker{.reason = StopReason::kHostIo});
  const auto* value = std::get_if<StopMarker>(&decoded);
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->reason, StopReason::kHostIo);
}

// TU-100-42
TEST(JournalFormatTest, ReadsBackARecordedMarker) {
  const ChangeRecord decoded = round_trip(RecordedMarker{
      .through = 30, .unrecorded = {{.ino = 20, .first = 12}, {.ino = 21, .first = 25}}});
  const auto* value = std::get_if<RecordedMarker>(&decoded);
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->through, 30U);
  ASSERT_EQ(value->unrecorded.size(), 2U);
  EXPECT_EQ(value->unrecorded[0].ino, 20U);
  EXPECT_EQ(value->unrecorded[0].first, 12U);
  EXPECT_EQ(value->unrecorded[1].ino, 21U);
  EXPECT_EQ(value->unrecorded[1].first, 25U);
}

// TU-100-16
TEST(JournalFormatTest, ReadsBackAStateRecordWithRecordedBlocks) {
  const DiscRecord decoded = round_trip(DiscRecord{
      StateRecord{.blocks = {WatchedBlock{.lba = 64, .crc = 5}, WatchedBlock{.lba = 96, .crc = 6}},
                  .recorded_blocks = 600000,
                  .is_applicable = false}});
  const auto* value = std::get_if<StateRecord>(&decoded);
  ASSERT_NE(value, nullptr);
  ASSERT_EQ(value->blocks.size(), 2U);
  EXPECT_EQ(value->blocks[1].lba, 96U);
  EXPECT_EQ(value->blocks[1].crc, 6U);
  EXPECT_EQ(value->recorded_blocks, std::optional<std::uint64_t>{600000});
  EXPECT_FALSE(value->is_applicable);
}

// TU-100-17
TEST(JournalFormatTest, ReadsBackAStateRecordWithoutRecordedBlocks) {
  const DiscRecord decoded =
      round_trip(DiscRecord{StateRecord{.blocks = {}, .recorded_blocks = std::nullopt}});
  const auto* value = std::get_if<StateRecord>(&decoded);
  ASSERT_NE(value, nullptr);
  EXPECT_FALSE(value->recorded_blocks.has_value());
  EXPECT_TRUE(value->is_applicable);
}

// TU-100-18
TEST(JournalFormatTest, ReadsBackAnAppendNotice) {
  const DiscRecord decoded = round_trip(DiscRecord{AppendNotice{.first = 25696, .blocks = 32}});
  const auto* value = std::get_if<AppendNotice>(&decoded);
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->first, 25696U);
  EXPECT_EQ(value->blocks, 32U);
}

// TU-100-19
TEST(JournalFormatTest, ReadsBackAnOverwriteRecord) {
  std::vector<std::byte> image(kEccBlockSize, std::byte{7});
  const DiscRecord decoded = round_trip(
      DiscRecord{OverwriteRecord{.images = {OverwriteImage{.lba = 64, .bytes = image}}}});
  const auto* value = std::get_if<OverwriteRecord>(&decoded);
  ASSERT_NE(value, nullptr);
  ASSERT_EQ(value->images.size(), 1U);
  EXPECT_EQ(value->images[0].lba, 64U);
  EXPECT_EQ(value->images[0].bytes, image);
}

// TU-100-20
TEST(JournalFormatTest, StopsAtARecordWithABadCrc) {
  std::vector<std::byte> second = fixture::change_bytes(2, BeginMarker{});
  second[kCrcOffset] ^= std::byte{1};
  const std::vector<std::vector<std::byte>> records{fixture::change_bytes(1, BeginMarker{}), second,
                                                    fixture::change_bytes(3, BeginMarker{})};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-21
TEST(JournalFormatTest, StopsAtARecordWithAnotherMagic) {
  std::vector<std::byte> second = fixture::change_bytes(2, BeginMarker{});
  second[0] = std::byte{0};
  reseal(second);
  const std::vector<std::vector<std::byte>> records{fixture::change_bytes(1, BeginMarker{}),
                                                    second};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-22
TEST(JournalFormatTest, StopsAtARecordShorterThanItsHeader) {
  std::vector<std::byte> second = fixture::change_bytes(2, BeginMarker{});
  put_le32(second, 8, 16);
  reseal(second);
  const std::vector<std::vector<std::byte>> records{fixture::change_bytes(1, BeginMarker{}),
                                                    second};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-23
TEST(JournalFormatTest, StopsAtARecordLengthThatIsNotAMultipleOfEight) {
  std::vector<std::byte> second = fixture::change_bytes(2, BeginMarker{});
  put_le32(second, 8, 36);
  reseal(second);
  const std::vector<std::vector<std::byte>> records{fixture::change_bytes(1, BeginMarker{}),
                                                    second};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-24
TEST(JournalFormatTest, StopsAtARecordCutShortAtTheEnd) {
  std::vector<std::byte> second =
      fixture::change_bytes(2, DataRecord{.ino = 1, .offset = 0, .bytes = {}});
  second.resize(second.size() - 8);
  const std::vector<std::vector<std::byte>> records{fixture::change_bytes(1, BeginMarker{}),
                                                    second};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-25
TEST(JournalFormatTest, StopsAtAnUnknownKind) {
  std::vector<std::byte> second = fixture::change_bytes(2, BeginMarker{});
  second[4] = std::byte{99};
  reseal(second);
  const std::vector<std::vector<std::byte>> records{fixture::change_bytes(1, BeginMarker{}),
                                                    second};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-26
TEST(JournalFormatTest, StopsAtARecordOfTheOtherLog) {
  const std::vector<std::vector<std::byte>> records{
      fixture::change_bytes(1, BeginMarker{}), fixture::disc_bytes(2, DiscRecord{AppendNotice{}})};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-27
TEST(JournalFormatTest, StopsAtAChangeRecordWhoseBodyEndsEarly) {
  const std::vector<std::vector<std::byte>> records{
      fixture::change_bytes(1, BeginMarker{}),
      with_count_at(fixture::change_bytes(2, DataRecord{.ino = 1, .offset = 0, .bytes = {}}), 16)};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-28
TEST(JournalFormatTest, StopsAtNamespaceEntriesThatEndEarly) {
  const std::vector<std::vector<std::byte>> records{
      fixture::change_bytes(1, BeginMarker{}),
      with_count_at(fixture::change_bytes(2, NamespaceRecord{}), 0)};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-29
TEST(JournalFormatTest, StopsAtNamespaceNodesThatEndEarly) {
  const std::vector<std::vector<std::byte>> records{
      fixture::change_bytes(1, BeginMarker{}),
      with_count_at(fixture::change_bytes(2, NamespaceRecord{}), 4)};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-30
TEST(JournalFormatTest, StopsAtRemovedNodesThatEndEarly) {
  const std::vector<std::vector<std::byte>> records{
      fixture::change_bytes(1, BeginMarker{}),
      with_count_at(fixture::change_bytes(2, NamespaceRecord{}), 8)};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-43
TEST(JournalFormatTest, StopsAtUnrecordedInodesThatEndEarly) {
  const std::vector<std::vector<std::byte>> records{
      fixture::change_bytes(1, BeginMarker{}),
      with_count_at(fixture::change_bytes(2, RecordedMarker{}), 8)};
  EXPECT_EQ(changes_of(records).size(), 1U);
}

// TU-100-31
TEST(JournalFormatTest, StopsAtWatchedBlocksThatEndEarly) {
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{AppendNotice{}}),
      with_count_at(fixture::disc_bytes(2, DiscRecord{StateRecord{}}), 0)};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

// TU-100-32
TEST(JournalFormatTest, StopsAtImagesThatEndEarly) {
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{AppendNotice{}}),
      with_count_at(fixture::disc_bytes(2, DiscRecord{OverwriteRecord{}}), 0)};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

// TU-100-33
TEST(JournalFormatTest, StopsAtAnUnknownDiscKind) {
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{AppendNotice{}}), fixture::change_bytes(2, BeginMarker{})};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

// TU-100-34
TEST(JournalFormatTest, RefusesToReadChangesFromADiscSegment) {
  const std::vector<std::byte> segment = segment_of(JournalLog::kDisc, {});
  const Result<std::vector<Sequenced<ChangeRecord>>> decoded = decode_changes(segment, key_of(1));
  EXPECT_NE(decoded.error_if_failed(), nullptr);
}

// TU-100-35
TEST(JournalFormatTest, RefusesToReadDiscRecordsFromAChangeSegment) {
  const std::vector<std::byte> segment = segment_of(JournalLog::kChanges, {});
  const Result<std::vector<Sequenced<DiscRecord>>> decoded = decode_discs(segment, key_of(1));
  EXPECT_NE(decoded.error_if_failed(), nullptr);
}

// TU-100-36
TEST(JournalFormatTest, WritesZerosForTheEntryOfARemovedName) {
  NamespaceRecord record;
  record.entries.push_back(EntryValue{.directory = 1, .name = "a", .entry = std::nullopt});

  const std::vector<std::byte> encoded = fixture::change_bytes(1, record);

  // 中身: エントリの数(4)、ディレクトリ(8)、名前(4 + 1)、あるか(1) の後が inode 番号(8)・種類(1)・
  // Unique ID(4)・隠しか(1)
  constexpr std::size_t kAfterPresence = kRecordHeaderBytes + 4 + 8 + 4 + 1 + 1;
  const std::span<const std::byte> fields = std::span{encoded}.subspan(kAfterPresence, 14);
  EXPECT_TRUE(std::ranges::all_of(fields, [](std::byte value) { return value == std::byte{0}; }));
}

// TU-100-37
TEST(JournalFormatTest, StopsAtADiscRecordWithAnotherMagic) {
  std::vector<std::byte> second = fixture::disc_bytes(2, DiscRecord{AppendNotice{}});
  second[0] = std::byte{0};
  reseal(second);
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{AppendNotice{}}), second};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

// TU-100-38
TEST(JournalFormatTest, StopsAtADiscRecordShorterThanItsHeader) {
  std::vector<std::byte> second = fixture::disc_bytes(2, DiscRecord{AppendNotice{}});
  put_le32(second, 8, 16);
  reseal(second);
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{AppendNotice{}}), second};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

// TU-100-39
TEST(JournalFormatTest, StopsAtADiscRecordLengthThatIsNotAMultipleOfEight) {
  std::vector<std::byte> second = fixture::disc_bytes(2, DiscRecord{AppendNotice{}});
  put_le32(second, 8, 36);
  reseal(second);
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{AppendNotice{}}), second};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

// TU-100-40
TEST(JournalFormatTest, StopsAtADiscRecordCutShortAtTheEnd) {
  std::vector<std::byte> second = fixture::disc_bytes(2, DiscRecord{AppendNotice{}});
  second.resize(second.size() - 8);
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{AppendNotice{}}), second};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

// TU-100-41
TEST(JournalFormatTest, StopsAtADiscRecordWithABadCrc) {
  std::vector<std::byte> second = fixture::disc_bytes(2, DiscRecord{AppendNotice{}});
  second[kCrcOffset] ^= std::byte{1};
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{AppendNotice{}}), second};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

BlockCandidates some_candidates() {
  return BlockCandidates{.physical = {{10, 5}, {40, 1}}, .metadata = {{7, 3}}};
}

// TU-100-44
TEST(JournalFormatTest, RoundTripsCandidates) {
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{CandidateRecord{.added = some_candidates()}})};

  const auto decoded = discs_of(records);

  ASSERT_EQ(decoded.size(), 1U);
  const auto* record = std::get_if<CandidateRecord>(&decoded.front().record);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(record->added, some_candidates());
}

// TU-100-45
TEST(JournalFormatTest, RoundTripsAStateWithCandidates) {
  const StateRecord state{.blocks = {WatchedBlock{.lba = 64, .crc = 1}},
                          .recorded_blocks = std::nullopt,
                          .is_applicable = true,
                          .candidates = some_candidates()};
  const std::vector<std::vector<std::byte>> records{fixture::disc_bytes(1, DiscRecord{state})};

  const auto decoded = discs_of(records);

  ASSERT_EQ(decoded.size(), 1U);
  const auto* record = std::get_if<StateRecord>(&decoded.front().record);
  ASSERT_NE(record, nullptr);
  EXPECT_EQ(record->candidates, some_candidates());
}

// TU-100-46
TEST(JournalFormatTest, ReadsAStateWithoutTheCandidateFields) {
  // 見張る ECC ブロックが 1 つのディスクの状態の中身は 30 バイトで、32 バイトに埋める。
  constexpr std::size_t kOldBytes = kRecordHeaderBytes + 32;
  std::vector<std::byte> old =
      fixture::disc_bytes(1, DiscRecord{StateRecord{.blocks = {WatchedBlock{.lba = 64, .crc = 1}},
                                                    .recorded_blocks = std::nullopt,
                                                    .is_applicable = true}});
  old.resize(kOldBytes);
  put_le32(old, 8, kOldBytes);
  reseal(old);
  const std::vector<std::vector<std::byte>> records{old};

  const auto decoded = discs_of(records);

  ASSERT_EQ(decoded.size(), 1U);
  const auto* record = std::get_if<StateRecord>(&decoded.front().record);
  ASSERT_NE(record, nullptr);
  EXPECT_TRUE(record->is_applicable);
  EXPECT_TRUE(record->candidates.empty());
}

// TU-100-47
TEST(JournalFormatTest, StopsAtCandidatesWithMoreRangesThanTheRecordHolds) {
  std::vector<std::byte> second =
      fixture::disc_bytes(2, DiscRecord{CandidateRecord{.added = some_candidates()}});
  put_le32(second, kRecordHeaderBytes, 1000);
  reseal(second);
  const std::vector<std::vector<std::byte>> records{
      fixture::disc_bytes(1, DiscRecord{CandidateRecord{.added = some_candidates()}}), second};
  EXPECT_EQ(discs_of(records).size(), 1U);
}

// TU-100-48
TEST(JournalFormatTest, WritesTheFieldsInTheOrderOfTheFormat) {
  // Given
  const ChangeRecord record =
      DataRecord{.ino = 0x0102, .offset = 0x0304, .bytes = std::vector(5, std::byte{0xAB})};
  std::vector<std::byte> expected(64);
  put_le32(expected, 0, 0x4345524A);
  put_le32(expected, 4, 1);
  put_le32(expected, 8, 64);
  put_le32(expected, 16, 7);
  put_le32(expected, 32, 0x0102);
  put_le32(expected, 40, 0x0304);
  put_le32(expected, 48, 5);
  std::fill_n(expected.begin() + 52, 5, std::byte{0xAB});
  reseal(expected);

  // When / Then
  EXPECT_EQ(fixture::joined(encode_change(7, record)), expected);
}

// TU-100-49
TEST(JournalFormatTest, EncodesOverwrittenBlocksLikeTheOverwriteRecord) {
  // Given
  const std::vector<std::byte> first(kEccBlockSize, std::byte{1});
  const std::vector<std::byte> second(kEccBlockSize, std::byte{2});
  const std::vector<EccImage> images{EccImage{.lba = 64, .bytes = first},
                                     EccImage{.lba = 128, .bytes = second}};

  // When
  const EncodedRecord encoded = encode_overwrite(5, images);

  // Then
  const DiscRecord record =
      OverwriteRecord{.images = {OverwriteImage{.lba = 64, .bytes = first},
                                 OverwriteImage{.lba = 128, .bytes = second}}};
  EXPECT_EQ(fixture::joined(encoded), fixture::disc_bytes(5, record));
}

// TU-100-50
TEST(JournalFormatTest, RefersToTheWrittenDataWithoutCopying) {
  const DataRecord data{.ino = 1, .offset = 0, .bytes = std::vector(8, std::byte{1})};
  const ChangeRecord record = data;
  const EncodedRecord encoded = encode_change(1, record);
  const std::vector<std::span<const std::byte>> pieces = encoded.pieces();
  const std::byte* bytes = std::get<DataRecord>(record).bytes.data();
  EXPECT_EQ(std::ranges::count(pieces, bytes, &std::span<const std::byte>::data), 1);
}

// TU-100-51
TEST(JournalFormatTest, RefersToTheOverwrittenBlockWithoutCopying) {
  const std::vector<std::byte> image(kEccBlockSize, std::byte{1});
  const std::vector<EccImage> images{EccImage{.lba = 64, .bytes = image}};
  const EncodedRecord encoded = encode_overwrite(1, images);
  const std::vector<std::span<const std::byte>> pieces = encoded.pieces();
  EXPECT_EQ(std::ranges::count(pieces, image.data(), &std::span<const std::byte>::data), 1);
}

}  // namespace
}  // namespace rurifs
