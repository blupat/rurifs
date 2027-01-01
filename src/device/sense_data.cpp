#include "rurifs/device/sense_data.hpp"

#include "rurifs/device/optical_device.hpp"

namespace rurifs {
namespace {

// 固定形式センスデータの配置。
constexpr std::size_t kResponseCodeOffset = 0;
constexpr std::size_t kSenseKeyOffset = 2;
constexpr std::size_t kAscOffset = 12;
constexpr std::size_t kAscqOffset = 13;
constexpr std::size_t kSenseKeySpecificOffset = 15;
constexpr std::size_t kProgressIndicationOffset = 16;

// ASC / ASCQ を取り出すために必要な最小長。
constexpr std::size_t kFixedSenseMinimumSize = kAscqOffset + 1;

constexpr std::uint8_t kResponseCodeMask = 0x7F;
constexpr std::uint8_t kSenseKeyMask = 0x0F;
constexpr std::uint8_t kFixedCurrentResponseCode = 0x70;
constexpr std::uint8_t kFixedDeferredResponseCode = 0x71;
constexpr std::uint8_t kSenseKeySpecificValidBit = 0x80;

std::uint8_t byte_at(std::span<const std::byte> buffer, std::size_t index) noexcept {
  return std::to_integer<std::uint8_t>(buffer[index]);
}

NotReadyReason reason_for_logical_unit_not_ready(std::uint8_t ascq) noexcept {
  switch (ascq) {
    case kAscqCauseNotReportable:
    case kAscqInitializingCommandRequired:
      return NotReadyReason::kStartRequired;
    case kAscqBecomingReady:
      return NotReadyReason::kBecomingReady;
    case kAscqOperationInProgress:
      return NotReadyReason::kBusy;
    default:
      break;
  }
  return NotReadyReason::kOther;
}

bool is_fixed_format(std::uint8_t response_code) noexcept {
  if (response_code == kFixedCurrentResponseCode) {
    return true;
  }
  return response_code == kFixedDeferredResponseCode;
}

}  // namespace

bool is_unit_attention(const SenseData& sense) noexcept {
  return sense.sense_key == kSenseKeyUnitAttention;
}

bool is_not_ready(const SenseData& sense) noexcept { return sense.sense_key == kSenseKeyNotReady; }

bool is_blank_check(const SenseData& sense) noexcept {
  return sense.sense_key == kSenseKeyBlankCheck;
}

bool is_no_medium(const SenseData& sense) noexcept {
  if (!is_not_ready(sense)) {
    return false;
  }
  return sense.asc == kAscMediumNotPresent;
}

bool is_medium_format_corrupted(const SenseData& sense) noexcept {
  return sense.asc == kAscFormatCorrupted;
}

bool is_tray_open(const SenseData& sense) noexcept {
  if (!is_no_medium(sense)) {
    return false;
  }
  return sense.ascq == kAscqTrayOpen;
}

bool is_medium_change(const SenseData& sense) noexcept {
  if (!is_unit_attention(sense)) {
    return false;
  }
  return sense.asc == kAscNotReadyToReadyChange;
}

bool is_power_on_or_reset(const SenseData& sense) noexcept {
  if (!is_unit_attention(sense)) {
    return false;
  }
  return sense.asc == kAscPowerOnOrReset;
}

NotReadyReason not_ready_reason(const SenseData& sense) noexcept {
  if (!is_not_ready(sense)) {
    return NotReadyReason::kOther;
  }
  if (sense.asc == kAscLogicalUnitNotReady) {
    return reason_for_logical_unit_not_ready(sense.ascq);
  }
  if (is_tray_open(sense)) {
    return NotReadyReason::kTrayOpen;
  }
  if (sense.asc == kAscMediumNotPresent) {
    return NotReadyReason::kNoMedium;
  }
  if (sense.asc == kAscNotSelfConfigured && sense.ascq == kAscqCauseNotReportable) {
    return NotReadyReason::kBusy;
  }
  return NotReadyReason::kOther;
}

bool is_unreadable_block(const SenseData& sense) noexcept {
  if (sense.sense_key != kSenseKeyMediumError) {
    return false;
  }
  if (sense.asc == kAscUnrecoveredReadError) {
    return true;
  }
  return sense.asc == kAscPositioningError;
}

std::optional<SenseData> parse_sense(std::span<const std::byte> buffer) noexcept {
  if (buffer.size() < kFixedSenseMinimumSize) {
    return std::nullopt;
  }

  const auto response_code =
      static_cast<std::uint8_t>(byte_at(buffer, kResponseCodeOffset) & kResponseCodeMask);
  if (!is_fixed_format(response_code)) {
    return std::nullopt;
  }

  return SenseData{
      .sense_key = static_cast<std::uint8_t>(byte_at(buffer, kSenseKeyOffset) & kSenseKeyMask),
      .asc = byte_at(buffer, kAscOffset),
      .ascq = byte_at(buffer, kAscqOffset),
      .is_deferred = response_code == kFixedDeferredResponseCode};
}

bool is_format_in_progress(const SenseData& sense) noexcept {
  return is_not_ready(sense) && sense.asc == kAscLogicalUnitNotReady &&
         sense.ascq == kAscqFormatInProgress;
}

std::optional<std::uint16_t> parse_progress_indication(std::span<const std::byte> buffer) noexcept {
  if (buffer.size() < kRequestSenseDataSize) {
    return std::nullopt;
  }
  if ((byte_at(buffer, kSenseKeySpecificOffset) & kSenseKeySpecificValidBit) == 0) {
    return std::nullopt;
  }
  return scsi_be16(buffer, kProgressIndicationOffset);
}

}  // namespace rurifs
