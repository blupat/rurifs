#include "rurifs/udf/allocation_descriptor_reader.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kTotalBlocks = 64;
constexpr PartitionRef kPartitionRef = 0;

void no_sleep(std::chrono::milliseconds /*duration*/) {}

// `AllocationDescriptorReader` は Physical Partition 上の AED しか継続できないため、
// `partition_reference_number == kPartitionRef` の short_ad は
// そのまま物理 LBA と同じ値になる。
struct Harness {
  explicit Harness(std::vector<std::byte> image, std::optional<Lba> last_recorded = std::nullopt)
      : device(std::move(image),
               ImageOpticalDevice::Config{
                   .max_transfer_blocks = 128,
                   .media = MediaProfile{.current_profile = 0x0041,  // BD-R
                                         .last_recorded_address = last_recorded.value_or(0),
                                         .last_recorded_valid = last_recorded.has_value(),
                                         .unrecorded_start = std::nullopt,
                                         .tracks = {}}}),
        lock(device, statistics, logger),
        range(MediaInfo{.type = last_recorded.has_value() ? MediaType::kBdR : MediaType::kBdRe,
                        .status = DiscStatus::kFinalized,
                        .total_blocks = kTotalBlocks,
                        .sequential_without_pow = last_recorded.has_value()}),
        reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep),
        partitions(std::vector<PartitionEntry>{PartitionEntry{.reference_number = kPartitionRef,
                                                              .kind = PartitionMapKind::kPhysical,
                                                              .starting_location = 0,
                                                              .length_blocks = kTotalBlocks,
                                                              .free_blocks = 0,
                                                              .metadata_payload = std::nullopt}}) {
    DeviceSession session = lock.begin_session("allocation-descriptor-reader-test");
    refreshed = range.refresh(session);
    const ChunkSize chunk = ChunkSize::from_bytes(image::kIcbLogicalBlockSize);
    const Result<TransferUnit> transfer = TransferUnit::create(chunk, 128);
    prefetcher.emplace(lock, range, reader, statistics, chunk, *transfer.value_or_null());
    adr.emplace(*prefetcher, partitions, logger);
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RecordedRangeMap range;
  RetryingBlockReader reader;
  Result<void> refreshed = Error{};
  PartitionMapper partitions;
  std::optional<MetadataPrefetcher> prefetcher;
  std::optional<AllocationDescriptorReader> adr;
};

std::vector<std::byte> blank_image() {
  return std::vector<std::byte>(kTotalBlocks * kLogicalBlockSize, std::byte{0});
}

void place_block(std::vector<std::byte>& image, Lba lba, std::span<const std::byte> block) {
  const std::size_t offset = static_cast<std::size_t>(lba) * kLogicalBlockSize;
  for (std::size_t i = 0; i < block.size(); ++i) {
    image[offset + i] = block[i];
  }
}

IcbEntry short_ad_icb(std::span<const std::byte> data, std::uint64_t information_length) {
  return IcbEntry{.partition_reference_number = kPartitionRef,
                  .icb_flags = 0,
                  .information_length = information_length,
                  .allocation_descriptors_or_embedded_data = data};
}

IcbEntry long_ad_icb(std::span<const std::byte> data, std::uint64_t information_length) {
  return IcbEntry{.partition_reference_number = kPartitionRef,
                  .icb_flags = 1,
                  .information_length = information_length,
                  .allocation_descriptors_or_embedded_data = data};
}

// TU-35-01
TEST(AllocationDescriptorReaderTest, ResolvesARecordedShortAdExtent) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  const std::vector<std::byte> ad = image::encode_short_ad(4096, 0, 10);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 4096), failures, "/a");

  EXPECT_FALSE(resolved.truncated);
  ASSERT_EQ(resolved.extents.size(), 1U);
  EXPECT_EQ(resolved.extents[0].location.logical_block_number, 10U);
  EXPECT_EQ(resolved.extents[0].location.partition_reference_number, kPartitionRef);
  EXPECT_EQ(resolved.extents[0].length, 4096U);
  EXPECT_EQ(resolved.extents[0].kind, ExtentKind::kRecorded);
  EXPECT_EQ(resolved.covered_length, 4096U);
  EXPECT_TRUE(failures.empty());
}

// TU-35-02
TEST(AllocationDescriptorReaderTest, ResolvesALongAdExtentWithItsOwnPartitionReference) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  const std::vector<std::byte> ad = image::encode_long_ad(2048, 0, 5, kPartitionRef);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(long_ad_icb(ad, 2048), failures, "/b");

  ASSERT_EQ(resolved.extents.size(), 1U);
  EXPECT_EQ(resolved.extents[0].location.logical_block_number, 5U);
  EXPECT_EQ(resolved.extents[0].location.partition_reference_number, kPartitionRef);
}

// TU-35-21
TEST(AllocationDescriptorReaderTest,
     ResolvesALongAdOfAMetadataPartitionIcbIntoThePhysicalPartition) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  constexpr PartitionRef kMetadataRef = 1;
  const std::vector<std::byte> ad = image::encode_long_ad(2048, 0, 5, kPartitionRef);
  const IcbEntry icb{.partition_reference_number = kMetadataRef,
                     .icb_flags = 1,
                     .information_length = 2048,
                     .allocation_descriptors_or_embedded_data = ad};
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved = harness.adr->resolve(icb, failures, "/m");

  ASSERT_EQ(resolved.extents.size(), 1U);
  EXPECT_EQ(resolved.extents[0].location.partition_reference_number, kPartitionRef);
  EXPECT_EQ(resolved.extents[0].location.logical_block_number, 5U);
}

// TU-35-03
TEST(AllocationDescriptorReaderTest, MapsExtentKindsFromTheTypeField) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  std::vector<std::byte> ad = image::encode_short_ad(2048, 0, 0);
  const std::vector<std::byte> not_recorded = image::encode_short_ad(2048, 1, 1);
  const std::vector<std::byte> not_allocated = image::encode_short_ad(2048, 2, 2);
  ad.insert(ad.end(), not_recorded.begin(), not_recorded.end());
  ad.insert(ad.end(), not_allocated.begin(), not_allocated.end());
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 6144), failures, "/c");

  ASSERT_EQ(resolved.extents.size(), 3U);
  EXPECT_EQ(resolved.extents[0].kind, ExtentKind::kRecorded);
  EXPECT_EQ(resolved.extents[1].kind, ExtentKind::kNotRecorded);
  EXPECT_EQ(resolved.extents[2].kind, ExtentKind::kNotAllocated);
}

// TU-35-04
TEST(AllocationDescriptorReaderTest, TruncatesOnAnUnsupportedAdFormat) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  const std::vector<std::byte> ad = image::encode_long_ad(2048, 0, 5, kPartitionRef);
  ParseFailureLog failures(16);

  // icb_flags の下位 3bit = 2 (extended_ad)。非サポート。
  const IcbEntry icb{.partition_reference_number = kPartitionRef,
                     .icb_flags = 2,
                     .information_length = 2048,
                     .allocation_descriptors_or_embedded_data = ad};
  const AllocationDescriptorReader::Resolved resolved = harness.adr->resolve(icb, failures, "/d");

  EXPECT_TRUE(resolved.truncated);
  EXPECT_TRUE(resolved.extents.empty());
  EXPECT_EQ(failures.total(), 1U);
}

// TU-35-05
TEST(AllocationDescriptorReaderTest, TruncatesOnATrailingPartialEntry) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  std::vector<std::byte> ad = image::encode_short_ad(2048, 0, 0);
  ad.push_back(std::byte{0});
  ad.push_back(std::byte{0});
  ad.push_back(std::byte{0});  // short_ad の 8 バイトに満たない残り
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 2048), failures, "/e");

  EXPECT_TRUE(resolved.truncated);
  ASSERT_EQ(resolved.extents.size(), 1U);  // 手前まではきちんと読めている
  EXPECT_EQ(failures.total(), 1U);
}

// TU-35-06
TEST(AllocationDescriptorReaderTest, FollowsAnAedContinuationChain) {
  std::vector<std::byte> image = blank_image();

  // AED (LBA 20) の中身: 2 番目の short_ad 1 件。
  const std::vector<std::byte> continued_ad = image::encode_short_ad(2048, 0, 30);
  const std::vector<std::byte> aed_block =
      image::build_allocation_extent_descriptor(20, 0, continued_ad);
  place_block(image, 20, aed_block);

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);

  // ICB 本体: 1 番目の short_ad + AED への継続 (type=3)。
  std::vector<std::byte> ad = image::encode_short_ad(2048, 0, 10);
  const std::vector<std::byte> continuation = image::encode_short_ad(2048, 3, 20);
  ad.insert(ad.end(), continuation.begin(), continuation.end());
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 4096), failures, "/f");

  EXPECT_FALSE(resolved.truncated);
  ASSERT_EQ(resolved.extents.size(), 2U);
  EXPECT_EQ(resolved.extents[0].location.logical_block_number, 10U);
  EXPECT_EQ(resolved.extents[1].location.logical_block_number, 30U);
  EXPECT_EQ(resolved.covered_length, 4096U);
  EXPECT_TRUE(failures.empty());
}

// TU-35-07
TEST(AllocationDescriptorReaderTest, TruncatesWhenAnAedExtentExceedsOneLogicalBlock) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  // type=3 (継続) だが長さが 1 論理ブロックを超える。
  const std::vector<std::byte> ad = image::encode_short_ad(4096, 3, 20);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 0), failures, "/g");

  EXPECT_TRUE(resolved.truncated);
  EXPECT_EQ(failures.total(), 1U);
}

// TU-35-08
TEST(AllocationDescriptorReaderTest, TruncatesWhenTheChainLengthLimitIsExceeded) {
  std::vector<std::byte> image = blank_image();

  // LBA 20 の AED が LBA 21 の AED へさらに継続する。
  const std::vector<std::byte> second_continuation = image::encode_short_ad(2048, 3, 21);
  const std::vector<std::byte> first_aed =
      image::build_allocation_extent_descriptor(20, 0, second_continuation);
  place_block(image, 20, first_aed);

  const std::vector<std::byte> final_ad = image::encode_short_ad(2048, 0, 30);
  const std::vector<std::byte> second_aed =
      image::build_allocation_extent_descriptor(21, 20, final_ad);
  place_block(image, 21, second_aed);

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  harness.adr.emplace(
      *harness.prefetcher, harness.partitions, harness.logger,
      AllocationDescriptorReader::Limits{.max_extents_per_file = 65536, .max_chain_length = 1});

  const std::vector<std::byte> ad = image::encode_short_ad(2048, 3, 20);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 0), failures, "/h");

  EXPECT_TRUE(resolved.truncated);
  EXPECT_TRUE(resolved.extents.empty());
}

// TU-35-09
TEST(AllocationDescriptorReaderTest, DetectsACycleInTheAedChain) {
  std::vector<std::byte> image = blank_image();

  // LBA 20 の AED が自分自身 (LBA 20) へ継続する。
  const std::vector<std::byte> self_continuation = image::encode_short_ad(2048, 3, 20);
  const std::vector<std::byte> aed_block =
      image::build_allocation_extent_descriptor(20, 0, self_continuation);
  place_block(image, 20, aed_block);

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);

  const std::vector<std::byte> ad = image::encode_short_ad(2048, 3, 20);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 0), failures, "/i");

  EXPECT_TRUE(resolved.truncated);
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kIcbCycleDetected);
}

// TU-35-10
TEST(AllocationDescriptorReaderTest, TruncatesWhenTheAedLocationCannotBeResolved) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  // 存在しない Partition Reference Number を持つ long_ad の継続。
  const std::vector<std::byte> ad = image::encode_long_ad(2048, 3, 20, 99);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(long_ad_icb(ad, 0), failures, "/j");

  EXPECT_TRUE(resolved.truncated);
  EXPECT_EQ(failures.total(), 1U);
}

// TU-35-11
TEST(AllocationDescriptorReaderTest, TruncatesWhenReadingTheAedFails) {
  std::vector<std::byte> image = blank_image();
  const std::vector<std::byte> aed_block =
      image::build_allocation_extent_descriptor(20, 0, std::vector<std::byte>{});
  place_block(image, 20, aed_block);

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  // ECC ブロック境界への丸め込みにより実際の READ(10) は LBA 20 ちょうどに
  // 揃うとは限らないため、LBA を指定せず全件に反応させる。
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});

  const std::vector<std::byte> ad = image::encode_short_ad(2048, 3, 20);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 0), failures, "/k");

  EXPECT_TRUE(resolved.truncated);
  EXPECT_EQ(failures.total(), 1U);
}

// TU-35-12
TEST(AllocationDescriptorReaderTest, TruncatesWhenTheAedTagChecksumIsCorrupt) {
  std::vector<std::byte> image = blank_image();
  const std::vector<std::byte> aed_block = image::build_allocation_extent_descriptor(
      20, 0, std::vector<std::byte>{}, /*corrupt_checksum=*/true);
  place_block(image, 20, aed_block);

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);

  const std::vector<std::byte> ad = image::encode_short_ad(2048, 3, 20);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 0), failures, "/l");

  EXPECT_TRUE(resolved.truncated);
  EXPECT_EQ(failures.total(), 1U);
}

// TU-35-13
TEST(AllocationDescriptorReaderTest, TruncatesWhenTheExtentCountLimitIsExceeded) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  harness.adr.emplace(
      *harness.prefetcher, harness.partitions, harness.logger,
      AllocationDescriptorReader::Limits{.max_extents_per_file = 1, .max_chain_length = 1024});

  std::vector<std::byte> ad = image::encode_short_ad(2048, 0, 0);
  const std::vector<std::byte> second = image::encode_short_ad(2048, 0, 1);
  ad.insert(ad.end(), second.begin(), second.end());
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 4096), failures, "/m");

  EXPECT_TRUE(resolved.truncated);
  EXPECT_EQ(resolved.extents.size(), 1U);
}

// TU-35-14
TEST(AllocationDescriptorReaderTest, WarnsWithoutTruncatingOnANonFinalExtentLength) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  // 先頭エクステントの長さが 2048 の倍数ではない (最終ではないので違反)。
  std::vector<std::byte> ad = image::encode_short_ad(100, 0, 0);
  const std::vector<std::byte> second = image::encode_short_ad(2048, 0, 1);
  ad.insert(ad.end(), second.begin(), second.end());
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 2148), failures, "/n");

  EXPECT_FALSE(resolved.truncated);
  ASSERT_EQ(resolved.extents.size(), 2U);
  EXPECT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kContinued);
}

// TU-35-15
TEST(AllocationDescriptorReaderTest, WarnsWithoutTruncatingOnAnInformationLengthMismatch) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  const std::vector<std::byte> ad = image::encode_short_ad(2048, 0, 0);
  ParseFailureLog failures(16);

  // Information Length (4096) が解決済みの長さ (2048) と食い違う。
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 4096), failures, "/o");

  EXPECT_FALSE(resolved.truncated);
  EXPECT_EQ(resolved.covered_length, 2048U);
  EXPECT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kContinued);
}

// TU-35-16
TEST(AllocationDescriptorReaderTest, ResolvesNothingForAnEmptyAllocationDescriptorList) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);

  ParseFailureLog failures(16);
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(std::span<const std::byte>{}, 0), failures, "/p");

  EXPECT_FALSE(resolved.truncated);
  EXPECT_TRUE(resolved.extents.empty());
  EXPECT_EQ(resolved.covered_length, 0U);
  EXPECT_TRUE(failures.empty());
}

// TU-35-17
TEST(AllocationDescriptorReaderTest, TruncatesWhenTheAedBlockIsNotRecorded) {
  // LBA 31 までが記録済み。継続先の LBA 40 は partition 内だが未記録である。
  constexpr Lba kLastRecorded = 31;
  constexpr std::uint32_t kAedLb = 40;

  Harness harness(blank_image(), kLastRecorded);
  ASSERT_TRUE(harness.refreshed);

  const std::vector<std::byte> ad = image::encode_short_ad(2048, 3, kAedLb);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 0), failures, "/q");

  EXPECT_TRUE(resolved.truncated);
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kCorruptExtentList);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kTruncated);
}

// TU-35-18
TEST(AllocationDescriptorReaderTest, TruncatesWhenTheContinuationHoldsAnotherDescriptor) {
  constexpr std::uint32_t kNotAnAedLb = 21;

  std::vector<std::byte> image = blank_image();
  // Tag の検証は通るが AED ではない descriptor を継続先に置く。
  place_block(image, kNotAnAedLb,
              image::build_file_entry({.tag_location = kNotAnAedLb,
                                       .file_type = 5,
                                       .icb_flags = 0,
                                       .information_length = 0,
                                       .allocation_descriptors = {}}));

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);

  const std::vector<std::byte> ad = image::encode_short_ad(2048, 3, kNotAnAedLb);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 0), failures, "/r");

  EXPECT_TRUE(resolved.truncated);
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kUnknownDescriptor);
}

// TU-35-19
TEST(AllocationDescriptorReaderTest, RecordsFailuresWithoutLoggingWhenWarningsAreDisabled) {
  // ログのレベルを kError に上げても `ParseFailureLog` への記録は変わらない。
  // 両者は目的が異なり、片方を止めても他方は残る。打ち切り (report_truncation)
  // と警告 (report_warning) の双方を 1 度の resolve() で起こす。
  constexpr std::uint32_t kNotAnAedLb = 21;

  std::vector<std::byte> image = blank_image();
  // Tag の検証は通るが AED ではない descriptor を継続先に置く。
  place_block(image, kNotAnAedLb,
              image::build_file_entry({.tag_location = kNotAnAedLb,
                                       .file_type = 5,
                                       .icb_flags = 0,
                                       .information_length = 0,
                                       .allocation_descriptors = {}}));

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  harness.logger.set_level(LogLevel::kError);

  // 1 本目は長さが Logical Block Size の倍数ではなく、かつ最終ではない (警告)。
  // 3 本目の継続で AED ではない descriptor に当たる (打ち切り)。
  std::vector<std::byte> ad = image::encode_short_ad(100, 0, 5);
  const std::vector<std::byte> second = image::encode_short_ad(2048, 0, 6);
  ad.insert(ad.end(), second.begin(), second.end());
  const std::vector<std::byte> continuation = image::encode_short_ad(2048, 3, kNotAnAedLb);
  ad.insert(ad.end(), continuation.begin(), continuation.end());
  ParseFailureLog failures(16);

  // パスを空にして、記録側でパスを持たない経路も通す。
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 2148), failures, "");

  EXPECT_TRUE(resolved.truncated);
  ASSERT_EQ(failures.total(), 2U);
  EXPECT_EQ(failures.entries()[0].error, ErrorCode::kUnknownDescriptor);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kTruncated);
  EXPECT_EQ(failures.entries()[1].action, FailureAction::kContinued);
  // パスが空のときは記録に載せない。
  EXPECT_FALSE(failures.entries()[0].path.has_value());
  EXPECT_FALSE(failures.entries()[1].path.has_value());
}

// TU-35-20
TEST(AllocationDescriptorReaderTest, LogsAnUnknownPathWhenTheTruncatedChainHasNoPath) {
  // パスが空のまま WARNING を出す経路。ログ本文にはパスの代わりに "(unknown)"
  // が入る (呼び出し元がパスを持たない場合でも出力は成立する)。
  constexpr std::uint32_t kNotAnAedLb = 21;

  std::vector<std::byte> image = blank_image();
  place_block(image, kNotAnAedLb,
              image::build_file_entry({.tag_location = kNotAnAedLb,
                                       .file_type = 5,
                                       .icb_flags = 0,
                                       .information_length = 0,
                                       .allocation_descriptors = {}}));

  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ASSERT_TRUE(harness.logger.enabled(LogLevel::kWarn));

  const std::vector<std::byte> ad = image::encode_short_ad(2048, 3, kNotAnAedLb);
  ParseFailureLog failures(16);

  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ad, 0), failures, "");

  EXPECT_TRUE(resolved.truncated);
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_FALSE(failures.entries()[0].path.has_value());
}

// TU-35-22
TEST(AllocationDescriptorReaderTest, DoesNotRecordAFileTailAfterTheBody) {
  // Given
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  std::vector<std::byte> ads = image::encode_short_ad(6, 0, 0);
  const std::vector<std::byte> tail = image::encode_short_ad(1024U * 1024U, 1, 1);
  ads.insert(ads.end(), tail.begin(), tail.end());
  ParseFailureLog failures(16);

  // When
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ads, 6), failures, "/tail");

  // Then
  EXPECT_FALSE(resolved.truncated);
  EXPECT_TRUE(failures.empty());
}

// TU-35-23
TEST(AllocationDescriptorReaderTest, AcceptsAPartialLastBodyExtentBeforeTheFileTail) {
  // Given
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  std::vector<std::byte> ads = image::encode_short_ad(2048, 0, 0);
  for (const std::vector<std::byte>& next :
       {image::encode_short_ad(100, 0, 1), image::encode_short_ad(2048, 1, 2)}) {
    ads.insert(ads.end(), next.begin(), next.end());
  }
  ParseFailureLog failures(16);

  // When
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ads, 2148), failures, "/partial");

  // Then
  EXPECT_FALSE(resolved.truncated);
  EXPECT_TRUE(failures.empty());
}

// TU-35-24
TEST(AllocationDescriptorReaderTest, AcceptsAnEmptyFileWithOnlyAFileTail) {
  // Given
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  const std::vector<std::byte> ads = image::encode_short_ad(1024U * 1024U, 1, 0);
  ParseFailureLog failures(16);

  // When
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ads, 0), failures, "/empty");

  // Then
  EXPECT_FALSE(resolved.truncated);
  EXPECT_TRUE(failures.empty());
}

// TU-35-25
TEST(AllocationDescriptorReaderTest, RecordsARecordedExtentAfterTheInformationLength) {
  // Given
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  std::vector<std::byte> ads = image::encode_short_ad(2048, 0, 0);
  const std::vector<std::byte> recorded = image::encode_short_ad(2048, 0, 1);
  ads.insert(ads.end(), recorded.begin(), recorded.end());
  ParseFailureLog failures(16);

  // When
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ads, 2048), failures, "/recorded");

  // Then
  EXPECT_FALSE(resolved.truncated);
  ASSERT_EQ(failures.total(), 1U);
  EXPECT_EQ(failures.entries()[0].action, FailureAction::kContinued);
}

// TU-35-26
TEST(AllocationDescriptorReaderTest, AlignsTheFileTailAfterThePartialLastBodyExtent) {
  // Given
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  std::vector<std::byte> ads = image::encode_short_ad(6, 0, 0);
  const std::vector<std::byte> tail = image::encode_short_ad(1024U * 1024U, 1, 1);
  ads.insert(ads.end(), tail.begin(), tail.end());
  ParseFailureLog failures(16);

  // When
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ads, 6), failures, "/aligned");

  // Then
  ASSERT_EQ(resolved.extents.size(), 2U);
  EXPECT_EQ(resolved.extents[0].length, 2048U);
  EXPECT_EQ(resolved.extents[1].file_offset, 2048U);
  EXPECT_EQ(resolved.covered_length, 2048U + (1024U * 1024U));
}

// TU-35-27
TEST(AllocationDescriptorReaderTest, IgnoresAZeroLengthExtentAfterTheBody) {
  // Given
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  std::vector<std::byte> ads = image::encode_short_ad(2048, 0, 0);
  const std::vector<std::byte> empty = image::encode_short_ad(0, 0, 0);
  ads.insert(ads.end(), empty.begin(), empty.end());
  ParseFailureLog failures(16);

  // When
  const AllocationDescriptorReader::Resolved resolved =
      harness.adr->resolve(short_ad_icb(ads, 2048), failures, "/zero");

  // Then
  EXPECT_FALSE(resolved.truncated);
  EXPECT_TRUE(failures.empty());
}

// TU-35-28
TEST(AllocationDescriptorReaderTest, MarksRecordedAndUnrecordedExtents) {
  // Given
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  std::vector<std::byte> ads = image::encode_short_ad(4096, 0, 10);
  const std::vector<std::byte> tail = image::encode_short_ad(100, 1, 20);
  ads.insert(ads.end(), tail.begin(), tail.end());
  ReferenceFilter filter(BlockCandidates{.physical = {{10, 5}, {20, 5}}, .metadata = {}},
                         kPartitionRef, kPartitionRef + 1);
  harness.partitions.set_reference_filter(&filter);
  ParseFailureLog failures(16);

  // When
  static_cast<void>(harness.adr->resolve(short_ad_icb(ads, 4196), failures, "/marked"));

  // Then
  EXPECT_EQ(filter.unreferenced(),
            (BlockCandidates{.physical = {{12, 3}, {21, 4}}, .metadata = {}}));
}

// TU-35-29
TEST(AllocationDescriptorReaderTest, DoesNotMarkAnUnallocatedExtent) {
  // Given
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  const std::vector<std::byte> ads = image::encode_short_ad(4096, 2, 10);
  ReferenceFilter filter(BlockCandidates{.physical = {{10, 5}}, .metadata = {}}, kPartitionRef,
                         kPartitionRef + 1);
  harness.partitions.set_reference_filter(&filter);
  ParseFailureLog failures(16);

  // When
  static_cast<void>(harness.adr->resolve(short_ad_icb(ads, 4096), failures, "/hole"));

  // Then
  EXPECT_EQ(filter.unreferenced(), (BlockCandidates{.physical = {{10, 5}}, .metadata = {}}));
}

}  // namespace
}  // namespace rurifs
