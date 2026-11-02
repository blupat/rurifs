#ifndef BLURAYFS_TESTS_INTEGRATION_DUMP_DUMP_FIXTURE_HPP
#define BLURAYFS_TESTS_INTEGRATION_DUMP_DUMP_FIXTURE_HPP

#include <unistd.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "blurayfs/device/system_calls.hpp"
#include "blurayfs/dump/dump_cli.hpp"
#include "blurayfs/dump/reporter.hpp"

namespace blurayfs::test {

[[nodiscard]] inline bool contains(std::string_view text, std::string_view needle) {
  return text.find(needle) != std::string_view::npos;
}

class TempImage {
 public:
  explicit TempImage(const std::vector<std::byte>& bytes) : path_(make_path()) {
    std::ofstream out(path_, std::ios::binary);
    for (const std::byte value : bytes) {
      out.put(static_cast<char>(std::to_integer<unsigned char>(value)));
    }
  }

  TempImage(const TempImage&) = delete;
  TempImage(TempImage&&) = delete;
  TempImage& operator=(const TempImage&) = delete;
  TempImage& operator=(TempImage&&) = delete;

  ~TempImage() {
    std::error_code code;
    std::filesystem::remove(path_, code);
  }

  [[nodiscard]] std::string path() const { return path_.string(); }

 private:
  [[nodiscard]] static std::filesystem::path make_path() {
    static int counter = 0;
    ++counter;
    std::string name = "blurayfs-integration-";
    name += std::to_string(static_cast<long>(::getpid()));
    name += "-";
    name += std::to_string(counter);
    name += ".img";
    return std::filesystem::temp_directory_path() / name;
  }

  std::filesystem::path path_;
};

struct DumpOutcome {
  int status = 0;
  std::string out;
  std::string err;
};

[[nodiscard]] inline DumpOutcome dump(const TempImage& image, Section section, Format format,
                                      std::optional<std::string> path = std::nullopt) {
  DumpOptions options;
  options.target = image.path();
  options.section = section;
  options.format = format;
  options.path = std::move(path);

  PosixSystemCalls calls;
  DumpCli cli(calls);
  std::ostringstream out;
  std::ostringstream err;
  DumpOutcome outcome;
  outcome.status = cli.run(options, out, err);
  outcome.out = out.str();
  outcome.err = err.str();
  return outcome;
}

}  // namespace blurayfs::test

#endif  // BLURAYFS_TESTS_INTEGRATION_DUMP_DUMP_FIXTURE_HPP
