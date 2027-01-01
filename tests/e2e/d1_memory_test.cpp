#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include "support/e2e/cached_image.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace rurifs::e2e {
namespace {

// メタデータ常駐メモリ判定用の分岐数・階層数。18^4 = 104,976 ファイル。
// 各ディレクトリの FID列は (18+1)*44=836 バイトに収まり、1ブロック(2048バイト)
// の制約を満たす。
constexpr std::uint32_t kBranchFactor = 18;
constexpr std::uint32_t kDepth = 4;

std::filesystem::path baseline_image() {
  return ensure_cached_image(
      "d1-baseline", std::string(image::kGeneratorFormatVersion) + "-v1", [] {
        image::ImageBuilder builder;
        builder.with_permissions(image::kAllPermissionsGranted, image::kAllPermissionsGranted);
        return builder.build();
      });
}

std::filesystem::path large_image() {
  return ensure_cached_image(
      "d1-100k-files",
      std::string(image::kGeneratorFormatVersion) + "-" + std::to_string(kBranchFactor) + "x" +
          std::to_string(kDepth),
      [] {
        image::ImageBuilder builder;
        const std::uint64_t blocks =
            image::ImageBuilder::large_tree_required_blocks(kBranchFactor, kDepth) + 256;
        builder.with_permissions(image::kAllPermissionsGranted, image::kAllPermissionsGranted)
            .with_large_tree(kBranchFactor, kDepth)
            .with_total_blocks(blocks);
        return builder.build();
      });
}

// `/proc/<pid>/status` の `VmRSS:` 行を kB 単位で返す。読めなければ0を返す。
std::uint64_t read_vm_rss_kib(::pid_t pid) {
  std::ifstream status("/proc/" + std::to_string(pid) + "/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.starts_with("VmRSS:")) {
      std::istringstream fields(line.substr(6));
      std::uint64_t kib = 0;
      fields >> kib;
      return kib;
    }
  }
  return 0;
}

// TE-04-01
TEST(D1MemoryTest, MeasuresResidentMemoryPerFile) {
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available in this environment";
  }

  // 既定のイメージのノード数: root(dir) + FILE.TXT(file) + DIR(空のdir) +
  // EXTERN.TXT(file) = 4ノード、うちファイルは2件。
  constexpr std::uint64_t kBaselineFileCount = 2;
  constexpr std::uint64_t kBaselineNodeCount = 4;

  const std::filesystem::path baseline_image_path = baseline_image();
  const std::filesystem::path large_image_path = large_image();

  std::uint64_t baseline_rss_kib = 0;
  {
    MountedImage mounted(baseline_image_path);
    baseline_rss_kib = read_vm_rss_kib(mounted.daemon_pid());
  }

  std::uint64_t large_rss_kib = 0;
  const std::uint64_t large_file_count =
      image::ImageBuilder::large_tree_file_count(kBranchFactor, kDepth);
  const std::uint64_t large_directory_count =
      image::ImageBuilder::large_tree_directory_count(kBranchFactor, kDepth);
  {
    MountedImage mounted(large_image_path);
    // 木が実際に構築されたことを、RSSを読む前に確認する。木の一部しか構築されないと、
    // RSS が木の寄与を一部しか含まない。
    std::uint64_t entry_count = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(mounted.mountpoint())) {
      static_cast<void>(entry);
      ++entry_count;
    }
    ASSERT_EQ(entry_count, large_file_count + large_directory_count - 1)
        << "tree was not fully constructed";
    large_rss_kib = read_vm_rss_kib(mounted.daemon_pid());
  }

  ASSERT_GT(large_file_count, kBaselineFileCount);
  const std::uint64_t rss_delta_kib =
      (large_rss_kib > baseline_rss_kib) ? (large_rss_kib - baseline_rss_kib) : 0;

  // 仮想ディスク（`ImageDeviceOpener`）では `ImageOpticalDevice`
  // がイメージ全体をメモリへ読み込むため
  // (`load_image_file()`)、RSS増分にはイメージ自体のバイト数の差分も含まれる。
  // 木の寄与だけを見るには、これを差し引く必要がある。
  const std::uintmax_t baseline_image_bytes = std::filesystem::file_size(baseline_image_path);
  const std::uintmax_t large_image_bytes = std::filesystem::file_size(large_image_path);
  const std::int64_t image_bytes_delta = static_cast<std::int64_t>(large_image_bytes) -
                                         static_cast<std::int64_t>(baseline_image_bytes);
  const std::int64_t raw_rss_delta_bytes = static_cast<std::int64_t>(rss_delta_kib) * 1024;
  const std::int64_t tree_rss_delta_bytes =
      std::max<std::int64_t>(0, raw_rss_delta_bytes - image_bytes_delta);

  const std::uint64_t file_delta = large_file_count - kBaselineFileCount;
  const double bytes_per_file =
      static_cast<double>(tree_rss_delta_bytes) / static_cast<double>(file_delta);

  const std::uint64_t large_node_count = large_file_count + large_directory_count;
  const std::uint64_t node_delta = large_node_count - kBaselineNodeCount;
  const double bytes_per_node =
      static_cast<double>(tree_rss_delta_bytes) / static_cast<double>(node_delta);

  // 閾値超過時の対応（名前の連結バッファ化等）を採るかどうかは設計フェーズの
  // 判断事項のため、閾値そのものは ASSERT/EXPECT では判定せず、実測値の記録に留める。
  std::cout << "[metadata-memory] baseline: " << kBaselineFileCount << " files, "
            << baseline_rss_kib << " KiB RSS, image " << baseline_image_bytes << " bytes\n";
  std::cout << "[metadata-memory] large:    " << large_file_count << " files + "
            << large_directory_count << " directories, " << large_rss_kib << " KiB RSS, image "
            << large_image_bytes << " bytes\n";
  std::cout << "[metadata-memory] delta:    " << file_delta << " files, raw RSS delta "
            << raw_rss_delta_bytes << " bytes, image bytes delta " << image_bytes_delta
            << " bytes, tree-only RSS delta " << tree_rss_delta_bytes << " bytes\n";
  std::cout << "[metadata-memory] measured resident memory per FILE (PRD literal wording, image "
               "bytes subtracted): "
            << bytes_per_file << " bytes/file (KPI target: <= 2048 bytes/file)\n";
  std::cout << "[metadata-memory] measured resident memory per NODE (file+directory; this "
               "synthetic tree is directory-heavy at "
            << large_directory_count << "/" << large_node_count
            << " nodes, more than a typical disk): " << bytes_per_node << " bytes/node\n";
}

}  // namespace
}  // namespace rurifs::e2e
