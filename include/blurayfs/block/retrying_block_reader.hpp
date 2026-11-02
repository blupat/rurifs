#ifndef BLURAYFS_BLOCK_RETRYING_BLOCK_READER_HPP
#define BLURAYFS_BLOCK_RETRYING_BLOCK_READER_HPP

#include <chrono>
#include <cstdint>
#include <span>

#include "blurayfs/block/block_read_outcome.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/device/device_io_lock.hpp"

namespace blurayfs {

class RetryingBlockReader {
 public:
  struct Config {
    std::uint32_t retry_limit = 3;
    std::chrono::milliseconds initial_backoff{50};
    std::chrono::milliseconds max_backoff{2000};
  };

  using Sleeper = void (*)(std::chrono::milliseconds);

  static void sleep_for(std::chrono::milliseconds duration);

  RetryingBlockReader(Statistics& statistics, Logger& logger, Config config, Sleeper sleeper);

  [[nodiscard]] Result<BlockReadOutcome> read(DeviceSession& session, Lba lba,
                                              std::uint16_t block_count, std::span<std::byte> out);

 private:
  void log_failure(Lba lba, const Error& error) const;

  Statistics& statistics_;
  Logger& logger_;
  Config config_;
  Sleeper sleeper_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_BLOCK_RETRYING_BLOCK_READER_HPP
