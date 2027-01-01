#ifndef RURIFS_BLOCK_CHUNK_HPP
#define RURIFS_BLOCK_CHUNK_HPP

#include <cstddef>
#include <cstdint>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"

namespace rurifs {

struct Chunk {
  Lba start_lba = 0;
  std::uint64_t block_count = 0;

  [[nodiscard]] std::uint64_t byte_length() const noexcept {
    return block_count * kLogicalBlockSize;
  }
};

class ChunkSize {
 public:
  [[nodiscard]] static ChunkSize from_bytes(std::size_t bytes) noexcept;

  [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }

 private:
  explicit ChunkSize(std::size_t bytes) noexcept : bytes_(bytes) {}

  std::size_t bytes_;
};

class TransferUnit {
 public:
  [[nodiscard]] static Result<TransferUnit> create(ChunkSize chunk,
                                                   std::uint32_t max_transfer_blocks);

  [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }

  [[nodiscard]] std::uint16_t blocks() const noexcept {
    return static_cast<std::uint16_t>(bytes_ / kLogicalBlockSize);
  }

 private:
  explicit TransferUnit(std::size_t bytes) noexcept : bytes_(bytes) {}

  std::size_t bytes_;
};

}  // namespace rurifs

#endif  // RURIFS_BLOCK_CHUNK_HPP
