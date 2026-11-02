#include "blurayfs/device/media_probe.hpp"

#include <source_location>
#include <string>
#include <string_view>

#include "blurayfs/common/error.hpp"

namespace blurayfs {
namespace {

void warn_and_continue(Logger& logger, std::string_view command, const Error& error) {
  if (!logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "media identification: ";
  message.append(command);
  message.append(" failed, continuing without it: ");
  message.append(to_string(error.code));
  logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

bool pseudo_overwrite_current(DeviceSession& session, Logger& logger) {
  Result<bool> current = session.get_feature_current(kFeatureBdRPseudoOverwrite);
  const bool* value = current.value_or_null();
  if (value == nullptr) {
    warn_and_continue(logger, "GET CONFIGURATION (Pseudo-Overwrite)", *current.error_if_failed());
    return false;
  }
  return *value;
}

}  // namespace

Result<MediaInfo> identify_media(DeviceSession& session, Logger& logger) {
  MediaInfo media;

  Result<Configuration> configuration = session.get_configuration();
  const Configuration* configuration_value = configuration.value_or_null();
  if (configuration_value == nullptr) {
    warn_and_continue(logger, "GET CONFIGURATION", *configuration.error_if_failed());
  } else {
    media.type = media_type_of(configuration_value->current_profile);
    if (configuration_value->current_profile == kProfileBdRSequential) {
      media.sequential_without_pow = !pseudo_overwrite_current(session, logger);
    }
  }

  Result<DiscInformation> disc = session.read_disc_information();
  const DiscInformation* disc_value = disc.value_or_null();
  if (disc_value == nullptr) {
    warn_and_continue(logger, "READ DISC INFORMATION", *disc.error_if_failed());
  } else {
    media.status = disc_value->status;
  }

  Result<Capacity> capacity = session.read_capacity();
  const Capacity* capacity_value = capacity.value_or_null();
  if (capacity_value == nullptr) {
    if (media.status == DiscStatus::kEmpty) {
      return media;
    }
    return *capacity.error_if_failed();
  }
  media.total_blocks = static_cast<std::uint64_t>(capacity_value->last_lba) + 1;

  return media;
}

Result<MediaInfo> identify_media(DeviceIoLock& lock, Logger& logger) {
  DeviceSession session = lock.begin_session("media");
  return identify_media(session, logger);
}

Result<std::uint64_t> count_free_blocks(DeviceSession& session) {
  Result<DiscInformation> disc = session.read_disc_information();
  const DiscInformation* disc_value = disc.value_or_null();
  if (disc_value == nullptr) {
    return *disc.error_if_failed();
  }

  std::uint64_t free_blocks = 0;
  // 16 ビットの変数では last_track が 65535 のとき一周して終わらない。
  for (std::uint32_t number = 1; number <= disc_value->last_track; ++number) {
    Result<TrackInformation> track =
        session.read_track_information(static_cast<std::uint16_t>(number));
    const TrackInformation* track_value = track.value_or_null();
    if (track_value == nullptr) {
      return *track.error_if_failed();
    }
    free_blocks += track_value->free_blocks;
  }
  return free_blocks;
}

}  // namespace blurayfs
