#ifndef RURIFS_VIRTUAL_DISC_IMAGE_BUFFER_HPP
#define RURIFS_VIRTUAL_DISC_IMAGE_BUFFER_HPP

#include <cstddef>
#include <memory>
#include <span>

namespace rurifs {

struct ImageUnmapper {
  std::size_t size = 0;
  void operator()(std::byte* data) const noexcept;
};

class ImageBuffer {
 public:
  ImageBuffer() noexcept = default;
  explicit ImageBuffer(std::size_t size);

  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] std::span<std::byte> bytes() noexcept;
  [[nodiscard]] std::span<const std::byte> bytes() const noexcept;

 private:
  std::unique_ptr<std::byte, ImageUnmapper> data_;
};

}  // namespace rurifs

#endif  // RURIFS_VIRTUAL_DISC_IMAGE_BUFFER_HPP
