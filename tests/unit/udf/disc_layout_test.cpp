#include "rurifs/udf/disc_layout.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/udf/descriptor.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kSingleLayerBdR = 12219392;
constexpr std::uint64_t kSingleLayerBdRe = 11826176;

void expect_invalid_option(const Result<DiscLayout>& result) {
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-72-01
TEST(DiscLayoutTest, PlacesTheRangesOfASingleLayerBdR) {
  // When
  const Result<DiscLayout> result = compute_disc_layout(MediaType::kBdR, kSingleLayerBdR);

  // Then
  const DiscLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->metadata_start, 25600U);
  EXPECT_EQ(layout->data_start, 549888U);
  EXPECT_EQ(layout->partition_blocks, 12218816U);
  EXPECT_EQ(layout->access_type, 0U);
  EXPECT_EQ(layout->udf_revision, 0x0260U);
}

// TU-72-02
TEST(DiscLayoutTest, PlacesTheMetadataStructuresOfABdRInTheMetadataTrack) {
  // When
  const Result<DiscLayout> result = compute_disc_layout(MediaType::kBdR, kSingleLayerBdR);

  // Then
  const DiscLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->metadata_file_block, 25312U);
  EXPECT_EQ(layout->metadata_mirror_block, 25344U);
  EXPECT_EQ(layout->metadata_extent_block, 25376U);
  EXPECT_EQ(layout->metadata_extent_blocks, 32U);
  EXPECT_EQ(layout->metadata_bitmap_block, PartitionMapRecord::kUnspecifiedMetadataBitmapLocation);
  EXPECT_EQ(layout->space_bitmap_blocks, 0U);
}

// TU-72-03
TEST(DiscLayoutTest, SplitsABdRIntoFourTracks) {
  // When
  const Result<DiscLayout> result = compute_disc_layout(MediaType::kBdR, kSingleLayerBdR);

  // Then
  const DiscLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->track_splits, (std::vector<Lba>{25600, 549888, kSingleLayerBdR - 288}));
}

// TU-72-04
TEST(DiscLayoutTest, PlacesTheStructuresOfASingleLayerBdRe) {
  // When
  const Result<DiscLayout> result = compute_disc_layout(MediaType::kBdRe, kSingleLayerBdRe);

  // Then
  const DiscLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->space_bitmap_blocks, 736U);
  EXPECT_EQ(layout->metadata_file_block, 736U);
  EXPECT_EQ(layout->metadata_bitmap_block, 737U);
  EXPECT_EQ(layout->metadata_bitmap_sbd_block, 768U);
  EXPECT_EQ(layout->metadata_extent_block, 25312U);
  EXPECT_EQ(layout->metadata_extent_blocks, 512U);
  EXPECT_EQ(layout->metadata_mirror_block, 11825600U - 32U);
}

// TU-72-05
TEST(DiscLayoutTest, GivesABdReNoTrackSplits) {
  // When
  const Result<DiscLayout> result = compute_disc_layout(MediaType::kBdRe, kSingleLayerBdRe);

  // Then
  const DiscLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(layout->track_splits.empty());
  EXPECT_EQ(layout->access_type, 4U);
  EXPECT_EQ(layout->udf_revision, 0x0250U);
}

// TU-72-10
TEST(DiscLayoutTest, RejectsACapacityOffTheClusterBoundary) {
  // When / Then
  expect_invalid_option(compute_disc_layout(MediaType::kBdR, 550241));
}

// TU-72-11
TEST(DiscLayoutTest, RejectsACapacityBeyondThirtyTwoBits) {
  // When / Then
  expect_invalid_option(compute_disc_layout(MediaType::kBdR, std::uint64_t{1} << 32U));
}

// TU-72-12
TEST(DiscLayoutTest, RejectsMediaThatIsNotABdROrBdRe) {
  // When / Then
  expect_invalid_option(compute_disc_layout(MediaType::kBdRom, kSingleLayerBdR));
}

// TU-72-13
TEST(DiscLayoutTest, AcceptsTheSmallestCapacityThatHoldsTheLayout) {
  // When
  const Result<DiscLayout> result = compute_disc_layout(MediaType::kBdRe, 550240);

  // Then
  EXPECT_NE(result.value_or_null(), nullptr);
}

// TU-72-14
TEST(DiscLayoutTest, RejectsACapacityThatCannotHoldTheLayout) {
  // When / Then
  expect_invalid_option(compute_disc_layout(MediaType::kBdRe, 550208));
}

// TU-72-15
TEST(DiscLayoutTest, ReportsTheStartOfTheDataRange) {
  // When / Then
  EXPECT_EQ(data_start_block_of(MediaType::kBdRe, 550240), 549600U);
}

// TU-72-16
TEST(DiscLayoutTest, ReportsNoDataRangeForACapacityWithoutALayout) {
  // When / Then
  EXPECT_EQ(data_start_block_of(MediaType::kBdRe, 1024), 0U);
}

}  // namespace
}  // namespace rurifs
