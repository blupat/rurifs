#include "rurifs/udf/free_space_reader.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/block/chunk.hpp"
#include "rurifs/block/metadata_prefetcher.hpp"
#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/block/retrying_block_reader.hpp"
#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/media_probe.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/disc_layout.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/logical_formatter.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/fixture/bdr_volume.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kDiscBlocks = 550240;
constexpr std::uint16_t kProfileBdRe = 0x0043;
constexpr std::size_t kFailureCapacity = 16;
constexpr std::uint32_t kAlwaysFail = 1000;
const SenseData kMediumError{kSenseKeyMediumError, 0x11, 0x00};

void no_sleep(std::chrono::milliseconds /*duration*/) {}

ImageOpticalDevice::Config config_of() {
  ImageOpticalDevice::Config config;
  config.max_transfer_blocks = 128;
  config.media.current_profile = kProfileBdRe;
  config.media.disc_status = 0;
  config.media.last_session_state = 0;
  config.media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  return config;
}

FormatIdentity identity() {
  FormatIdentity value;
  value.recording_time = Timestamp{.type_and_timezone = 0x1000,
                                   .year = 2026,
                                   .month = 11,
                                   .day = 14,
                                   .hour = 12,
                                   .minute = 0,
                                   .second = 0,
                                   .centiseconds = 0,
                                   .hundreds_of_microseconds = 0,
                                   .microseconds = 0};
  value.volume_set_time = 0x12345678;
  return value;
}

// rurifs-format の論理フォーマットで仮想 BD-RE をフォーマットし、VolumeProbe が返した
// PartitionEntry を書き換えて FreeSpaceReader に読ませる。
class Harness {
 public:
  Harness()
      : device_(kDiscBlocks, config_of()),
        lock_(device_, statistics_, logger_),
        block_reader_(statistics_, logger_, RetryingBlockReader::Config{}, no_sleep) {}

  [[nodiscard]] bool prepare() {
    if (!format()) {
      return false;
    }
    const Result<MediaInfo> media = identify_media(lock_, logger_);
    const MediaInfo* identified = media.value_or_null();
    if (identified == nullptr) {
      return false;
    }
    range_.emplace(*identified);
    {
      DeviceSession session = lock_.begin_session("refresh");
      const Result<void> refreshed = range_->refresh(session);
      if (refreshed.error_if_failed() != nullptr) {
        return false;
      }
    }
    ParseFailureLog probe_failures(kFailureCapacity);
    VolumeProbe probe(lock_, logger_);
    Result<VolumeLayout> layout = probe.probe(*identified, *range_, 1, probe_failures);
    VolumeLayout* probed = layout.value_or_null();
    if (probed == nullptr) {
      return false;
    }
    entries = std::move(probed->partitions);
    const Result<DiscLayout> disc = compute_disc_layout(MediaType::kBdRe, kDiscBlocks);
    if (disc.value_or_null() == nullptr) {
      return false;
    }
    disc_layout = *disc.value_or_null();
    return true;
  }

  [[nodiscard]] std::optional<FreeSpace> read() {
    PartitionMapper mapper(entries);
    const ChunkSize chunk = ChunkSize::from_bytes(kEccBlockSize);
    const Result<TransferUnit> transfer = TransferUnit::create(chunk, 128);
    MetadataPrefetcher prefetcher(lock_, *range_, block_reader_, statistics_, chunk,
                                  *transfer.value_or_null());
    AllocationDescriptorReader descriptors(prefetcher, mapper, logger_);
    FreeSpaceReader reader(prefetcher, mapper, descriptors);
    return reader.read(failures);
  }

  // Metadata Partition を解決した PartitionMapper で読む。
  [[nodiscard]] std::optional<FreeSpace> read_after_resolving() {
    PartitionMapper mapper(entries);
    const ChunkSize chunk = ChunkSize::from_bytes(kEccBlockSize);
    const Result<TransferUnit> transfer = TransferUnit::create(chunk, 128);
    MetadataPrefetcher prefetcher(lock_, *range_, block_reader_, statistics_, chunk,
                                  *transfer.value_or_null());
    AllocationDescriptorReader descriptors(prefetcher, mapper, logger_);
    const Result<void> resolved =
        mapper.resolve_metadata(prefetcher, descriptors, failures, logger_);
    if (resolved.error_if_failed() != nullptr) {
      return std::nullopt;
    }
    FreeSpaceReader reader(prefetcher, mapper, descriptors);
    return reader.read(failures);
  }

  [[nodiscard]] PartitionEntry& physical() {
    return *std::ranges::find(entries, PartitionMapKind::kPhysical, &PartitionEntry::kind);
  }

  [[nodiscard]] PartitionEntry& metadata() {
    return *std::ranges::find(entries, PartitionMapKind::kMetadata, &PartitionEntry::kind);
  }

  [[nodiscard]] MetadataPartitionMapPayload& payload() { return *metadata().metadata_payload; }

  void fail_reads_at(Lba lba) {
    device_.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                             .lba = lba,
                                             .skip_count = 0,
                                             .fire_count = kAlwaysFail,
                                             .sense = kMediumError});
  }

  // ECC ブロックを読み、changer で書き換えて書き戻す
  template <typename Changer>
  void rewrite_ecc_block(Lba first_lba, Changer changer) {
    std::vector<std::byte> bytes(kEccBlockSize);
    DeviceSession session = lock_.begin_session("rewrite");
    const Result<std::size_t> read = session.read10(first_lba, kLogicalBlocksPerEccBlock, bytes);
    ASSERT_NE(read.value_or_null(), nullptr);
    changer(bytes);
    const Result<void> written = session.write12(first_lba, bytes);
    ASSERT_EQ(written.error_if_failed(), nullptr);
  }

  std::vector<PartitionEntry> entries;
  DiscLayout disc_layout;
  ParseFailureLog failures{kFailureCapacity};

 private:
  [[nodiscard]] bool format() {
    DeviceSession session = lock_.begin_session("format");
    const Result<void> started = session.format_unit();
    if (started.error_if_failed() != nullptr) {
      return false;
    }
    bool in_progress = true;
    while (in_progress) {
      const Result<DriveSense> sense = session.request_sense();
      if (sense.value_or_null() == nullptr) {
        return false;
      }
      in_progress = is_format_in_progress(sense.value_or_null()->sense);
    }
    const Result<void> formatted = LogicalFormatter::format(session, MediaType::kBdRe, identity());
    return formatted.error_if_failed() == nullptr;
  }

  ImageOpticalDevice device_;
  Statistics statistics_;
  Logger logger_;
  DeviceIoLock lock_;
  RetryingBlockReader block_reader_;
  std::optional<RecordedRangeMap> range_;
};

void expect_one_failure(const ParseFailureLog& failures, std::string_view descriptor,
                        std::optional<ErrorCode> error = std::nullopt) {
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].descriptor, descriptor);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kContinued);
  if (error.has_value()) {
    EXPECT_EQ(failures.entries()[0].error, *error);
  }
}

// TU-81-01
TEST(FreeSpaceReaderTest, ReadsTheFreeSpaceTheFormatterRecorded) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());

  const std::optional<FreeSpace> space = harness.read();

  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->physical.free_ecc_blocks() * kLogicalBlocksPerEccBlock,
            harness.physical().free_blocks);
}

// TU-81-02
TEST(FreeSpaceReaderTest, ReadsTheFreeSpaceOfTheMetadataPartition) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());

  const std::optional<FreeSpace> space = harness.read();

  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->metadata.free_ecc_blocks(),
            (harness.disc_layout.metadata_extent_blocks / kLogicalBlocksPerEccBlock) - 1);
  EXPECT_EQ(space->metadata_alignment_blocks, harness.payload().alignment_unit_size);
}

// TU-81-03
TEST(FreeSpaceReaderTest, ReturnsNothingWithoutAnUnallocatedSpaceBitmap) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.physical().has_unallocated_space_bitmap = false;

  EXPECT_FALSE(harness.read().has_value());
  EXPECT_EQ(harness.failures.total(), 0U);
}

// TU-81-04
TEST(FreeSpaceReaderTest, ReturnsNothingWithoutAMetadataBitmapFile) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.payload().metadata_bitmap_file_icb = std::nullopt;

  EXPECT_FALSE(harness.read().has_value());
  EXPECT_EQ(harness.failures.total(), 0U);
}

// TU-81-05
TEST(FreeSpaceReaderTest, ReturnsNothingWithoutAMetadataPartition) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  std::erase_if(harness.entries, [](const PartitionEntry& entry) {
    return entry.kind == PartitionMapKind::kMetadata;
  });

  EXPECT_FALSE(harness.read().has_value());
  EXPECT_EQ(harness.failures.total(), 0U);
}

// TU-81-06
TEST(FreeSpaceReaderTest, ReturnsNothingWithoutThePhysicalPartition) {
  constexpr PartitionRef kNoPartition = 9;
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.payload().metadata_file_icb.partition_reference_number = kNoPartition;

  EXPECT_FALSE(harness.read().has_value());
  EXPECT_EQ(harness.failures.total(), 0U);
}

// TU-81-07
TEST(FreeSpaceReaderTest, RecordsAnUnallocatedSpaceBitmapOutsideThePartition) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.physical().unallocated_space_bitmap_block =
      static_cast<std::uint32_t>(harness.physical().length_blocks);

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "SpaceBitmap");
}

// TU-81-08
TEST(FreeSpaceReaderTest, RecordsAnUnreadableUnallocatedSpaceBitmap) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.fail_reads_at(harness.physical().starting_location);

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "SpaceBitmap", ErrorCode::kDeviceIo);
}

// TU-81-09
TEST(FreeSpaceReaderTest, RecordsAnUnallocatedSpaceBitmapBeyondTheRecordedRange) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  PartitionEntry& physical = harness.physical();
  physical.length_blocks = kDiscBlocks * 2;
  physical.unallocated_space_bitmap_block =
      static_cast<std::uint32_t>(kDiscBlocks - physical.starting_location);

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "SpaceBitmap", ErrorCode::kCorruptExtentList);
}

// TU-81-10
TEST(FreeSpaceReaderTest, RecordsAnotherDescriptorAtTheUnallocatedSpaceBitmap) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.physical().unallocated_space_bitmap_block =
      harness.payload().metadata_file_icb.logical_block_number;

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "SpaceBitmap", ErrorCode::kUnknownDescriptor);
}

// TU-81-11
TEST(FreeSpaceReaderTest, RecordsAnUnallocatedSpaceBitmapWithTooFewBits) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.physical().length_blocks += kLogicalBlocksPerEccBlock;

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "SpaceBitmap", ErrorCode::kTruncatedDescriptor);
}

// TU-81-12
TEST(FreeSpaceReaderTest, RecordsAnUnparsableUnallocatedSpaceBitmap) {
  constexpr std::size_t kTagChecksum = 4;
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.rewrite_ecc_block(
      harness.physical().starting_location,
      [](std::vector<std::byte>& bytes) { bytes[kTagChecksum] ^= std::byte{1}; });

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "SpaceBitmap");
}

// TU-81-13
TEST(FreeSpaceReaderTest, RecordsAMetadataBitmapFileOutsideThePartition) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.payload().metadata_bitmap_file_icb->logical_block_number =
      static_cast<std::uint32_t>(harness.physical().length_blocks);

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "MetadataBitmap");
}

// TU-81-14
TEST(FreeSpaceReaderTest, RecordsAnUnreadableMetadataFile) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.fail_reads_at(harness.physical().starting_location +
                        harness.payload().metadata_file_icb.logical_block_number);

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "MetadataBitmap", ErrorCode::kDeviceIo);
}

// TU-81-15
TEST(FreeSpaceReaderTest, RecordsAnUnreadableMetadataBitmap) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.fail_reads_at(harness.physical().starting_location +
                        harness.disc_layout.metadata_bitmap_sbd_block);

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "MetadataBitmap", ErrorCode::kDeviceIo);
}

// TU-81-16
TEST(FreeSpaceReaderTest, RecordsAMetadataBitmapFileWithoutASpaceBitmap) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  *harness.payload().metadata_bitmap_file_icb = harness.payload().metadata_mirror_file_icb;

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "MetadataBitmap");
}

// TU-81-17
TEST(FreeSpaceReaderTest, ReturnsNothingWithoutAMetadataPartitionMapPayload) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.metadata().metadata_payload = std::nullopt;

  EXPECT_FALSE(harness.read().has_value());
  EXPECT_EQ(harness.failures.total(), 0U);
}

// TU-81-18
TEST(FreeSpaceReaderTest, RecordsAMetadataBitmapFileWithoutRecordedExtents) {
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  const std::uint32_t cluster = harness.disc_layout.metadata_file_block;
  const std::uint32_t empty_block = cluster + 2;
  harness.rewrite_ecc_block(
      harness.physical().starting_location + cluster, [empty_block](std::vector<std::byte>& bytes) {
        image::FileEntryParams params;
        params.tag_location = empty_block;
        params.file_type = 252;
        const std::vector<std::byte> entry = image::build_file_entry(params);
        std::ranges::copy(entry, bytes.begin() + std::ptrdiff_t{2} * kLogicalBlockSize);
      });
  harness.payload().metadata_bitmap_file_icb->logical_block_number = empty_block;

  EXPECT_FALSE(harness.read().has_value());
  expect_one_failure(harness.failures, "MetadataBitmap", ErrorCode::kCorruptExtentList);
}

// TU-81-19
TEST(FreeSpaceReaderTest, ReportsWhereTheMetadataBitmapIsRecorded) {
  // Given
  Harness harness;
  ASSERT_TRUE(harness.prepare());

  // When
  const std::optional<FreeSpace> space = harness.read();

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->metadata_bitmap_lba,
            harness.physical().starting_location + harness.disc_layout.metadata_bitmap_sbd_block);
  EXPECT_EQ(space->metadata_bitmap_blocks, 1U);
}

// TU-81-20
TEST(FreeSpaceReaderTest, TakesTheMetadataFileWhenTheMirrorMatches) {
  // Given
  Harness harness;
  ASSERT_TRUE(harness.prepare());

  // When
  const std::optional<FreeSpace> space = harness.read();

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->metadata_source, MetadataEntry::kMetadataFile);
  EXPECT_FALSE(space->should_rebuild_metadata_copy);
}

// TU-81-21
TEST(FreeSpaceReaderTest, RebuildsAnUnreadableMirrorWithoutRecordingIt) {
  // Given
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.fail_reads_at(harness.physical().starting_location +
                        harness.payload().metadata_mirror_file_icb.logical_block_number);

  // When
  const std::optional<FreeSpace> space = harness.read();

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_TRUE(space->should_rebuild_metadata_copy);
  EXPECT_EQ(harness.failures.total(), 0U);
}

// TU-81-22
TEST(FreeSpaceReaderTest, RebuildsAMirrorWithOtherExtents) {
  // Given
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  harness.payload().metadata_mirror_file_icb = *harness.payload().metadata_bitmap_file_icb;

  // When
  const std::optional<FreeSpace> space = harness.read();

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_TRUE(space->should_rebuild_metadata_copy);
}

// TU-81-23
TEST(FreeSpaceReaderTest, TakesTheMirrorWhenTheMetadataPartitionWasMappedFromIt) {
  // Given
  Harness harness;
  ASSERT_TRUE(harness.prepare());
  constexpr std::size_t kTagChecksum = 4;
  harness.rewrite_ecc_block(
      harness.physical().starting_location +
          harness.payload().metadata_file_icb.logical_block_number,
      [](std::vector<std::byte>& bytes) { bytes[kTagChecksum] ^= std::byte{1}; });

  // When
  const std::optional<FreeSpace> space = harness.read_after_resolving();

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->metadata_source, MetadataEntry::kMirror);
  EXPECT_TRUE(space->should_rebuild_metadata_copy);
  EXPECT_EQ(harness.failures.total(), 1U);
}

// 物理フォーマットと論理フォーマットを終えた仮想 BD-R を、Metadata Partition を
// 解決せずに FreeSpaceReader に読ませる。
std::optional<FreeSpace> read_bdr(fixture::BdrVolume& volume,
                                  std::span<const PartitionEntry> partitions,
                                  ParseFailureLog& failures, bool resolves_metadata = false) {
  Statistics statistics;
  Logger logger;
  RetryingBlockReader block_reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep);
  const Result<MediaInfo> media = identify_media(volume.lock(), logger);
  const MediaInfo* identified = media.value_or_null();
  if (identified == nullptr) {
    return std::nullopt;
  }
  RecordedRangeMap range(*identified);
  {
    DeviceSession session = volume.lock().begin_session("refresh");
    const Result<void> refreshed = range.refresh(session);
    if (refreshed.error_if_failed() != nullptr) {
      return std::nullopt;
    }
  }
  PartitionMapper mapper({partitions.begin(), partitions.end()});
  const ChunkSize chunk = ChunkSize::from_bytes(kEccBlockSize);
  const Result<TransferUnit> transfer = TransferUnit::create(chunk, 128);
  MetadataPrefetcher prefetcher(volume.lock(), range, block_reader, statistics, chunk,
                                *transfer.value_or_null());
  AllocationDescriptorReader descriptors(prefetcher, mapper, logger);
  if (resolves_metadata) {
    const Result<void> resolved =
        mapper.resolve_metadata(prefetcher, descriptors, failures, logger);
    if (resolved.error_if_failed() != nullptr) {
      return std::nullopt;
    }
  }
  FreeSpaceReader reader(prefetcher, mapper, descriptors);
  return reader.read(failures);
}

// TU-81-24
TEST(FreeSpaceReaderTest, ReadsTheWriteOnceSpaceOfAPseudoOverwritablePartition) {
  // Given
  fixture::BdrVolume volume;
  const std::optional<fixture::Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  ParseFailureLog failures{kFailureCapacity};

  // When
  const std::optional<FreeSpace> space = read_bdr(volume, mounted->layout.partitions, failures);

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->physical.block_count(), mounted->free_space.physical.block_count());
  EXPECT_EQ(space->metadata.block_count(), mounted->free_space.metadata.block_count());
  EXPECT_EQ(space->metadata_last_lba, mounted->metadata_last);
  EXPECT_EQ(space->metadata_source, MetadataEntry::kMetadataFile);
  EXPECT_FALSE(space->should_rebuild_metadata_copy);
  EXPECT_EQ(failures.total(), 0U);
}

// TU-81-25
TEST(FreeSpaceReaderTest, RecordsAnUnresolvableMetadataFileOfAPseudoOverwritablePartition) {
  // Given
  fixture::BdrVolume volume;
  const std::optional<fixture::Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  const PartitionEntry& physical = mounted->layout.partitions.front();
  const Lba entry_lba =
      physical.starting_location +
      mounted->layout.partitions.back().metadata_payload->metadata_file_icb.logical_block_number;
  {
    std::vector<std::byte> bytes(kEccBlockSize);
    DeviceSession session = volume.lock().begin_session("rewrite");
    const Result<std::size_t> read = session.read10(entry_lba, kLogicalBlocksPerEccBlock, bytes);
    ASSERT_NE(read.value_or_null(), nullptr);
    constexpr std::size_t kTagChecksum = 4;
    bytes[kTagChecksum] ^= std::byte{1};
    const Result<void> written = session.write12(entry_lba, bytes);
    ASSERT_EQ(written.error_if_failed(), nullptr);
  }
  ParseFailureLog failures{kFailureCapacity};

  // When
  const std::optional<FreeSpace> space = read_bdr(volume, mounted->layout.partitions, failures);

  // Then
  EXPECT_FALSE(space.has_value());
  expect_one_failure(failures, "MetadataFile");
}

// TU-81-26
TEST(FreeSpaceReaderTest, AsksToRewriteTheMetadataFileWhenTheMirrorIsTheSourceOnABdR) {
  // Given
  fixture::BdrVolume volume;
  const std::optional<fixture::Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  const PartitionEntry& physical = mounted->layout.partitions.front();
  const Lba entry_lba =
      physical.starting_location +
      mounted->layout.partitions.back().metadata_payload->metadata_file_icb.logical_block_number;
  {
    std::vector<std::byte> bytes(kEccBlockSize);
    DeviceSession session = volume.lock().begin_session("rewrite");
    const Result<std::size_t> read = session.read10(entry_lba, kLogicalBlocksPerEccBlock, bytes);
    ASSERT_NE(read.value_or_null(), nullptr);
    constexpr std::size_t kTagChecksum = 4;
    bytes[kTagChecksum] ^= std::byte{1};
    const Result<void> written = session.write12(entry_lba, bytes);
    ASSERT_EQ(written.error_if_failed(), nullptr);
  }
  ParseFailureLog failures{kFailureCapacity};

  // When
  const std::optional<FreeSpace> space =
      read_bdr(volume, mounted->layout.partitions, failures, true);

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->metadata_source, MetadataEntry::kMirror);
  EXPECT_TRUE(space->should_rebuild_metadata_copy);
}

// TU-81-27
TEST(FreeSpaceReaderTest, AsksToRewriteABrokenMirrorOnABdR) {
  // Given
  fixture::BdrVolume volume;
  const std::optional<fixture::Mounted> mounted = volume.mount();
  ASSERT_TRUE(mounted.has_value());
  const PartitionEntry& physical = mounted->layout.partitions.front();
  const Lba entry_lba = physical.starting_location +
                        mounted->layout.partitions.back()
                            .metadata_payload->metadata_mirror_file_icb.logical_block_number;
  {
    std::vector<std::byte> bytes(kEccBlockSize);
    DeviceSession session = volume.lock().begin_session("rewrite");
    const Result<std::size_t> read = session.read10(entry_lba, kLogicalBlocksPerEccBlock, bytes);
    ASSERT_NE(read.value_or_null(), nullptr);
    constexpr std::size_t kTagChecksum = 4;
    bytes[kTagChecksum] ^= std::byte{1};
    const Result<void> written = session.write12(entry_lba, bytes);
    ASSERT_EQ(written.error_if_failed(), nullptr);
  }
  ParseFailureLog failures{kFailureCapacity};

  // When
  const std::optional<FreeSpace> space = read_bdr(volume, mounted->layout.partitions, failures);

  // Then
  ASSERT_TRUE(space.has_value());
  EXPECT_EQ(space->metadata_source, MetadataEntry::kMetadataFile);
  EXPECT_TRUE(space->should_rebuild_metadata_copy);
  EXPECT_EQ(failures.total(), 0U);
}

}  // namespace
}  // namespace rurifs
