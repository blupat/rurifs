#include "rurifs/device/device_opener.hpp"

#include <memory>
#include <string>
#include <utility>

#include "rurifs/common/error.hpp"
#include "rurifs/device/scsi_optical_device.hpp"

namespace rurifs {

ScsiDeviceOpener::ScsiDeviceOpener(SystemCalls& calls) noexcept : calls_(calls) {}

Result<std::unique_ptr<OpticalDevice>> ScsiDeviceOpener::open(const std::string& target,
                                                              bool exclusive) {
  auto device = std::make_unique<ScsiOpticalDevice>(calls_);
  const Result<void> opened = device->open(target, exclusive);
  const Error* failure = opened.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return std::unique_ptr<OpticalDevice>{std::move(device)};
}

}  // namespace rurifs
