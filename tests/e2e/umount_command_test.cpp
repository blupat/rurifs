#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <csignal>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/file_descriptor.hpp"
#include "support/e2e/mounted_fixture.hpp"

namespace rurifs::e2e {
namespace {

// フォーマットした BD-RE のイメージ
struct FormattedImage {
  explicit FormattedImage(const std::string& name) : disc(kProfileBdRe, "umount-" + name) {
    is_ready = format_image(disc.path()).exit_code == 0;
  }

  BlankImage disc;
  bool is_ready = false;
};

ProcessResult unmounted(const std::filesystem::path& mountpoint) {
  return run_program(RURIFS_PRODUCT_UMOUNT_BINARY_PATH, {mountpoint.string()});
}

bool written(const std::filesystem::path& path, const std::string& content) {
  std::ofstream out(path, std::ios::binary);
  out << content;
  out.close();
  return out.good();
}

std::string read_all(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

const std::string kContent(std::size_t{300} * 1024, 'u');

class UmountCommandTest : public testing::Test {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
  }
};

// TE-15-01
TEST_F(UmountCommandTest, ReturnsAfterEverythingIsRecorded) {
  // Given
  const FormattedImage image("recorded");
  ASSERT_TRUE(image.is_ready);
  MountedImage mount(image.disc.path(), {}, {"RURIFS_TEST_WRITE_DELAY_MS=100"});
  ASSERT_TRUE(written(mount.mountpoint() / "file", kContent));

  // When
  const ProcessResult result = unmounted(mount.mountpoint());
  const std::filesystem::path copy = image.disc.path().parent_path() / "copy.img";
  std::filesystem::copy_file(image.disc.path(), copy);
  std::filesystem::copy_file(image.disc.path().string() + ".media", copy.string() + ".media");

  // Then
  EXPECT_EQ(result.exit_code, 0) << result.stderr_output;
  EXPECT_EQ(mount.wait_for_exit(), 0);
  const MountedImage after(copy, {"-o", "ro"});
  EXPECT_EQ(read_all(after.mountpoint() / "file"), kContent);
}

// TE-15-02
TEST_F(UmountCommandTest, AllowsMountingTheSameDiscAtOnce) {
  // Given
  const FormattedImage image("again");
  ASSERT_TRUE(image.is_ready);
  MountedImage first(image.disc.path());
  ASSERT_TRUE(written(first.mountpoint() / "file", kContent));

  // When
  const ProcessResult result = unmounted(first.mountpoint());
  MountedImage second(image.disc.path(), {"-o", "rw"});

  // Then
  EXPECT_EQ(result.exit_code, 0) << result.stderr_output;
  EXPECT_TRUE(written(second.mountpoint() / "next", kContent));
  EXPECT_EQ(second.unmount(), 0);
  EXPECT_EQ(first.wait_for_exit(), 0);
}

// TE-15-03
TEST_F(UmountCommandTest, LeavesAMountThatIsInUse) {
  // Given
  const FormattedImage image("busy");
  ASSERT_TRUE(image.is_ready);
  const MountedImage mount(image.disc.path());
  const std::filesystem::path file = mount.mountpoint() / "file";
  ASSERT_TRUE(written(file, kContent));
  const FileDescriptor opened(file, O_RDONLY);
  ASSERT_GE(opened.get(), 0);

  // When
  const ProcessResult result = unmounted(mount.mountpoint());

  // Then
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_FALSE(result.stderr_output.empty());
  EXPECT_EQ(read_all(file), kContent);
}

// フォーマットしたイメージで、記録のたびに書くメタデータがある ECC ブロックの LBA
constexpr const char* kFailMetadataWrites = "RURIFS_TEST_FAIL_WRITE_LBA=384";

// TE-15-04
TEST_F(UmountCommandTest, ReportsAFailedRecording) {
  // Given
  const FormattedImage image("failed");
  ASSERT_TRUE(image.is_ready);
  MountedImage mount(image.disc.path(), {}, {kFailMetadataWrites});
  ASSERT_TRUE(written(mount.mountpoint() / "file", kContent));

  // When
  const ProcessResult result = unmounted(mount.mountpoint());

  // Then
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_NE(result.stderr_output.find("could not be recorded"), std::string::npos)
      << result.stderr_output;
  EXPECT_EQ(mount.wait_for_exit(/*expected=*/2), 2);
}

// TE-15-05
TEST_F(UmountCommandTest, CannotConfirmWhenTheDaemonDies) {
  // Given
  const FormattedImage image("killed");
  ASSERT_TRUE(image.is_ready);
  MountedImage mount(image.disc.path(), {}, {"RURIFS_TEST_KILL_AFTER_WRITES=1"});
  ASSERT_TRUE(written(mount.mountpoint() / "file", kContent));

  // When
  const ProcessResult result = unmounted(mount.mountpoint());

  // Then
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_FALSE(result.stderr_output.empty());
  EXPECT_TRUE(mount.wait_until_killed());
}

// TE-15-06
TEST_F(UmountCommandTest, UnmountsOnlyTheGivenMount) {
  // Given
  const FormattedImage image("one");
  const FormattedImage other_image("other");
  ASSERT_TRUE(image.is_ready && other_image.is_ready);
  MountedImage mount(image.disc.path());
  MountedImage other(other_image.disc.path());
  ASSERT_TRUE(written(other.mountpoint() / "file", kContent));

  // When
  const ProcessResult result = unmounted(mount.mountpoint());

  // Then
  EXPECT_EQ(result.exit_code, 0) << result.stderr_output;
  EXPECT_EQ(mount.wait_for_exit(), 0);
  EXPECT_EQ(read_all(other.mountpoint() / "file"), kContent);
  EXPECT_EQ(other.unmount(), 0);
}

// TE-15-07
TEST_F(UmountCommandTest, DoesNotMistakeAnEarlierMountThatHasNotEnded) {
  // Given
  const FormattedImage image("stopped");
  const FormattedImage other_image("next");
  ASSERT_TRUE(image.is_ready && other_image.is_ready);
  MountedImage stopped(image.disc.path());
  // 前のデーモンが接続口を閉じないまま、空いたデバイス番号が次のマウントに使われるようにする
  ::kill(stopped.daemon_pid(), SIGSTOP);
  stopped.detach();
  MountedImage next(other_image.disc.path(), {}, {"RURIFS_TEST_KILL_AFTER_WRITES=1"});
  ASSERT_TRUE(written(next.mountpoint() / "file", kContent));

  // When
  const ProcessResult result = unmounted(next.mountpoint());
  ::kill(stopped.daemon_pid(), SIGCONT);

  // Then
  EXPECT_EQ(result.exit_code, 2);
  EXPECT_TRUE(next.wait_until_killed());
  EXPECT_EQ(stopped.wait_for_exit(), 0);
}

// TE-15-08
TEST_F(UmountCommandTest, DoesNotKillADaemonThatEndsAtOnce) {
  // Given
  const FormattedImage image("read-only");
  ASSERT_TRUE(image.is_ready);

  for (int round = 0; round < 20; ++round) {
    MountedImage mount(image.disc.path(), {"-o", "ro"});

    // When
    const ProcessResult result = unmounted(mount.mountpoint());

    // Then
    EXPECT_EQ(result.exit_code, 0) << result.stderr_output;
    EXPECT_EQ(mount.wait_for_exit(), 0);
  }
}

// TE-15-09
TEST_F(UmountCommandTest, RejectsADirectoryThatIsNotAMount) {
  EXPECT_EQ(unmounted(std::filesystem::temp_directory_path()).exit_code, 1);
}

}  // namespace
}  // namespace rurifs::e2e
