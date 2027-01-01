#include <memory>

#include "rurifs/device/device_opener.hpp"

namespace rurifs {

std::unique_ptr<DeviceOpener> make_device_opener(SystemCalls& calls) {
  return std::make_unique<ScsiDeviceOpener>(calls);
}

}  // namespace rurifs
