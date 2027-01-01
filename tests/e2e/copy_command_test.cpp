#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/dos_attributes.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/writable_image.hpp"
#include "support/image/icb_builder.hpp"
#include "support/image/image_builder.hpp"

namespace rurifs::e2e {
namespace {

constexpr std::size_t kContentBytes = 300'000;
constexpr std::size_t kAppendedBytes = 100'000;
constexpr std::size_t kHoleBytes = std::size_t{1024} * 1024;
constexpr std::size_t kEmbeddedBytes = 1000;

struct CopyCommand {
  std::string_view name;
  std::string_view script;
};

constexpr std::array kCommands{
    CopyCommand{.name = "cp", .script = R"sh(cp "$1" "$2")sh"},
    CopyCommand{.name = "cp-sparse-never", .script = R"sh(cp --sparse=never "$1" "$2")sh"},
    CopyCommand{.name = "sync-cp", .script = R"sh(sync "$1" && cp "$1" "$2")sh"},
    CopyCommand{.name = "rsync", .script = R"sh(rsync "$1" "$2")sh"},
    CopyCommand{.name = "tar", .script = R"sh(
        tar -C "$(dirname "$1")" -cf "$3/a.tar" "$(basename "$1")" && tar -xOf "$3/a.tar" > "$2"
        )sh"},
    CopyCommand{.name = "tar-sparse", .script = R"sh(
        tar -C "$(dirname "$1")" -cSf "$3/a.tar" "$(basename "$1")" && tar -xOf "$3/a.tar" > "$2"
        )sh"},
    CopyCommand{.name = "cat", .script = R"sh(cat "$1" > "$2")sh"},
    CopyCommand{.name = "mv", .script = R"sh(mv "$1" "$2" && test ! -e "$1")sh"},
};

constexpr std::span kCommandsWithoutMove = std::span{kCommands}.first(kCommands.size() - 1);

std::string content_of(std::size_t length) {
  std::string content(length, '\0');
  for (std::size_t index = 0; index < length; ++index) {
    content[index] = static_cast<char>('A' + (index % 23));
  }
  return content;
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), {}};
}

bool wrote(const std::filesystem::path& path, std::string_view content,
           std::ios::openmode mode = std::ios::binary) {
  std::ofstream stream(path, mode);
  stream.write(content.data(), static_cast<std::streamsize>(content.size()));
  stream.close();
  return !stream.fail();
}

void expect_copied(const CopyCommand& command, const std::filesystem::path& source,
                   const std::filesystem::path& destination, const std::filesystem::path& work) {
  const ProcessResult result =
      run_program("/bin/sh", {"-c", std::string{command.script}, "sh", source.string(),
                              destination.string(), work.string()});
  EXPECT_EQ(result.exit_code, 0) << command.name << ": " << result.stderr_output;
}

// 大きい内容を失敗の出力に並べないよう、一致したかだけを比べる。
void expect_content(std::string_view name, const std::filesystem::path& path,
                    const std::string& expected) {
  EXPECT_TRUE(read_file(path) == expected) << name << ": the content differs";
}

class WorkDirectory {
 public:
  WorkDirectory() {
    std::string pattern = (std::filesystem::temp_directory_path() / "rurifs-copy-XXXXXX").string();
    if (::mkdtemp(pattern.data()) != nullptr) {
      path_ = pattern;
    }
  }
  ~WorkDirectory() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }
  WorkDirectory(const WorkDirectory&) = delete;
  WorkDirectory& operator=(const WorkDirectory&) = delete;
  WorkDirectory(WorkDirectory&&) = delete;
  WorkDirectory& operator=(WorkDirectory&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

 private:
  std::filesystem::path path_;
};

class CopyTestBase {
 protected:
  void mount(std::vector<std::string> args = {}) {
    mounted_.reset();
    mounted_ = std::make_unique<MountedImage>(image_path_, std::move(args));
  }

  [[nodiscard]] std::filesystem::path inside(std::string_view prefix,
                                             const CopyCommand& command) const {
    return mounted_->mountpoint() / (std::string{prefix} + std::string{command.name});
  }

  [[nodiscard]] std::filesystem::path outside(std::string_view prefix,
                                              const CopyCommand& command) const {
    return work_.path() / (std::string{prefix} + std::string{command.name});
  }

  void expect_copies_outside(std::string_view expected) {
    for (const CopyCommand& command : kCommands) {
      expect_copied(command, inside("src-", command), outside("dst-", command), work_.path());
      expect_content(command.name, outside("dst-", command), std::string{expected});
    }
  }

  void expect_copies_inside(std::string_view expected) {
    for (const CopyCommand& command : kCommands) {
      expect_copied(command, inside("src-", command), inside("dst-", command), work_.path());
      expect_content(command.name, inside("dst-", command), std::string{expected});
    }
    expect_inside_after_remount(expected);
  }

  void expect_inside_after_remount(std::string_view expected) {
    ASSERT_EQ(mounted_->unmount(), 0);
    mount();
    for (const CopyCommand& command : kCommands) {
      expect_content(command.name, inside("dst-", command), std::string{expected});
    }
  }

  std::filesystem::path image_path_;
  WorkDirectory work_;
  std::unique_ptr<MountedImage> mounted_;
};

class CopyCommandTest : public CopyTestBase, public ::testing::TestWithParam<int> {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    image_ = std::make_unique<BlankImage>(GetParam(), "copy");
    ASSERT_EQ(format_image(image_->path()).exit_code, 0);
    image_path_ = image_->path();
    mount();
  }

  // イメージを消す前にアンマウントする。記録していないデータを、アンマウントでイメージに書くためである。
  void TearDown() override { mounted_.reset(); }

  void write_sources(std::string_view content) {
    for (const CopyCommand& command : kCommands) {
      ASSERT_TRUE(wrote(inside("src-", command), content));
    }
  }

  void record_sources(std::string_view content) {
    write_sources(content);
    ASSERT_EQ(mounted_->unmount(), 0);
    mount();
  }

  std::string append_to_recorded_sources() {
    const std::string content = content_of(kContentBytes + kAppendedBytes);
    record_sources(std::string_view{content}.substr(0, kContentBytes));
    for (const CopyCommand& command : kCommands) {
      EXPECT_TRUE(wrote(inside("src-", command), std::string_view{content}.substr(kContentBytes),
                        std::ios::binary | std::ios::app));
    }
    return content;
  }

  std::string write_into_holes() {
    const std::string written = content_of(kContentBytes);
    constexpr std::size_t kOffset = 400'000;
    std::string content(kHoleBytes, '\0');
    content.replace(kOffset, written.size(), written);
    for (const CopyCommand& command : kCommands) {
      const int fd = ::open(inside("src-", command).c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
      EXPECT_GE(fd, 0);
      EXPECT_EQ(::ftruncate(fd, kHoleBytes), 0);
      EXPECT_EQ(::pwrite(fd, written.data(), written.size(), kOffset),
                static_cast<::ssize_t>(written.size()));
      EXPECT_EQ(::close(fd), 0);
    }
    return content;
  }

  void copy_into_the_mount(std::string_view content) {
    for (const CopyCommand& command : kCommands) {
      ASSERT_TRUE(wrote(outside("src-", command), content));
      expect_copied(command, outside("src-", command), inside("dst-", command), work_.path());
    }
  }

  std::unique_ptr<BlankImage> image_;
};

INSTANTIATE_TEST_SUITE_P(Media, CopyCommandTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

// TE-13-01
TEST_P(CopyCommandTest, CopiesAJustWrittenFileOutOfTheMount) {
  // Given
  const std::string content = content_of(kContentBytes);
  write_sources(content);

  // When / Then
  expect_copies_outside(content);
}

// TE-13-02
TEST_P(CopyCommandTest, CopiesAJustAppendedFileOutOfTheMount) {
  // Given
  const std::string content = append_to_recorded_sources();

  // When / Then
  expect_copies_outside(content);
}

// TE-13-03
TEST_P(CopyCommandTest, CopiesAFileJustWrittenIntoAHoleOutOfTheMount) {
  // Given
  const std::string content = write_into_holes();

  // When / Then
  expect_copies_outside(content);
}

// TE-13-04
TEST_P(CopyCommandTest, CopiesARecordedFileOutOfTheMount) {
  // Given
  const std::string content = content_of(kContentBytes);
  record_sources(content);

  // When / Then
  expect_copies_outside(content);
}

// TE-13-05
TEST_P(CopyCommandTest, CopiesAJustWrittenFileInsideTheMount) {
  // Given
  const std::string content = content_of(kContentBytes);
  write_sources(content);

  // When / Then
  expect_copies_inside(content);
}

// TE-13-06
TEST_P(CopyCommandTest, CopiesAJustAppendedFileInsideTheMount) {
  // Given
  const std::string content = append_to_recorded_sources();

  // When / Then
  expect_copies_inside(content);
}

// TE-13-07
TEST_P(CopyCommandTest, CopiesAFileJustWrittenIntoAHoleInsideTheMount) {
  // Given
  const std::string content = write_into_holes();

  // When / Then
  expect_copies_inside(content);
}

// TE-13-08
TEST_P(CopyCommandTest, CopiesARecordedFileInsideTheMount) {
  // Given
  const std::string content = content_of(kContentBytes);
  record_sources(content);

  // When / Then
  expect_copies_inside(content);
}

// TE-13-09
TEST_P(CopyCommandTest, CopiesAFileIntoTheMount) {
  // Given
  const std::string content = content_of(kContentBytes);

  // When
  copy_into_the_mount(content);

  // Then
  for (const CopyCommand& command : kCommands) {
    expect_content(command.name, inside("dst-", command), content);
  }
}

// TE-13-10
TEST_P(CopyCommandTest, KeepsAFileCopiedIntoTheMountAfterRemounting) {
  // Given
  const std::string content = content_of(kContentBytes);

  // When
  copy_into_the_mount(content);

  // Then
  expect_inside_after_remount(content);
}

class EmbeddedCopyTest : public CopyTestBase, public ::testing::Test {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    image_path_ = image_directory_.path() / "embedded.img";
    const std::vector<std::byte> bytes =
        image::ImageBuilder{}
            .with_partition_access_type(4)
            .with_space_bitmaps()
            .with_permissions(image::kAllPermissionsGranted, image::kAllPermissionsGranted)
            .with_regular_file_content(content_)
            .build();
    std::ofstream stream(image_path_, std::ios::binary);
    for (const std::byte value : bytes) {
      stream.put(std::to_integer<char>(value));
    }
    stream.close();
    ASSERT_FALSE(stream.fail());
  }

  void TearDown() override { mounted_.reset(); }

  [[nodiscard]] std::filesystem::path embedded_file() const {
    return mounted_->mountpoint() / std::string{image::kRegularFileName};
  }

  void expect_embedded_copies_outside(std::span<const CopyCommand> commands) {
    for (const CopyCommand& command : commands) {
      expect_copied(command, embedded_file(), outside("dst-", command), work_.path());
      expect_content(command.name, outside("dst-", command), content_);
    }
  }

  std::string content_ = content_of(kEmbeddedBytes);
  WorkDirectory image_directory_;
};

// TE-13-11
TEST_F(EmbeddedCopyTest, CopiesAnEmbeddedFileOutOfAWritableMount) {
  // Given
  mount({"-o", "rw"});

  // When / Then
  expect_embedded_copies_outside(kCommands);
}

// TE-13-12
TEST_F(EmbeddedCopyTest, CopiesAnEmbeddedFileOutOfAReadOnlyMount) {
  // Given
  mount({"-o", "ro"});

  // When / Then
  expect_embedded_copies_outside(kCommandsWithoutMove);
}

// TE-13-13
TEST_F(EmbeddedCopyTest, CopiesAnEmbeddedFileInsideTheMount) {
  // Given
  mount({"-o", "rw"});

  // When
  for (const CopyCommand& command : kCommands) {
    expect_copied(command, embedded_file(), inside("dst-", command), work_.path());
    expect_content(command.name, inside("dst-", command), content_);
  }

  // Then
  expect_inside_after_remount(content_);
}

// $1 はコピー元のディレクトリ、$2 は作るコピー先のディレクトリ、$3 は作業用のディレクトリ。
struct TreeCommand {
  std::string_view name;
  std::string_view script;
  bool copies_xattrs;
};

constexpr std::array kTreeCommands{
    TreeCommand{.name = "cp-a", .script = R"sh(cp -a "$1" "$2")sh", .copies_xattrs = true},
    TreeCommand{.name = "tar",
                .script = R"sh(
        tar -C "$1" -cf "$3/t.tar" . && mkdir "$2" && tar -C "$2" -xf "$3/t.tar"
        )sh",
                .copies_xattrs = false},
    TreeCommand{.name = "tar-xattrs",
                .script = R"sh(
        tar --xattrs -C "$1" -cf "$3/t.tar" . && mkdir "$2" && tar --xattrs -C "$2" -xf "$3/t.tar"
        )sh",
                .copies_xattrs = true},
    TreeCommand{.name = "rsync-aX", .script = R"sh(rsync -aX "$1/" "$2")sh", .copies_xattrs = true},
    TreeCommand{.name = "mv",
                .script = R"sh(cp -a "$1" "$3/moved" && mv "$3/moved" "$2")sh",
                .copies_xattrs = true},
};

// 2020-01-02 03:04:05 UTC
constexpr std::time_t kPastSeconds = 1'577'934'245;

class TreeCopyTest : public CopyCommandTest {
 protected:
  void SetUp() override {
    CopyCommandTest::SetUp();
    if (IsSkipped() || HasFatalFailure()) {
      return;
    }
    source_ = work_.path() / "tree";
    ASSERT_TRUE(std::filesystem::create_directory(source_));
    ASSERT_TRUE(wrote(source_ / "file", content_));
    ASSERT_EQ(::link((source_ / "file").c_str(), (source_ / "alias").c_str()), 0);
    ASSERT_TRUE(wrote(source_ / "tagged", content_));
    ASSERT_EQ(::setxattr((source_ / "tagged").c_str(), "user.tag", kTag.data(), kTag.size(), 0), 0);
    ASSERT_EQ(::symlink("file", (source_ / "link").c_str()), 0);
    const std::array<timespec, 2> times{timespec{.tv_sec = kPastSeconds, .tv_nsec = 0},
                                        timespec{.tv_sec = kPastSeconds, .tv_nsec = 0}};
    ASSERT_EQ(::utimensat(AT_FDCWD, (source_ / "link").c_str(), times.data(), AT_SYMLINK_NOFOLLOW),
              0);
  }

  [[nodiscard]] std::filesystem::path copied(const TreeCommand& command) const {
    return mounted_->mountpoint() / std::string{command.name};
  }

  void copy_trees() { copy_trees_from(source_); }

  void copy_trees_from(const std::filesystem::path& source) {
    for (const TreeCommand& command : kTreeCommands) {
      const ProcessResult result =
          run_program("/bin/sh", {"-c", std::string{command.script}, "sh", source.string(),
                                  copied(command).string(), work_.path().string()});
      EXPECT_EQ(result.exit_code, 0) << command.name;
      EXPECT_EQ(result.stderr_output, "") << command.name;
    }
  }

  static constexpr std::string_view kTag = "value";
  std::string content_ = content_of(kEmbeddedBytes);
  std::filesystem::path source_;
};

INSTANTIATE_TEST_SUITE_P(Media, TreeCopyTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

// TE-13-14
TEST_P(TreeCopyTest, CopiesADirectoryIntoTheMountWithoutAnyError) { copy_trees(); }

// TE-13-15
TEST_P(TreeCopyTest, KeepsTheTimeOfACopiedSymlinkAfterRemounting) {
  // Given
  copy_trees();

  // When
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();

  // Then
  for (const TreeCommand& command : kTreeCommands) {
    struct stat attributes{};
    ASSERT_EQ(::lstat((copied(command) / "link").c_str(), &attributes), 0) << command.name;
    EXPECT_EQ(attributes.st_mtim.tv_sec, kPastSeconds) << command.name;
    EXPECT_EQ(attributes.st_mtim.tv_nsec, 0) << command.name;
  }
}

std::string tag_of(const std::filesystem::path& path) {
  std::array<char, 16> value{};
  const ::ssize_t length = ::getxattr(path.c_str(), "user.tag", value.data(), value.size());
  return length < 0 ? std::string{} : std::string(value.data(), static_cast<std::size_t>(length));
}

// TE-13-16
TEST_P(TreeCopyTest, KeepsTheExtendedAttributeOfACopiedFileAfterRemounting) {
  // Given
  copy_trees();

  // When
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();

  // Then
  for (const TreeCommand& command : kTreeCommands) {
    if (!command.copies_xattrs) {
      continue;
    }
    expect_content(command.name, copied(command) / "tagged", content_);
    EXPECT_EQ(tag_of(copied(command) / "tagged"), kTag) << command.name;
  }
}

// TE-13-17
TEST_P(TreeCopyTest, DoesNotCopyTheCreationTimeOfAFile) {
  // Given
  const std::filesystem::path source = mounted_->mountpoint() / "source";
  ASSERT_TRUE(std::filesystem::create_directory(source));
  ASSERT_TRUE(wrote(source / "file", content_));
  const FileTime started = now_in_microseconds();

  // When
  copy_trees_from(source);

  // Then
  for (const TreeCommand& command : kTreeCommands) {
    std::array<char, kDosAttribBytes> value{};
    ASSERT_EQ(
        ::getxattr((copied(command) / "file").c_str(), kDosAttribName, value.data(), value.size()),
        static_cast<::ssize_t>(value.size()))
        << command.name;
    const std::optional<FileTime> created = creation_time_of(value);
    ASSERT_TRUE(created.has_value()) << command.name;
    EXPECT_GE(*created, started) << command.name;
  }
}

}  // namespace
}  // namespace rurifs::e2e
