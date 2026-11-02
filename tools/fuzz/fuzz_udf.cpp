// ファジングのハーネス。回し方は README.md にある。
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "blurayfs/block/recorded_range_map.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/image_optical_device.hpp"
#include "blurayfs/device/media_info.hpp"
#include "blurayfs/udf/format_support.hpp"
#include "blurayfs/udf/partition_mapper.hpp"
#include "blurayfs/udf/tree_build_pipeline.hpp"
#include "blurayfs/udf/volume_probe.hpp"
#include "support/image/udf_crc.hpp"

using namespace blurayfs;

namespace {

constexpr std::size_t kBlock = 2048;
constexpr std::size_t kTagSize = 16;

std::vector<std::byte> to_image(const std::uint8_t* data, std::size_t size) {
  const std::size_t blocks = (size + kBlock - 1) / kBlock;
  std::vector<std::byte> image(blocks * kBlock);
  for (std::size_t i = 0; i < size; ++i) {
    image[i] = static_cast<std::byte>(data[i]);
  }
  return image;
}

std::uint16_t le16(const std::vector<std::byte>& image, std::size_t offset) {
  return static_cast<std::uint16_t>(std::to_integer<unsigned>(image[offset]) |
                                    (std::to_integer<unsigned>(image[offset + 1]) << 8));
}

void put_le16(std::vector<std::byte>& image, std::size_t offset, std::uint16_t value) {
  image[offset] = static_cast<std::byte>(value & 0xFF);
  image[offset + 1] = static_cast<std::byte>(value >> 8);
}

// DescriptorFactory が知っている Tag Identifier。
bool is_known_tag(std::uint16_t identifier) {
  return (identifier >= 1 && identifier <= 9) || (identifier >= 256 && identifier <= 266);
}

void fix_descriptor_tags(std::vector<std::byte>& image) {
  if (image.size() < kTagSize) {
    return;
  }
  for (std::size_t end = image.size(); end >= kTagSize; end -= 4) {
    const std::size_t offset = end - kTagSize;
    if (!is_known_tag(le16(image, offset))) {
      continue;
    }
    const std::size_t crc_length = le16(image, offset + 10);
    const std::size_t body = offset + kTagSize;
    if (body + crc_length <= image.size()) {
      put_le16(image, offset + 8,
               image::crc_ccitt(std::span<const std::byte>(image).subspan(body, crc_length)));
    }
    image[offset + 4] = static_cast<std::byte>(
        image::tag_checksum(std::span<const std::byte>(image).subspan(offset, kTagSize)));
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  std::vector<std::byte> image = to_image(data, size);
  fix_descriptor_tags(image);
  const std::uint64_t total_blocks = image.size() / kBlock;

  Statistics statistics;
  Logger logger;
  ImageOpticalDevice device(std::move(image));
  DeviceIoLock lock(device, statistics, logger);
  const MediaInfo media{.type = MediaType::kBdRe,
                        .status = DiscStatus::kFinalized,
                        .total_blocks = total_blocks,
                        .sequential_without_pow = false};
  RecordedRangeMap range(media);
  {
    DeviceSession session = lock.begin_session("fuzz-recorded-range");
    static_cast<void>(range.refresh(session));
  }
  const TreeBuildConfig config;
  ParseFailureLog failures(16);

  TreeStartAcceptance acceptance(lock, range, statistics, logger, media, config);
  VolumeProbe probe(lock, logger);
  Result<VolumeLayout> layout = probe.probe(media, range, failures, acceptance);
  const VolumeLayout* probed = layout.value_or_null();
  if (probed == nullptr) {
    return 0;
  }
  if (classify_format(*probed, media) != FormatSupport::kSupported) {
    return 0;
  }
  PartitionMapper partitions(probed->partitions);
  TreeBuildPipeline pipeline(lock, range, statistics, logger, config);
  const TreeBuildWiring wiring = pipeline.wire(partitions, failures);
  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
  if (wired == nullptr) {
    return 0;
  }
  Result<MetadataTree> tree = wired->get().build(*probed, failures);
  static_cast<void>(tree);
  return 0;
}
