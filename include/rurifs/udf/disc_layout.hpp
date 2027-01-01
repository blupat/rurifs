#ifndef RURIFS_UDF_DISC_LAYOUT_HPP
#define RURIFS_UDF_DISC_LAYOUT_HPP

#include <cstdint>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/media_info.hpp"

namespace rurifs {

struct DiscLayout {
  MediaType media = MediaType::kUnknown;
  std::uint64_t total_blocks = 0;
  std::uint16_t udf_revision = 0;
  std::uint32_t access_type = 0;
  Lba metadata_start = 0;
  Lba data_start = 0;
  std::uint32_t partition_blocks = 0;
  std::uint32_t space_bitmap_blocks = 0;
  std::uint32_t metadata_file_block = 0;
  std::uint32_t metadata_mirror_block = 0;
  std::uint32_t metadata_bitmap_block = 0;
  std::uint32_t metadata_bitmap_sbd_block = 0;
  std::uint32_t metadata_extent_block = 0;
  std::uint32_t metadata_extent_blocks = 0;
  std::vector<Lba> track_splits;
};

inline constexpr Lba kPartitionStart = 288;
inline constexpr std::uint64_t kTailBlocks = 288;

[[nodiscard]] Result<DiscLayout> compute_disc_layout(MediaType media, std::uint64_t total_blocks);

// データの範囲の先頭 (partition の中のブロック番号)。配置を計算できない大きさなら 0
[[nodiscard]] std::uint32_t data_start_block_of(MediaType media, std::uint64_t total_blocks);

}  // namespace rurifs

#endif  // RURIFS_UDF_DISC_LAYOUT_HPP
