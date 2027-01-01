#ifndef RURIFS_VIRTUAL_DISC_IMAGE_FILE_HPP
#define RURIFS_VIRTUAL_DISC_IMAGE_FILE_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/virtual_disc/image_buffer.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"

namespace rurifs {

[[nodiscard]] Result<ImageBuffer> load_image_file(const std::filesystem::path& path);

enum class ImageAccess : std::uint8_t {
  kReadOnly,
  kReadWrite,
};

[[nodiscard]] Result<std::unique_ptr<ImageOpticalDevice>> open_image_device(
    const std::filesystem::path& image, ImageAccess access,
    std::chrono::milliseconds write_delay = std::chrono::milliseconds{0},
    std::optional<std::uint64_t> kill_after_writes = std::nullopt);

class ImageFileWriter final : public RecordSink {
 public:
  explicit ImageFileWriter(std::filesystem::path image);

  [[nodiscard]] Result<void> recorded(Lba start, std::span<const std::byte> data,
                                      const MediaProfile& media) override;

 private:
  [[nodiscard]] Result<void> write_extent(Lba start, std::span<const std::byte> data) const;
  [[nodiscard]] Result<void> write_state(const MediaProfile& media) const;

  std::filesystem::path image_;
};

}  // namespace rurifs

#endif  // RURIFS_VIRTUAL_DISC_IMAGE_FILE_HPP
