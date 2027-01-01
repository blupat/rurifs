#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/mounted_fixture.hpp"

namespace rurifs::e2e {
namespace {

struct TreeOutput {
  int exit_code = -1;
  std::string text;
};

TreeOutput read_tree(const std::filesystem::path& image) {
  const std::string command =
      std::string{RURIFS_DUMP_BINARY_PATH} + " --section=tree '" + image.string() + "' 2>&1";
  FILE* pipe = ::popen(command.c_str(), "r");
  TreeOutput output;
  std::array<char, 4096> buffer{};
  while (::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
    output.text += buffer.data();
  }
  const int status = ::pclose(pipe);
  output.exit_code = WEXITSTATUS(status);
  return output;
}

// TE-05-01
TEST(FormatCommandTest, FormatsABdReThatDumpReadsAsEmpty) {
  // Given
  const BlankImage image(kProfileBdRe, "dump-re");

  // When
  const ProcessResult result = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});

  // Then
  ASSERT_EQ(result.exit_code, 0) << result.stderr_output;
  const TreeOutput tree = read_tree(image.path());
  EXPECT_EQ(tree.exit_code, 0) << tree.text;
  EXPECT_NE(tree.text.find("0 files, 1 directories"), std::string::npos) << tree.text;
}

// TE-05-02
TEST(FormatCommandTest, FormatsABdRThatDumpReadsAsEmpty) {
  // Given
  const BlankImage image(kProfileBdR, "dump-r");

  // When
  const ProcessResult result = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});

  // Then
  ASSERT_EQ(result.exit_code, 0) << result.stderr_output;
  const TreeOutput tree = read_tree(image.path());
  EXPECT_EQ(tree.exit_code, 0) << tree.text;
  EXPECT_NE(tree.text.find("0 files, 1 directories"), std::string::npos) << tree.text;
}

// TE-05-03
TEST(FormatCommandTest, FormatsABdReThatMountsAsEmpty) {
  // Given
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available";
  }
  const BlankImage image(kProfileBdRe, "mount-re");
  const ProcessResult result = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});
  ASSERT_EQ(result.exit_code, 0) << result.stderr_output;

  // When
  const MountedImage mounted(image.path());

  // Then
  EXPECT_TRUE(std::filesystem::is_empty(mounted.mountpoint()));
}

// TE-05-04
TEST(FormatCommandTest, FormatsABdRThatMountsAsEmpty) {
  // Given
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available";
  }
  const BlankImage image(kProfileBdR, "mount-r");
  const ProcessResult result = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});
  ASSERT_EQ(result.exit_code, 0) << result.stderr_output;

  // When
  const MountedImage mounted(image.path());

  // Then
  EXPECT_TRUE(std::filesystem::is_empty(mounted.mountpoint()));
}

// TE-05-05
TEST(FormatCommandTest, ReformatsABdReOnlyWithForce) {
  // Given
  const BlankImage image(kProfileBdRe, "force");
  const ProcessResult first = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});
  ASSERT_EQ(first.exit_code, 0) << first.stderr_output;

  // When
  const ProcessResult refused = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});
  const ProcessResult forced =
      run_program(RURIFS_FORMAT_BINARY_PATH, {"--force", image.path().string()});

  // Then
  EXPECT_EQ(refused.exit_code, 1);
  EXPECT_EQ(forced.exit_code, 0) << forced.stderr_output;
}

std::string mount_options_of(const std::filesystem::path& mountpoint) {
  std::ifstream mounts("/proc/mounts");
  std::string device;
  std::string target;
  std::string type;
  std::string options;
  std::string rest;
  while (mounts >> device >> target >> type >> options) {
    std::getline(mounts, rest);
    if (target == mountpoint.string()) {
      return options;
    }
  }
  return "";
}

std::string mounted_options(int profile, const std::string& name,
                            std::vector<std::string> extra_args) {
  const BlankImage image(profile, name);
  const ProcessResult result = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});
  EXPECT_EQ(result.exit_code, 0) << result.stderr_output;
  const MountedImage mounted(image.path(), std::move(extra_args));
  return mount_options_of(mounted.mountpoint());
}

ProcessResult start_read_write(int profile, const std::string& name, bool formats) {
  const BlankImage image(profile, name);
  if (formats) {
    const ProcessResult formatted = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});
    EXPECT_EQ(formatted.exit_code, 0) << formatted.stderr_output;
  }
  const std::filesystem::path mountpoint =
      std::filesystem::temp_directory_path() /
      ("rurifs-e2e-" + name + "-" + std::to_string(::getpid()));
  std::filesystem::create_directories(mountpoint);
  ProcessResult result = run_rurifs({image.path().string(), mountpoint.string(), "-f", "-o", "rw"});
  std::filesystem::remove(mountpoint);
  return result;
}

// TE-05-06
TEST(FormatCommandTest, MountsAFormattedBdReReadWriteByDefault) {
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available";
  }

  const std::string options = mounted_options(kProfileBdRe, "default-re", {});

  EXPECT_TRUE(options.starts_with("rw,")) << options;
}

// TE-05-07
TEST(FormatCommandTest, MountsAFormattedBdReReadWriteWithRw) {
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available";
  }

  const std::string options = mounted_options(kProfileBdRe, "rw-re", {"-o", "rw"});

  EXPECT_TRUE(options.starts_with("rw,")) << options;
}

// TE-05-08
TEST(FormatCommandTest, FailsAnUnformattedBdReWithRwForTheSameReasonAsReadOnly) {
  const ProcessResult result = start_read_write(kProfileBdRe, "rw-blank", false);

  EXPECT_EQ(result.exit_code, 1);
  EXPECT_NE(result.stderr_output.find("unsupported_format"), std::string::npos)
      << result.stderr_output;
  EXPECT_EQ(result.stderr_output.find("rurifs-format"), std::string::npos) << result.stderr_output;
}

// TE-05-09
TEST(FormatCommandTest, MountsAFormattedBdRReadWriteWithRw) {
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available";
  }

  const std::string options = mounted_options(kProfileBdR, "rw-r", {"-o", "rw"});

  EXPECT_TRUE(options.starts_with("rw,")) << options;
}

// TE-05-10
TEST(FormatCommandTest, MountsAFormattedBdRReadWriteByDefault) {
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available";
  }

  const std::string options = mounted_options(kProfileBdR, "default-r", {});

  EXPECT_TRUE(options.starts_with("rw,")) << options;
}

// TE-05-11
TEST(FormatCommandTest, MountsAFormattedBdReReadOnlyWithRo) {
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available";
  }

  const std::string options = mounted_options(kProfileBdRe, "ro-re", {"-o", "ro"});

  EXPECT_TRUE(options.starts_with("ro,")) << options;
}

// TE-05-12
TEST(FormatCommandTest, CreatesAFileOnAReadWriteMount) {
  // Given
  if (!fuse_device_available()) {
    GTEST_SKIP() << "/dev/fuse is not available";
  }
  const BlankImage image(kProfileBdRe, "rw-create");
  const ProcessResult result = run_program(RURIFS_FORMAT_BINARY_PATH, {image.path().string()});
  ASSERT_EQ(result.exit_code, 0) << result.stderr_output;
  const MountedImage mounted(image.path());
  ASSERT_TRUE(mount_options_of(mounted.mountpoint()).starts_with("rw,"));

  // When
  const std::filesystem::path file = mounted.mountpoint() / "NEW.TXT";
  const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT, 0644);

  // Then
  EXPECT_GE(fd, 0);
  if (fd >= 0) {
    ::close(fd);
  }
}

}  // namespace
}  // namespace rurifs::e2e
