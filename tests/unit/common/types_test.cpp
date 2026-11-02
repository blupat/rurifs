#include "blurayfs/common/types.hpp"

#include <gtest/gtest.h>

#include <string>

namespace blurayfs {
namespace {

EntityId make_entity_id(const std::string& text) {
  EntityId id;
  std::size_t index = 0;
  for (const char character : text) {
    id.identifier.at(index) = static_cast<std::uint8_t>(character);
    ++index;
  }
  return id;
}

// TU-06-01
TEST(TypesTest, RecordedExtentIsNotHole) { EXPECT_FALSE(is_hole(ExtentKind::kRecorded)); }

// TU-06-02
TEST(TypesTest, UnrecordedAndUnallocatedExtentsAreHoles) {
  EXPECT_TRUE(is_hole(ExtentKind::kNotRecorded));
  EXPECT_TRUE(is_hole(ExtentKind::kNotAllocated));
}

// TU-06-03
TEST(TypesTest, BlockSizeConstantsMatchBluRayGeometry) {
  EXPECT_EQ(kLogicalBlockSize, 2048U);
  EXPECT_EQ(kEccBlockSize, 65536U);
  EXPECT_EQ(kLogicalBlocksPerEccBlock, 32U);
  EXPECT_EQ(kRootIno, 1U);
}

// TU-06-04
TEST(TypesTest, EntityIdIdentifierStringTrimsTrailingPadding) {
  const EntityId id = make_entity_id("*OSTA UDF Compliant");
  EXPECT_EQ(id.identifier_string(), "*OSTA UDF Compliant");
}

// TU-06-10
TEST(TypesTest, EntityIdIdentifierStringIsEmptyWhenAllPadding) {
  EntityId id;
  id.identifier.fill(0x20);
  EXPECT_EQ(id.identifier_string(), "");
}

// TU-06-05
TEST(TypesTest, EntityIdIdentifierStringEscapesControlCharacters) {
  EntityId id = make_entity_id("ab");
  id.identifier.at(2) = 0x01;
  id.identifier.at(3) = 0x7F;
  id.identifier.at(4) = 'z';
  EXPECT_EQ(id.identifier_string(), "ab\\x01\\x7fz");
}

// TU-06-06
TEST(TypesTest, ValueTypesAreZeroInitialised) {
  const LogicalBlockAddress address;
  EXPECT_EQ(address.logical_block_number, 0U);
  EXPECT_EQ(address.partition_reference_number, 0U);

  const PhysicalExtent extent;
  EXPECT_EQ(extent.start_lba, 0U);
  EXPECT_EQ(extent.block_count, 0U);

  const FileExtent file_extent;
  EXPECT_EQ(file_extent.file_offset, 0U);
  EXPECT_EQ(file_extent.length, 0U);
  EXPECT_EQ(file_extent.kind, ExtentKind::kRecorded);

  const Timestamp timestamp;
  EXPECT_EQ(timestamp.type_and_timezone, 0U);
  EXPECT_EQ(timestamp.year, 0);
  EXPECT_EQ(timestamp.month, 0U);
  EXPECT_EQ(timestamp.microseconds, 0U);

  const EntityId id;
  EXPECT_EQ(id.flags, 0U);
  EXPECT_EQ(id.identifier_string(), "");
}

// TU-06-07
TEST(TypesTest, ExtentKindNamesCoverEveryEnumerator) {
  EXPECT_EQ(to_string(ExtentKind::kRecorded), "recorded");
  EXPECT_EQ(to_string(ExtentKind::kNotRecorded), "not_recorded");
  EXPECT_EQ(to_string(ExtentKind::kNotAllocated), "not_allocated");
  // 列挙にない値。壊れたイメージから作られた値がそのまま渡っても、
  // 表示名を返すだけで済むことを確かめる。
  EXPECT_EQ(to_string(static_cast<ExtentKind>(0xFF)), "unknown");
}

// TU-06-08
TEST(TypesTest, FileKindNamesCoverEveryEnumerator) {
  EXPECT_EQ(to_string(FileKind::kDirectory), "directory");
  EXPECT_EQ(to_string(FileKind::kRegular), "regular");
  EXPECT_EQ(to_string(FileKind::kBlockDevice), "block_device");
  EXPECT_EQ(to_string(FileKind::kCharDevice), "char_device");
  EXPECT_EQ(to_string(FileKind::kFifo), "fifo");
  EXPECT_EQ(to_string(FileKind::kSocket), "socket");
  EXPECT_EQ(to_string(FileKind::kSymlink), "symlink");
  EXPECT_EQ(to_string(FileKind::kUnsupported), "unsupported");
  EXPECT_EQ(to_string(static_cast<FileKind>(0xFF)), "unknown");
}

// TU-06-09
TEST(TypesTest, ExtendedAttributeSpaceNamesCoverEveryEnumerator) {
  EXPECT_EQ(to_string(ExtendedAttributeSpace::kEmbedded), "embedded");
  EXPECT_EQ(to_string(ExtendedAttributeSpace::kIcb), "icb");
  EXPECT_EQ(to_string(static_cast<ExtendedAttributeSpace>(0xFF)), "unknown");
}

}  // namespace
}  // namespace blurayfs
