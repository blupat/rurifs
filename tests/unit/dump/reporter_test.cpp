#include "blurayfs/dump/reporter.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string_view>

#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/dump/text_reporter.hpp"

namespace blurayfs {
namespace {

// TU-21-30
TEST(ReporterTest, NamesEverySection) {
  EXPECT_EQ(to_string(Section::kVrs), "vrs");
  EXPECT_EQ(to_string(Section::kAnchor), "anchor");
  EXPECT_EQ(to_string(Section::kVds), "vds");
  EXPECT_EQ(to_string(Section::kPartition), "partition");
  EXPECT_EQ(to_string(Section::kFileSet), "fileset");
  EXPECT_EQ(to_string(Section::kTree), "tree");
  EXPECT_EQ(to_string(Section::kXattr), "xattr");
  EXPECT_EQ(to_string(Section::kSummary), "summary");
}

// TU-21-31
TEST(ReporterTest, NamesOutOfRangeValuesAsUnknown) {
  EXPECT_EQ(to_string(static_cast<Section>(0xFFU)), "unknown");
  EXPECT_EQ(to_string(static_cast<TargetKind>(0xFFU)), "unknown");
}

// TU-21-32
TEST(ReporterTest, ParsesEverySectionNameBackToItsValue) {
  for (const Section section : kAllSections) {
    EXPECT_EQ(parse_section(to_string(section)), section);
  }
}

// TU-21-33
TEST(ReporterTest, RejectsAnUnknownSectionName) {
  EXPECT_EQ(parse_section("bogus"), std::nullopt);
  EXPECT_EQ(parse_section(""), std::nullopt);
}

// TU-21-36
TEST(ReporterTest, NamesEveryTargetKind) {
  EXPECT_EQ(to_string(TargetKind::kImage), "image");
  EXPECT_EQ(to_string(TargetKind::kDevice), "device");
}

// TU-21-37
TEST(ReporterTest, ReportsWhichPartitionMapKindsAreMapped) {
  EXPECT_TRUE(is_mapped(PartitionMapKind::kPhysical));
  EXPECT_TRUE(is_mapped(PartitionMapKind::kMetadata));
  EXPECT_FALSE(is_mapped(PartitionMapKind::kSparable));
  EXPECT_FALSE(is_mapped(PartitionMapKind::kVirtual));
  EXPECT_FALSE(is_mapped(PartitionMapKind::kUnsupported));
}

// TU-21-38
TEST(ReporterTest, TreatsOutOfRangePartitionMapKindsAsUnmapped) {
  EXPECT_FALSE(is_mapped(static_cast<PartitionMapKind>(0xFFU)));
}

// TU-21-39
TEST(ReporterTest, ConvertsBytesToLowercaseHex) {
  const std::array<std::byte, 4> bytes{std::byte{0x00}, std::byte{0x0F}, std::byte{0xA0},
                                       std::byte{0xFF}};

  EXPECT_EQ(to_hex(bytes), "000fa0ff");
}

// TU-21-40
TEST(ReporterTest, ConvertsAnEmptyByteRangeToAnEmptyString) {
  EXPECT_EQ(to_hex(std::span<const std::byte>{}), "");
}

// TU-21-41
TEST(ReporterTest, PadsNumbersToTheRequestedHexWidth) { EXPECT_EQ(to_hex(0x1234U, 8), "00001234"); }

// TU-21-49
TEST(ReporterTest, DestroysAReporterThroughTheBasePointer) {
  // `DumpCli` は書式に応じた実装を `std::unique_ptr<Reporter>` で持つ。
  // 基底ポインタで破棄しても派生の解体子が走ることを確かめる。
  std::unique_ptr<Reporter> reporter = std::make_unique<TextReporter>(false);

  std::ostringstream out;
  reporter->render(DumpResult{.media = std::nullopt,
                              .layout = std::nullopt,
                              .recorded_range = std::nullopt,
                              .session = std::nullopt,
                              .file_set = std::nullopt,
                              .tree = std::nullopt,
                              .files_referencing_unrecorded = std::nullopt,
                              .format_support = std::nullopt,
                              .xattr = std::nullopt,
                              .target_kind = TargetKind::kImage,
                              .failures = ParseFailureLog{1},
                              .statistics = StatisticsView{},
                              .hexdump = {},
                              .annotated = std::nullopt},
                   DumpOptions{.target = "disc.img",
                               .section = Section::kSummary,
                               .format = Format::kText,
                               .hexdump = std::nullopt,
                               .path = std::nullopt,
                               .exclusive = true},
                   out);
  EXPECT_FALSE(out.str().empty());

  reporter.reset();
  EXPECT_EQ(reporter.get(), nullptr);
}

// 表示名は一意でなければ `parse_section()` が逆に引けない。
// TU-21-115
TEST(ReporterTest, GivesEverySectionADistinctName) {
  std::array<std::string_view, kAllSections.size()> names{};
  std::ranges::transform(kAllSections, names.begin(),
                         [](Section section) { return to_string(section); });
  std::ranges::sort(names);

  EXPECT_EQ(std::ranges::adjacent_find(names), names.end());
}

// TU-21-55
TEST(ReporterTest, WritesModeBitsInOctalWithLeadingZeros) {
  EXPECT_EQ(to_octal(0644U, 4), "0644");
  EXPECT_EQ(to_octal(0U, 4), "0000");
  EXPECT_EQ(to_octal(07777U, 4), "7777");
  // 桁が足りなければ上位から捨てる。種別ビットは `kind` が別に伝えている。
  EXPECT_EQ(to_octal(0100644U, 4), "0644");
}

// TU-21-67
TEST(ReporterTest, WritesModeBitsInOctalWithSixDigitsKeepingTheKindBits) {
  EXPECT_EQ(to_octal(0100644U, 6), "100644");
  EXPECT_EQ(to_octal(0040755U, 6), "040755");
}

// TU-21-56
TEST(ReporterTest, FormatsTimesAsIso8601InUtc) {
  const std::chrono::sys_days day{std::chrono::year{2024} / std::chrono::June / 1};
  const FileTime time =
      day + std::chrono::hours{10} + std::chrono::minutes{5} + std::chrono::seconds{9};

  EXPECT_EQ(format_iso8601(time), "2024-06-01T10:05:09Z");

  const std::chrono::sys_days before_epoch{std::chrono::year{1900} / std::chrono::January / 2};
  EXPECT_EQ(format_iso8601(FileTime{before_epoch}), "1900-01-02T00:00:00Z");
}

// TU-21-84
TEST(ReporterTest, PadsYearsBelowFourDigitsAndKeepsAFiveDigitYear) {
  const std::chrono::sys_days year_zero{std::chrono::year{0} / std::chrono::January / 1};
  const std::chrono::sys_days year_ten_thousand{std::chrono::year{10000} / std::chrono::January /
                                                1};

  EXPECT_EQ(format_iso8601(FileTime{year_zero}), "0000-01-01T00:00:00Z");
  EXPECT_EQ(format_iso8601(FileTime{year_ten_thousand}), "10000-01-01T00:00:00Z");
}

}  // namespace
}  // namespace blurayfs
