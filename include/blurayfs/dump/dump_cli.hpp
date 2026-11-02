#ifndef BLURAYFS_DUMP_DUMP_CLI_HPP
#define BLURAYFS_DUMP_DUMP_CLI_HPP

#include <memory>
#include <ostream>
#include <string>

#include "blurayfs/block/recorded_range_map.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/optical_device.hpp"
#include "blurayfs/device/system_calls.hpp"
#include "blurayfs/dump/reporter.hpp"
#include "blurayfs/udf/volume_probe.hpp"

namespace blurayfs {

inline constexpr int kExitSuccess = 0;

inline constexpr int kExitFailure = 1;

inline constexpr int kExitParseFailures = 3;

inline constexpr std::uint32_t kMaxHexdumpBlocks = 128;

inline constexpr std::size_t kMaxRecordedFailures = 64;

struct ParsedCommand {
  DumpOptions options;
  bool help_requested = false;
  bool version_requested = false;
};

[[nodiscard]] bool is_block_device_path(const std::string& path);

[[nodiscard]] bool should_colorize(Format format, bool tty, bool no_color) noexcept;

struct FileTreeInputs {
  DeviceIoLock& lock;
  const RecordedRangeMap& range;
  Statistics& statistics;
  Logger& logger;
  const VolumeLayout& layout;
};

[[nodiscard]] Result<void> collect_file_tree(const FileTreeInputs& inputs,
                                             const DumpOptions& options, DumpResult& result);

class DumpCli {
 public:
  using DeviceDetector = bool (*)(const std::string&);

  explicit DumpCli(SystemCalls& calls) noexcept;

  DumpCli(SystemCalls& calls, DeviceDetector detect_device) noexcept;

  [[nodiscard]] static Result<ParsedCommand> parse(int argc, const char* const* argv);

  static void write_usage(std::ostream& out);

  static void write_version(std::ostream& out);

  [[nodiscard]] int run(const DumpOptions& options, std::ostream& out, std::ostream& err);

 private:
  [[nodiscard]] Result<std::unique_ptr<OpticalDevice>> open_target(const DumpOptions& options,
                                                                   TargetKind kind);

  [[nodiscard]] Result<std::unique_ptr<OpticalDevice>> open_device(const DumpOptions& options);

  SystemCalls& calls_;
  DeviceDetector detect_device_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_DUMP_DUMP_CLI_HPP
