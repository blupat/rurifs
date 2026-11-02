#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "blurayfs/dump/dump_cli.hpp"
#include "blurayfs/dump/reporter.hpp"
#include "integration/dump/dump_fixture.hpp"
#include "support/image/image_builder.hpp"

namespace blurayfs {
namespace {

using test::contains;
using test::dump;
using test::DumpOutcome;
using test::TempImage;

constexpr std::uint32_t kDeviceMajor = 10;
constexpr std::uint32_t kDeviceMinor = 200;

// TI-19
TEST(DumpFormatIntegrationTest, ReportsThatTheImageIsNotAUdfVolume) {
  const TempImage image(image::ImageBuilder{}.without_vrs().build());

  const DumpOutcome outcome = dump(image, Section::kSummary, Format::kJson);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, R"("format_support":{"supported":false,)"));
  EXPECT_TRUE(contains(outcome.out, R"("reason":"not a UDF volume")"));
  EXPECT_TRUE(contains(outcome.out, "no ECMA-167 volume recognition sequence found"));
}

// TI-20
TEST(DumpFormatIntegrationTest, ReportsThatTheImageHasNoMetadataPartition) {
  const TempImage image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kPhysical).build());

  const DumpOutcome outcome = dump(image, Section::kSummary, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "no metadata partition map"));
}

// TI-21
TEST(DumpFormatIntegrationTest, PrintsNoTreeForAnUnsupportedImage) {
  const TempImage image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kPhysical).build());

  const DumpOutcome outcome = dump(image, Section::kTree, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_FALSE(contains(outcome.out, std::string(image::kRegularFileName)));
  EXPECT_TRUE(contains(outcome.out, "Format      : not supported (no metadata partition map)"));
}

// TI-22
TEST(DumpFormatIntegrationTest, ReportsThatAVirtualPartitionIsOutOfScope) {
  const TempImage image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kVirtual).build());

  const DumpOutcome outcome = dump(image, Section::kSummary, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "virtual partition map (write-once UDF)"));
  EXPECT_TRUE(contains(outcome.out, "kind=virtual"));
}

// TI-23
TEST(DumpFormatIntegrationTest, ReportsThatTheImageHasNoAnchor) {
  const TempImage image(image::ImageBuilder{}.without_avdp().build());

  const DumpOutcome outcome = dump(image, Section::kSummary, Format::kText);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, "no anchor volume descriptor pointer found"));
}

// TI-24
TEST(DumpFormatIntegrationTest, ReportsTheMediaWithoutALayerCount) {
  const TempImage image(image::ImageBuilder{}.build());

  const DumpOutcome outcome = dump(image, Section::kSummary, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_FALSE(contains(outcome.out, "layers="));
  EXPECT_TRUE(contains(outcome.out, "Disc status : finalized"));
}

// TI-25
TEST(DumpFormatIntegrationTest, WritesTheMediaWithoutALayerCountAsJson) {
  const TempImage image(image::ImageBuilder{}.build());

  const DumpOutcome outcome = dump(image, Section::kSummary, Format::kJson);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, R"("disc_status":"finalized","total_blocks":)"));
  EXPECT_FALSE(contains(outcome.out, R"("layers")"));
  EXPECT_TRUE(contains(outcome.out, R"("format_support":{"supported":true)"));
}

// TI-26
TEST(DumpFormatIntegrationTest, WritesADeviceFileWithASixDigitMode) {
  const TempImage image(
      image::ImageBuilder{}.with_character_device(kDeviceMajor, kDeviceMinor).build());

  const DumpOutcome outcome = dump(image, Section::kTree, Format::kJson);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, R"("kind":"char_device")"));
  EXPECT_TRUE(contains(outcome.out, R"("mode":"020000")"));
}

// TI-27
TEST(DumpFormatIntegrationTest, ReportsThatASparablePartitionIsOutOfScope) {
  const TempImage image(
      image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kSparable).build());

  const DumpOutcome outcome = dump(image, Section::kSummary, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "sparable partition map (sparing table)"));
  EXPECT_TRUE(contains(outcome.out, "kind=sparable"));
}

}  // namespace
}  // namespace blurayfs
