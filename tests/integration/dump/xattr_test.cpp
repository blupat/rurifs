#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "blurayfs/dump/dump_cli.hpp"
#include "blurayfs/dump/reporter.hpp"
#include "integration/dump/dump_fixture.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace blurayfs {
namespace {

using test::contains;
using test::dump;
using test::DumpOutcome;
using test::TempImage;

[[nodiscard]] std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

[[nodiscard]] std::vector<std::byte> image_with_xattr(std::span<const std::byte> attributes) {
  return image::ImageBuilder{}
      .with_regular_file_extended_attributes(
          std::vector<std::byte>(attributes.begin(), attributes.end()))
      .build();
}

[[nodiscard]] std::vector<std::byte> image_with_user_foo() {
  const std::vector<std::byte> value = to_bytes("bar");
  return image_with_xattr(image::encode_blurayfs_xattr_attribute("user.foo", value));
}

[[nodiscard]] std::string regular_file_path() { return "/" + std::string(image::kRegularFileName); }

// TI-10
TEST(DumpXattrIntegrationTest, PrintsTheExtendedAttributesOfAnImageAsText) {
  const TempImage image(image_with_user_foo());

  const DumpOutcome outcome = dump(image, Section::kXattr, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(outcome.err.empty());
  EXPECT_TRUE(contains(outcome.out, "[Extended Attributes]"));
  EXPECT_TRUE(contains(outcome.out, regular_file_path()));
  // 媒体上の姿とマッピング後の姿を両方出す (論点 2)。
  EXPECT_TRUE(contains(outcome.out, R"(id="*blurayfs Linux XATTR")"));
  EXPECT_TRUE(contains(outcome.out, "user.foo"));
  EXPECT_TRUE(contains(outcome.out, "1 of 4 files carry extended attributes"));
}

// TI-11
TEST(DumpXattrIntegrationTest, PrintsTheExtendedAttributesOfAnImageAsJson) {
  const TempImage image(image_with_user_foo());

  const DumpOutcome outcome = dump(image, Section::kXattr, Format::kJson);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, R"("xattr":{"scanned_files":4,"targets":[)"));
  EXPECT_TRUE(
      contains(outcome.out, R"("path":"/)" + std::string(image::kRegularFileName) + R"(")"));
  EXPECT_TRUE(contains(outcome.out, R"("identifier":"*blurayfs Linux XATTR")"));
  // 値は解釈せず 16 進で出す。"bar" = 62 61 72。
  EXPECT_TRUE(contains(outcome.out, R"("name":"user.foo","value_length":3,"value_hex":"626172")"));
}

// TI-12
TEST(DumpXattrIntegrationTest, LimitsTheTargetsToTheRequestedPath) {
  const TempImage image(image_with_user_foo());

  const DumpOutcome outcome = dump(image, Section::kXattr, Format::kJson, regular_file_path());

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, R"("xattr":{"scanned_files":1,"targets":[)"));
  EXPECT_TRUE(contains(outcome.out, R"("name":"user.foo")"));
  // 対象は 1 件だけである。他のノードは走査していても出さない。
  EXPECT_TRUE(contains(outcome.out, R"("targets":[{)"));
  EXPECT_FALSE(contains(outcome.out, std::string(image::kSubDirectoryName)));
}

// TI-13
TEST(DumpXattrIntegrationTest, PrintsATargetWithoutAttributesWhenThePathHasNone) {
  const TempImage image(image_with_user_foo());

  const DumpOutcome outcome =
      dump(image, Section::kXattr, Format::kText, "/" + std::string(image::kSubDirectoryName));

  // 指定した対象に何も無かったことを、綴り誤りと区別できる形で出す。
  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, std::string(image::kSubDirectoryName)));
  EXPECT_TRUE(contains(outcome.out, "raw (0):"));
  EXPECT_TRUE(contains(outcome.out, "mapped (0):"));
}

// TI-14
TEST(DumpXattrIntegrationTest, ReportsThatTheRequestedPathIsNotOnTheMedium) {
  const TempImage image(image_with_user_foo());

  const DumpOutcome outcome = dump(image, Section::kXattr, Format::kText, "/NOPE");

  EXPECT_EQ(outcome.status, kExitFailure);
  EXPECT_TRUE(outcome.out.empty());
  EXPECT_TRUE(contains(outcome.err, "no such path on the medium: /NOPE"));
}

// TI-15
TEST(DumpXattrIntegrationTest, ListsOnlyTheFilesThatCarryExtendedAttributes) {
  const TempImage image(image_with_user_foo());

  const DumpOutcome outcome = dump(image, Section::kXattr, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, regular_file_path()));
  // Extended Attribute を持たない `DIR` は対象に現れない。走査した数だけを数える。
  EXPECT_FALSE(contains(outcome.out, "/" + std::string(image::kSubDirectoryName)));
  EXPECT_TRUE(contains(outcome.out, "1 of 4 files carry extended attributes"));
}

// TI-16
TEST(DumpXattrIntegrationTest, ReportsThatNoFileCarriesExtendedAttributes) {
  const TempImage image(image::ImageBuilder{}.build());

  const DumpOutcome outcome = dump(image, Section::kXattr, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "0 of 4 files carry extended attributes"));
}

// TI-17
TEST(DumpXattrIntegrationTest, RecordsAFailureWhenAnAttributeLengthIsBroken) {
  // Attribute Length を 0 にすると、そこから先へ進めない。
  std::vector<std::byte> attribute =
      image::encode_blurayfs_xattr_attribute("user.foo", to_bytes("bar"));
  attribute[8] = std::byte{0};
  attribute[9] = std::byte{0};
  attribute[10] = std::byte{0};
  attribute[11] = std::byte{0};
  const TempImage image(image_with_xattr(attribute));

  const DumpOutcome outcome = dump(image, Section::kXattr, Format::kText);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, "[Parse failures]"));
  EXPECT_TRUE(contains(outcome.out, "ExtendedAttribute"));
}

// TI-18
TEST(DumpXattrIntegrationTest, LimitsTheTreeToTheRequestedSubtree) {
  const TempImage image(image_with_user_foo());

  const DumpOutcome outcome =
      dump(image, Section::kTree, Format::kText, "/" + std::string(image::kSubDirectoryName));

  EXPECT_EQ(outcome.status, kExitSuccess);
  // 部分木の根は指定したディレクトリになる。ルートの兄弟は出さない。
  EXPECT_TRUE(outcome.out.starts_with("/" + std::string(image::kSubDirectoryName) + "/"));
  EXPECT_FALSE(contains(outcome.out, std::string(image::kRegularFileName)));
}

}  // namespace
}  // namespace blurayfs
