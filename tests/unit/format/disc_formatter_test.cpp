#include "rurifs/format/disc_formatter.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <variant>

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
#include "rurifs/device/ready_waiter.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/format/format_progress.hpp"
#include "rurifs/udf/directory_tree_builder.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/tree_build_pipeline.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kDiscBlocks = 550240;
constexpr std::uint16_t kProfileBdRom = 0x0040;
constexpr std::uint16_t kProfileBdR = 0x0041;
constexpr std::uint16_t kProfileBdRe = 0x0043;
const SenseData kMediumError{kSenseKeyMediumError, 0x11, 0x00};
const SenseData kNoMedium{0x02, 0x3A, 0x00};
const SenseData kFormatCorrupted{kSenseKeyMediumError, kAscFormatCorrupted, 0x00};

class NullClock final : public WaitClock {
 public:
  [[nodiscard]] std::chrono::steady_clock::time_point now() const override { return {}; }

  void sleep_for(std::chrono::milliseconds /*duration*/) override {}
};

class RecordingDevice final : public OpticalDevice {
 public:
  RecordingDevice(std::uint64_t total_blocks, ImageOpticalDevice::Config config)
      : inner(total_blocks, std::move(config)) {}

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override {
    const auto opcode = std::to_integer<std::uint8_t>(cdb.front());
    ++issued[opcode];
    if (opcode == kOpcodeRequestSense && sense_on_request.has_value()) {
      constexpr std::size_t kFixedSenseSize = 18;
      constexpr std::size_t kAscOffset = 12;
      data.buffer[0] = std::byte{0x70};
      data.buffer[2] = std::byte{sense_on_request->sense_key};
      data.buffer[7] = std::byte{10};
      data.buffer[kAscOffset] = std::byte{sense_on_request->asc};
      return CommandOutcome{.status = 0, .sense = std::nullopt, .transferred = kFixedSenseSize};
    }
    if (opcode == kOpcodeFormatUnit) {
      fail_capacity_until_format = false;
    }
    if (opcode == kOpcodeReadCapacity10 && fail_capacity_until_format) {
      return CommandOutcome{.status = kScsiStatusCheckCondition,
                            .sense = SenseData{kSenseKeyMediumError, kAscFormatCorrupted, 0x00},
                            .transferred = 0};
    }
    if (opcode == kOpcodeTestUnitReady && fail_ready_without_sense) {
      return Error{.code = ErrorCode::kDeviceIo,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "transport failure"};
    }
    Result<CommandOutcome> outcome = inner.execute(cdb, data, timeout);
    if (opcode == kOpcodeReadFormatCapacities && report_unknown_capacity) {
      constexpr std::size_t kDescriptorTypeOffset = 8;
      data.buffer[kDescriptorTypeOffset] = std::byte{0x03};
    }
    return outcome;
  }

  [[nodiscard]] DeviceCapabilities capabilities() const override { return inner.capabilities(); }

  [[nodiscard]] std::size_t count(std::uint8_t opcode) const {
    const auto found = issued.find(opcode);
    return found == issued.end() ? 0 : found->second;
  }

  ImageOpticalDevice inner;
  std::map<std::uint8_t, std::size_t> issued;
  std::optional<SenseData> sense_on_request;
  bool report_unknown_capacity = false;
  bool fail_capacity_until_format = false;
  bool fail_ready_without_sense = false;
};

MediaProfile unformatted(std::uint16_t profile) {
  MediaProfile media;
  media.current_profile = profile;
  media.disc_status = 0;
  media.last_session_state = 0;
  media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  return media;
}

MediaProfile physically_formatted_bd_re() {
  MediaProfile media;
  media.current_profile = kProfileBdRe;
  media.disc_status = 2;
  media.last_session_state = 3;
  media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
  return media;
}

MediaProfile physically_formatted_bd_r() {
  MediaProfile media = unformatted(kProfileBdR);
  media.disc_status = 1;
  media.pow_feature = true;
  media.unrecorded_from_tracks = true;
  media.tracks = {TrackProfile{.session = 1,
                               .start = 0,
                               .size = kDiscBlocks,
                               .next_writable_address = 0,
                               .last_recorded_address = 0,
                               .next_writable_valid = true,
                               .last_recorded_valid = false,
                               .free_blocks = kDiscBlocks}};
  return media;
}

struct Harness {
  explicit Harness(MediaProfile media, std::uint64_t image_blocks = kDiscBlocks,
                   DiscFormatter::Config format_config = {}, bool is_interactive = false)
      : device(image_blocks, config_of(std::move(media))),
        lock(device, statistics, logger),
        progress(out, logger, is_interactive),
        config(std::move(format_config)) {
    auto owned = std::make_unique<MemorySink>(64);
    sink = owned.get();
    logger.add_sink(std::move(owned));
  }

  static ImageOpticalDevice::Config config_of(MediaProfile media) {
    ImageOpticalDevice::Config config;
    config.media = std::move(media);
    return config;
  }

  [[nodiscard]] Result<void> format() {
    DiscFormatter formatter(lock, clock, progress, logger, config);
    return formatter.format();
  }

  [[nodiscard]] Result<void> format_with_force() {
    DiscFormatter formatter(lock, clock, progress, logger, DiscFormatter::Config{.force = true});
    return formatter.format();
  }

  [[nodiscard]] std::size_t writes() const { return device.count(kOpcodeWrite12); }

  RecordingDevice device;
  Statistics statistics;
  Logger logger;
  MemorySink* sink = nullptr;
  DeviceIoLock lock;
  std::ostringstream out;
  FormatProgress progress;
  NullClock clock;
  DiscFormatter::Config config;
};

InjectionRule fail_command(std::uint8_t opcode, const SenseData& sense,
                           std::optional<Lba> lba = std::nullopt, std::uint32_t skip_count = 0) {
  return InjectionRule{
      .opcode = opcode, .lba = lba, .skip_count = skip_count, .fire_count = 1, .sense = sense};
}

std::optional<std::size_t> children_of_root(Harness& harness) {
  const Result<MediaInfo> media = identify_media(harness.lock, harness.logger);
  const MediaInfo* identified = media.value_or_null();
  if (identified == nullptr) {
    return std::nullopt;
  }
  RecordedRangeMap range(*identified);
  ParseFailureLog failures(16);
  VolumeProbe probe(harness.lock, harness.logger);
  const Result<VolumeLayout> layout = probe.probe(*identified, range, 1, failures);
  const VolumeLayout* probed = layout.value_or_null();
  if (probed == nullptr) {
    return std::nullopt;
  }
  PartitionMapper partitions(probed->partitions);
  const TreeBuildConfig config{};
  TreeBuildPipeline pipeline(harness.lock, range, harness.statistics, harness.logger, config);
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
  return tree->root()->children().size();
}

void expect_rejected(const Result<void>& result, ErrorCode code, const Harness& harness) {
  const Error* error = result.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, code);
  EXPECT_EQ(harness.writes(), 0U);
}

// TU-76-01
TEST(DiscFormatterTest, FormatsAnUnformattedBdReInBothStages) {
  // Given
  Harness harness(unformatted(kProfileBdRe));

  // When
  const Result<void> formatted = harness.format();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 1U);
  EXPECT_EQ(children_of_root(harness), std::optional<std::size_t>{0});
}

// TU-76-02
TEST(DiscFormatterTest, FormatsAnUnformattedBdRInBothStages) {
  // Given
  Harness harness(unformatted(kProfileBdR));

  // When
  const Result<void> formatted = harness.format();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 1U);
  EXPECT_EQ(children_of_root(harness), std::optional<std::size_t>{0});
}

// TU-76-03
TEST(DiscFormatterTest, RejectsAPhysicallyFormattedBdReWithoutForce) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kInvalidOption, harness);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 0U);
}

// TU-76-04
TEST(DiscFormatterTest, RejectsAFormattedBdREvenWithForce) {
  // Given
  Harness harness(unformatted(kProfileBdR));
  const Result<void> first = harness.format();
  ASSERT_EQ(first.error_if_failed(), nullptr);
  harness.device.issued.clear();

  // When
  const Result<void> again = harness.format_with_force();

  // Then
  expect_rejected(again, ErrorCode::kUnsupportedFormat, harness);
}

// TU-76-05
TEST(DiscFormatterTest, RejectsAFormattedBdReWithoutForce) {
  // Given
  Harness harness(unformatted(kProfileBdRe));
  const Result<void> first = harness.format();
  ASSERT_EQ(first.error_if_failed(), nullptr);
  harness.device.issued.clear();

  // When
  const Result<void> again = harness.format();

  // Then
  expect_rejected(again, ErrorCode::kInvalidOption, harness);
}

// TU-76-06
TEST(DiscFormatterTest, ReformatsAFormattedBdReWithForce) {
  // Given
  Harness harness(unformatted(kProfileBdRe));
  const Result<void> first = harness.format();
  ASSERT_EQ(first.error_if_failed(), nullptr);
  harness.device.issued.clear();

  // When
  const Result<void> again = harness.format_with_force();

  // Then
  ASSERT_EQ(again.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 1U);
  EXPECT_GT(harness.writes(), 0U);
}

// TU-76-07
TEST(DiscFormatterTest, RejectsABdRom) {
  // Given
  MediaProfile media = physically_formatted_bd_re();
  media.current_profile = kProfileBdRom;
  Harness harness(std::move(media), 64);

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kUnsupportedFormat, harness);
}

// TU-76-08
TEST(DiscFormatterTest, RejectsAnUnknownPhysicalFormatState) {
  // Given
  MediaProfile media = unformatted(kProfileBdR);
  media.disc_status = 1;
  media.pow_feature = true;
  Harness harness(std::move(media), 64);
  harness.device.report_unknown_capacity = true;

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kUnsupportedFormat, harness);
}

// TU-76-09
TEST(DiscFormatterTest, RejectsABdRWithoutPseudoOverwrite) {
  // Given
  MediaProfile media = unformatted(kProfileBdR);
  media.disc_status = 2;
  media.last_session_state = 3;
  media.pow_feature = false;
  Harness harness(std::move(media), 64);

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kUnsupportedFormat, harness);
}

// TU-76-10
TEST(DiscFormatterTest, ReturnsTheFailureOfFormatUnit) {
  // Given
  Harness harness(unformatted(kProfileBdRe), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeFormatUnit, kMediumError));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

// TU-76-11
TEST(DiscFormatterTest, StopsWhenThePhysicalFormatFails) {
  // Given
  ImageOpticalDevice::Config config = Harness::config_of(unformatted(kProfileBdRe));
  config.format_failure = kMediumError;
  RecordingDevice device(64, std::move(config));
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  std::ostringstream out;
  FormatProgress progress(out, logger, false);
  NullClock clock;
  DiscFormatter formatter(lock, clock, progress, logger, DiscFormatter::Config{});

  // When
  const Result<void> formatted = formatter.format();

  // Then
  const Error* error = formatted.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kDeviceIo);
  EXPECT_TRUE(error->sense.has_value());
  EXPECT_EQ(device.count(kOpcodeWrite12), 0U);
}

// TU-76-12
TEST(DiscFormatterTest, StopsOnAUnitAttentionWhileWaiting) {
  // Given
  Harness harness(unformatted(kProfileBdRe), 64);
  harness.device.sense_on_request = SenseData{kSenseKeyUnitAttention, 0x28, 0x00};

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kMediaChanged, harness);
}

// TU-76-13
TEST(DiscFormatterTest, ReturnsTheFailureOfRequestSense) {
  // Given
  Harness harness(unformatted(kProfileBdRe), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeRequestSense, kMediumError));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

// TU-76-14
TEST(DiscFormatterTest, ReturnsNoMediumWhenTheDriveHasNoDisc) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeTestUnitReady, kNoMedium));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kNoMedium, harness);
}

// TU-76-15
TEST(DiscFormatterTest, ReturnsTheFailureOfPreventingRemoval) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);
  harness.device.inner.add_injection_rule(
      fail_command(kOpcodePreventAllowMediumRemoval, kMediumError));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

// TU-76-19
TEST(DiscFormatterTest, ReturnsTheFailureOfReadFormatCapacities) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeReadFormatCapacities, kMediumError));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

// TU-76-20
TEST(DiscFormatterTest, RejectsABdReWithoutForceWhenItsCapacityCannotBeRead) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeReadCapacity10, kMediumError));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kInvalidOption, harness);
}

// TU-76-21
TEST(DiscFormatterTest, ReturnsTheFailureOfReadCapacityAfterThePhysicalFormat) {
  // Given
  Harness harness(unformatted(kProfileBdRe), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeReadCapacity10, kMediumError));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 1U);
}

// TU-76-22
TEST(DiscFormatterTest, DoesNotRecordWithoutRandomBytes) {
  // Given
  Harness harness(
      unformatted(kProfileBdRe), 64,
      DiscFormatter::Config{.force = false, .random_source = "/nonexistent/rurifs-random"});

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

// TU-76-23
TEST(DiscFormatterTest, AllowsRemovalAfterAWriteFailure) {
  // Given
  Harness harness(unformatted(kProfileBdRe));
  harness.device.inner.add_injection_rule(fail_command(kOpcodeWrite12, kMediumError));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodePreventAllowMediumRemoval), 2U);
}

// TU-76-24
TEST(DiscFormatterTest, WarnsWhenRemovalCannotBeAllowed) {
  // Given
  Harness harness(unformatted(kProfileBdRe));
  harness.device.inner.add_injection_rule(
      fail_command(kOpcodePreventAllowMediumRemoval, kMediumError, std::nullopt, 1));

  // When
  const Result<void> formatted = harness.format();

  // Then
  EXPECT_EQ(formatted.error_if_failed(), nullptr);
  bool warned = false;
  for (const std::string& record : harness.sink->records()) {
    warned = warned || (record.starts_with("WARN") &&
                        record.find("cannot allow medium removal") != std::string::npos);
  }
  EXPECT_TRUE(warned);
}

// TU-76-25
TEST(DiscFormatterTest, RejectsABdRThatHasNoPseudoOverwriteAfterThePhysicalFormat) {
  // Given
  Harness harness(unformatted(kProfileBdR), 64);
  // 物理フォーマットの後の POW 機能の問い合わせだけを失敗させる。最初の識別で 2 回、
  // 後の識別の Current Profile で 1 回の GET CONFIGURATION を読み飛ばす。
  harness.device.inner.add_injection_rule(
      fail_command(kOpcodeGetConfiguration, kMediumError, std::nullopt, 3));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kUnsupportedFormat, harness);
}

// TU-76-28
TEST(DiscFormatterTest, ReportsTheStagesInOrder) {
  // Given
  Harness harness(unformatted(kProfileBdRe), kDiscBlocks, DiscFormatter::Config{}, true);

  // When
  const Result<void> formatted = harness.format();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  const std::string text = harness.out.str();
  const std::size_t physical = text.find("physical format: in progress");
  const std::size_t percent = text.find('%');
  const std::size_t logical = text.find("logical format: in progress");
  const std::size_t completed = text.find("format completed");
  ASSERT_NE(physical, std::string::npos);
  ASSERT_NE(percent, std::string::npos);
  ASSERT_NE(logical, std::string::npos);
  ASSERT_NE(completed, std::string::npos);
  EXPECT_LT(physical, percent);
  EXPECT_LT(percent, logical);
  EXPECT_LT(logical, completed);
}

// TU-76-29
TEST(DiscFormatterTest, DoesNotReportThePhysicalStageWhenItIsNotRun) {
  // Given
  Harness harness(physically_formatted_bd_r(), kDiscBlocks, DiscFormatter::Config{}, true);

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.out.str().find("physical format"), std::string::npos);
}

// TU-76-43
TEST(DiscFormatterTest, ReformatsABdReWithForceWhenTheRecognitionSequenceCannotBeRead) {
  // Given
  Harness harness(unformatted(kProfileBdRe));
  const Result<void> first = harness.format();
  ASSERT_EQ(first.error_if_failed(), nullptr);
  harness.device.issued.clear();
  InjectionRule rule = fail_command(kOpcodeRead10, kMediumError, Lba{16});
  rule.fire_count = 1000;
  harness.device.inner.add_injection_rule(rule);

  // When
  const Result<void> again = harness.format_with_force();

  // Then
  ASSERT_EQ(again.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 1U);
  EXPECT_EQ(harness.device.count(kOpcodeRead10), 0U);
  EXPECT_GT(harness.writes(), 0U);
}

// TU-76-46
TEST(DiscFormatterTest, RejectsAPhysicallyFormattedBdRWithoutForce) {
  // Given
  Harness harness(physically_formatted_bd_r(), 64);

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kInvalidOption, harness);
}

// TU-76-47
TEST(DiscFormatterTest, RecordsOnlyTheLogicalFormatOnAPhysicallyFormattedBdRWithForce) {
  // Given
  Harness harness(physically_formatted_bd_r());

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 0U);
  EXPECT_EQ(children_of_root(harness), std::optional<std::size_t>{0});
}

// TU-76-48
TEST(DiscFormatterTest, RejectsABdRWithRecordsInItsOnlyTrack) {
  // Given
  MediaProfile media = physically_formatted_bd_r();
  media.tracks.front().next_writable_address = 32;
  Harness harness(std::move(media), 64);

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  expect_rejected(formatted, ErrorCode::kUnsupportedFormat, harness);
}

// TU-76-49
TEST(DiscFormatterTest, RejectsABdRWithoutANextWritableAddress) {
  // Given
  MediaProfile media = physically_formatted_bd_r();
  media.tracks.front().next_writable_valid = false;
  Harness harness(std::move(media), 64);

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  expect_rejected(formatted, ErrorCode::kUnsupportedFormat, harness);
}

// TU-76-50
TEST(DiscFormatterTest, ReturnsTheFailureOfReadDiscInformationWithForce) {
  // Given
  Harness harness(physically_formatted_bd_r(), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeReadDiscInformation, kMediumError));

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

// TU-76-51
TEST(DiscFormatterTest, ReturnsTheFailureOfReadTrackInformationWithForce) {
  // Given
  Harness harness(physically_formatted_bd_r(), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeReadTrackInformation, kMediumError));

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

// TU-76-52
TEST(DiscFormatterTest, RejectsABdReOfUnknownCapacityWithoutForce) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);
  harness.device.report_unknown_capacity = true;

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kInvalidOption, harness);
}

// TU-76-53
TEST(DiscFormatterTest, ReformatsABdReOfUnknownCapacityWithForce) {
  // Given
  Harness harness(physically_formatted_bd_re());
  harness.device.report_unknown_capacity = true;

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 1U);
}

// TU-76-54
TEST(DiscFormatterTest, ReformatsABdReWithoutReadingTheFormatCapacities) {
  // Given
  Harness harness(physically_formatted_bd_re());
  harness.device.inner.add_injection_rule(fail_command(kOpcodeReadFormatCapacities, kMediumError));

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeReadFormatCapacities), 0U);
}

// TU-76-55
TEST(DiscFormatterTest, RejectsAFormattedBdRWithoutSuggestingForce) {
  // Given
  Harness harness(unformatted(kProfileBdR));
  const Result<void> first = harness.format();
  ASSERT_EQ(first.error_if_failed(), nullptr);
  harness.device.issued.clear();

  // When
  const Result<void> again = harness.format();

  // Then
  expect_rejected(again, ErrorCode::kUnsupportedFormat, harness);
}

// TU-76-56
TEST(DiscFormatterTest, ReformatsABdReWithForceWhenItsCapacityCannotBeReadBeforeFormatUnit) {
  // Given
  Harness harness(physically_formatted_bd_re());
  harness.device.fail_capacity_until_format = true;

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 1U);
}

// TU-76-57
TEST(DiscFormatterTest, ReformatsACorruptedBdReWithForce) {
  // Given
  Harness harness(physically_formatted_bd_re());
  harness.device.inner.add_injection_rule(fail_command(kOpcodeTestUnitReady, kFormatCorrupted));

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  ASSERT_EQ(formatted.error_if_failed(), nullptr);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 1U);
}

// TU-76-58
TEST(DiscFormatterTest, StopsOnACorruptedBdReWithoutForce) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeTestUnitReady, kFormatCorrupted));

  // When
  const Result<void> formatted = harness.format();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

// TU-76-59
TEST(DiscFormatterTest, StopsOnACorruptedBdREvenWithForce) {
  // Given
  Harness harness(physically_formatted_bd_r(), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeTestUnitReady, kFormatCorrupted));

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
  EXPECT_EQ(harness.device.count(kOpcodeFormatUnit), 0U);
}

// TU-76-60
TEST(DiscFormatterTest, StopsOnACorruptedBdRomWithTheOriginalFailure) {
  // Given
  MediaProfile media = physically_formatted_bd_re();
  media.current_profile = kProfileBdRom;
  Harness harness(std::move(media), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeTestUnitReady, kFormatCorrupted));

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
  ASSERT_NE(formatted.error_if_failed(), nullptr);
  EXPECT_TRUE(formatted.error_if_failed()->sense.has_value());
}

// TU-76-61
TEST(DiscFormatterTest, ReturnsNoMediumWithForce) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);
  harness.device.inner.add_injection_rule(fail_command(kOpcodeTestUnitReady, kNoMedium));

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  expect_rejected(formatted, ErrorCode::kNoMedium, harness);
}

// TU-76-62
TEST(DiscFormatterTest, StopsOnAReadyFailureWithoutSenseWithForce) {
  // Given
  Harness harness(physically_formatted_bd_re(), 64);
  harness.device.fail_ready_without_sense = true;

  // When
  const Result<void> formatted = harness.format_with_force();

  // Then
  expect_rejected(formatted, ErrorCode::kDeviceIo, harness);
}

}  // namespace
}  // namespace rurifs
