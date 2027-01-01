#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>

#include "rurifs/device/device_opener.hpp"
#include "rurifs/virtual_disc/image_device_opener.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {
namespace {

// 環境変数の 10 進の数。無いか読めなければ値が無い
std::optional<std::uint64_t> number_from_environment(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr) {
    return std::nullopt;
  }
  const std::string_view text{value};
  std::uint64_t number = 0;
  const std::from_chars_result parsed = std::from_chars(text.begin(), text.end(), number);
  if (parsed.ec != std::errc{} || parsed.ptr != text.end()) {
    return std::nullopt;
  }
  return number;
}

std::optional<std::uint32_t> count_from_environment(const char* name) {
  const std::optional<std::uint64_t> number = number_from_environment(name);
  if (!number.has_value() || *number > std::numeric_limits<std::uint32_t>::max()) {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(*number);
}

UnsyncedLoss loss_from_environment(const char* name) {
  const char* value = std::getenv(name);
  const std::string_view text{value == nullptr ? "" : value};
  if (text == "odd") {
    return UnsyncedLoss::kOdd;
  }
  return text == "even" ? UnsyncedLoss::kEven : UnsyncedLoss::kNone;
}

ImageDeviceOpener::Faults faults_from_environment() {
  return ImageDeviceOpener::Faults{
      .write_delay =
          std::chrono::milliseconds{
              number_from_environment("RURIFS_TEST_WRITE_DELAY_MS").value_or(0)},
      .kill_after_writes = number_from_environment("RURIFS_TEST_KILL_AFTER_WRITES"),
      .fail_write_count = count_from_environment("RURIFS_TEST_FAIL_WRITE_COUNT"),
      .fail_write_lba = number_from_environment("RURIFS_TEST_FAIL_WRITE_LBA"),
      .unsynced_loss = loss_from_environment("RURIFS_TEST_LOSE_UNSYNCED")};
}

}  // namespace

std::unique_ptr<DeviceOpener> make_device_opener(SystemCalls& /*calls*/) {
  return std::make_unique<ImageDeviceOpener>(faults_from_environment());
}

}  // namespace rurifs
