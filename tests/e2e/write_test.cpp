#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/falloc.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/file_descriptor.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/writable_image.hpp"
#include "support/image/image_builder.hpp"

namespace rurifs::e2e {
namespace {

constexpr std::size_t kEccBlockBytes = 65536;
constexpr std::string_view kWritten = "WORLD";

class WriteFixture : public ::testing::Test {
 protected:
  void set_up_image(int profile) {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    std::ranges::replace(name, '/', '-');
    image_ = std::make_unique<WritableImage>(profile, "write-" + name);
    ASSERT_TRUE(image_->is_ready());
  }

  void TearDown() override {
    mounted_.reset();
    image_.reset();
  }

  void mount(std::vector<std::string> extra_args = {}) {
    mounted_ = std::make_unique<MountedImage>(image_->path(), std::move(extra_args));
  }

  [[nodiscard]] std::filesystem::path file(std::string_view name) const {
    return mounted_->mountpoint() / std::string{name};
  }

  [[nodiscard]] std::uint64_t free_blocks() const {
    struct statvfs stat{};
    if (::statvfs(mounted_->mountpoint().c_str(), &stat) != 0) {
      return 0;
    }
    return stat.f_bfree;
  }

  // 間隔 1 秒の書き出しを、ログで待てるようにマウントする。
  void mount_with_log() {
    mounted_ = std::make_unique<MountedImage>(
        image_->path(), std::vector<std::string>{"-o", "flush_interval=1", "-o", "log_level=debug"},
        std::vector<std::string>{}, log());
  }

  [[nodiscard]] std::filesystem::path log() const { return image_->path().string() + ".log"; }

  std::unique_ptr<WritableImage> image_;
  std::unique_ptr<MountedImage> mounted_;
};

class WriteTest : public WriteFixture, public ::testing::WithParamInterface<int> {
 protected:
  void SetUp() override { set_up_image(GetParam()); }
};

class WriteOnBdReTest : public WriteFixture {
 protected:
  void SetUp() override { set_up_image(kProfileBdRe); }
};

class WriteOnBdRTest : public WriteFixture {
 protected:
  void SetUp() override { set_up_image(kProfileBdR); }
};

INSTANTIATE_TEST_SUITE_P(Media, WriteTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

bool written_by_another_process(const std::filesystem::path& path, off_t offset,
                                std::string_view data) {
  const ::pid_t pid = ::fork();
  if (pid == 0) {
    const int fd = ::open(path.c_str(), O_WRONLY);
    const ::ssize_t written = fd < 0 ? -1 : ::pwrite(fd, data.data(), data.size(), offset);
    ::_exit(std::cmp_equal(written, data.size()) ? 0 : 1);
  }
  int status = 0;
  ::waitpid(pid, &status, 0);
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::string read_all(int fd, std::size_t length) {
  std::string out(length, '\0');
  const ::ssize_t got = ::pread(fd, out.data(), length, 0);
  out.resize(got < 0 ? 0 : static_cast<std::size_t>(got));
  return out;
}

// TE-07-01
TEST_P(WriteTest, AnotherProcessReadsWhatWasWritten) {
  // Given
  mount();
  const FileDescriptor opened(file(image::kExternalFileName), O_RDONLY);
  const int fd = opened.get();
  ASSERT_GE(fd, 0);
  const std::string before = read_all(fd, image::kExternalFileContent.size());
  ASSERT_EQ(before, image::kExternalFileContent);

  // When
  ASSERT_TRUE(written_by_another_process(file(image::kExternalFileName), 0, kWritten));
  const std::string after = read_all(fd, kWritten.size());

  // Then
  EXPECT_EQ(after, kWritten);
}

// TE-07-02
TEST_P(WriteTest, AnotherProcessSeesTheExtendedSize) {
  // Given
  mount();
  const FileDescriptor opened(file(image::kExternalFileName), O_RDONLY);
  const int fd = opened.get();
  ASSERT_GE(fd, 0);
  const std::string before = read_all(fd, image::kExternalFileContent.size());
  ASSERT_EQ(before, image::kExternalFileContent);
  const auto end = static_cast<off_t>(image::kExternalFileContent.size());

  // When
  ASSERT_TRUE(written_by_another_process(file(image::kExternalFileName), end, kWritten));
  struct stat attributes{};
  const int stated = ::fstat(fd, &attributes);

  // Then
  ASSERT_EQ(stated, 0);
  EXPECT_EQ(attributes.st_size, end + static_cast<off_t>(kWritten.size()));
}

// TE-07-03
TEST_P(WriteTest, ReadsWhatWasWrittenAfterRemounting) {
  // Given
  mount();
  ASSERT_TRUE(written_by_another_process(file(image::kRegularFileName), 0, kWritten));
  ASSERT_EQ(mounted_->unmount(), 0);

  // When
  mount();
  const FileDescriptor opened(file(image::kRegularFileName), O_RDONLY);
  const int fd = opened.get();
  ASSERT_GE(fd, 0);
  const std::string content = read_all(fd, kWritten.size());

  // Then
  EXPECT_EQ(content, kWritten);
}

// TE-07-04
TEST_P(WriteTest, ReadsWhatWasWrittenFromTheDiscAfterTheFlushInterval) {
  // Given
  mount_with_log();
  const FileDescriptor opened(file(image::kExternalFileName), O_RDWR);
  const int fd = opened.get();
  ASSERT_GE(fd, 0);
  ASSERT_EQ(::pwrite(fd, kWritten.data(), kWritten.size(), 0),
            static_cast<::ssize_t>(kWritten.size()));
  ASSERT_TRUE(wait_for_flushes(log(), 1));

  // When
  const int dropped = ::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
  const std::string content = read_all(fd, kWritten.size());

  // Then
  EXPECT_EQ(dropped, 0);
  EXPECT_EQ(content, kWritten);
}

// TE-07-05
TEST_P(WriteTest, ReportsLessFreeSpaceAfterEachFlush) {
  // Given
  mount_with_log();
  const FileDescriptor opened(file(image::kRegularFileName), O_RDWR);
  const int fd = opened.get();
  ASSERT_GE(fd, 0);
  const std::string block(kEccBlockBytes, 'a');
  ASSERT_EQ(::pwrite(fd, block.data(), block.size(), 0), static_cast<::ssize_t>(block.size()));
  ASSERT_TRUE(wait_for_flushes(log(), 1));
  const std::uint64_t before = free_blocks();

  // When
  ASSERT_EQ(::pwrite(fd, block.data(), block.size(), static_cast<off_t>(kEccBlockBytes)),
            static_cast<::ssize_t>(block.size()));
  ASSERT_TRUE(wait_for_flushes(log(), 2));
  const std::uint64_t after = free_blocks();

  // Then
  EXPECT_LT(after, before);
}

// TE-07-06
TEST_F(WriteOnBdReTest, KeepsTheSizeTheModeAndTheReservationAfterRemounting) {
  // Given
  const std::vector<std::string> owned{"-o", "uid=" + std::to_string(::getuid())};
  mount(owned);
  const std::filesystem::path path = file(image::kRegularFileName);
  ASSERT_EQ(::truncate(path.c_str(), 100), 0);
  ASSERT_EQ(::chmod(path.c_str(), 0640), 0);
  {
    const FileDescriptor opened(path, O_RDWR);
    ASSERT_GE(opened.get(), 0);
    ASSERT_EQ(::fallocate(opened.get(), FALLOC_FL_KEEP_SIZE, 0, static_cast<off_t>(kEccBlockBytes)),
              0);
  }
  ASSERT_EQ(mounted_->unmount(), 0);

  // When
  mount(owned);
  struct stat attributes{};
  const int stated = ::stat(file(image::kRegularFileName).c_str(), &attributes);

  // Then
  ASSERT_EQ(stated, 0);
  EXPECT_EQ(attributes.st_size, 100);
  EXPECT_EQ(attributes.st_mode & 0777U, 0640U);
  EXPECT_EQ(attributes.st_blocks, static_cast<blkcnt_t>(kEccBlockBytes / 512));
}

// TE-07-07
TEST_P(WriteTest, TruncatesAFileOpenedWithOTrunc) {
  // Given
  mount();
  ASSERT_TRUE(written_by_another_process(file(image::kRegularFileName), 0, kWritten));

  // When
  const FileDescriptor opened(file(image::kRegularFileName), O_WRONLY | O_TRUNC);
  struct stat attributes{};
  const int stated = ::stat(file(image::kRegularFileName).c_str(), &attributes);

  // Then
  EXPECT_GE(opened.get(), 0);
  ASSERT_EQ(stated, 0);
  EXPECT_EQ(attributes.st_size, 0);
}

// TE-07-08
TEST_P(WriteTest, RefusesTheCollapseAndInsertModes) {
  // Given
  mount();
  const FileDescriptor opened(file(image::kRegularFileName), O_RDWR);
  ASSERT_GE(opened.get(), 0);
  std::vector<int> errors;

  // When
  for (const int mode : {FALLOC_FL_COLLAPSE_RANGE, FALLOC_FL_INSERT_RANGE}) {
    for (const off_t offset : {off_t{0}, off_t{100}}) {
      errno = 0;
      static_cast<void>(::fallocate(opened.get(), mode, offset, 2048));
      errors.push_back(errno);
    }
  }

  // Then
  EXPECT_EQ(errors, std::vector<int>(4, EOPNOTSUPP));
}

// TE-07-09
TEST_P(WriteTest, StaysWritableAfterReservingBeyondTheSize) {
  // Given
  mount();
  {
    const FileDescriptor opened(file(image::kRegularFileName), O_RDWR);
    ASSERT_GE(opened.get(), 0);
    struct stat attributes{};
    ASSERT_EQ(::fstat(opened.get(), &attributes), 0);
    ASSERT_EQ(::fallocate(opened.get(), FALLOC_FL_KEEP_SIZE, attributes.st_size,
                          static_cast<off_t>(kEccBlockBytes)),
              0);
  }
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();

  // When
  const FileDescriptor created(file("NEW.TXT"), O_WRONLY | O_CREAT, 0644);

  // Then
  EXPECT_GE(created.get(), 0);
}

// TE-07-10
TEST_F(WriteOnBdRTest, KeepsTheSizeAndTheModeWithoutTheReservationAfterRemounting) {
  // Given
  const std::vector<std::string> owned{"-o", "uid=" + std::to_string(::getuid())};
  mount(owned);
  const std::filesystem::path path = file(image::kRegularFileName);
  ASSERT_EQ(::truncate(path.c_str(), 100), 0);
  ASSERT_EQ(::chmod(path.c_str(), 0640), 0);
  {
    const FileDescriptor opened(path, O_RDWR);
    ASSERT_GE(opened.get(), 0);
    ASSERT_EQ(::fallocate(opened.get(), FALLOC_FL_KEEP_SIZE, 0, static_cast<off_t>(kEccBlockBytes)),
              0);
  }
  ASSERT_EQ(mounted_->unmount(), 0);

  // When
  mount(owned);
  struct stat attributes{};
  const int stated = ::stat(file(image::kRegularFileName).c_str(), &attributes);

  // Then
  ASSERT_EQ(stated, 0);
  EXPECT_EQ(attributes.st_size, 100);
  EXPECT_EQ(attributes.st_mode & 0777U, 0640U);
  EXPECT_EQ(attributes.st_blocks, 1);
}

// Metadata File の Extended File Entry の Descriptor Tag の Checksum を壊す。
bool corrupted_metadata_file_entry(const std::filesystem::path& image) {
  constexpr std::streamoff kBlockBytes = 2048;
  constexpr std::streamoff kTagChecksum = 4;
  constexpr std::size_t kFileType = 27;
  constexpr char kMetadataFileType = static_cast<char>(250);
  std::fstream stream(image, std::ios::binary | std::ios::in | std::ios::out);
  std::array<char, 32> head{};
  for (std::streamoff offset = 0; stream.seekg(offset) && stream.read(head.data(), head.size());
       offset += kBlockBytes) {
    // Tag Identifier 266 は Extended File Entry。
    if (head[0] == 0x0A && head[1] == 0x01 && head[kFileType] == kMetadataFileType) {
      stream.seekp(offset + kTagChecksum);
      stream.put(static_cast<char>(head[kTagChecksum] ^ 1));
      return stream.good();
    }
  }
  return false;
}

// TE-07-11
TEST_F(WriteOnBdRTest, RecordsOnABdRMountedFromTheMetadataMirrorFile) {
  // Given
  ASSERT_TRUE(corrupted_metadata_file_entry(image_->path()));
  mount();
  {
    std::ofstream out(file("a"));
    out << "a";
    out.close();
    ASSERT_FALSE(out.fail());
  }
  ASSERT_EQ(mounted_->unmount(), 0);

  // When
  mount();

  // Then
  std::ifstream in(file("a"));
  const std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  EXPECT_EQ(content, "a");
}

bool replaced_state(const std::filesystem::path& image, const std::string& key,
                    const std::string& value) {
  const std::filesystem::path path = image.string() + ".media";
  std::ifstream in(path);
  std::string text;
  std::string line;
  bool replaced = false;
  while (std::getline(in, line)) {
    if (line.starts_with(key + " ")) {
      line = key;
      line += ' ';
      line += value;
      replaced = true;
    }
    text += line;
    text += '\n';
  }
  in.close();
  std::ofstream out(path, std::ios::trunc);
  out << text;
  out.close();
  return replaced && !out.fail();
}

class FinalizedBdRTest : public WriteFixture {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(set_up_image(kProfileBdR));
    if (IsSkipped()) {
      return;
    }
    ASSERT_TRUE(replaced_state(image_->path(), "disc_status", "2"));
    ASSERT_TRUE(replaced_state(image_->path(), "last_session_state", "3"));
  }

  [[nodiscard]] std::string external_file() const {
    const FileDescriptor opened(file(image::kExternalFileName), O_RDONLY);
    return read_all(opened.get(), image::kExternalFileContent.size());
  }
};

// TE-07-14
TEST_F(FinalizedBdRTest, MountsReadOnlyByDefault) {
  // When
  mount();
  struct statvfs stat{};
  const int result = ::statvfs(mounted_->mountpoint().c_str(), &stat);

  // Then
  ASSERT_EQ(result, 0);
  EXPECT_NE(stat.f_flag & ST_RDONLY, 0U);
}

// TE-07-15
TEST_F(FinalizedBdRTest, ReadsTheRecordedFile) {
  // When
  mount();
  const std::string content = external_file();

  // Then
  EXPECT_EQ(content, image::kExternalFileContent);
}

// TE-07-16
TEST_F(FinalizedBdRTest, RejectsOpeningForWrite) {
  // Given
  mount();

  // When
  const FileDescriptor opened(file(image::kRegularFileName), O_WRONLY);
  const int open_errno = errno;

  // Then
  EXPECT_LT(opened.get(), 0);
  EXPECT_EQ(open_errno, EROFS);
}

// TE-07-17
TEST_F(FinalizedBdRTest, FailsWithRwBecauseTheDiscIsFinalized) {
  // Given
  const std::filesystem::path mountpoint = image_->path().parent_path() / "mnt";
  std::filesystem::create_directories(mountpoint);

  // When
  const ProcessResult result =
      run_rurifs({image_->path().string(), mountpoint.string(), "-f", "-o", "rw"});

  // Then
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_NE(result.stderr_output.find("the BD-R is finalized"), std::string::npos)
      << result.stderr_output;
}

// TE-07-18
TEST_F(FinalizedBdRTest, ReadsTheRecordedFileWithoutPseudoOverwrite) {
  // Given
  ASSERT_TRUE(replaced_state(image_->path(), "pow_feature", "0"));

  // When
  mount();
  const std::string content = external_file();

  // Then
  EXPECT_EQ(content, image::kExternalFileContent);
}

constexpr off_t kFarOffset = off_t{1024} * 1024;

// フォーマットしてから、小さい `FILE.TXT` を作り、その終わりから離れた位置の 64 KiB を、サイズを
// 変えずに予約して再マウントした BD-RE。
class ReservedFarTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    image_ = std::make_unique<BlankImage>(
        kProfileBdRe,
        std::string{"write-"} + ::testing::UnitTest::GetInstance()->current_test_info()->name());
    ASSERT_EQ(format_image(image_->path()).exit_code, 0);
    mounted_ = std::make_unique<MountedImage>(image_->path());
    ASSERT_TRUE(reserved_far());
    ASSERT_NO_FATAL_FAILURE(remount());
  }

  void TearDown() override {
    mounted_.reset();
    image_.reset();
  }

  void remount() {
    ASSERT_EQ(mounted_->unmount(), 0);
    mounted_ = std::make_unique<MountedImage>(image_->path());
  }

  [[nodiscard]] std::filesystem::path file(std::string_view name) const {
    return mounted_->mountpoint() / std::string{name};
  }

  [[nodiscard]] bool reserved_far() const {
    const FileDescriptor opened(file(image::kRegularFileName), O_RDWR | O_CREAT, 0644);
    return opened.get() >= 0 &&
           std::cmp_equal(::write(opened.get(), kWritten.data(), kWritten.size()),
                          kWritten.size()) &&
           ::fallocate(opened.get(), FALLOC_FL_KEEP_SIZE, kFarOffset,
                       static_cast<off_t>(kEccBlockBytes)) == 0;
  }

  std::unique_ptr<BlankImage> image_;
  std::unique_ptr<MountedImage> mounted_;
};

// TE-07-12
TEST_F(ReservedFarTest, StaysWritableAfterRemounting) {
  // When
  const FileDescriptor created(file("NEW.TXT"), O_WRONLY | O_CREAT, 0644);

  // Then
  EXPECT_GE(created.get(), 0);
}

// TE-07-13
TEST_F(ReservedFarTest, UsesNoMoreBlocksWhenWritingToTheReservation) {
  // Given
  struct stat before{};
  ASSERT_EQ(::stat(file(image::kRegularFileName).c_str(), &before), 0);

  // When
  const bool is_written = written_by_another_process(file(image::kRegularFileName), kFarOffset,
                                                     std::string(kEccBlockBytes, 'x'));
  ASSERT_NO_FATAL_FAILURE(remount());
  struct stat after{};
  ASSERT_EQ(::stat(file(image::kRegularFileName).c_str(), &after), 0);

  // Then
  EXPECT_TRUE(is_written);
  EXPECT_EQ(after.st_size, kFarOffset + static_cast<off_t>(kEccBlockBytes));
  EXPECT_EQ(after.st_blocks, before.st_blocks);
}

}  // namespace
}  // namespace rurifs::e2e
