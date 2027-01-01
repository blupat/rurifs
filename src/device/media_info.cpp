#include "rurifs/device/media_info.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "rurifs/common/error.hpp"
#include "rurifs/device/optical_device.hpp"

namespace rurifs {
namespace {

constexpr std::uint16_t kProfileBdRom = 0x0040;
constexpr std::uint16_t kProfileBdRRandom = 0x0042;

constexpr std::size_t kCurrentProfileOffset = 6;

constexpr std::size_t kDiscStatusOffset = 2;
constexpr std::size_t kLastTrackLsbOffset = 6;
constexpr std::size_t kLastTrackMsbOffset = 11;
constexpr std::uint8_t kDiscStatusMask = 0x03;
constexpr unsigned kLastSessionStateShift = 2;
constexpr std::uint8_t kLastSessionStateMask = 0x03;
constexpr std::uint8_t kLastSessionStateComplete = 0x03;

constexpr std::size_t kFeatureCodeOffset = kConfigurationHeaderSize;
constexpr std::size_t kFeatureFlagsOffset = kConfigurationHeaderSize + 2;
constexpr std::uint8_t kFeatureCurrentBit = 0x01;
constexpr std::size_t kRemovableMediumFlagsOffset = kConfigurationHeaderSize + 4;
constexpr std::uint8_t kRemovableMediumLoadBit = 0x10;
constexpr std::size_t kStreamWritingFlagsOffset = kConfigurationHeaderSize + 4;
constexpr std::uint8_t kStreamWritingBit = 0x01;
constexpr std::size_t kVnrFlagsOffset = kConfigurationHeaderSize + 4;
constexpr std::uint8_t kVnrBit = 0x01;

constexpr std::size_t kSessionLsbOffset = 3;
constexpr std::size_t kSessionMsbOffset = 33;
constexpr std::size_t kValidBitsOffset = 7;
constexpr std::size_t kTrackStartOffset = 8;
constexpr std::size_t kNextWritableOffset = 12;
constexpr std::size_t kFreeBlocksOffset = 16;
constexpr std::size_t kTrackSizeOffset = 24;
constexpr std::size_t kLastRecordedOffset = 28;
constexpr std::uint8_t kNextWritableValidBit = 0x01;
constexpr std::uint8_t kLastRecordedValidBit = 0x02;

constexpr std::size_t kCapacityListLengthOffset = 3;
constexpr std::size_t kCapacityBlocksOffset = 4;
constexpr std::size_t kDescriptorTypeOffset = 8;
constexpr std::uint8_t kCapacityDescriptorSize = 8;
constexpr std::uint8_t kDescriptorTypeMask = 0x03;

Error too_short(std::string_view command, std::size_t expected, std::size_t actual) {
  std::string detail{command};
  detail.append(" response is too short: expected ");
  detail.append(std::to_string(expected));
  detail.append(" bytes, got ");
  detail.append(std::to_string(actual));
  return Error{.code = ErrorCode::kDeviceIo, .sense = {}, .lba = {}, .detail = std::move(detail)};
}

DiscStatus disc_status_of(std::uint8_t bits) noexcept {
  switch (bits & kDiscStatusMask) {
    case 0:
      return DiscStatus::kEmpty;
    case 1:
      return DiscStatus::kIncomplete;
    case 2:
      return DiscStatus::kFinalized;
    default:
      return DiscStatus::kOther;
  }
}

std::optional<CapacityDescriptorType> descriptor_type_of(std::uint8_t bits) noexcept {
  switch (bits & kDescriptorTypeMask) {
    case 1:
      return CapacityDescriptorType::kUnformatted;
    case 2:
      return CapacityDescriptorType::kFormatted;
    case 3:
      return CapacityDescriptorType::kUnknownCapacity;
    default:
      return std::nullopt;
  }
}

Error malformed_format_capacity(std::string_view reason) {
  std::string detail{"READ FORMAT CAPACITIES response is malformed: "};
  detail.append(reason);
  return Error{.code = ErrorCode::kDeviceIo, .sense = {}, .lba = {}, .detail = std::move(detail)};
}

std::uint8_t byte_at(std::span<const std::byte> data, std::size_t offset) noexcept {
  return static_cast<std::uint8_t>(data[offset]);
}

std::uint16_t session_of(std::span<const std::byte> response) noexcept {
  const std::uint8_t lsb = byte_at(response, kSessionLsbOffset);
  if (response.size() <= kSessionMsbOffset) {
    return lsb;
  }
  return static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(byte_at(response, kSessionMsbOffset)) << 8U) | lsb);
}

}  // namespace

std::string_view to_string(MediaType type) noexcept {
  switch (type) {
    case MediaType::kBdRom:
      return "BD-ROM";
    case MediaType::kBdR:
      return "BD-R";
    case MediaType::kBdRe:
      return "BD-RE";
    case MediaType::kCd:
      return "CD";
    case MediaType::kDvd:
      return "DVD";
    case MediaType::kHdDvd:
      return "HD DVD";
    case MediaType::kRemovableDisk:
      return "removable disk";
    case MediaType::kUnknown:
      return "unknown";
  }
  return "unknown";
}

std::string_view to_string(DiscStatus status) noexcept {
  switch (status) {
    case DiscStatus::kEmpty:
      return "empty";
    case DiscStatus::kIncomplete:
      return "incomplete";
    case DiscStatus::kFinalized:
      return "finalized";
    case DiscStatus::kOther:
      return "other";
  }
  return "other";
}

bool may_have_unrecorded_area(const MediaInfo& media) noexcept {
  return media.sequential_without_pow;
}

MediaType media_type_of(std::uint16_t current_profile) noexcept {
  switch (current_profile) {
    case kProfileBdRom:
      return MediaType::kBdRom;
    case kProfileBdRSequential:
    case kProfileBdRRandom:
      return MediaType::kBdR;
    case kProfileBdRe:
      return MediaType::kBdRe;
    case 0x0008:
    case 0x0009:
    case 0x000A:
      return MediaType::kCd;
    case 0x0010:
    case 0x0011:
    case 0x0012:
    case 0x0013:
    case 0x0014:
    case 0x0015:
    case 0x0016:
    case 0x0017:
    case 0x0018:
    case 0x001A:
    case 0x001B:
    case 0x002A:
    case 0x002B:
      return MediaType::kDvd;
    case 0x0050:
    case 0x0051:
    case 0x0052:
    case 0x0053:
    case 0x0058:
    case 0x005A:
      return MediaType::kHdDvd;
    case 0x0002:
    case 0x0003:
    case 0x0004:
    case 0x0005:
      return MediaType::kRemovableDisk;
    default:
      return MediaType::kUnknown;
  }
}

bool is_unsupported_media(MediaType type) noexcept {
  return type == MediaType::kCd || type == MediaType::kDvd || type == MediaType::kHdDvd ||
         type == MediaType::kRemovableDisk;
}

Result<Configuration> parse_configuration(std::span<const std::byte> response) {
  if (response.size() < kConfigurationHeaderSize) {
    return too_short("GET CONFIGURATION", kConfigurationHeaderSize, response.size());
  }
  return Configuration{.current_profile = scsi_be16(response, kCurrentProfileOffset)};
}

Result<bool> parse_feature_current(std::span<const std::byte> response, std::uint16_t feature) {
  if (response.size() < kConfigurationHeaderSize) {
    return too_short("GET CONFIGURATION", kConfigurationHeaderSize, response.size());
  }
  // 機能に対応しないドライブは Feature Header だけを返す。
  if (response.size() < kConfigurationHeaderSize + kFeatureDescriptorHeaderSize) {
    return false;
  }
  if (scsi_be16(response, kFeatureCodeOffset) != feature) {
    return false;
  }
  return (byte_at(response, kFeatureFlagsOffset) & kFeatureCurrentBit) != 0;
}

Result<bool> parse_removable_medium_load(std::span<const std::byte> response) {
  if (response.size() < kConfigurationHeaderSize) {
    return too_short("GET CONFIGURATION", kConfigurationHeaderSize, response.size());
  }
  // Removable Medium Feature を持たないドライブは Feature Header だけを返す。
  if (response.size() <= kRemovableMediumFlagsOffset) {
    return false;
  }
  if (scsi_be16(response, kFeatureCodeOffset) != kFeatureRemovableMedium) {
    return false;
  }
  return (byte_at(response, kRemovableMediumFlagsOffset) & kRemovableMediumLoadBit) != 0;
}

Result<bool> parse_stream_writing(std::span<const std::byte> response) {
  if (response.size() < kConfigurationHeaderSize) {
    return too_short("GET CONFIGURATION", kConfigurationHeaderSize, response.size());
  }
  if (response.size() <= kStreamWritingFlagsOffset) {
    return false;
  }
  if (scsi_be16(response, kFeatureCodeOffset) != kFeatureRealTimeStreaming) {
    return false;
  }
  const bool is_current = (byte_at(response, kFeatureFlagsOffset) & kFeatureCurrentBit) != 0;
  const bool can_stream = (byte_at(response, kStreamWritingFlagsOffset) & kStreamWritingBit) != 0;
  return is_current && can_stream;
}

Result<bool> parse_vnr_writing(std::span<const std::byte> response) {
  if (response.size() < kConfigurationHeaderSize) {
    return too_short("GET CONFIGURATION", kConfigurationHeaderSize, response.size());
  }
  if (response.size() <= kVnrFlagsOffset) {
    return false;
  }
  if (scsi_be16(response, kFeatureCodeOffset) != kFeatureBdWrite) {
    return false;
  }
  const bool is_current = (byte_at(response, kFeatureFlagsOffset) & kFeatureCurrentBit) != 0;
  const bool can_vnr = (byte_at(response, kVnrFlagsOffset) & kVnrBit) != 0;
  return is_current && can_vnr;
}

Result<DiscInformation> parse_disc_information(std::span<const std::byte> response) {
  if (response.size() < kDiscInformationMinSize) {
    return too_short("READ DISC INFORMATION", kDiscInformationMinSize, response.size());
  }
  const auto last_track = static_cast<std::uint16_t>(
      (static_cast<std::uint16_t>(byte_at(response, kLastTrackMsbOffset)) << 8U) |
      byte_at(response, kLastTrackLsbOffset));
  const std::uint8_t status_bits = byte_at(response, kDiscStatusOffset);
  return DiscInformation{
      .status = disc_status_of(status_bits),
      .last_track = last_track,
      .last_session_complete = ((status_bits >> kLastSessionStateShift) & kLastSessionStateMask) ==
                               kLastSessionStateComplete};
}

Result<TrackInformation> parse_track_information(std::span<const std::byte> response) {
  if (response.size() < kTrackInformationMinSize) {
    return too_short("READ TRACK INFORMATION", kTrackInformationMinSize, response.size());
  }
  const std::uint8_t valid = byte_at(response, kValidBitsOffset);
  return TrackInformation{
      .track_start = scsi_be32(response, kTrackStartOffset),
      .track_size = scsi_be32(response, kTrackSizeOffset),
      .next_writable_address = scsi_be32(response, kNextWritableOffset),
      .last_recorded_address = scsi_be32(response, kLastRecordedOffset),
      .next_writable_valid = (valid & kNextWritableValidBit) != 0,
      .last_recorded_valid = (valid & kLastRecordedValidBit) != 0,
      .session = session_of(response),
      .free_blocks = scsi_be32(response, kFreeBlocksOffset),
  };
}

Result<FormatCapacity> parse_format_capacity(std::span<const std::byte> response) {
  if (response.size() < kFormatCapacitiesResponseSize) {
    return too_short("READ FORMAT CAPACITIES", kFormatCapacitiesResponseSize, response.size());
  }
  if (byte_at(response, kCapacityListLengthOffset) < kCapacityDescriptorSize) {
    return malformed_format_capacity("no capacity descriptor");
  }
  const std::optional<CapacityDescriptorType> type =
      descriptor_type_of(byte_at(response, kDescriptorTypeOffset));
  if (!type.has_value()) {
    return malformed_format_capacity("reserved descriptor type");
  }
  return FormatCapacity{.type = *type, .blocks = scsi_be32(response, kCapacityBlocksOffset)};
}

}  // namespace rurifs
