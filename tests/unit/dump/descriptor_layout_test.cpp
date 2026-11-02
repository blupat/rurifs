#include "blurayfs/dump/descriptor_layout.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/dump/reporter.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace blurayfs {
namespace {

constexpr std::size_t kBlockSize = 2048;

[[nodiscard]] std::vector<std::byte> block_of(const std::vector<std::byte>& image, Lba lba) {
  const auto begin = image.begin() + static_cast<std::ptrdiff_t>(lba * kBlockSize);
  return {begin, begin + static_cast<std::ptrdiff_t>(kBlockSize)};
}

[[nodiscard]] const AnnotatedField* find_field(const AnnotatedBlock& block, std::string_view name) {
  const auto found = std::ranges::find_if(
      block.fields, [name](const AnnotatedField& field) { return field.name == name; });
  return found == block.fields.end() ? nullptr : &*found;
}

// 要素を 1 つだけ返す descriptor（FID が続かないもの）を見るテストで使う。
[[nodiscard]] AnnotatedBlock annotate_one(std::span<const std::byte> block, Lba lba) {
  std::vector<AnnotatedBlock> annotated = annotate_block(block, lba);
  EXPECT_EQ(annotated.size(), 1U);
  return annotated.front();
}

// タグだけが正しいブロックを作る。CRC の対象は長さ 0 とし、CRC は 0 になる。
[[nodiscard]] std::vector<std::byte> tag_only_block(std::uint16_t tag_identifier, Lba lba) {
  std::vector<std::byte> block(kBlockSize, std::byte{0});
  block[0] = static_cast<std::byte>(tag_identifier & 0xFFU);
  block[1] = static_cast<std::byte>(tag_identifier >> 8U);
  block[2] = std::byte{3};
  for (std::size_t index = 0; index < 4; ++index) {
    block[12 + index] = static_cast<std::byte>((lba >> (8U * index)) & 0xFFU);
  }
  unsigned int sum = 0;
  for (std::size_t index = 0; index < 16; ++index) {
    sum += std::to_integer<unsigned int>(block[index]);
  }
  block[4] = static_cast<std::byte>(sum & 0xFFU);
  return block;
}

// TU-62-01
TEST(DescriptorLayoutTest, AnnotatesAnAnchorVolumeDescriptorPointer) {
  const std::vector<std::byte> image = image::ImageBuilder{}.build();

  const AnnotatedBlock block = annotate_one(block_of(image, 256), 256);

  EXPECT_EQ(block.descriptor, "AnchorVolumeDescriptorPointer");
  EXPECT_FALSE(block.problem.has_value());
  const AnnotatedField* tag = find_field(block, "Tag Identifier");
  ASSERT_NE(tag, nullptr);
  EXPECT_EQ(tag->offset, 0U);
  EXPECT_EQ(tag->length, 2U);
  EXPECT_EQ(tag->value, "2");
  const AnnotatedField* main = find_field(block, "Main Volume Descriptor Sequence Extent");
  ASSERT_NE(main, nullptr);
  EXPECT_EQ(main->offset, 16U);
  EXPECT_EQ(main->length, 8U);
  EXPECT_EQ(main->value, "length=32768 location=32");
  const AnnotatedField* checksum = find_field(block, "Tag Checksum");
  ASSERT_NE(checksum, nullptr);
  EXPECT_TRUE(checksum->value.value_or("").ends_with(" (ok)"));
  const AnnotatedField* crc = find_field(block, "Descriptor CRC");
  ASSERT_NE(crc, nullptr);
  EXPECT_TRUE(crc->value.value_or("").ends_with(" (ok)"));
}

// TU-62-02
TEST(DescriptorLayoutTest, AnnotatesTheFileAndDirectoryCountsOfAnIntegrityDescriptor) {
  const std::vector<std::byte> image = image::ImageBuilder{}.build();

  const AnnotatedBlock block = annotate_one(block_of(image, image::kLvidLba), image::kLvidLba);

  EXPECT_EQ(block.descriptor, "LogicalVolumeIntegrityDescriptor");
  const AnnotatedField* files = find_field(block, "Implementation Use: Number of Files");
  ASSERT_NE(files, nullptr);
  EXPECT_EQ(files->offset, 120U);
  EXPECT_EQ(files->value, "0");
  const AnnotatedField* directories =
      find_field(block, "Implementation Use: Number of Directories");
  ASSERT_NE(directories, nullptr);
  EXPECT_EQ(directories->offset, 124U);
  EXPECT_EQ(directories->value, "1");
}

// TU-62-03
TEST(DescriptorLayoutTest, LeavesABlockWithABadTagChecksumUninterpreted) {
  std::vector<std::byte> block = block_of(image::ImageBuilder{}.build(), 256);
  block[4] ^= std::byte{0xFF};

  const AnnotatedBlock annotated = annotate_one(block, 256);

  EXPECT_TRUE(annotated.descriptor.empty());
  EXPECT_TRUE(annotated.fields.empty());
  ASSERT_TRUE(annotated.problem.has_value());
  EXPECT_EQ(annotated.problem->code, ErrorCode::kBadTagChecksum);
}

// TU-62-04
TEST(DescriptorLayoutTest, ReportsAnAllZeroBlock) {
  const std::vector<std::byte> block(kBlockSize, std::byte{0});

  const AnnotatedBlock annotated = annotate_one(block, 300);

  EXPECT_TRUE(annotated.all_zero);
  EXPECT_TRUE(annotated.descriptor.empty());
  EXPECT_TRUE(annotated.fields.empty());
  EXPECT_FALSE(annotated.problem.has_value());
}

// TU-62-05
TEST(DescriptorLayoutTest, AnnotatesADescriptorWhoseCrcDoesNotMatch) {
  const std::vector<std::byte> image =
      image::ImageBuilder{}.corrupt_crc_at(image::kDefaultAnchorLba).build();

  const AnnotatedBlock block = annotate_one(block_of(image, 256), 256);

  EXPECT_EQ(block.descriptor, "AnchorVolumeDescriptorPointer");
  ASSERT_TRUE(block.problem.has_value());
  EXPECT_EQ(block.problem->code, ErrorCode::kBadTagCrc);
  const AnnotatedField* crc = find_field(block, "Descriptor CRC");
  ASSERT_NE(crc, nullptr);
  EXPECT_TRUE(crc->value.value_or("").ends_with(" (mismatch)"));
}

// TU-62-06
TEST(DescriptorLayoutTest, AnnotatesAFileEntryAndKeepsTheRestAsOneField) {
  std::vector<std::byte> block = image::build_file_entry({.tag_location = 40,
                                                          .file_type = 5,
                                                          .icb_flags = 3,
                                                          .information_length = 4,
                                                          .allocation_descriptors = {}});
  block.resize(kBlockSize, std::byte{0});

  const AnnotatedBlock annotated = annotate_one(block, 40);

  EXPECT_EQ(annotated.descriptor, "FileEntry");
  const AnnotatedField* file_type = find_field(annotated, "ICB Tag: File Type");
  ASSERT_NE(file_type, nullptr);
  EXPECT_EQ(file_type->value, "5");
  const AnnotatedField* length = find_field(annotated, "Information Length");
  ASSERT_NE(length, nullptr);
  EXPECT_EQ(length->value, "4");
  ASSERT_FALSE(annotated.fields.empty());
  EXPECT_EQ(annotated.fields.back().name, "(rest)");
  EXPECT_EQ(annotated.fields.back().offset + annotated.fields.back().length, kBlockSize);
}

// TU-62-07
TEST(DescriptorLayoutTest, LaysOutEveryDescriptorKindWithoutGapsOrOverlaps) {
  constexpr std::array<std::uint16_t, 20> kTags{1,   2,   3,   4,   5,   6,   7,   8,   9,   256,
                                                257, 258, 259, 260, 261, 262, 263, 264, 265, 266};
  for (const std::uint16_t tag : kTags) {
    const AnnotatedBlock annotated = annotate_one(tag_only_block(tag, 500), 500);

    EXPECT_FALSE(annotated.descriptor.empty()) << tag;
    std::size_t next = 0;
    for (const AnnotatedField& field : annotated.fields) {
      EXPECT_EQ(field.offset, next) << tag << ' ' << field.name;
      EXPECT_GT(field.length, 0U) << tag << ' ' << field.name;
      next = field.offset + field.length;
    }
    EXPECT_LE(next, kBlockSize) << tag;
  }
}

// TU-62-08
TEST(DescriptorLayoutTest, LeavesAnUnknownTagIdentifierUninterpreted) {
  const AnnotatedBlock annotated = annotate_one(tag_only_block(0x7FFF, 500), 500);

  EXPECT_TRUE(annotated.descriptor.empty());
  EXPECT_TRUE(annotated.fields.empty());
  ASSERT_TRUE(annotated.problem.has_value());
  EXPECT_EQ(annotated.problem->code, ErrorCode::kUnknownDescriptor);
}

void reseal_tag_checksum(std::vector<std::byte>& block) {
  unsigned int sum = 0;
  for (std::size_t index = 0; index < 16; ++index) {
    if (index != 4) {
      sum += std::to_integer<unsigned int>(block[index]);
    }
  }
  block[4] = static_cast<std::byte>(sum & 0xFFU);
}

// TU-62-09
TEST(DescriptorLayoutTest, ShowsACrcLengthBeyondTheBlock) {
  std::vector<std::byte> block = tag_only_block(2, 500);
  block[10] = std::byte{0xFF};
  block[11] = std::byte{0xFF};
  reseal_tag_checksum(block);

  const AnnotatedBlock annotated = annotate_one(block, 500);

  const AnnotatedField* crc = find_field(annotated, "Descriptor CRC");
  ASSERT_NE(crc, nullptr);
  EXPECT_TRUE(crc->value.value_or("").ends_with("(crc length exceeds the block)"));
}

// TU-62-10
TEST(DescriptorLayoutTest, ShowsADstringThatCannotBeDecoded) {
  std::vector<std::byte> block = tag_only_block(1, 500);
  block[24] = std::byte{0x55};
  block[55] = std::byte{1};

  const AnnotatedBlock annotated = annotate_one(block, 500);

  const AnnotatedField* identifier = find_field(annotated, "Volume Identifier");
  ASSERT_NE(identifier, nullptr);
  EXPECT_EQ(identifier->value, "(not a valid dstring)");
}

// TU-62-11
TEST(DescriptorLayoutTest, CutsTheFieldsAtTheEndOfAShortBlock) {
  std::vector<std::byte> block = block_of(image::ImageBuilder{}.build(), 256);
  block.resize(300);

  const AnnotatedBlock annotated = annotate_one(block, 256);

  EXPECT_EQ(find_field(annotated, "Reserved Volume Descriptor Sequence Extent"), nullptr);
  ASSERT_FALSE(annotated.fields.empty());
  const AnnotatedField& rest = annotated.fields.back();
  EXPECT_EQ(rest.name, "(rest)");
  EXPECT_EQ(rest.offset, 32U);
  EXPECT_EQ(rest.length, 268U);
}

// TU-62-12
TEST(DescriptorLayoutTest, LeavesNoRestWhenTheBlockEndsWithTheFixedPart) {
  std::vector<std::byte> block = block_of(image::ImageBuilder{}.build(), 256);
  block.resize(512);

  const AnnotatedBlock annotated = annotate_one(block, 256);

  ASSERT_FALSE(annotated.fields.empty());
  EXPECT_EQ(annotated.fields.back().name, "Reserved");
}

// TU-62-13
TEST(DescriptorLayoutTest, LeavesABlockShorterThanATagUninterpreted) {
  const std::vector<std::byte> block(8, std::byte{0x01});

  const AnnotatedBlock annotated = annotate_one(block, 500);

  EXPECT_TRUE(annotated.descriptor.empty());
  EXPECT_TRUE(annotated.fields.empty());
  ASSERT_TRUE(annotated.problem.has_value());
  EXPECT_EQ(annotated.problem->code, ErrorCode::kTruncatedDescriptor);
}

// TU-62-14
TEST(DescriptorLayoutTest, StopsAtTheEndOfAShortIntegrityDescriptor) {
  const std::vector<std::byte> whole = block_of(image::ImageBuilder{}.build(), image::kLvidLba);
  for (const std::size_t size : {std::size_t{40}, std::size_t{74}, std::size_t{76}}) {
    const std::span<const std::byte> block{whole.data(), size};

    const AnnotatedBlock annotated = annotate_one(block, image::kLvidLba);

    EXPECT_EQ(annotated.descriptor, "LogicalVolumeIntegrityDescriptor") << size;
    EXPECT_EQ(find_field(annotated, "Free Space Table"), nullptr) << size;
    const AnnotatedField& last = annotated.fields.back();
    EXPECT_LE(last.offset + last.length, size) << size;
  }
}

// TU-62-15
TEST(DescriptorLayoutTest, ChecksTheTagLocationOfAFileStructureDescriptorAgainstItsRecordedValue) {
  const std::vector<std::byte> image = image::ImageBuilder{}.build();

  const AnnotatedBlock block =
      annotate_one(block_of(image, image::kFileSetLba), image::kFileSetLba);

  EXPECT_EQ(block.descriptor, "FileSetDescriptor");
  EXPECT_FALSE(block.problem.has_value());
  const AnnotatedField* location = find_field(block, "Tag Location");
  ASSERT_NE(location, nullptr);
  EXPECT_EQ(location->value, "0");
}

// TU-62-16
TEST(DescriptorLayoutTest, InterpretsTimestampsAddressesAndIdentifiers) {
  const std::vector<std::byte> image = image::ImageBuilder{}.build();
  const AnnotatedBlock file_set =
      annotate_one(block_of(image, image::kFileSetLba), image::kFileSetLba);
  const Lba lvd_lba = image::ImageBuilder::main_vds_lba_of(3);
  const AnnotatedBlock volume = annotate_one(block_of(image, lvd_lba), lvd_lba);

  const AnnotatedField* recorded = find_field(file_set, "Recording Date and Time");
  ASSERT_NE(recorded, nullptr);
  EXPECT_EQ(recorded->value, "2026-08-29T12:00:00Z");
  const AnnotatedField* root = find_field(file_set, "Root Directory ICB");
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(root->value, "length=2048 lbn=1 partition=1");
  const AnnotatedField* name = find_field(file_set, "File Set Identifier");
  ASSERT_NE(name, nullptr);
  EXPECT_EQ(name->value, "\"BLURAYFS TEST FILE SET\"");
  EXPECT_EQ(volume.descriptor, "LogicalVolumeDescriptor");
  const AnnotatedField* domain = find_field(volume, "Domain Identifier");
  ASSERT_NE(domain, nullptr);
  EXPECT_EQ(domain->value, "\"*OSTA UDF Compliant\"");
}

// Tag Location 2 の FID を作る。
[[nodiscard]] std::vector<std::byte> file_identifier(
    std::string_view name, std::uint8_t characteristics,
    std::optional<std::vector<std::byte>> raw_identifier = std::nullopt) {
  return image::build_file_identifier({.tag_location = 2,
                                       .file_characteristics = characteristics,
                                       .icb_block = 1,
                                       .icb_partition = 0,
                                       .name = name,
                                       .length_of_implementation_use = 0,
                                       .corrupt_checksum = false,
                                       .raw_identifier = std::move(raw_identifier)});
}

// TU-62-17
TEST(DescriptorLayoutTest, AnnotatesEveryFileIdentifierOfADirectory) {
  const std::vector<std::byte> image = image::ImageBuilder{}.build();

  const std::vector<AnnotatedBlock> annotated =
      annotate_block(block_of(image, image::kRootContentLba), image::kRootContentLba);

  ASSERT_EQ(annotated.size(), 4U);
  EXPECT_EQ(annotated[0].offset, 0U);
  EXPECT_EQ(annotated[1].offset, 40U);
  EXPECT_EQ(annotated[2].offset, 88U);
  EXPECT_EQ(annotated[3].offset, 132U);
  for (const AnnotatedBlock& element : annotated) {
    EXPECT_EQ(element.descriptor, "FileIdentifierDescriptor");
    EXPECT_FALSE(element.problem.has_value());
  }
  const AnnotatedField* name = find_field(annotated[1], "File Identifier");
  ASSERT_NE(name, nullptr);
  EXPECT_EQ(name->offset, 40U + 38U);
  EXPECT_EQ(name->value, "\"FILE.TXT\"");
  EXPECT_EQ(find_field(annotated[0], "(rest)"), nullptr);
  EXPECT_EQ(find_field(annotated[1], "(rest)"), nullptr);
  EXPECT_EQ(find_field(annotated[2], "(rest)"), nullptr);
  EXPECT_NE(find_field(annotated[3], "(rest)"), nullptr);
}

// TU-62-18
TEST(DescriptorLayoutTest, StopsAtTheZerosAfterTheLastFileIdentifier) {
  std::vector<std::byte> block = file_identifier("", 0x08);
  block.resize(kBlockSize, std::byte{0});

  const std::vector<AnnotatedBlock> annotated = annotate_block(block, 82);

  ASSERT_EQ(annotated.size(), 1U);
  EXPECT_FALSE(annotated[0].problem.has_value());
}

// TU-62-19
TEST(DescriptorLayoutTest, StopsAtAFileIdentifierWhoseCrcDoesNotMatch) {
  std::vector<std::byte> block = file_identifier("", 0x08);
  block[20] ^= std::byte{0xFF};
  const std::vector<std::byte> second = file_identifier("FILE.TXT", 0);
  block.insert(block.end(), second.begin(), second.end());
  block.resize(kBlockSize, std::byte{0});

  const std::vector<AnnotatedBlock> annotated = annotate_block(block, 82);

  ASSERT_EQ(annotated.size(), 1U);
  ASSERT_TRUE(annotated[0].problem.has_value());
  EXPECT_EQ(annotated[0].problem->code, ErrorCode::kBadTagCrc);
}

// TU-62-20
TEST(DescriptorLayoutTest, StopsAtADescriptorOfAnotherKindAfterAFileIdentifier) {
  std::vector<std::byte> block = file_identifier("", 0x08);
  const std::vector<std::byte> entry = tag_only_block(261, 2);
  block.insert(block.end(), entry.begin(), entry.end());
  block.resize(kBlockSize);

  const std::vector<AnnotatedBlock> annotated = annotate_block(block, 82);

  ASSERT_EQ(annotated.size(), 1U);
  EXPECT_EQ(annotated[0].descriptor, "FileIdentifierDescriptor");
  EXPECT_FALSE(annotated[0].problem.has_value());
}

// TU-62-21
TEST(DescriptorLayoutTest, ShowsAFileIdentifierThatCannotBeDecoded) {
  std::vector<std::byte> block =
      file_identifier("", 0, std::vector<std::byte>{std::byte{9}, std::byte{'A'}});
  block.resize(kBlockSize, std::byte{0});

  const std::vector<AnnotatedBlock> annotated = annotate_block(block, 82);

  const AnnotatedField* name = find_field(annotated[0], "File Identifier");
  ASSERT_NE(name, nullptr);
  EXPECT_EQ(name->value, "(not a valid file identifier)");
}

// 日時 (12 バイト) を File Entry の Access Date and Time (位置 72) に書く。
void write_access_time(std::vector<std::byte>& block, std::uint16_t type_and_timezone,
                       std::uint8_t month) {
  const std::array<std::uint8_t, 12> stamp{static_cast<std::uint8_t>(type_and_timezone & 0xFFU),
                                           static_cast<std::uint8_t>(type_and_timezone >> 8U),
                                           0xEA,
                                           0x07,
                                           month,
                                           29,
                                           12,
                                           0,
                                           0,
                                           0,
                                           0,
                                           0};
  for (std::size_t index = 0; index < stamp.size(); ++index) {
    block[72 + index] = std::byte{stamp[index]};
  }
}

// TU-62-22
TEST(DescriptorLayoutTest, ConvertsATimestampToUtc) {
  std::vector<std::byte> block = tag_only_block(261, 40);
  write_access_time(block, (1U << 12U) | 540U, 8);

  const AnnotatedBlock annotated = annotate_one(block, 40);

  const AnnotatedField* access = find_field(annotated, "Access Date and Time");
  ASSERT_NE(access, nullptr);
  EXPECT_EQ(access->value, "2026-08-29T03:00:00Z");
}

// TU-62-23
TEST(DescriptorLayoutTest, LeavesAnInvalidTimestampWithoutAValue) {
  std::vector<std::byte> block = tag_only_block(261, 40);
  write_access_time(block, 1U << 12U, 13);

  const AnnotatedBlock annotated = annotate_one(block, 40);

  const AnnotatedField* access = find_field(annotated, "Access Date and Time");
  ASSERT_NE(access, nullptr);
  EXPECT_FALSE(access->value.has_value());
}

// TU-62-24
TEST(DescriptorLayoutTest, StopsAtAFileIdentifierCutByTheEndOfTheBlock) {
  std::vector<std::byte> block;
  while (block.size() < kBlockSize) {
    const std::vector<std::byte> entry = file_identifier("FILE.TXT", 0);
    block.insert(block.end(), entry.begin(), entry.end());
  }
  block.resize(kBlockSize);

  const std::vector<AnnotatedBlock> annotated = annotate_block(block, 82);

  ASSERT_EQ(annotated.size(), kBlockSize / 48);
  for (const AnnotatedBlock& element : annotated) {
    EXPECT_FALSE(element.problem.has_value());
  }
}

// TU-62-25
TEST(DescriptorLayoutTest, StopsAtASecondFileIdentifierWhoseCrcDoesNotMatch) {
  std::vector<std::byte> block = file_identifier("", 0x08);
  std::vector<std::byte> second = file_identifier("FILE.TXT", 0);
  second[20] ^= std::byte{0xFF};
  block.insert(block.end(), second.begin(), second.end());
  block.resize(kBlockSize, std::byte{0});

  const std::vector<AnnotatedBlock> annotated = annotate_block(block, 82);

  ASSERT_EQ(annotated.size(), 1U);
  EXPECT_FALSE(annotated[0].problem.has_value());
}

// TU-62-26
TEST(DescriptorLayoutTest, KeepsGoingAfterAFileIdentifierWhoseNameCannotBeDecoded) {
  std::vector<std::byte> block = file_identifier("", 0x08);
  const std::vector<std::byte> broken =
      file_identifier("", 0, std::vector<std::byte>{std::byte{7}, std::byte{'X'}});
  const std::vector<std::byte> last = file_identifier("DIR", 0x02);
  block.insert(block.end(), broken.begin(), broken.end());
  block.insert(block.end(), last.begin(), last.end());
  block.resize(kBlockSize, std::byte{0});

  const std::vector<AnnotatedBlock> annotated = annotate_block(block, 82);

  ASSERT_EQ(annotated.size(), 3U);
  EXPECT_FALSE(annotated[0].problem.has_value());
  EXPECT_TRUE(annotated[1].problem.has_value());
  const AnnotatedField* name = find_field(annotated[2], "File Identifier");
  ASSERT_NE(name, nullptr);
  EXPECT_EQ(name->value, "\"DIR\"");
}

// TU-62-27
TEST(DescriptorLayoutTest, StopsAtAFileIdentifierWhosePaddingRunsPastTheBlock) {
  std::vector<std::byte> block = file_identifier("", 0x08);
  const std::vector<std::byte> second = file_identifier("FILE.TXT", 0);
  block.insert(block.end(), second.begin(), second.begin() + 47);

  const std::vector<AnnotatedBlock> annotated = annotate_block(block, 82);

  ASSERT_EQ(annotated.size(), 1U);
}

}  // namespace
}  // namespace blurayfs
