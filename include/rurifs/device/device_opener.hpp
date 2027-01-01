#ifndef RURIFS_DEVICE_DEVICE_OPENER_HPP
#define RURIFS_DEVICE_DEVICE_OPENER_HPP

#include <memory>
#include <string>

#include "rurifs/common/result.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/system_calls.hpp"

namespace rurifs {

class DeviceOpener {
 public:
  DeviceOpener() = default;
  DeviceOpener(const DeviceOpener&) = delete;
  DeviceOpener& operator=(const DeviceOpener&) = delete;
  virtual ~DeviceOpener() = default;

  [[nodiscard]] virtual Result<std::unique_ptr<OpticalDevice>> open(const std::string& target,
                                                                    bool exclusive) = 0;
};

class ScsiDeviceOpener final : public DeviceOpener {
 public:
  explicit ScsiDeviceOpener(SystemCalls& calls) noexcept;

  [[nodiscard]] Result<std::unique_ptr<OpticalDevice>> open(const std::string& target,
                                                            bool exclusive) override;

 private:
  SystemCalls& calls_;
};

[[nodiscard]] std::unique_ptr<DeviceOpener> make_device_opener(SystemCalls& calls);

}  // namespace rurifs

#endif  // RURIFS_DEVICE_DEVICE_OPENER_HPP
