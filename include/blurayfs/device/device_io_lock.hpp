#ifndef BLURAYFS_DEVICE_DEVICE_IO_LOCK_HPP
#define BLURAYFS_DEVICE_DEVICE_IO_LOCK_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/device/media_info.hpp"
#include "blurayfs/device/medium_watch.hpp"
#include "blurayfs/device/optical_device.hpp"
#include "blurayfs/device/unit_attention_budget.hpp"

namespace blurayfs {

class DeviceIoLock;

struct LockWaitStats {
  std::uint64_t acquisitions = 0;
  std::uint64_t total_wait_us = 0;
  std::uint64_t max_wait_us = 0;
};

class DeviceSession {
 public:
  ~DeviceSession() = default;

  Result<void> test_unit_ready();

  Result<void> start_unit(bool load_medium);

  Result<void> eject_medium();

  Result<bool> can_load_medium();

  Result<void> prevent_medium_removal();

  Result<void> allow_medium_removal();

  Result<Capacity> read_capacity();

  Result<Configuration> get_configuration();

  Result<bool> get_feature_current(std::uint16_t feature);

  Result<DiscInformation> read_disc_information();

  Result<TrackInformation> read_track_information(std::uint16_t track);

  Result<std::size_t> read10(Lba lba, std::uint16_t block_count, std::span<std::byte> out);

  [[nodiscard]] std::uint32_t max_transfer_blocks() const;

 private:
  friend class DeviceIoLock;

  DeviceSession(OpticalDevice& device, Statistics& statistics, std::unique_lock<std::mutex> held,
                MediumWatch& medium, std::uint32_t unit_attention_retry_limit,
                std::chrono::milliseconds timeout,
                std::chrono::milliseconds start_stop_unit_timeout);

  Result<CommandOutcome> issue(std::span<const std::byte> cdb, DataBuffer& data,
                               std::optional<Lba> lba);
  Result<CommandOutcome> issue(std::span<const std::byte> cdb, DataBuffer& data,
                               std::optional<Lba> lba, std::chrono::milliseconds timeout);
  Result<CommandOutcome> issue_within_budget(std::span<const std::byte> cdb, DataBuffer& data,
                                             std::optional<Lba> lba,
                                             std::chrono::milliseconds timeout);

  [[nodiscard]] Error failure_from(const SenseData& sense, std::optional<Lba> lba);

  [[nodiscard]] Result<void> prepare_retry(std::span<const std::byte> cdb, const SenseData& sense,
                                           std::optional<Lba> lba);

  [[nodiscard]] Result<void> reestablish_after_reset(std::span<const std::byte> cdb,
                                                     const SenseData& sense);

  OpticalDevice& device_;
  Statistics& statistics_;
  std::unique_lock<std::mutex> held_;
  MediumWatch& medium_;
  UnitAttentionBudget ua_budget_;
  std::chrono::milliseconds timeout_;
  std::chrono::milliseconds start_stop_unit_timeout_;
};

class DeviceIoLock {
 public:
  struct Config {
    std::uint32_t unit_attention_retry_limit = 4;

    std::chrono::milliseconds timeout{30000};

    std::chrono::milliseconds start_stop_unit_timeout{120000};
  };

  DeviceIoLock(OpticalDevice& device, Statistics& statistics, Logger& logger);
  DeviceIoLock(OpticalDevice& device, Statistics& statistics, Logger& logger, Config config);

  [[nodiscard]] DeviceSession begin_session(std::string_view purpose);

  [[nodiscard]] LockWaitStats wait_statistics() const;

  [[nodiscard]] MediumWatch& medium() noexcept;

 private:
  void record_wait(std::uint64_t waited_us, std::string_view purpose);

  OpticalDevice& device_;
  Statistics& statistics_;
  Logger& logger_;
  Config config_;
  std::mutex device_mutex_;
  mutable std::mutex stats_mutex_;
  LockWaitStats wait_stats_;
  MediumWatch medium_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_DEVICE_DEVICE_IO_LOCK_HPP
