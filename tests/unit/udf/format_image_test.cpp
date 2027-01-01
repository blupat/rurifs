#include "rurifs/udf/format_image.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/descriptor_writer.hpp"
#include "rurifs/udf/disc_layout.hpp"
#include "rurifs/udf/journal_key.hpp"
#include "rurifs/udf/osta_compressed_unicode.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kDiscBlocks = 550240;
constexpr Lba kMetadataStart = 25600;

FormatIdentity sample_identity() {
  FormatIdentity identity;
  identity.recording_time = Timestamp{.type_and_timezone = 0x1000,
                                      .year = 2026,
                                      .month = 11,
                                      .day = 7,
                                      .hour = 12,
                                      .minute = 34,
                                      .second = 56,
                                      .centiseconds = 0,
                                      .hundreds_of_microseconds = 0,
                                      .microseconds = 0};
  identity.volume_set_time = 0x12345678;
  identity.random.fill(std::byte{0xAB});
  identity.journal_key.fill(std::byte{0xCD});
  return identity;
}

std::vector<FormatRegion> regions_of(MediaType media, std::uint64_t total_blocks = kDiscBlocks) {
  const Result<DiscLayout> layout = compute_disc_layout(media, total_blocks);
  const Result<std::vector<FormatRegion>> regions =
      build_format_regions(*layout.value_or_null(), sample_identity());
  return *regions.value_or_null();
}

std::span<const std::byte> bytes_at(const std::vector<FormatRegion>& regions, Lba lba) {
  const auto region = std::ranges::find_if(regions, [lba](const FormatRegion& candidate) {
    return lba >= candidate.start &&
           lba < candidate.start + (candidate.data.size() / kLogicalBlockSize);
  });
  if (region == regions.end()) {
    ADD_FAILURE() << "no region holds LBA " << lba;
    return {};
  }
  return std::span<const std::byte>{region->data}.subspan((lba - region->start) *
                                                          kLogicalBlockSize);
}

template <typename T>
std::unique_ptr<T> descriptor_at(const std::vector<FormatRegion>& regions, Lba lba,
                                 std::uint32_t tag_location) {
  Result<std::unique_ptr<Descriptor>> parsed =
      DescriptorFactory::parse(bytes_at(regions, lba), tag_location);
  std::unique_ptr<Descriptor>* descriptor = parsed.value_or_null();
  if (descriptor == nullptr) {
    ADD_FAILURE() << parsed.error_if_failed()->detail;
    return nullptr;
  }
  if (dynamic_cast<T*>(descriptor->get()) == nullptr) {
    ADD_FAILURE() << "unexpected descriptor type";
    return nullptr;
  }
  return std::unique_ptr<T>{static_cast<T*>(descriptor->release())};
}

void expect_extent(const ExtentAd& extent, Lba first, Lba end) {
  EXPECT_EQ(extent.location, first);
  EXPECT_EQ(extent.length, (end - first) * kLogicalBlockSize);
}

std::vector<Lba> starts_of(const std::vector<FormatRegion>& regions) {
  std::vector<Lba> starts;
  starts.reserve(regions.size());
  for (const FormatRegion& region : regions) {
    starts.push_back(region.start);
  }
  return starts;
}

// TU-73-01
TEST(FormatImageTest, BuildsAVolumeSetIdentifierFromTheTimeTheTagAndTheRandomBytes) {
  // Given
  const FormatIdentity identity = sample_identity();

  // When
  const std::vector<std::byte> field =
      make_volume_set_identifier(identity.volume_set_time, identity.random);

  // Then
  ASSERT_EQ(field.size(), 128U);
  const Result<std::string> text = OstaCompressedUnicode::decode_dstring(field);
  ASSERT_NE(text.value_or_null(), nullptr);
  EXPECT_EQ(*text.value_or_null(),
            "12345678abababab"
            "rurifs"
            "abababababababababababababababab");
}

// TU-73-02
TEST(FormatImageTest, MakesADifferentRandomValueEachTime) {
  // When
  const Result<FormatIdentity> first = make_format_identity();
  const Result<FormatIdentity> second = make_format_identity();

  // Then
  ASSERT_NE(first.value_or_null(), nullptr);
  ASSERT_NE(second.value_or_null(), nullptr);
  EXPECT_NE(first.value_or_null()->random, second.value_or_null()->random);
}

// TU-73-03
TEST(FormatImageTest, RecordsTheCurrentTimeInUtc) {
  // When
  const Result<FormatIdentity> result = make_format_identity();

  // Then
  const FormatIdentity* identity = result.value_or_null();
  ASSERT_NE(identity, nullptr);
  EXPECT_EQ(identity->recording_time.type_and_timezone, 0x1000U);
  EXPECT_GE(identity->recording_time.year, 2026);
  EXPECT_GE(identity->recording_time.month, 1U);
  EXPECT_LE(identity->recording_time.month, 12U);
}

// TU-73-04
TEST(FormatImageTest, OrdersTheRegionsOfABdRWithTheMetadataLast) {
  // When
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // Then
  EXPECT_EQ(starts_of(regions), (std::vector<Lba>{kDiscBlocks - 288, 0, kMetadataStart}));
  EXPECT_FALSE(regions[0].sync_after);
  EXPECT_TRUE(regions[1].sync_after);
  EXPECT_TRUE(regions[2].sync_after);
}

// TU-73-05
TEST(FormatImageTest, OrdersTheRegionsOfABdReWithTheVolumeRecognitionLast) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdRe, kDiscBlocks);
  const std::uint32_t mirror = layout.value_or_null()->metadata_mirror_block;

  // When
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // Then
  EXPECT_EQ(starts_of(regions), (std::vector<Lba>{0, 288, 288 + 64, 288 + 96, kMetadataStart,
                                                  288 + mirror, kDiscBlocks - 288, 32, 0}));
  EXPECT_TRUE(regions.front().sync_after);
  EXPECT_TRUE(regions.back().sync_after);
}

// TU-73-06
TEST(FormatImageTest, RecordsTheImplementationIdentifier) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto primary = descriptor_at<PrimaryVolumeDescriptor>(regions, 32, 32);

  // Then
  ASSERT_NE(primary, nullptr);
  EXPECT_EQ(primary->implementation_id.identifier_string(), "*rurifs");
  EXPECT_EQ(primary->implementation_id.suffix[0], 4U);
  EXPECT_EQ(primary->implementation_id.suffix[1], 5U);
}

// TU-73-07
TEST(FormatImageTest, PointsThePartitionHeaderOfABdReAtTheSpaceBitmap) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto partition = descriptor_at<PartitionDescriptor>(regions, 33, 33);

  // Then
  ASSERT_NE(partition, nullptr);
  EXPECT_EQ(partition->access_type, 4U);
  const std::uint32_t bitmap_bytes = 24 + ((kDiscBlocks - 576) / 8);
  EXPECT_EQ(partition->partition_contents_use[8], bitmap_bytes & 0xFFU);
  EXPECT_EQ(partition->partition_contents_use[9], (bitmap_bytes >> 8U) & 0xFFU);
  EXPECT_EQ(partition->partition_contents_use[10], bitmap_bytes >> 16U);
}

// TU-73-08
TEST(FormatImageTest, MarksTheSpaceBitmapOfABdRe) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdRe, kDiscBlocks);
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto bitmap = descriptor_at<SpaceBitmapDescriptor>(regions, 288, 0);

  // Then
  ASSERT_NE(bitmap, nullptr);
  const DiscLayout& planned = *layout.value_or_null();
  const std::size_t first_free = (planned.metadata_extent_block + 512) / 8;
  EXPECT_EQ(bitmap->number_of_bits, planned.partition_blocks);
  EXPECT_EQ(bitmap->bitmap.front(), std::byte{0});
  EXPECT_EQ(bitmap->bitmap[first_free - 1], std::byte{0});
  EXPECT_EQ(bitmap->bitmap[first_free], std::byte{0xFF});
  EXPECT_EQ(bitmap->bitmap[bitmap->bitmap.size() - 5], std::byte{0xFF});
  EXPECT_EQ(bitmap->bitmap[bitmap->bitmap.size() - 4], std::byte{0});
}

// TU-73-09
TEST(FormatImageTest, MarksTheFileSetAndRootInTheMetadataBitmap) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto bitmap = descriptor_at<SpaceBitmapDescriptor>(regions, 288 + 96, 96);

  // Then
  ASSERT_NE(bitmap, nullptr);
  EXPECT_EQ(bitmap->number_of_bits, 512U);
  EXPECT_EQ(bitmap->bitmap.front(), std::byte{0xFC});
  EXPECT_EQ(bitmap->bitmap.back(), std::byte{0xFF});
}

// TU-73-10
TEST(FormatImageTest, GivesABdRNoUnallocatedSpaceExtents) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto space = descriptor_at<UnallocatedSpaceDescriptor>(regions, 35, 35);

  // Then
  ASSERT_NE(space, nullptr);
  EXPECT_TRUE(space->allocation_descriptors.empty());
}

// TU-73-11
TEST(FormatImageTest, RegistersTheSpaceOutsideThePartitionOfABdRe) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto space = descriptor_at<UnallocatedSpaceDescriptor>(regions, 35, 35);

  // Then
  ASSERT_NE(space, nullptr);
  ASSERT_EQ(space->allocation_descriptors.size(), 7U);
  expect_extent(space->allocation_descriptors[0], 19, 32);
  expect_extent(space->allocation_descriptors[1], 48, 64);
  expect_extent(space->allocation_descriptors[2], 68, 256);
  expect_extent(space->allocation_descriptors[3], 257, 288);
  expect_extent(space->allocation_descriptors[4], kDiscBlocks - 288, kDiscBlocks - 257);
  expect_extent(space->allocation_descriptors[5], kDiscBlocks - 256, kDiscBlocks - 32);
  expect_extent(space->allocation_descriptors[6], kDiscBlocks - 16, kDiscBlocks - 1);
}

// TU-73-12
TEST(FormatImageTest, RejectsASpaceBitmapBeyondTheSupportedMaximum) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdRe, 70000000);

  // When
  const Result<std::vector<FormatRegion>> regions =
      build_format_regions(*layout.value_or_null(), sample_identity());

  // Then
  const Error* error = regions.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-73-13
TEST(FormatImageTest, RecordsAnUnknownFreeSpaceOnABdR) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto integrity = descriptor_at<LogicalVolumeIntegrityDescriptor>(regions, 64, 64);

  // Then
  ASSERT_NE(integrity, nullptr);
  EXPECT_EQ(integrity->integrity_type, LogicalVolumeIntegrityDescriptor::kIntegrityTypeClose);
  EXPECT_EQ(integrity->free_space_table, (std::vector<std::uint32_t>{0xFFFFFFFFU, 0xFFFFFFFFU}));
}

// TU-73-14
TEST(FormatImageTest, ReportsTheUnmarkedBlocksAsFreeOnABdRe) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto integrity = descriptor_at<LogicalVolumeIntegrityDescriptor>(regions, 64, 64);

  // Then
  ASSERT_NE(integrity, nullptr);
  EXPECT_EQ(integrity->free_space_table,
            (std::vector<std::uint32_t>{kDiscBlocks - 576 - 25312 - 512 - 32, 510}));
  EXPECT_EQ(integrity->directory_count, 1U);
}

// TU-73-15
TEST(FormatImageTest, PointsTheMirrorOfABdRAtTheMetadataExtent) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdR, kDiscBlocks);
  const DiscLayout& planned = *layout.value_or_null();
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto entry = descriptor_at<ExtendedFileEntry>(
      regions, kPartitionStart + planned.metadata_mirror_block, planned.metadata_mirror_block);

  // Then
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->icb_tag.file_type, 251U);
  EXPECT_EQ(entry->allocation_descriptors_or_embedded_data,
            DescriptorWriter::write_short_ad(32 * 2048, planned.metadata_extent_block));
}

// TU-73-16
TEST(FormatImageTest, PointsTheMirrorOfABdReAtTheMetadataExtent) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdRe, kDiscBlocks);
  const DiscLayout& planned = *layout.value_or_null();
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto entry = descriptor_at<ExtendedFileEntry>(
      regions, kPartitionStart + planned.metadata_mirror_block, planned.metadata_mirror_block);

  // Then
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->icb_tag.file_type, 251U);
  EXPECT_EQ(entry->allocation_descriptors_or_embedded_data,
            DescriptorWriter::write_short_ad(512 * 2048, planned.metadata_extent_block));
}

// TU-73-17
TEST(FormatImageTest, PointsTheMetadataBitmapFileAtTheSpaceBitmapDescriptor) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdRe, kDiscBlocks);
  const DiscLayout& planned = *layout.value_or_null();
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto entry = descriptor_at<ExtendedFileEntry>(
      regions, kPartitionStart + planned.metadata_bitmap_block, planned.metadata_bitmap_block);

  // Then
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->icb_tag.file_type, 252U);
  EXPECT_EQ(entry->information_length, 88U);
  EXPECT_EQ(entry->allocation_descriptors_or_embedded_data,
            DescriptorWriter::write_short_ad(88, planned.metadata_bitmap_sbd_block));
}

// TU-73-18
TEST(FormatImageTest, FailsWhenTheRandomSourceDoesNotExist) {
  // When
  const Result<FormatIdentity> result = make_format_identity("/nonexistent/rurifs-random");

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-73-19
TEST(FormatImageTest, FailsWhenTheRandomSourceIsTooShort) {
  // Given
  const std::filesystem::path source = std::filesystem::temp_directory_path() /
                                       ("format_image_random_" + std::to_string(::getpid()));
  {
    std::ofstream stream(source, std::ios::binary);
    stream << "short";
  }

  // When
  const Result<FormatIdentity> result = make_format_identity(source);

  // Then
  std::filesystem::remove(source);
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-73-20
TEST(FormatImageTest, RecordsTheRevisionsOfABdR) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto integrity = descriptor_at<LogicalVolumeIntegrityDescriptor>(regions, 64, 64);

  // Then
  ASSERT_NE(integrity, nullptr);
  EXPECT_EQ(integrity->minimum_read_revision, 0x0250U);
  EXPECT_EQ(integrity->minimum_write_revision, 0x0260U);
  EXPECT_EQ(integrity->maximum_write_revision, 0x0260U);
}

// TU-73-21
TEST(FormatImageTest, GivesTheMetadataSystemFilesNoLinks) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdRe, kDiscBlocks);
  const DiscLayout& planned = *layout.value_or_null();
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto file = descriptor_at<ExtendedFileEntry>(
      regions, kPartitionStart + planned.metadata_file_block, planned.metadata_file_block);
  const auto mirror = descriptor_at<ExtendedFileEntry>(
      regions, kPartitionStart + planned.metadata_mirror_block, planned.metadata_mirror_block);
  const auto bitmap = descriptor_at<ExtendedFileEntry>(
      regions, kPartitionStart + planned.metadata_bitmap_block, planned.metadata_bitmap_block);

  // Then
  ASSERT_NE(file, nullptr);
  ASSERT_NE(mirror, nullptr);
  ASSERT_NE(bitmap, nullptr);
  EXPECT_EQ(file->file_link_count, 0U);
  EXPECT_EQ(mirror->file_link_count, 0U);
  EXPECT_EQ(bitmap->file_link_count, 0U);
}

// TU-73-22
TEST(FormatImageTest, GivesTheRootOneLink) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdR, kDiscBlocks);
  const std::uint32_t extent = layout.value_or_null()->metadata_extent_block;
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto root = descriptor_at<ExtendedFileEntry>(regions, kPartitionStart + extent + 1, 1);

  // Then
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(root->file_link_count, 1U);
}

// TU-73-23
TEST(FormatImageTest, MakesTheLogicalVolumeIdentifierFromTheTime) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdR, kDiscBlocks);
  const std::uint32_t extent = layout.value_or_null()->metadata_extent_block;
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto volume = descriptor_at<LogicalVolumeDescriptor>(regions, 34, 34);
  const auto file_set = descriptor_at<FileSetDescriptor>(regions, kPartitionStart + extent, 0);

  // Then
  ASSERT_NE(volume, nullptr);
  ASSERT_NE(file_set, nullptr);
  EXPECT_EQ(volume->logical_volume_identifier, "RURIFS_12345678");
  EXPECT_EQ(file_set->logical_volume_identifier, "RURIFS_12345678");
}

// TU-73-24
TEST(FormatImageTest, RecordsATagSerialNumberOfZero) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto anchor = descriptor_at<AnchorVolumeDescriptorPointer>(regions, 256, 256);

  // Then
  ASSERT_NE(anchor, nullptr);
  EXPECT_EQ(anchor->tag().serial_number, 0U);
}

// TU-73-25
TEST(FormatImageTest, RecordsTheLogicalVolumeIdentifierInTheImplementationUseDescriptor) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto use = descriptor_at<ImplementationUseVolumeDescriptor>(regions, 36, 36);

  // Then
  ASSERT_NE(use, nullptr);
  EXPECT_EQ(use->logical_volume_identifier, "RURIFS_12345678");
}

// TU-73-26
TEST(FormatImageTest, RecordsTheRevisionsOfABdRe) {
  // Given
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  // When
  const auto integrity = descriptor_at<LogicalVolumeIntegrityDescriptor>(regions, 64, 64);

  // Then
  ASSERT_NE(integrity, nullptr);
  EXPECT_EQ(integrity->minimum_read_revision, 0x0250U);
  EXPECT_EQ(integrity->minimum_write_revision, 0x0250U);
  EXPECT_EQ(integrity->maximum_write_revision, 0x0250U);
}

// TU-73-27
TEST(FormatImageTest, RecordsTheJournalKeyInTheMetadataFileAndTheMirror) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdRe, kDiscBlocks);
  const DiscLayout& planned = *layout.value_or_null();
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdRe);

  for (const std::uint32_t block : {planned.metadata_file_block, planned.metadata_mirror_block}) {
    // When
    const auto entry = descriptor_at<ExtendedFileEntry>(regions, kPartitionStart + block, block);

    // Then
    ASSERT_NE(entry, nullptr);
    Result<std::optional<JournalKey>> found = find_journal_key(entry->extended_attributes);
    const std::optional<JournalKey>* key = found.value_or_null();
    ASSERT_NE(key, nullptr);
    ASSERT_TRUE(key->has_value());
    EXPECT_EQ((*key)->front(), std::byte{0xCD});
  }
}

// TU-73-28
TEST(FormatImageTest, ReadsTheJournalKeyFromTheRandomSource) {
  // Given
  const std::filesystem::path source =
      std::filesystem::temp_directory_path() / ("format_image_key_" + std::to_string(::getpid()));
  {
    std::ofstream stream(source, std::ios::binary);
    for (int index = 0; index < 36; ++index) {
      stream.put(static_cast<char>(index));
    }
  }

  // When
  const Result<FormatIdentity> result = make_format_identity(source);

  // Then
  std::filesystem::remove(source);
  const FormatIdentity* identity = result.value_or_null();
  ASSERT_NE(identity, nullptr);
  EXPECT_EQ(identity->random.back(), std::byte{19});
  EXPECT_EQ(identity->journal_key.front(), std::byte{20});
  EXPECT_EQ(identity->journal_key.back(), std::byte{35});
}

// TU-73-29
TEST(FormatImageTest, LetsTheOwnerDeleteAndChangeTheRoot) {
  // Given
  const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdR, kDiscBlocks);
  const DiscLayout* planned = layout.value_or_null();
  ASSERT_NE(planned, nullptr);
  const std::vector<FormatRegion> regions = regions_of(MediaType::kBdR);

  // When
  const auto root = descriptor_at<ExtendedFileEntry>(
      regions, kPartitionStart + planned->metadata_extent_block + 1, 1);

  // Then
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(root->permissions, 0x7CA5U);
}

}  // namespace
}  // namespace rurifs
