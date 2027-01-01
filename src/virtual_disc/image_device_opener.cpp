#include "rurifs/virtual_disc/image_device_opener.hpp"

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include "rurifs/virtual_disc/image_file.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {

namespace {

constexpr std::uint8_t kWrite12 = 0xAA;
constexpr std::uint8_t kSenseKeyMediumError = 3;
constexpr std::uint8_t kAscWriteError = 0x0C;

}  // namespace

ImageDeviceOpener::ImageDeviceOpener() noexcept : faults_{} {}

ImageDeviceOpener::ImageDeviceOpener(Faults faults) noexcept : faults_(faults) {}

Result<std::unique_ptr<OpticalDevice>> ImageDeviceOpener::open(const std::string& target,
                                                               bool /*exclusive*/) {
  Result<std::unique_ptr<ImageOpticalDevice>> image = open_image_device(
      target, ImageAccess::kReadWrite, faults_.write_delay, faults_.kill_after_writes);
  std::unique_ptr<ImageOpticalDevice>* opened = image.value_or_null();
  if (opened == nullptr) {
    return *image.error_if_failed();
  }
  (*opened)->set_unsynced_loss(faults_.unsynced_loss);
  if (faults_.fail_write_lba.has_value()) {
    (*opened)->add_injection_rule(InjectionRule{
        .opcode = kWrite12,
        .lba = faults_.fail_write_lba,
        .skip_count = 0,
        .fire_count = faults_.fail_write_count.value_or(std::numeric_limits<std::uint32_t>::max()),
        .sense = SenseData{.sense_key = kSenseKeyMediumError, .asc = kAscWriteError, .ascq = 0}});
  }
  return std::unique_ptr<OpticalDevice>{std::move(*opened)};
}

}  // namespace rurifs
