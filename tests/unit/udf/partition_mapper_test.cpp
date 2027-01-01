#include "rurifs/udf/partition_mapper.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

LogicalBlockAddress make_addr(std::uint32_t block, PartitionRef partition) {
  LogicalBlockAddress address;
  address.logical_block_number = block;
  address.partition_reference_number = partition;
  return address;
}

PartitionEntry physical_entry(PartitionRef ref, Lba start, std::uint64_t length) {
  return PartitionEntry{.reference_number = ref,
                        .kind = PartitionMapKind::kPhysical,
                        .starting_location = start,
                        .length_blocks = length,
                        .free_blocks = 0,
                        .metadata_payload = std::nullopt};
}

PartitionEntry sparable_entry(PartitionRef ref, Lba start, std::uint64_t length) {
  return PartitionEntry{.reference_number = ref,
                        .kind = PartitionMapKind::kSparable,
                        .starting_location = start,
                        .length_blocks = length,
                        .free_blocks = 0,
                        .metadata_payload = std::nullopt};
}

// TU-34-01
TEST(PartitionMapperTest, ResolvesAPhysicalPartition) {
  const PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});

  const Result<Lba> result = mapper.to_physical(make_addr(10, 0));

  const Lba* physical = result.value_or_null();
  ASSERT_NE(physical, nullptr);
  EXPECT_EQ(*physical, 1010U);
}

// TU-34-02
TEST(PartitionMapperTest, RejectsASparablePartition) {
  const PartitionMapper mapper(std::vector<PartitionEntry>{sparable_entry(0, 2000, 500)});

  const Result<Lba> result = mapper.to_physical(make_addr(5, 0));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-34-03
TEST(PartitionMapperTest, FailsForAnUnknownPartitionReference) {
  const PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});

  const Result<Lba> result = mapper.to_physical(make_addr(0, 7));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-04
TEST(PartitionMapperTest, FailsWhenTheBlockNumberExceedsThePartitionLength) {
  const PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});

  const Result<Lba> result = mapper.to_physical(make_addr(500, 0));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-05
TEST(PartitionMapperTest, FailsForAVirtualPartition) {
  const PartitionEntry entry{.reference_number = 0,
                             .kind = PartitionMapKind::kVirtual,
                             .starting_location = 0,
                             .length_blocks = 100,
                             .free_blocks = 0,
                             .metadata_payload = std::nullopt};
  const PartitionMapper mapper(std::vector<PartitionEntry>{entry});

  const Result<Lba> result = mapper.to_physical(make_addr(1, 0));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-34-06
TEST(PartitionMapperTest, FailsForAMetadataPartitionBeforeItIsResolved) {
  const PartitionEntry entry{.reference_number = 0,
                             .kind = PartitionMapKind::kMetadata,
                             .starting_location = 0,
                             .length_blocks = 100,
                             .free_blocks = 0,
                             .metadata_payload = std::nullopt};
  const PartitionMapper mapper(std::vector<PartitionEntry>{entry});

  const Result<Lba> result = mapper.to_physical(make_addr(1, 0));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-34-07
TEST(PartitionMapperTest, EntriesReturnsWhatWasConstructedWith) {
  const PartitionMapper mapper(
      std::vector<PartitionEntry>{physical_entry(0, 1000, 500), sparable_entry(1, 2000, 500)});

  const std::span<const PartitionEntry> entries = mapper.entries();

  ASSERT_EQ(entries.size(), 2U);
  EXPECT_EQ(entries[0].reference_number, 0U);
  EXPECT_EQ(entries[1].reference_number, 1U);
}

constexpr std::uint64_t kTotalBlocks = 64;
constexpr Lba kPartitionStart = 8;
constexpr PartitionRef kPhysicalRef = 0;
constexpr PartitionRef kMetadataRef = 1;

// Physical Partition 内の Logical Block Number。
constexpr std::uint32_t kMetadataFileIcbLb = 2;
constexpr std::uint32_t kMirrorFileIcbLb = 3;
constexpr std::uint32_t kMetadataDataLb = 4;  // 2 ブロック (4, 5)
constexpr std::uint32_t kMirrorDataLb = 6;    // 2 ブロック (6, 7)
constexpr std::uint32_t kUnrecordedDataLb = 9;

constexpr std::uint64_t kMetadataFileLength = std::uint64_t{2} * kLogicalBlockSize;

void no_sleep(std::chrono::milliseconds /*duration*/) {}

constexpr std::uint32_t physical_of(std::uint32_t logical_block_number) {
  return static_cast<std::uint32_t>(kPartitionStart) + logical_block_number;
}

std::vector<PartitionEntry> partitions_with_metadata(bool duplicate_metadata_flag) {
  const MetadataPartitionMapPayload payload{
      .metadata_file_icb = make_addr(kMetadataFileIcbLb, kPhysicalRef),
      .metadata_mirror_file_icb = make_addr(kMirrorFileIcbLb, kPhysicalRef),
      .metadata_bitmap_file_icb = std::nullopt,
      .allocation_unit_size = 1,
      .alignment_unit_size = 1,
      .duplicate_metadata_flag = duplicate_metadata_flag,
      .read_only_partition = std::nullopt};
  return std::vector<PartitionEntry>{
      physical_entry(kPhysicalRef, kPartitionStart, kTotalBlocks - kPartitionStart),
      PartitionEntry{.reference_number = kMetadataRef,
                     .kind = PartitionMapKind::kMetadata,
                     .starting_location = 0,
                     .length_blocks = 2,
                     .free_blocks = 0,
                     .metadata_payload = payload}};
}

ImageOpticalDevice::Config image_config(std::optional<Lba> last_recorded) {
  if (!last_recorded.has_value()) {
    return ImageOpticalDevice::Config{};
  }
  return ImageOpticalDevice::Config{.max_transfer_blocks = 128,
                                    .media = MediaProfile{.current_profile = 0x0041,  // BD-R
                                                          .last_recorded_address = *last_recorded,
                                                          .last_recorded_valid = true,
                                                          .unrecorded_start = std::nullopt,
                                                          .tracks = {}}};
}

struct Harness {
  Harness(std::vector<std::byte> image, std::vector<PartitionEntry> entries,
          std::optional<Lba> last_recorded = std::nullopt)
      : device(std::move(image), image_config(last_recorded)),
        lock(device, statistics, logger),
        range(MediaInfo{.type = last_recorded.has_value() ? MediaType::kBdR : MediaType::kBdRe,
                        .status = DiscStatus::kFinalized,
                        .total_blocks = kTotalBlocks,
                        .sequential_without_pow = last_recorded.has_value()}),
        block_reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep),
        mapper(std::move(entries)) {
    DeviceSession session = lock.begin_session("partition-mapper-test");
    refreshed = range.refresh(session);
    const ChunkSize chunk = ChunkSize::from_bytes(kLogicalBlockSize);
    const Result<TransferUnit> transfer = TransferUnit::create(chunk, 128);
    prefetcher.emplace(lock, range, block_reader, statistics, chunk, *transfer.value_or_null());
    adr.emplace(*prefetcher, mapper, logger);
  }

  Result<void> resolve() { return mapper.resolve_metadata(*prefetcher, *adr, failures, logger); }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RecordedRangeMap range;
  RetryingBlockReader block_reader;
  Result<void> refreshed = Error{};
  PartitionMapper mapper;
  ParseFailureLog failures{16};
  std::optional<MetadataPrefetcher> prefetcher;
  std::optional<AllocationDescriptorReader> adr;
};

void place(std::vector<std::byte>& image, std::uint32_t logical_block_number,
           std::span<const std::byte> bytes) {
  const std::size_t offset =
      static_cast<std::size_t>(physical_of(logical_block_number)) * kLogicalBlockSize;
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    image[offset + index] = bytes[index];
  }
}

std::vector<std::byte> metadata_file_entry(std::uint32_t icb_lb, std::uint32_t data_lb,
                                           bool corrupt_checksum = false) {
  const std::vector<std::byte> allocation =
      image::encode_short_ad(static_cast<std::uint32_t>(kMetadataFileLength), 0, data_lb);
  return image::build_file_entry({.tag_location = icb_lb,
                                  .file_type = 5,
                                  .icb_flags = 0,
                                  .information_length = kMetadataFileLength,
                                  .allocation_descriptors = allocation,
                                  .corrupt_checksum = corrupt_checksum});
}

std::vector<std::byte> metadata_image(bool corrupt_metadata_file = false,
                                      bool corrupt_mirror_file = false) {
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  place(image, kMetadataFileIcbLb,
        metadata_file_entry(kMetadataFileIcbLb, kMetadataDataLb, corrupt_metadata_file));
  place(image, kMirrorFileIcbLb,
        metadata_file_entry(kMirrorFileIcbLb, kMirrorDataLb, corrupt_mirror_file));
  return image;
}

// TU-34-08
TEST(PartitionMapperTest, ResolvesAMetadataPartitionFromTheMetadataFile) {
  Harness harness(metadata_image(), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);

  ASSERT_TRUE(harness.resolve());

  const Result<Lba> first = harness.mapper.to_physical(make_addr(0, kMetadataRef));
  ASSERT_NE(first.value_or_null(), nullptr);
  EXPECT_EQ(*first.value_or_null(), physical_of(kMetadataDataLb));

  const Result<Lba> second = harness.mapper.to_physical(make_addr(1, kMetadataRef));
  ASSERT_NE(second.value_or_null(), nullptr);
  EXPECT_EQ(*second.value_or_null(), physical_of(kMetadataDataLb) + 1);

  EXPECT_TRUE(harness.failures.empty());
}

// TU-34-09
TEST(PartitionMapperTest, FallsBackToTheMirrorFileWhenTheMetadataFileIsUnreadable) {
  Harness harness(metadata_image(true), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);

  ASSERT_TRUE(harness.resolve());

  // 以降の変換は Metadata Mirror File のエクステント列で行われる。
  const Result<Lba> mapped = harness.mapper.to_physical(make_addr(1, kMetadataRef));
  ASSERT_NE(mapped.value_or_null(), nullptr);
  EXPECT_EQ(*mapped.value_or_null(), physical_of(kMirrorDataLb) + 1);

  // フォールバックしたことは記録に残る。
  ASSERT_EQ(harness.failures.total(), 1U);
  EXPECT_EQ(harness.failures.entries()[0].error, ErrorCode::kBadTagChecksum);
  EXPECT_EQ(harness.failures.entries()[0].action, FailureAction::kContinued);
}

// TU-34-10
TEST(PartitionMapperTest, FallsBackToTheMirrorFileEvenWhenTheDuplicateMetadataFlagIsClear) {
  Harness harness(metadata_image(true), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);

  ASSERT_TRUE(harness.resolve());

  const Result<Lba> mapped = harness.mapper.to_physical(make_addr(1, kMetadataRef));
  ASSERT_NE(mapped.value_or_null(), nullptr);
  EXPECT_EQ(*mapped.value_or_null(), physical_of(kMirrorDataLb) + 1);
}

// TU-34-11
TEST(PartitionMapperTest, FailsWhenBothTheMetadataFileAndTheMirrorFileAreUnreadable) {
  Harness harness(metadata_image(true, true), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);

  const Result<void> resolved = harness.resolve();

  const Error* error = resolved.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kBadTagChecksum);  // Metadata File 側の元エラー
}

// TU-34-12
TEST(PartitionMapperTest, FailsWhenTheMetadataFileIcbIsAnotherDescriptor) {
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  // File Entry ではなく Allocation Extent Descriptor を置く。
  place(image, kMetadataFileIcbLb,
        image::build_allocation_extent_descriptor(kMetadataFileIcbLb, 0, std::vector<std::byte>{}));
  Harness harness(std::move(image), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);

  const Result<void> resolved = harness.resolve();

  const Error* error = resolved.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnknownDescriptor);
}

// TU-34-13
TEST(PartitionMapperTest, ResolvesNothingWhenThereIsNoMetadataPartition) {
  Harness harness(metadata_image(), std::vector<PartitionEntry>{physical_entry(
                                        kPhysicalRef, kPartitionStart, kTotalBlocks)});
  ASSERT_TRUE(harness.refreshed);

  ASSERT_TRUE(harness.resolve());

  // Physical Partition の変換は従来どおり動く。
  const Result<Lba> mapped = harness.mapper.to_physical(make_addr(1, kPhysicalRef));
  ASSERT_NE(mapped.value_or_null(), nullptr);
  EXPECT_EQ(*mapped.value_or_null(), kPartitionStart + 1);
}

// TU-34-14
TEST(PartitionMapperTest, FailsWhenTheMetadataPartitionMapHasNoPayload) {
  std::vector<PartitionEntry> entries = partitions_with_metadata(true);
  entries[1].metadata_payload = std::nullopt;
  Harness harness(metadata_image(), std::move(entries));
  ASSERT_TRUE(harness.refreshed);

  const Result<void> resolved = harness.resolve();

  const Error* error = resolved.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-34-15
TEST(PartitionMapperTest, FailsForABlockBeyondTheMetadataFileExtents) {
  Harness harness(metadata_image(), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);
  ASSERT_TRUE(harness.resolve());

  const Result<Lba> mapped = harness.mapper.to_physical(make_addr(2, kMetadataRef));

  const Error* error = mapped.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-16
TEST(PartitionMapperTest, FailsForABlockInAnUnrecordedMetadataExtent) {
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  // 1 ブロック目は記録済み、2 ブロック目は未記録 (type = 1)。
  std::vector<std::byte> allocation = image::encode_short_ad(kLogicalBlockSize, 0, kMetadataDataLb);
  const std::vector<std::byte> unrecorded =
      image::encode_short_ad(kLogicalBlockSize, 1, kUnrecordedDataLb);
  allocation.insert(allocation.end(), unrecorded.begin(), unrecorded.end());
  place(image, kMetadataFileIcbLb,
        image::build_file_entry({.tag_location = kMetadataFileIcbLb,
                                 .file_type = 5,
                                 .icb_flags = 0,
                                 .information_length = kMetadataFileLength,
                                 .allocation_descriptors = allocation}));
  Harness harness(std::move(image), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);
  ASSERT_TRUE(harness.resolve());

  const Result<Lba> mapped = harness.mapper.to_physical(make_addr(1, kMetadataRef));

  const Error* error = mapped.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// Metadata Partition を経由した自己参照は構造上起こり得ない。
// `resolve_metadata()` は `resolve_physical()` だけを使い、その関数には
// `kMetadata` へ分岐する経路が無い。AED 連鎖の継続位置だけは
// `AllocationDescriptorReader` が `to_physical()` で解決するが、解決中は
// `metadata_partition_` がまだ設定されていないため未解決エラーになり、連鎖は
// そこで打ち切られる。
// TU-34-17
TEST(PartitionMapperTest, CannotReachTheMetadataPartitionWhileResolvingIt) {
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  // long_ad 1 件 (記録済み、Physical Partition) + Metadata Partition への継続 (type = 3)。
  std::vector<std::byte> allocation =
      image::encode_long_ad(kLogicalBlockSize, 0, kMetadataDataLb, kPhysicalRef);
  const std::vector<std::byte> continuation =
      image::encode_long_ad(kLogicalBlockSize, 3, 0, kMetadataRef);
  allocation.insert(allocation.end(), continuation.begin(), continuation.end());
  place(image, kMetadataFileIcbLb,
        image::build_file_entry({.tag_location = kMetadataFileIcbLb,
                                 .file_type = 5,
                                 .icb_flags = 1,  // long_ad
                                 .information_length = kMetadataFileLength,
                                 .allocation_descriptors = allocation}));
  Harness harness(std::move(image), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);

  // 継続位置が解決できないだけで、解決そのものは成功する。
  ASSERT_TRUE(harness.resolve());

  const Result<Lba> first = harness.mapper.to_physical(make_addr(0, kMetadataRef));
  ASSERT_NE(first.value_or_null(), nullptr);
  EXPECT_EQ(*first.value_or_null(), physical_of(kMetadataDataLb));

  // 継続先は取り込まれていない。
  const Result<Lba> second = harness.mapper.to_physical(make_addr(1, kMetadataRef));
  EXPECT_NE(second.error_if_failed(), nullptr);

  // 解決後も、Metadata Partition は物理変換専用のハンドルから見えない。
  const Result<Lba> direct = harness.mapper.resolve_physical(make_addr(0, kMetadataRef));
  const Error* error = direct.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-34-18
TEST(PartitionMapperTest, ResolvingAPhysicalLbaFailsForAnUnknownPartitionReference) {
  // `to_physical()` と違い、この関数は Metadata Partition の解決中に呼ばれる。
  // partition 一覧に無い Partition Reference Number は、解決前でも失敗として返る。
  const PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});

  const Result<Lba> result = mapper.resolve_physical(make_addr(0, 7));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-19
TEST(PartitionMapperTest, FailsForAnUnrecognizedPartitionMapKind) {
  // 列挙にない値。壊れたイメージから作られた partition 種別がそのまま渡っても、
  // switch を抜けた先で失敗として扱う。
  constexpr std::uint8_t kOutOfRange = 99;
  const PartitionEntry entry{.reference_number = 0,
                             .kind = static_cast<PartitionMapKind>(kOutOfRange),
                             .starting_location = 0,
                             .length_blocks = 100,
                             .free_blocks = 0,
                             .metadata_payload = std::nullopt};
  const PartitionMapper mapper(std::vector<PartitionEntry>{entry});

  const Result<Lba> result = mapper.to_physical(make_addr(1, 0));

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-34-20
TEST(PartitionMapperTest, FailsWhenTheMetadataFileIcbIsInAnUnknownPartition) {
  std::vector<PartitionEntry> entries = partitions_with_metadata(false);
  entries[1].metadata_payload->metadata_file_icb = make_addr(0, 7);
  entries[1].metadata_payload->metadata_mirror_file_icb = make_addr(0, 7);
  Harness harness(metadata_image(), std::move(entries));
  ASSERT_TRUE(harness.refreshed);

  const Result<void> resolved = harness.resolve();

  const Error* error = resolved.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-21
TEST(PartitionMapperTest, FailsWhenTheMetadataFileIcbCannotBeRead) {
  Harness harness(metadata_image(), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);
  // 解決中の READ(10) をすべて、再試行の分も含めて失敗させる。ICB 1 ブロックの
  // 読み出しも ECC ブロック単位に丸められるため、開始 LBA では絞り込まない。
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});

  const Result<void> resolved = harness.resolve();

  const Error* error = resolved.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-34-22
TEST(PartitionMapperTest, FailsWhenTheMetadataFileIcbIsNotRecorded) {
  // 記録済みは LBA 31 まで (ECC ブロック境界に切り上げて 32 未満)。
  // ICB を置いた partition 内論理ブロック 40 は物理 48 であり、その外側にある。
  constexpr Lba kLastRecorded = 31;
  constexpr std::uint32_t kUnrecordedIcbLb = 40;

  std::vector<PartitionEntry> entries = partitions_with_metadata(false);
  entries[1].metadata_payload->metadata_file_icb = make_addr(kUnrecordedIcbLb, kPhysicalRef);
  entries[1].metadata_payload->metadata_mirror_file_icb = make_addr(kUnrecordedIcbLb, kPhysicalRef);
  Harness harness(metadata_image(), std::move(entries), kLastRecorded);
  ASSERT_TRUE(harness.refreshed);

  const Result<void> resolved = harness.resolve();

  const Error* error = resolved.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-23
TEST(PartitionMapperTest, ResolvesAMetadataPartitionDescribedByAnExtendedFileEntry) {
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  const std::vector<std::byte> allocation =
      image::encode_short_ad(static_cast<std::uint32_t>(kMetadataFileLength), 0, kMetadataDataLb);
  place(image, kMetadataFileIcbLb,
        image::build_extended_file_entry({.tag_location = kMetadataFileIcbLb,
                                          .file_type = 5,
                                          .icb_flags = 0,
                                          .information_length = kMetadataFileLength,
                                          .allocation_descriptors = allocation}));
  Harness harness(std::move(image), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);

  ASSERT_TRUE(harness.resolve());

  const Result<Lba> mapped = harness.mapper.to_physical(make_addr(1, kMetadataRef));
  ASSERT_NE(mapped.value_or_null(), nullptr);
  EXPECT_EQ(*mapped.value_or_null(), physical_of(kMetadataDataLb) + 1);
}

// TU-34-24
TEST(PartitionMapperTest, FailsWhenAMetadataFileExtentIsInAnUnknownPartition) {
  // long_ad は Partition Reference Number を持つ。存在しない番号を指すエクステントは物理 LBA に
  // 変換できず、解決全体が失敗する (途中まで解決できた分も返さない)。
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  const std::vector<std::byte> allocation =
      image::encode_long_ad(kLogicalBlockSize, 0, kMetadataDataLb, 7);
  place(image, kMetadataFileIcbLb,
        image::build_file_entry({.tag_location = kMetadataFileIcbLb,
                                 .file_type = 5,
                                 .icb_flags = 1,  // long_ad
                                 .information_length = kLogicalBlockSize,
                                 .allocation_descriptors = allocation}));
  Harness harness(std::move(image), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);

  const Result<void> resolved = harness.resolve();

  const Error* error = resolved.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-25
TEST(PartitionMapperTest, FailsWhenTheMetadataPartitionExtentListStartsAfterTheRequestedBlock) {
  // Metadata File の先頭が欠けたエクステント列。論理ブロック 0 はどの範囲にも
  // 属さないため、先頭の範囲を読み飛ばしたうえで変換に失敗する。
  const MetadataPartition partition(std::vector<MetadataPartition::PhysicalRun>{
      MetadataPartition::PhysicalRun{.file_offset = kLogicalBlockSize,
                                     .length = kLogicalBlockSize,
                                     .physical_start = physical_of(kMetadataDataLb),
                                     .kind = ExtentKind::kRecorded}});

  const Result<Lba> mapped = partition.to_physical(0);

  const Error* error = mapped.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-26
TEST(PartitionMapperTest, FailsForAnUnsupportedPartitionMapKind) {
  // 種別を判別できなかった Partition Map。物理 LBA には変換できない。
  const PartitionMapper mapper(
      std::vector<PartitionEntry>{PartitionEntry{.reference_number = 0,
                                                 .kind = PartitionMapKind::kUnsupported,
                                                 .starting_location = 1000,
                                                 .length_blocks = 500,
                                                 .free_blocks = 0,
                                                 .metadata_payload = std::nullopt}});

  const Result<Lba> mapped = mapper.to_physical(make_addr(10, 0));

  const Error* error = mapped.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedFormat);
}

// TU-34-27
TEST(PartitionMapperTest, ListsOnlyTheRecordedMetadataExtentsRoundedUpToBlocks) {
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  // 1 件目は記録済みで長さが 1 ブロックと 1 バイト、2 件目は未記録 (type = 1)。
  std::vector<std::byte> allocation =
      image::encode_short_ad(kLogicalBlockSize + 1, 0, kMetadataDataLb);
  const std::vector<std::byte> unrecorded =
      image::encode_short_ad(kLogicalBlockSize, 1, kUnrecordedDataLb);
  allocation.insert(allocation.end(), unrecorded.begin(), unrecorded.end());
  place(image, kMetadataFileIcbLb,
        image::build_file_entry({.tag_location = kMetadataFileIcbLb,
                                 .file_type = 5,
                                 .icb_flags = 0,
                                 .information_length = kMetadataFileLength,
                                 .allocation_descriptors = allocation}));
  Harness harness(std::move(image), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);
  ASSERT_TRUE(harness.resolve());

  const std::vector<PhysicalExtent> extents = harness.mapper.metadata_extents();

  ASSERT_EQ(extents.size(), 1U);
  EXPECT_EQ(extents.front().start_lba, physical_of(kMetadataDataLb));
  EXPECT_EQ(extents.front().block_count, 2U);
}

// TU-34-28
TEST(PartitionMapperTest, ListsNoMetadataExtentsBeforeResolution) {
  const PartitionMapper without_metadata(
      std::vector<PartitionEntry>{physical_entry(kPhysicalRef, kPartitionStart, kTotalBlocks)});
  const PartitionMapper unresolved(partitions_with_metadata(false));

  EXPECT_TRUE(without_metadata.metadata_extents().empty());
  EXPECT_TRUE(unresolved.metadata_extents().empty());
}

[[nodiscard]] bool has_warning(const MemorySink& sink) {
  return std::ranges::any_of(sink.records(),
                             [](const std::string& record) { return record.starts_with("WARN"); });
}

// TU-34-29
TEST(PartitionMapperTest, WarnsWhenFallingBackToTheMirrorFile) {
  Harness harness(metadata_image(true), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));

  ASSERT_TRUE(harness.resolve());

  EXPECT_EQ(std::ranges::count_if(records.records(),
                                  [](const std::string& record) {
                                    return record.starts_with("WARN") &&
                                           record.find("metadata mirror file") != std::string::npos;
                                  }),
            1);
}

// TU-34-30
TEST(PartitionMapperTest, DoesNotWarnWhenTheMetadataFileIsReadable) {
  Harness harness(metadata_image(), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));

  ASSERT_TRUE(harness.resolve());

  EXPECT_FALSE(has_warning(records));
}

// TU-34-31
TEST(PartitionMapperTest, RecordsTheFallbackWithoutLoggingBelowTheWarningLevel) {
  Harness harness(metadata_image(true), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);
  auto sink = std::make_unique<MemorySink>(16);
  const MemorySink& records = *sink;
  harness.logger.add_sink(std::move(sink));
  harness.logger.set_level(LogLevel::kError);

  ASSERT_TRUE(harness.resolve());

  const Result<Lba> mapped = harness.mapper.to_physical(make_addr(1, kMetadataRef));
  ASSERT_NE(mapped.value_or_null(), nullptr);
  EXPECT_EQ(*mapped.value_or_null(), physical_of(kMirrorDataLb) + 1);
  EXPECT_EQ(harness.failures.total(), 1U);
  EXPECT_TRUE(records.records().empty());
}

// TU-34-32
TEST(PartitionMapperTest, HasNoMetadataBasePartitionWithoutAMetadataPartition) {
  const PartitionMapper mapper(
      std::vector<PartitionEntry>{physical_entry(kPhysicalRef, kPartitionStart, kTotalBlocks)});

  EXPECT_EQ(mapper.metadata_base_partition(), std::nullopt);
}

// TU-34-33
TEST(PartitionMapperTest, HasNoMetadataBasePartitionWhenTheMetadataPartitionMapHasNoPayload) {
  std::vector<PartitionEntry> entries = partitions_with_metadata(false);
  entries[1].metadata_payload = std::nullopt;
  const PartitionMapper mapper(std::move(entries));

  EXPECT_EQ(mapper.metadata_base_partition(), std::nullopt);
}

// TU-34-34
TEST(PartitionMapperTest, ReturnsThePartitionReferencedByTheMetadataPartition) {
  constexpr PartitionRef kBase = 5;
  std::vector<PartitionEntry> entries = partitions_with_metadata(false);
  entries[1].metadata_payload->metadata_file_icb.partition_reference_number = kBase;
  const PartitionMapper mapper(std::move(entries));

  EXPECT_EQ(mapper.metadata_base_partition(), std::optional<PartitionRef>{kBase});
}

// TU-34-35
TEST(PartitionMapperTest, HasNoMetadataReadOnlyPartitionWithoutAMetadataPartition) {
  const PartitionMapper mapper(
      std::vector<PartitionEntry>{physical_entry(kPhysicalRef, kPartitionStart, kTotalBlocks)});

  EXPECT_EQ(mapper.metadata_read_only_partition(), std::nullopt);
}

// TU-34-36
TEST(PartitionMapperTest, ReturnsTheReadOnlyPartitionRecordedInTheMetadataPartitionMap) {
  constexpr PartitionRef kReadOnly = 2;
  std::vector<PartitionEntry> entries = partitions_with_metadata(false);
  entries[1].metadata_payload->read_only_partition = kReadOnly;
  const PartitionMapper mapper(std::move(entries));

  EXPECT_EQ(mapper.metadata_read_only_partition(), std::optional<PartitionRef>{kReadOnly});
}

// TU-34-37
TEST(PartitionMapperTest, ResolvesTheRunsOfAFileInThePhysicalPartition) {
  Harness harness(metadata_image(), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);

  const Result<std::vector<MetadataPartition::PhysicalRun>> runs = harness.mapper.resolve_file_runs(
      make_addr(kMetadataFileIcbLb, kPhysicalRef), *harness.prefetcher, *harness.adr,
      harness.failures, "$metadata_file");

  const std::vector<MetadataPartition::PhysicalRun>* resolved = runs.value_or_null();
  ASSERT_NE(resolved, nullptr);
  ASSERT_EQ(resolved->size(), 1U);
  EXPECT_EQ(resolved->front().file_offset, 0U);
  EXPECT_EQ(resolved->front().physical_start, physical_of(kMetadataDataLb));
}

// TU-34-38
TEST(PartitionMapperTest, ReportsThatTheMetadataFileIsUsed) {
  // Given
  Harness harness(metadata_image(), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);
  ASSERT_TRUE(harness.resolve());

  // When / Then
  EXPECT_FALSE(harness.mapper.is_using_mirror());
}

// TU-34-39
TEST(PartitionMapperTest, ReportsThatTheMirrorFileIsUsed) {
  // Given
  Harness harness(metadata_image(true), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);
  ASSERT_TRUE(harness.resolve());

  // When / Then
  EXPECT_TRUE(harness.mapper.is_using_mirror());
}

// TU-34-40
TEST(PartitionMapperTest, SplitsARangeAcrossTheRunsOfTheMetadataFile) {
  // Given
  constexpr std::uint32_t kSecondRunLb = 20;
  std::vector<std::byte> image = metadata_image();
  std::vector<std::byte> runs = image::encode_short_ad(3 * kLogicalBlockSize, 0, kMetadataDataLb);
  const std::vector<std::byte> second =
      image::encode_short_ad(3 * kLogicalBlockSize, 0, kSecondRunLb);
  runs.insert(runs.end(), second.begin(), second.end());
  place(image, kMetadataFileIcbLb,
        image::build_file_entry({.tag_location = kMetadataFileIcbLb,
                                 .file_type = 5,
                                 .icb_flags = 0,
                                 .information_length = std::uint64_t{6} * kLogicalBlockSize,
                                 .allocation_descriptors = runs}));
  Harness harness(std::move(image), partitions_with_metadata(false));
  ASSERT_TRUE(harness.refreshed);
  ASSERT_TRUE(harness.resolve());

  // When
  const Result<std::vector<PhysicalExtent>> result =
      harness.mapper.physical_extents(make_addr(1, kMetadataRef), 5);

  // Then
  const std::vector<PhysicalExtent>* extents = result.value_or_null();
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 2U);
  EXPECT_EQ(extents->front().start_lba, physical_of(kMetadataDataLb + 1));
  EXPECT_EQ(extents->front().block_count, 2U);
  EXPECT_EQ(extents->back().start_lba, physical_of(kSecondRunLb));
  EXPECT_EQ(extents->back().block_count, 3U);
}

// TU-34-41
TEST(PartitionMapperTest, ReturnsOneExtentForARangeInAPhysicalPartition) {
  // Given
  const PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});

  // When
  const Result<std::vector<PhysicalExtent>> result = mapper.physical_extents(make_addr(10, 0), 40);

  // Then
  const std::vector<PhysicalExtent>* extents = result.value_or_null();
  ASSERT_NE(extents, nullptr);
  ASSERT_EQ(extents->size(), 1U);
  EXPECT_EQ(extents->front().start_lba, 1010U);
  EXPECT_EQ(extents->front().block_count, 40U);
}

// TU-34-42
TEST(PartitionMapperTest, FailsForARangeThatEndsBeyondThePartition) {
  // Given
  const PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});

  // When
  const Result<std::vector<PhysicalExtent>> result = mapper.physical_extents(make_addr(499, 0), 2);

  // Then
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kCorruptExtentList);
}

// TU-34-43
TEST(PartitionMapperTest, MarksABlockTranslatedInTheMetadataPartition) {
  // Given
  Harness harness(metadata_image(), partitions_with_metadata(true));
  ASSERT_TRUE(harness.refreshed);
  ASSERT_TRUE(harness.resolve());
  ReferenceFilter filter(BlockCandidates{.physical = {}, .metadata = {{0, 3}}}, kPhysicalRef,
                         kMetadataRef);
  harness.mapper.set_reference_filter(&filter);

  // When
  const Result<Lba> physical = harness.mapper.to_physical(make_addr(1, kMetadataRef));

  // Then
  ASSERT_NE(physical.value_or_null(), nullptr);
  EXPECT_EQ(filter.unreferenced(), (BlockCandidates{.physical = {}, .metadata = {{0, 1}, {2, 1}}}));
}

// TU-34-44
TEST(PartitionMapperTest, MarksABlockTranslatedInAPhysicalPartition) {
  // Given
  PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});
  ReferenceFilter filter(BlockCandidates{.physical = {{10, 3}}, .metadata = {}}, 0, 1);
  mapper.set_reference_filter(&filter);

  // When
  const Result<Lba> physical = mapper.resolve_physical(make_addr(10, 0));

  // Then
  ASSERT_NE(physical.value_or_null(), nullptr);
  EXPECT_EQ(filter.unreferenced(), (BlockCandidates{.physical = {{11, 2}}, .metadata = {}}));
}

// TU-34-45
TEST(PartitionMapperTest, MarksAReferencedRange) {
  // Given
  PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});
  ReferenceFilter filter(BlockCandidates{.physical = {{10, 5}}, .metadata = {}}, 0, 1);
  mapper.set_reference_filter(&filter);

  // When
  mapper.mark_referenced(make_addr(10, 0), 3);

  // Then
  EXPECT_EQ(filter.unreferenced(), (BlockCandidates{.physical = {{13, 2}}, .metadata = {}}));
}

// TU-34-46
TEST(PartitionMapperTest, MarksNothingAfterTheFilterIsRemoved) {
  // Given
  PartitionMapper mapper(std::vector<PartitionEntry>{physical_entry(0, 1000, 500)});
  ReferenceFilter filter(BlockCandidates{.physical = {{10, 3}}, .metadata = {}}, 0, 1);
  mapper.set_reference_filter(&filter);

  // When
  mapper.set_reference_filter(nullptr);
  const Result<Lba> physical = mapper.resolve_physical(make_addr(10, 0));

  // Then
  ASSERT_NE(physical.value_or_null(), nullptr);
  EXPECT_EQ(filter.unreferenced(), (BlockCandidates{.physical = {{10, 3}}, .metadata = {}}));
}

}  // namespace
}  // namespace rurifs
