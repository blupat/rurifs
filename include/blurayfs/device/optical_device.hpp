#ifndef BLURAYFS_DEVICE_OPTICAL_DEVICE_HPP
#define BLURAYFS_DEVICE_OPTICAL_DEVICE_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/result.hpp"

namespace blurayfs {

inline constexpr std::uint8_t kScsiStatusGood = 0x00;
inline constexpr std::uint8_t kScsiStatusCheckCondition = 0x02;

// オペコード (SPC-4 / MMC-6)。発行するものだけを挙げる。
inline constexpr std::uint8_t kOpcodeTestUnitReady = 0x00;
inline constexpr std::uint8_t kOpcodeStartStopUnit = 0x1B;
inline constexpr std::uint8_t kOpcodePreventAllowMediumRemoval = 0x1E;
inline constexpr std::uint8_t kOpcodeReadCapacity10 = 0x25;
inline constexpr std::uint8_t kOpcodeRead10 = 0x28;
inline constexpr std::uint8_t kOpcodeGetConfiguration = 0x46;
inline constexpr std::uint8_t kOpcodeReadDiscInformation = 0x51;
inline constexpr std::uint8_t kOpcodeReadTrackInformation = 0x52;

inline constexpr std::size_t kTestUnitReadyCdbSize = 6;
inline constexpr std::size_t kStartStopUnitCdbSize = 6;
inline constexpr std::size_t kPreventAllowCdbSize = 6;
inline constexpr std::size_t kReadCapacity10CdbSize = 10;
inline constexpr std::size_t kRead10CdbSize = 10;
inline constexpr std::size_t kGetConfigurationCdbSize = 10;
inline constexpr std::size_t kReadDiscInformationCdbSize = 10;
inline constexpr std::size_t kReadTrackInformationCdbSize = 10;

inline constexpr std::size_t kReadCapacity10DataSize = 8;

// SCSI のフィールドはビッグエンディアンで並ぶ。
// UDF のリトルエンディアン読み出し (`ByteReader`) とは別物なので混ぜない。
[[nodiscard]] std::uint16_t scsi_be16(std::span<const std::byte> data, std::size_t offset) noexcept;

[[nodiscard]] std::uint32_t scsi_be32(std::span<const std::byte> data, std::size_t offset) noexcept;

void scsi_put_be16(std::span<std::byte> out, std::size_t offset, std::uint16_t value) noexcept;

void scsi_put_be32(std::span<std::byte> out, std::size_t offset, std::uint32_t value) noexcept;

struct DataBuffer {
  enum class Direction : std::uint8_t { kNone, kFromDevice, kToDevice };

  Direction direction = Direction::kNone;
  std::span<std::byte> buffer;
};

struct CommandOutcome {
  std::uint8_t status = 0;
  std::optional<SenseData> sense;
  std::size_t transferred = 0;
};

struct DeviceCapabilities {
  std::uint32_t max_transfer_blocks = 0;
};

struct Capacity {
  std::uint64_t last_lba = 0;
  std::uint32_t block_length = 0;
};

class OpticalDevice {
 public:
  virtual ~OpticalDevice() = default;

  virtual Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                         std::chrono::milliseconds timeout) = 0;

  [[nodiscard]] virtual DeviceCapabilities capabilities() const = 0;
};

}  // namespace blurayfs

#endif  // BLURAYFS_DEVICE_OPTICAL_DEVICE_HPP
