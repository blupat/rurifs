#ifndef BLURAYFS_DEVICE_SCSI_OPTICAL_DEVICE_HPP
#define BLURAYFS_DEVICE_SCSI_OPTICAL_DEVICE_HPP

#include <cstddef>
#include <cstdint>
#include <string>

#include "blurayfs/common/result.hpp"
#include "blurayfs/device/optical_device.hpp"
#include "blurayfs/device/system_calls.hpp"

namespace blurayfs {

inline constexpr std::size_t kMaxCdbSize = 16;

inline constexpr std::size_t kSenseBufferSize = 32;

inline constexpr std::uint32_t kBlkSectGetUnit = 512;

class ScsiOpticalDevice final : public OpticalDevice {
 public:
  explicit ScsiOpticalDevice(SystemCalls& calls) noexcept;
  ~ScsiOpticalDevice() override;

  [[nodiscard]] Result<void> open(const std::string& path, bool exclusive);

  Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::chrono::milliseconds timeout) override;

  [[nodiscard]] DeviceCapabilities capabilities() const override;

 private:
  // 換算結果が 0 になる場合（値が 0、または 1 論理ブロックに満たない）は
  // 上限として使えないためエラーにする (HW-2 / A-12)。
  [[nodiscard]] Result<std::uint32_t> query_max_transfer_blocks();

  // 閉じ損ねても打つ手がないため戻り値は見ない。
  void close_if_open() noexcept;

  SystemCalls& calls_;
  int fd_ = -1;
  DeviceCapabilities capabilities_{};
};

}  // namespace blurayfs

#endif  // BLURAYFS_DEVICE_SCSI_OPTICAL_DEVICE_HPP
