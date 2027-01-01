#include <iostream>

#include "rurifs/common/error.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/socket_calls.hpp"
#include "rurifs/umount/umount_calls.hpp"
#include "rurifs/umount/umount_cli.hpp"

int main(int argc, char** argv) {
  const rurifs::Result<rurifs::ParsedUmountCommand> command = rurifs::UmountCli::parse(argc, argv);
  const rurifs::ParsedUmountCommand* parsed = command.value_or_null();
  if (parsed == nullptr) {
    std::cerr << "rurifs-umount: " << command.error_if_failed()->detail << "\n\n";
    rurifs::UmountCli::write_usage(std::cerr);
    return rurifs::kUmountExitNotUnmounted;
  }
  if (parsed->help_requested) {
    rurifs::UmountCli::write_usage(std::cout);
    return rurifs::kUmountExitSuccess;
  }
  if (parsed->version_requested) {
    rurifs::UmountCli::write_version(std::cout);
    return rurifs::kUmountExitSuccess;
  }
  rurifs::PosixSocketCalls sockets;
  rurifs::PosixUmountCalls calls;
  rurifs::UmountCli cli(sockets, calls);
  return cli.run(parsed->mountpoint, std::cout, std::cerr);
}
