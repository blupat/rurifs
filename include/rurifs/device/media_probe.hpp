#ifndef RURIFS_DEVICE_MEDIA_PROBE_HPP
#define RURIFS_DEVICE_MEDIA_PROBE_HPP

#include <cstdint>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"

namespace rurifs {

[[nodiscard]] MediaInfo identify_profile(DeviceIoLock& lock, Logger& logger);

[[nodiscard]] Result<MediaInfo> identify_media(DeviceSession& session, Logger& logger);

[[nodiscard]] Result<MediaInfo> identify_media(DeviceIoLock& lock, Logger& logger);

[[nodiscard]] Result<std::uint64_t> count_free_blocks(DeviceSession& session);

[[nodiscard]] WriteFeatures identify_write_features(DeviceSession& session, Logger& logger);

}  // namespace rurifs

#endif  // RURIFS_DEVICE_MEDIA_PROBE_HPP
