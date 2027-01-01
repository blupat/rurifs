#ifndef RURIFS_VIRTUAL_DISC_IMAGE_DEVICE_OPENER_HPP
#define RURIFS_VIRTUAL_DISC_IMAGE_DEVICE_OPENER_HPP

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {

class ImageDeviceOpener final : public DeviceOpener {
 public:
  // E2E テストが仮想ディスクに起こさせる事象
  struct Faults {
    std::chrono::milliseconds write_delay{0};                       // 記録の待ち時間
    std::optional<std::uint64_t> kill_after_writes = std::nullopt;  // 止めるまでの WRITE(12) の回数
    std::optional<std::uint32_t> fail_write_count =
        std::nullopt;                                  // 失敗させる回数（無ければ何度でも）
    std::optional<Lba> fail_write_lba = std::nullopt;  // 失敗させる WRITE(12) の開始 LBA
    UnsyncedLoss unsynced_loss = UnsyncedLoss::kNone;  // 止めるときに失うもの
  };

  ImageDeviceOpener() noexcept;
  explicit ImageDeviceOpener(Faults faults) noexcept;

  [[nodiscard]] Result<std::unique_ptr<OpticalDevice>> open(const std::string& target,
                                                            bool exclusive) override;

 private:
  Faults faults_;
};

}  // namespace rurifs

#endif  // RURIFS_VIRTUAL_DISC_IMAGE_DEVICE_OPENER_HPP
