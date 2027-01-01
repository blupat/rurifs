#ifndef RURIFS_VIRTUAL_DISC_DRIVE_WRITE_BUFFER_HPP
#define RURIFS_VIRTUAL_DISC_DRIVE_WRITE_BUFFER_HPP

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "rurifs/common/types.hpp"

namespace rurifs {

struct BufferedExtent {
  Lba start = 0;
  std::vector<std::byte> data;
};

class DriveWriteBuffer {
 public:
  [[nodiscard]] std::vector<BufferedExtent> accept(Lba lba, std::span<const std::byte> data);

  [[nodiscard]] std::optional<BufferedExtent> drain();

  [[nodiscard]] std::optional<Lba> pending_start() const noexcept;

 private:
  [[nodiscard]] Lba pending_end() const noexcept;

  [[nodiscard]] BufferedExtent take_all();

  [[nodiscard]] std::optional<BufferedExtent> take_complete_ecc_blocks();

  Lba start_ = 0;
  std::vector<std::byte> pending_;
};

}  // namespace rurifs

#endif  // RURIFS_VIRTUAL_DISC_DRIVE_WRITE_BUFFER_HPP
