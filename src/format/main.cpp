#include <unistd.h>

#include <iostream>
#include <memory>

#include "rurifs/common/error.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/ready_waiter.hpp"
#include "rurifs/device/system_calls.hpp"
#include "rurifs/format/format_cli.hpp"

int main(int argc, char** argv) {
  const rurifs::Result<rurifs::ParsedFormatCommand> command = rurifs::FormatCli::parse(argc, argv);
  const rurifs::ParsedFormatCommand* parsed = command.value_or_null();
  if (parsed == nullptr) {
    const rurifs::Error& error = *command.error_if_failed();
    std::cerr << "rurifs-format: " << error.detail << "\n\n";
    rurifs::FormatCli::write_usage(std::cerr);
    return rurifs::kFormatExitFailure;
  }
  if (parsed->help_requested) {
    rurifs::FormatCli::write_usage(std::cout);
    return rurifs::kFormatExitSuccess;
  }
  if (parsed->version_requested) {
    rurifs::FormatCli::write_version(std::cout);
    return rurifs::kFormatExitSuccess;
  }
  rurifs::Logger logger;
  logger.add_sink(rurifs::make_default_sink(/*foreground=*/true));
  rurifs::PosixSystemCalls calls;
  rurifs::SteadyWaitClock clock;
  const std::unique_ptr<rurifs::DeviceOpener> opener = rurifs::make_device_opener(calls);
  rurifs::FormatCli cli(*opener, clock, logger);
  return cli.run(parsed->options, std::cout, std::cerr, ::isatty(STDOUT_FILENO) == 1);
}
