#include "rurifs/udf/extended_attribute_reader.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kTotalBlocks = 64;
constexpr PartitionRef kPartitionRef = 0;

// 登録していない Partition Reference Number。`PartitionMapper` が解決に失敗する。
constexpr PartitionRef kUnknownPartitionRef = 7;

// 0 にすると Logical Block Number と物理 LBA が一致してしまい、
// `PartitionMapper` を経由した変換の誤りをテストが見逃す。
constexpr Lba kPartitionStart = 8;

// descriptor・データを置く Logical Block Number (partition 内)。
constexpr std::uint32_t kIcbLb = 3;
constexpr std::uint32_t kDataLb = 4;
constexpr std::uint32_t kSecondLb = 5;
constexpr std::uint32_t kNotIcbLb = 6;
constexpr std::uint32_t kZeroLb = 9;
constexpr std::uint32_t kFarLb = 40;

// `kFarLb` (物理 48) を読む READ(10) はここから始まる。
constexpr Lba kSecondEccBlockLba = 32;

// `kFarLb` (物理 48) はこの外側に出る。
constexpr Lba kLastRecorded = 31;

constexpr std::uint16_t kAdTypeShort = 0;
constexpr std::uint16_t kAdTypeLong = 1;
constexpr std::uint16_t kAdTypeEmbedded = 3;

// エクステントごとに違う値で埋め、連結の順序を見分けられるようにする。
constexpr std::byte kFirstFill{0xAA};
constexpr std::byte kSecondFill{0xBB};
constexpr std::byte kFarFill{0xCC};

void no_sleep(std::chrono::milliseconds /*duration*/) {}

constexpr std::uint32_t physical_of(std::uint32_t logical_block_number) {
  return static_cast<std::uint32_t>(kPartitionStart) + logical_block_number;
}

LogicalBlockAddress lba_of(std::uint32_t logical_block_number,
                           PartitionRef partition = kPartitionRef) {
  return LogicalBlockAddress{.logical_block_number = logical_block_number,
                             .partition_reference_number = partition};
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
  explicit Harness(std::vector<std::byte> image, std::optional<Lba> last_recorded = std::nullopt)
      : device(std::move(image), image_config(last_recorded)),
        lock(device, statistics, logger),
        range(MediaInfo{.type = last_recorded.has_value() ? MediaType::kBdR : MediaType::kBdRe,
                        .status = DiscStatus::kFinalized,
                        .total_blocks = kTotalBlocks,
                        .sequential_without_pow = last_recorded.has_value()}),
        block_reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep),
        partitions(std::vector<PartitionEntry>{
            PartitionEntry{.reference_number = kPartitionRef,
                           .kind = PartitionMapKind::kPhysical,
                           .starting_location = kPartitionStart,
                           .length_blocks = kTotalBlocks - kPartitionStart,
                           .free_blocks = 0,
                           .metadata_payload = std::nullopt}}) {
    DeviceSession session = lock.begin_session("extended-attribute-reader-test");
    refreshed = range.refresh(session);
    const ChunkSize chunk = ChunkSize::from_bytes(image::kIcbLogicalBlockSize);
    const Result<TransferUnit> transfer = TransferUnit::create(chunk, 128);
    prefetcher.emplace(lock, range, block_reader, statistics, chunk, *transfer.value_or_null());
    adr.emplace(*prefetcher, partitions, logger);
    reader.emplace(*prefetcher, partitions, *adr, logger);
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RecordedRangeMap range;
  RetryingBlockReader block_reader;
  Result<void> refreshed = Error{};
  PartitionMapper partitions;
  std::optional<MetadataPrefetcher> prefetcher;
  std::optional<AllocationDescriptorReader> adr;
  std::optional<ExtendedAttributeReader> reader;
};

std::vector<std::byte> blank_image() {
  return std::vector<std::byte>(kTotalBlocks * kLogicalBlockSize, std::byte{0});
}

void place(std::vector<std::byte>& image, std::uint32_t logical_block_number,
           std::span<const std::byte> bytes) {
  const std::size_t offset =
      static_cast<std::size_t>(physical_of(logical_block_number)) * kLogicalBlockSize;
  for (std::size_t index = 0; index < bytes.size(); ++index) {
    image[offset + index] = bytes[index];
  }
}

void fill_block(std::vector<std::byte>& image, std::uint32_t logical_block_number, std::byte fill) {
  place(image, logical_block_number, std::vector<std::byte>(kLogicalBlockSize, fill));
}

std::vector<std::byte> filled(std::size_t size, std::byte value) {
  return std::vector<std::byte>(size, value);
}

void append(std::vector<std::byte>& out, const std::vector<std::byte>& tail) {
  out.insert(out.end(), tail.begin(), tail.end());
}

std::vector<std::byte> ea_icb_entry(std::span<const std::byte> allocation,
                                    std::uint64_t information_length,
                                    std::uint16_t icb_flags = kAdTypeShort) {
  image::FileEntryParams params;
  params.tag_location = kIcbLb;
  params.file_type = 5;
  params.icb_flags = icb_flags;
  params.information_length = information_length;
  params.allocation_descriptors = allocation;
  return image::build_file_entry(params);
}

std::vector<std::byte> image_with_single_extent(std::uint32_t length, std::uint32_t block,
                                                std::uint8_t extent_type = 0) {
  std::vector<std::byte> image = blank_image();
  fill_block(image, kDataLb, kFirstFill);
  fill_block(image, kSecondLb, kSecondFill);
  fill_block(image, kFarLb, kFarFill);
  const std::vector<std::byte> allocation = image::encode_short_ad(length, extent_type, block);
  place(image, kIcbLb, ea_icb_entry(allocation, length));
  return image;
}

bool has_failure(const ParseFailureLog& failures, ErrorCode code) {
  for (const ParseFailure& failure : failures.entries()) {
    if (failure.error == code) {
      return true;
    }
  }
  return false;
}

bool has_action(const ParseFailureLog& failures, FailureAction action) {
  for (const ParseFailure& failure : failures.entries()) {
    if (failure.action == action) {
      return true;
    }
  }
  return false;
}

// TU-40-01
TEST(ExtendedAttributeReaderTest, KeepsTheEmbeddedSpaceWhenThereIsNoIcb) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  const std::vector<std::byte> embedded = filled(24, kFirstFill);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces(embedded, lba_of(0), failures, "/a");

  EXPECT_EQ(spaces.embedded, embedded);
  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(failures.entries().empty());
}

// TU-40-02
TEST(ExtendedAttributeReaderTest, ReturnsEmptySpacesWhenTheFileHasNoExtendedAttributes) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces = harness.reader->read_spaces({}, lba_of(0), failures, "/a");

  EXPECT_TRUE(spaces.embedded.empty());
  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(failures.entries().empty());
}

// TU-40-03
TEST(ExtendedAttributeReaderTest, KeepsTheTwoSpacesSeparate) {
  Harness harness(image_with_single_extent(8, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  const std::vector<std::byte> embedded = filled(24, kSecondFill);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces(embedded, lba_of(kIcbLb), failures, "/a");

  EXPECT_EQ(spaces.embedded, embedded);
  EXPECT_EQ(spaces.icb, filled(8, kFirstFill));
  EXPECT_TRUE(failures.entries().empty());
}

// TU-40-04
TEST(ExtendedAttributeReaderTest, ReadsNothingFromAnIcbWhoseInformationLengthIsZero) {
  std::vector<std::byte> image = blank_image();
  fill_block(image, kDataLb, kFirstFill);
  place(image, kIcbLb, ea_icb_entry({}, 0));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(failures.entries().empty());
}

// TU-40-05
TEST(ExtendedAttributeReaderTest, ReadsTheIcbSpaceWhenTheEmbeddedSpaceIsEmpty) {
  Harness harness(image_with_single_extent(16, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  EXPECT_TRUE(spaces.embedded.empty());
  EXPECT_EQ(spaces.icb, filled(16, kFirstFill));
}

// TU-40-06
TEST(ExtendedAttributeReaderTest, ConcatenatesTheExtentsOfTheIcbSpace) {
  std::vector<std::byte> image = blank_image();
  fill_block(image, kDataLb, kFirstFill);
  fill_block(image, kSecondLb, kSecondFill);
  std::vector<std::byte> allocation;
  append(allocation, image::encode_short_ad(kLogicalBlockSize, 0, kDataLb));
  append(allocation, image::encode_short_ad(100, 0, kSecondLb));
  place(image, kIcbLb, ea_icb_entry(allocation, kLogicalBlockSize + 100));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  std::vector<std::byte> expected = filled(kLogicalBlockSize, kFirstFill);
  append(expected, filled(100, kSecondFill));
  EXPECT_EQ(spaces.icb, expected);
  EXPECT_TRUE(failures.entries().empty());
}

// TU-40-07
TEST(ExtendedAttributeReaderTest, SkipsAnIcbOnAnUnknownPartition) {
  Harness harness(image_with_single_extent(16, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  const std::vector<std::byte> embedded = filled(8, kSecondFill);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces(embedded, lba_of(kIcbLb, kUnknownPartitionRef), failures, "/a");

  EXPECT_EQ(spaces.embedded, embedded);
  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(has_action(failures, FailureAction::kSkipped));
}

// TU-40-08
TEST(ExtendedAttributeReaderTest, SkipsAnIcbThatCannotBeParsed) {
  Harness harness(blank_image());
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kZeroLb), failures, "/a");

  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(has_action(failures, FailureAction::kSkipped));
}

// TU-40-09
TEST(ExtendedAttributeReaderTest, SkipsAnIcbThatIsNotAFileEntry) {
  std::vector<std::byte> image = blank_image();
  place(image, kNotIcbLb, image::build_allocation_extent_descriptor(kNotIcbLb, 0, {}));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kNotIcbLb), failures, "/a");

  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kUnknownDescriptor));
  EXPECT_TRUE(has_action(failures, FailureAction::kSkipped));
}

// TU-40-10
TEST(ExtendedAttributeReaderTest, ReadsAnIcbSpaceEmbeddedInTheIcbItself) {
  std::vector<std::byte> image = blank_image();
  const std::vector<std::byte> data = filled(12, kSecondFill);
  place(image, kIcbLb, ea_icb_entry(data, data.size(), kAdTypeEmbedded));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  EXPECT_EQ(spaces.icb, data);
  EXPECT_TRUE(failures.entries().empty());
}

// TU-40-11
TEST(ExtendedAttributeReaderTest, SkipsAnExtentThatIsDeclaredNotRecorded) {
  std::vector<std::byte> image = blank_image();
  fill_block(image, kDataLb, kFirstFill);
  fill_block(image, kSecondLb, kSecondFill);
  std::vector<std::byte> allocation;
  append(allocation, image::encode_short_ad(kLogicalBlockSize, 1, kDataLb));
  append(allocation, image::encode_short_ad(100, 0, kSecondLb));
  place(image, kIcbLb, ea_icb_entry(allocation, kLogicalBlockSize + 100));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  EXPECT_EQ(spaces.icb, filled(100, kSecondFill));
}

// TU-40-12
TEST(ExtendedAttributeReaderTest, StopsAtAnExtentOnAnUnknownPartition) {
  std::vector<std::byte> image = blank_image();
  const std::vector<std::byte> allocation =
      image::encode_long_ad(100, 0, kDataLb, kUnknownPartitionRef);
  place(image, kIcbLb, ea_icb_entry(allocation, 100, kAdTypeLong));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(has_action(failures, FailureAction::kTruncated));
}

// TU-40-13
TEST(ExtendedAttributeReaderTest, StopsAtAnExtentThatCannotBeRead) {
  Harness harness(image_with_single_extent(100, kFarLb));
  ASSERT_TRUE(harness.refreshed);
  // エクステントを置いた論理ブロック 40 は物理 48 で、2 つ目の ECC ブロック
  // (LBA 32 から) に入る。そこへの READ(10) だけを、再試行の分も含めて失敗させる。
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = kSecondEccBlockLba,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kDeviceIo));
  EXPECT_TRUE(has_action(failures, FailureAction::kTruncated));
}

// TU-40-14
TEST(ExtendedAttributeReaderTest, StopsAtAnExtentThatIsNotRecordedOnTheMedium) {
  Harness harness(image_with_single_extent(100, kFarLb), kLastRecorded);
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(has_failure(failures, ErrorCode::kCorruptExtentList));
  EXPECT_TRUE(has_action(failures, FailureAction::kTruncated));
}

// TU-40-15
TEST(ExtendedAttributeReaderTest, TruncatesTheIcbSpaceAtThePerFileLimit) {
  Harness harness(image_with_single_extent(32, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  const std::vector<std::byte> embedded = filled(kMaxExtendedAttributeBytes - 16, kSecondFill);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces(embedded, lba_of(kIcbLb), failures, "/a");

  EXPECT_EQ(spaces.embedded.size(), kMaxExtendedAttributeBytes - 16);
  EXPECT_EQ(spaces.icb, filled(16, kFirstFill));
  EXPECT_TRUE(has_failure(failures, ErrorCode::kTruncatedDescriptor));
  EXPECT_TRUE(has_action(failures, FailureAction::kTruncated));
}

// TU-40-16
TEST(ExtendedAttributeReaderTest, TruncatesAnEmbeddedSpaceThatExceedsThePerFileLimit) {
  Harness harness(image_with_single_extent(16, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  const std::vector<std::byte> embedded = filled(kMaxExtendedAttributeBytes + 1, kSecondFill);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces(embedded, lba_of(kIcbLb), failures, "/a");

  EXPECT_EQ(spaces.embedded.size(), kMaxExtendedAttributeBytes);
  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_EQ(failures.entries().size(), 2U);
}

// TU-40-17
TEST(ExtendedAttributeReaderTest, KeepsASpaceThatIsExactlyAtThePerFileLimit) {
  Harness harness(image_with_single_extent(16, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  const std::vector<std::byte> embedded = filled(kMaxExtendedAttributeBytes - 16, kSecondFill);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces(embedded, lba_of(kIcbLb), failures, "/a");

  EXPECT_EQ(spaces.embedded.size() + spaces.icb.size(), kMaxExtendedAttributeBytes);
  EXPECT_TRUE(failures.entries().empty());
}

// TU-40-18
TEST(ExtendedAttributeReaderTest, StopsReadingExtentsOnceTheBudgetIsFilled) {
  std::vector<std::byte> image = blank_image();
  fill_block(image, kDataLb, kFirstFill);
  fill_block(image, kFarLb, kFarFill);
  std::vector<std::byte> allocation;
  append(allocation, image::encode_short_ad(kLogicalBlockSize, 0, kDataLb));
  append(allocation, image::encode_short_ad(kLogicalBlockSize, 0, kFarLb));
  place(image, kIcbLb, ea_icb_entry(allocation, 1000));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  // 2 本目のエクステント (物理 48) を読もうとすれば失敗する。読まないことを、
  // 読み出しの失敗が記録されないことで確かめる。
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = kSecondEccBlockLba,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  EXPECT_EQ(spaces.icb, filled(1000, kFirstFill));
  EXPECT_FALSE(has_failure(failures, ErrorCode::kDeviceIo));
  EXPECT_FALSE(has_action(failures, FailureAction::kTruncated));
}

// TU-40-19
TEST(ExtendedAttributeReaderTest, RecordsAFailureWithoutAPathWhenThePathIsUnknown) {
  Harness harness(image_with_single_extent(16, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb, kUnknownPartitionRef), failures, "");

  EXPECT_TRUE(spaces.icb.empty());
  ASSERT_EQ(failures.entries().size(), 1U);
  EXPECT_FALSE(failures.entries()[0].path.has_value());
}

// TU-40-20
TEST(ExtendedAttributeReaderTest, RecordsAFailureEvenWhenWarningsAreDisabled) {
  Harness harness(image_with_single_extent(16, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  harness.logger.set_level(LogLevel::kError);
  ParseFailureLog failures(16);

  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb, kUnknownPartitionRef), failures, "/a");

  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_EQ(failures.entries().size(), 1U);
}

// TU-40-21
TEST(ExtendedAttributeReaderTest, ReadsAnIcbWhoseLogicalBlockNumberIsZero) {
  Harness harness(image_with_single_extent(16, kDataLb));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  // Logical Block Number が 0 でも、Partition Reference Number が 0 でなければ ICB は「有る」。
  // 解決できない partition を指すため、読み出しは失敗として記録される。
  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(0, kUnknownPartitionRef), failures, "/a");

  EXPECT_TRUE(spaces.icb.empty());
  EXPECT_TRUE(has_action(failures, FailureAction::kSkipped));
}

// TU-40-22
TEST(ExtendedAttributeReaderTest, ReadsAnExtentLongerThanAChunk) {
  // Given
  constexpr std::uint32_t kFirstLb = 10;
  constexpr std::uint32_t kBlocks = 35;
  std::vector<std::byte> image = blank_image();
  std::vector<std::byte> expected;
  for (std::uint32_t index = 0; index < kBlocks; ++index) {
    const auto fill = static_cast<std::byte>(index + 1);
    fill_block(image, kFirstLb + index, fill);
    append(expected, filled(kLogicalBlockSize, fill));
  }
  const std::vector<std::byte> allocation =
      image::encode_short_ad(kBlocks * kLogicalBlockSize, 0, kFirstLb);
  place(image, kIcbLb, ea_icb_entry(allocation, expected.size()));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);

  // When
  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  // Then
  EXPECT_EQ(spaces.icb, expected);
  EXPECT_TRUE(failures.entries().empty());
}

// TU-40-23
TEST(ExtendedAttributeReaderTest, DoesNotReadTheBlocksBeyondThePerFileLimit) {
  // Given
  constexpr std::size_t kLeft = std::size_t{4} * kLogicalBlockSize;
  std::vector<std::byte> image = blank_image();
  constexpr std::uint32_t kLength = 40 * kLogicalBlockSize;
  place(image, kDataLb, filled(kLength, kFirstFill));
  place(image, kIcbLb, ea_icb_entry(image::encode_short_ad(kLength, 0, kDataLb), kLength));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  // 上限より後ろのブロックだけがある 2 つ目の ECC ブロックの読み出しを失敗させる。
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = kSecondEccBlockLba,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  const std::vector<std::byte> embedded = filled(kMaxExtendedAttributeBytes - kLeft, kSecondFill);
  ParseFailureLog failures(16);

  // When
  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces(embedded, lba_of(kIcbLb), failures, "/a");

  // Then
  EXPECT_EQ(spaces.icb, filled(kLeft, kFirstFill));
  EXPECT_FALSE(has_failure(failures, ErrorCode::kDeviceIo));
}

constexpr PartitionRef kMetadataRef = 1;
constexpr std::uint32_t kMetadataFileIcbLb = 2;
constexpr std::uint32_t kMetadataBlocks = 2;

std::vector<PartitionEntry> partitions_with_metadata() {
  const LogicalBlockAddress metadata_file_icb = lba_of(kMetadataFileIcbLb);
  return {PartitionEntry{.reference_number = kPartitionRef,
                         .kind = PartitionMapKind::kPhysical,
                         .starting_location = kPartitionStart,
                         .length_blocks = kTotalBlocks - kPartitionStart,
                         .free_blocks = 0,
                         .metadata_payload = std::nullopt},
          PartitionEntry{.reference_number = kMetadataRef,
                         .kind = PartitionMapKind::kMetadata,
                         .starting_location = 0,
                         .length_blocks = kMetadataBlocks,
                         .free_blocks = 0,
                         .metadata_payload = MetadataPartitionMapPayload{
                             .metadata_file_icb = metadata_file_icb,
                             .metadata_mirror_file_icb = metadata_file_icb,
                             .metadata_bitmap_file_icb = std::nullopt,
                             .allocation_unit_size = 1,
                             .alignment_unit_size = 1,
                             .duplicate_metadata_flag = false,
                             .read_only_partition = std::nullopt}}};
}

// TU-40-24
TEST(ExtendedAttributeReaderTest, ReadsAnExtentAcrossTheRunsOfTheMetadataFile) {
  // Given
  constexpr std::uint32_t kLength = kMetadataBlocks * kLogicalBlockSize;
  std::vector<std::byte> image = blank_image();
  fill_block(image, kDataLb, kFirstFill);
  fill_block(image, kFarLb, kFarFill);
  std::vector<std::byte> runs = image::encode_short_ad(kLogicalBlockSize, 0, kDataLb);
  append(runs, image::encode_short_ad(kLogicalBlockSize, 0, kFarLb));
  place(image, kMetadataFileIcbLb,
        image::build_file_entry({.tag_location = kMetadataFileIcbLb,
                                 .file_type = 5,
                                 .icb_flags = kAdTypeShort,
                                 .information_length = kLength,
                                 .allocation_descriptors = runs}));
  place(image, kIcbLb,
        ea_icb_entry(image::encode_long_ad(kLength, 0, 0, kMetadataRef), kLength, kAdTypeLong));
  Harness harness(std::move(image));
  ASSERT_TRUE(harness.refreshed);
  ParseFailureLog failures(16);
  harness.partitions = PartitionMapper(partitions_with_metadata());
  ASSERT_TRUE(harness.partitions.resolve_metadata(*harness.prefetcher, *harness.adr, failures,
                                                  harness.logger));

  // When
  const ExtendedAttributeSpaces spaces =
      harness.reader->read_spaces({}, lba_of(kIcbLb), failures, "/a");

  // Then
  std::vector<std::byte> expected = filled(kLogicalBlockSize, kFirstFill);
  append(expected, filled(kLogicalBlockSize, kFarFill));
  EXPECT_EQ(spaces.icb, expected);
  EXPECT_TRUE(failures.entries().empty());
}

}  // namespace
}  // namespace rurifs
