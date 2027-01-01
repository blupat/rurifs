#include "rurifs/udf/disc_layout.hpp"

#include <cstdint>
#include <optional>
#include <string>

#include "rurifs/common/error.hpp"
#include "rurifs/udf/descriptor.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kBlocksPerCluster = kLogicalBlocksPerEccBlock;
constexpr std::uint64_t kTotalBlocksLimit = std::uint64_t{1} << 32U;
constexpr Lba kMetadataStart = 25600;
constexpr Lba kDataStart = 549888;
constexpr std::uint64_t kMinTotalBlocks = kDataStart + kTailBlocks + (2 * kBlocksPerCluster);
constexpr std::uint64_t kSpaceBitmapHeaderBytes = SpaceBitmapDescriptor::kHeaderSize;
constexpr std::uint64_t kBitsPerByte = 8;

constexpr std::uint16_t kUdfRevisionBdR = 0x0260;
constexpr std::uint16_t kUdfRevisionBdRe = 0x0250;
constexpr std::uint32_t kAccessTypePseudoOverwritable = 0;
constexpr std::uint32_t kAccessTypeOverwritable = 4;
constexpr std::uint32_t kBdRMetadataExtentBlocks = 32;
constexpr std::uint32_t kBdReMetadataExtentBlocks = 512;

Error invalid_layout(std::string detail) {
  return Error{.code = ErrorCode::kInvalidOption,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

std::uint64_t round_down_to_cluster(std::uint64_t blocks) noexcept {
  return blocks / kBlocksPerCluster * kBlocksPerCluster;
}

std::uint64_t round_up_to_cluster(std::uint64_t blocks) noexcept {
  return round_down_to_cluster(blocks + kBlocksPerCluster - 1);
}

std::uint32_t partition_block_of(Lba lba) noexcept {
  return static_cast<std::uint32_t>(lba - kPartitionStart);
}

void lay_out_bd_r(DiscLayout& layout) {
  const std::uint32_t first = partition_block_of(layout.metadata_start);
  layout.udf_revision = kUdfRevisionBdR;
  layout.access_type = kAccessTypePseudoOverwritable;
  layout.metadata_file_block = first;
  layout.metadata_mirror_block = first + kBlocksPerCluster;
  layout.metadata_extent_block = first + (2 * kBlocksPerCluster);
  layout.metadata_extent_blocks = kBdRMetadataExtentBlocks;
  layout.metadata_bitmap_block = PartitionMapRecord::kUnspecifiedMetadataBitmapLocation;
  layout.track_splits = {layout.metadata_start, layout.data_start,
                         layout.total_blocks - kTailBlocks};
}

void lay_out_bd_re(DiscLayout& layout) {
  const std::uint64_t bitmap_bytes =
      kSpaceBitmapHeaderBytes + (layout.partition_blocks / kBitsPerByte);
  const std::uint64_t bitmap_blocks = (bitmap_bytes + kLogicalBlockSize - 1) / kLogicalBlockSize;
  const auto unit = static_cast<std::uint32_t>(round_up_to_cluster(bitmap_blocks));
  layout.udf_revision = kUdfRevisionBdRe;
  layout.access_type = kAccessTypeOverwritable;
  layout.space_bitmap_blocks = unit;
  layout.metadata_file_block = unit;
  layout.metadata_bitmap_block = unit + 1;
  layout.metadata_bitmap_sbd_block = unit + kBlocksPerCluster;
  layout.metadata_extent_block = partition_block_of(layout.metadata_start);
  layout.metadata_extent_blocks = kBdReMetadataExtentBlocks;
  layout.metadata_mirror_block = layout.partition_blocks - kBlocksPerCluster;
}

}  // namespace

Result<DiscLayout> compute_disc_layout(MediaType media, std::uint64_t total_blocks) {
  if (media != MediaType::kBdR && media != MediaType::kBdRe) {
    return invalid_layout("only BD-R and BD-RE can be formatted");
  }
  if (total_blocks < kMinTotalBlocks || total_blocks >= kTotalBlocksLimit) {
    return invalid_layout("capacity is out of range: " + std::to_string(total_blocks));
  }
  if (total_blocks % kBlocksPerCluster != 0) {
    return invalid_layout("capacity is not a multiple of the cluster");
  }

  DiscLayout layout;
  layout.media = media;
  layout.total_blocks = total_blocks;
  layout.partition_blocks =
      static_cast<std::uint32_t>(total_blocks - kPartitionStart - kTailBlocks);
  layout.metadata_start = kMetadataStart;
  layout.data_start = kDataStart;
  if (media == MediaType::kBdR) {
    lay_out_bd_r(layout);
  } else {
    lay_out_bd_re(layout);
  }
  return layout;
}

std::uint32_t data_start_block_of(MediaType media, std::uint64_t total_blocks) {
  const Result<DiscLayout> layout = compute_disc_layout(media, total_blocks);
  const DiscLayout* planned = layout.value_or_null();
  if (planned == nullptr) {
    return 0;
  }
  return static_cast<std::uint32_t>(planned->data_start - kPartitionStart);
}

}  // namespace rurifs
