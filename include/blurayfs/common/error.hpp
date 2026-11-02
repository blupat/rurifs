#ifndef BLURAYFS_COMMON_ERROR_HPP
#define BLURAYFS_COMMON_ERROR_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "blurayfs/common/types.hpp"

namespace blurayfs {

struct SenseData {
  std::uint8_t sense_key = 0;
  std::uint8_t asc = 0;
  std::uint8_t ascq = 0;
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

}  // namespace blurayfs

#endif  // BLURAYFS_COMMON_ERROR_HPP
