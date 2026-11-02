#ifndef BLURAYFS_UDF_FORMAT_SUPPORT_HPP
#define BLURAYFS_UDF_FORMAT_SUPPORT_HPP

#include <cstdint>
#include <string_view>

#include "blurayfs/device/media_info.hpp"
#include "blurayfs/udf/volume_probe.hpp"

namespace blurayfs {

enum class FormatSupport : std::uint8_t {
  kSupported,
  kUnsupportedMedia,
  kBlankMedium,
  kNotUdf,
  kNoAnchor,
  kForeignDomain,
  kVirtualPartition,
  kSparablePartition,
  kNoMetadataPartition,
};

[[nodiscard]] std::string_view to_string(FormatSupport support) noexcept;

[[nodiscard]] FormatSupport classify_format(const VolumeLayout& layout, const MediaInfo& media);

}  // namespace blurayfs

#endif  // BLURAYFS_UDF_FORMAT_SUPPORT_HPP
