#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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

[[nodiscard]] constexpr std::uint32_t partition_block_of(std::uint32_t lba) {
  return lba - image::kPartitionStartLba;
}

void place(std::vector<std::byte>& image, std::uint32_t lba, std::span<const std::byte> bytes) {
  const std::size_t offset = static_cast<std::size_t>(lba) * image::kLogicalBlockSize;
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    image[offset + index] = bytes[index];
  }
}

// 既定のイメージと同じ Metadata File / Mirror File の File Entry を、Tag Checksum だけ壊して作る。
[[nodiscard]] std::vector<std::byte> corrupt_metadata_file_entry(std::uint32_t icb_lba,
                                                                 std::uint32_t data_lba) {
  constexpr std::uint32_t kLength = image::kMetadataPartitionBlocks * image::kLogicalBlockSize;
  const std::vector<std::byte> allocation =
      image::encode_short_ad(kLength, 0, partition_block_of(data_lba));
  return image::build_file_entry({.tag_location = partition_block_of(icb_lba),
                                  .file_type = 5,
                                  .icb_flags = 0,
                                  .information_length = kLength,
                                  .allocation_descriptors = allocation,
                                  .corrupt_checksum = true});
}

[[nodiscard]] std::vector<std::byte> metadata_image(bool corrupt_metadata_file,
                                                    bool corrupt_mirror_file) {
  std::vector<std::byte> image = image::ImageBuilder{}.build();
  if (corrupt_metadata_file) {
    place(image, image::kMetadataFileIcbLba,
          corrupt_metadata_file_entry(image::kMetadataFileIcbLba, image::kMetadataDataLba));
  }
  if (corrupt_mirror_file) {
    place(image, image::kMetadataMirrorFileIcbLba,
          corrupt_metadata_file_entry(image::kMetadataMirrorFileIcbLba,
                                      image::kMetadataMirrorDataLba));
  }
  return image;
}

// TI-01
TEST(DumpTreeIntegrationTest, PrintsTheDirectoryTreeOfAnImageAsText) {
  const TempImage image(image::ImageBuilder{}.build());

  const DumpOutcome outcome = dump(image, Section::kTree, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(outcome.err.empty());
  // ルートと 2 件の子。枝の記号は木構造をそのまま表す。
  EXPECT_TRUE(outcome.out.starts_with("/ "));
  EXPECT_TRUE(contains(outcome.out, "├── " + std::string(image::kSubDirectoryName) + "/"));
  EXPECT_TRUE(contains(outcome.out, "└── " + std::string(image::kRegularFileName)));
  EXPECT_TRUE(contains(outcome.out, "2 files, 2 directories"));
  EXPECT_TRUE(contains(outcome.out, "0 files reference unrecorded areas"));
}

// TI-02
TEST(DumpTreeIntegrationTest, PrintsTheDirectoryTreeOfAnImageAsJson) {
  const TempImage image(image::ImageBuilder{}.build());

  const DumpOutcome outcome = dump(image, Section::kTree, Format::kJson);

  EXPECT_EQ(outcome.status, kExitSuccess);
  // ツリーの起点である File Set Descriptor も併せて出す。
  EXPECT_TRUE(contains(outcome.out, R"("file_set":{"location":{"partition":1,"block":0})"));
  EXPECT_TRUE(contains(outcome.out, R"("tree":{"name":"/","ino":1,"kind":"directory")"));
  EXPECT_TRUE(contains(outcome.out, R"("name":")" + std::string(image::kSubDirectoryName) +
                                        R"(","ino":4294967302,"kind":"directory")"));
  EXPECT_TRUE(contains(outcome.out, R"("name":")" + std::string(image::kRegularFileName) +
                                        R"(","ino":4294967301,"kind":"regular","size":5)"));
  EXPECT_TRUE(contains(outcome.out, R"("name":")" + std::string(image::kExternalFileName) +
                                        R"(","ino":4294967304,"kind":"regular","size":)" +
                                        std::to_string(image::kExternalFileContent.size())));
  EXPECT_TRUE(contains(outcome.out, R"("extent_count":1)"));
  // immediate allocation のファイルはエクステントを持たない。
  EXPECT_TRUE(contains(outcome.out, R"("extents":[],"extent_count":0)"));
}

// TI-03
TEST(DumpTreeIntegrationTest, ReportsThatNoTreeCouldBeReadWhenTheFileSetIsMissing) {
  const TempImage image(image::ImageBuilder{}.without_file_set().build());

  const DumpOutcome outcome = dump(image, Section::kTree, Format::kText);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, "No directory tree could be read."));
  EXPECT_TRUE(contains(outcome.out, "[Parse failures]"));
  EXPECT_TRUE(contains(outcome.out, "FileSetDescriptor"));
}

// TI-04
TEST(DumpTreeIntegrationTest, PrintsThePartitionMapsOfAnImage) {
  const TempImage image(image::ImageBuilder{}.build());

  const DumpOutcome outcome = dump(image, Section::kPartition, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "[Partition Maps]"));
  EXPECT_TRUE(contains(outcome.out, "physical"));
  // Partition Map だけを求めたので、ツリーは歩かない。
  EXPECT_FALSE(contains(outcome.out, "files, "));
}

// TI-05
TEST(DumpTreeIntegrationTest, PrintsTheFileSetDescriptorOfAnImage) {
  const TempImage image(image::ImageBuilder{}.build());

  const DumpOutcome outcome = dump(image, Section::kFileSet, Format::kJson);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, R"("file_set":{"location":{"partition":1,"block":0})"));
  EXPECT_TRUE(contains(outcome.out, R"("root_directory_icb":{"partition":1,"block":1})"));
  EXPECT_TRUE(contains(
      outcome.out, R"("file_set_identifier":")" + std::string(image::kFileSetIdentifier) + R"(")"));
  // ツリーを歩かない区間では鍵ごと出さない。
  EXPECT_FALSE(contains(outcome.out, R"("tree")"));
}

// TI-06
TEST(DumpTreeIntegrationTest, ResolvesAMetadataPartitionBeforeWalkingTheTree) {
  const TempImage image(metadata_image(false, false));

  const DumpOutcome outcome = dump(image, Section::kTree, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, std::string(image::kRegularFileName)));
  EXPECT_TRUE(contains(outcome.out, "2 files, 2 directories"));
}

// TI-07
TEST(DumpTreeIntegrationTest, PrintsTheContentsOfAMetadataPartitionMap) {
  const TempImage image(metadata_image(false, false));

  const DumpOutcome outcome = dump(image, Section::kPartition, Format::kText);

  EXPECT_EQ(outcome.status, kExitSuccess);
  EXPECT_TRUE(contains(outcome.out, "metadata"));
  EXPECT_TRUE(contains(outcome.out, "metadata file      ICB @ (0, 10)"));
  EXPECT_TRUE(contains(outcome.out, "metadata mirror    ICB @ (0, 11)"));
  // Metadata Bitmap File を持たないイメージでは行そのものを出さない。
  EXPECT_FALSE(contains(outcome.out, "metadata bitmap"));
  EXPECT_TRUE(contains(outcome.out, "duplicate flag=1"));
}

// TI-08
TEST(DumpTreeIntegrationTest, FallsBackToTheMirrorFileWhenTheMetadataFileIsUnreadable) {
  const TempImage image(metadata_image(true, false));

  const DumpOutcome outcome = dump(image, Section::kTree, Format::kText);

  // フォールバックは記録に残るため終了ステータスは 3 になるが、ツリーは読める。
  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, "2 files, 2 directories"));
  EXPECT_TRUE(contains(outcome.out, "[Parse failures]"));
}

// TI-09
TEST(DumpTreeIntegrationTest, StopsWhenNeitherTheMetadataFileNorTheMirrorFileCanBeRead) {
  const TempImage image(metadata_image(true, true));

  const DumpOutcome outcome = dump(image, Section::kTree, Format::kText);

  EXPECT_EQ(outcome.status, kExitParseFailures);
  EXPECT_TRUE(contains(outcome.out, "MetadataPartition"));
  EXPECT_TRUE(contains(outcome.out, "No directory tree could be read."));
}

// JSON 出力から `"<key>":<数値>` の数値を取り出す。見つからなければ nullopt。
std::optional<std::uint64_t> json_number(const std::string& json, std::string_view key) {
  const std::string pattern = "\"" + std::string(key) + "\":";
  const std::size_t at = json.find(pattern);
  if (at == std::string::npos) {
    return std::nullopt;
  }
  return std::stoull(json.substr(at + pattern.size()));
}

// TI-28
TEST(DumpTreeIntegrationTest, ReadsTheMetadataFileInBulkOnlyWhenWalkingTheTree) {
  const TempImage image(image::ImageBuilder{}.build());

  const DumpOutcome tree = dump(image, Section::kTree, Format::kJson);
  const DumpOutcome summary = dump(image, Section::kSummary, Format::kJson);

  ASSERT_EQ(tree.status, kExitSuccess) << tree.err;
  ASSERT_EQ(summary.status, kExitSuccess) << summary.err;
  EXPECT_EQ(json_number(tree.out, "metadata_extent_bytes"),
            std::uint64_t{image::kMetadataPartitionBlocks} * image::kLogicalBlockSize);
  EXPECT_EQ(json_number(summary.out, "metadata_extent_bytes"), std::uint64_t{0});
}

}  // namespace
}  // namespace blurayfs
