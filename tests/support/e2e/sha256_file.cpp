#include "support/e2e/sha256_file.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <sstream>

namespace blurayfs::e2e {

std::string sha256_of(const std::filesystem::path& path) {
  std::array<int, 2> stdout_pipe{-1, -1};
  if (::pipe(stdout_pipe.data()) != 0) {
    return {};
  }

  const ::pid_t pid = ::fork();
  if (pid < 0) {
    ::close(stdout_pipe[0]);
    ::close(stdout_pipe[1]);
    return {};
  }
  if (pid == 0) {
    ::close(stdout_pipe[0]);
    ::dup2(stdout_pipe[1], STDOUT_FILENO);
    ::close(stdout_pipe[1]);
    ::execlp("sha256sum", "sha256sum", path.c_str(), nullptr);
    ::_exit(127);
  }

  ::close(stdout_pipe[1]);
  std::ostringstream captured;
  std::array<char, 256> buffer{};
  ssize_t read_count = 0;
  while ((read_count = ::read(stdout_pipe[0], buffer.data(), buffer.size())) > 0) {
    captured.write(buffer.data(), read_count);
  }
  ::close(stdout_pipe[0]);

  int status = 0;
  ::waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    return {};
  }

  const std::string output = captured.str();
  const std::size_t space = output.find(' ');
  return space == std::string::npos ? output : output.substr(0, space);
}

}  // namespace blurayfs::e2e
