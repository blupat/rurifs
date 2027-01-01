#include "support/e2e/writable_image.hpp"

#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string_view>
#include <system_error>
#include <vector>

#include "support/e2e/mounted_fixture.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace rurifs::e2e {
namespace {

constexpr std::uint32_t kOverwritable = 4;

bool wrote_file(const std::filesystem::path& path, std::string_view content) {
  std::ofstream out(path, std::ios::binary);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.close();
  return !out.fail();
}

bool wrote_fixed_tree(const std::filesystem::path& image) {
  const std::vector<std::byte> bytes =
      image::ImageBuilder{}
          .with_partition_access_type(kOverwritable)
          .with_space_bitmaps()
          .with_permissions(image::kAllPermissionsGranted, image::kAllPermissionsGranted)
          .build();
  std::FILE* out = std::fopen(image.c_str(), "wb");
  if (out == nullptr) {
    return false;
  }
  const std::size_t written = std::fwrite(bytes.data(), 1, bytes.size(), out);
  return std::fclose(out) == 0 && written == bytes.size();
}

bool created_the_files(const std::filesystem::path& image) {
  if (format_image(image).exit_code != 0) {
    return false;
  }
  MountedImage mounted(image);
  const std::filesystem::path root = mounted.mountpoint();
  const bool wrote =
      wrote_file(root / std::string{image::kRegularFileName}, image::kRegularFileContent) &&
      wrote_file(root / std::string{image::kExternalFileName}, image::kExternalFileContent);
  return mounted.unmount() == 0 && wrote;
}

}  // namespace

WritableImage::WritableImage(int profile, const std::string& name) {
  if (profile == kProfileBdR) {
    blank_ = std::make_unique<BlankImage>(profile, "writable-" + name);
    is_ready_ = created_the_files(blank_->path());
    return;
  }
  directory_ = std::filesystem::temp_directory_path() /
               ("rurifs-e2e-writable-" + name + "-" + std::to_string(::getpid()));
  std::filesystem::create_directories(directory_);
  is_ready_ = wrote_fixed_tree(path());
}

WritableImage::~WritableImage() {
  std::error_code ignored;
  std::filesystem::remove_all(directory_, ignored);
}

std::filesystem::path WritableImage::path() const {
  return blank_ != nullptr ? blank_->path() : directory_ / "writable.img";
}

std::string media_name(const ::testing::TestParamInfo<int>& info) {
  return info.param == kProfileBdR ? "BdR" : "BdRe";
}

}  // namespace rurifs::e2e
