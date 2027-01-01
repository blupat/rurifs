#ifndef RURIFS_DEVICE_DEVICE_IO_LOCK_HPP
#define RURIFS_DEVICE_DEVICE_IO_LOCK_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/cached_writes.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/medium_watch.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/recovered_blocks.hpp"
#include "rurifs/device/sense_data.hpp"
#include "rurifs/device/unit_attention_budget.hpp"

namespace rurifs {

class DeviceIoLock;

enum class WriteStyle : std::uint8_t { kNormal, kStreaming, kVnr };

struct LockWaitStats {
  std::uint64_t acquisitions = 0;
  std::uint64_t total_wait_us = 0;
  std::uint64_t max_wait_us = 0;
};

class DeviceSession {
 public:
  ~DeviceSession() = default;

  [[nodiscard]] RecoveredBlocks& recovered() noexcept;

  Result<void> test_unit_ready();

  Result<void> start_unit(bool load_medium);

  Result<void> eject_medium();

  Result<bool> can_load_medium();

  Result<bool> can_stream_write();

  Result<bool> can_vnr_write();

  Result<void> prevent_medium_removal();

  Result<void> allow_medium_removal();

  Result<Capacity> read_capacity();

  Result<Configuration> get_configuration();

  Result<bool> get_feature_current(std::uint16_t feature);

  Result<DiscInformation> read_disc_information();

  Result<TrackInformation> read_track_information(std::uint16_t track);

  Result<std::size_t> read10(Lba lba, std::uint16_t block_count, std::span<std::byte> out);

  Result<std::size_t> read10_from_medium(Lba lba, std::uint16_t block_count,
                                         std::span<std::byte> out);

  Result<void> write12(Lba lba, std::span<const std::byte> data);

  Result<void> write12_streaming(Lba lba, std::span<const std::byte> data);

  Result<void> write12_vnr(Lba lba, std::span<const std::byte> data);

  Result<void> synchronize_cache();

  Result<void> reserve_track(Lba lba);

  Result<void> format_unit();

  Result<DriveSense> request_sense();

  Result<FormatCapacity> read_format_capacities();

  [[nodiscard]] std::uint32_t max_transfer_blocks() const;

 private:
  friend class DeviceIoLock;

  DeviceSession(OpticalDevice& device, Statistics& statistics, std::unique_lock<std::mutex> held,
                MediumWatch& medium, std::uint32_t unit_attention_retry_limit,
                std::chrono::milliseconds timeout,
                std::chrono::milliseconds start_stop_unit_timeout, RecoveredBlocks& recovered,
                CachedWrites& cached_writes);

  [[nodiscard]] Result<void> check_read(Lba lba, std::uint16_t block_count,
                                        std::size_t out_bytes) const;
  Result<std::size_t> read_blocks(Lba lba, std::uint16_t block_count, std::span<std::byte> out,
                                  bool force_unit_access);
  Result<void> write_blocks(Lba lba, std::span<const std::byte> data, WriteStyle style);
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
  RecoveredBlocks& recovered_;
  CachedWrites& cached_writes_;
};

class DeviceIoLock {
 public:
  struct Config {
    std::uint32_t unit_attention_retry_limit = 8;

    std::chrono::milliseconds timeout{120000};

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
  RecoveredBlocks recovered_;
  CachedWrites cached_writes_;
};

}  // namespace rurifs

#endif  // RURIFS_DEVICE_DEVICE_IO_LOCK_HPP
