#ifndef RURIFS_FORMAT_FORMAT_CLI_HPP
#define RURIFS_FORMAT_FORMAT_CLI_HPP

#include <memory>
#include <ostream>
#include <string>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/optical_device.hpp"
#include "rurifs/device/ready_waiter.hpp"

namespace rurifs {

inline constexpr int kFormatExitSuccess = 0;

inline constexpr int kFormatExitFailure = 1;

struct FormatOptions {
  std::string target;
  bool force = false;
};

struct ParsedFormatCommand {
  FormatOptions options;
  bool help_requested = false;
  bool version_requested = false;
};

class FormatCli {
 public:
  FormatCli(DeviceOpener& opener, WaitClock& clock, Logger& logger) noexcept;

  [[nodiscard]] static Result<ParsedFormatCommand> parse(int argc, const char* const* argv);

  static void write_usage(std::ostream& out);

  static void write_version(std::ostream& out);

  [[nodiscard]] int run(const FormatOptions& options, std::ostream& out, std::ostream& err,
                        bool is_interactive);

 private:
  DeviceOpener& opener_;
  WaitClock& clock_;
  Logger& logger_;
};

}  // namespace rurifs

#endif  // RURIFS_FORMAT_FORMAT_CLI_HPP
