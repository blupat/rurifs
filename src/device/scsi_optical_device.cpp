#include "blurayfs/device/scsi_optical_device.hpp"

#include <fcntl.h>
#include <scsi/sg.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <optional>

#include "blurayfs/common/types.hpp"
#include "blurayfs/device/sense_data.hpp"

namespace blurayfs {
namespace {

// SG_IO の interface_id は 'S' 固定 (Linux sg ドライバの規約)。
constexpr int kSgInterfaceId = 'S';

int open_flags(bool exclusive) {
  const int base = O_RDWR | O_NONBLOCK;
  if (!exclusive) {
    return base;
  }
  return base | O_EXCL;
}

ErrorCode errno_to_code(int error_number) noexcept {
  switch (error_number) {
    case ENOENT:
      return ErrorCode::kDeviceNotFound;
    case EACCES:
      return ErrorCode::kDevicePermission;
    case EBUSY:
      return ErrorCode::kDeviceBusy;
    case ENOMEDIUM:
      return ErrorCode::kNoMedium;
    default:
      break;
  }
  return ErrorCode::kDeviceIo;
}

int to_sg_direction(DataBuffer::Direction direction) noexcept {
  switch (direction) {
    case DataBuffer::Direction::kFromDevice:
      return SG_DXFER_FROM_DEV;
    case DataBuffer::Direction::kToDevice:
      return SG_DXFER_TO_DEV;
    case DataBuffer::Direction::kNone:
      break;
  }
  return SG_DXFER_NONE;
}

unsigned int transfer_length(const DataBuffer& data) noexcept {
  if (data.direction == DataBuffer::Direction::kNone) {
    return 0;
  }
  return static_cast<unsigned int>(data.buffer.size());
}

unsigned int moved_bytes(unsigned int requested, int residual) noexcept {
  const auto remaining = static_cast<unsigned int>(std::max(residual, 0));
  return requested - std::min(remaining, requested);
}

std::optional<SenseData> extract_sense(const std::array<unsigned char, kSenseBufferSize>& raw,
                                       unsigned char written) noexcept {
  std::array<std::byte, kSenseBufferSize> bytes{};
  std::ranges::transform(raw, bytes.begin(), [](unsigned char value) { return std::byte{value}; });

  const std::size_t length = std::min<std::size_t>(written, kSenseBufferSize);
  return parse_sense(std::span<const std::byte>{bytes}.first(length));
}

}  // namespace

ScsiOpticalDevice::ScsiOpticalDevice(SystemCalls& calls) noexcept : calls_(calls) {}

ScsiOpticalDevice::~ScsiOpticalDevice() { close_if_open(); }

void ScsiOpticalDevice::close_if_open() noexcept {
  if (fd_ < 0) {
    return;
  }
  calls_.close_device(fd_);
  fd_ = -1;
}

DeviceCapabilities ScsiOpticalDevice::capabilities() const { return capabilities_; }

Result<std::uint32_t> ScsiOpticalDevice::query_max_transfer_blocks() {
  unsigned int sectors = 0;
  if (calls_.block_sect_get(fd_, &sectors) < 0) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "BLKSECTGET ioctl failed"};
  }

  const std::uint32_t blocks =
      static_cast<std::uint32_t>(sectors) / (kLogicalBlockSize / kBlkSectGetUnit);
  if (blocks == 0) {
    // 上限として使えない値をそのまま採用すると、転送長 0 のコマンドを
    // 組み立てて延々と失敗する (HW-2)。
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "BLKSECTGET reported an unusable transfer limit"};
  }
  return blocks;
}

Result<void> ScsiOpticalDevice::open(const std::string& path, bool exclusive) {
  close_if_open();

  unsigned int mode = 0;
  if (calls_.stat_mode(path.c_str(), &mode) < 0) {
    return Error{.code = errno_to_code(calls_.last_errno()),
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "cannot stat device: " + path};
  }
  if (!S_ISBLK(mode)) {
    return Error{.code = ErrorCode::kNotBlockDevice,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = path + " is not a block device"};
  }

  const int fd = calls_.open_device(path.c_str(), open_flags(exclusive));
  if (fd < 0) {
    return Error{.code = errno_to_code(calls_.last_errno()),
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "cannot open device: " + path};
  }
  fd_ = fd;

  const Result<std::uint32_t> blocks = query_max_transfer_blocks();
  const std::uint32_t* limit = blocks.value_or_null();
  if (limit == nullptr) {
    // 上限が分からないまま開いたままにしない。読み出しは必ず上限を要る。
    close_if_open();
    return *blocks.error_if_failed();
  }

  capabilities_ = DeviceCapabilities{.max_transfer_blocks = *limit};
  return {};
}

Result<CommandOutcome> ScsiOpticalDevice::execute(std::span<const std::byte> cdb, DataBuffer& data,
                                                  std::chrono::milliseconds timeout) {
  if (fd_ < 0) {
    return Error{.code = ErrorCode::kDeviceNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "device is not open"};
  }
  if (cdb.size() > kMaxCdbSize) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "cdb is longer than SG_IO accepts"};
  }

  std::array<unsigned char, kMaxCdbSize> command{};
  std::ranges::transform(cdb, command.begin(),
                         [](std::byte value) { return std::to_integer<unsigned char>(value); });
  std::array<unsigned char, kSenseBufferSize> sense{};
  const unsigned int requested = transfer_length(data);

  sg_io_hdr_t header{};
  header.interface_id = kSgInterfaceId;
  header.dxfer_direction = to_sg_direction(data.direction);
  header.cmd_len = static_cast<unsigned char>(cdb.size());
  header.cmdp = command.data();
  header.mx_sb_len = static_cast<unsigned char>(sense.size());
  header.sbp = sense.data();
  header.dxfer_len = requested;
  header.dxferp = static_cast<void*>(data.buffer.data());
  header.timeout = static_cast<unsigned int>(timeout.count());

  if (calls_.sg_io(fd_, &header) < 0) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "SG_IO ioctl failed"};
  }
  if (header.host_status != 0) {
    // ホスト側の失敗はコマンドの成否ではない。CHECK CONDITION と混同しない。
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "SG_IO reported a host adapter error"};
  }

  return CommandOutcome{.status = header.status,
                        .sense = extract_sense(sense, header.sb_len_wr),
                        .transferred = moved_bytes(requested, header.resid)};
}

}  // namespace blurayfs
