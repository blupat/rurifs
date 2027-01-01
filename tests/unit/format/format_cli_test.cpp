#include "rurifs/format/format_cli.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/virtual_disc/image_device_opener.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "rurifs/virtual_disc/media_state_file.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kDiscBlocks = 550240;

class NullClock final : public WaitClock {
 public:
  [[nodiscard]] std::chrono::steady_clock::time_point now() const override { return {}; }

  void sleep_for(std::chrono::milliseconds /*duration*/) override {}
};

class FailingSystemCalls final : public SystemCalls {
 public:
  int open_result = -1;

  int open_device(const char* /*path*/, int /*flags*/) override { return open_result; }

  int close_device(int /*fd*/) override { return 0; }

  int sg_io(int /*fd*/, void* /*header*/) override { return -1; }

  int block_sect_get(int /*fd*/, unsigned int* out) override {
    *out = 512;
    return 0;
  }

  int stat_mode(const char* /*path*/, unsigned int* mode) override {
    *mode = 0060000;
    return 0;
  }

  [[nodiscard]] int last_errno() const override { return 0; }
};

enum class TargetKind : std::uint8_t { kImageFile, kDevice };

struct Cli {
  explicit Cli(TargetKind kind = TargetKind::kImageFile) : cli(opener_for(kind), clock, logger) {}

  [[nodiscard]] DeviceOpener& opener_for(TargetKind kind) {
    if (kind == TargetKind::kDevice) {
      return scsi;
    }
    return image;
  }

  [[nodiscard]] int run(const std::string& target) {
    return cli.run(FormatOptions{.target = target, .force = false}, out, err, false);
  }

  FailingSystemCalls calls;
  ScsiDeviceOpener scsi{calls};
  ImageDeviceOpener image;
  NullClock clock;
  Logger logger;
  FormatCli cli;
  std::ostringstream out;
  std::ostringstream err;
};

// TU-75-01
TEST(FormatCliTest, ParsesATarget) {
  // Given
  const std::array<const char*, 2> argv{"rurifs-format", "disc.img"};

  // When
  const Result<ParsedFormatCommand> parsed = FormatCli::parse(2, argv.data());

  // Then
  const ParsedFormatCommand* command = parsed.value_or_null();
  ASSERT_NE(command, nullptr);
  EXPECT_EQ(command->options.target, "disc.img");
  EXPECT_FALSE(command->options.force);
}

// TU-75-02
TEST(FormatCliTest, ParsesForce) {
  // Given
  const std::array<const char*, 3> argv{"rurifs-format", "--force", "disc.img"};

  // When
  const Result<ParsedFormatCommand> parsed = FormatCli::parse(3, argv.data());

  // Then
  const ParsedFormatCommand* command = parsed.value_or_null();
  ASSERT_NE(command, nullptr);
  EXPECT_TRUE(command->options.force);
}

// TU-75-03
TEST(FormatCliTest, ParsesHelp) {
  // Given
  const std::array<const char*, 2> argv{"rurifs-format", "--help"};
  const std::array<const char*, 2> short_argv{"rurifs-format", "-h"};

  // When
  const Result<ParsedFormatCommand> parsed = FormatCli::parse(2, argv.data());
  const Result<ParsedFormatCommand> short_parsed = FormatCli::parse(2, short_argv.data());

  // Then
  ASSERT_NE(parsed.value_or_null(), nullptr);
  ASSERT_NE(short_parsed.value_or_null(), nullptr);
  EXPECT_TRUE(parsed.value_or_null()->help_requested);
  EXPECT_TRUE(short_parsed.value_or_null()->help_requested);
}

// TU-75-04
TEST(FormatCliTest, ParsesVersion) {
  // Given
  const std::array<const char*, 2> argv{"rurifs-format", "-V"};
  const std::array<const char*, 2> long_argv{"rurifs-format", "--version"};

  // When
  const Result<ParsedFormatCommand> parsed = FormatCli::parse(2, argv.data());
  const Result<ParsedFormatCommand> long_parsed = FormatCli::parse(2, long_argv.data());

  // Then
  ASSERT_NE(parsed.value_or_null(), nullptr);
  ASSERT_NE(long_parsed.value_or_null(), nullptr);
  EXPECT_TRUE(parsed.value_or_null()->version_requested);
  EXPECT_TRUE(long_parsed.value_or_null()->version_requested);
}

// TU-75-05
TEST(FormatCliTest, RejectsNoTarget) {
  // Given
  const std::array<const char*, 1> argv{"rurifs-format"};

  // When
  const Result<ParsedFormatCommand> parsed = FormatCli::parse(1, argv.data());

  // Then
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-75-06
TEST(FormatCliTest, RejectsAnUnknownOption) {
  // Given
  const std::array<const char*, 3> argv{"rurifs-format", "--unknown", "disc.img"};

  // When
  const Result<ParsedFormatCommand> parsed = FormatCli::parse(3, argv.data());

  // Then
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-75-07
TEST(FormatCliTest, RejectsTwoTargets) {
  // Given
  const std::array<const char*, 3> argv{"rurifs-format", "a.img", "b.img"};

  // When
  const Result<ParsedFormatCommand> parsed = FormatCli::parse(3, argv.data());

  // Then
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

// TU-75-08
TEST(FormatCliTest, WritesTheUsageAndTheVersion) {
  // Given
  std::ostringstream usage;
  std::ostringstream version;

  // When
  FormatCli::write_usage(usage);
  FormatCli::write_version(version);

  // Then
  EXPECT_NE(usage.str().find("--force"), std::string::npos);
  EXPECT_NE(version.str().find("rurifs-format"), std::string::npos);
}

// TU-75-09
TEST(FormatCliTest, FormatsAnImageFileThatIsThenFormatted) {
  // Given
  const std::filesystem::path directory =
      std::filesystem::temp_directory_path() / ("format_cli_test_" + std::to_string(::getpid()));
  std::filesystem::create_directories(directory);
  const std::filesystem::path image = directory / "disc.img";
  {
    std::ofstream stream(image, std::ios::binary);
    stream.close();
    std::filesystem::resize_file(image, kDiscBlocks * kLogicalBlockSize);
    MediaProfile media;
    media.current_profile = 0x0043;
    media.disc_status = 0;
    media.last_session_state = 0;
    media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
    std::ofstream state(media_state_path(image), std::ios::binary);
    state << format_media_state(media);
  }
  Cli first;
  Cli second;

  // When
  const int formatted = first.run(image.string());
  const int again = second.run(image.string());

  // Then
  std::filesystem::remove_all(directory);
  EXPECT_EQ(formatted, kFormatExitSuccess);
  EXPECT_EQ(again, kFormatExitFailure);
}

// TU-75-10
TEST(FormatCliTest, DoesNotCreateAMissingImageFile) {
  // Given
  const std::filesystem::path missing =
      std::filesystem::temp_directory_path() / ("format_cli_missing_" + std::to_string(::getpid()));
  Cli cli;

  // When
  const int status = cli.run(missing.string());

  // Then
  EXPECT_EQ(status, kFormatExitFailure);
  EXPECT_NE(cli.err.str().find("rurifs-format:"), std::string::npos);
  EXPECT_FALSE(std::filesystem::exists(missing));
}

// TU-75-11
TEST(FormatCliTest, FailsWhenTheDeviceCannotBeOpened) {
  // Given
  Cli cli(TargetKind::kDevice);

  // When
  const int status = cli.run("/dev/sr0");

  // Then
  EXPECT_EQ(status, kFormatExitFailure);
}

// TU-75-12
TEST(FormatCliTest, FailsWhenTheDeviceCommandsFail) {
  // Given
  Cli cli(TargetKind::kDevice);
  cli.calls.open_result = 7;

  // When
  const int status = cli.run("/dev/sr0");

  // Then
  EXPECT_EQ(status, kFormatExitFailure);
}

// TU-75-13
TEST(FormatCliTest, RejectsAnEmptyArgumentVector) {
  // Given
  const std::array<const char*, 1> argv{nullptr};

  // When
  const Result<ParsedFormatCommand> parsed = FormatCli::parse(0, argv.data());

  // Then
  const Error* error = parsed.error_if_failed();
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->code, ErrorCode::kInvalidOption);
}

}  // namespace
}  // namespace rurifs
