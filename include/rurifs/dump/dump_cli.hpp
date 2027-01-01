#ifndef RURIFS_DUMP_DUMP_CLI_HPP
#define RURIFS_DUMP_DUMP_CLI_HPP

#include <memory>
#include <ostream>
#include <string>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/dump/reporter.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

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

[[nodiscard]] bool should_colorize(Format format, bool tty, bool no_color) noexcept;

struct FileTreeInputs {
  DeviceIoLock& lock;
  const RecordedRangeMap& range;
  Statistics& statistics;
  Logger& logger;
  const VolumeLayout& layout;
  const RecordedRangeMap* capacity_range = nullptr;
};

[[nodiscard]] Result<void> collect_file_tree(const FileTreeInputs& inputs,
                                             const DumpOptions& options, DumpResult& result);

class DumpCli {
 public:
  explicit DumpCli(DeviceOpener& opener) noexcept;

  [[nodiscard]] static Result<ParsedCommand> parse(int argc, const char* const* argv);

  static void write_usage(std::ostream& out);

  static void write_version(std::ostream& out);

  [[nodiscard]] int run(const DumpOptions& options, std::ostream& out, std::ostream& err);

 private:
  DeviceOpener& opener_;
};

}  // namespace rurifs

#endif  // RURIFS_DUMP_DUMP_CLI_HPP
