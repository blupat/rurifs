#include "rurifs/common/error.hpp"

#include <string_view>

namespace rurifs {

std::string_view to_string(ErrorCode code) noexcept {
  // default ラベルを書かない。列挙子を足したときに -Wswitch がここを指すようにする。
  switch (code) {
    case ErrorCode::kDeviceBusy:
      return "device_busy";
    case ErrorCode::kDevicePermission:
      return "device_permission";
    case ErrorCode::kDeviceNotFound:
      return "device_not_found";
    case ErrorCode::kNoMedium:
      return "no_medium";
    case ErrorCode::kTrayOpen:
      return "tray_open";
    case ErrorCode::kReadyTimeout:
      return "ready_timeout";
    case ErrorCode::kMediaChanged:
      return "media_changed";
    case ErrorCode::kDeviceIo:
      return "device_io";
    case ErrorCode::kUnitAttentionExhausted:
      return "unit_attention_exhausted";
    case ErrorCode::kUnsupportedDevice:
      return "unsupported_device";
    case ErrorCode::kNotBlockDevice:
      return "not_block_device";
    case ErrorCode::kTruncatedDescriptor:
      return "truncated_descriptor";
    case ErrorCode::kBadTagChecksum:
      return "bad_tag_checksum";
    case ErrorCode::kBadTagCrc:
      return "bad_tag_crc";
    case ErrorCode::kTagLocationMismatch:
      return "tag_location_mismatch";
    case ErrorCode::kUnknownDescriptor:
      return "unknown_descriptor";
    case ErrorCode::kUnsupportedFormat:
      return "unsupported_format";
    case ErrorCode::kUnsupportedFileType:
      return "unsupported_file_type";
    case ErrorCode::kUnsupportedPathComponent:
      return "unsupported_path_component";
    case ErrorCode::kCorruptExtentList:
      return "corrupt_extent_list";
    case ErrorCode::kIcbCycleDetected:
      return "icb_cycle_detected";
    case ErrorCode::kBrokenSymlink:
      return "broken_symlink";
    case ErrorCode::kInvalidTimestamp:
      return "invalid_timestamp";
    case ErrorCode::kInvalidUniqueId:
      return "invalid_unique_id";
    case ErrorCode::kNotFound:
      return "not_found";
    case ErrorCode::kNotDirectory:
      return "not_directory";
    case ErrorCode::kIsDirectory:
      return "is_directory";
    case ErrorCode::kNoXattr:
      return "no_xattr";
    case ErrorCode::kBufferTooSmall:
      return "buffer_too_small";
    case ErrorCode::kNoDataAtOffset:
      return "no_data_at_offset";
    case ErrorCode::kNameTooLong:
      return "name_too_long";
    case ErrorCode::kPermissionDenied:
      return "permission_denied";
    case ErrorCode::kReadOnly:
      return "read_only";
    case ErrorCode::kNoSpace:
      return "no_space";
    case ErrorCode::kNotSupported:
      return "not_supported";
    case ErrorCode::kExists:
      return "exists";
    case ErrorCode::kNotEmpty:
      return "not_empty";
    case ErrorCode::kTooManyLinks:
      return "too_many_links";
    case ErrorCode::kTooBig:
      return "too_big";
    case ErrorCode::kJournalNotApplied:
      return "journal_not_applied";
    case ErrorCode::kDiscNotRecovered:
      return "disc_not_recovered";
    case ErrorCode::kHostIo:
      return "host_io";
    case ErrorCode::kInvalidOption:
      return "invalid_option";
  }
  // 列挙にない値が渡された場合。ディスク由来ではなく実装の誤りだが、
  // 表示経路を止めないため名前を返す。
  return "unknown_error";
}

}  // namespace rurifs
