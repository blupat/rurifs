#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "support/e2e/mounted_fixture.hpp"

namespace blurayfs::e2e {
namespace {

// TE-02-01
TEST(StartupFailureTest, ReportsThatTheImageFileDoesNotExist) {
  const std::filesystem::path missing =
      std::filesystem::temp_directory_path() / "blurayfs-e2e-does-not-exist.img";
  const std::filesystem::path mountpoint =
      std::filesystem::temp_directory_path() / "blurayfs-e2e-mnt";
  std::filesystem::create_directories(mountpoint);

  const ProcessResult result =
      run_blurayfs({"--image", missing.string(), mountpoint.string(), "-f"});

  EXPECT_EQ(result.exit_code, 1);
  EXPECT_NE(result.stderr_output.find("device_not_found"), std::string::npos)
      << result.stderr_output;
  std::filesystem::remove(mountpoint);
}

// TE-02-02
TEST(StartupFailureTest, ReportsAMountFailureForAnEmptyImageFile) {
  const std::filesystem::path empty =
      std::filesystem::temp_directory_path() / "blurayfs-e2e-empty.img";
  {
    std::ofstream(empty, std::ios::binary | std::ios::trunc);
  }
  const std::filesystem::path mountpoint =
      std::filesystem::temp_directory_path() / "blurayfs-e2e-mnt2";
  std::filesystem::create_directories(mountpoint);

  const ProcessResult result = run_blurayfs({"--image", empty.string(), mountpoint.string(), "-f"});

  EXPECT_EQ(result.exit_code, 1);
  // 0バイトのイメージは `kNoMedium` に分類される
  // (`src/fuse/mount_diagnostics.cpp` の `guidance_for()`)。`"blurayfs:"` だけ
  // だとどんな失敗でも通ってしまうため、`describe_mount_failure()` が実際に
  // 出す案内文で照合する。
  EXPECT_NE(result.stderr_output.find("no_medium"), std::string::npos) << result.stderr_output;
  EXPECT_NE(result.stderr_output.find("insert a medium"), std::string::npos)
      << result.stderr_output;
  std::filesystem::remove(empty);
  std::filesystem::remove(mountpoint);
}

}  // namespace
}  // namespace blurayfs::e2e
