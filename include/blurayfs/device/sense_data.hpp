#ifndef BLURAYFS_DEVICE_SENSE_DATA_HPP
#define BLURAYFS_DEVICE_SENSE_DATA_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "blurayfs/common/error.hpp"

namespace blurayfs {

// Sense Key。M1 で判定に使うものだけを挙げる。
inline constexpr std::uint8_t kSenseKeyNoSense = 0x0;
inline constexpr std::uint8_t kSenseKeyNotReady = 0x2;
inline constexpr std::uint8_t kSenseKeyMediumError = 0x3;
inline constexpr std::uint8_t kSenseKeyIllegalRequest = 0x5;
inline constexpr std::uint8_t kSenseKeyUnitAttention = 0x6;
inline constexpr std::uint8_t kSenseKeyBlankCheck = 0x8;

// ASC。生成・判定するものだけを挙げる。
inline constexpr std::uint8_t kAscNoAdditionalSenseInformation = 0x00;
inline constexpr std::uint8_t kAscLogicalUnitNotReady = 0x04;
inline constexpr std::uint8_t kAscUnrecoveredReadError = 0x11;
inline constexpr std::uint8_t kAscPositioningError = 0x15;
inline constexpr std::uint8_t kAscInvalidCommandOperationCode = 0x20;
inline constexpr std::uint8_t kAscLbaOutOfRange = 0x21;
inline constexpr std::uint8_t kAscInvalidFieldInCdb = 0x24;
inline constexpr std::uint8_t kAscNotReadyToReadyChange = 0x28;
inline constexpr std::uint8_t kAscPowerOnOrReset = 0x29;
inline constexpr std::uint8_t kAscMediumNotPresent = 0x3A;
inline constexpr std::uint8_t kAscNotSelfConfigured = 0x3E;

// ASCQ。ASC と組み合わせて判定するものだけを挙げる。
inline constexpr std::uint8_t kAscqCauseNotReportable = 0x00;
inline constexpr std::uint8_t kAscqBecomingReady = 0x01;
inline constexpr std::uint8_t kAscqInitializingCommandRequired = 0x02;
inline constexpr std::uint8_t kAscqOperationInProgress = 0x07;
inline constexpr std::uint8_t kAscqTrayOpen = 0x02;

enum class NotReadyReason : std::uint8_t {
  kStartRequired,
  kBecomingReady,
  kBusy,
  kNoMedium,
  kTrayOpen,
  kOther
};

[[nodiscard]] bool is_unit_attention(const SenseData& sense) noexcept;

[[nodiscard]] bool is_not_ready(const SenseData& sense) noexcept;

[[nodiscard]] bool is_blank_check(const SenseData& sense) noexcept;

[[nodiscard]] bool is_no_medium(const SenseData& sense) noexcept;

[[nodiscard]] bool is_tray_open(const SenseData& sense) noexcept;

[[nodiscard]] bool is_medium_change(const SenseData& sense) noexcept;

[[nodiscard]] bool is_power_on_or_reset(const SenseData& sense) noexcept;

[[nodiscard]] NotReadyReason not_ready_reason(const SenseData& sense) noexcept;

[[nodiscard]] bool is_unreadable_block(const SenseData& sense) noexcept;

[[nodiscard]] std::optional<SenseData> parse_sense(std::span<const std::byte> buffer) noexcept;

}  // namespace blurayfs

#endif  // BLURAYFS_DEVICE_SENSE_DATA_HPP
