#include "rurifs/virtual_disc/image_file.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/virtual_disc/media_state_file.hpp"

namespace rurifs {
namespace {

Error io_error(std::string detail) {
  return Error{.code = ErrorCode::kDeviceIo,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

Result<MediaProfile> load_media_state(const std::filesystem::path& state) {
  std::error_code code;
  if (!std::filesystem::exists(state, code)) {
    return MediaProfile{};
  }
  std::ifstream stream(state, std::ios::binary);
  std::ostringstream text;
  // 開けない・読めないときは 1 文字も写せず、text に失敗が立つ。
  text << stream.rdbuf();
  if (text.fail()) {
    return io_error("cannot read media state: " + state.string());
  }
  return parse_media_state(text.str());
}

constexpr std::size_t kReadChunkBytes = std::size_t{1} << 20U;

}  // namespace

Result<ImageBuffer> load_image_file(const std::filesystem::path& path) {
  std::error_code code;
  if (!std::filesystem::exists(path, code)) {
    return Error{.code = ErrorCode::kDeviceNotFound,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "image file does not exist: " + path.string()};
  }
  if (!std::filesystem::is_regular_file(path, code)) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "image path is not a regular file: " + path.string()};
  }

  std::ifstream stream(path, std::ios::binary);
  if (!stream.is_open()) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "cannot open image file: " + path.string()};
  }

  const auto size = static_cast<std::size_t>(std::filesystem::file_size(path, code));
  ImageBuffer image(size);
  if (image.size() != size) {
    return io_error("cannot allocate memory for image file: " + path.string());
  }
  std::vector<char> chunk(kReadChunkBytes);
  for (std::span<std::byte> rest = image.bytes(); !rest.empty();) {
    const std::size_t wanted = std::min(rest.size(), chunk.size());
    stream.read(chunk.data(), static_cast<std::streamsize>(wanted));
    const auto read = static_cast<std::size_t>(stream.gcount());
    std::memcpy(rest.data(), chunk.data(), read);
    rest = rest.subspan(wanted);
  }
  return image;
}

Result<std::unique_ptr<ImageOpticalDevice>> open_image_device(
    const std::filesystem::path& image, ImageAccess access, std::chrono::milliseconds write_delay,
    std::optional<std::uint64_t> kill_after_writes) {
  Result<ImageBuffer> bytes = load_image_file(image);
  ImageBuffer* loaded = bytes.value_or_null();
  if (loaded == nullptr) {
    return *bytes.error_if_failed();
  }
  Result<MediaProfile> media = load_media_state(media_state_path(image));
  MediaProfile* state = media.value_or_null();
  if (state == nullptr) {
    return *media.error_if_failed();
  }

  ImageOpticalDevice::Config config;
  config.media = std::move(*state);
  config.write_delay = write_delay;
  config.kill_after_writes = kill_after_writes;
  auto device = std::make_unique<ImageOpticalDevice>(std::move(*loaded), std::move(config));
  if (access == ImageAccess::kReadWrite) {
    device->attach_record_sink(std::make_unique<ImageFileWriter>(image));
  }
  return device;
}

ImageFileWriter::ImageFileWriter(std::filesystem::path image) : image_(std::move(image)) {}

Result<void> ImageFileWriter::recorded(Lba start, std::span<const std::byte> data,
                                       const MediaProfile& media) {
  const Result<void> extent = write_extent(start, data);
  const Error* failure = extent.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return write_state(media);
}

Result<void> ImageFileWriter::write_extent(Lba start, std::span<const std::byte> data) const {
  std::vector<char> raw(data.size());
  std::ranges::transform(data, raw.begin(), [](std::byte value) {
    return static_cast<char>(std::to_integer<unsigned char>(value));
  });
  // in を付けて開くのは、既存のファイルを切り詰めず、無いファイルを作らないため。
  std::fstream stream(image_, std::ios::binary | std::ios::in | std::ios::out);
  stream.seekp(static_cast<std::streamoff>(start * kLogicalBlockSize));
  stream.write(raw.data(), static_cast<std::streamsize>(raw.size()));
  stream.flush();
  if (!stream) {
    return io_error("cannot write image file: " + image_.string());
  }
  return {};
}

Result<void> ImageFileWriter::write_state(const MediaProfile& media) const {
  const std::filesystem::path state = media_state_path(image_);
  std::filesystem::path temporary = state;
  temporary += ".tmp";
  {
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    stream << format_media_state(media);
    stream.flush();
    if (!stream) {
      return io_error("cannot write media state: " + temporary.string());
    }
  }
  std::error_code code;
  std::filesystem::rename(temporary, state, code);
  if (code) {
    return io_error("cannot replace media state: " + state.string());
  }
  return {};
}

}  // namespace rurifs
