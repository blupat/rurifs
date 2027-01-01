#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/file_descriptor.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/writable_image.hpp"

namespace rurifs::e2e {
namespace {

constexpr std::size_t kSmallChunkBytes = 4096;
constexpr int kSmallChunkCount = 64;
constexpr std::size_t kChunkBytes = std::size_t{64} * 1024;
constexpr std::size_t kLargeFileBytes = std::size_t{8} * 1024 * 1024;

std::string content_of(std::size_t offset, std::size_t length) {
  std::string content(length, '\0');
  for (std::size_t index = 0; index < length; ++index) {
    content[index] = static_cast<char>('a' + ((offset + index) * 13 % 26));
  }
  return content;
}

bool pwritten(int fd, const std::string& data, std::size_t offset) {
  return std::cmp_equal(::pwrite(fd, data.data(), data.size(), static_cast<off_t>(offset)),
                        data.size());
}

// length に達するか、ファイルの終わり・失敗まで pread(2) を繰り返す（FUSE は短く返すことがある）。
std::string pread_bytes(int fd, std::size_t offset, std::size_t length) {
  std::string out(length, '\0');
  std::size_t done = 0;
  while (done < length) {
    const ::ssize_t got =
        ::pread(fd, out.data() + done, length - done, static_cast<off_t>(offset + done));
    if (got <= 0) {
      break;
    }
    done += static_cast<std::size_t>(got);
  }
  out.resize(done);
  return out;
}

// 書くプロセスが write(2) を終えた長さを、fork した子プロセスと共有する。read-your-writes が
// 保証するのは write(2) が返った後の内容だけで、応答を保留した書き込みの途中の長さは
// fstat(2) に見えても読めるとは限らないため、ファイルの大きさではなくこれを使う。
class SharedProgress {
 public:
  SharedProgress()
      : memory_(::mmap(nullptr, sizeof(std::atomic<std::size_t>), PROT_READ | PROT_WRITE,
                       MAP_SHARED | MAP_ANONYMOUS, -1, 0)) {
    if (memory_ != MAP_FAILED) {
      written_ = new (memory_) std::atomic<std::size_t>{0};
    }
  }
  ~SharedProgress() {
    if (memory_ != MAP_FAILED) {
      ::munmap(memory_, sizeof(std::atomic<std::size_t>));
    }
  }

  SharedProgress(const SharedProgress&) = delete;
  SharedProgress& operator=(const SharedProgress&) = delete;
  SharedProgress(SharedProgress&&) = delete;
  SharedProgress& operator=(SharedProgress&&) = delete;

  [[nodiscard]] bool is_ready() const noexcept { return written_ != nullptr; }
  [[nodiscard]] std::size_t written() const noexcept { return written_->load(); }
  void set_written(std::size_t bytes) noexcept { written_->store(bytes); }

 private:
  void* memory_;
  std::atomic<std::size_t>* written_ = nullptr;
};

// 子プロセスの終了コード。0 なら子プロセスの確かめが通った。
int exit_code_of(::pid_t child) {
  int status = 0;
  ::waitpid(child, &status, 0);
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

class ConcurrentWriteTest : public ::testing::TestWithParam<int> {
 protected:
  void SetUp() override {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    std::ranges::replace(name, '/', '-');
    image_ = std::make_unique<BlankImage>(GetParam(), "concurrent-" + name);
    const ProcessResult formatted = format_image(image_->path());
    ASSERT_EQ(formatted.exit_code, 0) << formatted.stderr_output;
  }

  void TearDown() override {
    mounted_.reset();
    image_.reset();
  }

  void mount(std::vector<std::string> extra_args) {
    mounted_ = std::make_unique<MountedImage>(image_->path(), std::move(extra_args),
                                              std::vector<std::string>{}, log());
  }

  [[nodiscard]] std::filesystem::path file(const std::string& name) const {
    return mounted_->mountpoint() / name;
  }

  [[nodiscard]] std::uint64_t free_blocks() const {
    struct statvfs stat{};
    if (::statvfs(mounted_->mountpoint().c_str(), &stat) != 0) {
      return 0;
    }
    return stat.f_bfree;
  }

  // 空きは書き出しの後に変わる。-o flush_interval=1 の書き出しを待つのに使う。
  [[nodiscard]] std::filesystem::path log() const { return image_->path().string() + ".log"; }

  std::unique_ptr<BlankImage> image_;
  std::unique_ptr<MountedImage> mounted_;
};

INSTANTIATE_TEST_SUITE_P(Media, ConcurrentWriteTest, ::testing::Values(kProfileBdRe, kProfileBdR),
                         media_name);

// 子プロセスで、ファイルが kLargeFileBytes になるまで、書き終えた範囲の全体を先頭から
// 繰り返し読み、書いた内容と比べる。食い違えば終了コード 1、開けなければ 2。
[[noreturn]] void read_whole_prefix_until_complete(const std::filesystem::path& path,
                                                   const SharedProgress& progress) {
  const FileDescriptor opened(path, O_RDONLY);
  if (opened.get() < 0) {
    ::_exit(2);
  }
  bool is_last = false;
  while (!is_last) {
    const std::size_t written = progress.written();
    is_last = written >= kLargeFileBytes;
    if (pread_bytes(opened.get(), 0, written) != content_of(0, written)) {
      ::_exit(1);
    }
  }
  ::_exit(0);
}

bool wrote_large_file(int fd, SharedProgress& progress) {
  for (std::size_t offset = 0; offset < kLargeFileBytes; offset += kChunkBytes) {
    if (!pwritten(fd, content_of(offset, kChunkBytes), offset)) {
      return false;
    }
    progress.set_written(offset + kChunkBytes);
  }
  return true;
}

// 書く側が失敗したときに、子プロセスを止めて回収する。書く側が成功していれば、子が終わるのを待つ。
int exit_code_after_writing(::pid_t reader, bool is_written) {
  if (!is_written) {
    ::kill(reader, SIGKILL);
  }
  return exit_code_of(reader);
}

// 子プロセスで、親が送った番号の 4 KiB を読み、書いた内容と一致したかを 1 バイトで返す。
[[noreturn]] void answer_each_chunk(const std::filesystem::path& path, int request, int answer) {
  const FileDescriptor opened(path, O_RDONLY);
  int index = 0;
  while (::read(request, &index, sizeof(index)) == sizeof(index)) {
    const std::size_t offset = static_cast<std::size_t>(index) * kSmallChunkBytes;
    const char matched =
        pread_bytes(opened.get(), offset, kSmallChunkBytes) == content_of(offset, kSmallChunkBytes)
            ? '1'
            : '0';
    static_cast<void>(::write(answer, &matched, 1));
  }
  ::_exit(0);
}

// 親プロセスで、4 KiB ずつ書いて子プロセスに読ませ、一致した数を返す。失敗したらそこで止める。
int chunks_read_right_after_writing(int fd, int request, int answer) {
  int matched_count = 0;
  for (int index = 0; index < kSmallChunkCount; ++index) {
    const std::size_t offset = static_cast<std::size_t>(index) * kSmallChunkBytes;
    if (!pwritten(fd, content_of(offset, kSmallChunkBytes), offset)) {
      break;
    }
    if (!std::cmp_equal(::write(request, &index, sizeof(index)), sizeof(index))) {
      break;
    }
    char matched = '0';
    if (::read(answer, &matched, 1) != 1) {
      break;
    }
    matched_count += matched == '1' ? 1 : 0;
  }
  return matched_count;
}

// TE-10-01
TEST_P(ConcurrentWriteTest, AnotherProcessReadsEachChunkRightAfterItIsWritten) {
  // Given
  mount({});
  const std::filesystem::path path = file("log");
  const FileDescriptor opened(path, O_CREAT | O_WRONLY);
  ASSERT_GE(opened.get(), 0);
  std::array<int, 2> request{};
  std::array<int, 2> answer{};
  ASSERT_EQ(::pipe(request.data()), 0);
  ASSERT_EQ(::pipe(answer.data()), 0);
  const ::pid_t reader = ::fork();
  if (reader == 0) {
    ::close(request[1]);
    ::close(answer[0]);
    answer_each_chunk(path, request[0], answer[1]);
  }
  ::close(request[0]);
  ::close(answer[1]);
  ASSERT_GE(reader, 0);

  // When
  const int matched_count = chunks_read_right_after_writing(opened.get(), request[1], answer[0]);
  ::close(request[1]);
  ::close(answer[0]);
  const int exit_code = exit_code_of(reader);

  // Then
  EXPECT_EQ(exit_code, 0);
  EXPECT_EQ(matched_count, kSmallChunkCount);
}

// TE-10-02
TEST_P(ConcurrentWriteTest, ReadsWhatWasWrittenWhileWritingSeveralTimesTheDirtyLimit) {
  // Given
  mount({"-o", "dirty_limit=1M", "-o", "log_level=debug"});
  const std::filesystem::path path = file("large");
  const FileDescriptor opened(path, O_CREAT | O_WRONLY);
  ASSERT_GE(opened.get(), 0);
  SharedProgress progress;
  ASSERT_TRUE(progress.is_ready());
  const ::pid_t reader = ::fork();
  if (reader == 0) {
    read_whole_prefix_until_complete(path, progress);
  }
  ASSERT_GE(reader, 0);

  // When
  const bool is_written = wrote_large_file(opened.get(), progress);
  const int exit_code = exit_code_after_writing(reader, is_written);

  // Then
  ASSERT_TRUE(is_written);
  EXPECT_EQ(exit_code, 0);
  EXPECT_TRUE(wait_for_flushes(log(), 1));
}

// TE-10-04
TEST_P(ConcurrentWriteTest, ReadsAcrossThePartialEccBlockAndTheAppendedRange) {
  // Given
  mount({"-o", "flush_interval=1", "-o", "log_level=debug"});
  const FileDescriptor opened(file("appended"), O_CREAT | O_RDWR);
  ASSERT_GE(opened.get(), 0);
  const std::string head = content_of(0, 100);
  const std::string tail = content_of(100, kChunkBytes);
  ASSERT_TRUE(pwritten(opened.get(), head, 0));
  ASSERT_TRUE(wait_for_flushes(log(), 1));
  ASSERT_TRUE(pwritten(opened.get(), tail, head.size()));
  ASSERT_TRUE(wait_for_flushes(log(), 2));

  // When
  const int dropped = ::posix_fadvise(opened.get(), 0, 0, POSIX_FADV_DONTNEED);
  const std::string content = pread_bytes(opened.get(), 0, head.size() + tail.size());

  // Then
  EXPECT_EQ(dropped, 0);
  EXPECT_EQ(content, head + tail);
}

}  // namespace
}  // namespace rurifs::e2e
