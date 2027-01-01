#include "rurifs/fuse/mount_diagnostics.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"

namespace rurifs {
namespace {

std::string describe(ErrorCode code, std::string detail) {
  const Error error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
  return describe_mount_failure(error);
}

std::string guidance_line(const std::string& message) {
  const std::size_t newline = message.find('\n');
  if (newline == std::string::npos) {
    return "";
  }
  return message.substr(newline + 1);
}

// TU-55-01
TEST(MountDiagnosticsTest, DescribesDevicePermissionError) {
  const std::string message = describe(ErrorCode::kDevicePermission, "cannot open device");
  EXPECT_NE(message.find("device_permission"), std::string::npos);
}

// TU-55-02
TEST(MountDiagnosticsTest, DescribesDeviceBusyError) {
  const std::string message = describe(ErrorCode::kDeviceBusy, "cannot open device");
  EXPECT_NE(message.find("device_busy"), std::string::npos);
}

// TU-55-03
TEST(MountDiagnosticsTest, DescribesDeviceNotFoundError) {
  const std::string message = describe(ErrorCode::kDeviceNotFound, "cannot open device");
  EXPECT_NE(message.find("device_not_found"), std::string::npos);
}

// TU-55-04
TEST(MountDiagnosticsTest, DescribesEachDeviceErrorWithADifferentString) {
  const std::string permission = describe(ErrorCode::kDevicePermission, "cannot open device");
  const std::string busy = describe(ErrorCode::kDeviceBusy, "cannot open device");
  const std::string not_found = describe(ErrorCode::kDeviceNotFound, "cannot open device");

  EXPECT_NE(permission, busy);
  EXPECT_NE(busy, not_found);
  EXPECT_NE(permission, not_found);
}

// TU-55-05
TEST(MountDiagnosticsTest, IncludesGuidanceForDeviceNotFound) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kDeviceNotFound, "detail")).empty());
}

// TU-55-06
TEST(MountDiagnosticsTest, IncludesGuidanceForDevicePermission) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kDevicePermission, "detail")).empty());
}

// TU-55-07
TEST(MountDiagnosticsTest, IncludesGuidanceForDeviceBusy) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kDeviceBusy, "detail")).empty());
}

// TU-55-08
TEST(MountDiagnosticsTest, IncludesGuidanceForNoMedium) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kNoMedium, "detail")).empty());
}

// TU-55-21
TEST(MountDiagnosticsTest, NoMediumGuidanceDoesNotSuggestLoadMedium) {
  EXPECT_EQ(guidance_line(describe(ErrorCode::kNoMedium, "detail")).find("load_medium"),
            std::string::npos);
}

// TU-55-09
TEST(MountDiagnosticsTest, IncludesGuidanceForTrayOpen) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kTrayOpen, "detail")).empty());
}

// TU-55-10
TEST(MountDiagnosticsTest, IncludesGuidanceForReadyTimeout) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kReadyTimeout, "detail")).empty());
}

// TU-55-11
TEST(MountDiagnosticsTest, IncludesGuidanceForUnsupportedDevice) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kUnsupportedDevice, "detail")).empty());
}

// TU-55-22
TEST(MountDiagnosticsTest, IncludesGuidanceForNotBlockDevice) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kNotBlockDevice, "detail")).empty());
}

// TU-55-17
TEST(MountDiagnosticsTest, IncludesGuidanceForUnitAttentionExhausted) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kUnitAttentionExhausted, "detail")).empty());
}

// TU-55-18
TEST(MountDiagnosticsTest, IncludesGuidanceForDeviceIo) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kDeviceIo, "detail")).empty());
}

// 構造カバレッジ上は 1 種踏めば足りるが、案内が無いことを明示するため全種を列挙する。
// `kInvalidOption` は `describe_mount_failure()` を通らない経路でのみ生成される。
// TU-55-14
TEST(MountDiagnosticsTest, HasNoGuidanceLineForCodesThatDoNotReachMountFailure) {
  const std::vector<ErrorCode> codes{
      ErrorCode::kInvalidOption,
      ErrorCode::kMediaChanged,
      ErrorCode::kUnsupportedFileType,
      ErrorCode::kUnsupportedPathComponent,
      ErrorCode::kIcbCycleDetected,
      ErrorCode::kBrokenSymlink,
      ErrorCode::kInvalidTimestamp,
      ErrorCode::kInvalidUniqueId,
      ErrorCode::kNotFound,
      ErrorCode::kNotDirectory,
      ErrorCode::kIsDirectory,
      ErrorCode::kNoXattr,
      ErrorCode::kBufferTooSmall,
      ErrorCode::kNoDataAtOffset,
      ErrorCode::kNameTooLong,
      ErrorCode::kPermissionDenied,
      ErrorCode::kNoSpace,
      ErrorCode::kNotSupported,
      ErrorCode::kExists,
      ErrorCode::kNotEmpty,
      ErrorCode::kTooManyLinks,
      ErrorCode::kTooBig,
  };

  for (const ErrorCode code : codes) {
    const Error error{.code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = "detail"};
    const std::string message = describe_mount_failure(error);
    EXPECT_EQ(message.find('\n'), std::string::npos)
        << "message for " << to_string(code) << " should have no second line: " << message;
  }
}

// switch に default を持たないための到達点。`ErrorCode` の基底型は
// `std::uint16_t` なので、任意の 16 bit 値が有効な値である。
// TU-55-15
TEST(MountDiagnosticsTest, HasNoGuidanceForAnUnlistedValue) {
  const Error error{.code = static_cast<ErrorCode>(0xFFFFU),
                    .sense = std::nullopt,
                    .lba = std::nullopt,
                    .detail = "detail"};
  EXPECT_EQ(describe_mount_failure(error).find('\n'), std::string::npos);
}

// TU-55-19
TEST(MountDiagnosticsTest, IncludesGuidanceForAnUnsupportedFormat) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kUnsupportedFormat, "blank medium")).empty());
}

// TU-55-20
TEST(MountDiagnosticsTest, HasGuidanceForUnreadableStructureFailures) {
  for (const ErrorCode code : {ErrorCode::kTruncatedDescriptor, ErrorCode::kBadTagChecksum,
                               ErrorCode::kBadTagCrc, ErrorCode::kTagLocationMismatch,
                               ErrorCode::kUnknownDescriptor, ErrorCode::kCorruptExtentList}) {
    EXPECT_FALSE(guidance_line(describe(code, "detail")).empty()) << to_string(code);
  }
}

// TU-55-23
TEST(MountDiagnosticsTest, DoesNotPointUsersToRurifsDumpForAnUnsupportedFormat) {
  EXPECT_EQ(
      guidance_line(describe(ErrorCode::kUnsupportedFormat, "blank medium")).find("rurifs-dump"),
      std::string::npos);
}

// TU-55-24
TEST(MountDiagnosticsTest, DoesNotPointUsersToRurifsDumpForUnreadableStructures) {
  for (const ErrorCode code : {ErrorCode::kTruncatedDescriptor, ErrorCode::kBadTagChecksum,
                               ErrorCode::kBadTagCrc, ErrorCode::kTagLocationMismatch,
                               ErrorCode::kUnknownDescriptor, ErrorCode::kCorruptExtentList}) {
    EXPECT_EQ(guidance_line(describe(code, "detail")).find("rurifs-dump"), std::string::npos)
        << to_string(code);
  }
}

// TU-55-25
TEST(MountDiagnosticsTest, IncludesGuidanceForReadOnly) {
  EXPECT_FALSE(guidance_line(describe(ErrorCode::kReadOnly, "detail")).empty());
}

// TU-55-26
TEST(MountDiagnosticsTest, GivesNoGuidanceForJournalErrors) {
  EXPECT_TRUE(guidance_line(describe(ErrorCode::kHostIo, "detail")).empty());
}

// TU-55-27
TEST(MountDiagnosticsTest, PointsToTheOptionsForAJournalThatCannotBeApplied) {
  const std::string guidance = guidance_line(describe(ErrorCode::kJournalNotApplied, "detail"));

  EXPECT_NE(guidance.find("-o ro"), std::string::npos);
  EXPECT_NE(guidance.find("-o recovery=partial"), std::string::npos);
}

// TU-55-28
TEST(MountDiagnosticsTest, PointsOnlyToReadOnlyForADiscThatCannotBeRecovered) {
  const std::string guidance = guidance_line(describe(ErrorCode::kDiscNotRecovered, "detail"));

  EXPECT_NE(guidance.find("-o ro"), std::string::npos);
  EXPECT_EQ(guidance.find("recovery=partial"), std::string::npos);
}

}  // namespace
}  // namespace rurifs
