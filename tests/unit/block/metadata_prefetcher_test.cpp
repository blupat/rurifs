#include "rurifs/block/metadata_prefetcher.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kTotalBlocks = 4096;

constexpr std::uint8_t kSenseKeyHardwareError = 0x4;

constexpr std::size_t kChunkBytes = std::size_t{256} * 1024;
constexpr std::uint64_t kChunkBlocks = kChunkBytes / kLogicalBlockSize;

// Blank Check の読み直しはリトライを伴わないため `Sleeper` は呼ばれない。
void no_sleep(std::chrono::milliseconds /*duration*/) {}

std::vector<std::byte> make_image() {
  std::vector<std::byte> image(kTotalBlocks * kLogicalBlockSize, std::byte{0});
  for (std::uint64_t block = 0; block < kTotalBlocks; ++block) {
    const std::size_t offset = block * kLogicalBlockSize;
    image[offset] = static_cast<std::byte>(block & 0xFFU);
    image[offset + 1] = static_cast<std::byte>((block >> 8U) & 0xFFU);
  }
  return image;
}

std::uint32_t marker_of(std::span<const std::byte> block) {
  return static_cast<std::uint32_t>(block[0]) | (static_cast<std::uint32_t>(block[1]) << 8U);
}

struct DeviceSetup {
  std::size_t chunk_bytes = kChunkBytes;
  std::uint32_t max_transfer_blocks = 128;

  std::optional<Lba> last_recorded;

  std::optional<Lba> unrecorded_start;

  // 空でなければ、SRM-POW の BD-R としてこのトラックを答える。
  std::vector<TrackProfile> tracks;
};

ImageOpticalDevice::Config device_config(const DeviceSetup& setup) {
  ImageOpticalDevice::Config config;
  config.max_transfer_blocks = setup.max_transfer_blocks;
  config.media.last_recorded_valid = setup.last_recorded.has_value();
  config.media.last_recorded_address = setup.last_recorded.value_or(0);
  config.media.unrecorded_start = setup.unrecorded_start;
  config.media.tracks = setup.tracks;
  return config;
}

MediaInfo media_of(const DeviceSetup& setup) {
  if (setup.last_recorded.has_value() || !setup.tracks.empty()) {
    return MediaInfo{.type = MediaType::kBdR,
                     .status = DiscStatus::kIncomplete,
                     .total_blocks = kTotalBlocks,
                     .sequential_without_pow = true};
  }
  return MediaInfo{
      .type = MediaType::kBdRe, .status = DiscStatus::kFinalized, .total_blocks = kTotalBlocks};
}

struct Harness {
  Harness() : Harness(DeviceSetup{}) {}

  explicit Harness(const DeviceSetup& setup)
      : device(make_image(), device_config(setup)),
        lock(device, statistics, logger),
        range(media_of(setup)),
        reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep) {
    {
      DeviceSession session = lock.begin_session("recorded-range");
      refreshed = range.refresh(session);
    }
    const ChunkSize chunk = ChunkSize::from_bytes(setup.chunk_bytes);
    transfer = TransferUnit::create(chunk, setup.max_transfer_blocks);
    const TransferUnit* unit = transfer.value_or_null();
    if (unit == nullptr) {
      return;
    }
    prefetcher.emplace(lock, range, reader, statistics, chunk, *unit);
  }

  [[nodiscard]] bool ready() const { return prefetcher.has_value(); }

  [[nodiscard]] std::uint64_t commands_since(std::uint64_t baseline) const {
    return statistics.snapshot().commands_issued - baseline;
  }

  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
  RecordedRangeMap range;
  RetryingBlockReader reader;
  Result<void> refreshed;
  Result<TransferUnit> transfer = Error{};
  std::optional<MetadataPrefetcher> prefetcher;
};

PhysicalExtent extent(Lba start, std::uint64_t blocks) {
  return PhysicalExtent{.start_lba = start, .block_count = blocks};
}

void inject_always(ImageOpticalDevice& device, SenseData sense) {
  device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                          .lba = std::nullopt,
                                          .skip_count = 0,
                                          .fire_count = 0,
                                          .sense = sense});
}

// READ(10) だけを、センスを伴わない失敗（タイムアウトなど）にする。
class SenselessReadDevice final : public OpticalDevice {
 public:
  explicit SenselessReadDevice(ImageOpticalDevice& inner) : inner_(inner) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    if (std::to_integer<std::uint8_t>(cdb[0]) == kOpcodeRead10) {
      return CommandOutcome{
          .status = kScsiStatusCheckCondition, .sense = std::nullopt, .transferred = 0};
    }
    return inner_.execute(cdb, data, timeout);
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override { return inner_.capabilities(); }

 private:
  ImageOpticalDevice& inner_;
};

SenseData blank_check() {
  return SenseData{.sense_key = kSenseKeyBlankCheck, .asc = 0x00, .ascq = 0x00};
}

// TU-31-01
TEST(MetadataPrefetcherTest, PlansOneChunkForASingleExtent) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(0, 1)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_EQ(chunks[0].start_lba, 0U);
  EXPECT_EQ(chunks[0].block_count, kLogicalBlocksPerEccBlock);
}

// TU-31-02
TEST(MetadataPrefetcherTest, SortsExtentsIntoAscendingOrder) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(1024, 32), extent(64, 32)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 2U);
  EXPECT_EQ(chunks[0].start_lba, 64U);
  EXPECT_EQ(chunks[1].start_lba, 1024U);
}

// TU-31-03
TEST(MetadataPrefetcherTest, MergesOverlappingExtents) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(0, 64), extent(32, 64)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_EQ(chunks[0].start_lba, 0U);
  EXPECT_EQ(chunks[0].block_count, 96U);
}

// TU-31-04
TEST(MetadataPrefetcherTest, MergesAdjacentExtents) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(0, 32), extent(32, 32)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_EQ(chunks[0].block_count, 64U);
}

// TU-31-05
TEST(MetadataPrefetcherTest, AbsorbsAGapSmallerThanTheChunkSize) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  // 隙間は 32 ブロック (64 KiB) であり、C = 256 KiB を下回る。
  const std::vector<PhysicalExtent> extents{extent(0, 32), extent(64, 32)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_EQ(chunks[0].block_count, 96U);
}

// TU-31-06
TEST(MetadataPrefetcherTest, KeepsAGapLargerThanTheChunkSize) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  // 隙間は 160 ブロック (320 KiB) であり、C = 256 KiB を上回る。
  const std::vector<PhysicalExtent> extents{extent(0, 32), extent(192, 32)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  EXPECT_EQ(chunks.size(), 2U);
}

// TU-31-07
TEST(MetadataPrefetcherTest, KeepsAGapOfExactlyTheChunkSize) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  // 隙間は 128 ブロックで C とちょうど等しい。連結しない側に倒す。
  const std::vector<PhysicalExtent> extents{extent(0, 32), extent(160, 32)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  EXPECT_EQ(chunks.size(), 2U);
}

// TU-31-08
TEST(MetadataPrefetcherTest, ClipsAnExtentAtTheRecordedEnd) {
  DeviceSetup setup;
  setup.last_recorded = 255;  // 記録済み終端は ECC 境界へ切り上げた 256
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(224, 64)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_EQ(chunks[0].start_lba, 224U);
  EXPECT_EQ(chunks[0].block_count, 32U);
}

// TU-31-09
TEST(MetadataPrefetcherTest, PlansNothingForAFullyUnrecordedExtent) {
  DeviceSetup setup;
  setup.last_recorded = 255;
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(512, 32)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  EXPECT_TRUE(chunks.empty());
}

// TU-31-10
TEST(MetadataPrefetcherTest, AlignsTheStartDownToAnEccBoundary) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(33, 1)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_EQ(chunks[0].start_lba, 32U);
  EXPECT_EQ(chunks[0].block_count, 32U);
}

// TU-31-11
TEST(MetadataPrefetcherTest, AlignsTheLengthUpToAnEccBoundary) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(0, 33)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 1U);
  EXPECT_EQ(chunks[0].block_count, 64U);
}

// TU-31-12
TEST(MetadataPrefetcherTest, SplitsAnExtentLongerThanTheChunkSize) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents{extent(0, 300)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);

  ASSERT_EQ(chunks.size(), 3U);
  EXPECT_EQ(chunks[0].block_count, kChunkBlocks);
  EXPECT_EQ(chunks[1].start_lba, kChunkBlocks);
  EXPECT_EQ(chunks[2].start_lba, 2 * kChunkBlocks);
  EXPECT_EQ(chunks[2].block_count, 64U);  // 320 ブロックへ切り上げた残り
}

// TU-31-13
TEST(MetadataPrefetcherTest, RecordsTheKpiDenominatorsWhenCaching) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  // 隙間は吸収されるが、分母は吸収前の 64 ブロック分である。
  const std::vector<PhysicalExtent> extents{extent(0, 32), extent(64, 32)};
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);
  ASSERT_EQ(chunks.size(), 1U);
  const StatisticsView planned = harness.statistics.snapshot();
  EXPECT_EQ(planned.metadata_extent_bytes, 0U);
  EXPECT_EQ(planned.chunk_bytes, 0U);
  EXPECT_EQ(planned.transfer_bytes, 0U);

  harness.prefetcher->cache(extents);

  const StatisticsView view = harness.statistics.snapshot();
  EXPECT_EQ(view.metadata_extent_bytes, 64U * kLogicalBlockSize);
  EXPECT_EQ(view.chunk_bytes, kChunkBytes);
  EXPECT_EQ(view.transfer_bytes, kChunkBytes);
}

// TU-31-14
TEST(MetadataPrefetcherTest, TakesASingleSessionForAllChunks) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<Chunk> chunks{Chunk{.start_lba = 0, .block_count = 32},
                                  Chunk{.start_lba = 1024, .block_count = 32}};
  const std::uint64_t baseline = harness.lock.wait_statistics().acquisitions;

  const Result<ChunkStore> store = harness.prefetcher->load(chunks);

  ASSERT_NE(store.value_or_null(), nullptr);
  EXPECT_EQ(harness.lock.wait_statistics().acquisitions - baseline, 1U);
}

// TU-31-15
TEST(MetadataPrefetcherTest, ReadsTheContentsOfARecordedChunk) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<Chunk> chunks{Chunk{.start_lba = 64, .block_count = 64}};
  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(marker_of(store->bytes(64, 1)), 64U);
  EXPECT_EQ(marker_of(store->bytes(127, 1)), 127U);
}

// TU-31-16
TEST(MetadataPrefetcherTest, SplitsAChunkIntoTransferUnits) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 32;  // T = 64 KiB
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());

  const std::vector<Chunk> chunks{Chunk{.start_lba = 0, .block_count = kChunkBlocks}};
  const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;

  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(harness.commands_since(baseline), 4U);
  EXPECT_EQ(marker_of(store->bytes(127, 1)), 127U);
}

// TU-31-17
TEST(MetadataPrefetcherTest, DoesNotLetATransferCrossAChunkBoundary) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 64;  // T = 128 KiB。96 ブロックのチャンクを割り切らない
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());

  const std::vector<Chunk> chunks{Chunk{.start_lba = 0, .block_count = 96},
                                  Chunk{.start_lba = 1024, .block_count = 96}};
  const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;

  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  // チャンクを跨いでまとめれば 3 本で済む。跨がないため各チャンクが 2 本になる。
  EXPECT_EQ(harness.commands_since(baseline), 4U);
  EXPECT_EQ(marker_of(store->bytes(1024 + 95, 1)), 1024U + 95U);
}

// TU-31-18
TEST(MetadataPrefetcherTest, RereadsTheBlankTransferByEccBlock) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 32;
  setup.unrecorded_start = 200;  // 192〜223 の ECC ブロックが未記録に掛かる
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());

  const std::vector<Chunk> chunks{Chunk{.start_lba = 128, .block_count = kChunkBlocks}};
  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(marker_of(store->bytes(191, 1)), 191U);  // 直前の ECC ブロックは読めている
  EXPECT_EQ(marker_of(store->bytes(192, 1)), 0U);
  EXPECT_EQ(marker_of(store->bytes(240, 1)), 0U);
}

// TU-31-19
TEST(MetadataPrefetcherTest, DoesNotSpendRetriesOnTheBlankBoundary) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 32;
  setup.unrecorded_start = 200;
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());

  const std::vector<Chunk> chunks{Chunk{.start_lba = 128, .block_count = kChunkBlocks}};
  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  ASSERT_NE(result.value_or_null(), nullptr);
  EXPECT_EQ(harness.statistics.snapshot().retries, 0U);
}

// TU-31-20
TEST(MetadataPrefetcherTest, FailsWhenTheDeviceKeepsReturningMediumError) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  inject_always(harness.device,
                SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0x00});

  const std::vector<Chunk> chunks{Chunk{.start_lba = 0, .block_count = 32}};
  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-31-21
TEST(MetadataPrefetcherTest, ReturnsTheBytesOfALbaInsideAChunk) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<Chunk> chunks{Chunk{.start_lba = 64, .block_count = 64}};
  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  const std::span<const std::byte> bytes = store->bytes(96, 2);
  ASSERT_EQ(bytes.size(), 2U * kLogicalBlockSize);
  EXPECT_EQ(marker_of(bytes), 96U);
}

// TU-31-22
TEST(MetadataPrefetcherTest, ReturnsAnEmptySpanForALbaOutsideEveryChunk) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<Chunk> chunks{Chunk{.start_lba = 64, .block_count = 64}};
  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  EXPECT_TRUE(store->bytes(1024, 1).empty());
  // チャンクの手前も受け付けない。
  EXPECT_TRUE(store->bytes(32, 1).empty());
  // 途中から範囲を外れる要求も受け付けない。
  EXPECT_TRUE(store->bytes(120, 16).empty());
}

// TU-31-23
TEST(MetadataPrefetcherTest, SatisfiesTheCommandCountKpi) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 32;
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 300)});
  const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;

  const Result<ChunkStore> result =
      harness.prefetcher->load(std::vector<Chunk>{Chunk{.start_lba = 0, .block_count = 32}});
  ASSERT_NE(result.value_or_null(), nullptr);

  const StatisticsView view = harness.statistics.snapshot();
  const std::uint64_t transfers =
      (view.metadata_extent_bytes + view.transfer_bytes - 1) / view.transfer_bytes;
  EXPECT_LE(harness.commands_since(baseline), transfers * 2);
}

// TU-31-24
TEST(MetadataPrefetcherTest, LoadsNothingForAnEmptyExtentList) {
  Harness harness;
  ASSERT_TRUE(harness.ready());

  const std::vector<PhysicalExtent> extents;
  const std::vector<Chunk> chunks = harness.prefetcher->plan(extents);
  ASSERT_TRUE(chunks.empty());

  const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;
  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(store->size(), 0U);
  EXPECT_EQ(harness.commands_since(baseline), 0U);
}

// TU-31-25
TEST(MetadataPrefetcherTest, KeepsTheDataWhenEveryEccBlockOfTheBlankTransferIsReadable) {
  // 転送 1 本が Blank Check になっても、ECC ブロック単位では全部読める場合がある。
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.device.add_injection_rule(InjectionRule{
      .opcode = kOpcodeRead10, .lba = 0, .skip_count = 0, .fire_count = 1, .sense = blank_check()});

  const std::vector<Chunk> chunks{Chunk{.start_lba = 0, .block_count = kChunkBlocks}};
  const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;

  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(marker_of(store->bytes(127, 1)), 127U);
  // 1 本目の Blank Check に続き、ECC ブロック 4 つを読み直している。
  EXPECT_EQ(harness.commands_since(baseline), 5U);
}

// TU-31-26
TEST(MetadataPrefetcherTest, ReportsAReadErrorFoundWhileRereadingByEccBlock) {
  // 1 本目が Blank Check になり ECC ブロック単位の走査に入るが、その途中で
  // Blank Check ではない失敗が起きる。未記録との区別が付かないため、失敗として返す。
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.device.add_injection_rule(InjectionRule{
      .opcode = kOpcodeRead10, .lba = 0, .skip_count = 0, .fire_count = 1, .sense = blank_check()});
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = kLogicalBlocksPerEccBlock,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});

  const std::vector<Chunk> chunks{Chunk{.start_lba = 0, .block_count = kChunkBlocks}};
  const Result<ChunkStore> result = harness.prefetcher->load(chunks);

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

Chunk ecc_at(Lba start) {
  return Chunk{.start_lba = start, .block_count = kLogicalBlocksPerEccBlock};
}

// `load()` を 1 回呼び、成功したことを確かめて、発行したコマンド数を返す。
// `loaded` を渡せば、読み出した内容をそこに入れる。
std::uint64_t load_counting(Harness& harness, const Chunk& chunk,
                            std::optional<ChunkStore>* loaded = nullptr) {
  const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;
  Result<ChunkStore> result = harness.prefetcher->load(std::vector<Chunk>{chunk});
  ChunkStore* store = result.value_or_null();
  EXPECT_NE(store, nullptr);
  if (loaded != nullptr && store != nullptr) {
    loaded->emplace(std::move(*store));
  }
  return harness.commands_since(baseline);
}

// TU-31-27
TEST(MetadataPrefetcherTest, ReadsTheWholeRangeOnTheFirstLoadAndServesTheRestFromTheCache) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});

  EXPECT_EQ(load_counting(harness, ecc_at(32)), 2U);  // 2 チャンクを 1 転送ずつ

  const std::uint64_t acquisitions = harness.lock.wait_statistics().acquisitions;
  std::optional<ChunkStore> loaded;
  EXPECT_EQ(load_counting(harness, ecc_at(kChunkBlocks + 64), &loaded), 0U);
  EXPECT_EQ(harness.lock.wait_statistics().acquisitions, acquisitions);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(marker_of(loaded->bytes(kChunkBlocks + 64, 1)), kChunkBlocks + 64);
}

// TU-31-28
TEST(MetadataPrefetcherTest, DoesNotCacheOutsideTheRange) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(1024, kChunkBlocks)});

  for (const Lba outside : {Lba{0}, Lba{2048}}) {
    EXPECT_EQ(load_counting(harness, ecc_at(outside)), 1U);
    EXPECT_EQ(load_counting(harness, ecc_at(outside)), 1U);
  }
}

// TU-31-29
TEST(MetadataPrefetcherTest, KeepsReadingAfterAFailedTransferAndKeepsTheReadableEccBlocks) {
  for (const std::uint8_t asc : {kAscUnrecoveredReadError, kAscPositioningError}) {
    DeviceSetup setup;
    setup.max_transfer_blocks = 64;
    Harness harness(setup);
    ASSERT_TRUE(harness.ready());
    harness.device.add_injection_rule(InjectionRule{
        .opcode = kOpcodeRead10,
        .lba = 64,
        .skip_count = 0,
        .fire_count = 0,
        .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = asc, .ascq = 0}});
    harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
    harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});
    ASSERT_GT(load_counting(harness, ecc_at(0)), 0U);

    std::optional<ChunkStore> after;
    EXPECT_EQ(load_counting(harness, ecc_at(kChunkBlocks), &after), 0U);  // 失敗した転送より後ろ
    ASSERT_TRUE(after.has_value());
    EXPECT_EQ(marker_of(after->bytes(kChunkBlocks, 1)), kChunkBlocks);
    std::optional<ChunkStore> salvaged;
    EXPECT_EQ(load_counting(harness, ecc_at(96), &salvaged),
              0U);  // 失敗した転送の読める ECC ブロック
    ASSERT_TRUE(salvaged.has_value());
    EXPECT_EQ(marker_of(salvaged->bytes(96, 1)), 96U);

    const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;
    const Result<ChunkStore> unreadable = harness.prefetcher->load(std::vector<Chunk>{ecc_at(64)});
    const Error* error = unreadable.error_if_failed();
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
    // 読めない ECC ブロックだけを読む（チャンクを読み直さない）。
    EXPECT_EQ(harness.commands_since(baseline),
              std::uint64_t{RetryingBlockReader::Config{}.retry_limit} + 1);
  }
}

// TU-31-30
TEST(MetadataPrefetcherTest, ReadsAheadAndDropsTheLeastRecentlyUsedChunks) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{2} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 4 * kChunkBlocks)});

  EXPECT_EQ(load_counting(harness, ecc_at(0)), 2U);                 // 1〜2 つ目
  EXPECT_EQ(load_counting(harness, ecc_at(2 * kChunkBlocks)), 2U);  // 3〜4 つ目（先読み）
  std::optional<ChunkStore> fourth;
  EXPECT_EQ(load_counting(harness, ecc_at(3 * kChunkBlocks), &fourth), 0U);  // 4 つ目は持っている
  ASSERT_TRUE(fourth.has_value());
  EXPECT_EQ(marker_of(fourth->bytes(3 * kChunkBlocks, 1)), 3 * kChunkBlocks);
  EXPECT_EQ(load_counting(harness, ecc_at(0)), 2U);  // 1 つ目は捨てられていた
}

// TU-31-31
TEST(MetadataPrefetcherTest, DoesNotCacheWhenTheLimitIsBelowOneChunk) {
  for (const std::uint64_t limit : {std::uint64_t{0}, std::uint64_t{kChunkBytes / 2}}) {
    Harness harness;
    ASSERT_TRUE(harness.ready());
    harness.prefetcher->set_cache_limit(limit);
    harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, kChunkBlocks)});

    EXPECT_EQ(load_counting(harness, ecc_at(0)), 1U);
    EXPECT_EQ(load_counting(harness, ecc_at(0)), 1U);
  }
}

// TU-31-32
TEST(MetadataPrefetcherTest, ServesARequestSpanningTwoHeldChunksFromTheCache) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});
  ASSERT_GT(load_counting(harness, ecc_at(0)), 0U);

  std::optional<ChunkStore> loaded;
  EXPECT_EQ(
      load_counting(harness, Chunk{.start_lba = kChunkBlocks - 32, .block_count = 64}, &loaded),
      0U);

  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(marker_of(loaded->bytes(kChunkBlocks - 32, 1)), kChunkBlocks - 32);
  EXPECT_EQ(marker_of(loaded->bytes(kChunkBlocks + 31, 1)), kChunkBlocks + 31);
}

// TU-31-33
TEST(MetadataPrefetcherTest, DropsTheChunkUsedLongestAgo) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{3} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 4 * kChunkBlocks)});

  EXPECT_EQ(load_counting(harness, ecc_at(0)), 3U);  // 1〜3 つ目
  EXPECT_EQ(load_counting(harness, ecc_at(0)), 0U);  // 1 つ目を使い直す
  EXPECT_EQ(load_counting(harness, ecc_at(3 * kChunkBlocks)), 1U);

  EXPECT_EQ(load_counting(harness, ecc_at(0)), 0U);
  // 2 つ目は捨てられていた。先読みの対象の 3 つ目は持っているため、読むのは 2 つ目だけ。
  EXPECT_EQ(load_counting(harness, ecc_at(kChunkBlocks)), 1U);
}

// TU-31-34
TEST(MetadataPrefetcherTest, ReadsOnlyTheHitChunkWhenReadAheadDoesNotFit) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 4 * kChunkBlocks)});

  EXPECT_EQ(load_counting(harness, ecc_at(2 * kChunkBlocks)), 2U);  // 1 つ目、続けて 3 つ目
  EXPECT_EQ(load_counting(harness, ecc_at(2 * kChunkBlocks)), 0U);
  EXPECT_EQ(load_counting(harness, ecc_at(3 * kChunkBlocks)), 1U);
}

// TU-31-35
TEST(MetadataPrefetcherTest, HoldsZerosForTheUnrecordedPartOfTheRange) {
  DeviceSetup setup;
  setup.unrecorded_start = 200;  // 192〜223 の ECC ブロックが未記録に掛かる
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});
  ASSERT_GT(load_counting(harness, ecc_at(0)), 0U);

  std::optional<ChunkStore> recorded;
  EXPECT_EQ(load_counting(harness, ecc_at(160), &recorded), 0U);
  ASSERT_TRUE(recorded.has_value());
  EXPECT_EQ(marker_of(recorded->bytes(160, 1)), 160U);
  std::optional<ChunkStore> unrecorded;
  EXPECT_EQ(load_counting(harness, ecc_at(224), &unrecorded), 0U);
  ASSERT_TRUE(unrecorded.has_value());
  const std::span<const std::byte> zeros = unrecorded->bytes(224, 32);
  EXPECT_TRUE(std::ranges::all_of(zeros, [](std::byte value) { return value == std::byte{0}; }));
}

// TU-31-36
TEST(MetadataPrefetcherTest, ReadsAgainWhereRereadingByEccBlockFailed) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                                  .lba = kChunkBlocks,
                                                  .skip_count = 0,
                                                  .fire_count = 1,
                                                  .sense = blank_check()});
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = kChunkBlocks,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});
  ASSERT_GT(load_counting(harness, ecc_at(0)), 0U);

  EXPECT_EQ(load_counting(harness, ecc_at(64)), 0U);
  const Result<ChunkStore> failed =
      harness.prefetcher->load(std::vector<Chunk>{ecc_at(kChunkBlocks)});
  const Error* error = failed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
}

// TU-31-37
TEST(MetadataPrefetcherTest, StopsFillingWhenTheWholeDeviceFails) {
  const std::uint64_t attempts = std::uint64_t{RetryingBlockReader::Config{}.retry_limit} + 1;
  for (const SenseData sense :
       {SenseData{.sense_key = kSenseKeyNotReady, .asc = kAscMediumNotPresent, .ascq = 0x00},
        SenseData{.sense_key = kSenseKeyNotReady, .asc = 0x04, .ascq = 0x00},
        SenseData{.sense_key = kSenseKeyHardwareError, .asc = 0x00, .ascq = 0x00},
        SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x31, .ascq = 0x00}}) {
    Harness harness;
    ASSERT_TRUE(harness.ready());
    inject_always(harness.device, sense);
    harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
    harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 4 * kChunkBlocks)});
    const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;

    const Result<ChunkStore> result = harness.prefetcher->load(std::vector<Chunk>{ecc_at(0)});

    const Error* error = result.error_if_failed();
    ASSERT_NE(error, nullptr);
    ASSERT_TRUE(error->sense.has_value());
    EXPECT_EQ(error->sense->sense_key, sense.sense_key);
    EXPECT_EQ(error->sense->asc, sense.asc);
    // 最初の転送と、要求したチャンクの直接の読み出しだけ（それぞれリトライを含む）。
    EXPECT_LE(harness.commands_since(baseline), 2 * attempts);
  }
}

// TU-31-38
TEST(MetadataPrefetcherTest, StopsSalvagingWhenTheWholeDeviceFails) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 64;
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = 64,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  harness.device.add_injection_rule(InjectionRule{
      .opcode = kOpcodeRead10,
      .lba = 96,
      .skip_count = 0,
      .fire_count = 0,
      .sense = SenseData{.sense_key = kSenseKeyHardwareError, .asc = 0x00, .ascq = 0}});
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});
  ASSERT_GT(load_counting(harness, ecc_at(0)), 0U);

  // 読み直しを打ち切ったため、2 つ目のチャンクは読んでいない。
  EXPECT_GT(load_counting(harness, ecc_at(kChunkBlocks)), 0U);
}

// TU-31-39
TEST(MetadataPrefetcherTest, ServesARequestAcrossTransfersFromTheCache) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 64;
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});
  ASSERT_GT(load_counting(harness, ecc_at(0)), 0U);

  std::optional<ChunkStore> loaded;
  EXPECT_EQ(load_counting(harness, Chunk{.start_lba = 32, .block_count = 64}, &loaded), 0U);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(marker_of(loaded->bytes(32, 1)), 32U);
  EXPECT_EQ(marker_of(loaded->bytes(95, 1)), 95U);
}

// TU-31-40
TEST(MetadataPrefetcherTest, ServesARequestAcrossSalvagedEccBlocksFromTheCache) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 128;
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = 0,
                    .skip_count = 0,
                    .fire_count = RetryingBlockReader::Config{}.retry_limit + 1,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeRead10,
                    .lba = 96,
                    .skip_count = 0,
                    .fire_count = 0,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = 0x11, .ascq = 0}});
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, kChunkBlocks)});
  ASSERT_GT(load_counting(harness, ecc_at(0)), 0U);

  std::optional<ChunkStore> loaded;
  EXPECT_EQ(load_counting(harness, Chunk{.start_lba = 32, .block_count = 64}, &loaded), 0U);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(marker_of(loaded->bytes(32, 1)), 32U);
  EXPECT_EQ(marker_of(loaded->bytes(95, 1)), 95U);
}

// TU-31-41
TEST(MetadataPrefetcherTest, DoesNotTreatAnExtentAfterAnUnrecordedGapAsZeros) {
  DeviceSetup setup;
  setup.max_transfer_blocks = 32;
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());
  harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                                  .lba = 32,
                                                  .skip_count = 0,
                                                  .fire_count = 0,
                                                  .sense = blank_check()});
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 32), extent(96, 32)});
  ASSERT_GT(load_counting(harness, ecc_at(0)), 0U);

  std::optional<ChunkStore> loaded;
  EXPECT_EQ(load_counting(harness, ecc_at(96), &loaded), 0U);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(marker_of(loaded->bytes(96, 1)), 96U);
}

// TU-31-42
TEST(MetadataPrefetcherTest, MergesExtentsSharingAnEccBlock) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 20), extent(25, 15)});

  EXPECT_EQ(load_counting(harness, ecc_at(0)), 1U);  // 1 つのチャンクを 1 転送で読む
  std::optional<ChunkStore> loaded;
  EXPECT_EQ(load_counting(harness, ecc_at(0), &loaded), 0U);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(marker_of(loaded->bytes(25, 1)), 25U);
}

// TU-31-43
TEST(MetadataPrefetcherTest, StopsFillingWhenRereadingByEccBlockFailsOnTheWholeDevice) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.device.add_injection_rule(InjectionRule{
      .opcode = kOpcodeRead10, .lba = 0, .skip_count = 0, .fire_count = 1, .sense = blank_check()});
  harness.device.add_injection_rule(InjectionRule{
      .opcode = kOpcodeRead10,
      .lba = 0,
      .skip_count = 0,
      .fire_count = 0,
      .sense = SenseData{.sense_key = kSenseKeyHardwareError, .asc = 0x00, .ascq = 0}});
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});
  static_cast<void>(harness.prefetcher->load(std::vector<Chunk>{ecc_at(0)}));

  // 打ち切ったため、2 つ目のチャンクは読んでいない。
  EXPECT_GT(load_counting(harness, ecc_at(kChunkBlocks)), 0U);
}

// TU-31-44
TEST(MetadataPrefetcherTest, StopsFillingWithinALoadSpanningTwoChunks) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  inject_always(harness.device,
                SenseData{.sense_key = kSenseKeyHardwareError, .asc = 0x00, .ascq = 0x00});
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 4 * kChunkBlocks)});
  const std::uint64_t baseline = harness.statistics.snapshot().commands_issued;

  const Result<ChunkStore> result = harness.prefetcher->load(
      std::vector<Chunk>{Chunk{.start_lba = kChunkBlocks - 32, .block_count = 64}});

  EXPECT_NE(result.error_if_failed(), nullptr);
  // 打ち切った後は、同じ load() の中で次のチャンクを読まない。
  const std::uint64_t attempts = std::uint64_t{RetryingBlockReader::Config{}.retry_limit} + 1;
  EXPECT_LE(harness.commands_since(baseline), 2 * attempts);
}

// TU-31-50
TEST(MetadataPrefetcherTest, StopsFillingWhenAReadFailsWithoutSense) {
  const DeviceSetup setup;
  ImageOpticalDevice image(make_image(), device_config(setup));
  SenselessReadDevice device(image);
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  RecordedRangeMap range(media_of(setup));
  {
    DeviceSession session = lock.begin_session("recorded-range");
    ASSERT_TRUE(range.refresh(session).has_value());
  }
  RetryingBlockReader reader(statistics, logger, RetryingBlockReader::Config{}, no_sleep);
  const ChunkSize chunk = ChunkSize::from_bytes(setup.chunk_bytes);
  const Result<TransferUnit> transfer = TransferUnit::create(chunk, setup.max_transfer_blocks);
  const TransferUnit* unit = transfer.value_or_null();
  ASSERT_NE(unit, nullptr);
  MetadataPrefetcher prefetcher(lock, range, reader, statistics, chunk, *unit);
  prefetcher.set_cache_limit(std::uint64_t{4} * kChunkBytes);
  prefetcher.cache(std::vector<PhysicalExtent>{extent(0, 4 * kChunkBlocks)});
  const std::uint64_t baseline = statistics.snapshot().commands_issued;

  const Result<ChunkStore> result = prefetcher.load(std::vector<Chunk>{ecc_at(0)});

  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_FALSE(error->sense.has_value());
  const std::uint64_t attempts = std::uint64_t{RetryingBlockReader::Config{}.retry_limit} + 1;
  EXPECT_LE(statistics.snapshot().commands_issued - baseline, 2 * attempts);
}

// TU-31-45
TEST(MetadataPrefetcherTest, ReadsOnlyThePartsOutsideTheRangeFromTheDevice) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(1024 + 32, 32)});

  std::optional<ChunkStore> loaded;
  // 範囲の読み込み 1 回と、範囲の前と後ろの直接の読み出し 1 回ずつ。
  EXPECT_EQ(load_counting(harness, Chunk{.start_lba = 1024, .block_count = 96}, &loaded), 3U);
  ASSERT_TRUE(loaded.has_value());
  for (const Lba lba : {Lba{1024}, Lba{1024 + 32}, Lba{1024 + 95}}) {
    EXPECT_EQ(marker_of(loaded->bytes(lba, 1)), lba & 0xFFFFU);
  }
}

// TU-31-46
TEST(MetadataPrefetcherTest, KeepsReadingTransfersAfterABlankTransferThatIsFullyReadable) {
  for (const bool cached : {true, false}) {
    DeviceSetup setup;
    setup.max_transfer_blocks = 32;
    Harness harness(setup);
    ASSERT_TRUE(harness.ready());
    harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                                    .lba = 0,
                                                    .skip_count = 0,
                                                    .fire_count = 1,
                                                    .sense = blank_check()});
    if (cached) {
      harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
      harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 2 * kChunkBlocks)});
    }

    std::optional<ChunkStore> loaded;
    static_cast<void>(
        load_counting(harness, Chunk{.start_lba = 0, .block_count = kChunkBlocks}, &loaded));

    ASSERT_TRUE(loaded.has_value());
    for (const Lba lba : {Lba{1}, Lba{32}, Lba{64}, Lba{96}}) {
      EXPECT_EQ(marker_of(loaded->bytes(lba, 1)), lba) << "cached=" << cached;
    }
  }
}

// TU-31-47
TEST(MetadataPrefetcherTest, TreatsOnlyTheBlankEccBlockAsUnrecorded) {
  for (const bool cached : {true, false}) {
    Harness harness;
    ASSERT_TRUE(harness.ready());
    harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                                    .lba = 0,
                                                    .skip_count = 0,
                                                    .fire_count = 1,
                                                    .sense = blank_check()});
    harness.device.add_injection_rule(InjectionRule{.opcode = kOpcodeRead10,
                                                    .lba = 32,
                                                    .skip_count = 0,
                                                    .fire_count = 0,
                                                    .sense = blank_check()});
    if (cached) {
      harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
      harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, kChunkBlocks)});
    }

    std::optional<ChunkStore> loaded;
    static_cast<void>(
        load_counting(harness, Chunk{.start_lba = 0, .block_count = kChunkBlocks}, &loaded));

    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(marker_of(loaded->bytes(1, 1)), 1U) << "cached=" << cached;
    const std::span<const std::byte> blank = loaded->bytes(32, 32);
    EXPECT_TRUE(std::ranges::all_of(blank, [](std::byte value) { return value == std::byte{0}; }))
        << "cached=" << cached;
    EXPECT_EQ(marker_of(loaded->bytes(64, 1)), 64U) << "cached=" << cached;
    EXPECT_EQ(marker_of(loaded->bytes(96, 1)), 96U) << "cached=" << cached;
  }
}

// TU-31-48
TEST(MetadataPrefetcherTest, AbsorbsAGapShorterThanAChunkIntoTheCacheRange) {
  Harness harness;
  ASSERT_TRUE(harness.ready());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(0, 32), extent(64, 32)});

  EXPECT_EQ(load_counting(harness, ecc_at(0)), 1U);  // 隙間ごと 1 つのチャンクを 1 転送で読む
  std::optional<ChunkStore> loaded;
  EXPECT_EQ(load_counting(harness, ecc_at(64), &loaded), 0U);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(marker_of(loaded->bytes(64, 1)), 64U);
}

// TU-31-49
TEST(MetadataPrefetcherTest, ReadsTheNextTrackAfterAnAbsorbedGapWithoutReadingPastTheLra) {
  DeviceSetup setup;
  setup.tracks = {
      TrackProfile{.session = 1,
                   .start = 0,
                   .size = 128,
                   .next_writable_address = 0,
                   .last_recorded_address = 95,
                   .next_writable_valid = false,
                   .last_recorded_valid = true},
      TrackProfile{.session = 2,
                   .start = 128,
                   .size = kTotalBlocks - 128,
                   .next_writable_address = 0,
                   .last_recorded_address = kTotalBlocks - 1,
                   .next_writable_valid = false,
                   .last_recorded_valid = true},
  };
  Harness harness(setup);
  ASSERT_TRUE(harness.ready());
  ASSERT_TRUE(harness.refreshed.has_value());
  harness.prefetcher->set_cache_limit(std::uint64_t{4} * kChunkBytes);
  harness.prefetcher->cache(std::vector<PhysicalExtent>{extent(64, 32), extent(160, 32)});
  const std::uint64_t bytes_before = harness.statistics.snapshot().bytes_read;

  std::optional<ChunkStore> loaded;
  static_cast<void>(load_counting(harness, ecc_at(160), &loaded));

  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(marker_of(loaded->bytes(160, 1)), 160U);
  // 読むのはトラック 1 の記録済みの部分 [64, 96) とトラック 2 の [128, 192) だけである。
  EXPECT_EQ(harness.statistics.snapshot().bytes_read - bytes_before,
            std::uint64_t{32 + 64} * kLogicalBlockSize);
}

// TU-31-51
TEST(MetadataPrefetcherTest, CopiesARangeAcrossTwoChunks) {
  // Given
  Harness harness;
  ASSERT_TRUE(harness.ready());
  const Result<ChunkStore> result = harness.prefetcher->load(
      std::vector<Chunk>{Chunk{.start_lba = 0, .block_count = kChunkBlocks},
                         Chunk{.start_lba = kChunkBlocks, .block_count = kChunkBlocks}});
  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);
  constexpr Lba kStart = kChunkBlocks - 3;
  constexpr std::uint64_t kCount = 8;

  // When
  const std::vector<std::byte> copied = store->copy_blocks(
      std::vector<PhysicalExtent>{PhysicalExtent{.start_lba = kStart, .block_count = kCount}});

  // Then
  const std::vector<std::byte> image = make_image();
  const std::span<const std::byte> expected = std::span<const std::byte>{image}.subspan(
      kStart * kLogicalBlockSize, kCount * kLogicalBlockSize);
  EXPECT_TRUE(std::ranges::equal(copied, expected));
}

// TU-31-52
TEST(MetadataPrefetcherTest, CopiesNothingWhenABlockOfTheRangeIsMissing) {
  // Given
  Harness harness;
  ASSERT_TRUE(harness.ready());
  const Result<ChunkStore> result = harness.prefetcher->load(
      std::vector<Chunk>{Chunk{.start_lba = 0, .block_count = kChunkBlocks},
                         Chunk{.start_lba = 2 * kChunkBlocks, .block_count = kChunkBlocks}});
  const ChunkStore* store = result.value_or_null();
  ASSERT_NE(store, nullptr);

  // When
  const std::vector<std::byte> copied = store->copy_blocks(
      std::vector<PhysicalExtent>{PhysicalExtent{.start_lba = 0, .block_count = 3 * kChunkBlocks}});

  // Then
  EXPECT_TRUE(copied.empty());
}

}  // namespace
}  // namespace rurifs
