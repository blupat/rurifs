#ifndef RURIFS_UDF_FORMAT_SUPPORT_HPP
#define RURIFS_UDF_FORMAT_SUPPORT_HPP

#include <cstdint>
#include <string_view>

#include "rurifs/device/media_info.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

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

enum class WriteSupport : std::uint8_t {
  kWritable,
  kFinalizedDisc,
  kUnsupportedWriteMedium,
  kDriveCannotWrite,
  kWriteProtected,
  kIntegrityNotClosed,
  kNewerWriteRevision,
  kIntegrityNotUpdatable,
  kNotOverwritable,
  kNoUnallocatedSpaceBitmap,
  kNoMetadataBitmap,
  kUnmaintainedSpaceStructure,
  kDuplicatedMetadata,
  kUniqueIdMapping,
  kNamedStreams,
};

struct TreeWriteFacts {
  bool has_unique_id_mapping = false;
  bool has_named_streams = false;
  bool is_using_mirror = false;
};

inline constexpr std::string_view kRurifsImplementationIdentifier = "*rurifs";

[[nodiscard]] std::string_view to_string(WriteSupport support) noexcept;

// rurifs が Open にしたままの LVID か
[[nodiscard]] bool is_left_open_by_rurifs(const LvidState& integrity) noexcept;

[[nodiscard]] WriteSupport classify_write_support(const VolumeLayout& layout,
                                                  const MediaInfo& media,
                                                  const EntityId& file_set_domain,
                                                  const TreeWriteFacts& tree,
                                                  const WriteFeatures& drive);

}  // namespace rurifs

#endif  // RURIFS_UDF_FORMAT_SUPPORT_HPP
