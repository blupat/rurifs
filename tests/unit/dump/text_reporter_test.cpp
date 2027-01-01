#include "rurifs/dump/text_reporter.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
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
      VolumeRecognitionEntry{.lba = 18, .identifier = "TEA01"},
  };
  layout.anchors = {
      AnchorRecord{.lba = 256,
                   .main_vds = ExtentAd{.length = 32768, .location = 32},
                   .reserve_vds = ExtentAd{.length = 32768, .location = 48}},
  };
  layout.volume_identifier = "LABEL";
  layout.volume_set_identifier = {std::byte{0x4f}, std::byte{0x2a}};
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
      LogicalBlockAddress{.logical_block_number = 0, .partition_reference_number = 0};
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
                     .format = Format::kText,
                     .hexdump = std::nullopt,
                     .path = std::nullopt,
                     .exclusive = true,
                     .journal = std::nullopt};
}

[[nodiscard]] std::string render(const DumpResult& result, const DumpOptions& options,
                                 bool color = false) {
  std::ostringstream out;
  TextReporter reporter(color);
  reporter.render(result, options, out);
  return out.str();
}

[[nodiscard]] bool contains(std::string_view text, std::string_view needle) {
  return text.find(needle) != std::string_view::npos;
}

[[nodiscard]] bool starts_with(std::string_view text, std::string_view prefix) {
  return text.starts_with(prefix);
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

[[nodiscard]] TreeNode make_node(std::string name, FileKind kind, std::uint64_t size) {
  TreeNode node;
  node.name = std::move(name);
  node.kind = kind;
  node.size = size;
  node.ino = 5;
  node.mode = 0644;
  node.uid = 1000;
  node.gid = 100;
  return node;
}

[[nodiscard]] TreeNode make_root(std::vector<TreeNode> children) {
  TreeNode root = make_node("/", FileKind::kDirectory, 4096);
  root.ino = 2;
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
  return XattrTarget{.path = "/BDMV/index.bdmv",
                     .ino = 7,
                     .kind = FileKind::kRegular,
                     .raw = {RawExtendedAttribute{.type = 2048,
                                                  .subtype = 1,
                                                  .length = 64,
                                                  .space = ExtendedAttributeSpace::kEmbedded,
                                                  .identifier = "*rurifs Linux XATTR",
                                                  .payload = make_bytes("value")},
                             RawExtendedAttribute{.type = 5,
                                                  .subtype = 1,
                                                  .length = 36,
                                                  .space = ExtendedAttributeSpace::kIcb,
                                                  .identifier = std::nullopt,
                                                  .payload = make_bytes("times")}},
                     .mapped = {XattrEntry{
                         .name = "user.test", .value = make_bytes("value"), .read_only = false}}};
}

[[nodiscard]] XattrDump make_xattr_dump() {
  return XattrDump{.targets = {make_xattr_target()}, .scanned_files = 4};
}

// TU-19-01
TEST(TextReporterTest, PrintsEveryHeadingForTheSummarySection) {
  const std::string text = render(make_result(), make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "Target      : disc.img\n"));
  EXPECT_TRUE(contains(text, "Media       : BD-RE, blocks=1024\n"));
  EXPECT_TRUE(contains(text, "Disc status : finalized"));
  EXPECT_TRUE(contains(text, "[Volume Recognition Sequence]"));
  EXPECT_TRUE(contains(text, "[Anchor Volume Descriptor Pointer]"));
  EXPECT_TRUE(contains(text, "[Volume Descriptor Sequence]"));
}

// TU-19-02
TEST(TextReporterTest, PrintsOnlyTheRecognitionSequenceForVrs) {
  const std::string text = render(make_result(), make_options(Section::kVrs));

  EXPECT_TRUE(contains(text, "[Volume Recognition Sequence]"));
  EXPECT_TRUE(contains(text, "NSR03 @ 17"));
  EXPECT_FALSE(contains(text, "[Anchor Volume Descriptor Pointer]"));
  EXPECT_FALSE(contains(text, "Target"));
}

// TU-19-03
TEST(TextReporterTest, PrintsAnchorAndSequenceLocations) {
  const std::string text = render(make_result(), make_options(Section::kAnchor));

  EXPECT_TRUE(contains(text, "found @ 256"));
  EXPECT_TRUE(contains(text, "main VDS: 32768 bytes @ 32"));
  EXPECT_TRUE(contains(text, "reserve VDS: 32768 bytes @ 48"));
}

// TU-19-04
TEST(TextReporterTest, PrintsEveryDescriptorLineForVds) {
  const std::string text = render(make_result(), make_options(Section::kVds));

  EXPECT_TRUE(contains(text, R"(Primary Volume Descriptor        vol="LABEL"  volset=4f2a)"));
  EXPECT_TRUE(contains(text, R"(impl="*rurifs")"));
  EXPECT_TRUE(contains(text, R"(Logical Volume Descriptor        lvol="LOGICAL"  fileset=(0, 0))"));
  EXPECT_TRUE(contains(text, "kind=physical  start=64  blocks=960  free=100"));
  EXPECT_TRUE(contains(text, "Logical Volume Integrity Desc.   type=close  files=10  dirs=3"));
}

[[nodiscard]] std::size_t count_not_read(const std::string& text) {
  std::size_t count = 0;
  for (std::size_t at = text.find("(not read)"); at != std::string::npos;
       at = text.find("(not read)", at + 1)) {
    ++count;
  }
  return count;
}

// TU-19-05
TEST(TextReporterTest, MarksEveryStageAsNotReadWithoutMediaOrLayout) {
  DumpResult result = make_result();
  result.media = std::nullopt;
  result.layout = std::nullopt;

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "Media       : (not read)"));
  EXPECT_FALSE(contains(text, "Disc status"));
  EXPECT_TRUE(contains(text, "[Volume Recognition Sequence]"));
  EXPECT_TRUE(contains(text, "[File Set Descriptor]"));
  EXPECT_EQ(count_not_read(text), 6U);
}

// TU-19-06
TEST(TextReporterTest, PrintsTheParseFailureSection) {
  DumpResult result = make_result();
  result.failures.record(ParseFailure{
      .location =
          LogicalBlockAddress{.logical_block_number = 8842, .partition_reference_number = 1},
      .descriptor = "FileEntry",
      .error = ErrorCode::kBadTagCrc,
      .action = FailureAction::kSkipped,
      .path = std::nullopt,
      .detail = "tag crc mismatch"});
  // 補足のない失敗。`detail` が空のときに余分な `:` を出さないことを見る。
  result.failures.record(ParseFailure{
      .location =
          LogicalBlockAddress{.logical_block_number = 9001, .partition_reference_number = 1},
      .descriptor = "FileSetDescriptor",
      .error = ErrorCode::kUnknownDescriptor,
      .action = FailureAction::kContinued,
      .path = std::nullopt,
      .detail = ""});

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "[Parse failures]"));
  EXPECT_TRUE(contains(text, "(1, 8842)  FileEntry  bad_tag_crc -> skipped: tag crc mismatch"));
  EXPECT_TRUE(contains(text, "(1, 9001)  FileSetDescriptor  unknown_descriptor -> continued\n"));
}

// TU-19-07
TEST(TextReporterTest, ReportsHowManyFailuresWereDropped) {
  DumpResult result = make_result();
  result.failures = ParseFailureLog{1};
  for (std::uint32_t index = 0; index < 3; ++index) {
    result.failures.record(ParseFailure{
        .location =
            LogicalBlockAddress{.logical_block_number = index, .partition_reference_number = 0},
        .descriptor = "FileEntry",
        .error = ErrorCode::kBadTagCrc,
        .action = FailureAction::kSkipped,
        .path = std::nullopt,
        .detail = ""});
  }

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "... 3 failures recorded, 1 shown"));
}

// TU-19-08
TEST(TextReporterTest, EmitsAnsiEscapesWhenColorIsEnabled) {
  const std::string text = render(make_result(), make_options(Section::kVrs), true);

  EXPECT_TRUE(contains(text, "\x1b[32m[Volume Recognition Sequence]\x1b[0m"));
}

// TU-19-09
TEST(TextReporterTest, EmitsNoAnsiEscapesWhenColorIsDisabled) {
  const std::string text = render(make_result(), make_options(Section::kVrs), false);

  EXPECT_FALSE(contains(text, "\x1b"));
  EXPECT_TRUE(contains(text, "[Volume Recognition Sequence]"));
}

// TU-19-10
TEST(TextReporterTest, PrintsAHexdumpWithOffsetsHexAndAscii) {
  DumpResult result = make_result();
  result.hexdump.resize(20);
  for (std::size_t index = 0; index < result.hexdump.size(); ++index) {
    result.hexdump[index] = std::byte{static_cast<std::uint8_t>('A' + index)};
  }
  // 表示できないバイト。0x00 は下限側、0xFF は上限側の分岐を通す。
  result.hexdump[0] = std::byte{0x00};
  result.hexdump[1] = std::byte{0xFF};

  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 10, .count = 1};

  const std::string text = render(result, options);

  // 10 * 2048 = 20480 = 0x5000
  EXPECT_TRUE(contains(text, "00005000 00 ff 43 44"));
  EXPECT_TRUE(contains(text, "|..CDEFGHIJKLMNOP|"));
  EXPECT_TRUE(contains(text, "00005010 51 52 53 54  |QRST|"));
  // ダンプモードでは解析結果を出さない。
  EXPECT_FALSE(contains(text, "[Volume Recognition Sequence]"));
}

// TU-19-11
TEST(TextReporterTest, ReplacesNonPrintableBytesWithDotInAsciiColumn) {
  DumpResult result = make_result();
  result.hexdump.resize(4);
  result.hexdump[0] = std::byte{'A'};
  result.hexdump[1] = std::byte{0x01};
  result.hexdump[2] = std::byte{'B'};
  result.hexdump[3] = std::byte{0x7f};

  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 0, .count = 1};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "|A.B.|"));
}

// TU-19-12
TEST(TextReporterTest, EmitsAsciiOnly) {
  DumpResult result = make_result();
  result.failures.record(ParseFailure{
      .location = LogicalBlockAddress{.logical_block_number = 1, .partition_reference_number = 0},
      .descriptor = "PrimaryVolumeDescriptor",
      .error = ErrorCode::kBadTagChecksum,
      .action = FailureAction::kSkipped,
      .path = std::nullopt,
      .detail = "checksum mismatch"});

  const std::string text = render(result, make_options(Section::kSummary), true);

  EXPECT_TRUE(std::ranges::all_of(
      text, [](char character) { return static_cast<unsigned char>(character) < 0x80; }));
}

// TU-19-13
TEST(TextReporterTest, OmitsTheIntegrityLineWhenThereIsNoLvid) {
  DumpResult result = make_result();
  result.layout->integrity = std::nullopt;

  const std::string text = render(result, make_options(Section::kVds));

  EXPECT_FALSE(contains(text, "Logical Volume Integrity Desc."));
  EXPECT_TRUE(contains(text, "Primary Volume Descriptor"));
}

// TU-19-14
TEST(TextReporterTest, MarksUnsupportedPartitionMapsWhileStillListingThem) {
  DumpResult result = make_result();
  result.layout->partitions.push_back(PartitionEntry{.reference_number = 1,
                                                     .kind = PartitionMapKind::kVirtual,
                                                     .starting_location = 0,
                                                     .length_blocks = 0,
                                                     .free_blocks = 0,
                                                     .metadata_payload = std::nullopt});

  const std::string text = render(result, make_options(Section::kVds));

  EXPECT_TRUE(contains(text, "Partition #1"));
  EXPECT_TRUE(contains(text, "kind=virtual"));
  EXPECT_TRUE(contains(text, "(not supported)"));
  // サポート済みの partition には注記を付けない。
  EXPECT_TRUE(contains(text, "kind=physical  start=64  blocks=960  free=100\n"));
}

// TU-19-15
TEST(TextReporterTest, ReportsTheExtendedAttributesOfATarget) {
  DumpResult result = make_result();
  result.xattr = make_xattr_dump();

  const std::string text = render(result, make_options(Section::kXattr));

  EXPECT_TRUE(contains(text, "[Extended Attributes]"));
  EXPECT_TRUE(contains(text, "/BDMV/index.bdmv"));
  EXPECT_TRUE(contains(text, "type=2048"));
  EXPECT_TRUE(contains(text, "*rurifs Linux XATTR"));
  EXPECT_TRUE(contains(text, "user.test"));
  EXPECT_TRUE(contains(text, "1 of 4 files carry extended attributes"));
}

// TU-19-16
TEST(TextReporterTest, NamesEveryIntegrityType) {
  DumpResult result = make_result();
  result.layout->integrity->integrity_type = 0;
  EXPECT_TRUE(contains(render(result, make_options(Section::kVds)), "type=open"));

  result.layout->integrity->integrity_type = 2;
  EXPECT_TRUE(contains(render(result, make_options(Section::kVds)), "type=unknown"));
}

// TU-19-17
TEST(TextReporterTest, TreatsOutOfRangePartitionKindsAsUnsupported) {
  DumpResult result = make_result();
  result.layout->partitions.front().kind = static_cast<PartitionMapKind>(0xFFU);

  const std::string text = render(result, make_options(Section::kVds));

  EXPECT_TRUE(contains(text, "kind=unsupported"));
  EXPECT_TRUE(contains(text, "(not supported)"));
}

// TU-19-18
TEST(TextReporterTest, RendersEverySectionAddedInM2b) {
  const std::string partition = render(make_result(), make_options(Section::kPartition));
  EXPECT_TRUE(contains(partition, "[Partition Maps]"));

  const std::string file_set = render(make_result(), make_options(Section::kFileSet));
  EXPECT_TRUE(contains(file_set, "[File Set Descriptor]"));

  const std::string tree = render(make_result(), make_options(Section::kTree));
  EXPECT_TRUE(contains(tree, "No directory tree could be read."));
}

// TU-19-19
TEST(TextReporterTest, ReportsAnOutOfRangeSectionAsUnavailable) {
  const std::string text = render(make_result(), make_options(static_cast<Section>(0xFFU)));

  EXPECT_TRUE(contains(text, "Section unknown is not available in this build."));
}

// TU-19-20
TEST(TextReporterTest, ReportsTheRecordedRange) {
  DumpResult result = make_result();
  result.recorded_range =
      RecordedRange{.last_recorded_address = 1234, .recorded_end = 1248, .tracks = {}};

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "Recorded    : lra=1234  recorded_end=1248"));
}

// TU-19-21
TEST(TextReporterTest, OmitsTheRecordedLineWhenTheRangeIsUnknown) {
  const std::string text = render(make_result(), make_options(Section::kSummary));

  EXPECT_FALSE(contains(text, "Recorded    :"));
}

// TU-19-22
TEST(TextReporterTest, ReportsAnUnknownLastRecordedAddressAsUnknown) {
  DumpResult result = make_result();
  result.recorded_range =
      RecordedRange{.last_recorded_address = std::nullopt, .recorded_end = 96, .tracks = {}};

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "Recorded    : lra=unknown  recorded_end=96"));
}

// TU-19-23
TEST(TextReporterTest, WritesTheContentsOfAMetadataPartitionMap) {
  DumpResult result = make_result();
  result.layout = layout_with_metadata_partition(true);

  const std::string text = render(result, make_options(Section::kPartition));

  EXPECT_TRUE(contains(text, "[Partition Maps]"));
  EXPECT_TRUE(contains(text,
                       "metadata file      ICB @ (0, 32)  allocation unit=16 blocks"
                       "  alignment unit=32 blocks\n"));
  EXPECT_TRUE(contains(text, "metadata mirror    ICB @ (0, 64)\n"));
  EXPECT_TRUE(contains(text, "metadata bitmap    ICB @ (1, 96)\n"));
  EXPECT_TRUE(contains(text, "duplicate flag=1\n"));
}

// TU-19-24
TEST(TextReporterTest, OmitsTheBitmapLineWhenThereIsNoMetadataBitmapFile) {
  DumpResult result = make_result();
  result.layout = layout_with_metadata_partition(false);

  const std::string text = render(result, make_options(Section::kPartition));

  EXPECT_TRUE(contains(text, "metadata mirror    ICB @ (0, 64)\n"));
  EXPECT_FALSE(contains(text, "metadata bitmap"));
}

// TU-19-25
TEST(TextReporterTest, WritesTheFileSetDescriptor) {
  DumpResult result = make_result();
  result.file_set = FileSetInfo{.location = make_addr(0, 1),
                                .root_directory_icb = make_addr(128, 1),
                                .logical_volume_identifier = "LOGICAL",
                                .file_set_identifier = "FILESET",
                                .file_set_number = 0};

  const std::string text = render(result, make_options(Section::kFileSet));

  EXPECT_TRUE(contains(text, "[File Set Descriptor]"));
  EXPECT_TRUE(contains(text, "  @ (1, 0)   root directory ICB @ (1, 128)\n"));
  EXPECT_TRUE(contains(text, R"(  fileset="FILESET"  lvol="LOGICAL"  number=0)"));
}

// TU-19-26
TEST(TextReporterTest, ReportsAFileSetThatWasNotRead) {
  const std::string text = render(make_result(), make_options(Section::kFileSet));

  EXPECT_TRUE(contains(text, "[File Set Descriptor]"));
  EXPECT_TRUE(contains(text, "  (not read)\n"));
}

// TU-19-27
TEST(TextReporterTest, WritesTheRootOfTheTree) {
  DumpResult result = make_result();
  result.tree = make_root({});

  const std::string text = render(result, make_options(Section::kTree));

  // ルート自身の名前は `/` である。ディレクトリの印を足して `//` にはしない。
  EXPECT_TRUE(starts_with(text, "/ "));
  EXPECT_FALSE(contains(text, "//"));
  EXPECT_TRUE(contains(text, "dir    "));
  EXPECT_TRUE(contains(text, "ino=2"));
  EXPECT_TRUE(contains(text, "040755 1000:100\n"));
  EXPECT_TRUE(contains(text, "\n0 files, 1 directories\n"));
}

// TU-19-28
TEST(TextReporterTest, DrawsTheShapeOfTheTree) {
  TreeNode child = make_node("a.txt", FileKind::kRegular, 10);
  TreeNode directory = make_node("BDMV", FileKind::kDirectory, 4096);
  directory.children.push_back(make_node("index.bdmv", FileKind::kRegular, 20));
  DumpResult result = make_result();
  result.tree = make_root({directory, child});

  const std::string text = render(result, make_options(Section::kTree));

  // 末尾でない子は `├──`、最後の子は `└──` で始まる。
  EXPECT_TRUE(contains(text, "├── BDMV/"));
  EXPECT_TRUE(contains(text, "│   └── index.bdmv"));
  EXPECT_TRUE(contains(text, "└── a.txt"));
  EXPECT_TRUE(contains(text, "\n2 files, 2 directories\n"));
}

// TU-19-29
TEST(TextReporterTest, MarksHiddenEntries) {
  TreeNode child = make_node(".secret", FileKind::kRegular, 10);
  child.hidden = true;
  DumpResult result = make_result();
  result.tree = make_root({child});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, ".secret [hidden]"));
}

// TU-19-30
TEST(TextReporterTest, WritesTheTargetOfASymbolicLinkInsteadOfItsSize) {
  TreeNode child = make_node("link", FileKind::kSymlink, 5);
  child.symlink_target = "/BDMV";
  DumpResult result = make_result();
  result.tree = make_root({child});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "link -> /BDMV"));
  EXPECT_TRUE(contains(text, "link          -  "));
}

// TU-19-51
TEST(TextReporterTest, WritesADashForAnInvalidModificationTimeKeepingTheColumns) {
  TreeNode invalid = make_node("bad", FileKind::kRegular, 5);
  invalid.times.modify_invalid = true;
  DumpResult result = make_result();
  result.tree = make_root({invalid, make_node("good", FileKind::kRegular, 5)});

  const std::string text = render(result, make_options(Section::kTree));

  const std::string dash_column = "-" + std::string(19, ' ');
  EXPECT_TRUE(contains(text, "  " + dash_column + "  ino=")) << text;
  EXPECT_TRUE(contains(text, "  1970-01-01T00:00:00Z  ino=")) << text;
}

// TU-19-31
TEST(TextReporterTest, WritesTheExtentCountOnlyWhenThereIsMoreThanOne) {
  TreeNode single = make_node("one", FileKind::kRegular, 10);
  single.extents.push_back(FileExtent{});
  TreeNode several = make_node("many", FileKind::kRegular, 10);
  several.extents.push_back(FileExtent{});
  several.extents.push_back(FileExtent{});
  DumpResult result = make_result();
  result.tree = make_root({several, single});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "extents=2"));
  EXPECT_FALSE(contains(text, "extents=1"));
}

// TU-19-32
TEST(TextReporterTest, ScalesTheSizeColumnByPowersOfTwo) {
  constexpr std::uint64_t kMebibyte = 1024ULL * 1024ULL;
  DumpResult result = make_result();
  result.tree = make_root({make_node("b", FileKind::kRegular, 1023),
                           make_node("m", FileKind::kRegular, kMebibyte + (kMebibyte / 2)),
                           make_node("g", FileKind::kRegular, 3 * kMebibyte * 1024),
                           make_node("t", FileKind::kRegular, 2 * kMebibyte * 1024 * 1024)});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "     1023  "));
  EXPECT_TRUE(contains(text, "  1.5 MiB  "));
  EXPECT_TRUE(contains(text, "  3.0 GiB  "));
  EXPECT_TRUE(contains(text, "  2.0 TiB  "));
}

// TU-19-33
TEST(TextReporterTest, SpellsEveryFileKind) {
  DumpResult result = make_result();
  result.tree = make_root(
      {make_node("a", FileKind::kBlockDevice, 0), make_node("b", FileKind::kCharDevice, 0),
       make_node("c", FileKind::kFifo, 0), make_node("d", FileKind::kSocket, 0),
       make_node("e", FileKind::kUnsupported, 0), make_node("f", static_cast<FileKind>(0xEE), 0)});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "blk   "));
  EXPECT_TRUE(contains(text, "chr   "));
  EXPECT_TRUE(contains(text, "fifo  "));
  EXPECT_TRUE(contains(text, "sock  "));
  EXPECT_TRUE(contains(text, "?     "));
}

// TU-19-34
TEST(TextReporterTest, EscapesControlCharactersInNames) {
  DumpResult result = make_result();
  result.tree = make_root({make_node(std::string("a\x01\x7f") + "b", FileKind::kRegular, 0)});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, R"(a\x01\x7fb)"));
}

// TU-19-35
TEST(TextReporterTest, LeavesOneSpaceAfterANameThatFillsTheColumn) {
  DumpResult result = make_result();
  result.tree = make_root({make_node(std::string(60, 'x'), FileKind::kRegular, 0)});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, std::string(60, 'x') + " file"));
}

// TU-19-36
TEST(TextReporterTest, WritesADashForAnUnsetOwnerId) {
  TreeNode child = make_node("a", FileKind::kRegular, 0);
  child.uid = kUnsetOwnerId;
  child.gid = kUnsetOwnerId;
  DumpResult result = make_result();
  result.tree = make_root({child});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "0644 -:-\n"));
}

// TU-19-37
TEST(TextReporterTest, AddsTheParseFailureCountToTheTreeCounts) {
  DumpResult result = make_result();
  result.tree = make_root({});
  result.failures.record(ParseFailure{.location = make_addr(8842, 0),
                                      .descriptor = "FileEntry",
                                      .error = ErrorCode::kBadTagCrc,
                                      .action = FailureAction::kSkipped,
                                      .path = std::nullopt,
                                      .detail = "bad tag"});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "0 files, 1 directories, 1 parse failures (see below)\n"));
}

// TU-19-38
TEST(TextReporterTest, WritesTheNumberOfFilesThatReachUnrecordedAreas) {
  DumpResult result = make_result();
  result.tree = make_root({});
  result.files_referencing_unrecorded = 4;

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "4 files reference unrecorded areas\n"));
}

// TU-19-39
TEST(TextReporterTest, OmitsTheUnrecordedNoteWhenNothingWasCounted) {
  DumpResult counted = make_result();
  counted.tree = make_root({});
  EXPECT_FALSE(contains(render(counted, make_options(Section::kTree)), "reference unrecorded"));

  counted.recorded_range =
      RecordedRange{.last_recorded_address = 96, .recorded_end = 97, .tracks = {}};
  EXPECT_FALSE(contains(render(counted, make_options(Section::kTree)), "reference unrecorded"));
}

// TU-19-40
TEST(TextReporterTest, ReportsATreeThatCouldNotBeRead) {
  const std::string text = render(make_result(), make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "No directory tree could be read."));
}

// TU-19-41
TEST(TextReporterTest, DoesNotPadASizeThatFillsTheColumn) {
  // サイズ欄の幅は 9 桁。"1000.0 TiB" は 10 桁あるため詰め物を入れず、
  // 欄の幅を超えたまま書く (数値を削るより桁がずれる方を選んでいる)。
  constexpr std::uint64_t kTebibyte = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
  DumpResult result = make_result();
  result.tree = make_root({make_node("huge", FileKind::kRegular, 1000 * kTebibyte)});

  const std::string text = render(result, make_options(Section::kTree));

  // 種別欄 (幅 6) の直後にサイズが続き、右寄せの詰め物が入っていない。
  EXPECT_TRUE(contains(text, "file  1000.0 TiB  "));
}

// TU-19-42
TEST(TextReporterTest, WritesTheModeWithItsTypeBits) {
  DumpResult result = make_result();
  TreeNode file = make_node("a.txt", FileKind::kRegular, 10);
  file.mode = 0100644;
  result.tree = make_root({file});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "040755"));
  EXPECT_TRUE(contains(text, "100644"));
}

// TU-19-43
TEST(TextReporterTest, ReportsThatNoExtendedAttributesWereRead) {
  const std::string text = render(make_result(), make_options(Section::kXattr));

  EXPECT_TRUE(contains(text, "[Extended Attributes]"));
  EXPECT_TRUE(contains(text, "(not read)"));
}

// TU-19-44
TEST(TextReporterTest, ReportsThatNoFileCarriesExtendedAttributes) {
  DumpResult result = make_result();
  result.xattr = XattrDump{.targets = {}, .scanned_files = 5};

  const std::string text = render(result, make_options(Section::kXattr));

  EXPECT_TRUE(contains(text, "0 of 5 files carry extended attributes"));
}

// TU-19-45
TEST(TextReporterTest, WritesRawAttributesThatCouldNotBeMapped) {
  DumpResult result = make_result();
  XattrTarget target = make_xattr_target();
  target.mapped.clear();
  result.xattr = XattrDump{.targets = {std::move(target)}, .scanned_files = 4};

  const std::string text = render(result, make_options(Section::kXattr));

  EXPECT_TRUE(contains(text, "raw (2):"));
  EXPECT_TRUE(contains(text, "mapped (0):"));
  // 識別子を持たない生 EA は `-` と書く。
  EXPECT_TRUE(contains(text, "id=-"));
}

// TU-19-46
TEST(TextReporterTest, ReportsWhyTheFormatIsNotSupported) {
  DumpResult result = make_result();
  result.format_support = FormatSupport::kNoMetadataPartition;

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "Format      : not supported (no metadata partition map)"));
}

// TU-19-47
TEST(TextReporterTest, ReportsASupportedFormatOnItsOwnLine) {
  DumpResult supported = make_result();
  supported.format_support = FormatSupport::kSupported;
  EXPECT_TRUE(
      contains(render(supported, make_options(Section::kSummary)), "Format      : supported\n"));

  // 媒体を識別できなかった場合は行ごと出さない。
  EXPECT_FALSE(contains(render(make_result(), make_options(Section::kSummary)), "Format      :"));
}

// TU-19-49
TEST(TextReporterTest, TruncatesALongXattrValue) {
  DumpResult result = make_result();
  XattrTarget target = make_xattr_target();
  // 32 バイトまでを書き、それを超える分は `...` に畳む。
  target.mapped = {XattrEntry{.name = "user.long",
                              .value = std::vector<std::byte>(33, std::byte{0xAB}),
                              .read_only = false}};
  result.xattr = XattrDump{.targets = {std::move(target)}, .scanned_files = 4};

  const std::string text = render(result, make_options(Section::kXattr));

  // 先頭 32 バイトだけを 16 進 (64 桁) で書き、残りは `...` に畳む。
  std::string expected = "user.long  33 bytes  ";
  for (int index = 0; index < 32; ++index) {
    expected += "ab";
  }
  expected += "...\n";
  EXPECT_TRUE(contains(text, expected));
}

// TU-19-50
TEST(TextReporterTest, MarksAReadOnlyXattr) {
  DumpResult result = make_result();
  XattrTarget target = make_xattr_target();
  target.mapped = {
      XattrEntry{.name = "user.udf.dvd_cgms_info", .value = make_bytes("cgms"), .read_only = true}};
  result.xattr = XattrDump{.targets = {std::move(target)}, .scanned_files = 4};

  const std::string text = render(result, make_options(Section::kXattr));

  EXPECT_TRUE(contains(text, "user.udf.dvd_cgms_info  4 bytes  read-only  "));
}

// TU-19-52
TEST(TextReporterTest, ReportsWhyASkippedSectionWasNotRead) {
  DumpResult unsupported = make_result();
  unsupported.format_support = FormatSupport::kNoMetadataPartition;
  DumpResult supported = make_result();
  supported.format_support = FormatSupport::kSupported;

  const std::array<std::pair<Section, std::string_view>, 3> sections{{
      {Section::kFileSet, "\n  (not read)\n"},
      {Section::kTree, "\nNo directory tree could be read."},
      {Section::kXattr, "\n  (not read)\n"},
  }};
  for (const auto& [section, body] : sections) {
    const std::string skipped = render(unsupported, make_options(section));
    EXPECT_TRUE(starts_with(skipped, "Format      : not supported (no metadata partition map)\n"))
        << skipped;
    EXPECT_TRUE(contains(skipped, body)) << skipped;
    EXPECT_FALSE(contains(render(supported, make_options(section)), "Format"));
  }
}

std::vector<RecordedTrackView> two_tracks() {
  return {RecordedTrackView{
              .session = 1, .start = 0, .last_recorded_address = 2097791, .recorded_end = 2097792},
          RecordedTrackView{.session = 2,
                            .start = 2097792,
                            .last_recorded_address = std::nullopt,
                            .recorded_end = std::nullopt}};
}

// TU-19-53
TEST(TextReporterTest, ReportsEachRecordedTrack) {
  DumpResult result = make_result();
  result.recorded_range = RecordedRange{
      .last_recorded_address = std::nullopt, .recorded_end = std::nullopt, .tracks = two_tracks()};

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "  track 1 (session 1): start=0 lra=2097791 recorded_end=2097792\n"));
  EXPECT_TRUE(contains(
      text, "  track 2 (session 2): start=2097792 lra=unknown recorded_end=whole track\n"));
}

// TU-19-54
TEST(TextReporterTest, OmitsTrackLinesWithoutTracks) {
  DumpResult result = make_result();
  result.recorded_range =
      RecordedRange{.last_recorded_address = 1234, .recorded_end = 1248, .tracks = {}};

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_FALSE(contains(text, "  track "));
}

// TU-19-55
TEST(TextReporterTest, MarksEntriesThatReferToUnrecordedAreas) {
  TreeNode child = make_node("a.m2ts", FileKind::kRegular, 10);
  child.refers_to_unrecorded = true;
  DumpResult result = make_result();
  result.tree = make_root({child});

  const std::string text = render(result, make_options(Section::kTree));

  EXPECT_TRUE(contains(text, "a.m2ts [unrecorded]"));
}

// TU-19-56
TEST(TextReporterTest, WritesTheSessionThatWasRead) {
  DumpResult result = make_result();
  result.session = ReadSession{.number = 4, .start = 2153024};

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "Session     : 4 (start=2153024)\n"));
}

// TU-19-57
TEST(TextReporterTest, OmitsTheSessionLineWhenTheSessionIsUnknown) {
  const std::string text = render(make_result(), make_options(Section::kSummary));

  EXPECT_FALSE(contains(text, "Session"));
}

// TU-19-58
TEST(TextReporterTest, MarksTheStagesAfterTheRecognitionSequenceAsNotRead) {
  DumpResult result = make_result();
  result.layout->stages = VolumeStages{
      .recognition = true, .anchors = false, .descriptors = false, .partition_maps = false};

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "NSR03 @ 17"));
  EXPECT_FALSE(contains(text, "found @ 256"));
  EXPECT_EQ(count_not_read(text), 4U);
}

// TU-19-59
TEST(TextReporterTest, ShowsTheFormatLineAndNotReadForAnUnreadAnchor) {
  DumpResult result = make_result();
  result.layout->stages = VolumeStages{
      .recognition = true, .anchors = false, .descriptors = false, .partition_maps = false};
  result.format_support = FormatSupport::kNoAnchor;

  const std::string text = render(result, make_options(Section::kAnchor));

  EXPECT_TRUE(contains(text, "Format      : not supported"));
  EXPECT_TRUE(contains(text, "[Anchor Volume Descriptor Pointer]\n  (not read)"));
}

// TU-19-60
TEST(TextReporterTest, PrintsTheMediaWithoutALayout) {
  DumpResult result = make_result();
  result.layout = std::nullopt;

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_TRUE(contains(text, "Media       : BD-RE, blocks=1024"));
  EXPECT_TRUE(contains(text, "Disc status : finalized"));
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

// TU-19-61
TEST(TextReporterTest, WritesEachFieldOfAnAnnotatedBlock) {
  const DumpResult result = annotated_result();
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 256, .count = 2, .annotate = true};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "[Annotated dump]"));
  EXPECT_TRUE(contains(text, "LBA 256: AnchorVolumeDescriptorPointer"));
  EXPECT_TRUE(contains(text, "  0010  01 02 03 04 05 06 07 08 ..."));
  EXPECT_TRUE(contains(text, "Long Field"));
  EXPECT_TRUE(contains(text, "long value"));
}

// TU-19-62
TEST(TextReporterTest, WritesABlockThatIsNotADescriptorAsHex) {
  const DumpResult result = annotated_result();
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 256, .count = 2, .annotate = true};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "LBA 257: (not a descriptor)  bad_tag_checksum"));
  EXPECT_TRUE(contains(text, "00080800 42 00"));
}

// TU-19-63
TEST(TextReporterTest, WritesOffsetsBeyondFourGibibytesInFull) {
  DumpResult result = make_result();
  result.hexdump.assign(16, std::byte{0});
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 2097808, .count = 1, .annotate = false};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "\n100148000 00"));
}

// TU-19-64
TEST(TextReporterTest, WritesOnlyTheHeadingOfAnAllZeroBlock) {
  DumpResult result = make_result();
  result.hexdump.assign(kLogicalBlockSize, std::byte{0});
  result.annotated = std::vector<AnnotatedBlock>{AnnotatedBlock{.lba = 300,
                                                                .offset = 0,
                                                                .descriptor = "",
                                                                .all_zero = true,
                                                                .problem = std::nullopt,
                                                                .fields = {}}};
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 300, .count = 1, .annotate = true};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "LBA 300: (all zero)\n"));
  EXPECT_FALSE(contains(text, "00096000"));
}

// TU-19-65
TEST(TextReporterTest, SizesOffsetsByTheLastLine) {
  DumpResult result = make_result();
  result.hexdump.assign(kLogicalBlockSize, std::byte{0});
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 2097151, .count = 1, .annotate = false};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "\nfffff800 00"));
  EXPECT_TRUE(contains(text, "\nfffffff0 00"));
}

// TU-19-66
TEST(TextReporterTest, WritesAnInvalidValueAsInvalid) {
  DumpResult result = annotated_result();
  (*result.annotated)[0].fields[0].value = std::nullopt;
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 256, .count = 2, .annotate = true};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "Long Field"));
  EXPECT_TRUE(contains(text, "(invalid)\n"));
}

// TU-19-67
TEST(TextReporterTest, WritesADescriptorThatStartsInsideABlock) {
  DumpResult result = make_result();
  result.hexdump.assign(kLogicalBlockSize, std::byte{0});
  result.hexdump[40] = std::byte{0x01};
  result.hexdump[41] = std::byte{0x01};
  result.annotated = std::vector<AnnotatedBlock>{
      AnnotatedBlock{.lba = 82,
                     .offset = 0,
                     .descriptor = "FileIdentifierDescriptor",
                     .all_zero = false,
                     .problem = std::nullopt,
                     .fields = {AnnotatedField{
                         .offset = 0, .length = 2, .name = "Tag Identifier", .value = "0"}}},
      AnnotatedBlock{.lba = 82,
                     .offset = 40,
                     .descriptor = "FileIdentifierDescriptor",
                     .all_zero = false,
                     .problem = std::nullopt,
                     .fields = {AnnotatedField{
                         .offset = 40, .length = 2, .name = "Tag Identifier", .value = "257"}}}};
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 82, .count = 1, .annotate = true};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "LBA 82: FileIdentifierDescriptor\n"));
  EXPECT_TRUE(contains(text, "LBA 82 +0028: FileIdentifierDescriptor\n"));
  EXPECT_TRUE(contains(text, "  0028  01 01 "));
}

// TU-19-68
TEST(TextReporterTest, WritesAnAnnotatedDumpThatCouldNotBeRead) {
  const DumpResult result = make_result();
  DumpOptions options = make_options(Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 5000, .count = 1, .annotate = true};

  const std::string text = render(result, options);

  EXPECT_TRUE(contains(text, "[Annotated dump]\n  (not read)\n"));
  EXPECT_FALSE(contains(text, "[Hex dump]"));
}

[[nodiscard]] CapacityStats make_capacity(std::uint64_t files, std::uint64_t extents) {
  return CapacityStats{.unrecoverable_bytes = 1048576,
                       .padding_bytes = 262144,
                       .file_count = files,
                       .extent_count = extents,
                       .max_extents = 3};
}

// TU-19-69
TEST(TextReporterTest, WritesTheCapacityOfABdr) {
  DumpResult result = make_result();
  result.capacity = make_capacity(4, 6);

  const std::string text = render(result, make_options(Section::kCapacity));

  EXPECT_TRUE(contains(text, "[Capacity]\n"));
  EXPECT_TRUE(contains(text, "  Unrecoverable : 1048576 bytes\n"));
  EXPECT_TRUE(contains(text, "  Padding       : 262144 bytes\n"));
  EXPECT_TRUE(contains(text, "  Extents/file  : avg 1.50, max 3 (4 files)\n"));
}

// TU-19-70
TEST(TextReporterTest, WritesThatCapacityIsForBdrOnlyWhenThereIsNone) {
  const DumpResult result = make_result();

  const std::string text = render(result, make_options(Section::kCapacity));

  EXPECT_TRUE(contains(text, "[Capacity]\n  (BD-R only)\n"));
  EXPECT_FALSE(contains(text, "Unrecoverable"));
}

// TU-19-73
TEST(TextReporterTest, WritesThatTheCapacityOfABdrWasNotRead) {
  DumpResult result = make_result();
  result.media =
      MediaInfo{.type = MediaType::kBdR, .status = DiscStatus::kIncomplete, .total_blocks = 1024};

  const std::string text = render(result, make_options(Section::kCapacity));

  EXPECT_TRUE(contains(text, "[Capacity]\n  (not read)\n"));
}

// TU-19-74
TEST(TextReporterTest, WritesThatCapacityIsForBdrOnlyWhenTheMediaIsUnknown) {
  DumpResult result = make_result();
  result.media = std::nullopt;

  const std::string text = render(result, make_options(Section::kCapacity));

  EXPECT_TRUE(contains(text, "[Capacity]\n  (BD-R only)\n"));
}

// TU-19-71
TEST(TextReporterTest, WritesAZeroAverageForACapacityWithoutFiles) {
  DumpResult result = make_result();
  result.capacity = make_capacity(0, 0);

  const std::string text = render(result, make_options(Section::kCapacity));

  EXPECT_TRUE(contains(text, "avg 0.00, max 3 (0 files)"));
}

// TU-19-72
TEST(TextReporterTest, OmitsTheCapacityFromTheSummary) {
  DumpResult result = make_result();
  result.capacity = make_capacity(4, 6);

  const std::string text = render(result, make_options(Section::kSummary));

  EXPECT_FALSE(contains(text, "[Capacity]"));
}

}  // namespace
}  // namespace rurifs
