#include "rurifs/udf/journal_key.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/descriptor_writer.hpp"
#include "rurifs/udf/xattr_space.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kImageBlocks = 64;
constexpr std::uint32_t kMetadataBlock = 10;
constexpr std::uint32_t kMirrorBlock = 20;

JournalKey key_of(std::uint8_t first) {
  JournalKey key{};
  for (std::size_t index = 0; index < key.size(); ++index) {
    key.at(index) = static_cast<std::byte>(first + index);
  }
  return key;
}

class FixedRandom final : public FileCalls {
 public:
  explicit FixedRandom(long filled) : filled_(filled) {}
  int open_file(const char* /*path*/, int /*flags*/, unsigned int /*mode*/) override { return -1; }
  int close_file(int /*fd*/) override { return -1; }
  long write_some(int /*fd*/, const void* /*data*/, std::size_t /*size*/) override { return -1; }
  long read_some(int /*fd*/, void* /*data*/, std::size_t /*size*/) override { return -1; }
  int data_sync(int /*fd*/) override { return -1; }
  int lock_file(int /*fd*/, int /*operation*/) override { return -1; }
  int make_directory(const char* /*path*/, unsigned int /*mode*/) override { return -1; }
  int change_mode(const char* /*path*/, unsigned int /*mode*/) override { return -1; }
  int status(const char* /*path*/, FileStatus* /*out*/) override { return -1; }
  int rename_path(const char* /*from*/, const char* /*to*/) override { return -1; }
  int link_path(const char* /*source*/, const char* /*target*/) override { return -1; }
  int remove_file(const char* /*path*/) override { return -1; }
  int remove_directory(const char* /*path*/) override { return -1; }
  void* open_directory(const char* /*path*/) override { return nullptr; }
  const char* next_entry(void* /*directory*/) override { return nullptr; }
  int close_directory(void* /*directory*/) override { return -1; }
  [[nodiscard]] unsigned int current_uid() const override { return 0; }
  long get_random(void* data, std::size_t size) override {
    std::memset(data, 0x5A, size);
    return filled_;
  }
  [[nodiscard]] int last_errno() const override { return 0; }

 private:
  long filled_;
};

// Extended Attributes 欄に `space` を持つ Extended File Entry を `block` に置いたイメージ
std::vector<std::byte> image_with(std::uint32_t block, const std::vector<std::byte>& space) {
  std::vector<std::byte> image(std::size_t{kImageBlocks} * kLogicalBlockSize);
  ExtendedFileEntry entry{DescriptorTag{.identifier = 0,
                                        .descriptor_version = 0,
                                        .serial_number = 0,
                                        .descriptor_crc = 0,
                                        .descriptor_crc_length = 0,
                                        .tag_location = block}};
  entry.icb_tag.file_type = 250;
  entry.extended_attributes = space;
  entry.length_of_extended_attributes = static_cast<std::uint32_t>(space.size());
  Result<std::vector<std::byte>> written = DescriptorWriter::write(entry);
  const std::vector<std::byte>* bytes = written.value_or_null();
  if (bytes != nullptr) {
    std::ranges::copy(*bytes,
                      image.begin() + static_cast<std::ptrdiff_t>(block) * kLogicalBlockSize);
  }
  return image;
}

Result<std::optional<JournalKey>> read_from(const std::vector<std::byte>& image, bool mirror) {
  ImageOpticalDevice device(image);
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("key");
  MetadataEntries entries;
  entries.file_block = kMetadataBlock;
  entries.mirror_block = kMirrorBlock;
  return read_journal_key(session, entries, mirror);
}

// TU-106-01
TEST(JournalKeyTest, MakesAKeyFromSixteenRandomBytes) {
  FixedRandom random(16);
  Result<JournalKey> made = make_journal_key(random);
  const JournalKey* key = made.value_or_null();
  ASSERT_NE(key, nullptr);
  EXPECT_EQ(key->front(), std::byte{0x5A});
}

// TU-106-02
TEST(JournalKeyTest, FailsWhenTheRandomBytesAreShort) {
  FixedRandom random(8);
  Result<JournalKey> made = make_journal_key(random);
  const Error* error = made.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kHostIo);
}

// TU-106-03
TEST(JournalKeyTest, FindsTheKeyInItsOwnSpace) {
  const JournalKey key = key_of(1);
  Result<std::optional<JournalKey>> found = find_journal_key(journal_key_space(key));
  const std::optional<JournalKey>* value = found.value_or_null();
  ASSERT_NE(value, nullptr);
  ASSERT_TRUE(value->has_value());
  EXPECT_EQ(**value, key);
}

// TU-106-04
TEST(JournalKeyTest, ReportsNoKeyInASpaceWithoutIt) {
  const std::array<XattrEntry, 1> entries{
      XattrEntry{.name = "user.a", .value = {std::byte{1}}, .read_only = false}};
  const ExtendedAttributeSpaces spaces = new_xattr_spaces(entries, 1024);
  Result<std::optional<JournalKey>> found = find_journal_key(spaces.embedded);
  const std::optional<JournalKey>* value = found.value_or_null();
  ASSERT_NE(value, nullptr);
  EXPECT_FALSE(value->has_value());
}

// TU-106-05
TEST(JournalKeyTest, RejectsAnUnknownVersion) {
  std::vector<std::byte> value(17, std::byte{0});
  value[0] = std::byte{2};
  const std::array<XattrEntry, 1> entries{
      XattrEntry{.name = "journal-key", .value = value, .read_only = false}};
  const ExtendedAttributeSpaces spaces = new_xattr_spaces(entries, 1024);
  Result<std::optional<JournalKey>> found = find_journal_key(spaces.embedded);
  const Error* error = found.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-106-06
TEST(JournalKeyTest, RejectsAValueOfTheWrongLength) {
  const std::array<XattrEntry, 1> entries{
      XattrEntry{.name = "journal-key", .value = {std::byte{1}}, .read_only = false}};
  const ExtendedAttributeSpaces spaces = new_xattr_spaces(entries, 1024);
  Result<std::optional<JournalKey>> found = find_journal_key(spaces.embedded);
  const Error* error = found.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-106-07
TEST(JournalKeyTest, ReplacesTheKeyInASpace) {
  Result<std::vector<std::byte>> replaced =
      with_journal_key(journal_key_space(key_of(1)), key_of(9));
  const std::vector<std::byte>* space = replaced.value_or_null();
  ASSERT_NE(space, nullptr);
  Result<std::optional<JournalKey>> found = find_journal_key(*space);
  const std::optional<JournalKey>* value = found.value_or_null();
  ASSERT_NE(value, nullptr);
  ASSERT_TRUE(value->has_value());
  EXPECT_EQ(**value, key_of(9));
}

// TU-106-08
TEST(JournalKeyTest, RefusesAKeyThatDoesNotFitTheFileEntry) {
  std::vector<std::byte> large(1700, std::byte{7});
  const std::array<XattrEntry, 1> entries{
      XattrEntry{.name = "user.large", .value = large, .read_only = false}};
  const ExtendedAttributeSpaces spaces = new_xattr_spaces(entries, 1832);
  Result<std::vector<std::byte>> replaced = with_journal_key(spaces.embedded, key_of(1));
  const Error* error = replaced.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kTooBig);
}

// TU-106-09
TEST(JournalKeyTest, ReadsTheKeyFromTheMetadataFileEntry) {
  const std::vector<std::byte> image = image_with(kMetadataBlock, journal_key_space(key_of(3)));
  Result<std::optional<JournalKey>> found = read_from(image, false);
  const std::optional<JournalKey>* value = found.value_or_null();
  ASSERT_NE(value, nullptr);
  ASSERT_TRUE(value->has_value());
  EXPECT_EQ(**value, key_of(3));
}

// TU-106-10
TEST(JournalKeyTest, ReadsTheKeyFromTheMirrorWhenItIsUsed) {
  const std::vector<std::byte> image = image_with(kMirrorBlock, journal_key_space(key_of(4)));
  Result<std::optional<JournalKey>> found = read_from(image, true);
  const std::optional<JournalKey>* value = found.value_or_null();
  ASSERT_NE(value, nullptr);
  ASSERT_TRUE(value->has_value());
  EXPECT_EQ(**value, key_of(4));
}

// TU-106-11
TEST(JournalKeyTest, FailsWhenTheEntryIsNotADescriptor) {
  const std::vector<std::byte> image(std::size_t{kImageBlocks} * kLogicalBlockSize);
  Result<std::optional<JournalKey>> found = read_from(image, false);
  EXPECT_NE(found.error_if_failed(), nullptr);
}

// TU-106-12
TEST(JournalKeyTest, FailsWhenTheBlockCannotBeRead) {
  const std::vector<std::byte> image(std::size_t{kImageBlocks} * kLogicalBlockSize);
  ImageOpticalDevice device(image);
  device.inject_read_error(kMetadataBlock, SenseData{3, 0x11, 0});
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DeviceSession session = lock.begin_session("key");
  MetadataEntries entries;
  entries.file_block = kMetadataBlock;
  Result<std::optional<JournalKey>> found = read_journal_key(session, entries, false);
  EXPECT_NE(found.error_if_failed(), nullptr);
}

// TU-106-14
TEST(JournalKeyTest, FailsWhenTheEntryIsNotAnExtendedFileEntry) {
  std::vector<std::byte> image(std::size_t{kImageBlocks} * kLogicalBlockSize);
  const std::vector<std::byte> terminator =
      DescriptorWriter::write(TerminatingDescriptor{DescriptorTag{.identifier = 0,
                                                                  .descriptor_version = 0,
                                                                  .serial_number = 0,
                                                                  .descriptor_crc = 0,
                                                                  .descriptor_crc_length = 0,
                                                                  .tag_location = kMetadataBlock}});
  std::ranges::copy(
      terminator, image.begin() + static_cast<std::ptrdiff_t>(kMetadataBlock) * kLogicalBlockSize);
  Result<std::optional<JournalKey>> found = read_from(image, false);
  const Error* error = found.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-106-13
TEST(JournalKeyTest, NamesTheKeyInLowercaseHex) {
  JournalKey key{};
  key.front() = std::byte{0xAB};
  key.back() = std::byte{0x01};
  EXPECT_EQ(journal_key_name(key), "ab000000000000000000000000000001");
}

// TU-106-15
TEST(JournalKeyTest, FailsToAddTheKeyToABrokenSpace) {
  const std::vector<std::byte> broken(8, std::byte{1});
  JournalKey key{};
  const Result<std::vector<std::byte>> added = with_journal_key(broken, key);
  EXPECT_NE(added.error_if_failed(), nullptr);
}

// TU-106-16
TEST(JournalKeyTest, FailsToFindTheKeyInABrokenSpace) {
  const std::vector<std::byte> broken(8, std::byte{1});
  const Result<std::optional<JournalKey>> found = find_journal_key(broken);
  const Error* error = found.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// Physical Partition（参照番号 0）と、`target` を指す Metadata Partition（参照番号 1）
VolumeLayout layout_with(PartitionRef target) {
  VolumeLayout layout;
  layout.partitions.resize(2);
  layout.partitions[0].reference_number = 0;
  layout.partitions[0].starting_location = 288;
  layout.partitions[1].reference_number = 1;
  MetadataPartitionMapPayload payload;
  payload.metadata_file_icb = LogicalBlockAddress{.logical_block_number = kMetadataBlock,
                                                  .partition_reference_number = target};
  payload.metadata_mirror_file_icb = LogicalBlockAddress{.logical_block_number = kMirrorBlock,
                                                         .partition_reference_number = target};
  layout.partitions[1].metadata_payload = payload;
  return layout;
}

// TU-106-17
TEST(JournalKeyTest, FindsTheEntriesOfTheMetadataFiles) {
  const std::optional<MetadataEntries> entries = metadata_entries_of(layout_with(0));

  ASSERT_TRUE(entries.has_value());
  EXPECT_EQ(entries->partition_start, 288U);
  EXPECT_EQ(entries->file_block, kMetadataBlock);
  EXPECT_EQ(entries->mirror_block, kMirrorBlock);
  EXPECT_EQ(entries->physical_reference, 0U);
  EXPECT_EQ(entries->metadata_reference, 1U);
}

// TU-106-18
TEST(JournalKeyTest, FindsNoEntriesWithoutAMetadataPartition) {
  EXPECT_FALSE(metadata_entries_of(VolumeLayout{}).has_value());
}

// TU-106-19
TEST(JournalKeyTest, FindsNoEntriesWithoutThePhysicalPartition) {
  EXPECT_FALSE(metadata_entries_of(layout_with(7)).has_value());
}

}  // namespace
}  // namespace rurifs
