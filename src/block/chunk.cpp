#include "blurayfs/block/chunk.hpp"

#include <algorithm>

#include "blurayfs/common/error.hpp"

namespace blurayfs {

ChunkSize ChunkSize::from_bytes(std::size_t bytes) noexcept {
  const std::size_t aligned = (bytes / kEccBlockSize) * kEccBlockSize;
  return ChunkSize(std::max<std::size_t>(aligned, kEccBlockSize));
}

Result<TransferUnit> TransferUnit::create(ChunkSize chunk, std::uint32_t max_transfer_blocks) {
  const std::size_t device_limit =
      static_cast<std::size_t>(max_transfer_blocks) * kLogicalBlockSize;
  const std::size_t candidate = std::min(chunk.bytes(), device_limit);
  const std::size_t aligned = (candidate / kEccBlockSize) * kEccBlockSize;
  if (aligned == 0) {
    return Error{.code = ErrorCode::kUnsupportedDevice,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the drive cannot transfer a whole ECC block in one command"};
  }
  return TransferUnit(aligned);
}

}  // namespace blurayfs
