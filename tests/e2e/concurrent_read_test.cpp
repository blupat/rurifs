// FUSE の `keep_cache = 1` により、同一ファイルへの2回目以降の読み出しは
// カーネルのページキャッシュで完結しデーモンへ届かない。そのため各プロセスに
// 異なるファイルを読ませて実READを発生させ、加えて全プロセスが同じ1ファイルも
// 読むことで「同一ブロックへの並行要求の集約」(F-20) にも触れる。
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "support/e2e/cached_image.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/sha256_file.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace blurayfs::e2e {
namespace {

// F-20 の受け入れ条件が定める既定のプロセス数。
constexpr int kProcessCount = 8;

constexpr std::uint32_t kTreeBranchFactor = 18;
constexpr std::uint32_t kTreeDepth = 2;
// 0バイトのファイルは`read(2)`がFUSEのREAD要求を発行しないため、
// 実READを発生させるには非0サイズが要る。値そのものに意味はない。
constexpr std::uint32_t kTreeFileContentSize = 16;
constexpr char kTreeFileContentByte = 'x';

std::filesystem::path test_image() {
  return ensure_cached_image(
      "concurrent-read-tree",
      std::string(image::kGeneratorFormatVersion) + "-" + std::to_string(kTreeBranchFactor) + "x" +
          std::to_string(kTreeDepth) + "c" + std::to_string(kTreeFileContentSize),
      [] {
        image::ImageBuilder builder;
        const std::uint64_t blocks = image::ImageBuilder::large_tree_required_blocks(
                                         kTreeBranchFactor, kTreeDepth, kTreeFileContentSize) +
                                     256;
        builder.with_permissions(image::kAllPermissionsGranted, image::kAllPermissionsGranted)
            .with_large_tree(kTreeBranchFactor, kTreeDepth, kTreeFileContentSize)
            .with_total_blocks(blocks);
        return builder.build();
      });
}

// `sha256_of()` を、木の末端ファイルと同じ内容の参照ファイルに適用して求めた
// 期待値。定数を直書きせず実測する。
std::string expected_hash_of_tree_file_content() {
  const std::filesystem::path reference =
      std::filesystem::temp_directory_path() / "blurayfs-e2e-tree-file-reference.txt";
  {
    std::ofstream out(reference, std::ios::binary | std::ios::trunc);
    out << std::string(kTreeFileContentSize, kTreeFileContentByte);
  }
  const std::string hash = sha256_of(reference);
  std::filesystem::remove(reference);
  return hash;
}

class ConcurrentReadTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available in this environment";
    }
    mounted_ = std::make_unique<MountedImage>(test_image());
    result_dir_ = std::filesystem::temp_directory_path() /
                  ("blurayfs-e2e-results-" + std::to_string(::getpid()));
    std::filesystem::create_directories(result_dir_);
  }

  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(result_dir_, ignored);
  }

  std::unique_ptr<MountedImage> mounted_;
  std::filesystem::path result_dir_;
};

// TE-03-01
TEST_F(ConcurrentReadTest, DistinctAndSharedFilesYieldExpectedHash) {
  const std::string expected_hash = expected_hash_of_tree_file_content();
  ASSERT_FALSE(expected_hash.empty());

  const std::filesystem::path shared_file = mounted_->mountpoint() / "0" / "0";
  std::vector<::pid_t> children;

  for (int i = 0; i < kProcessCount; ++i) {
    // "0" はすべてのプロセスが読む共有ファイルに使うため、各プロセス専用の
    // ファイルは "1".."8" を使う (branch_factor=18 なので範囲内)。
    const std::filesystem::path own_file = mounted_->mountpoint() / "0" / std::to_string(i + 1);
    const ::pid_t pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
      const std::string own_hash = sha256_of(own_file);
      const std::string shared_hash = sha256_of(shared_file);
      std::ofstream out(result_dir_ / ("hash-" + std::to_string(i)));
      out << own_hash << '\n' << shared_hash;
      // `_exit()` は C++ の破棄処理を経ないため、バッファされた書き込みは
      // 明示的に flush しないと失われる。
      out.flush();
      ::_exit((own_hash.empty() || shared_hash.empty()) ? 1 : 0);
    }
    children.push_back(pid);
  }

  for (const ::pid_t pid : children) {
    int status = 0;
    ::waitpid(pid, &status, 0);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
  }
  for (int i = 0; i < kProcessCount; ++i) {
    std::ifstream in(result_dir_ / ("hash-" + std::to_string(i)));
    std::string own_hash;
    std::string shared_hash;
    std::getline(in, own_hash);
    std::getline(in, shared_hash);
    EXPECT_EQ(own_hash, expected_hash) << "process " << i;
    EXPECT_EQ(shared_hash, expected_hash) << "process " << i;
  }
}

// TE-03-02
TEST_F(ConcurrentReadTest, MixedDirectoryTraversalAndFileReadDoesNotCrash) {
  const std::filesystem::path shared_file = mounted_->mountpoint() / "0" / "0";
  const std::uint64_t expected_entries =
      image::ImageBuilder::large_tree_file_count(kTreeBranchFactor, kTreeDepth) +
      image::ImageBuilder::large_tree_directory_count(kTreeBranchFactor, kTreeDepth) -
      1;  // recursive_directory_iterator はルート自身を数えない。
  std::vector<::pid_t> children;

  for (int i = 0; i < kProcessCount; ++i) {
    const ::pid_t pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
      if (i % 2 == 0) {
        const std::string hash = sha256_of(shared_file);
        ::_exit(hash.empty() ? 1 : 0);
      }
      std::uint64_t entry_count = 0;
      for (const auto& entry :
           std::filesystem::recursive_directory_iterator(mounted_->mountpoint())) {
        static_cast<void>(entry);
        ++entry_count;
      }
      ::_exit(entry_count == expected_entries ? 0 : 1);
    }
    children.push_back(pid);
  }

  for (const ::pid_t pid : children) {
    int status = 0;
    ::waitpid(pid, &status, 0);
    EXPECT_TRUE(WIFEXITED(status)) << "process " << pid << " did not exit normally";
    if (WIFEXITED(status)) {
      EXPECT_EQ(WEXITSTATUS(status), 0) << "process " << pid;
    }
  }
}

}  // namespace
}  // namespace blurayfs::e2e
