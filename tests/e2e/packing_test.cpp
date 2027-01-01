#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <regex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/writable_image.hpp"

namespace rurifs::e2e {
namespace {

constexpr int kFileCount = 1000;
constexpr std::size_t kFileBytes = 4096;
constexpr std::uint64_t kConsumptionLimitBytes = std::uint64_t{8} * 1024 * 1024;
constexpr std::size_t kEccBlockCountLimit = 128;
constexpr std::uint64_t kBlocksPerEccBlock = 32;
constexpr std::size_t kAppendedBytes = std::size_t{100} * 1024;

std::string file_name(int index) {
  std::array<char, 16> name{};
  static_cast<void>(std::snprintf(name.data(), name.size(), "f%04d", index));
  return std::string{name.data()};
}

// index ごとに違う 4 KiB の内容。
std::string content_of(int index, std::size_t length) {
  std::string content(length, '\0');
  for (std::size_t offset = 0; offset < length; ++offset) {
    content[offset] =
        static_cast<char>('A' + ((static_cast<std::size_t>(index) * 7 + offset) % 26));
  }
  return content;
}

bool wrote(const std::filesystem::path& path, const std::string& content, int flags) {
  const int fd = ::open(path.c_str(), flags, 0644);
  if (fd < 0) {
    return false;
  }
  const ::ssize_t written = ::write(fd, content.data(), content.size());
  const int closed = ::close(fd);
  return std::cmp_equal(written, content.size()) && closed == 0;
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

class PackingFixture : public ::testing::Test {
 protected:
  void set_up_image(int profile) {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    std::ranges::replace(name, '/', '-');
    image_ = std::make_unique<BlankImage>(profile, "packing-" + name);
    const ProcessResult formatted = format_image(image_->path());
    ASSERT_EQ(formatted.exit_code, 0) << formatted.stderr_output;
  }

  void TearDown() override {
    mounted_.reset();
    image_.reset();
  }

  void mount(std::vector<std::string> extra_args = {}) {
    mounted_.reset();
    mounted_ = std::make_unique<MountedImage>(image_->path(), std::move(extra_args),
                                              std::vector<std::string>{}, log());
  }

  [[nodiscard]] std::filesystem::path file(const std::string& name) const {
    return mounted_->mountpoint() / name;
  }

  [[nodiscard]] std::uint64_t free_bytes() const {
    struct statvfs stat{};
    if (::statvfs(mounted_->mountpoint().c_str(), &stat) != 0) {
      return 0;
    }
    return static_cast<std::uint64_t>(stat.f_bfree) * stat.f_frsize;
  }

  // 空きは書き出しの後に変わる。-o flush_interval=1 の書き出しを待つのに使う。
  [[nodiscard]] std::filesystem::path log() const { return image_->path().string() + ".log"; }

  // 4 KiB のファイル 1,000 個を順に作る。
  [[nodiscard]] bool wrote_small_files() const {
    for (int index = 0; index < kFileCount; ++index) {
      if (!wrote(file(file_name(index)), content_of(index, kFileBytes),
                 O_CREAT | O_WRONLY | O_TRUNC)) {
        return false;
      }
    }
    return true;
  }

  std::unique_ptr<BlankImage> image_;
  std::unique_ptr<MountedImage> mounted_;
};

class PackingTest : public PackingFixture, public ::testing::WithParamInterface<int> {
 protected:
  void SetUp() override { set_up_image(GetParam()); }
};

INSTANTIATE_TEST_SUITE_P(Media, PackingTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

// `rurifs-dump --section=tree --format=json` の出力。
std::string dumped_tree(const std::filesystem::path& image) {
  const std::string command = std::string{RURIFS_DUMP_BINARY_PATH} +
                              " --section=tree --format=json '" + image.string() + "'";
  FILE* pipe = ::popen(command.c_str(), "r");
  if (pipe == nullptr) {
    return {};
  }
  std::string output;
  std::array<char, 4096> buffer{};
  while (::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
    output += buffer.data();
  }
  static_cast<void>(::pclose(pipe));
  return output;
}

struct DataExtents {
  int count = 0;                       // partition 0（Physical Partition）のエクステントの数
  std::set<std::uint64_t> ecc_blocks;  // それらが置かれた ECC ブロック
};

DataExtents data_extents(const std::string& tree) {
  const std::regex extent(R"re("partition":\s*0,\s*"block":\s*([0-9]+))re");
  DataExtents extents;
  for (auto match = std::sregex_iterator(tree.begin(), tree.end(), extent);
       match != std::sregex_iterator(); ++match) {
    ++extents.count;
    extents.ecc_blocks.insert(std::stoull((*match)[1].str()) / kBlocksPerEccBlock);
  }
  return extents;
}

// TE-09-01
TEST_P(PackingTest, ConsumesAtMostEightMebibytesForAThousandSmallFiles) {
  // Given
  mount();
  const std::uint64_t before = free_bytes();
  ASSERT_NE(before, 0U);

  // When
  ASSERT_TRUE(wrote_small_files());
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();
  const std::uint64_t after = free_bytes();

  // Then
  ASSERT_LE(after, before);
  EXPECT_LE(before - after, kConsumptionLimitBytes);
}

// TE-09-02
TEST_P(PackingTest, ReadsEveryPackedFileAfterRemounting) {
  // Given
  mount();
  ASSERT_TRUE(wrote_small_files());
  ASSERT_EQ(mounted_->unmount(), 0);

  // When
  mount();

  // Then
  for (int index = 0; index < kFileCount; ++index) {
    EXPECT_EQ(read_file(file(file_name(index))), content_of(index, kFileBytes)) << index;
  }
}

// TE-09-03
TEST_P(PackingTest, ReadsAFileWhosePackedTailIsFollowedByDirtyData) {
  // Given
  mount({"-o", "flush_interval=1", "-o", "log_level=debug"});
  ASSERT_TRUE(wrote(file("a"), content_of(1, kFileBytes), O_CREAT | O_WRONLY));
  ASSERT_TRUE(wrote(file("b"), content_of(2, kFileBytes), O_CREAT | O_WRONLY));
  ASSERT_TRUE(wait_for_flushes(log(), 1));
  const std::string appended = content_of(3, kAppendedBytes);
  ASSERT_TRUE(wrote(file("a"), appended, O_WRONLY | O_APPEND));

  // When
  const std::string content = read_file(file("a"));

  // Then
  EXPECT_EQ(content, content_of(1, kFileBytes) + appended);
}

// TE-09-04
TEST_P(PackingTest, DumpShowsTheSmallFilesSharingEccBlocks) {
  // Given
  mount();
  ASSERT_TRUE(wrote_small_files());
  ASSERT_EQ(mounted_->unmount(), 0);

  // When
  const std::string tree = dumped_tree(image_->path());

  // Then
  const DataExtents extents = data_extents(tree);
  ASSERT_GE(extents.count, kFileCount) << tree.substr(0, 2000);
  EXPECT_LE(extents.ecc_blocks.size(), kEccBlockCountLimit);
}

}  // namespace
}  // namespace rurifs::e2e
