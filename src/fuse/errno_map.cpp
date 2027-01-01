#include "rurifs/fuse/errno_map.hpp"

#include <cerrno>

namespace rurifs {

int to_errno(ErrorCode code) noexcept {
  // default ラベルを書かない。列挙子を足したときに -Wswitch がここを指すようにする。
  switch (code) {
    // デバイス層。マウント失敗時のみ発生し、FuseAdapter は通常呼ばない。
    case ErrorCode::kDeviceBusy:
      return EBUSY;
    case ErrorCode::kDevicePermission:
      return EACCES;
    case ErrorCode::kDeviceNotFound:
      return ENOENT;
    case ErrorCode::kNoMedium:
    case ErrorCode::kTrayOpen:
      return ENOMEDIUM;
    case ErrorCode::kReadyTimeout:
      return ETIMEDOUT;
    case ErrorCode::kNotBlockDevice:
      return ENOTBLK;

    // UDF 層。descriptor 破損系はすべて EIO とする。
    // デバイス層の読み込み不能・非対応デバイスもここへ合流させる。
    case ErrorCode::kMediaChanged:
    case ErrorCode::kDeviceIo:
    case ErrorCode::kUnitAttentionExhausted:
    case ErrorCode::kUnsupportedDevice:
    case ErrorCode::kTruncatedDescriptor:
    case ErrorCode::kBadTagChecksum:
    case ErrorCode::kBadTagCrc:
    case ErrorCode::kTagLocationMismatch:
    case ErrorCode::kUnknownDescriptor:
    case ErrorCode::kUnsupportedFormat:
    case ErrorCode::kUnsupportedFileType:
    case ErrorCode::kUnsupportedPathComponent:
    case ErrorCode::kCorruptExtentList:
    case ErrorCode::kIcbCycleDetected:
    case ErrorCode::kBrokenSymlink:
    case ErrorCode::kInvalidTimestamp:
    case ErrorCode::kInvalidUniqueId:
      return EIO;

    // ファイルシステム層。
    case ErrorCode::kNotFound:
      return ENOENT;
    case ErrorCode::kNotDirectory:
      return ENOTDIR;
    case ErrorCode::kIsDirectory:
      return EISDIR;
    case ErrorCode::kNoXattr:
      return ENODATA;
    case ErrorCode::kBufferTooSmall:
      return ERANGE;
    case ErrorCode::kNoDataAtOffset:
      return ENXIO;
    case ErrorCode::kNameTooLong:
      return ENAMETOOLONG;
    case ErrorCode::kPermissionDenied:
      return EPERM;
    case ErrorCode::kReadOnly:
      return EROFS;
    case ErrorCode::kNoSpace:
      return ENOSPC;
    case ErrorCode::kNotSupported:
      return EOPNOTSUPP;
    case ErrorCode::kExists:
      return EEXIST;
    case ErrorCode::kNotEmpty:
      return ENOTEMPTY;
    case ErrorCode::kTooManyLinks:
      return EMLINK;
    case ErrorCode::kTooBig:
      return E2BIG;

    // ホスト側ジャーナル。
    case ErrorCode::kHostIo:
    case ErrorCode::kJournalNotApplied:
    case ErrorCode::kDiscNotRecovered:
      return EIO;

    // 設定。
    case ErrorCode::kInvalidOption:
      return EINVAL;
  }
  // 列挙にない値が渡された場合。ディスク由来ではなく実装の誤りだが、
  // 応答経路を止めないため EIO を返す (common/error.cpp の to_string() と同じ形)。
  return EIO;
}

}  // namespace rurifs
