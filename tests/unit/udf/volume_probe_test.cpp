#include "rurifs/udf/volume_probe.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/image/image_builder.hpp"

namespace rurifs {
namespace {

using image::ImageBuilder;

constexpr std::size_t kFailureCapacity = 32;

constexpr SenseData kMediumError{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0x00};

constexpr std::uint32_t kMiddleAnchorLba =
    static_cast<std::uint32_t>(image::kDefaultTotalBlocks) - 1 - 256;

constexpr std::uint32_t kTailAnchorLba = static_cast<std::uint32_t>(image::kDefaultTotalBlocks) - 1;

struct Harness {
  explicit Harness(std::vector<std::byte> bytes)
      : total_blocks(bytes.size() / kLogicalBlockSize),
        device(std::move(bytes)),
        lock(device, statistics, logger) {}

  std::uint64_t total_blocks;
  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
};

[[nodiscard]] MediaInfo media_of(const Harness& harness) {
  MediaInfo media;
  media.total_blocks = harness.total_blocks;
  return media;
}

// セッションの一覧を持たない媒体 (BD-RE) として走査する。記録済み範囲は読まず未知のまま
// (全域を記録済みとみなす) にする。
[[nodiscard]] Result<VolumeLayout> run_probe(Harness& harness, ParseFailureLog& failures) {
  const MediaInfo media = media_of(harness);
  const RecordedRangeMap recorded(media);
  VolumeProbe probe(harness.lock, harness.logger);
  return probe.probe(media, recorded, 1, failures);
}

[[nodiscard]] bool has_failure(const ParseFailureLog& failures, ErrorCode code) {
  return std::ranges::any_of(failures.entries(),
                             [code](const ParseFailure& failure) { return failure.error == code; });
}

[[nodiscard]] bool has_identifier(const VolumeLayout& layout, std::string_view identifier) {
  return std::ranges::any_of(
      layout.volume_recognition,
      [identifier](const VolumeRecognitionEntry& entry) { return entry.identifier == identifier; });
}

class ShortReadDevice final : public OpticalDevice {
 public:
  explicit ShortReadDevice(std::vector<std::byte> image) : inner_(std::move(image)) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    Result<CommandOutcome> outcome = inner_.execute(cdb, data, timeout);
    CommandOutcome* completed = outcome.value_or_null();
    if (completed != nullptr && std::to_integer<std::uint8_t>(cdb.front()) == kOpcodeRead10) {
      completed->transferred = 0;
    }
    return outcome;
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override { return inner_.capabilities(); }

 private:
  ImageOpticalDevice inner_;
};

// TU-17-110
TEST(VolumeProbeTest, ReturnsDeviceIoWhenAReadTransfersNothing) {
  ShortReadDevice device(ImageBuilder{}.build());
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  const MediaInfo media{.type = MediaType::kBdRe,
                        .status = DiscStatus::kOther,
                        .total_blocks = 4096,
                        .sequential_without_pow = false};
  const RecordedRangeMap recorded(media);
  ParseFailureLog failures(kFailureCapacity);
  VolumeProbe probe(lock, logger);

  const Result<VolumeLayout> result = probe.probe(media, recorded, 1, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-17-01
TEST(VolumeProbeTest, StandardImageIsProbedWithoutFailures) {
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(failures.empty());
  EXPECT_EQ(layout->volume_identifier, "RURIFS TEST");
  EXPECT_EQ(layout->logical_volume_identifier, "RURIFS LOGICAL VOLUME");
  EXPECT_EQ(layout->volume_set_identifier.size(), 128U);
  EXPECT_EQ(layout->partitions.size(), 2U);
  EXPECT_EQ(layout->partitions.front().starting_location, image::kPartitionStartLba);
  EXPECT_EQ(layout->file_set_location.logical_block_number, 0U);
}

// TU-17-02
TEST(VolumeProbeTest, SkipsIso9660IdentifierInBridgeImage) {
  Harness harness(ImageBuilder{}.with_iso9660_bridge().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(has_identifier(*layout, "CD001"));
  EXPECT_TRUE(has_identifier(*layout, "NSR03"));
}

// TU-17-03
TEST(VolumeProbeTest, AcceptsBootSectorsAndLogsThem) {
  Harness harness(ImageBuilder{}.with_boot_sectors().build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(has_identifier(*layout, "BOOT2"));
  EXPECT_TRUE(has_identifier(*layout, "CDW02"));
  EXPECT_TRUE(has_identifier(*layout, "NSR03"));
  EXPECT_FALSE(records.records().empty());
}

// TU-17-04
TEST(VolumeProbeTest, SkipsAnUnknownRecognitionIdentifier) {
  Harness harness(ImageBuilder{}.with_unknown_vrs_identifier().build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(has_identifier(*layout, image::kUnknownVrsIdentifier));
  EXPECT_TRUE(has_identifier(*layout, "NSR03"));
  EXPECT_TRUE(has_identifier(*layout, "TEA01"));
  EXPECT_EQ(std::ranges::count_if(records.records(),
                                  [](const std::string& record) {
                                    return record.starts_with("INFO") &&
                                           record.find(image::kUnknownVrsIdentifier) !=
                                               std::string::npos;
                                  }),
            1);
}

// TU-17-05
TEST(VolumeProbeTest, RecordsTerminatorAndEndsScan) {
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_FALSE(layout->volume_recognition.empty());
  EXPECT_EQ(layout->volume_recognition.back().identifier, "TEA01");
}

// TU-17-06
TEST(VolumeProbeTest, AcceptsSecondEditionIdentifier) {
  Harness harness(ImageBuilder{}.with_nsr02().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(has_identifier(*layout, "NSR02"));
}

// TU-17-07
TEST(VolumeProbeTest, FailsWhenRecognitionSequenceIsMissing) {
  Harness harness(ImageBuilder{}.without_vrs().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-17-08
TEST(VolumeProbeTest, FindsAnchorAtTheFirstCandidate) {
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, image::kDefaultAnchorLba);
  EXPECT_EQ(layout->anchors.front().main_vds.location, image::kMainVdsLba);
}

// TU-17-09
TEST(VolumeProbeTest, FindsAnchorAtTheMiddleCandidate) {
  Harness harness(ImageBuilder{}.with_avdp_at(kMiddleAnchorLba).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, kMiddleAnchorLba);
}

// TU-17-10
TEST(VolumeProbeTest, FindsAnchorAtTheTailCandidate) {
  Harness harness(ImageBuilder{}.with_avdp_at(kTailAnchorLba).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, kTailAnchorLba);
}

// TU-17-11
TEST(VolumeProbeTest, RecordsAllThreeAnchors) {
  Harness harness(ImageBuilder{}.with_extra_avdp_at(kMiddleAnchorLba).with_tail_avdp().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 3U);
  EXPECT_EQ(layout->anchors[0].lba, image::kDefaultAnchorLba);
  EXPECT_EQ(layout->anchors[1].lba, kMiddleAnchorLba);
  EXPECT_EQ(layout->anchors[2].lba, kTailAnchorLba);
}

// TU-17-12
TEST(VolumeProbeTest, FailsWhenNoAnchorExists) {
  Harness harness(ImageBuilder{}.without_avdp().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-17-13
TEST(VolumeProbeTest, ContinuesToTheNextCandidateWhenTheAnchorIsCorrupt) {
  Harness harness(ImageBuilder{}
                      .with_extra_avdp_at(kMiddleAnchorLba)
                      .corrupt_crc_at(image::kDefaultAnchorLba)
                      .build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, kMiddleAnchorLba);
  EXPECT_TRUE(failures.empty());
}

// TU-17-14
TEST(VolumeProbeTest, FallsBackToTheReserveSequence) {
  Harness harness(ImageBuilder{}.corrupt_crc_at(ImageBuilder::main_vds_lba_of(0)).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->volume_identifier, "RURIFS TEST");
  EXPECT_TRUE(has_failure(failures, ErrorCode::kBadTagCrc));
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnsupportedFormat));
}

// TU-17-15
TEST(VolumeProbeTest, FailsWhenBothSequencesAreUnusable) {
  Harness harness(ImageBuilder{}.without_vds().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(failures.total(), 2U);
}

// TU-17-16
TEST(VolumeProbeTest, RecordsUnknownDescriptorAndContinues) {
  Harness harness(ImageBuilder{}.with_unknown_descriptor().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->partitions.size(), 2U);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnknownDescriptor));
}

// TU-17-17
TEST(VolumeProbeTest, ClassifiesPhysicalPartitionMap) {
  Harness harness(ImageBuilder{}.with_partition_map(image::PartitionMapKind::kPhysical).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 1U);
  EXPECT_EQ(layout->partitions.front().kind, PartitionMapKind::kPhysical);
}

// TU-17-18
TEST(VolumeProbeTest, RecordsSparablePartitionMap) {
  Harness harness(ImageBuilder{}.with_partition_map(image::PartitionMapKind::kSparable).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 1U);
  EXPECT_EQ(layout->partitions.front().kind, PartitionMapKind::kSparable);
}

// TU-17-19
TEST(VolumeProbeTest, ClassifiesMetadataPartitionMap) {
  Harness harness(ImageBuilder{}.with_partition_map(image::PartitionMapKind::kMetadata).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 1U);
  EXPECT_EQ(layout->partitions.front().kind, PartitionMapKind::kMetadata);
}

// TU-17-20
TEST(VolumeProbeTest, RecordsVirtualPartitionMap) {
  Harness harness(ImageBuilder{}.with_partition_map(image::PartitionMapKind::kVirtual).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 1U);
  EXPECT_EQ(layout->partitions.front().kind, PartitionMapKind::kVirtual);
}

// TU-17-21
TEST(VolumeProbeTest, ListsUnknownPartitionMapAsUnsupported) {
  Harness harness(ImageBuilder{}.with_partition_map(image::PartitionMapKind::kUnknown).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 1U);
  EXPECT_EQ(layout->partitions.front().kind, PartitionMapKind::kUnsupported);
}

// TU-17-22
TEST(VolumeProbeTest, FailsWhenThePartitionDescriptorIsMissing) {
  Harness harness(ImageBuilder{}.without_pd().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-17-23
TEST(VolumeProbeTest, FailsWhenTheLogicalVolumeDescriptorIsMissing) {
  Harness harness(ImageBuilder{}.without_lvd().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-17-114
TEST(VolumeProbeTest, KeepsTheLocationAndImplementationOfTheIntegrityDescriptor) {
  // Given
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);

  // When
  const Result<VolumeLayout> result = run_probe(harness, failures);

  // Then
  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_TRUE(layout->integrity.has_value());
  EXPECT_EQ(layout->integrity->location, image::kLvidLba);
  EXPECT_EQ(layout->integrity->implementation_id.identifier_string(), "*rurifs test");
}

// TU-17-24
TEST(VolumeProbeTest, ReadsIntegrityDescriptor) {
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_TRUE(layout->integrity.has_value());
  EXPECT_EQ(layout->integrity->file_count, 0U);
  EXPECT_EQ(layout->integrity->directory_count, 1U);
  EXPECT_EQ(layout->integrity->maximum_write_revision, 0x260U);
  ASSERT_EQ(layout->partitions.size(), 2U);
  EXPECT_EQ(layout->partitions.front().free_blocks, 0U);
}

// TU-17-25
TEST(VolumeProbeTest, SucceedsWithoutIntegrityDescriptor) {
  Harness harness(ImageBuilder{}.without_lvid().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_FALSE(layout->integrity.has_value());
  EXPECT_TRUE(failures.empty());
}

// TU-17-26
TEST(VolumeProbeTest, ReturnsDeviceErrorWhenTheRecognitionSequenceCannotBeRead) {
  Harness harness(ImageBuilder{}.build());
  harness.device.inject_read_error(image::kVrsStartLba, kMediumError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-17-27
TEST(VolumeProbeTest, FallsBackWhenTheMainSequenceCannotBeRead) {
  Harness harness(ImageBuilder{}.build());
  harness.device.inject_read_error(ImageBuilder::main_vds_lba_of(0), kMediumError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kDeviceIo));
  EXPECT_EQ(layout->volume_identifier, "RURIFS TEST");
}

// TU-17-28
TEST(VolumeProbeTest, LocatesTheTailAnchorFromTheTotalBlocks) {
  Harness harness(ImageBuilder{}.with_avdp_at(kTailAnchorLba).build());
  ParseFailureLog failures(kFailureCapacity);

  const MediaInfo media = media_of(harness);
  const RecordedRangeMap recorded(media);
  VolumeProbe probe(harness.lock, harness.logger);
  const Result<VolumeLayout> result = probe.probe(media, recorded, 1, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  // 総ブロック数は N-256 / N の AVDP の位置の算出に使われる。
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, kTailAnchorLba);
}

// TU-17-29
TEST(VolumeProbeTest, SkipsAnchorCandidatesOutsideTheVolume) {
  constexpr std::uint32_t kSmallVolumeBlocks = 200;
  Harness harness(ImageBuilder{}
                      .with_total_blocks(kSmallVolumeBlocks)
                      .with_avdp_at(kSmallVolumeBlocks - 1)
                      .build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, kSmallVolumeBlocks - 1);
  EXPECT_TRUE(failures.empty());
}

// TU-17-30
TEST(VolumeProbeTest, ContinuesSearchingWhenAnAnchorCandidateCannotBeRead) {
  Harness harness(ImageBuilder{}.with_tail_avdp().build());
  harness.device.inject_read_error(image::kDefaultAnchorLba, kMediumError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, kTailAnchorLba);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kDeviceIo));
}

// TU-17-31
TEST(VolumeProbeTest, IgnoresAnchorCandidateHoldingAnotherDescriptorWhenAnotherAnchorIsFound) {
  // N-256 が Main VDS の先頭 (PVD) に重なる大きさにする。
  constexpr std::uint64_t kOverlappingBlocks = image::kMainVdsLba + 256 + 1;
  Harness harness(ImageBuilder{}.with_total_blocks(kOverlappingBlocks).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, image::kDefaultAnchorLba);
  EXPECT_TRUE(failures.empty());
}

// TU-17-32
TEST(VolumeProbeTest, RecordsIntegrityReadError) {
  Harness harness(ImageBuilder{}.build());
  harness.device.inject_read_error(image::kLvidLba, kMediumError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_FALSE(layout->integrity.has_value());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kDeviceIo));
}

// TU-17-33
TEST(VolumeProbeTest, RecordsCorruptIntegrityDescriptor) {
  Harness harness(ImageBuilder{}.corrupt_crc_at(image::kLvidLba).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_FALSE(layout->integrity.has_value());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kBadTagCrc));
}

// TU-17-34
TEST(VolumeProbeTest, RecordsIntegrityExtentPointingAtAnotherDescriptor) {
  Harness harness(ImageBuilder{}.with_integrity_at(image::kMainVdsLba).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_FALSE(layout->integrity.has_value());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnknownDescriptor));
}

// TU-17-35 は欠番。`probe()` が READ CAPACITY(10) を発行しなくなったため、
// 同じ検証は TU-25-04 (`identify_media` の失敗) が受け持つ。

// TU-17-36
TEST(VolumeProbeTest, DoesNotLogWhenInfoIsDisabled) {
  Harness harness(ImageBuilder{}.with_boot_sectors().build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  harness.logger.set_level(LogLevel::kError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(records.records().empty());
}

// TU-17-37
TEST(VolumeProbeTest, ConvertsEnumeratorsToDisplayNames) {
  EXPECT_EQ(to_string(PartitionMapKind::kPhysical), "physical");
  EXPECT_EQ(to_string(PartitionMapKind::kSparable), "sparable");
  EXPECT_EQ(to_string(PartitionMapKind::kMetadata), "metadata");
  EXPECT_EQ(to_string(PartitionMapKind::kVirtual), "virtual");
  EXPECT_EQ(to_string(PartitionMapKind::kUnsupported), "unsupported");
}

// TU-17-38
TEST(VolumeProbeTest, ConvertsOutOfRangeValuesToDefaultNames) {
  constexpr std::uint8_t kOutOfRange = 0xFF;

  EXPECT_EQ(to_string(static_cast<PartitionMapKind>(kOutOfRange)), "unsupported");
}

// TU-17-39
TEST(VolumeProbeTest, StopsScanningWhenTheSequenceExtentEndsBeforeTheTerminator) {
  // AVDP が指す長さのほうが descriptor の並びより短い場合、Terminating Descriptor に
  // 当たる前に走査範囲が尽きる。範囲の終わりで打ち切り、そこまでに読めた
  // descriptor だけで構成を確定することを確かめる。
  // 5 ブロック = PVD / IUVD / PD / LVD / USD (TD は範囲外)。
  constexpr std::uint32_t kBlocksBeforeTerminator = 5;
  Harness harness(ImageBuilder{}.with_vds_extent_blocks(kBlocksBeforeTerminator).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->partitions.size(), 2U);
  EXPECT_TRUE(failures.entries().empty());
}

// TU-17-40
TEST(VolumeProbeTest, RejectsAPartitionMapThatReferencesAMissingPartition) {
  // Partition Map が指す Partition Number を持つ Partition Descriptor が
  // VDS にない場合、partition mapping を作れないので受理しない。
  constexpr std::uint16_t kUnmatchedPartitionNumber = 1;
  Harness harness(ImageBuilder{}.with_partition_map_number(kUnmatchedPartitionNumber).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(error->detail, "no partition descriptor for the partition map");
}

// TU-17-41
TEST(VolumeProbeTest, DoesNotIssueReadCapacity) {
  // READ CAPACITY(10) を必ず失敗させる。それでも走査が通れば、
  // `probe()` がこのコマンドを発行していないことになる。
  Harness harness(ImageBuilder{}.build());
  harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeReadCapacity10,
                                                  .lba = std::nullopt,
                                                  .skip_count = 0,
                                                  .fire_count = 0,
                                                  .sense = kMediumError});
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_TRUE(failures.empty());
}

// TU-17-50
TEST(VolumeProbeTest, ParsesMetadataPartitionMapPayloadFields) {
  // `with_metadata_partition_map()` を指定すると、ImageBuilder は下敷きの物理
  // Partition Map を自動で先頭に置く。Metadata Partition Map の Partition Number は
  // その下敷きと同じ (既定 0) なので、`VolumeProbe::interpret_partition_maps()`
  // が下敷きを解決でき、`metadata_payload` に値が入る。
  const image::MetadataPartitionMapSpec spec{.metadata_file_location = 10,
                                             .metadata_mirror_file_location = 11,
                                             .metadata_bitmap_file_location = 12,
                                             .metadata_allocation_unit_size = 8,
                                             .metadata_alignment_unit_size = 1,
                                             .metadata_duplicate_flag = true};
  Harness harness(ImageBuilder{}.with_metadata_partition_map(spec).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 2U);
  const PartitionEntry& metadata_partition = layout->partitions[1];
  EXPECT_EQ(metadata_partition.kind, PartitionMapKind::kMetadata);
  ASSERT_TRUE(metadata_partition.metadata_payload.has_value());
  const MetadataPartitionMapPayload& payload = *metadata_partition.metadata_payload;
  EXPECT_EQ(payload.metadata_file_icb.logical_block_number, 10U);
  EXPECT_EQ(payload.metadata_mirror_file_icb.logical_block_number, 11U);
  ASSERT_TRUE(payload.metadata_bitmap_file_icb.has_value());
  EXPECT_EQ(payload.metadata_bitmap_file_icb->logical_block_number, 12U);
  // Metadata File / Mirror File / Bitmap File はいずれも下敷きの partition (先頭の
  // Physical Partition、reference_number == 0) の内側の Logical Block Number として表す。
  EXPECT_EQ(payload.metadata_file_icb.partition_reference_number, 0U);
  EXPECT_EQ(payload.allocation_unit_size, 8U);
  EXPECT_EQ(payload.alignment_unit_size, 1U);
  EXPECT_TRUE(payload.duplicate_metadata_flag);
}

// TU-17-51
TEST(VolumeProbeTest, LeavesMetadataBitmapFileIcbEmptyWhenOmitted) {
  const image::MetadataPartitionMapSpec spec{.metadata_file_location = 10,
                                             .metadata_mirror_file_location = 11,
                                             .metadata_bitmap_file_location = std::nullopt,
                                             .metadata_allocation_unit_size = 8,
                                             .metadata_alignment_unit_size = 1,
                                             .metadata_duplicate_flag = false};
  Harness harness(ImageBuilder{}.with_metadata_partition_map(spec).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 2U);
  const PartitionEntry& metadata_partition = layout->partitions[1];
  ASSERT_TRUE(metadata_partition.metadata_payload.has_value());
  EXPECT_EQ(metadata_partition.metadata_payload->metadata_bitmap_file_icb, std::nullopt);
}

// TU-17-52
TEST(VolumeProbeTest, ResolvesTheUnderlyingPartitionMapRecordedAfterTheMetadataMap) {
  // 記録順は規格が定めない。Metadata Partition Map が下敷きの Partition Map より
  // 前に記録されていても、下敷きを引けなければならない。
  const image::MetadataPartitionMapSpec spec{.metadata_file_location = 10,
                                             .metadata_mirror_file_location = 11,
                                             .metadata_bitmap_file_location = 12,
                                             .metadata_allocation_unit_size = 8,
                                             .metadata_alignment_unit_size = 1,
                                             .metadata_duplicate_flag = true,
                                             .record_metadata_map_first = true};
  Harness harness(ImageBuilder{}.with_metadata_partition_map(spec).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 2U);
  // Partition Reference Number は記録順に付く。今回は Metadata Partition が先頭になる。
  const PartitionEntry& metadata_partition = layout->partitions[0];
  EXPECT_EQ(metadata_partition.kind, PartitionMapKind::kMetadata);
  ASSERT_TRUE(metadata_partition.metadata_payload.has_value());
  // 下敷きは 2 件目 (Partition Reference Number 1) の Physical Partition である。
  EXPECT_EQ(metadata_partition.metadata_payload->metadata_file_icb.partition_reference_number, 1U);
  EXPECT_EQ(layout->partitions[1].kind, PartitionMapKind::kPhysical);
}

// --- 複数セッションの BD-R (SRM-POW) ------------------------------------------

// セッション 1 は [0, 1024)、セッション 2 は [1024, 2048)。2 つ目のセッションの VRS と AVDP は
// セッション 1 と同じ VDS を指す。`probe()` が読むのは AVDP の位置とそこから辿れる VDS
// だけであり、どのセッションを選んだかは VRS と AVDP の位置で分かる。
constexpr std::uint64_t kSessionImageBlocks = 2048;
constexpr std::uint32_t kSecondSessionStart = 1024;
constexpr std::uint32_t kSecondSessionVrs = kSecondSessionStart + 16;
constexpr std::uint32_t kSecondSessionAnchor = kSecondSessionStart + 256;
constexpr std::uint32_t kSecondSessionLast = static_cast<std::uint32_t>(kSessionImageBlocks) - 1;

[[nodiscard]] TrackProfile recorded_track(std::uint16_t session, Lba start, std::uint64_t size) {
  return TrackProfile{.session = session,
                      .start = start,
                      .size = size,
                      .next_writable_address = 0,
                      .last_recorded_address = start + size - 1,
                      .next_writable_valid = false,
                      .last_recorded_valid = true};
}

// 2 つのセッションを答える SRM-POW の BD-R。`last_session_state` は State of Last Session
// (11b = Complete、01b = Incomplete)。
[[nodiscard]] MediaProfile two_sessions(std::uint8_t last_session_state) {
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  media.disc_status = 1;
  media.last_session_state = last_session_state;
  media.tracks = {
      recorded_track(1, 0, kSecondSessionStart),
      recorded_track(2, kSecondSessionStart, kSessionImageBlocks - kSecondSessionStart)};
  return media;
}

[[nodiscard]] ImageBuilder second_session_volume() {
  return ImageBuilder{}
      .with_total_blocks(kSessionImageBlocks)
      .with_extra_vrs_at(kSecondSessionVrs)
      .with_extra_avdp_at(kSecondSessionAnchor);
}

class RecordingAcceptance final : public VolumeAcceptance {
 public:
  explicit RecordingAcceptance(std::vector<std::uint16_t> rejected)
      : rejected_(std::move(rejected)) {}

  [[nodiscard]] Result<void> accept(const VolumeLayout& layout) override {
    const std::uint16_t number = layout.session.has_value() ? layout.session->number : 0;
    calls_.push_back(number);
    if (std::ranges::find(rejected_, number) == rejected_.end()) {
      return {};
    }
    return Error{.code = ErrorCode::kBadTagChecksum,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "rejected by the test"};
  }

  [[nodiscard]] const std::vector<std::uint16_t>& calls() const noexcept { return calls_; }

 private:
  std::vector<std::uint16_t> rejected_;
  std::vector<std::uint16_t> calls_;
};

struct SessionHarness {
  SessionHarness(std::vector<std::byte> bytes, MediaProfile profile)
      : device(std::move(bytes),
               ImageOpticalDevice::Config{.max_transfer_blocks = 128, .media = std::move(profile)}),
        lock(device, statistics, logger),
        media{.type = MediaType::kBdR,
              .status = DiscStatus::kIncomplete,
              .total_blocks = kSessionImageBlocks,
              .sequential_without_pow = true},
        recorded(media) {
    DeviceSession session = lock.begin_session("recorded-range");
    static_cast<void>(recorded.refresh(session));
  }

  [[nodiscard]] Result<VolumeLayout> probe(ParseFailureLog& failures) {
    RecordingAcceptance acceptance({});
    VolumeProbe volume_probe(lock, logger);
    return volume_probe.probe(media, recorded, failures, acceptance);
  }

  [[nodiscard]] Result<VolumeLayout> probe_session(ParseFailureLog& failures,
                                                   std::uint16_t session) {
    VolumeProbe volume_probe(lock, logger);
    return volume_probe.probe(media, recorded, session, failures);
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  MediaInfo media;
  RecordedRangeMap recorded;
};

// TU-17-55
TEST(VolumeProbeTest, ReadsNothingFromABlankMedium) {
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);
  MediaInfo media = media_of(harness);
  media.status = DiscStatus::kEmpty;
  const RecordedRangeMap recorded(media);
  VolumeProbe probe(harness.lock, harness.logger);
  RecordingAcceptance acceptance({});

  const Result<VolumeLayout> requested = probe.probe(media, recorded, 1, failures);
  const Result<VolumeLayout> chosen = probe.probe(media, recorded, failures, acceptance);

  for (const Result<VolumeLayout>* result : {&requested, &chosen}) {
    const Error* error = result->error_if_failed();
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  }
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, 0U);
}

// TU-17-56
TEST(VolumeProbeTest, ReadsTheLastClosedSessionFromItsStart) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(failures.empty());
  ASSERT_TRUE(layout->session.has_value());
  EXPECT_EQ(layout->session->number, 2U);
  EXPECT_EQ(layout->session->start, kSecondSessionStart);
  ASSERT_FALSE(layout->anchors.empty());
  EXPECT_EQ(layout->anchors.front().lba, kSecondSessionAnchor);
  ASSERT_FALSE(layout->volume_recognition.empty());
  EXPECT_EQ(layout->volume_recognition.front().lba, kSecondSessionVrs);
}

// TU-17-57
TEST(VolumeProbeTest, FallsBackToTheEarlierSessionWhenTheLastOneHasNoVolume) {
  SessionHarness harness(ImageBuilder{}.with_total_blocks(kSessionImageBlocks).build(),
                         two_sessions(3));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_TRUE(layout->session.has_value());
  EXPECT_EQ(layout->session->number, 1U);
  EXPECT_EQ(layout->anchors.front().lba, image::kDefaultAnchorLba);
  EXPECT_EQ(layout->volume_recognition.front().lba, image::kVrsStartLba);
  ASSERT_EQ(failures.entries().size(), 1U);
  EXPECT_EQ(failures.entries().front().action, FailureAction::kSkipped);
}

// TU-17-58
TEST(VolumeProbeTest, FindsTheAnchorsAtTheEndOfAClosedSession) {
  SessionHarness harness(ImageBuilder{}
                             .with_total_blocks(kSessionImageBlocks)
                             .with_extra_vrs_at(kSecondSessionVrs)
                             .with_extra_avdp_at(kSecondSessionLast - 256)
                             .with_extra_avdp_at(kSecondSessionLast)
                             .build(),
                         two_sessions(3));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->session->number, 2U);
  ASSERT_EQ(layout->anchors.size(), 2U);
  EXPECT_EQ(layout->anchors[0].lba, kSecondSessionLast - 256);
  EXPECT_EQ(layout->anchors[1].lba, kSecondSessionLast);
}

// TU-17-59
TEST(VolumeProbeTest, PrefersAClosedSessionOverTheOpenLastSession) {
  // セッション 2 にも読めるボリュームを置く。オープンのセッションを先に試すとセッション 2 になる。
  SessionHarness harness(second_session_volume().build(), two_sessions(1));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(failures.empty());
  EXPECT_EQ(layout->session->number, 1U);
  EXPECT_EQ(layout->anchors.front().lba, image::kDefaultAnchorLba);
}

[[nodiscard]] MediaProfile one_open_session(Lba last_recorded) {
  MediaProfile media;
  media.current_profile = kProfileBdRSequential;
  media.disc_status = 1;
  media.last_session_state = 1;
  media.tracks = {TrackProfile{.session = 1,
                               .start = 0,
                               .size = kSessionImageBlocks,
                               .next_writable_address = last_recorded + 1,
                               .last_recorded_address = last_recorded,
                               .next_writable_valid = true,
                               .last_recorded_valid = true}};
  return media;
}

// TU-17-60
TEST(VolumeProbeTest, ReadsTheOnlyOpenSessionWithoutTheEndAnchors) {
  SessionHarness harness(
      ImageBuilder{}.with_total_blocks(kSessionImageBlocks).with_tail_avdp().build(),
      one_open_session(kSecondSessionLast));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_TRUE(layout->session.has_value());
  EXPECT_FALSE(layout->session->closed);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, image::kDefaultAnchorLba);
}

// TU-17-61
TEST(VolumeProbeTest, UsesTheIntermediateAnchorOfAnOpenSession) {
  SessionHarness harness(
      ImageBuilder{}.with_total_blocks(kSessionImageBlocks).with_avdp_at(512).build(),
      one_open_session(kSecondSessionLast));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, 512U);
}

// TU-17-62
TEST(VolumeProbeTest, IgnoresTheIntermediateAnchorWhenTheFirstOneExists) {
  SessionHarness harness(
      ImageBuilder{}.with_total_blocks(kSessionImageBlocks).with_extra_avdp_at(512).build(),
      one_open_session(kSecondSessionLast));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, image::kDefaultAnchorLba);
}

// TU-17-63
TEST(VolumeProbeTest, DoesNotReadAnOpenSessionWithNothingRecorded) {
  MediaProfile media = one_open_session(0);
  media.tracks[0].last_recorded_valid = false;
  media.tracks[0].next_writable_address = 0;
  SessionHarness harness(ImageBuilder{}.with_total_blocks(kSessionImageBlocks).build(), media);
  harness.device.inject_read_error(image::kVrsStartLba, kMediumError);
  harness.device.inject_read_error(image::kDefaultAnchorLba, kMediumError);
  const std::uint64_t before = harness.statistics.snapshot().commands_issued;
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  ASSERT_NE(result.error_if_failed(), nullptr);
  EXPECT_TRUE(failures.empty());
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, before);
}

// TU-17-64
TEST(VolumeProbeTest, ReadsTheRequestedSession) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe_session(failures, 1);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->session->number, 1U);
  EXPECT_EQ(layout->anchors.front().lba, image::kDefaultAnchorLba);
}

// TU-17-65
TEST(VolumeProbeTest, ReadsARequestedOpenSession) {
  SessionHarness harness(second_session_volume().build(), two_sessions(1));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe_session(failures, 2);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->session->number, 2U);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, kSecondSessionAnchor);
}

// TU-17-66
TEST(VolumeProbeTest, RejectsASessionThatIsNotOnTheMedium) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  const std::uint64_t before = harness.statistics.snapshot().commands_issued;
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe_session(failures, 3);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNotFound);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, before);
}

// TU-17-67
TEST(VolumeProbeTest, TreatsMediaWithoutSessionsAsHavingSessionOneOnly) {
  Harness harness(ImageBuilder{}.build());
  const MediaInfo media = media_of(harness);
  const RecordedRangeMap recorded(media);
  VolumeProbe probe(harness.lock, harness.logger);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> first = probe.probe(media, recorded, 1, failures);
  const Result<VolumeLayout> second = probe.probe(media, recorded, 2, failures);

  const VolumeLayout* layout = first.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_FALSE(layout->session.has_value());
  const Error* error = second.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kNotFound);
}

// TU-17-68
TEST(VolumeProbeTest, ReadsASessionBeyondTheReportedCapacity) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  harness.media.total_blocks = kSecondSessionStart;
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->session->number, 2U);
  EXPECT_EQ(layout->anchors.front().lba, kSecondSessionAnchor);
}

// TU-17-69
TEST(VolumeProbeTest, SkipsAnchorCandidatesOutsideASmallSession) {
  // セッション 2 は [1024, 1224) で、AVDP は N (1223) にだけある。S+256 (1280) はセッション 3 の、
  // N-256 (967) はセッション 1 の記録済み範囲に入るため、範囲の確認だけが読み出しを止める。
  // セッション 3 は VRS だけを持ち AVDP が無いため、さかのぼってセッション 2 を読む。VRS
  // を置くのは、 セッション 3 の VRS の走査を TEA01 で止め、S+256 (1280) へ届かせないためである。
  constexpr std::uint64_t kSmallSessionBlocks = 200;
  constexpr std::uint32_t kSmallSessionLast = kSecondSessionStart + kSmallSessionBlocks - 1;
  constexpr std::uint32_t kThirdSessionStart = kSmallSessionLast + 1;
  MediaProfile media = two_sessions(3);
  media.tracks[1] = recorded_track(2, kSecondSessionStart, kSmallSessionBlocks);
  media.tracks.push_back(
      recorded_track(3, kThirdSessionStart, kSessionImageBlocks - kThirdSessionStart));
  SessionHarness harness(ImageBuilder{}
                             .with_total_blocks(kSessionImageBlocks)
                             .with_extra_vrs_at(kSecondSessionVrs)
                             .with_extra_vrs_at(kThirdSessionStart + 16)
                             .with_extra_avdp_at(kSmallSessionLast)
                             .build(),
                         media);
  harness.device.inject_read_error(kSecondSessionAnchor, kMediumError);
  harness.device.inject_read_error(kSmallSessionLast - 256, kMediumError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_FALSE(has_failure(failures, ErrorCode::kDeviceIo));
  EXPECT_EQ(layout->session->number, 2U);
  ASSERT_EQ(layout->anchors.size(), 1U);
  EXPECT_EQ(layout->anchors.front().lba, kSmallSessionLast);
}

// TU-17-70
TEST(VolumeProbeTest, StopsTheRecognitionScanAtTheEndOfTheRecordedRange) {
  // セッション 2 の S+16 (1055) が ECC ブロックの最後のブロックになるよう開始位置を選び、
  // その LBA までを記録済みにする。VRS の 2 つ目 (1056) は記録済み範囲の外になる。
  constexpr std::uint32_t kStart = 1039;
  constexpr std::uint32_t kVrs = kStart + 16;
  MediaProfile media = two_sessions(3);
  media.tracks[0] = recorded_track(1, 0, kStart);
  media.tracks[1] = recorded_track(2, kStart, kSessionImageBlocks - kStart);
  media.tracks[1].last_recorded_address = kVrs;
  SessionHarness harness(
      ImageBuilder{}.with_total_blocks(kSessionImageBlocks).with_extra_vrs_at(kVrs).build(), media);
  harness.device.inject_read_error(kVrs + 1, kMediumError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe_session(failures, 2);

  // 範囲の外を読めば注入したエラーで kDeviceIo になる。
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(error->lba, kVrs);
}

// TU-17-71
TEST(VolumeProbeTest, DoesNotReadAnchorCandidatesOutsideTheRecordedRange) {
  // LRA 31 は最初の ECC ブロックの終わり。VRS (16〜18) は記録済み、S+256 と S+512
  // は範囲の外になる。
  SessionHarness harness(ImageBuilder{}.with_total_blocks(kSessionImageBlocks).build(),
                         one_open_session(31));
  harness.device.inject_read_error(image::kDefaultAnchorLba, kMediumError);
  harness.device.inject_read_error(512, kMediumError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_TRUE(failures.empty());
}

// TU-17-72
TEST(VolumeProbeTest, MovesToTheEarlierSessionWhenTheAcceptanceRejectsTheLastOne) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  RecordingAcceptance acceptance({2});
  ParseFailureLog failures(kFailureCapacity);
  VolumeProbe probe(harness.lock, harness.logger);

  const Result<VolumeLayout> result =
      probe.probe(harness.media, harness.recorded, failures, acceptance);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_TRUE(layout->session.has_value());
  EXPECT_EQ(layout->session->number, 1U);
  ASSERT_EQ(failures.entries().size(), 1U);
  const ParseFailure& skipped = failures.entries().front();
  EXPECT_EQ(skipped.error, ErrorCode::kBadTagChecksum);
  EXPECT_EQ(skipped.action, FailureAction::kSkipped);
  EXPECT_NE(skipped.detail.find("session 2"), std::string::npos);
  EXPECT_TRUE(std::ranges::any_of(records.records(), [](const std::string& record) {
    return record.starts_with("WARN") && record.find("session 2") != std::string::npos;
  }));
}

// TU-17-73
TEST(VolumeProbeTest, ReadsTheLastSessionWhenTheAcceptanceAcceptsIt) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  RecordingAcceptance acceptance({});
  ParseFailureLog failures(kFailureCapacity);
  VolumeProbe probe(harness.lock, harness.logger);

  const Result<VolumeLayout> result =
      probe.probe(harness.media, harness.recorded, failures, acceptance);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_TRUE(layout->session.has_value());
  EXPECT_EQ(layout->session->number, 2U);
  EXPECT_EQ(acceptance.calls(), (std::vector<std::uint16_t>{2}));
  EXPECT_TRUE(failures.empty());
}

// TU-17-74
TEST(VolumeProbeTest, ReturnsTheLastCandidateWithoutAskingTheAcceptance) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  RecordingAcceptance acceptance({1, 2});
  ParseFailureLog failures(kFailureCapacity);
  VolumeProbe probe(harness.lock, harness.logger);

  const Result<VolumeLayout> result =
      probe.probe(harness.media, harness.recorded, failures, acceptance);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_TRUE(layout->session.has_value());
  EXPECT_EQ(layout->session->number, 1U);
  EXPECT_EQ(acceptance.calls(), (std::vector<std::uint16_t>{2}));
}

// TU-17-75
TEST(VolumeProbeTest, DoesNotAskTheAcceptanceForMediaWithoutSessions) {
  Harness harness(ImageBuilder{}.build());
  const MediaInfo media = media_of(harness);
  const RecordedRangeMap recorded(media);
  RecordingAcceptance acceptance({0});
  ParseFailureLog failures(kFailureCapacity);
  VolumeProbe probe(harness.lock, harness.logger);

  const Result<VolumeLayout> result = probe.probe(media, recorded, failures, acceptance);

  EXPECT_NE(result.value_or_null(), nullptr);
  EXPECT_TRUE(acceptance.calls().empty());
}

// TU-17-76
TEST(VolumeProbeTest, RecordsTheSkippedSessionWithoutLoggingBelowTheWarningLevel) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  harness.logger.set_level(LogLevel::kError);
  RecordingAcceptance acceptance({2});
  ParseFailureLog failures(kFailureCapacity);
  VolumeProbe probe(harness.lock, harness.logger);

  const Result<VolumeLayout> result =
      probe.probe(harness.media, harness.recorded, failures, acceptance);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->session->number, 1U);
  EXPECT_EQ(failures.entries().size(), 1U);
  EXPECT_FALSE(std::ranges::any_of(
      records.records(), [](const std::string& record) { return record.starts_with("WARN"); }));
}

// TU-17-77
TEST(VolumeProbeTest, WarnsWhenTheIntegrityDescriptorIsUnreadable) {
  Harness harness(ImageBuilder{}.corrupt_crc_at(image::kLvidLba).build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->integrity, std::nullopt);
  EXPECT_EQ(
      std::ranges::count_if(records.records(),
                            [](const std::string& record) { return record.starts_with("WARN"); }),
      1);
}

// TU-17-78
TEST(VolumeProbeTest, RecordsTheUnreadableIntegrityWithoutLoggingBelowTheWarningLevel) {
  Harness harness(ImageBuilder{}.corrupt_crc_at(image::kLvidLba).build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  harness.logger.set_level(LogLevel::kError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_FALSE(failures.empty());
  EXPECT_FALSE(std::ranges::any_of(
      records.records(), [](const std::string& record) { return record.starts_with("WARN"); }));
}

[[nodiscard]] std::ptrdiff_t count_warnings(const MemorySink& sink, std::string_view text) {
  return std::ranges::count_if(sink.records(), [text](const std::string& record) {
    return record.starts_with("WARN") && record.find(text) != std::string::npos;
  });
}

// TU-17-79
TEST(VolumeProbeTest, WarnsWhenTheMainSequenceIsUnreadable) {
  Harness harness(ImageBuilder{}.corrupt_crc_at(ImageBuilder::main_vds_lba_of(0)).build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  const auto sequence_records = std::ranges::count_if(
      failures.entries(),
      [](const ParseFailure& failure) { return failure.descriptor == "VolumeDescriptorSequence"; });
  EXPECT_GT(sequence_records, 0);
  EXPECT_EQ(count_warnings(records, "volume descriptor sequence"), sequence_records);
}

// TU-17-80
TEST(VolumeProbeTest, RecordsTheUnreadableSequenceWithoutLoggingBelowTheWarningLevel) {
  Harness harness(ImageBuilder{}.corrupt_crc_at(ImageBuilder::main_vds_lba_of(0)).build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  harness.logger.set_level(LogLevel::kError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_FALSE(failures.empty());
  EXPECT_EQ(count_warnings(records, ""), 0);
}

// TU-17-81
TEST(VolumeProbeTest, DoesNotWarnForAHealthyVolume) {
  Harness harness(ImageBuilder{}.build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(count_warnings(records, ""), 0);
}

// TU-17-82
TEST(VolumeProbeTest, WarnsWhenTheMainSequenceCannotBeRead) {
  Harness harness(ImageBuilder{}.build());
  harness.device.inject_read_error(ImageBuilder::main_vds_lba_of(0), kMediumError);
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  const auto sequence_records = std::ranges::count_if(
      failures.entries(),
      [](const ParseFailure& failure) { return failure.descriptor == "VolumeDescriptorSequence"; });
  EXPECT_GT(sequence_records, 0);
  EXPECT_EQ(count_warnings(records, "volume descriptor sequence"), sequence_records);
}

// TU-17-83
TEST(VolumeProbeTest, FallsBackToTheReserveSequenceWhenTheMainPartitionDescriptorIsUnreadable) {
  Harness harness(ImageBuilder{}.corrupt_crc_at(ImageBuilder::main_vds_lba_of(2)).build());
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_EQ(layout->partitions.size(), 2U);
  const auto sequence_records = std::ranges::count_if(
      failures.entries(),
      [](const ParseFailure& failure) { return failure.descriptor == "VolumeDescriptorSequence"; });
  EXPECT_GT(sequence_records, 0);
  EXPECT_EQ(count_warnings(records, "volume descriptor sequence"), sequence_records);
}

// TU-17-84
TEST(VolumeProbeTest, RecordsTheReadErrorOfTheSkippedSession) {
  SessionHarness harness(second_session_volume().build(), two_sessions(3));
  harness.device.inject_read_error(kSecondSessionVrs, kMediumError);
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = harness.probe(failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_TRUE(layout->session.has_value());
  EXPECT_EQ(layout->session->number, 1U);
  EXPECT_TRUE(std::ranges::any_of(failures.entries(), [](const ParseFailure& failure) {
    return failure.error == ErrorCode::kDeviceIo && failure.action == FailureAction::kSkipped;
  }));
}

// TU-17-85
TEST(VolumeProbeTest, RecordsTheUnparsedAnchorWhenNoAnchorIsFound) {
  Harness harness(ImageBuilder{}.corrupt_crc_at(image::kDefaultAnchorLba).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_TRUE(has_failure(failures, ErrorCode::kBadTagCrc));
}

// TU-17-86
TEST(VolumeProbeTest, LogsTheUnparsedAnchorAtDebugWhenAnotherAnchorIsFound) {
  Harness harness(ImageBuilder{}
                      .with_extra_avdp_at(kMiddleAnchorLba)
                      .corrupt_crc_at(image::kDefaultAnchorLba)
                      .build());
  harness.logger.set_level(LogLevel::kDebug);
  auto sink = std::make_unique<MemorySink>(kFailureCapacity);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  const std::string candidate =
      "anchor candidate at LBA " + std::to_string(image::kDefaultAnchorLba);
  EXPECT_EQ(std::ranges::count_if(records.records(),
                                  [&candidate](const std::string& record) {
                                    return record.starts_with("DEBUG") &&
                                           record.find(candidate) != std::string::npos;
                                  }),
            1);
}

// TU-17-87
TEST(VolumeProbeTest, SkipsABlankRecognitionSector) {
  Harness harness(ImageBuilder{}.with_blank_vrs_sector().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  EXPECT_TRUE(has_identifier(*layout, "NSR03"));
  EXPECT_TRUE(has_identifier(*layout, "TEA01"));
  EXPECT_FALSE(std::ranges::any_of(
      layout->volume_recognition,
      [](const VolumeRecognitionEntry& entry) { return entry.lba == image::kVrsStartLba + 1; }));
}

// TU-17-88
TEST(VolumeProbeTest, StopsTheRecognitionScanBeforeTheAnchorPosition) {
  Harness harness(ImageBuilder{}.without_vrs().build());
  ParseFailureLog failures(kFailureCapacity);
  const std::uint64_t before = harness.statistics.snapshot().commands_issued;

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued - before, 240U);
}

// TU-17-89
TEST(VolumeProbeTest, StopsTheRecognitionScanBeforeTheSessionAnchorPosition) {
  SessionHarness harness(ImageBuilder{}
                             .with_total_blocks(kSessionImageBlocks)
                             .with_extra_avdp_at(kSecondSessionAnchor)
                             .build(),
                         two_sessions(3));
  ParseFailureLog failures(kFailureCapacity);
  const std::uint64_t before = harness.statistics.snapshot().commands_issued;

  const Result<VolumeLayout> result = harness.probe_session(failures, 2);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued - before, 240U);
}

// TU-17-90
TEST(VolumeProbeTest, RecordsUnknownSectorsUpToTheAnchorPositionWithoutATerminator) {
  Harness harness(ImageBuilder{}.without_terminator().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  const auto main_vds =
      std::ranges::find_if(layout->volume_recognition, [](const VolumeRecognitionEntry& entry) {
        return entry.lba == ImageBuilder::main_vds_lba_of(0);
      });
  ASSERT_NE(main_vds, layout->volume_recognition.end());
  EXPECT_TRUE(main_vds->identifier.starts_with("\\x00\\x03\\x00"));
  EXPECT_TRUE(main_vds->identifier.ends_with("\\x00"));
  EXPECT_TRUE(std::ranges::all_of(
      layout->volume_recognition,
      [](const VolumeRecognitionEntry& entry) { return entry.lba < image::kDefaultAnchorLba; }));
}

// TU-17-91
TEST(VolumeProbeTest, StopsTheRecognitionScanAtTheEndOfASmallSession) {
  constexpr std::uint64_t kSmallSessionBlocks = 200;
  constexpr std::uint32_t kSmallSessionLast = kSecondSessionStart + kSmallSessionBlocks - 1;
  constexpr std::uint32_t kThirdSessionStart = kSmallSessionLast + 1;
  MediaProfile media = two_sessions(3);
  media.tracks[1] = recorded_track(2, kSecondSessionStart, kSmallSessionBlocks);
  media.tracks.push_back(
      recorded_track(3, kThirdSessionStart, kSessionImageBlocks - kThirdSessionStart));
  SessionHarness harness(ImageBuilder{}
                             .with_total_blocks(kSessionImageBlocks)
                             .with_extra_vrs_at(kThirdSessionStart + 16)
                             .with_extra_avdp_at(kSmallSessionLast)
                             .build(),
                         media);
  ParseFailureLog failures(kFailureCapacity);
  const std::uint64_t before = harness.statistics.snapshot().commands_issued;

  const Result<VolumeLayout> result = harness.probe_session(failures, 2);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
  EXPECT_EQ(harness.statistics.snapshot().commands_issued - before,
            kSmallSessionLast + 1 - kSecondSessionVrs);
}

// TU-17-92
TEST(VolumeProbeTest, KeepsTheRecognitionSequenceWhenNoAnchorIsFound) {
  Harness harness(ImageBuilder{}.without_avdp().build());
  ParseFailureLog failures(kFailureCapacity);
  const MediaInfo media = media_of(harness);
  const RecordedRangeMap recorded(media);
  VolumeProbe probe(harness.lock, harness.logger);

  const Result<VolumeLayout> result = probe.probe(media, recorded, 1, failures);

  EXPECT_NE(result.error_if_failed(), nullptr);
  const VolumeLayout& attempt = probe.last_attempt();
  EXPECT_TRUE(has_identifier(attempt, "NSR03"));
  EXPECT_TRUE(attempt.stages.recognition);
  EXPECT_FALSE(attempt.stages.anchors);
  EXPECT_FALSE(attempt.stages.descriptors);
  EXPECT_FALSE(attempt.stages.partition_maps);
}

// TU-17-93
TEST(VolumeProbeTest, MarksEveryStageAsReadAfterASuccessfulProbe) {
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);
  const MediaInfo media = media_of(harness);
  const RecordedRangeMap recorded(media);
  VolumeProbe probe(harness.lock, harness.logger);

  const Result<VolumeLayout> result = probe.probe(media, recorded, 1, failures);

  ASSERT_NE(result.value_or_null(), nullptr);
  const VolumeStages& stages = probe.last_attempt().stages;
  EXPECT_TRUE(stages.recognition);
  EXPECT_TRUE(stages.anchors);
  EXPECT_TRUE(stages.descriptors);
  EXPECT_TRUE(stages.partition_maps);
}

// TU-17-94
TEST(VolumeProbeTest, ReadsNoStageForABlankMedium) {
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);
  MediaInfo media = media_of(harness);
  media.status = DiscStatus::kEmpty;
  const RecordedRangeMap recorded(media);
  VolumeProbe probe(harness.lock, harness.logger);

  const Result<VolumeLayout> result = probe.probe(media, recorded, 1, failures);

  EXPECT_NE(result.error_if_failed(), nullptr);
  const VolumeLayout& attempt = probe.last_attempt();
  EXPECT_TRUE(attempt.volume_recognition.empty());
  EXPECT_FALSE(attempt.stages.recognition);
  EXPECT_FALSE(attempt.stages.anchors);
  EXPECT_FALSE(attempt.stages.descriptors);
  EXPECT_FALSE(attempt.stages.partition_maps);
}

// TU-17-95
TEST(VolumeProbeTest, ReadsNothingFromANonBluRayMedium) {
  Harness harness(ImageBuilder{}.build());
  ParseFailureLog failures(kFailureCapacity);
  MediaInfo media = media_of(harness);
  media.type = MediaType::kDvd;
  const RecordedRangeMap recorded(media);
  VolumeProbe probe(harness.lock, harness.logger);
  RecordingAcceptance acceptance({});

  const Result<VolumeLayout> requested = probe.probe(media, recorded, 1, failures);
  const Result<VolumeLayout> chosen = probe.probe(media, recorded, failures, acceptance);

  for (const Result<VolumeLayout>* result : {&requested, &chosen}) {
    const Error* error = result->error_if_failed();
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
    EXPECT_EQ(error->detail, "not a Blu-ray disc");
  }
  EXPECT_EQ(harness.statistics.snapshot().commands_issued, 0U);
}

PartitionEntry partition_with(PartitionMapKind kind, std::uint64_t free_blocks) {
  PartitionEntry entry;
  entry.kind = kind;
  entry.free_blocks = free_blocks;
  return entry;
}

// TU-17-96
TEST(VolumeProbeTest, ReportsUnknownFreeSpaceForAPhysicalPartition) {
  // Given
  const std::vector<PartitionEntry> partitions{
      partition_with(PartitionMapKind::kPhysical, kUnknownFreeSpace),
      partition_with(PartitionMapKind::kMetadata, 0)};

  // When / Then
  EXPECT_TRUE(has_unknown_free_space(partitions));
}

// TU-17-97
TEST(VolumeProbeTest, IgnoresUnknownFreeSpaceOfTheMetadataPartition) {
  // Given
  const std::vector<PartitionEntry> partitions{
      partition_with(PartitionMapKind::kPhysical, 10),
      partition_with(PartitionMapKind::kMetadata, kUnknownFreeSpace)};

  // When / Then
  EXPECT_FALSE(has_unknown_free_space(partitions));
}

// TU-17-98
TEST(VolumeProbeTest, ReportsNoUnknownFreeSpaceWhenEveryValueIsKnown) {
  // Given
  const std::vector<PartitionEntry> partitions{partition_with(PartitionMapKind::kPhysical, 10),
                                               partition_with(PartitionMapKind::kMetadata, 0)};

  // When / Then
  EXPECT_FALSE(has_unknown_free_space(partitions));
}

constexpr std::uint32_t kReadOnlyAccess = 1;
constexpr std::uint32_t kOverwritableAccess = 4;
constexpr std::uint16_t kOverwritableNumber = 0;
constexpr std::uint16_t kReadOnlyNumber = 1;
constexpr PartitionRef kReadOnlyRef = 2;

std::unique_ptr<PartitionDescriptor> partition_descriptor(std::uint16_t number,
                                                          std::uint32_t access_type,
                                                          std::uint32_t start,
                                                          std::uint32_t length) {
  auto descriptor = std::make_unique<PartitionDescriptor>(DescriptorTag{});
  descriptor->partition_number = number;
  descriptor->access_type = access_type;
  descriptor->starting_location = start;
  descriptor->length = length;
  return descriptor;
}

std::vector<std::unique_ptr<PartitionDescriptor>> two_partitions(std::uint32_t first_access,
                                                                 std::uint32_t second_access) {
  std::vector<std::unique_ptr<PartitionDescriptor>> descriptors;
  descriptors.push_back(partition_descriptor(kOverwritableNumber, first_access, 80, 620));
  descriptors.push_back(partition_descriptor(kReadOnlyNumber, second_access, 700, 300));
  return descriptors;
}

const std::unordered_map<std::uint16_t, PartitionRef> kReferences{{kOverwritableNumber, 0},
                                                                  {kReadOnlyNumber, kReadOnlyRef}};

// TU-17-99
TEST(VolumeProbeTest, FindsTheReadOnlyPartitionOfTheTwoPartitionVolume) {
  const auto descriptors = two_partitions(kOverwritableAccess, kReadOnlyAccess);

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, kReferences),
            std::optional<PartitionRef>{kReadOnlyRef});
}

// TU-17-100
TEST(VolumeProbeTest, FindsTheReadOnlyPartitionRecordedFirstAtTheLowerLba) {
  std::vector<std::unique_ptr<PartitionDescriptor>> descriptors;
  descriptors.push_back(partition_descriptor(kReadOnlyNumber, kReadOnlyAccess, 80, 320));
  descriptors.push_back(partition_descriptor(kOverwritableNumber, kOverwritableAccess, 400, 600));

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, kReferences),
            std::optional<PartitionRef>{kReadOnlyRef});
}

// TU-17-101
TEST(VolumeProbeTest, FindsNoReadOnlyPartitionWithASinglePartition) {
  std::vector<std::unique_ptr<PartitionDescriptor>> descriptors;
  descriptors.push_back(partition_descriptor(kOverwritableNumber, kOverwritableAccess, 80, 920));

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, kReferences), std::nullopt);
}

// TU-17-102
TEST(VolumeProbeTest, FindsNoReadOnlyPartitionWithThreePartitions) {
  auto descriptors = two_partitions(kOverwritableAccess, kReadOnlyAccess);
  descriptors.push_back(partition_descriptor(2, kReadOnlyAccess, 1000, 100));

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, kReferences), std::nullopt);
}

// TU-17-103
TEST(VolumeProbeTest, UsesTheFirstRecordedDescriptorOfARepeatedPartitionNumber) {
  auto descriptors = two_partitions(kOverwritableAccess, kReadOnlyAccess);
  descriptors.push_back(partition_descriptor(kOverwritableNumber, kReadOnlyAccess, 2000, 100));

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, kReferences),
            std::optional<PartitionRef>{kReadOnlyRef});
}

// TU-17-104
TEST(VolumeProbeTest, FindsNoReadOnlyPartitionWhenBothAreOverwritable) {
  const auto descriptors = two_partitions(kOverwritableAccess, kOverwritableAccess);

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, kReferences), std::nullopt);
}

// TU-17-105
TEST(VolumeProbeTest, FindsNoReadOnlyPartitionWhenBothAreReadOnly) {
  const auto descriptors = two_partitions(kReadOnlyAccess, kReadOnlyAccess);

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, kReferences), std::nullopt);
}

// TU-17-106
TEST(VolumeProbeTest, FindsNoReadOnlyPartitionWhenTheRangesOverlap) {
  std::vector<std::unique_ptr<PartitionDescriptor>> descriptors;
  descriptors.push_back(partition_descriptor(kOverwritableNumber, kOverwritableAccess, 80, 620));
  descriptors.push_back(partition_descriptor(kReadOnlyNumber, kReadOnlyAccess, 600, 400));

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, kReferences), std::nullopt);
}

// TU-17-107
TEST(VolumeProbeTest, FindsNoReadOnlyPartitionWhenTheMetadataMapPointsAtTheReadOnlyOne) {
  const auto descriptors = two_partitions(kOverwritableAccess, kReadOnlyAccess);

  EXPECT_EQ(find_read_only_partition(descriptors, kReadOnlyNumber, kReferences), std::nullopt);
}

// TU-17-108
TEST(VolumeProbeTest, FindsNoReadOnlyPartitionWithoutAPartitionMapForIt) {
  const auto descriptors = two_partitions(kOverwritableAccess, kReadOnlyAccess);
  const std::unordered_map<std::uint16_t, PartitionRef> references{{kOverwritableNumber, 0}};

  EXPECT_EQ(find_read_only_partition(descriptors, kOverwritableNumber, references), std::nullopt);
}

// TU-17-109
TEST(VolumeProbeTest, RecordsTheReadOnlyPartitionInTheMetadataPartitionMap) {
  Harness harness(ImageBuilder{}.with_second_partition(kReadOnlyAccess).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_EQ(layout->partitions.size(), 3U);
  const std::optional<MetadataPartitionMapPayload>& payload =
      layout->partitions[1].metadata_payload;
  ASSERT_TRUE(payload.has_value());
  EXPECT_EQ(payload->read_only_partition, std::optional<PartitionRef>{kReadOnlyRef});
}

// TU-17-111
TEST(VolumeProbeTest, CarriesTheAccessTypeAndTheUnallocatedSpaceBitmapOfThePartition) {
  constexpr std::uint32_t kOverwritable = 4;
  Harness harness(ImageBuilder{}
                      .with_partition_access_type(kOverwritable)
                      .with_unallocated_space(0, 4096)
                      .build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_FALSE(layout->partitions.empty());
  for (const PartitionEntry& entry : layout->partitions) {
    EXPECT_EQ(entry.access_type, kOverwritable);
    EXPECT_TRUE(entry.has_unallocated_space_bitmap);
    EXPECT_FALSE(entry.has_unallocated_space_table);
  }
}

// TU-17-112
TEST(VolumeProbeTest, CarriesTheUnallocatedSpaceTableOfThePartition) {
  Harness harness(ImageBuilder{}.with_unallocated_space(2048, 0).build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  ASSERT_FALSE(layout->partitions.empty());
  for (const PartitionEntry& entry : layout->partitions) {
    EXPECT_TRUE(entry.has_unallocated_space_table);
  }
}

// TU-17-113
TEST(VolumeProbeTest, CarriesThePositionOfTheUnallocatedSpaceBitmap) {
  Harness harness(ImageBuilder{}.with_space_bitmaps().build());
  ParseFailureLog failures(kFailureCapacity);

  const Result<VolumeLayout> result = run_probe(harness, failures);

  const VolumeLayout* layout = result.value_or_null();
  ASSERT_NE(layout, nullptr);
  const auto physical =
      std::ranges::find(layout->partitions, PartitionMapKind::kPhysical, &PartitionEntry::kind);
  ASSERT_NE(physical, layout->partitions.end());
  EXPECT_EQ(physical->unallocated_space_bitmap_block,
            image::kSpaceBitmapLba - image::kPartitionStartLba);
}

}  // namespace
}  // namespace rurifs
