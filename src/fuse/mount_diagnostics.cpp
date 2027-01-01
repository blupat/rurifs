#include "rurifs/fuse/mount_diagnostics.hpp"

#include <string_view>

namespace rurifs {
namespace {

std::string_view guidance_for(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::kDeviceNotFound:
      return "check that the device path is correct";
    case ErrorCode::kDevicePermission:
      return "join a group that can read and write the device node (such as cdrom)";
    case ErrorCode::kDeviceBusy:
      return "the device is held by another process; try 'findmnt' or 'lsof' on "
             "the device, or check for an automount unit";
    case ErrorCode::kNoMedium:
      return "insert a medium";
    case ErrorCode::kTrayOpen:
      return "close the tray, or pass -o load_medium to close it automatically";
    case ErrorCode::kReadyTimeout:
      return "check the last sense data, or increase -o ready_timeout";
    case ErrorCode::kNotBlockDevice:
      return "specify the block device node such as /dev/sr0, not an sg character device";
    case ErrorCode::kUnsupportedDevice:
      return "the drive cannot transfer a whole ECC block in one command; try a "
             "different drive";
    case ErrorCode::kUnitAttentionExhausted:
      return "the drive kept reporting a state change; wait a moment and retry, "
             "or re-insert the media";
    case ErrorCode::kDeviceIo:
      return "device I/O failed for one of several possible reasons; see the "
             "detail above for what to check";
    case ErrorCode::kUnsupportedFormat:
      return "the disc is not a Blu-ray disc, or is blank, unformatted, not UDF, or uses "
             "an unsupported UDF layout; rurifs cannot mount it";
    case ErrorCode::kTruncatedDescriptor:
    case ErrorCode::kBadTagChecksum:
    case ErrorCode::kBadTagCrc:
    case ErrorCode::kTagLocationMismatch:
    case ErrorCode::kUnknownDescriptor:
    case ErrorCode::kCorruptExtentList:
      return "the file system structures on the disc could not be read";
    case ErrorCode::kReadOnly:
      return "rurifs cannot write to this disc; mount it without -o rw to read it";
    case ErrorCode::kJournalNotApplied:
      return "neither the disc nor the journal was changed; mount again to retry, mount with "
             "-o ro to read the disc without the journal, or with -o recovery=partial to "
             "restore as much as possible and write to the disc";
    case ErrorCode::kDiscNotRecovered:
      return "neither the disc nor the journal was changed; mount with -o ro to read the disc "
             "without the journal";
    case ErrorCode::kInvalidOption:
    case ErrorCode::kMediaChanged:
    case ErrorCode::kUnsupportedFileType:
    case ErrorCode::kUnsupportedPathComponent:
    case ErrorCode::kIcbCycleDetected:
    case ErrorCode::kBrokenSymlink:
    case ErrorCode::kInvalidTimestamp:
    case ErrorCode::kInvalidUniqueId:
    case ErrorCode::kNotFound:
    case ErrorCode::kNotDirectory:
    case ErrorCode::kIsDirectory:
    case ErrorCode::kNoXattr:
    case ErrorCode::kBufferTooSmall:
    case ErrorCode::kNoDataAtOffset:
    case ErrorCode::kNameTooLong:
    case ErrorCode::kPermissionDenied:
    case ErrorCode::kNoSpace:
    case ErrorCode::kNotSupported:
    case ErrorCode::kExists:
    case ErrorCode::kNotEmpty:
    case ErrorCode::kTooManyLinks:
    case ErrorCode::kTooBig:
    case ErrorCode::kHostIo:
      return "";
  }
  return "";
}

}  // namespace

std::string describe_mount_failure(const Error& error) {
  std::string message = "rurifs: " + std::string{to_string(error.code)} + ": " + error.detail;
  const std::string_view guidance = guidance_for(error.code);
  if (!guidance.empty()) {
    message += "\nrurifs: " + std::string{guidance};
  }
  return message;
}

}  // namespace rurifs
