#include "rurifs/dump/json_reporter.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/types.hpp"

namespace rurifs {
namespace {

[[nodiscard]] MediaInfo make_media() {
  return MediaInfo{
      .type = MediaType::kBdRe, .status = DiscStatus::kFinalized, .total_blocks = 1024};
}

[[nodiscard]] VolumeLayout make_layout() {
  VolumeLayout layout;
  layout.volume_recognition = {
      VolumeRecognitionEntry{.lba = 16, .identifier = "BEA01"},
      VolumeRecognitionEntry{.lba = 17, .identifier = "NSR03"},
  };
  layout.anchors = {
      AnchorRecord{.lba = 256,
                   .main_vds = ExtentAd{.length = 32768, .location = 32},
                   .reserve_vds = ExtentAd{.length = 32768, .location = 48}},
  };
  layout.volume_identifier = "LABEL";
  layout.volume_set_identifier = {std::byte{0x4F}, std::byte{0x2A}, std::byte{0x0B}};
  layout.implementation_id.identifier = {'*', 'r', 'u', 'r', 'i', 'f', 's'};
  layout.logical_volume_identifier = "LOGICAL";
  layout.partitions = {
      PartitionEntry{.reference_number = 0,
                     .kind = PartitionMapKind::kPhysical,
                     .starting_location = 64,
                     .length_blocks = 960,
                     .free_blocks = 100,
                     .metadata_payload = std::nullopt},
  };
  layout.file_set_location =
      LogicalBlockAddress{.logical_block_number = 5, .partition_reference_number = 0};
  layout.integrity = LvidState{.recording_time = Timestamp{},
                               .integrity_type = 1,
                               .next_unique_id = 16,
                               .file_count = 10,
                               .directory_count = 3,
                               .minimum_read_revision = 0x250,
                               .minimum_write_revision = 0x250,
                               .maximum_write_revision = 0x250};
  layout.stages = VolumeStages{
      .recognition = true, .anchors = true, .descriptors = true, .partition_maps = true};
  return layout;
}

[[nodiscard]] DumpResult make_result() {
  return DumpResult{.media = make_media(),
                    .layout = make_layout(),
                    .recorded_range = std::nullopt,
                    .session = std::nullopt,
                    .file_set = std::nullopt,
                    .tree = std::nullopt,
                    .files_referencing_unrecorded = std::nullopt,
                    .format_support = std::nullopt,
                    .xattr = std::nullopt,
                    .capacity = std::nullopt,
                    .failures = ParseFailureLog{8},
                    .statistics = StatisticsView{},
                    .hexdump = {},
                    .annotated = std::nullopt};
}

[[nodiscard]] DumpOptions make_options(Section section) {
  return DumpOptions{.target = "disc.img",
                     .section = section,
                     .format = Format::kJson,
                     .hexdump = std::nullopt,
                     .path = std::nullopt,
                     .exclusive = true,
                     .journal = std::nullopt};
}

[[nodiscard]] std::string render(const DumpResult& result, const DumpOptions& options) {
  std::ostringstream out;
  JsonReporter reporter;
  reporter.render(result, options, out);
  return out.str();
}

[[nodiscard]] bool contains(std::string_view text, std::string_view part) {
  return text.find(part) != std::string_view::npos;
}

[[nodiscard]] LogicalBlockAddress make_addr(std::uint32_t block, PartitionRef partition) {
  return LogicalBlockAddress{.logical_block_number = block,
                             .partition_reference_number = partition};
}

[[nodiscard]] VolumeLayout layout_with_metadata_partition(bool with_bitmap) {
  VolumeLayout layout = make_layout();
  std::optional<LogicalBlockAddress> bitmap;
  if (with_bitmap) {
    bitmap = make_addr(96, 1);
  }
  layout.partitions.push_back(PartitionEntry{
      .reference_number = 1,
      .kind = PartitionMapKind::kMetadata,
      .starting_location = 0,
      .length_blocks = 900,
      .free_blocks = 0,
      .metadata_payload = MetadataPartitionMapPayload{.metadata_file_icb = make_addr(32, 0),
                                                      .metadata_mirror_file_icb = make_addr(64, 0),
                                                      .metadata_bitmap_file_icb = bitmap,
                                                      .allocation_unit_size = 16,
                                                      .alignment_unit_size = 32,
                                                      .duplicate_metadata_flag = true,
                                                      .read_only_partition = std::nullopt}});
  return layout;
}

[[nodiscard]] TreeNode make_node(std::string name, FileKind kind) {
  TreeNode node;
  node.name = std::move(name);
  node.kind = kind;
  node.ino = 5;
  node.size = 10;
  node.mode = 0644;
  node.uid = 1000;
  node.gid = 100;
  return node;
}

[[nodiscard]] TreeNode make_root(std::vector<TreeNode> children) {
  TreeNode root = make_node("/", FileKind::kDirectory);
  root.ino = 2;
  root.size = 4096;
  root.mode = 0040755;
  root.children = std::move(children);
  return root;
}

[[nodiscard]] std::vector<std::byte> make_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  bytes.reserve(text.size());
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

[[nodiscard]] XattrTarget make_xattr_target() {
  return XattrTarget{
      .path = "/BDMV/index.bdmv",
      .ino = 7,
      .kind = FileKind::kRegular,
      .raw = {RawExtendedAttribute{.type = 2048,
                                   .subtype = 1,
                                   .length = 64,
                                   .space = ExtendedAttributeSpace::kEmbedded,
                                   .identifier = "*rurifs Linux XATTR",
                                   .payload = make_bytes("AB")},
              RawExtendedAttribute{.type = 5,
                                   .subtype = 1,
                                   .length = 36,
                                   .space = ExtendedAttributeSpace::kIcb,
                                   .identifier = std::nullopt,
                                   .payload = {}}},
      .mapped = {XattrEntry{.name = "user.test", .value = make_bytes("AB"), .read_only = true}}};
}

// TU-20-01
TEST(JsonReporterTest, WritesTheSchemaVersion) {
  const std::string json = render(make_result(), make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("schema_version":5)"));
}

// TU-20-02
TEST(JsonReporterTest, DescribesTheSourceByItsPathOnly) {
  const std::string json = render(make_result(), make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("source":{"path":"disc.img"})"));
}

// TU-20-04
TEST(JsonReporterTest, DescribesTheMedia) {
  const std::string json = render(make_result(), make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("media":{"type":"BD-RE","disc_status":"finalized")"));
  EXPECT_TRUE(contains(json, R"("disc_status":"finalized","total_blocks":1024})"));
  EXPECT_FALSE(contains(json, R"("layers")"));
}

// TU-20-05
TEST(JsonReporterTest, ListsTheVolumeRecognitionSequence) {
  const std::string json = render(make_result(), make_options(Section::kVrs));

  EXPECT_TRUE(contains(json, R"("volume_recognition_sequence":[{"lba":16,"identifier":"BEA01"},)"
                             R"({"lba":17,"identifier":"NSR03"}])"));
}

// TU-20-06
TEST(JsonReporterTest, ListsTheAnchors) {
  const std::string json = render(make_result(), make_options(Section::kAnchor));

  EXPECT_TRUE(contains(json, R"("anchors":[{"lba":256,)"));
  EXPECT_TRUE(contains(json, R"("main_vds":{"location":32,"length":32768})"));
  EXPECT_TRUE(contains(json, R"("reserve_vds":{"location":48,"length":32768})"));
}

// TU-20-07
TEST(JsonReporterTest, WritesTheVolumeSetIdentifierAsLowercaseHex) {
  const std::string json = render(make_result(), make_options(Section::kVds));

  EXPECT_TRUE(contains(json, R"("volume_identifier":"LABEL")"));
  EXPECT_TRUE(contains(json, R"("volume_set_identifier_hex":"4f2a0b")"));
  EXPECT_TRUE(contains(json, R"("implementation_id":"*rurifs")"));
  EXPECT_TRUE(contains(json, R"("file_set_location":{"partition":0,"block":5})"));
  EXPECT_TRUE(contains(json, R"("logical_volume_integrity":{"integrity_type":1,"file_count":10)"));
}

// TU-20-08
TEST(JsonReporterTest, ListsThePartitionMaps) {
  const std::string json = render(make_result(), make_options(Section::kVds));

  EXPECT_TRUE(contains(json, R"("partition_maps":[{"index":0,"type":1,"kind":"physical",)"
                             R"("supported":true,"reference_number":0,)"));
  EXPECT_TRUE(contains(json, R"("starting_location":64,"length_blocks":960,"free_blocks":100})"));
}

// TU-20-09
TEST(JsonReporterTest, ListsUnsupportedPartitionMapsWithSupportedFalse) {
  DumpResult result = make_result();
  result.layout->partitions.push_back(PartitionEntry{.reference_number = 1,
                                                     .kind = PartitionMapKind::kVirtual,
                                                     .starting_location = 0,
                                                     .length_blocks = 0,
                                                     .free_blocks = 0,
                                                     .metadata_payload = std::nullopt});

  const std::string json = render(result, make_options(Section::kVds));

  EXPECT_TRUE(contains(json, R"({"index":1,"type":2,"kind":"virtual","supported":false,)"));
}

// TU-20-10
TEST(JsonReporterTest, ListsTheParseFailures) {
  DumpResult result = make_result();
  result.failures.record(ParseFailure{
      .location =
          LogicalBlockAddress{.logical_block_number = 8842, .partition_reference_number = 1},
      .descriptor = "FileEntry",
      .error = ErrorCode::kBadTagCrc,
      .action = FailureAction::kSkipped,
      .path = "/VIDEO_TS",
      .detail = "tag crc mismatch"});

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("parse_failures":[{"location":{"partition":1,"block":8842},)"));
  EXPECT_TRUE(contains(json, R"("descriptor":"FileEntry","error":"bad_tag_crc",)"));
  EXPECT_TRUE(
      contains(json, R"("action":"skipped","path":"/VIDEO_TS","detail":"tag crc mismatch")"));
  EXPECT_TRUE(contains(json, R"("parse_failures_total":1,"parse_failures_truncated":false)"));
}

// TU-20-11
TEST(JsonReporterTest, WritesNullsWhenNoLayoutWasParsed) {
  DumpResult result = make_result();
  result.media = std::nullopt;
  result.layout = std::nullopt;
  result.failures.record(ParseFailure{.location = LogicalBlockAddress{},
                                      .descriptor = "AnchorVolumeDescriptorPointer",
                                      .error = ErrorCode::kBadTagChecksum,
                                      .action = FailureAction::kExcluded,
                                      .path = std::nullopt,
                                      .detail = ""});

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("media":null)"));
  EXPECT_TRUE(contains(json, R"("volume_recognition_sequence":null)"));
  EXPECT_TRUE(contains(json, R"("anchors":null)"));
  EXPECT_TRUE(contains(json, R"("primary_volume_descriptor":null)"));
  EXPECT_TRUE(contains(json, R"("partition_maps":null)"));
  EXPECT_TRUE(contains(json, R"("error":"bad_tag_checksum")"));
  EXPECT_TRUE(contains(json, R"("path":null)"));
}

// TU-20-12
TEST(JsonReporterTest, WritesTheStatisticsAsNumbers) {
  DumpResult result = make_result();
  result.statistics = StatisticsView{.commands_issued = 7,
                                     .bytes_read = 65536,
                                     .bytes_used = 4096,
                                     .cache_hits = 3,
                                     .cache_misses = 4,
                                     .retries = 1,
                                     .unit_attention_retries = 2,
                                     .metadata_extent_bytes = 2048,
                                     .chunk_bytes = 1024,
                                     .transfer_bytes = 512};

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("statistics":{"commands_issued":7,"bytes_read":65536,)"
                             R"("bytes_used":4096,"cache_hits":3,"cache_misses":4,"retries":1,)"
                             R"("unit_attention_retries":2,)"));
  EXPECT_TRUE(contains(json, R"("metadata_extent_bytes":2048,"chunk_bytes":1024,)"
                             R"("transfer_bytes":512})"));
}

// TU-20-13
TEST(JsonReporterTest, WritesOnlyTheRequestedSection) {
  const std::string json = render(make_result(), make_options(Section::kVrs));

  EXPECT_TRUE(contains(json, R"("volume_recognition_sequence":)"));
  EXPECT_FALSE(contains(json, R"("media":)"));
  EXPECT_FALSE(contains(json, R"("anchors":)"));
  EXPECT_FALSE(contains(json, R"("primary_volume_descriptor":)"));
  EXPECT_FALSE(contains(json, R"("partition_maps":)"));
  // 解析失敗と統計は区間の指定によらず必ず出す。
  EXPECT_TRUE(contains(json, R"("parse_failures":)"));
  EXPECT_TRUE(contains(json, R"("statistics":)"));
}

[[nodiscard]] bool brackets_balanced(std::string_view json) {
  int depth = 0;
  for (const char character : json) {
    if (character == '{') {
      ++depth;
    }
    if (character == '[') {
      ++depth;
    }
    if (character == '}') {
      --depth;
    }
    if (character == ']') {
      --depth;
    }
    if (depth < 0) {
      return false;
    }
  }
  return depth == 0;
}

// TU-20-14
TEST(JsonReporterTest, ClosesEveryBracketItOpens) {
  for (const Section section : kAllSections) {
    const std::string json = render(make_result(), make_options(section));

    EXPECT_TRUE(brackets_balanced(json)) << "section=" << to_string(section);
  }
}

// TU-20-15
TEST(JsonReporterTest, WritesOnlyAscii) {
  DumpResult result = make_result();
  result.layout->volume_identifier = "\xE3\x83\xA9\xE3\x83\x99\xE3\x83\xAB";

  const std::string json = render(result, make_options(Section::kSummary));

  const bool ascii_only = std::ranges::all_of(
      json, [](char character) { return static_cast<unsigned char>(character) < 0x80U; });
  EXPECT_TRUE(ascii_only);
}

// TU-20-16
TEST(JsonReporterTest, WritesTheHexdumpWhenRequested) {
  DumpResult result = make_result();
  result.hexdump = {std::byte{0x00}, std::byte{0xFF}, std::byte{0x43}};
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 32, .count = 1};

  const std::string json = render(result, options);

  EXPECT_TRUE(contains(json, R"("hexdump":{"lba":32,"block_count":1,"data_hex":"00ff43"})"));
}

// TU-20-17
TEST(JsonReporterTest, OmitsTheHexdumpKeyWhenNotRequested) {
  const std::string json = render(make_result(), make_options(Section::kSummary));

  EXPECT_FALSE(contains(json, R"("hexdump":)"));
}

// TU-20-18
TEST(JsonReporterTest, WritesNullForTheIntegrityWhenThereIsNoLvid) {
  // 鍵は必ず出す。値が null なら「LVID がない」、鍵がなければ「節の対象外」を表す。
  DumpResult result = make_result();
  result.layout->integrity = std::nullopt;

  const std::string json = render(result, make_options(Section::kVds));

  EXPECT_TRUE(contains(json, R"("logical_volume_integrity":null)"));
}

// TU-20-19
TEST(JsonReporterTest, WritesTheRecordedRangeAsNumbers) {
  DumpResult result = make_result();
  result.recorded_range =
      RecordedRange{.last_recorded_address = 1234, .recorded_end = 1248, .tracks = {}};

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("recorded_range":{"lra":1234,"recorded_end":1248,"tracks":[]})"));
}

// TU-20-20
TEST(JsonReporterTest, WritesNullForTheRecordedRangeWhenItIsUnknown) {
  const std::string json = render(make_result(), make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("recorded_range":null)"));
}

// TU-20-21
TEST(JsonReporterTest, WritesNullForAnUnknownLastRecordedAddress) {
  DumpResult result = make_result();
  result.recorded_range =
      RecordedRange{.last_recorded_address = std::nullopt, .recorded_end = 96, .tracks = {}};

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("recorded_range":{"lra":null,"recorded_end":96,"tracks":[]})"));
}

// TU-20-22
TEST(JsonReporterTest, WritesTheUnitAttentionRetryCount) {
  DumpResult result = make_result();
  result.statistics.unit_attention_retries = 3;

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("unit_attention_retries":3)"));
}

// TU-20-23
TEST(JsonReporterTest, WritesTheNumberOfFilesThatReachUnrecordedAreas) {
  DumpResult result = make_result();
  result.recorded_range =
      RecordedRange{.last_recorded_address = 96, .recorded_end = 97, .tracks = {}};
  result.tree = make_root({});
  result.files_referencing_unrecorded = 4;

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("children":[]},"files_referencing_unrecorded":4,)"));
  EXPECT_FALSE(contains(json, R"("recorded_range")"));
}

// TU-20-24
TEST(JsonReporterTest, WritesThePartitionMapsForThePartitionSection) {
  DumpResult result = make_result();
  result.layout = layout_with_metadata_partition(true);

  const std::string json = render(result, make_options(Section::kPartition));

  EXPECT_TRUE(contains(json, R"("partition_maps":[)"));
  EXPECT_TRUE(contains(json, R"("index":0,"type":1,"kind":"physical","supported":true)"));
  EXPECT_TRUE(contains(json, R"("index":1,"type":2,"kind":"metadata")"));
  EXPECT_TRUE(contains(json, R"("metadata_file_icb":{"partition":0,"block":32})"));
  EXPECT_TRUE(contains(json, R"("metadata_mirror_icb":{"partition":0,"block":64})"));
  EXPECT_TRUE(contains(json, R"("metadata_bitmap_icb":{"partition":1,"block":96})"));
  EXPECT_TRUE(contains(
      json, R"("allocation_unit_size":16,"alignment_unit_size":32,"duplicate_flag":true)"));
}

// TU-20-25
TEST(JsonReporterTest, OmitsTheBitmapIcbWhenThereIsNoMetadataBitmapFile) {
  DumpResult result = make_result();
  result.layout = layout_with_metadata_partition(false);

  const std::string json = render(result, make_options(Section::kPartition));

  EXPECT_TRUE(contains(json, R"("metadata_mirror_icb")"));
  EXPECT_FALSE(contains(json, R"("metadata_bitmap_icb")"));
}

// TU-20-26
TEST(JsonReporterTest, WritesNullPartitionMapsWhenThereIsNoLayout) {
  DumpResult result = make_result();
  result.layout = std::nullopt;

  const std::string json = render(result, make_options(Section::kPartition));

  EXPECT_TRUE(contains(json, R"("partition_maps":null)"));
}

// TU-20-27
TEST(JsonReporterTest, OmitsThePartitionMapsOutsideTheSectionsThatShowThem) {
  const std::string json = render(make_result(), make_options(Section::kVrs));

  EXPECT_FALSE(contains(json, "partition_maps"));
}

// TU-20-28
TEST(JsonReporterTest, WritesTheFileSetDescriptor) {
  DumpResult result = make_result();
  result.file_set = FileSetInfo{.location = make_addr(0, 1),
                                .root_directory_icb = make_addr(128, 1),
                                .logical_volume_identifier = "LOGICAL",
                                .file_set_identifier = "FILESET",
                                .file_set_number = 2};

  const std::string json = render(result, make_options(Section::kFileSet));

  EXPECT_TRUE(contains(json, R"("file_set":{"location":{"partition":1,"block":0})"));
  EXPECT_TRUE(contains(json, R"("root_directory_icb":{"partition":1,"block":128})"));
  EXPECT_TRUE(contains(json, R"("logical_volume_identifier":"LOGICAL")"));
  EXPECT_TRUE(contains(json, R"("file_set_identifier":"FILESET","file_set_number":2)"));
}

// TU-20-29
TEST(JsonReporterTest, WritesNullForAFileSetThatWasNotRead) {
  // ツリーの区間でも File Set を出す。ツリーの起点が File Set Descriptor だからである。
  const std::string json = render(make_result(), make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("file_set":null)"));
}

// TU-20-30
TEST(JsonReporterTest, OmitsTheFileSetOutsideTheSectionsThatShowIt) {
  const std::string json = render(make_result(), make_options(Section::kVrs));

  EXPECT_FALSE(contains(json, "file_set\":"));
}

// TU-20-31
TEST(JsonReporterTest, WritesTheAttributesOfATreeNode) {
  TreeNode root = make_root({});
  root.blocks = 8;
  root.has_named_streams = true;
  root.covered_length = 2048;
  root.extents_truncated = true;
  DumpResult result = make_result();
  result.tree = root;

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("tree":{"name":"/","ino":2,"kind":"directory","size":4096)"));
  EXPECT_TRUE(contains(json, R"("hidden":false,"nlink":1,"uid":1000,"gid":100,"mode":"040755")"));
  EXPECT_TRUE(contains(json, R"("blocks":8,"has_named_streams":true)"));
  EXPECT_TRUE(contains(json, R"("symlink_target":null,"extents":[],"extent_count":0)"));
  EXPECT_TRUE(contains(
      json,
      R"("covered_length":2048,"extents_truncated":true,"refers_to_unrecorded":false,"children":[])"));
}

// TU-20-32
TEST(JsonReporterTest, WritesTheTimesOfATreeNode) {
  DumpResult result = make_result();
  result.tree = make_root({});

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("times":{"access":"1970-01-01T00:00:00Z")"));
  EXPECT_TRUE(contains(json, R"("modify":"1970-01-01T00:00:00Z")"));
  EXPECT_TRUE(contains(json, R"("attribute":"1970-01-01T00:00:00Z","create":null)"));
}

// TU-20-33
TEST(JsonReporterTest, WritesTheCreationTimeWhenTheEntryHasOne) {
  TreeNode root = make_root({});
  root.times.create = FileTime{std::chrono::seconds{60}};
  DumpResult result = make_result();
  result.tree = root;

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("create":"1970-01-01T00:01:00Z")"));
}

// TU-20-45
TEST(JsonReporterTest, WritesNullForAnInvalidTime) {
  TreeNode root = make_root({});
  root.times.modify_invalid = true;
  DumpResult result = make_result();
  result.tree = root;

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("access":"1970-01-01T00:00:00Z","modify":null)"));
  EXPECT_TRUE(contains(json, R"("attribute":"1970-01-01T00:00:00Z")"));
}

// TU-20-46
TEST(JsonReporterTest, WritesNullForAnInvalidCreationTime) {
  TreeNode root = make_root({});
  root.times.create = FileTime{std::chrono::seconds{60}};
  root.times.create_invalid = true;
  DumpResult result = make_result();
  result.tree = root;

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("create":null)"));
}

// TU-20-34
TEST(JsonReporterTest, WritesTheChildrenOfATreeNode) {
  TreeNode child = make_node("a.txt", FileKind::kRegular);
  child.uid = kUnsetOwnerId;
  child.gid = kUnsetOwnerId;
  DumpResult result = make_result();
  result.tree = make_root({child});

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("children":[{"name":"a.txt","ino":5,"kind":"regular")"));
  // 未設定の所有者番号は `null` にする。0xFFFFFFFF をそのまま出すと利用者番号に見える。
  EXPECT_TRUE(contains(json, R"("uid":null,"gid":null)"));
}

// TU-20-35
TEST(JsonReporterTest, WritesTheExtentsAndTheTargetOfATreeNode) {
  TreeNode link = make_node("link", FileKind::kSymlink);
  link.symlink_target = "/BDMV";
  TreeNode file = make_node("a.m2ts", FileKind::kRegular);
  file.extents.push_back(FileExtent{.file_offset = 0,
                                    .length = 2048,
                                    .location = make_addr(7, 0),
                                    .kind = ExtentKind::kRecorded});
  file.extents.push_back(FileExtent{.file_offset = 2048,
                                    .length = 2048,
                                    .location = make_addr(8, 0),
                                    .kind = ExtentKind::kNotRecorded});
  DumpResult result = make_result();
  result.tree = make_root({file, link});

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(
      json,
      R"("extents":[{"file_offset":0,"length":2048,"partition":0,"block":7,"kind":"recorded"})"));
  EXPECT_TRUE(contains(json, R"("block":8,"kind":"not_recorded"}],"extent_count":2)"));
  EXPECT_TRUE(contains(json, R"("symlink_target":"/BDMV")"));
}

// TU-20-36
TEST(JsonReporterTest, WritesNullForATreeThatCouldNotBeRead) {
  EXPECT_TRUE(contains(render(make_result(), make_options(Section::kTree)), R"("tree":null)"));
  // ツリーを歩かない区間では鍵ごと出さない。`null` は「読めなかった」を意味する。
  EXPECT_FALSE(contains(render(make_result(), make_options(Section::kSummary)), R"("tree")"));
}

// TU-20-37
TEST(JsonReporterTest, WritesTheExtendedAttributeTargets) {
  DumpResult result = make_result();
  result.xattr = XattrDump{.targets = {make_xattr_target()}, .scanned_files = 4};

  const std::string json = render(result, make_options(Section::kXattr));

  EXPECT_TRUE(contains(json, R"("xattr":{"scanned_files":4,"targets":[)"));
  EXPECT_TRUE(contains(json, R"("path":"/BDMV/index.bdmv","ino":7,"kind":"regular")"));
}

// TU-20-38
TEST(JsonReporterTest, WritesTheFieldsOfARawExtendedAttribute) {
  DumpResult result = make_result();
  result.xattr = XattrDump{.targets = {make_xattr_target()}, .scanned_files = 4};

  const std::string json = render(result, make_options(Section::kXattr));

  EXPECT_TRUE(contains(json, R"("type":2048,"subtype":1,"length":64,"space":"embedded")"));
  EXPECT_TRUE(contains(
      json, R"("identifier":"*rurifs Linux XATTR","payload_length":2,"payload_hex":"4142")"));
  EXPECT_TRUE(contains(json, R"("space":"icb")"));
}

// TU-20-39
TEST(JsonReporterTest, WritesTheFieldsOfAMappedAttribute) {
  DumpResult result = make_result();
  result.xattr = XattrDump{.targets = {make_xattr_target()}, .scanned_files = 4};

  const std::string json = render(result, make_options(Section::kXattr));

  EXPECT_TRUE(contains(
      json,
      R"("mapped":[{"name":"user.test","value_length":2,"value_hex":"4142","read_only":true)"));
}

// TU-20-40
TEST(JsonReporterTest, WritesNullForARawAttributeWithoutAnIdentifier) {
  DumpResult result = make_result();
  XattrTarget target = make_xattr_target();
  target.raw.erase(target.raw.begin());
  result.xattr = XattrDump{.targets = {std::move(target)}, .scanned_files = 1};

  const std::string json = render(result, make_options(Section::kXattr));

  EXPECT_TRUE(contains(json, R"("identifier":null,"payload_length":0,"payload_hex":"")"));
}

// TU-20-41
TEST(JsonReporterTest, WritesTheExtendedAttributeKeyOnlyForItsSection) {
  const std::string xattr_section = render(make_result(), make_options(Section::kXattr));
  EXPECT_TRUE(contains(xattr_section, R"("xattr":null)"));

  const std::string summary = render(make_result(), make_options(Section::kSummary));
  EXPECT_FALSE(contains(summary, R"("xattr")"));
}

// TU-20-42
TEST(JsonReporterTest, WritesTheModeWithItsTypeBits) {
  TreeNode file = make_node("a.txt", FileKind::kRegular);
  file.mode = 0100644;
  DumpResult result = make_result();
  result.tree = make_root({file});

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("mode":"040755")"));
  EXPECT_TRUE(contains(json, R"("mode":"100644")"));
}

// TU-20-43
TEST(JsonReporterTest, WritesTheFormatSupportVerdict) {
  DumpResult unsupported = make_result();
  unsupported.format_support = FormatSupport::kVirtualPartition;
  EXPECT_TRUE(contains(
      render(unsupported, make_options(Section::kSummary)),
      R"json("format_support":{"supported":false,"reason":"virtual partition map (write-once UDF)"})json"));

  DumpResult supported = make_result();
  supported.format_support = FormatSupport::kSupported;
  EXPECT_TRUE(contains(render(supported, make_options(Section::kSummary)),
                       R"("format_support":{"supported":true,"reason":"supported"})"));

  EXPECT_TRUE(
      contains(render(make_result(), make_options(Section::kSummary)), R"("format_support":null)"));
}

std::vector<RecordedTrackView> two_tracks() {
  return {RecordedTrackView{
              .session = 1, .start = 0, .last_recorded_address = 2097791, .recorded_end = 2097792},
          RecordedTrackView{.session = 2,
                            .start = 2097792,
                            .last_recorded_address = std::nullopt,
                            .recorded_end = std::nullopt}};
}

// TU-20-47
TEST(JsonReporterTest, WritesEachRecordedTrack) {
  DumpResult result = make_result();
  result.recorded_range = RecordedRange{
      .last_recorded_address = std::nullopt, .recorded_end = std::nullopt, .tracks = two_tracks()};

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json,
                       R"("tracks":[{"session":1,"start":0,"lra":2097791,"recorded_end":2097792},)"
                       R"({"session":2,"start":2097792,"lra":null,"recorded_end":null}])"));
}

// TU-20-48
TEST(JsonReporterTest, WritesAnEmptyTrackListWithoutTracks) {
  DumpResult result = make_result();
  result.recorded_range =
      RecordedRange{.last_recorded_address = 1234, .recorded_end = 1248, .tracks = {}};

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("tracks":[])"));
}

// TU-20-49
TEST(JsonReporterTest, FlagsANodeThatRefersToUnrecordedAreas) {
  TreeNode file = make_node("a.m2ts", FileKind::kRegular);
  file.refers_to_unrecorded = true;
  DumpResult result = make_result();
  result.tree = make_root({file});

  const std::string json = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(json, R"("refers_to_unrecorded":true)"));
}

// TU-20-50
TEST(JsonReporterTest, WritesNullForTheUnrecordedCountOnlyInTheTreeSection) {
  DumpResult result = make_result();
  result.tree = make_root({});

  EXPECT_TRUE(contains(render(result, make_options(Section::kTree)),
                       R"("files_referencing_unrecorded":null)"));
  EXPECT_FALSE(contains(render(result, make_options(Section::kSummary)),
                        R"("files_referencing_unrecorded")"));
}

// TU-20-51
TEST(JsonReporterTest, WritesTheSessionThatWasReadOrNull) {
  DumpResult result = make_result();
  EXPECT_TRUE(contains(render(result, make_options(Section::kSummary)), R"("session":null)"));

  result.session = ReadSession{.number = 4, .start = 2153024};
  EXPECT_TRUE(contains(render(result, make_options(Section::kSummary)),
                       R"("session":{"number":4,"start":2153024})"));
}

// TU-20-52
TEST(JsonReporterTest, WritesTheSessionOnlyInTheSummarySection) {
  DumpResult result = make_result();
  result.session = ReadSession{.number = 4, .start = 2153024};

  EXPECT_FALSE(contains(render(result, make_options(Section::kVds)), R"("session")"));
}

// TU-20-53
TEST(JsonReporterTest, WritesTheMediaWithoutALayout) {
  DumpResult result = make_result();
  result.layout = std::nullopt;

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(
      contains(json, R"("media":{"type":"BD-RE","disc_status":"finalized","total_blocks":1024})"));
}

// TU-20-54
TEST(JsonReporterTest, WritesNullsForTheStagesThatWereNotRead) {
  DumpResult result = make_result();
  result.layout->stages = VolumeStages{
      .recognition = true, .anchors = false, .descriptors = false, .partition_maps = false};

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(json, R"("volume_recognition_sequence":[{"lba":16,"identifier":"BEA01"})"));
  EXPECT_TRUE(contains(json, R"("anchors":null)"));
  EXPECT_TRUE(contains(json, R"("primary_volume_descriptor":null)"));
  EXPECT_TRUE(contains(json, R"("partition_maps":null)"));
}

[[nodiscard]] DumpResult annotated_result() {
  DumpResult result = make_result();
  result.hexdump.assign(std::size_t{2} * kLogicalBlockSize, std::byte{0});
  for (std::size_t index = 0; index < 12; ++index) {
    result.hexdump[16 + index] = std::byte{static_cast<std::uint8_t>(index + 1)};
  }
  result.hexdump[kLogicalBlockSize] = std::byte{0x42};
  result.annotated = std::vector<AnnotatedBlock>{
      AnnotatedBlock{.lba = 256,
                     .offset = 0,
                     .descriptor = "AnchorVolumeDescriptorPointer",
                     .all_zero = false,
                     .problem = std::nullopt,
                     .fields = {AnnotatedField{
                         .offset = 16, .length = 12, .name = "Long Field", .value = "long value"}}},
      AnnotatedBlock{.lba = 257,
                     .offset = 0,
                     .descriptor = "",
                     .all_zero = false,
                     .problem = Error{.code = ErrorCode::kBadTagChecksum,
                                      .sense = std::nullopt,
                                      .lba = 257,
                                      .detail = "descriptor tag checksum mismatch"},
                     .fields = {}}};
  return result;
}

// TU-20-55
TEST(JsonReporterTest, WritesTheAnnotatedBlocks) {
  const DumpResult result = annotated_result();
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 256, .count = 2, .annotate = true};

  const std::string json = render(result, options);

  EXPECT_TRUE(contains(
      json,
      R"("annotated":[{"lba":256,"offset":0,"descriptor":"AnchorVolumeDescriptorPointer","all_zero":false,"problem":null,"fields":[{"offset":16,"length":12,"bytes_hex":"0102030405060708090a0b0c","name":"Long Field","value":"long value"}]})"));
  EXPECT_TRUE(contains(
      json,
      R"({"lba":257,"offset":0,"descriptor":null,"all_zero":false,"problem":"bad_tag_checksum: descriptor tag checksum mismatch","fields":[]})"));
}

// TU-20-56
TEST(JsonReporterTest, OmitsTheAnnotatedBlocksWithoutAnnotate) {
  DumpResult result = make_result();
  result.hexdump = {std::byte{0x00}};
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 32, .count = 1, .annotate = false};

  const std::string json = render(result, options);

  EXPECT_FALSE(contains(json, R"("annotated")"));
}

// TU-20-57
TEST(JsonReporterTest, WritesAnInvalidValueAsNull) {
  DumpResult result = annotated_result();
  (*result.annotated)[0].fields[0].value = std::nullopt;
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 256, .count = 2, .annotate = true};

  const std::string json = render(result, options);

  EXPECT_TRUE(contains(json, R"("name":"Long Field","value":null)"));
}

// TU-20-58
TEST(JsonReporterTest, WritesTheOffsetOfADescriptorInsideABlock) {
  DumpResult result = make_result();
  result.hexdump.assign(kLogicalBlockSize, std::byte{0});
  result.hexdump[40] = std::byte{0x01};
  result.hexdump[41] = std::byte{0x01};
  result.annotated = std::vector<AnnotatedBlock>{
      AnnotatedBlock{.lba = 82,
                     .offset = 40,
                     .descriptor = "FileIdentifierDescriptor",
                     .all_zero = false,
                     .problem = std::nullopt,
                     .fields = {AnnotatedField{
                         .offset = 40, .length = 2, .name = "Tag Identifier", .value = "257"}}}};
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 82, .count = 1, .annotate = true};

  const std::string json = render(result, options);

  EXPECT_TRUE(contains(json, R"({"lba":82,"offset":40,"descriptor":"FileIdentifierDescriptor")"));
  EXPECT_TRUE(contains(json, R"({"offset":40,"length":2,"bytes_hex":"0101")"));
}

// TU-20-59
TEST(JsonReporterTest, WritesAnAnnotatedDumpThatCouldNotBeReadAsNull) {
  const DumpResult result = make_result();
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 5000, .count = 1, .annotate = true};

  const std::string json = render(result, options);

  EXPECT_TRUE(contains(json, R"("annotated":null)"));
}

[[nodiscard]] CapacityStats make_capacity() {
  return CapacityStats{.unrecoverable_bytes = 1048576,
                       .padding_bytes = 262144,
                       .file_count = 4,
                       .extent_count = 6,
                       .max_extents = 3};
}

// TU-20-60
TEST(JsonReporterTest, WritesTheCapacityWithoutAPerPathBreakdown) {
  DumpResult result = make_result();
  result.capacity = make_capacity();

  const std::string json = render(result, make_options(Section::kCapacity));

  EXPECT_TRUE(contains(json, R"("capacity":{"unrecoverable_bytes":1048576,"padding_bytes":262144,)"
                             R"("files":4,"extents":6,"extents_max":3})"));
}

// TU-20-61
TEST(JsonReporterTest, WritesNullCapacityWhenThereIsNone) {
  const DumpResult result = make_result();

  const std::string json = render(result, make_options(Section::kCapacity));

  EXPECT_TRUE(contains(json, R"("capacity":null)"));
}

// TU-20-62
TEST(JsonReporterTest, OmitsTheCapacityFromTheSummary) {
  DumpResult result = make_result();
  result.capacity = make_capacity();

  const std::string json = render(result, make_options(Section::kSummary));

  EXPECT_FALSE(contains(json, "capacity"));
}

}  // namespace
}  // namespace rurifs
