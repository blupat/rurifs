#include <iostream>
#include <memory>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/system_calls.hpp"
#include "rurifs/dump/dump_cli.hpp"

int main(int argc, char** argv) {
  const rurifs::Result<rurifs::ParsedCommand> command = rurifs::DumpCli::parse(argc, argv);
  const rurifs::ParsedCommand* parsed = command.value_or_null();
  if (parsed == nullptr) {
    const rurifs::Error& error = *command.error_if_failed();
    std::cerr << "rurifs-dump: " << error.detail << "\n\n";
    rurifs::DumpCli::write_usage(std::cerr);
    return rurifs::kExitFailure;
  }
  if (parsed->help_requested) {
    rurifs::DumpCli::write_usage(std::cout);
    return rurifs::kExitSuccess;
  }
  if (parsed->version_requested) {
    rurifs::DumpCli::write_version(std::cout);
    return rurifs::kExitSuccess;
  }
  rurifs::PosixSystemCalls calls;
  const std::unique_ptr<rurifs::DeviceOpener> opener = rurifs::make_device_opener(calls);
  rurifs::DumpCli cli(*opener);
  return cli.run(parsed->options, std::cout, std::cerr);
}
