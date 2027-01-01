#include "rurifs/dump/dump_cli.hpp"

#include <gtest/gtest.h>
#include <scsi/sg.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/version.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/system_calls.hpp"
#include "rurifs/fs/file_editor.hpp"
#include "rurifs/virtual_disc/image_device_opener.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/bdr_flush_harness.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/image/image_builder.hpp"
#include "support/image/udf_crc.hpp"

namespace rurifs {
namespace {

[[nodiscard]] Result<ParsedCommand> parse_args(std::vector<const char*> arguments) {
  arguments.insert(arguments.begin(), "rurifs-dump");
  return DumpCli::parse(static_cast<int>(arguments.size()), arguments.data());
}

[[nodiscard]] bool contains(std::string_view text, std::string_view needle) {
  return text.find(needle) != std::string_view::npos;
}

class TempFile {
 public:
  explicit TempFile(const std::vector<std::byte>& bytes) : path_(make_path()) {
    std::ofstream out(path_, std::ios::binary);
    for (const std::byte value : bytes) {
      out.put(static_cast<char>(std::to_integer<unsigned char>(value)));
    }
  }

  TempFile(const TempFile&) = delete;
  TempFile(TempFile&&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  TempFile& operator=(TempFile&&) = delete;

  ~TempFile() {
    std::error_code code;
    std::filesystem::remove(path_, code);
  }

  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  [[nodiscard]] static std::filesystem::path make_path() {
    static int counter = 0;
    ++counter;
    std::string name = "rurifs-dump-test-";
    name += std::to_string(static_cast<long>(::getpid()));
    name += "-";
    name += std::to_string(counter);
    name += ".img";
    return std::filesystem::temp_directory_path() / name;
  }

  std::filesystem::path path_;
};

// 読み出しは常に成功し、内容はゼロで埋まったままになる。UDF として成立しない
// ため走査は失敗するが、実ドライブなしで経路を通すという目的には足りる。
// READ TRACK INFORMATION に答えるトラック。LRA を持たなければ LRA_V を立てない。
struct FakeTrack {
  std::uint8_t session = 1;
  std::uint32_t start = 0;
  std::uint32_t size = 0;
  std::optional<std::uint32_t> last_recorded;
};

void put_be32(unsigned char* data, std::size_t offset, std::uint32_t value) {
  for (std::size_t index = 0; index < 4; ++index) {
    data[offset + index] = static_cast<unsigned char>(value >> (8U * (3 - index)));
  }
}

class FakeSystemCalls final : public SystemCalls {
 public:
  int open_result = 7;
  int block_sect_get_result = 0;
  unsigned int block_sect_get_value = 512;

  std::optional<std::uint8_t> failing_opcode;

  // 設定すると、GET CONFIGURATION にこのプロファイルを、READ DISC INFORMATION に
  // 最終トラック番号を答える。POW 機能の問い合わせには Feature Header だけを返す。
  std::optional<std::uint16_t> current_profile;

  // 空でなければ READ TRACK INFORMATION にトラック番号で答え、最終トラック番号を
  // この件数にする。空なら最終トラック番号は 1 とし、トラック情報には答えない。
  std::vector<FakeTrack> tracks;

  // READ DISC INFORMATION の byte 2（State of Last Session と Disc Status）。
  std::uint8_t disc_status_bits = 0;

  // 空でなければ READ(10) と READ CAPACITY(10) にこのイメージの中身で答える。
  std::vector<std::byte> image;

  int open_device(const char* /*path*/, int /*flags*/) override { return open_result; }

  int close_device(int /*fd*/) override { return 0; }

  int sg_io(int /*fd*/, void* header) override {
    auto* request = static_cast<sg_io_hdr_t*>(header);
    answer(*request);
    if (!failing_opcode.has_value()) {
      return 0;
    }
    if (request->cmdp[0] != *failing_opcode) {
      return 0;
    }
    return -1;
  }

  int block_sect_get(int /*fd*/, unsigned int* out) override {
    *out = block_sect_get_value;
    return block_sect_get_result;
  }

  int stat_mode(const char* /*path*/, unsigned int* mode) override {
    *mode = S_IFBLK;
    return 0;
  }

  [[nodiscard]] int last_errno() const override { return 0; }

 private:
  void answer(sg_io_hdr_t& request) const {
    auto* data = static_cast<unsigned char*>(request.dxferp);
    const unsigned char opcode = request.cmdp[0];
    if (!image.empty()) {
      answer_image(request.cmdp, data);
    }
    if (!current_profile.has_value()) {
      return;
    }
    if (opcode == kOpcodeGetConfiguration && (request.cmdp[1] & 0x03U) == 0) {
      data[6] = static_cast<unsigned char>(*current_profile >> 8U);
      data[7] = static_cast<unsigned char>(*current_profile & 0xFFU);
      return;
    }
    if (opcode == kOpcodeGetConfiguration) {
      // Feature Header だけを返し、要求された機能に対応しないドライブとして振る舞う。
      request.resid = static_cast<int>(request.dxfer_len - kConfigurationHeaderSize);
      return;
    }
    if (opcode == kOpcodeReadDiscInformation) {
      data[2] = disc_status_bits;
      data[6] = tracks.empty() ? 1 : static_cast<unsigned char>(tracks.size());
      return;
    }
    if (opcode == kOpcodeReadTrackInformation) {
      answer_track(request.cmdp, data);
    }
  }

  void answer_image(const unsigned char* cdb, unsigned char* data) const {
    const std::size_t blocks = image.size() / kLogicalBlockSize;
    if (cdb[0] == kOpcodeReadCapacity10) {
      put_be32(data, 0, static_cast<std::uint32_t>(blocks - 1));
      put_be32(data, 4, kLogicalBlockSize);
      return;
    }
    if (cdb[0] != kOpcodeRead10) {
      return;
    }
    const std::size_t lba = (static_cast<std::size_t>(cdb[2]) << 24U) |
                            (static_cast<std::size_t>(cdb[3]) << 16U) |
                            (static_cast<std::size_t>(cdb[4]) << 8U) | cdb[5];
    const std::size_t count = (static_cast<std::size_t>(cdb[7]) << 8U) | cdb[8];
    const std::size_t end = std::min(blocks, lba + count);
    for (std::size_t block = lba; block < end; ++block) {
      const std::size_t offset = (block - lba) * kLogicalBlockSize;
      for (std::size_t index = 0; index < kLogicalBlockSize; ++index) {
        data[offset + index] =
            std::to_integer<unsigned char>(image[(block * kLogicalBlockSize) + index]);
      }
    }
  }

  void answer_track(const unsigned char* cdb, unsigned char* data) const {
    const std::size_t number = cdb[5];
    if (number == 0 || number > tracks.size()) {
      return;
    }
    const FakeTrack& track = tracks[number - 1];
    data[3] = track.session;
    put_be32(data, 8, track.start);
    put_be32(data, 24, track.size);
    if (track.last_recorded.has_value()) {
      data[7] = 0x02;
      put_be32(data, 28, *track.last_recorded);
    }
  }
};

struct RunOutcome {
  int status = 0;
  std::string out;
  std::string err;
};

[[nodiscard]] RunOutcome run_cli(DumpCli& cli, const DumpOptions& options) {
  std::ostringstream out;
  std::ostringstream err;
  RunOutcome outcome;
  outcome.status = cli.run(options, out, err);
  outcome.out = out.str();
  outcome.err = err.str();
  return outcome;
}

[[nodiscard]] DumpOptions make_options(std::string target, Section section) {
  DumpOptions options;
  options.target = std::move(target);
  options.section = section;
  return options;
}

// `run()` からは既定の設定でしか開けないため、転送単位や Metadata Partition の
// 失敗経路はここから直接呼んで作る。
struct FileTreeHarness {
  FileTreeHarness(std::vector<std::byte> image, std::uint32_t max_transfer_blocks)
      : device(std::move(image),
               ImageOpticalDevice::Config{.max_transfer_blocks = max_transfer_blocks,
                                          .media = MediaProfile{}}),
        lock(device, statistics, logger),
        range(MediaInfo{.type = MediaType::kBdRe,
                        .status = DiscStatus::kFinalized,
                        .total_blocks = image::kDefaultTotalBlocks}) {
    DeviceSession session = lock.begin_session("dump-cli-test");
    refreshed = range.refresh(session);
  }

  [[nodiscard]] FileTreeInputs inputs(const VolumeLayout& layout) {
    return FileTreeInputs{
        .lock = lock, .range = range, .statistics = statistics, .logger = logger, .layout = layout};
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RecordedRangeMap range;
  Result<void> refreshed = Error{};
};

[[nodiscard]] VolumeLayout tree_layout() {
  VolumeLayout layout;
  const MetadataPartitionMapPayload payload{
      .metadata_file_icb = LogicalBlockAddress{.logical_block_number = image::kMetadataFileIcbLba -
                                                                       image::kPartitionStartLba,
                                               .partition_reference_number = 0},
      .metadata_mirror_file_icb =
          LogicalBlockAddress{
              .logical_block_number = image::kMetadataMirrorFileIcbLba - image::kPartitionStartLba,
              .partition_reference_number = 0},
      .metadata_bitmap_file_icb = std::nullopt,
      .allocation_unit_size = 1,
      .alignment_unit_size = 1,
      .duplicate_metadata_flag = true,
      .read_only_partition = std::nullopt};
  layout.partitions = {
      PartitionEntry{.reference_number = 0,
                     .kind = PartitionMapKind::kPhysical,
                     .starting_location = image::kPartitionStartLba,
                     .length_blocks = image::kDefaultTotalBlocks - image::kPartitionStartLba,
                     .free_blocks = 0,
                     .metadata_payload = std::nullopt},
      PartitionEntry{.reference_number = 1,
                     .kind = PartitionMapKind::kMetadata,
                     .starting_location = 0,
                     .length_blocks = image::kMetadataPartitionBlocks,
                     .free_blocks = 0,
                     .metadata_payload = payload}};
  layout.file_set_location = LogicalBlockAddress{.logical_block_number = image::kFileSetBlock,
                                                 .partition_reference_number = 1};
  return layout;
}

[[nodiscard]] DumpOptions tree_options(Section section) {
  return make_options("disc.img", section);
}

[[nodiscard]] DumpOptions path_options(Section section, std::string path) {
  DumpOptions options = tree_options(section);
  options.path = std::move(path);
  return options;
}

[[nodiscard]] bool records_failure(const ParseFailureLog& failures, std::string_view descriptor) {
  for (const ParseFailure& failure : failures.entries()) {
    if (failure.descriptor == descriptor) {
      return true;
    }
  }
  return false;
}

// TU-21-01
TEST(DumpCliParseTest, UsesDefaultsWhenOnlyATargetIsGiven) {
  const Result<ParsedCommand> result = parse_args({"img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->options.target, "img");
  EXPECT_EQ(parsed->options.section, Section::kSummary);
  EXPECT_EQ(parsed->options.format, Format::kText);
  EXPECT_TRUE(parsed->options.exclusive);
  EXPECT_FALSE(parsed->options.hexdump.has_value());
  EXPECT_FALSE(parsed->help_requested);
}

// TU-21-02
TEST(DumpCliParseTest, AcceptsBothOutputFormats) {
  const Result<ParsedCommand> json_result = parse_args({"--format=json", "img"});
  const ParsedCommand* json = json_result.value_or_null();
  ASSERT_NE(json, nullptr);
  EXPECT_EQ(json->options.format, Format::kJson);

  const Result<ParsedCommand> text_result = parse_args({"--format=text", "img"});
  const ParsedCommand* text = text_result.value_or_null();
  ASSERT_NE(text, nullptr);
  EXPECT_EQ(text->options.format, Format::kText);
}

// TU-21-03
TEST(DumpCliParseTest, RejectsAnUnknownFormatAndListsTheAllowedValues) {
  const Result<ParsedCommand> result = parse_args({"--format=xml", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
  EXPECT_TRUE(contains(error->detail, "text, json"));
}

// TU-21-04
TEST(DumpCliParseTest, AcceptsEverySectionImplementedInThisBuild) {
  const std::vector<std::pair<const char*, Section>> cases{
      {"--section=vrs", Section::kVrs},           {"--section=anchor", Section::kAnchor},
      {"--section=vds", Section::kVds},           {"--section=partition", Section::kPartition},
      {"--section=fileset", Section::kFileSet},   {"--section=tree", Section::kTree},
      {"--section=xattr", Section::kXattr},       {"--section=summary", Section::kSummary},
      {"--section=capacity", Section::kCapacity},
  };
  for (const auto& [argument, expected] : cases) {
    const Result<ParsedCommand> result = parse_args({argument, "img"});
    const ParsedCommand* parsed = result.value_or_null();
    ASSERT_NE(parsed, nullptr) << argument;
    EXPECT_EQ(parsed->options.section, expected) << argument;
  }
}

// TU-21-05
TEST(DumpCliParseTest, AcceptsTheExtendedAttributeSection) {
  const Result<ParsedCommand> result = parse_args({"--section=xattr", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->options.section, Section::kXattr);
}

// TU-21-06
TEST(DumpCliParseTest, RejectsAnUnknownSection) {
  const Result<ParsedCommand> result = parse_args({"--section=bogus", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-07
TEST(DumpCliParseTest, TakesTheHexdumpRangeFromLbaAndCount) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "--lba=10", "--count=2", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  ASSERT_TRUE(parsed->options.hexdump.has_value());
  EXPECT_EQ(parsed->options.hexdump->lba, 10U);
  EXPECT_EQ(parsed->options.hexdump->count, 2U);
}

// TU-21-08
TEST(DumpCliParseTest, DumpsASingleBlockWhenCountIsOmitted) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "--lba=10", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  ASSERT_TRUE(parsed->options.hexdump.has_value());
  EXPECT_EQ(parsed->options.hexdump->count, 1U);
}

// TU-21-09
TEST(DumpCliParseTest, RejectsHexdumpWithoutLba) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-10
TEST(DumpCliParseTest, RejectsLbaWithoutHexdump) {
  const Result<ParsedCommand> result = parse_args({"--lba=10", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-44
TEST(DumpCliParseTest, RejectsCountWithoutHexdump) {
  const Result<ParsedCommand> result = parse_args({"--count=2", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-11
TEST(DumpCliParseTest, RejectsANonNumericLba) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "--lba=abc", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-45
TEST(DumpCliParseTest, RejectsANumberWithTrailingCharacters) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "--lba=12x", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-12
TEST(DumpCliParseTest, RejectsAZeroBlockCount) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "--lba=0", "--count=0", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-42
TEST(DumpCliParseTest, RejectsABlockCountAboveTheTransferLimit) {
  const std::string argument = "--count=" + std::to_string(kMaxHexdumpBlocks + 1);
  const Result<ParsedCommand> result =
      parse_args({"--hexdump", "--lba=0", argument.c_str(), "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-50
TEST(DumpCliParseTest, RejectsANonNumericBlockCount) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "--lba=0", "--count=abc", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-13
TEST(DumpCliParseTest, TurnsOffExclusiveOpening) {
  const Result<ParsedCommand> result = parse_args({"--no-exclusive", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_FALSE(parsed->options.exclusive);
}

// TU-21-14
TEST(DumpCliParseTest, RejectsAnEmptyCommandLine) {
  const Result<ParsedCommand> result = parse_args({});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-15
TEST(DumpCliParseTest, RejectsMoreThanOneTarget) {
  const Result<ParsedCommand> result = parse_args({"first", "second"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-16
TEST(DumpCliParseTest, RejectsAnUnknownOption) {
  const Result<ParsedCommand> result = parse_args({"--bogus", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-17
TEST(DumpCliParseTest, TreatsHelpAsARequestThatNeedsNoTarget) {
  const Result<ParsedCommand> result = parse_args({"--help"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_TRUE(parsed->help_requested);

  std::ostringstream out;
  DumpCli::write_usage(out);
  EXPECT_TRUE(contains(out.str(), "usage: rurifs-dump"));
  EXPECT_TRUE(contains(out.str(), "--section"));
}

// TU-21-18
TEST(DumpCliParseTest, RejectsAnOptionThatIsMissingItsValue) {
  const Result<ParsedCommand> result = parse_args({"--format", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-43
TEST(DumpCliParseTest, RejectsAValueGivenToAnOptionThatTakesNone) {
  const Result<ParsedCommand> result = parse_args({"--hexdump=1", "--lba=0", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-19
TEST(DumpCliColorTest, ColorizesOnATerminalWhenNoColorIsUnset) {
  EXPECT_TRUE(should_colorize(Format::kText, true, false));
}

// TU-21-20
TEST(DumpCliColorTest, DoesNotColorizeWhenNoColorIsSet) {
  EXPECT_FALSE(should_colorize(Format::kText, true, true));
}

// TU-21-21
TEST(DumpCliColorTest, DoesNotColorizeOutsideATerminal) {
  EXPECT_FALSE(should_colorize(Format::kText, false, false));
}

// TU-21-22
TEST(DumpCliColorTest, NeverColorizesJson) {
  EXPECT_FALSE(should_colorize(Format::kJson, true, false));
}

// TU-21-23
TEST(DumpCliRunTest, ReportsTheVolumeDescriptorSequenceOfAHealthyImage) {
  const TempFile image(image::ImageBuilder{}.with_volume_identifier("RURIFS").build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kVds));
  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "RURIFS"));
  EXPECT_TRUE(outcome.err.empty());
}

// TU-21-24
TEST(DumpCliRunTest, ReportsParseFailuresOfADamagedImage) {
  const TempFile image(
      image::ImageBuilder{}.corrupt_crc_at(image::ImageBuilder::main_vds_lba_of(0)).build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kVds));
  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_FALSE(outcome.out.empty());
}

// TU-21-25
TEST(DumpCliRunTest, FailsWhenTheTargetDoesNotExist) {
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome =
      run_cli(cli, make_options("/nonexistent/rurifs/target", Section::kSummary));
  EXPECT_EQ(outcome.status, kExitFailure);
  EXPECT_TRUE(contains(outcome.err, "rurifs-dump:"));
}

// TU-21-26
TEST(DumpCliRunTest, ReportsThatAnEmptyFileCouldNotBeAnalysed) {
  const TempFile image(std::vector<std::byte>{});
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kVrs));
  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_FALSE(outcome.out.empty());
}

// TU-21-27
TEST(DumpCliRunTest, WritesJsonWhenAskedTo) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  DumpOptions options = make_options(image.path(), Section::kVds);
  options.format = Format::kJson;
  const RunOutcome outcome = run_cli(cli, options);
  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "\"schema_version\""));
  EXPECT_TRUE(contains(outcome.out, "\"partition_maps\""));
}

// TU-21-28
TEST(DumpCliRunTest, DumpsRawBlocks) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  DumpOptions options = make_options(image.path(), Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 0, .count = 1};
  const RunOutcome outcome = run_cli(cli, options);
  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_FALSE(outcome.out.empty());
}

// TU-21-29
TEST(DumpCliRunTest, RecordsAFailureWhenTheDumpedRangeIsOutOfBounds) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  DumpOptions options = make_options(image.path(), Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 1U << 20U, .count = 1};
  const RunOutcome outcome = run_cli(cli, options);
  EXPECT_EQ(outcome.status, kExitParseFailures);
}

// TU-21-47
TEST(DumpCliRunTest, ReadsThroughTheDeviceBackendWhenTheTargetIsADeviceNode) {
  FakeSystemCalls calls;
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options("/dev/sr0", Section::kSummary));
  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(outcome.err.empty());
}

// TU-21-48
TEST(DumpCliRunTest, FailsWhenTheDeviceNodeCannotBeOpened) {
  FakeSystemCalls calls;
  calls.open_result = -1;
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options("/dev/sr0", Section::kSummary));
  EXPECT_EQ(outcome.status, kExitFailure);
  EXPECT_TRUE(contains(outcome.err, "rurifs-dump:"));
}

// TU-21-51
TEST(DumpCliRunTest, ReportsTheIdentifiedMediaOfAnImage) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kSummary));

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "Media       : BD-RE"));
  EXPECT_TRUE(contains(outcome.out, "Disc status : finalized"));
}

// TU-21-52
TEST(DumpCliRunTest, ReportsTheRecordedRangeOfAnImage) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kSummary));

  EXPECT_EQ(outcome.status, kExitSuccess);
  // BD-RE は全域が記録済みである。LRA はドライブが答えないため unknown になる。
  EXPECT_TRUE(contains(outcome.out, "Recorded    : lra=unknown  recorded_end="));
}

// TU-21-53
TEST(DumpCliRunTest, ReportsTheRecordedRangeOfADeviceThatAnswersWithZeros) {
  // ボリュームを解析できなくても記録済み範囲の走査は行う。JSON はレイアウトと
  // 独立に `recorded_range` を出すため、両者が別の走査であることを確かめられる。
  FakeSystemCalls calls;
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("recorded_range":)"));
  EXPECT_TRUE(outcome.err.empty());
}

// TU-21-54
TEST(DumpCliRunTest, ReportsNoRecordedRangeWhenTrackInformationFails) {
  // 記録済み範囲を読めないことと、ボリューム構造を読めないことは別である。
  // 前者が失敗しても走査は続き、範囲だけが分からないまま出る。
  FakeSystemCalls calls;
  calls.failing_opcode = kOpcodeReadTrackInformation;
  calls.current_profile = kProfileBdRSequential;
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("recorded_range":null)"));
  EXPECT_TRUE(outcome.err.empty());
}

// TU-21-85
TEST(DumpCliRunTest, ReportsEachTrackOfASequentialBdR) {
  FakeSystemCalls calls;
  calls.current_profile = kProfileBdRSequential;
  calls.tracks = {FakeTrack{.session = 1, .start = 0, .size = 4096, .last_recorded = 4095},
                  FakeTrack{.session = 2, .start = 4096, .size = 8192, .last_recorded = 5000}};
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_TRUE(contains(outcome.out,
                       R"("tracks":[{"session":1,"start":0,"lra":4095,"recorded_end":4096},)"
                       R"({"session":2,"start":4096,"lra":5000,"recorded_end":5024}])"));
}

// TU-21-57
TEST(DumpCliRunTest, ReportsTheFileSetOfAnImage) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kFileSet));

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "[File Set Descriptor]"));
  EXPECT_TRUE(contains(outcome.out, "root directory ICB @ (1, 1)"));
}

// TU-21-58
TEST(DumpCliRunTest, ReportsThePartitionMapsOfAnImage) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kPartition));

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "[Partition Maps]"));
}

// TU-21-59
TEST(DumpCliRunTest, WalksTheDirectoryTreeOfAnImage) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kTree));

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, std::string(image::kRegularFileName)));
  EXPECT_TRUE(contains(outcome.out, std::string(image::kSubDirectoryName) + "/"));
  EXPECT_TRUE(contains(outcome.out, "2 files, 2 directories"));
}

// TU-21-86
TEST(DumpCliRunTest, ReadsTheMetadataInChunksOfOneMebibyte) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kTree);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, R"("chunk_bytes":1048576)"));
}

// TU-21-60
TEST(DumpCliRunTest, RecordsAFailureWhenTheFileSetCannotBeRead) {
  const TempFile image(image::ImageBuilder{}.without_file_set().build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kTree));

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, "FileSetDescriptor"));
  EXPECT_TRUE(contains(outcome.out, "No directory tree could be read."));
}

// TU-21-61
TEST(DumpCliFileTreeTest, RecordsAFailureWhenTheChunkDoesNotFitTheTransferLimit) {
  // ECC ブロックを 1 コマンドで読めない転送上限を持つドライブ。読み方が決まらない。
  FileTreeHarness harness(image::ImageBuilder{}.build(), 3);
  const VolumeLayout layout = tree_layout();
  DumpResult result;
  result.failures = ParseFailureLog{8};

  const Result<void> collected =
      collect_file_tree(harness.inputs(layout), tree_options(Section::kTree), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  EXPECT_TRUE(records_failure(result.failures, "TransferUnit"));
  EXPECT_FALSE(result.file_set.has_value());
  EXPECT_FALSE(result.tree.has_value());
}

// TU-21-62
TEST(DumpCliFileTreeTest, RecordsAFailureWhenTheMetadataPartitionCannotBeResolved) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  VolumeLayout layout = tree_layout();
  // Metadata File / Mirror File のどちらの ICB も descriptor ではない位置を指す。
  layout.partitions[1] = PartitionEntry{
      .reference_number = 1,
      .kind = PartitionMapKind::kMetadata,
      .starting_location = 0,
      .length_blocks = 16,
      .free_blocks = 0,
      .metadata_payload = MetadataPartitionMapPayload{
          .metadata_file_icb =
              LogicalBlockAddress{.logical_block_number = 200, .partition_reference_number = 0},
          .metadata_mirror_file_icb =
              LogicalBlockAddress{.logical_block_number = 201, .partition_reference_number = 0},
          .metadata_bitmap_file_icb = std::nullopt,
          .allocation_unit_size = 1,
          .alignment_unit_size = 1,
          .duplicate_metadata_flag = false,
          .read_only_partition = std::nullopt}};
  DumpResult result;
  result.failures = ParseFailureLog{8};

  const Result<void> collected =
      collect_file_tree(harness.inputs(layout), tree_options(Section::kTree), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  EXPECT_TRUE(records_failure(result.failures, "MetadataPartition"));
  EXPECT_FALSE(result.file_set.has_value());
}

// TU-21-63
TEST(DumpCliFileTreeTest, ReadsOnlyTheFileSetOutsideTheTreeSection) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;

  const Result<void> collected =
      collect_file_tree(harness.inputs(layout), tree_options(Section::kFileSet), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  ASSERT_TRUE(result.file_set.has_value());
  EXPECT_EQ(result.file_set->root_directory_icb.logical_block_number, 1U);
  // ツリーを歩くのは読み出しの量が桁違いに増えるため、要求された区間でだけ行う。
  EXPECT_FALSE(result.tree.has_value());
}

// TU-21-64
TEST(DumpCliFileTreeTest, CountsFilesThatReachUnrecordedAreas) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;
  result.recorded_range =
      RecordedRange{.last_recorded_address = 1, .recorded_end = 1, .tracks = {}};

  const Result<void> collected =
      collect_file_tree(harness.inputs(layout), tree_options(Section::kTree), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  ASSERT_TRUE(result.tree.has_value());
  ASSERT_TRUE(result.files_referencing_unrecorded.has_value());
  // 数えるのは harness の記録済み範囲 (媒体の全体) であり、`EXTERN.TXT`
  // のエクステントはその中にある。
  EXPECT_EQ(*result.files_referencing_unrecorded, 0U);
}

// TU-21-65
TEST(DumpCliFileTreeTest, RecordsAFailureWhenTheTreeCannotBeBuilt) {
  std::vector<std::byte> bytes = image::ImageBuilder{}.build();
  bytes[(std::size_t{image::kRootIcbLba} * kLogicalBlockSize) + 4] ^= std::byte{1};
  FileTreeHarness harness(std::move(bytes), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;
  result.failures = ParseFailureLog{8};

  const Result<void> collected =
      collect_file_tree(harness.inputs(layout), tree_options(Section::kTree), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  EXPECT_TRUE(result.file_set.has_value());
  EXPECT_TRUE(records_failure(result.failures, "DirectoryTree"));
  EXPECT_FALSE(result.tree.has_value());
}

// TU-21-66
TEST(DumpCliFileTreeTest, WalksTheTreeWhenTheRecordedRangeIsUnknown) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;

  const Result<void> collected =
      collect_file_tree(harness.inputs(layout), tree_options(Section::kTree), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  ASSERT_TRUE(result.tree.has_value());
  EXPECT_EQ(result.tree->name, "/");
  ASSERT_EQ(result.tree->children.size(), 3U);
  // 媒体を識別できていない場合、記録済み範囲そのものが無い。
  EXPECT_FALSE(result.recorded_range.has_value());
  EXPECT_FALSE(result.files_referencing_unrecorded.has_value());
}

// TU-21-70
TEST(DumpCliParseTest, AcceptsAPathForTheExtendedAttributeSection) {
  const Result<ParsedCommand> result =
      parse_args({"--section=xattr", "--path=/BDMV/index.bdmv", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->options.section, Section::kXattr);
  ASSERT_TRUE(parsed->options.path.has_value());
  EXPECT_EQ(*parsed->options.path, "/BDMV/index.bdmv");
}

// TU-21-71
TEST(DumpCliParseTest, AcceptsAPathForTheTreeSection) {
  const Result<ParsedCommand> result = parse_args({"--section=tree", "--path=/BDMV", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->options.section, Section::kTree);
  ASSERT_TRUE(parsed->options.path.has_value());
  EXPECT_EQ(*parsed->options.path, "/BDMV");
}

// TU-21-72
TEST(DumpCliParseTest, RejectsAPathOnASectionThatCannotBeNarrowed) {
  const Result<ParsedCommand> result = parse_args({"--section=vrs", "--path=/x", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
  EXPECT_TRUE(contains(error->detail, "--section=xattr"));
  EXPECT_TRUE(contains(error->detail, "--section=tree"));
}

// TU-21-73
TEST(DumpCliParseTest, RejectsAPathWhenTheSectionIsLeftAtItsDefault) {
  const Result<ParsedCommand> result = parse_args({"--path=/x", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-74
TEST(DumpCliParseTest, KeepsTheLastPathWhenItIsGivenTwice) {
  const Result<ParsedCommand> result =
      parse_args({"--section=tree", "--path=/a", "--path=/b", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  ASSERT_TRUE(parsed->options.path.has_value());
  EXPECT_EQ(*parsed->options.path, "/b");
}

// TU-21-75
TEST(DumpCliParseTest, RejectsAPathWithoutAValue) {
  const Result<ParsedCommand> result = parse_args({"--section=tree", "--path", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-80
TEST(DumpCliParseTest, RejectsAPathThatIsNotAbsolute) {
  const Result<ParsedCommand> result = parse_args({"--section=tree", "--path=BDMV", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
  EXPECT_TRUE(contains(error->detail, "absolute"));
}

// TU-21-76
TEST(DumpCliParseTest, AcceptsThePathBeforeTheSection) {
  const Result<ParsedCommand> result = parse_args({"--path=/BDMV", "--section=tree", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_EQ(parsed->options.section, Section::kTree);
  ASSERT_TRUE(parsed->options.path.has_value());
}

// TU-21-77
TEST(DumpCliFileTreeTest, WalksTheTreeForTheExtendedAttributeSection) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;

  const Result<void> collected =
      collect_file_tree(harness.inputs(layout), tree_options(Section::kXattr), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  ASSERT_TRUE(result.xattr.has_value());
  // ルート・サブディレクトリ・通常ファイル 2 件 (FILE.TXT・EXTERN.TXT) の 4 件を歩く。
  EXPECT_EQ(result.xattr->scanned_files, 4U);
  EXPECT_FALSE(result.tree.has_value());
}

// TU-21-81
TEST(DumpCliFileTreeTest, LimitsTheExtendedAttributeSectionToOnePath) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;

  const Result<void> collected = collect_file_tree(
      harness.inputs(layout),
      path_options(Section::kXattr, "/" + std::string(image::kRegularFileName)), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  ASSERT_TRUE(result.xattr.has_value());
  EXPECT_EQ(result.xattr->scanned_files, 1U);
  // 1 件だけを指定した場合は、Extended Attribute が無くても対象として出す。
  ASSERT_EQ(result.xattr->targets.size(), 1U);
  EXPECT_EQ(result.xattr->targets[0].path, "/" + std::string(image::kRegularFileName));
}

// TU-21-82
TEST(DumpCliFileTreeTest, LimitsTheTreeSectionToOnePath) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;

  const Result<void> collected = collect_file_tree(
      harness.inputs(layout),
      path_options(Section::kTree, "/" + std::string(image::kSubDirectoryName)), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);

  ASSERT_TRUE(result.tree.has_value());
  EXPECT_EQ(result.tree->name, "/" + std::string(image::kSubDirectoryName));
}

// TU-21-83
TEST(DumpCliFileTreeTest, ReportsAPathThatIsNotOnTheMedium) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;

  const Result<void> tree_missing =
      collect_file_tree(harness.inputs(layout), path_options(Section::kTree, "/absent"), result);
  const Result<void> xattr_missing =
      collect_file_tree(harness.inputs(layout), path_options(Section::kXattr, "/absent"), result);

  const Error* tree_error = tree_missing.error_if_failed();
  ASSERT_NE(tree_error, nullptr);
  EXPECT_EQ(tree_error->code, ErrorCode::kNotFound);
  EXPECT_TRUE(contains(tree_error->detail, "/absent"));
  ASSERT_NE(xattr_missing.error_if_failed(), nullptr);
  EXPECT_EQ(xattr_missing.error_if_failed()->code, ErrorCode::kNotFound);
}

// TU-21-78
TEST(DumpCliRunTest, FailsWhenThePathIsNotOnTheMedium) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kTree);
  options.path = "/absent";

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitFailure);
  EXPECT_TRUE(contains(outcome.err, "/absent"));
  EXPECT_TRUE(outcome.out.empty());
}

// TU-21-79
TEST(DumpCliRunTest, StopsBeforeTheTreeWhenTheFormatIsNotSupported) {
  // Metadata Partition を持たないイメージは F-04 の対象外と判定される。
  const TempFile image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kPhysical).build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kTree));

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "No directory tree could be read."));
  EXPECT_TRUE(contains(outcome.out, "Format      : not supported (no metadata partition map)"));
  // 対応範囲の外にあるだけで媒体が壊れているわけではない。
  EXPECT_FALSE(contains(outcome.out, "[Parse failures]"));
}

// TU-21-87
TEST(DumpCliParseTest, AcceptsASessionNumber) {
  const Result<ParsedCommand> result = parse_args({"--session=2", "img"});
  const ParsedCommand* command = result.value_or_null();
  ASSERT_NE(command, nullptr);
  ASSERT_TRUE(command->options.session.has_value());
  EXPECT_EQ(*command->options.session, 2U);
}

// TU-21-88
TEST(DumpCliParseTest, RejectsSessionNumbersOutsideTheRange) {
  for (const char* argument : {"--session=0", "--session=65536", "--session=x"}) {
    const Result<ParsedCommand> result = parse_args({argument, "img"});
    const Error* error = result.error_if_failed();
    ASSERT_NE(error, nullptr) << argument;
    EXPECT_EQ(error->code, ErrorCode::kInvalidOption) << argument;
  }
}

// TU-21-89
TEST(DumpCliParseTest, RejectsASessionWithAHexdump) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "--lba=0", "--session=1", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// 2 つのクローズドセッションを答える SRM-POW の BD-R。セッション 2 は [1024, 2048) で、
// S+16 に VRS、S+256 に AVDP を持つ。
constexpr std::uint32_t kSecondSessionStart = 1024;

void answer_two_closed_sessions(FakeSystemCalls& calls) {
  calls.current_profile = kProfileBdRSequential;
  calls.disc_status_bits = 0x0D;  // State of Last Session = Complete、Disc Status = Incomplete
  calls.tracks = {
      FakeTrack{.session = 1, .start = 0, .size = kSecondSessionStart, .last_recorded = 1023},
      FakeTrack{.session = 2,
                .start = kSecondSessionStart,
                .size = kSecondSessionStart,
                .last_recorded = 2047}};
  calls.image = image::ImageBuilder{}
                    .with_total_blocks(2048)
                    .with_extra_vrs_at(kSecondSessionStart + 16)
                    .with_extra_avdp_at(kSecondSessionStart + 256)
                    .build();
}

// TU-21-90
TEST(DumpCliRunTest, ReadsAndReportsTheLastClosedSession) {
  FakeSystemCalls calls;
  answer_two_closed_sessions(calls);
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_TRUE(contains(outcome.out, R"("session":{"number":2,"start":1024})"));
  EXPECT_TRUE(contains(outcome.out, R"("anchors":[{"lba":1280,)"));
}

// TU-21-91
TEST(DumpCliRunTest, ReadsTheRequestedSession) {
  FakeSystemCalls calls;
  answer_two_closed_sessions(calls);
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.format = Format::kJson;
  options.session = 1;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_TRUE(contains(outcome.out, R"("session":{"number":1,"start":0})"));
  EXPECT_TRUE(contains(outcome.out, R"("anchors":[{"lba":256,)"));
}

// TU-21-92
TEST(DumpCliRunTest, FailsWhenTheSessionIsNotOnTheMedium) {
  FakeSystemCalls calls;
  answer_two_closed_sessions(calls);
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.session = 3;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitFailure);
  EXPECT_TRUE(contains(outcome.err, "no such session"));
  EXPECT_TRUE(outcome.out.empty());
}

// TU-21-93
TEST(DumpCliRunTest, ReportsSessionOneOfMediaWithoutSessions) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kSummary));

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "Session     : 1 (start=0)\n"));
}

// TU-21-94
TEST(DumpCliRunTest, WritesNullWhenTheSessionCannotBeAsked) {
  FakeSystemCalls calls;
  calls.current_profile = 0x0043;  // BD-RE
  calls.disc_status_bits = 0x0E;   // State of Last Session = Complete、Disc Status = Finalized
  calls.image = image::ImageBuilder{}.build();
  calls.failing_opcode = kOpcodeReadTrackInformation;
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("session":null)"));
  EXPECT_TRUE(contains(outcome.out, R"("descriptor":"Session")"));
}

// TU-21-95
TEST(DumpCliRunTest, AcceptsOnlySessionOneOnMediaWithoutSessions) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kSummary);

  options.session = 1;
  EXPECT_EQ(run_cli(cli, options).status, kExitSuccess);
  options.session = 2;
  EXPECT_EQ(run_cli(cli, options).status, kExitFailure);
}

// TU-21-96
TEST(DumpCliRunTest, ReportsTheSessionSkippedForLackingAVolume) {
  FakeSystemCalls calls;
  answer_two_closed_sessions(calls);
  calls.image = image::ImageBuilder{}
                    .with_total_blocks(2048)
                    .with_extra_avdp_at(kSecondSessionStart + 256)
                    .build();
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("session":{"number":1,"start":0})"));
  EXPECT_TRUE(contains(outcome.out, R"("descriptor":"VolumeLayout")"));
}

// TU-21-97
TEST(DumpCliRunTest, ReportsTheUnreadableSessionListForARequestedSession) {
  FakeSystemCalls calls;
  answer_two_closed_sessions(calls);
  calls.failing_opcode = kOpcodeReadTrackInformation;
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.session = 2;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitFailure);
  EXPECT_TRUE(contains(outcome.err, "cannot read the session list"));
  EXPECT_FALSE(contains(outcome.err, "no such session"));
}

// TU-21-98
TEST(DumpCliRunTest, ShowsTheMediaAndUnreadStagesOfABlankMedium) {
  FakeSystemCalls calls;
  calls.current_profile = kProfileBdRSequential;
  calls.disc_status_bits = 0x00;
  calls.tracks = {FakeTrack{.session = 1, .start = 0, .size = 1024, .last_recorded = std::nullopt}};
  calls.image = std::vector<std::byte>(std::size_t{1024} * kLogicalBlockSize, std::byte{0});
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions json = make_options("/dev/sr0", Section::kSummary);
  json.format = Format::kJson;

  const RunOutcome text = run_cli(cli, make_options("/dev/sr0", Section::kSummary));
  const RunOutcome structured = run_cli(cli, json);

  EXPECT_EQ(text.status, kExitParseFailures);
  EXPECT_TRUE(contains(text.out, "Media       : BD-R"));
  EXPECT_TRUE(contains(text.out, "Disc status : empty"));
  EXPECT_TRUE(contains(text.out, "Format      : not supported (blank medium)"));
  EXPECT_TRUE(contains(text.out, "Session     : 1 (start=0)"));
  EXPECT_TRUE(contains(text.out, "[Volume Recognition Sequence]\n  (not read)"));
  EXPECT_TRUE(contains(structured.out, R"("media":{"type":"BD-R")"));
}

// TU-21-99
TEST(DumpCliRunTest, ShowsTheRecognitionSequenceOfAVolumeWithoutAnAnchor) {
  const TempFile image(image::ImageBuilder{}.without_avdp().build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions anchor = make_options(image.path(), Section::kAnchor);
  anchor.format = Format::kJson;

  const RunOutcome vrs = run_cli(cli, make_options(image.path(), Section::kVrs));
  const RunOutcome structured = run_cli(cli, anchor);

  EXPECT_EQ(vrs.status, kExitParseFailures);
  EXPECT_TRUE(contains(vrs.out, "NSR03 @ 17"));
  EXPECT_EQ(structured.status, kExitParseFailures);
  EXPECT_TRUE(contains(structured.out, R"("anchors":null)"));
  EXPECT_TRUE(contains(structured.out, R"("reason":"no anchor volume descriptor pointer")"));
}

// TU-21-100
TEST(DumpCliRunTest, LeavesTheFormatUndecidedWhenTheDescriptorsCannotBeRead) {
  const TempFile image(image::ImageBuilder{}.without_vds().build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kSummary);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("anchors":[{"lba":256)"));
  EXPECT_TRUE(contains(outcome.out, R"("primary_volume_descriptor":null)"));
  EXPECT_TRUE(contains(outcome.out, R"("format_support":null)"));
}

// TU-21-101
TEST(DumpCliRunTest, LeavesTheFormatUndecidedWhenTheRecognitionSequenceCannotBeRead) {
  FakeSystemCalls calls;
  // BD-RE は全域を記録済みとして扱うため、VRS の位置の READ(10) まで進む。
  calls.current_profile = 0x0043;
  calls.disc_status_bits = 0x0E;  // State of Last Session = Complete、Disc Status = Finalized
  calls.image = image::ImageBuilder{}.build();
  calls.failing_opcode = kOpcodeRead10;
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);
  DumpOptions options = make_options("/dev/sr0", Section::kSummary);
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("media":{"type":)"));
  EXPECT_TRUE(contains(outcome.out, R"("volume_recognition_sequence":null)"));
  EXPECT_TRUE(contains(outcome.out, R"("format_support":null)"));
}

// TU-21-102
TEST(DumpCliParseTest, RejectsAnnotateWithoutHexdump) {
  const Result<ParsedCommand> result = parse_args({"--annotate", "img"});
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-103
TEST(DumpCliParseTest, AcceptsAnnotateWithHexdump) {
  const Result<ParsedCommand> result = parse_args({"--hexdump", "--annotate", "--lba=256", "img"});
  const ParsedCommand* command = result.value_or_null();
  ASSERT_NE(command, nullptr);
  ASSERT_TRUE(command->options.hexdump.has_value());
  EXPECT_TRUE(command->options.hexdump->annotate);
}

// TU-21-104
TEST(DumpCliRunTest, AnnotatesTheAnchorVolumeDescriptorPointer) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 256, .count = 1, .annotate = true};

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "LBA 256: AnchorVolumeDescriptorPointer"));
  EXPECT_TRUE(contains(outcome.out, "Main Volume Descriptor Sequence Extent"));
}

// TU-21-105
TEST(DumpCliRunTest, RecordsTheBlocksThatAreNotDescriptors) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 16, .count = 2, .annotate = true};

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, "LBA 16: (not a descriptor)"));
  EXPECT_TRUE(contains(outcome.out, "[Parse failures]"));
}

// TU-21-106
TEST(DumpCliRunTest, RecordsADescriptorWhoseCrcDoesNotMatchUnderItsName) {
  const TempFile image(image::ImageBuilder{}.corrupt_crc_at(image::kDefaultAnchorLba).build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 256, .count = 1, .annotate = true};
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("name":"Main Volume Descriptor Sequence Extent")"));
  EXPECT_TRUE(contains(outcome.out,
                       R"("descriptor":"AnchorVolumeDescriptorPointer","error":"bad_tag_crc")"));
}

// TU-21-107
TEST(DumpCliRunTest, ReportsAnAnnotatedDumpThatCouldNotBeRead) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = 100000, .count = 1, .annotate = true};

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, "[Annotated dump]\n  (not read)\n"));
}

// TU-21-108
TEST(DumpCliRunTest, KeepsAnnotatingAfterAFileIdentifierWhoseNameCannotBeDecoded) {
  std::vector<std::byte> bytes = image::ImageBuilder{}.build();
  const std::size_t second = (std::size_t{image::kRootContentLba} * kLogicalBlockSize) + 40;
  bytes[second + 38] = std::byte{7};
  const auto crc_length =
      static_cast<std::size_t>(std::to_integer<unsigned int>(bytes[second + 10]) |
                               (std::to_integer<unsigned int>(bytes[second + 11]) << 8U));
  const std::uint16_t crc =
      image::crc_ccitt(std::span<const std::byte>(bytes).subspan(second + 16, crc_length));
  bytes[second + 8] = static_cast<std::byte>(crc & 0xFFU);
  bytes[second + 9] = static_cast<std::byte>(crc >> 8U);
  bytes[second + 4] =
      std::byte{image::tag_checksum(std::span<const std::byte>(bytes).subspan(second, 16))};
  const TempFile image(bytes);
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options = make_options(image.path(), Section::kSummary);
  options.hexdump = HexdumpRequest{.lba = image::kRootContentLba, .count = 1, .annotate = true};
  options.format = Format::kJson;

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("descriptor":"FileIdentifierDescriptor","error")"));
  EXPECT_TRUE(contains(outcome.out, R"("name":"File Identifier","value":"\"DIR\"")"));
}

// TU-21-109
TEST(DumpCliParseTest, TreatsTheShortHelpAsAHelpRequest) {
  const Result<ParsedCommand> result = parse_args({"-h"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_TRUE(parsed->help_requested);
}

// TU-21-110
TEST(DumpCliParseTest, TreatsVersionAsARequestThatNeedsNoTarget) {
  for (const char* flag : {"--version", "-V"}) {
    const Result<ParsedCommand> result = parse_args({flag});
    const ParsedCommand* parsed = result.value_or_null();
    ASSERT_NE(parsed, nullptr) << flag;
    EXPECT_TRUE(parsed->version_requested) << flag;
    EXPECT_FALSE(parsed->help_requested) << flag;
  }
}

// TU-21-111
TEST(DumpCliParseTest, RejectsABadOptionBeforeShowingTheVersion) {
  const Result<ParsedCommand> result = parse_args({"--version", "--section=bogus"});

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-112
TEST(DumpCliParseTest, UsageListsHelpAndVersion) {
  std::ostringstream out;
  DumpCli::write_usage(out);

  EXPECT_TRUE(contains(out.str(), "       rurifs-dump -h | --help | -V | --version\n"));
  EXPECT_TRUE(contains(out.str(), "  -h, --help "));
  EXPECT_TRUE(contains(out.str(), "  -V, --version "));
}

// TU-21-113
TEST(DumpCliParseTest, WritesTheNameAndTheVersion) {
  std::ostringstream out;
  DumpCli::write_version(out);

  EXPECT_EQ(out.str(), "rurifs-dump " + std::string{kVersion} + "\n");
}

// TU-21-114
TEST(DumpCliParseTest, AcceptsVersionTogetherWithValidOptionsAndATarget) {
  const Result<ParsedCommand> result = parse_args({"-V", "--section=tree", "img"});
  const ParsedCommand* parsed = result.value_or_null();
  ASSERT_NE(parsed, nullptr);
  EXPECT_TRUE(parsed->version_requested);
}

// TU-21-117
TEST(DumpCliRunTest, ShowsANonBluRayMediumWithoutReadingTheVolume) {
  FakeSystemCalls calls;
  calls.current_profile = 0x0010;
  calls.tracks = {FakeTrack{.session = 1, .start = 0, .size = 1024, .last_recorded = std::nullopt}};
  calls.image = std::vector<std::byte>(std::size_t{1024} * kLogicalBlockSize, std::byte{0});
  ScsiDeviceOpener opener(calls);
  DumpCli cli(opener);

  const RunOutcome text = run_cli(cli, make_options("/dev/sr0", Section::kSummary));

  EXPECT_EQ(text.status, kExitParseFailures);
  EXPECT_TRUE(contains(text.out, "Media       : DVD"));
  EXPECT_TRUE(contains(text.out, "Format      : not supported (not a Blu-ray disc)"));
  EXPECT_TRUE(contains(text.out, "[Volume Recognition Sequence]\n  (not read)"));
  EXPECT_TRUE(contains(text.out, "[Anchor Volume Descriptor Pointer]\n  (not read)"));
  EXPECT_TRUE(contains(text.out, "[Volume Descriptor Sequence]\n  (not read)"));
  EXPECT_TRUE(contains(text.out, "[Partition Maps]\n  (not read)"));
  EXPECT_TRUE(contains(text.out, "[File Set Descriptor]\n  (not read)"));
}

// イメージの隣に、書式の誤った状態のファイルを置く。破棄すると消す。
class MalformedStateFile {
 public:
  explicit MalformedStateFile(const std::string& image) : path_(image + ".media") {
    std::ofstream out(path_, std::ios::binary);
    out << "rurifs-media-state 2\n";
  }

  MalformedStateFile(const MalformedStateFile&) = delete;
  MalformedStateFile(MalformedStateFile&&) = delete;
  MalformedStateFile& operator=(const MalformedStateFile&) = delete;
  MalformedStateFile& operator=(MalformedStateFile&&) = delete;

  ~MalformedStateFile() {
    std::error_code code;
    std::filesystem::remove(path_, code);
  }

 private:
  std::filesystem::path path_;
};

// TU-21-118
TEST(DumpCliRunTest, OpensAnImageInTheStateOfItsStateFile) {
  const TempFile image(image::ImageBuilder{}.build());
  const MalformedStateFile state(image.path());
  ImageDeviceOpener opener;
  DumpCli cli(opener);

  const RunOutcome outcome = run_cli(cli, make_options(image.path(), Section::kSummary));

  EXPECT_EQ(outcome.status, kExitFailure);
  EXPECT_TRUE(contains(outcome.err, "device_io"));
}

// `DumpCli` が開く装置を仮想 BD-R にするため。
class ForwardedDevice final : public OpticalDevice {
 public:
  ForwardedDevice(OpticalDevice& inner, std::optional<std::uint8_t> failing_opcode)
      : inner_(inner), failing_opcode_(failing_opcode) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    if (failing_opcode_.has_value()) {
      if (std::to_integer<std::uint8_t>(cdb.front()) == *failing_opcode_) {
        return Error{.code = ErrorCode::kDeviceIo,
                     .sense = std::nullopt,
                     .lba = std::nullopt,
                     .detail = "injected"};
      }
    }
    return inner_.execute(cdb, data, timeout);
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override { return inner_.capabilities(); }

 private:
  OpticalDevice& inner_;
  std::optional<std::uint8_t> failing_opcode_;
};

class ForwardingOpener final : public DeviceOpener {
 public:
  explicit ForwardingOpener(OpticalDevice& device,
                            std::optional<std::uint8_t> failing_opcode = std::nullopt)
      : device_(device), failing_opcode_(failing_opcode) {}

  Result<std::unique_ptr<OpticalDevice>> open(const std::string& /*target*/,
                                              bool /*exclusive*/) override {
    return std::unique_ptr<OpticalDevice>(
        std::make_unique<ForwardedDevice>(device_, failing_opcode_));
  }

 private:
  OpticalDevice& device_;
  std::optional<std::uint8_t> failing_opcode_;
};

constexpr std::uint8_t kReadTrackInformationOpcode = 0x52;

[[nodiscard]] RunOutcome run_capacity_json(
    OpticalDevice& device, std::optional<std::uint8_t> failing_opcode = std::nullopt) {
  ForwardingOpener opener(device, failing_opcode);
  DumpCli cli(opener);
  DumpOptions options = make_options("bd-r", Section::kCapacity);
  options.format = Format::kJson;
  return run_cli(cli, options);
}

[[nodiscard]] std::uint64_t json_number(std::string_view json, std::string_view key) {
  const std::string needle = "\"" + std::string(key) + "\":";
  const std::size_t at = json.find(needle);
  if (at == std::string_view::npos) {
    return 0;
  }
  return std::stoull(std::string(json.substr(at + needle.size(), 20)));
}

constexpr std::uint64_t kEccBlockBytes =
    std::uint64_t{kLogicalBlocksPerEccBlock} * kLogicalBlockSize;

// TU-21-119
TEST(DumpCliParseTest, RejectsAPathWithTheCapacitySection) {
  const Result<ParsedCommand> result = parse_args({"--section=capacity", "--path=/", "img"});

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-21-120
TEST(DumpCliRunTest, CountsTheOldRegionOfARewrittenFileAsUnrecoverable) {
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const std::unique_ptr<fixture::BdrHarness> made = fixture::BdrHarness::make(volume);
  ASSERT_NE(made, nullptr);
  const std::vector<std::byte> data = fixture::pattern_of(kEccBlockBytes, 0x41);
  ASSERT_TRUE(made->wrote(0, data));
  ASSERT_TRUE(made->flusher.finish().has_value());
  const RunOutcome before = run_capacity_json(volume.device());

  ASSERT_TRUE(made->wrote(0, fixture::pattern_of(kEccBlockBytes, 0x42)));
  ASSERT_TRUE(made->flusher.finish().has_value());
  const RunOutcome after = run_capacity_json(volume.device());

  EXPECT_EQ(before.status, 0);
  EXPECT_EQ(after.status, 0);
  EXPECT_GE(json_number(after.out, "unrecoverable_bytes"),
            json_number(before.out, "unrecoverable_bytes") + kEccBlockBytes);
}

// TU-21-121
TEST(DumpCliRunTest, CountsTheUnusedPartOfAFileTailAsPadding) {
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const std::unique_ptr<fixture::BdrHarness> made = fixture::BdrHarness::make(volume);
  ASSERT_NE(made, nullptr);
  const RunOutcome before = run_capacity_json(volume.device());
  ASSERT_TRUE(made->wrote(0, fixture::pattern_of(5000, 0x43)));
  ASSERT_TRUE(made->flusher.finish().has_value());

  const RunOutcome after = run_capacity_json(volume.device());

  EXPECT_GE(json_number(after.out, "padding_bytes"),
            json_number(before.out, "padding_bytes") + (std::uint64_t{29} * kLogicalBlockSize));
  EXPECT_EQ(json_number(after.out, "files"), 1U);
}

// TU-21-122
TEST(DumpCliRunTest, ReportsOnlyTheFileEntryPaddingRightAfterTheLogicalFormat) {
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());

  const RunOutcome outcome = run_capacity_json(volume.device());

  EXPECT_EQ(outcome.status, 0);
  EXPECT_EQ(json_number(outcome.out, "unrecoverable_bytes"), 0U);
  EXPECT_EQ(json_number(outcome.out, "padding_bytes"),
            2 * (kLogicalBlocksPerEccBlock - 1) * kLogicalBlockSize);
}

// TU-21-123
TEST(DumpCliRunTest, ShowsNoCapacityForABdreWithoutReadingTheFileSet) {
  const TempFile image(image::ImageBuilder{}.build());
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions capacity = make_options(image.path(), Section::kCapacity);
  capacity.format = Format::kJson;
  DumpOptions fileset = make_options(image.path(), Section::kFileSet);
  fileset.format = Format::kJson;

  const RunOutcome capacity_outcome = run_cli(cli, capacity);
  const RunOutcome fileset_outcome = run_cli(cli, fileset);

  EXPECT_EQ(capacity_outcome.status, 0);
  EXPECT_TRUE(contains(capacity_outcome.out, R"("capacity":null)"));
  EXPECT_LT(json_number(capacity_outcome.out, "commands_issued"),
            json_number(fileset_outcome.out, "commands_issued"));
}

// TU-21-124
TEST(DumpCliRunTest, RecordsAFailureWhenTheTracksOfABdrCannotBeRead) {
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());

  const RunOutcome outcome = run_capacity_json(volume.device(), kReadTrackInformationOpcode);

  EXPECT_EQ(outcome.status, 3);
  EXPECT_TRUE(contains(outcome.out, "CapacityRange"));
  EXPECT_TRUE(contains(outcome.out, R"("capacity":null)"));
}

// TU-21-125
TEST(DumpCliRunTest, CountsAPunchedRegionAsUnrecoverable) {
  fixture::BdrVolume volume;
  ASSERT_TRUE(volume.is_formatted());
  const std::unique_ptr<fixture::BdrHarness> made = fixture::BdrHarness::make(volume);
  ASSERT_NE(made, nullptr);
  FileEditor editor(made->source, made->dirty, made->writer, made->committer, made->space, made->fs,
                    made->statistics, 65536U);
  ASSERT_TRUE(made->wrote(0, fixture::pattern_of(3 * kEccBlockBytes, 0x44)));
  ASSERT_TRUE(made->flusher.finish().has_value());
  const RunOutcome before = run_capacity_json(volume.device());

  const Result<void> punched =
      editor.allocate(made->file_ino, FallocateMode::kPunchHole, kEccBlockBytes, kEccBlockBytes);
  ASSERT_EQ(punched.error_if_failed(), nullptr);
  ASSERT_TRUE(made->flusher.finish().has_value());
  const RunOutcome after = run_capacity_json(volume.device());

  EXPECT_GE(json_number(after.out, "unrecoverable_bytes"),
            json_number(before.out, "unrecoverable_bytes") + kEccBlockBytes);
}

// TU-21-126
TEST(DumpCliFileTreeTest, ReadsNoCapacityWithoutATrackedRange) {
  FileTreeHarness harness(image::ImageBuilder{}.build(), 128);
  const VolumeLayout layout = tree_layout();
  DumpResult result;

  const Result<void> collected =
      collect_file_tree(harness.inputs(layout), make_options("img", Section::kCapacity), result);

  EXPECT_EQ(collected.error_if_failed(), nullptr);
  EXPECT_FALSE(result.capacity.has_value());
}

// TU-21-127
TEST(DumpCliTest, ParsesTheJournalOption) {
  const Result<ParsedCommand> parsed = parse_args({"--format=json", "--journal=/tmp/j"});
  const ParsedCommand* command = parsed.value_or_null();
  ASSERT_NE(command, nullptr);
  EXPECT_EQ(command->options.journal, std::optional<std::string>{"/tmp/j"});
  EXPECT_EQ(command->options.format, Format::kJson);
}

// TU-21-128
TEST(DumpCliTest, RejectsTheJournalOptionWithATarget) {
  const Result<ParsedCommand> parsed = parse_args({"--journal=/tmp/j", "/dev/sr0"});
  ASSERT_NE(parsed.error_if_failed(), nullptr);
  EXPECT_EQ(parsed.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-21-129
TEST(DumpCliTest, RejectsTheJournalOptionWithAnotherOption) {
  const Result<ParsedCommand> parsed = parse_args({"--journal=/tmp/j", "--section=tree"});
  ASSERT_NE(parsed.error_if_failed(), nullptr);
  EXPECT_EQ(parsed.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-21-130
TEST(DumpCliTest, RejectsAnEmptyJournalDirectory) {
  const Result<ParsedCommand> parsed = parse_args({"--journal="});
  ASSERT_NE(parsed.error_if_failed(), nullptr);
  EXPECT_EQ(parsed.error_if_failed()->code, ErrorCode::kInvalidOption);
}

// TU-21-131
TEST(DumpCliTest, ReportsAJournalWithoutOpeningTheDevice) {
  ImageDeviceOpener opener;
  DumpCli cli(opener);
  DumpOptions options;
  options.journal = "/nonexistent/00000000000000000000000000000000";

  const RunOutcome outcome = run_cli(cli, options);

  EXPECT_EQ(outcome.status, kExitFailure);
  EXPECT_TRUE(contains(outcome.err, "not a journal directory"));
}

// TU-21-132
TEST(DumpCliTest, UsageShowsTheJournalOption) {
  std::ostringstream out;
  DumpCli::write_usage(out);
  EXPECT_TRUE(contains(out.str(), "--journal=<dir>"));
}

}  // namespace
}  // namespace rurifs
