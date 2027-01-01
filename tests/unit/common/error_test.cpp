#include "rurifs/common/error.hpp"

#include <gtest/gtest.h>

#include <array>
#include <set>
#include <string_view>

namespace rurifs {
namespace {

constexpr std::array kAllCodes = {
    ErrorCode::kDeviceBusy,
    ErrorCode::kDevicePermission,
    ErrorCode::kDeviceNotFound,
    ErrorCode::kNoMedium,
    ErrorCode::kTrayOpen,
    ErrorCode::kReadyTimeout,
    ErrorCode::kMediaChanged,
    ErrorCode::kDeviceIo,
    ErrorCode::kUnitAttentionExhausted,
    ErrorCode::kUnsupportedDevice,
    ErrorCode::kNotBlockDevice,
    ErrorCode::kTruncatedDescriptor,
    ErrorCode::kBadTagChecksum,
    ErrorCode::kBadTagCrc,
    ErrorCode::kTagLocationMismatch,
    ErrorCode::kUnknownDescriptor,
    ErrorCode::kUnsupportedFormat,
    ErrorCode::kUnsupportedFileType,
    ErrorCode::kUnsupportedPathComponent,
    ErrorCode::kCorruptExtentList,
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
    ErrorCode::kReadOnly,
    ErrorCode::kNoSpace,
    ErrorCode::kNotSupported,
    ErrorCode::kExists,
    ErrorCode::kNotEmpty,
    ErrorCode::kTooManyLinks,
    ErrorCode::kTooBig,
    ErrorCode::kHostIo,
    ErrorCode::kJournalNotApplied,
    ErrorCode::kDiscNotRecovered,
    ErrorCode::kInvalidOption,
};

bool is_ascii(std::string_view text) {
  for (const char character : text) {
    const auto value = static_cast<unsigned char>(character);
    if (value < 0x20U) {
      return false;
    }
    if (value > 0x7EU) {
      return false;
    }
  }
  return true;
}

// TU-02-01
TEST(ErrorTest, ToStringReturnsDistinctNonEmptyAsciiNames) {
  std::set<std::string_view> names;
  for (const ErrorCode code : kAllCodes) {
    const std::string_view name = to_string(code);
    EXPECT_FALSE(name.empty());
    EXPECT_TRUE(is_ascii(name)) << name;
    EXPECT_TRUE(names.insert(name).second) << "duplicated name: " << name;
  }
  EXPECT_EQ(names.size(), kAllCodes.size());
}

// ErrorCode の基底型は std::uint16_t なので、任意の 16 bit 値が有効な値である。
// TU-02-04
TEST(ErrorTest, ToStringReturnsFallbackForUnlistedValue) {
  EXPECT_EQ(to_string(static_cast<ErrorCode>(0xFFFFU)), "unknown_error");
}

// TU-02-02
TEST(ErrorTest, ErrorCarriesSenseAndLbaWhenGiven) {
  const Error error{ErrorCode::kDeviceIo, SenseData{3, 0x11, 0x00}, Lba{42}, "read failed"};
  EXPECT_EQ(error.code, ErrorCode::kDeviceIo);
  ASSERT_TRUE(error.sense.has_value());
  EXPECT_EQ(error.sense->sense_key, 3U);
  EXPECT_EQ(error.sense->asc, 0x11U);
  EXPECT_EQ(error.sense->ascq, 0x00U);
  ASSERT_TRUE(error.lba.has_value());
  EXPECT_EQ(*error.lba, 42U);
  EXPECT_EQ(error.detail, "read failed");
}

// TU-02-03
TEST(ErrorTest, OptionalMembersDefaultToUnset) {
  const Error error{ErrorCode::kNotFound, std::nullopt, std::nullopt, ""};
  EXPECT_FALSE(error.sense.has_value());
  EXPECT_FALSE(error.lba.has_value());
  EXPECT_TRUE(error.detail.empty());
}

}  // namespace
}  // namespace rurifs
