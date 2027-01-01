#include "rurifs/udf/logical_formatter.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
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
#include "rurifs/udf/directory_tree_builder.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/tree_build_pipeline.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_file.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "rurifs/virtual_disc/media_state_file.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kDiscBlocks = 550240;
constexpr Lba kMetadataStart = 25600;
constexpr Lba kDataStart = 549888;
constexpr std::uint16_t kProfileBdR = 0x0041;
constexpr std::uint16_t kProfileBdRe = 0x0043;
const SenseData kWriteFailure{kSenseKeyMediumError, 0x0C, 0x00};

MediaProfile blank_media(std::uint16_t profile) {
  MediaProfile media;
  media.current_profile = profile;
  media.disc_status = 0;
  media.last_session_state = 0;
  media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  return media;
}

ImageOpticalDevice::Config config_of(std::uint16_t profile,
                                     std::uint32_t max_transfer_blocks = 128) {
  ImageOpticalDevice::Config config;
  config.max_transfer_blocks = max_transfer_blocks;
  config.media = blank_media(profile);
  return config;
}

MediaType type_of(std::uint16_t profile) {
  return profile == kProfileBdR ? MediaType::kBdR : MediaType::kBdRe;
}

void physically_format(DeviceIoLock& lock) {
  DeviceSession session = lock.begin_session("format");
  const Result<void> started = session.format_unit();
  ASSERT_EQ(started.error_if_failed(), nullptr);
  bool in_progress = true;
  while (in_progress) {
    const Result<DriveSense> sense = session.request_sense();
    ASSERT_NE(sense.value_or_null(), nullptr);
    in_progress = is_format_in_progress(sense.value_or_null()->sense);
  }
}

struct Harness {
  explicit Harness(std::uint16_t disc_profile, std::uint32_t max_transfer_blocks = 128)
      : profile(disc_profile),
        device(kDiscBlocks, config_of(disc_profile, max_transfer_blocks)),
        lock(device, statistics, logger) {}

  [[nodiscard]] Result<void> format() {
    DeviceSession session = lock.begin_session("format");
    return LogicalFormatter::format(session, type_of(profile), identity());
  }

  [[nodiscard]] static FormatIdentity identity() {
    FormatIdentity value;
    value.recording_time = Timestamp{.type_and_timezone = 0x1000,
                                     .year = 2026,
                                     .month = 11,
                                     .day = 7,
                                     .hour = 12,
                                     .minute = 34,
                                     .second = 56,
                                     .centiseconds = 0,
                                     .hundreds_of_microseconds = 0,
                                     .microseconds = 0};
    value.volume_set_time = 0x12345678;
    return value;
  }

  std::uint16_t profile;
  ImageOpticalDevice device;
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock;
};

struct TreeResult {
  std::size_t children = 0;
  std::size_t failures = 0;
  bool is_free_space_unknown = false;
};

std::optional<TreeResult> read_tree(DeviceIoLock& lock, Statistics& statistics, Logger& logger) {
  const Result<MediaInfo> media = identify_media(lock, logger);
  const MediaInfo* identified = media.value_or_null();
  if (identified == nullptr) {
    return std::nullopt;
  }
  RecordedRangeMap range(*identified);
  {
    DeviceSession session = lock.begin_session("refresh");
    const Result<void> refreshed = range.refresh(session);
    if (refreshed.error_if_failed() != nullptr) {
      return std::nullopt;
    }
  }
  ParseFailureLog failures(16);
  VolumeProbe probe(lock, logger);
  const Result<VolumeLayout> layout = probe.probe(*identified, range, 1, failures);
  const VolumeLayout* probed = layout.value_or_null();
  if (probed == nullptr) {
    return std::nullopt;
  }
  PartitionMapper partitions(probed->partitions);
  const TreeBuildConfig config{};
  TreeBuildPipeline pipeline(lock, range, statistics, logger, config);
  const TreeBuildWiring wiring = pipeline.wire(partitions, failures);
  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
  if (wired == nullptr) {
    return std::nullopt;
  }
  const Result<MetadataTree> built = wired->get().build(*probed, failures);
  const MetadataTree* tree = built.value_or_null();
  if (tree == nullptr) {
    return std::nullopt;
  }
  return TreeResult{.children = tree->root()->children().size(),
                    .failures = failures.entries().size(),
                    .is_free_space_unknown = has_unknown_free_space(partitions.entries())};
}

void expect_empty_directory(Harness& harness) {
  const std::optional<TreeResult> tree =
      read_tree(harness.lock, harness.statistics, harness.logger);
  ASSERT_TRUE(tree.has_value());
  EXPECT_EQ(tree->children, 0U);
  EXPECT_EQ(tree->failures, 0U);
}

InjectionRule fail_command(std::uint8_t opcode, std::optional<Lba> lba = std::nullopt,
                           std::uint32_t skip_count = 0) {
  return InjectionRule{.opcode = opcode,
                       .lba = lba,
                       .skip_count = skip_count,
                       .fire_count = 1,
                       .sense = kWriteFailure};
}

// TU-74-01
TEST(LogicalFormatterTest, FormatsABdRThatReadsAsAnEmptyDirectory) {
  // Given
  Harness harness(kProfileBdR);
  physically_format(harness.lock);

  // When
  const Result<void> formatted = harness.format();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  expect_empty_directory(harness);
}

// TU-74-02
TEST(LogicalFormatterTest, FormatsABdReThatReadsAsAnEmptyDirectory) {
  // Given
  Harness harness(kProfileBdRe);
  physically_format(harness.lock);

  // When
  const Result<void> formatted = harness.format();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  expect_empty_directory(harness);
}

// TU-74-03
TEST(LogicalFormatterTest, LeavesABdRWithFourTracks) {
  // Given
  Harness harness(kProfileBdR);
  physically_format(harness.lock);
  const Result<void> first_format = harness.format();
  ASSERT_EQ(first_format.error_if_failed(), nullptr);
  DeviceSession session = harness.lock.begin_session("check");

  // When
  const Result<TrackInformation> first = session.read_track_information(1);
  const Result<TrackInformation> second = session.read_track_information(2);
  const Result<TrackInformation> third = session.read_track_information(3);
  const Result<TrackInformation> fourth = session.read_track_information(4);

  // Then
  ASSERT_NE(first.value_or_null(), nullptr);
  ASSERT_NE(second.value_or_null(), nullptr);
  ASSERT_NE(third.value_or_null(), nullptr);
  ASSERT_NE(fourth.value_or_null(), nullptr);
  EXPECT_EQ(first.value_or_null()->next_writable_address, 288U);
  EXPECT_EQ(second.value_or_null()->next_writable_address, kMetadataStart + 96U);
  EXPECT_EQ(third.value_or_null()->next_writable_address, kDataStart);
  EXPECT_FALSE(fourth.value_or_null()->next_writable_valid);
}

// TU-74-04
TEST(LogicalFormatterTest, ReformatsABdRe) {
  // Given
  Harness harness(kProfileBdRe);
  physically_format(harness.lock);
  const Result<void> first_format = harness.format();
  ASSERT_EQ(first_format.error_if_failed(), nullptr);

  // When
  const Result<void> formatted = harness.format();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  expect_empty_directory(harness);
}

// TU-74-05
TEST(LogicalFormatterTest, LeavesABdRUnreadableWhenTheLastWriteFails) {
  // Given
  Harness harness(kProfileBdR);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeWrite12, Lba{0}));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_FALSE(read_tree(harness.lock, harness.statistics, harness.logger).has_value());
}

// TU-74-06
TEST(LogicalFormatterTest, LeavesABdReUnreadableWhenTheLastWriteFails) {
  // Given
  Harness harness(kProfileBdRe);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeWrite12, Lba{0}, 1));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_FALSE(read_tree(harness.lock, harness.statistics, harness.logger).has_value());
}

// TU-74-07
TEST(LogicalFormatterTest, ReturnsTheFailureOfReserveTrack) {
  // Given
  Harness harness(kProfileBdR);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeReserveTrack));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
}

// TU-74-08
TEST(LogicalFormatterTest, ReturnsTheFailureOfReadCapacity) {
  // Given
  Harness harness(kProfileBdRe);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeReadCapacity10));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
}

// TU-74-09
TEST(LogicalFormatterTest, ReturnsTheFailureOfSynchronizeCache) {
  // Given
  Harness harness(kProfileBdRe);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeSynchronizeCache));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
}

// TU-74-21
TEST(LogicalFormatterTest, FailsWhenAWrittenRegionIsLost) {
  // Given
  Harness harness(kProfileBdRe);
  physically_format(harness.lock);
  harness.device.add_injection_rule(
      InjectionRule{.opcode = kOpcodeWrite12,
                    .lba = std::nullopt,
                    .skip_count = 0,
                    .fire_count = 1,
                    .sense = SenseData{.sense_key = kSenseKeyMediumError,
                                       .asc = kAscWriteError,
                                       .ascq = 0,
                                       .is_deferred = true},
                    .loses_write = true});

  // When
  const Result<void> formatted = harness.format();

  // Then
  ASSERT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(formatted.error_if_failed()->code, ErrorCode::kDeviceIo);
}

// TU-74-11
TEST(LogicalFormatterTest, KeepsTheTracksInTheImageFile) {
  // Given
  const std::filesystem::path directory = std::filesystem::temp_directory_path() /
                                          ("logical_formatter_test_" + std::to_string(::getpid()));
  std::filesystem::create_directories(directory);
  const std::filesystem::path image = directory / "disc.img";
  {
    std::ofstream stream(image, std::ios::binary);
    stream.close();
    std::filesystem::resize_file(image, kDiscBlocks * kLogicalBlockSize);
    std::ofstream state(media_state_path(image), std::ios::binary);
    state << format_media_state(blank_media(kProfileBdR));
  }
  {
    Result<std::unique_ptr<ImageOpticalDevice>> opened =
        open_image_device(image, ImageAccess::kReadWrite);
    ASSERT_NE(opened.value_or_null(), nullptr);
    Statistics statistics;
    Logger logger;
    DeviceIoLock lock(**opened.value_or_null(), statistics, logger);
    physically_format(lock);
    DeviceSession session = lock.begin_session("format");

    // When
    const Result<void> formatted =
        LogicalFormatter::format(session, MediaType::kBdR, Harness::identity());
    ASSERT_EQ(formatted.error_if_failed(), nullptr);
  }

  // Then
  Result<std::unique_ptr<ImageOpticalDevice>> reopened =
      open_image_device(image, ImageAccess::kReadOnly);
  ASSERT_NE(reopened.value_or_null(), nullptr);
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(**reopened.value_or_null(), statistics, logger);
  const std::optional<TreeResult> tree = read_tree(lock, statistics, logger);
  ASSERT_TRUE(tree.has_value());
  EXPECT_EQ(tree->children, 0U);
  {
    DeviceSession session = lock.begin_session("check");
    const Result<TrackInformation> track = session.read_track_information(2);
    ASSERT_NE(track.value_or_null(), nullptr);
    EXPECT_EQ(track.value_or_null()->next_writable_address, kMetadataStart + 96U);
  }
  std::filesystem::remove_all(directory);
}

// TU-74-12
TEST(LogicalFormatterTest, ReturnsTheFailureOfBuildingTheRegions) {
  // Given
  ImageOpticalDevice::Config config = config_of(kProfileBdRe);
  config.media.capacity_blocks = 70000000;
  ImageOpticalDevice device(std::vector<std::byte>(kLogicalBlockSize), std::move(config));
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  physically_format(lock);
  device.add_injection_rule(fail_command(kOpcodeWrite12));
  DeviceSession session = lock.begin_session("format");

  // When
  const Result<void> formatted =
      LogicalFormatter::format(session, MediaType::kBdRe, Harness::identity());

  // Then
  const Error* error = formatted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-74-13
TEST(LogicalFormatterTest, LeavesABdRUnreadableWhenTheVolumeStructureWriteFails) {
  // Given
  Harness harness(kProfileBdR);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeWrite12, Lba{128}));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_FALSE(read_tree(harness.lock, harness.statistics, harness.logger).has_value());
}

// TU-74-14
TEST(LogicalFormatterTest, LeavesABdRUnreadableWhenTheMetadataWriteFails) {
  // Given
  Harness harness(kProfileBdR);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeWrite12, kMetadataStart));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_FALSE(read_tree(harness.lock, harness.statistics, harness.logger).has_value());
}

class TransferLoggingDevice final : public OpticalDevice {
 public:
  TransferLoggingDevice(std::uint64_t total_blocks, ImageOpticalDevice::Config config)
      : device_(total_blocks, std::move(config)) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    if (std::to_integer<std::uint8_t>(cdb.front()) == kOpcodeWrite12) {
      write_blocks.push_back(scsi_be32(cdb, 6));
    }
    return device_.execute(cdb, data, timeout);
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override { return device_.capabilities(); }

  std::vector<std::uint32_t> write_blocks;

 private:
  ImageOpticalDevice device_;
};

// TU-74-15
TEST(LogicalFormatterTest, WritesWholeClustersOnADriveWithAnUnalignedTransferLimit) {
  // Given
  ImageOpticalDevice::Config config = config_of(kProfileBdRe);
  config.max_transfer_blocks = 60;
  TransferLoggingDevice device(kDiscBlocks, std::move(config));
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  physically_format(lock);
  DeviceSession session = lock.begin_session("format");

  // When
  const Result<void> formatted =
      LogicalFormatter::format(session, MediaType::kBdRe, Harness::identity());

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  ASSERT_FALSE(device.write_blocks.empty());
  for (const std::uint32_t blocks : device.write_blocks) {
    EXPECT_EQ(blocks % 32, 0U);
  }
}

// TU-74-16
TEST(LogicalFormatterTest, RejectsADriveThatCannotTransferACluster) {
  // Given
  ImageOpticalDevice::Config config = config_of(kProfileBdRe);
  config.max_transfer_blocks = 16;
  config.media.capacity_blocks = kDiscBlocks;
  TransferLoggingDevice device(1, std::move(config));
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  physically_format(lock);
  DeviceSession session = lock.begin_session("format");

  // When
  const Result<void> formatted =
      LogicalFormatter::format(session, MediaType::kBdRe, Harness::identity());

  // Then
  const Error* error = formatted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kUnsupportedDevice);
  EXPECT_TRUE(device.write_blocks.empty());
}

// TU-74-17
TEST(LogicalFormatterTest, LeavesABdRUnreadableWhenTheLastClusterOfTheMetadataTrackFails) {
  // Given
  Harness harness(kProfileBdR, 32);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeWrite12, kMetadataStart + 64));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_FALSE(read_tree(harness.lock, harness.statistics, harness.logger).has_value());
}

// TU-74-18
TEST(LogicalFormatterTest, LeavesABdRUnreadableWhenTheFirstSynchronizeCacheFails) {
  // Given
  Harness harness(kProfileBdR);
  physically_format(harness.lock);
  harness.device.add_injection_rule(fail_command(kOpcodeSynchronizeCache));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_FALSE(read_tree(harness.lock, harness.statistics, harness.logger).has_value());
}

// TU-74-19
TEST(LogicalFormatterTest, LeavesTheFreeSpaceOfABdRToTheDrive) {
  // Given
  Harness harness(kProfileBdR);
  physically_format(harness.lock);
  const Result<void> formatted = harness.format();
  ASSERT_EQ(formatted.error_if_failed(), nullptr);

  // When
  const std::optional<TreeResult> tree =
      read_tree(harness.lock, harness.statistics, harness.logger);

  // Then
  ASSERT_TRUE(tree.has_value());
  EXPECT_TRUE(tree->is_free_space_unknown);
}

// TU-74-20
TEST(LogicalFormatterTest, RejectsADiscThatCannotHoldTheLayoutWithoutWriting) {
  // Given
  ImageOpticalDevice::Config config = config_of(kProfileBdRe);
  config.media.capacity_blocks = 550208;
  TransferLoggingDevice device(1, std::move(config));
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  physically_format(lock);
  DeviceSession session = lock.begin_session("format");

  // When
  const Result<void> formatted =
      LogicalFormatter::format(session, MediaType::kBdRe, Harness::identity());

  // Then
  const Error* error = formatted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
  EXPECT_TRUE(device.write_blocks.empty());
}

}  // namespace
}  // namespace rurifs
