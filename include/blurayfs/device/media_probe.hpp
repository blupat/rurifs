#ifndef BLURAYFS_DEVICE_MEDIA_PROBE_HPP
#define BLURAYFS_DEVICE_MEDIA_PROBE_HPP

#include <cstdint>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/media_info.hpp"

namespace blurayfs {

[[nodiscard]] Result<MediaInfo> identify_media(DeviceSession& session, Logger& logger);

[[nodiscard]] Result<MediaInfo> identify_media(DeviceIoLock& lock, Logger& logger);

[[nodiscard]] Result<std::uint64_t> count_free_blocks(DeviceSession& session);

}  // namespace blurayfs

#endif  // BLURAYFS_DEVICE_MEDIA_PROBE_HPP
