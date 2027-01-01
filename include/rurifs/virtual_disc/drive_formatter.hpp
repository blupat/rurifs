#ifndef RURIFS_VIRTUAL_DISC_DRIVE_FORMATTER_HPP
#define RURIFS_VIRTUAL_DISC_DRIVE_FORMATTER_HPP

#include <cstdint>
#include <optional>

#include "rurifs/common/error.hpp"

namespace rurifs {

struct FormatPoll {
  enum class State : std::uint8_t {
    kIdle,
    kInProgress,
    kCompleted,
    kFailed,
  };

  State state = State::kIdle;
  std::uint16_t progress = 0;
  SenseData failure{};
};

class DriveFormatter {
 public:
  void start(std::uint32_t polls, std::optional<SenseData> failure);

  [[nodiscard]] bool in_progress() const noexcept;

  [[nodiscard]] FormatPoll poll();

 private:
  std::uint32_t polls_ = 0;
  std::uint32_t remaining_ = 0;
  bool running_ = false;
  std::optional<SenseData> failure_;
};

}  // namespace rurifs

#endif  // RURIFS_VIRTUAL_DISC_DRIVE_FORMATTER_HPP
