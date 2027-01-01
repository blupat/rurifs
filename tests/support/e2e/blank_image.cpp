#include "support/e2e/blank_image.hpp"

#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace rurifs::e2e {
namespace {

constexpr std::uint64_t kImageBytes = std::uint64_t{550240} * 2048;

}  // namespace

BlankImage::BlankImage(int profile, const std::string& name)
    : directory_(std::filesystem::temp_directory_path() /
                 ("rurifs-e2e-format-" + name + "-" + std::to_string(::getpid()))) {
  std::filesystem::create_directories(directory_);
  {
    std::ofstream image(path(), std::ios::binary);
  }
  std::filesystem::resize_file(path(), kImageBytes);
  std::ofstream state(path().string() + ".media", std::ios::binary);
  state << "rurifs-media-state 1\n"
        << "current_profile " << profile << "\n"
        << "disc_status 0\n"
           "last_track 1\n"
           "track_start 0\n"
           "track_size 0\n"
           "next_writable_address 0\n"
           "last_recorded_address 0\n"
           "next_writable_valid 0\n"
           "last_recorded_valid 0\n"
           "unrecorded_start -\n"
           "unrecorded_read zeros\n"
           "unrecorded_from_tracks 0\n"
           "pow_feature -\n"
           "last_session_state 0\n"
           "capacity_blocks -\n"
           "removable_medium_load -\n";
}

BlankImage::~BlankImage() {
  std::error_code ignored;
  std::filesystem::remove_all(directory_, ignored);
}

std::filesystem::path BlankImage::path() const { return directory_ / "disc.img"; }

ProcessResult format_image(const std::filesystem::path& image) {
  return run_program(RURIFS_FORMAT_BINARY_PATH, {image.string()});
}

}  // namespace rurifs::e2e
