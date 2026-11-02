#ifndef BLURAYFS_DEVICE_MEDIA_INFO_HPP
#define BLURAYFS_DEVICE_MEDIA_INFO_HPP

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "blurayfs/common/result.hpp"
#include "blurayfs/common/types.hpp"

namespace blurayfs {

enum class MediaType : std::uint8_t {
  kBdRom,
  kBdR,
  kBdRe,
  kCd,
  kDvd,
  kHdDvd,
  kRemovableDisk,
  kUnknown,
};

[[nodiscard]] std::string_view to_string(MediaType type) noexcept;

enum class DiscStatus : std::uint8_t { kEmpty, kIncomplete, kFinalized, kOther };

[[nodiscard]] std::string_view to_string(DiscStatus status) noexcept;

struct MediaInfo {
  MediaType type = MediaType::kUnknown;
  DiscStatus status = DiscStatus::kOther;
  std::uint64_t total_blocks = 0;

  bool sequential_without_pow = false;
};

[[nodiscard]] bool may_have_unrecorded_area(const MediaInfo& media) noexcept;

// --- MMC 応答の解釈 -----------------------------------------------------------

struct Configuration {
  std::uint16_t current_profile = 0;
};

struct DiscInformation {
  DiscStatus status = DiscStatus::kOther;
  std::uint16_t last_track = 0;
  bool last_session_complete = false;
};

struct TrackInformation {
  Lba track_start = 0;
  std::uint64_t track_size = 0;
  Lba next_writable_address = 0;
  Lba last_recorded_address = 0;
  bool next_writable_valid = false;
  bool last_recorded_valid = false;
  std::uint16_t session = 0;
  std::uint64_t free_blocks = 0;
};

inline constexpr std::uint16_t kProfileBdRSequential = 0x0041;
inline constexpr std::uint16_t kFeatureRemovableMedium = 0x0003;
inline constexpr std::uint16_t kFeatureBdRPseudoOverwrite = 0x0038;

inline constexpr std::size_t kConfigurationHeaderSize = 8;
inline constexpr std::size_t kFeatureDescriptorHeaderSize = 4;
inline constexpr std::size_t kDiscInformationMinSize = 12;
inline constexpr std::size_t kTrackInformationMinSize = 32;

inline constexpr std::size_t kDiscInformationResponseSize = 34;
inline constexpr std::size_t kTrackInformationResponseSize = 36;

[[nodiscard]] MediaType media_type_of(std::uint16_t current_profile) noexcept;

[[nodiscard]] bool is_unsupported_media(MediaType type) noexcept;

[[nodiscard]] Result<Configuration> parse_configuration(std::span<const std::byte> response);

[[nodiscard]] Result<bool> parse_feature_current(std::span<const std::byte> response,
                                                 std::uint16_t feature);

[[nodiscard]] Result<bool> parse_removable_medium_load(std::span<const std::byte> response);

[[nodiscard]] Result<DiscInformation> parse_disc_information(std::span<const std::byte> response);

[[nodiscard]] Result<TrackInformation> parse_track_information(std::span<const std::byte> response);

}  // namespace blurayfs

#endif  // BLURAYFS_DEVICE_MEDIA_INFO_HPP
