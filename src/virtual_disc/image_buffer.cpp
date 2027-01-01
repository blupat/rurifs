#include "rurifs/virtual_disc/image_buffer.hpp"

#include <sys/mman.h>

#include <cstddef>
#include <span>

namespace rurifs {

ImageBuffer::ImageBuffer(std::size_t size) {
  if (size == 0) {
    return;
  }
  void* mapped = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mapped == MAP_FAILED) {
    return;
  }
  data_ = std::unique_ptr<std::byte, ImageUnmapper>(static_cast<std::byte*>(mapped),
                                                    ImageUnmapper{size});
}

std::size_t ImageBuffer::size() const noexcept {
  return data_ == nullptr ? 0 : data_.get_deleter().size;
}

std::span<std::byte> ImageBuffer::bytes() noexcept { return {data_.get(), size()}; }

std::span<const std::byte> ImageBuffer::bytes() const noexcept { return {data_.get(), size()}; }

void ImageUnmapper::operator()(std::byte* data) const noexcept { ::munmap(data, size); }

}  // namespace rurifs
