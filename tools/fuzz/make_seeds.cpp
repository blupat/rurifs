// ファジングのシードを、作業ディレクトリの seeds/ に書き出す。回し方は README.md にある。
#include <cstddef>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace image = blurayfs::image;

namespace {

void write(const std::string& path, const std::vector<std::byte>& bytes) {
  std::ofstream(path, std::ios::binary)
      .write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
}

std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> bytes;
  for (const char character : text) {
    bytes.push_back(static_cast<std::byte>(character));
  }
  return bytes;
}

std::vector<std::byte> attributes() {
  std::vector<std::byte> all = image::encode_blurayfs_xattr_attribute("user.foo", to_bytes("bar"));
  const std::vector<std::byte> application =
      image::encode_application_use_attribute("*blurayfs test", to_bytes("use"));
  all.insert(all.end(), application.begin(), application.end());
  return all;
}

}  // namespace

int main() {
  write("seeds/default.img", image::ImageBuilder{}.build());
  write("seeds/physical_only.img",
        image::ImageBuilder{}.with_partition_map(image::PartitionMapKind::kPhysical).build());
  write("seeds/extended_attributes.img",
        image::ImageBuilder{}.with_regular_file_extended_attributes(attributes()).build());
  write("seeds/two_partitions.img", image::ImageBuilder{}.with_second_partition(1).build());
  return 0;
}
