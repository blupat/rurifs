#ifndef RURIFS_FORMAT_DISC_FORMATTER_HPP
#define RURIFS_FORMAT_DISC_FORMATTER_HPP

#include <chrono>
#include <filesystem>
#include <optional>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/ready_waiter.hpp"
#include "rurifs/format/format_progress.hpp"

namespace rurifs {

class DiscFormatter {
 public:
  struct Config {
    bool force = false;
    std::filesystem::path random_source = "/dev/urandom";
  };

  static constexpr std::chrono::milliseconds kPollInterval{1000};

  DiscFormatter(DeviceIoLock& lock, WaitClock& clock, FormatProgress& progress, Logger& logger,
                Config config);

  [[nodiscard]] Result<void> format();

 private:
  [[nodiscard]] Result<std::optional<Error>> acquire_medium();
  [[nodiscard]] Result<void> run_stages(const std::optional<Error>& not_ready);
  [[nodiscard]] Result<MediaType> prepare_stages(const MediaInfo& media);
  [[nodiscard]] Result<MediaType> prepare_not_blank(const MediaInfo& media);
  [[nodiscard]] Result<bool> is_physical_format_only();
  void release_medium();
  [[nodiscard]] Result<CapacityDescriptorType> read_capacity_type();
  [[nodiscard]] Result<MediaType> run_physical_format();
  [[nodiscard]] Result<void> wait_for_physical_format(DeviceSession& session);
  [[nodiscard]] Result<void> run_logical_format(MediaType media);

  DeviceIoLock& lock_;
  WaitClock& clock_;
  FormatProgress& progress_;
  Logger& logger_;
  Config config_;
};

}  // namespace rurifs

#endif  // RURIFS_FORMAT_DISC_FORMATTER_HPP
