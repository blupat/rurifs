#include <iostream>

#include "blurayfs/common/error.hpp"
#include "blurayfs/common/result.hpp"
#include "blurayfs/device/system_calls.hpp"
#include "blurayfs/dump/dump_cli.hpp"

int main(int argc, char** argv) {
  const blurayfs::Result<blurayfs::ParsedCommand> command = blurayfs::DumpCli::parse(argc, argv);
  const blurayfs::ParsedCommand* parsed = command.value_or_null();
  if (parsed == nullptr) {
    const blurayfs::Error& error = *command.error_if_failed();
    std::cerr << "blurayfs-dump: " << error.detail << "\n\n";
    blurayfs::DumpCli::write_usage(std::cerr);
    return blurayfs::kExitFailure;
  }
  if (parsed->help_requested) {
    blurayfs::DumpCli::write_usage(std::cout);
    return blurayfs::kExitSuccess;
  }
  if (parsed->version_requested) {
    blurayfs::DumpCli::write_version(std::cout);
    return blurayfs::kExitSuccess;
  }
  blurayfs::PosixSystemCalls calls;
  blurayfs::DumpCli cli(calls);
  return cli.run(parsed->options, std::cout, std::cerr);
}
