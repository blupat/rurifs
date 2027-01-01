#include "rurifs/virtual_disc/drive_write_buffer.hpp"

#include <iterator>
#include <utility>

namespace rurifs {

std::vector<BufferedExtent> DriveWriteBuffer::accept(Lba lba, std::span<const std::byte> data) {
  std::vector<BufferedExtent> ready;
  if (!pending_.empty() && lba != pending_end()) {
    ready.push_back(take_all());
  }
  if (pending_.empty()) {
    start_ = lba;
  }
  pending_.insert(pending_.end(), data.begin(), data.end());

  std::optional<BufferedExtent> complete = take_complete_ecc_blocks();
  if (complete.has_value()) {
    ready.push_back(std::move(*complete));
  }
  return ready;
}

std::optional<BufferedExtent> DriveWriteBuffer::drain() {
  if (pending_.empty()) {
    return std::nullopt;
  }
  return take_all();
}

std::optional<Lba> DriveWriteBuffer::pending_start() const noexcept {
  if (pending_.empty()) {
    return std::nullopt;
  }
  return start_;
}

Lba DriveWriteBuffer::pending_end() const noexcept {
  return start_ + (pending_.size() / kLogicalBlockSize);
}

BufferedExtent DriveWriteBuffer::take_all() {
  BufferedExtent extent{.start = start_, .data = std::move(pending_)};
  pending_.clear();
  return extent;
}

std::optional<BufferedExtent> DriveWriteBuffer::take_complete_ecc_blocks() {
  const Lba end = pending_end();
  const Lba boundary = end - (end % kLogicalBlocksPerEccBlock);
  if (boundary <= start_) {
    return std::nullopt;
  }
  const auto split = std::next(
      pending_.begin(),
      static_cast<std::ptrdiff_t>(static_cast<std::size_t>(boundary - start_) * kLogicalBlockSize));
  BufferedExtent extent{.start = start_, .data = std::vector<std::byte>(pending_.begin(), split)};
  pending_.erase(pending_.begin(), split);
  start_ = boundary;
  return extent;
}

}  // namespace rurifs
