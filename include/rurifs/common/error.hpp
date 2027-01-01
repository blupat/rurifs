#ifndef RURIFS_COMMON_ERROR_HPP
#define RURIFS_COMMON_ERROR_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "rurifs/common/types.hpp"

namespace rurifs {

struct SenseData {
  std::uint8_t sense_key = 0;
  std::uint8_t asc = 0;
  std::uint8_t ascq = 0;
  bool is_deferred = false;
};

enum class ErrorCode : std::uint16_t {
  // デバイス層
  kDeviceBusy,
  kDevicePermission,
  kDeviceNotFound,
  kNoMedium,
  kTrayOpen,
  kReadyTimeout,
  kMediaChanged,
  kDeviceIo,
  kUnitAttentionExhausted,
  kUnsupportedDevice,
  kNotBlockDevice,
  // UDF 層
  kTruncatedDescriptor,
  kBadTagChecksum,
  kBadTagCrc,
  kTagLocationMismatch,
  kUnknownDescriptor,
  kUnsupportedFormat,
  kUnsupportedFileType,
  kUnsupportedPathComponent,
  kCorruptExtentList,
  kIcbCycleDetected,
  kBrokenSymlink,
  kInvalidTimestamp,
  kInvalidUniqueId,
  // ファイルシステム層
  kNotFound,
  kNotDirectory,
  kIsDirectory,
  kNoXattr,
  kBufferTooSmall,
  kNoDataAtOffset,
  kNameTooLong,
  kPermissionDenied,
  kReadOnly,
  kNoSpace,
  kNotSupported,
  kExists,
  kNotEmpty,
  kTooManyLinks,
  kTooBig,
  kHostIo,
  kJournalNotApplied,
  kDiscNotRecovered,
  // 設定
  kInvalidOption
};

struct Error {
  ErrorCode code;
  std::optional<SenseData> sense;
  std::optional<Lba> lba;
  std::string detail;
};

[[nodiscard]] std::string_view to_string(ErrorCode code) noexcept;

}  // namespace rurifs

#endif  // RURIFS_COMMON_ERROR_HPP
