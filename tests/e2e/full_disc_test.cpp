#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/falloc.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "support/e2e/blank_image.hpp"
#include "support/e2e/file_descriptor.hpp"
#include "support/e2e/mounted_fixture.hpp"
#include "support/e2e/sha256_file.hpp"

namespace rurifs::e2e {
namespace {

constexpr std::uint64_t kMiB = std::uint64_t{1024} * 1024;
constexpr int kNewFiles = 3000;
constexpr int kExistingFiles = 200;
constexpr std::size_t kAttributeSize = 60000;
// ENOSPC になった操作をやり直す時間の上限と間隔。
constexpr std::chrono::seconds kRetryLimit{60};
constexpr std::chrono::milliseconds kRetryInterval{50};

bool is_no_space(const ProcessResult& result) {
  return result.exit_code != 0 &&
         result.stderr_output.find("No space left on device") != std::string::npos;
}

// ディレクトリを作る。成功したら 0、失敗したら errno。
int made_directory(const std::filesystem::path& path) {
  return ::mkdir(path.c_str(), 0755) == 0 ? 0 : errno;
}

// 空のファイルを作る。成功したら 0、失敗したら errno。
int made_file(const std::filesystem::path& path) {
  const int descriptor = ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
  if (descriptor < 0) {
    return errno;
  }
  ::close(descriptor);
  return 0;
}

// フォーマットした仮想ディスクと、マウントの外に置くコピー元。
class FullDiscTest : public ::testing::Test {
 protected:
  void set_up_disc(int profile) {
    if (!fuse_device_available()) {
      GTEST_SKIP() << "/dev/fuse is not available";
    }
    const std::string name{::testing::UnitTest::GetInstance()->current_test_info()->name()};
    image_ = std::make_unique<BlankImage>(profile, "full-" + name);
    ASSERT_EQ(format_image(image_->path()).exit_code, 0);
    outside_ = image_->path().parent_path();
  }

  void SetUp() override { set_up_filled_disc(48 * kMiB); }

  // 予約で場所を取って、使える空きを約 `left` バイトにする。
  void set_up_filled_disc(std::uint64_t left) {
    set_up_disc(kProfileBdRe);
    if (image_ == nullptr) {
      return;
    }
    mount();
    {
      const FileDescriptor filler(file("filler"), O_CREAT | O_WRONLY);
      const std::uint64_t reserved = (free_bytes() / kMiB * kMiB) - left;
      ASSERT_EQ(::fallocate(filler.get(), 0, 0, static_cast<off_t>(reserved)), 0);
    }
    ASSERT_EQ(mounted_->unmount(), 0);
  }

  void TearDown() override {
    mounted_.reset();
    image_.reset();
  }

  void mount(std::vector<std::string> args = {}, std::vector<std::string> environment = {}) {
    mounted_.reset();
    mounted_ =
        std::make_unique<MountedImage>(image_->path(), std::move(args), std::move(environment));
  }

  [[nodiscard]] std::filesystem::path file(const std::string& name) const {
    return mounted_->mountpoint() / name;
  }

  [[nodiscard]] std::uint64_t free_bytes() const {
    struct statvfs stat{};
    return ::statvfs(mounted_->mountpoint().c_str(), &stat) == 0
               ? std::uint64_t{stat.f_bavail} * stat.f_frsize
               : 0;
  }

  // 1 MiB ごとに中身の違う `size` バイトのコピー元を作る。
  [[nodiscard]] std::filesystem::path make_source(const std::string& name, std::uint64_t size) {
    const std::filesystem::path path = outside_ / name;
    std::ofstream out(path, std::ios::binary);
    std::string chunk(kMiB, '\0');
    for (std::uint64_t done = 0; done < size; done += chunk.size()) {
      std::ranges::fill(chunk, static_cast<char>('a' + ((name.back() + (done / kMiB)) % 26)));
      out.write(chunk.data(), static_cast<std::streamsize>(std::min(size - done, kMiB)));
    }
    return path;
  }

  // cp の終了コードと標準エラー出力。
  [[nodiscard]] ProcessResult copy(const std::filesystem::path& source,
                                   const std::string& name) const {
    return run_program("/bin/cp", {source.string(), file(name).string()});
  }

  // 使える空きのうち `left` バイトだけを残す "old" を作って記録する。大きさを返す。
  [[nodiscard]] std::uint64_t fill_except(std::uint64_t left) {
    const std::uint64_t size = (free_bytes() - left) / kMiB * kMiB;
    const std::filesystem::path source = make_source("old-source", size);
    if (copy(source, "old").exit_code != 0 || mounted_->unmount() != 0) {
      return 0;
    }
    mount();
    return size;
  }

  // アンマウントして、ディスクの内容だけを読むマウントにする。アンマウントの終了コードを返す。
  [[nodiscard]] int remount_read_only() {
    const int exit_code = mounted_->unmount();
    mount({"-o", "ro"});
    return exit_code;
  }

  [[nodiscard]] bool is_same(const std::filesystem::path& source, const std::string& name) const {
    return sha256_of(source) == sha256_of(file(name));
  }

  // 空きが足りずに失敗する間、コピーし直す。最後の結果を返す。
  [[nodiscard]] ProcessResult copy_until_it_fits(const std::filesystem::path& source,
                                                 const std::string& name) const {
    const auto deadline = std::chrono::steady_clock::now() + kRetryLimit;
    ProcessResult result = copy(source, name);
    while (is_no_space(result) && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(kRetryInterval);
      result = copy(source, name);
    }
    return result;
  }

  // 使える空きが `bytes` 以上になるのを待つ。
  [[nodiscard]] bool waited_for_free_bytes(std::uint64_t bytes) const {
    const auto deadline = std::chrono::steady_clock::now() + kRetryLimit;
    while (free_bytes() < bytes) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      std::this_thread::sleep_for(kRetryInterval);
    }
    return true;
  }

  // "files" ディレクトリに `count` 個の空のファイルを、空きが足りない間はやり直しながら作る。
  // 作れた数を返す。
  [[nodiscard]] int make_files(int count) const {
    const auto deadline = std::chrono::steady_clock::now() + kRetryLimit;
    int error = made_directory(file("files"));
    while (error == ENOSPC && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(kRetryInterval);
      error = made_directory(file("files"));
    }
    int made = 0;
    while (made < count) {
      error = made_file(numbered(made));
      if (error == 0) {
        ++made;
      } else if (error == ENOSPC && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(kRetryInterval);
      } else {
        return made;
      }
    }
    return made;
  }

  [[nodiscard]] std::filesystem::path numbered(int index) const {
    return file("files") / std::to_string(index);
  }

  [[nodiscard]] std::ptrdiff_t count_files() const {
    std::error_code ignored;
    return std::distance(std::filesystem::directory_iterator(file("files"), ignored), {});
  }

  std::unique_ptr<BlankImage> image_;
  std::filesystem::path outside_;
  std::unique_ptr<MountedImage> mounted_;
};

// `index` ごとに中身の違う拡張属性の値。
std::string attribute_value(int index) {
  std::string value(kAttributeSize, static_cast<char>('a' + (index % 26)));
  return value;
}

// 拡張属性 "user.a" を付ける。成功したら 0、失敗したら errno。
int set_attribute(const std::filesystem::path& path, int index) {
  const std::string value = attribute_value(index);
  return ::setxattr(path.c_str(), "user.a", value.data(), value.size(), 0) == 0 ? 0 : errno;
}

// 空きが足りない間、やり直しながら拡張属性 "user.a" を付ける。成功したら 0、失敗したら errno。
int set_attribute_until_it_fits(const std::filesystem::path& path, int index) {
  const auto deadline = std::chrono::steady_clock::now() + kRetryLimit;
  int error = set_attribute(path, index);
  while (error == ENOSPC && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kRetryInterval);
    error = set_attribute(path, index);
  }
  return error;
}

// 空きが足りない間、やり直しながら [0, length) を予約する。成功したら 0、失敗したら errno。
int reserve_until_it_fits(const std::filesystem::path& path, std::uint64_t length) {
  const FileDescriptor opened(path, O_CREAT | O_WRONLY);
  const auto deadline = std::chrono::steady_clock::now() + kRetryLimit;
  int result = ::fallocate(opened.get(), 0, 0, static_cast<off_t>(length));
  while (result != 0 && errno == ENOSPC && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(kRetryInterval);
    result = ::fallocate(opened.get(), 0, 0, static_cast<off_t>(length));
  }
  return result == 0 ? 0 : errno;
}

bool has_attribute(const std::filesystem::path& path, int index) {
  std::string value(kAttributeSize, '\0');
  const ssize_t size = ::getxattr(path.c_str(), "user.a", value.data(), value.size());
  return std::cmp_equal(size, kAttributeSize) && value == attribute_value(index);
}

// TE-14-01
TEST_F(FullDiscTest, RecordsACopyThatNeedsTheSpaceOfAFileJustRemoved) {
  // Given
  mount();
  ASSERT_GT(fill_except(8 * kMiB), 20 * kMiB);
  const std::filesystem::path source = make_source("new", 20 * kMiB);

  // When
  ASSERT_EQ(::unlink(file("old").c_str()), 0);
  const ProcessResult copied = copy_until_it_fits(source, "new");
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(copied.exit_code, 0) << copied.stderr_output;
  EXPECT_EQ(exit_code, 0);
  EXPECT_FALSE(std::filesystem::exists(file("old")));
  EXPECT_TRUE(is_same(source, "new"));
}

// TE-14-02
TEST_F(FullDiscTest, RecordsFilesOverwrittenInTurn) {
  // Given
  mount();
  const std::uint64_t size = (free_bytes() / 2 / kMiB * kMiB) - kMiB;
  ASSERT_EQ(copy(make_source("first-a", size), "a").exit_code, 0);
  ASSERT_EQ(copy(make_source("first-b", size), "b").exit_code, 0);
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();
  const std::filesystem::path source_a = make_source("second-c", size);
  const std::filesystem::path source_b = make_source("second-d", size);

  // When
  const ProcessResult first = copy_until_it_fits(source_a, "a");
  const ProcessResult second = copy_until_it_fits(source_b, "b");
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(first.exit_code, 0) << first.stderr_output;
  EXPECT_EQ(second.exit_code, 0) << second.stderr_output;
  EXPECT_EQ(exit_code, 0);
  EXPECT_TRUE(is_same(source_a, "a"));
  EXPECT_TRUE(is_same(source_b, "b"));
}

// TE-14-03
TEST_F(FullDiscTest, FailsACopyLargerThanTheFreeSpace) {
  // Given
  mount();
  const std::filesystem::path source = make_source("large", free_bytes() + (4 * kMiB));

  // When
  const ProcessResult copied = copy(source, "large");
  const int exit_code = mounted_->unmount();

  // Then
  EXPECT_TRUE(is_no_space(copied)) << copied.stderr_output;
  EXPECT_EQ(exit_code, 0);
}

// TE-14-04
TEST_F(FullDiscTest, CopiesAgainAfterRemovingAnOldFile) {
  // Given
  mount();
  ASSERT_GT(fill_except(8 * kMiB), 20 * kMiB);
  const std::filesystem::path source = make_source("new", 20 * kMiB);
  ASSERT_TRUE(is_no_space(copy(source, "new")));

  // When
  ASSERT_EQ(::unlink(file("old").c_str()), 0);
  const ProcessResult copied = copy_until_it_fits(source, "new");
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(copied.exit_code, 0) << copied.stderr_output;
  EXPECT_EQ(exit_code, 0);
  EXPECT_TRUE(is_same(source, "new"));
}

// TE-14-05
TEST_F(FullDiscTest, RecordsEveryFileWhoseCopySucceeded) {
  // Given
  mount();
  const std::filesystem::path source = make_source("part", free_bytes() / 5 / kMiB * kMiB);

  // When
  std::vector<std::string> copied;
  for (int index = 0; index < 8; ++index) {
    const std::string name = "part" + std::to_string(index);
    if (copy(source, name).exit_code == 0) {
      copied.push_back(name);
    }
  }
  const int exit_code = remount_read_only();

  // Then
  EXPECT_GE(copied.size(), 3U);
  EXPECT_LT(copied.size(), 8U);
  EXPECT_EQ(exit_code, 0);
  for (const std::string& name : copied) {
    EXPECT_TRUE(is_same(source, name)) << name;
  }
}

// TE-14-06
TEST_F(FullDiscTest, EndsACopyLargerThanTheDirtyLimitAndTheFreeSpace) {
  // Given
  mount({"-o", "dirty_limit=1M"});
  const std::filesystem::path source = make_source("large", free_bytes() + (4 * kMiB));

  // When
  const ProcessResult copied = copy(source, "large");
  const int exit_code = mounted_->unmount();

  // Then
  EXPECT_TRUE(is_no_space(copied)) << copied.stderr_output;
  EXPECT_EQ(exit_code, 0);
}

// TE-14-07
TEST_F(FullDiscTest, ReportsTheRemovedSpaceOnlyAfterTheFlush) {
  // Given
  mount();
  const std::uint64_t size = fill_except(40 * kMiB);
  ASSERT_GT(size, 4 * kMiB);
  ASSERT_LT(size, 16 * kMiB);
  ASSERT_EQ(mounted_->unmount(), 0);
  mount({"-o", "flush_interval=10"});
  const std::uint64_t before = free_bytes();

  // When
  ASSERT_EQ(::unlink(file("old").c_str()), 0);
  const std::uint64_t removed = free_bytes();
  ASSERT_EQ(copy(make_source("new", 4 * kMiB), "new").exit_code, 0);
  const std::uint64_t written = free_bytes();
  const bool is_returned = waited_for_free_bytes(written + size);

  // Then
  EXPECT_EQ(removed, before);
  EXPECT_EQ(written, removed - (4 * kMiB));
  EXPECT_TRUE(is_returned);
}

// TE-14-08
TEST_F(FullDiscTest, KeepsTheNewContentWhenStoppedAtAnyWriteOfTheFlush) {
  // Given
  mount();
  const std::filesystem::path original = make_source("original", kMiB);
  const std::filesystem::path source = make_source("replacing", 20 * kMiB);
  ASSERT_EQ(copy(original, "target").exit_code, 0);
  ASSERT_EQ(mounted_->unmount(), 0);
  const std::filesystem::path saved = outside_ / "saved.img";
  std::filesystem::copy_file(image_->path(), saved);
  std::filesystem::copy_file(image_->path().string() + ".media", saved.string() + ".media");

  // When
  for (int writes = 1; writes <= 14; ++writes) {
    const auto overwrite = std::filesystem::copy_options::overwrite_existing;
    std::filesystem::copy_file(saved, image_->path(), overwrite);
    std::filesystem::copy_file(saved.string() + ".media", image_->path().string() + ".media",
                               overwrite);
    mount({}, {"RURIFS_TEST_KILL_AFTER_WRITES=" + std::to_string(writes)});
    ASSERT_EQ(copy(source, "temporary").exit_code, 0);
    ASSERT_EQ(::rename(file("temporary").c_str(), file("target").c_str()), 0);
    static_cast<void>(::kill(mounted_->daemon_pid(), SIGTERM));
    ASSERT_TRUE(mounted_->wait_until_killed()) << writes;
    mount();

    // Then
    EXPECT_TRUE(is_same(source, "target")) << writes;
    EXPECT_EQ(mounted_->unmount(), 0);
  }
}

// ディスクイメージを控えておき、書き出しの何番目の書き込みで止めるかを変えて、同じ状態から繰り返す。
class StoppedFlushTest : public FullDiscTest {
 protected:
  // 書き込みの回数を減らすため、空きを小さくする。
  void SetUp() override { set_up_filled_disc(9 * kMiB); }

  void save_disc() {
    std::filesystem::copy_file(image_->path(), saved());
    std::filesystem::copy_file(image_->path().string() + ".media", saved().string() + ".media");
  }

  // 控えた状態に戻し、`writes` 回目の書き込みで止まるデーモンでマウントする。
  void mount_stopping_at(int writes) {
    const auto overwrite = std::filesystem::copy_options::overwrite_existing;
    mounted_.reset();
    std::filesystem::copy_file(saved(), image_->path(), overwrite);
    std::filesystem::copy_file(saved().string() + ".media", image_->path().string() + ".media",
                               overwrite);
    mount({}, {"RURIFS_TEST_KILL_AFTER_WRITES=" + std::to_string(writes)});
  }

  // アンマウントを始め、書き出しの途中で止まったか。
  [[nodiscard]] bool is_stopped_while_flushing() {
    static_cast<void>(::kill(mounted_->daemon_pid(), SIGTERM));
    return mounted_->wait_until_killed();
  }

  // 再マウントする。戻せなかったレコードがあると警告したら真。
  [[nodiscard]] bool remount_after_the_stop() {
    const std::filesystem::path log = outside_ / "replay.log";
    mounted_.reset();
    mounted_ = std::make_unique<MountedImage>(image_->path(), std::vector<std::string>{},
                                              std::vector<std::string>{}, log);
    std::ifstream in(log);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return text.find("cannot replay the journal record") != std::string::npos;
  }

  // 再マウントする。マウントに失敗したら、その標準エラー出力を返す。
  [[nodiscard]] std::string refusal_of_a_mount() {
    const std::filesystem::path log = outside_ / "refusal.log";
    mounted_.reset();
    try {
      mounted_ = std::make_unique<MountedImage>(image_->path(), std::vector<std::string>{},
                                                std::vector<std::string>{}, log);
    } catch (const std::runtime_error&) {
      std::ifstream in(log);
      return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }
    return {};
  }

  // `name` の内容を記録させる。
  [[nodiscard]] bool synchronized(const std::string& name) const {
    const FileDescriptor descriptor(file(name), O_RDONLY);
    return ::fsync(descriptor.get()) == 0;
  }

  // 使える空きのほとんどを使うコピー元。
  [[nodiscard]] std::filesystem::path make_large_source() {
    return make_source("large-source", (free_bytes() / kMiB * kMiB) - kMiB);
  }

  // 内容を書き終える書き込みの番号。それより前に止めても、記録は始まっていない。
  [[nodiscard]] static int last_data_write(const std::filesystem::path& source) {
    constexpr std::uint64_t kBytesPerWrite = 256 * std::uint64_t{1024};
    return static_cast<int>(std::filesystem::file_size(source) / kBytesPerWrite);
  }

 private:
  [[nodiscard]] std::filesystem::path saved() const { return outside_ / "saved.img"; }
};

// TE-12-09
TEST_F(StoppedFlushTest, RestoresAFileThatFillsTheDisc) {
  // Given
  mount();
  const std::filesystem::path source = make_large_source();
  ASSERT_EQ(mounted_->unmount(), 0);
  save_disc();

  bool was_stopped = true;
  for (int writes = last_data_write(source); was_stopped; ++writes) {
    // When
    mount_stopping_at(writes);
    ASSERT_EQ(copy(source, "new").exit_code, 0) << writes;
    ASSERT_TRUE(synchronized("new")) << writes;
    was_stopped = is_stopped_while_flushing();
    const bool has_warned = remount_after_the_stop();

    // Then
    EXPECT_FALSE(has_warned) << writes;
    EXPECT_TRUE(is_same(source, "new")) << writes;
    EXPECT_EQ(mounted_->unmount(), 0) << writes;
  }
}

// TE-12-10
TEST_F(StoppedFlushTest, KeepsTheNewContentOfAReplacedFile) {
  // Given
  mount();
  const std::filesystem::path original = make_source("original", kMiB);
  ASSERT_EQ(copy(original, "target").exit_code, 0);
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();
  const std::filesystem::path source = make_large_source();
  ASSERT_EQ(mounted_->unmount(), 0);
  save_disc();

  bool was_stopped = true;
  for (int writes = last_data_write(source); was_stopped; ++writes) {
    // When
    mount_stopping_at(writes);
    ASSERT_EQ(copy(source, "tmp").exit_code, 0) << writes;
    ASSERT_TRUE(synchronized("tmp")) << writes;
    ASSERT_EQ(::rename(file("tmp").c_str(), file("target").c_str()), 0) << writes;
    was_stopped = is_stopped_while_flushing();
    static_cast<void>(remount_after_the_stop());

    // Then
    EXPECT_TRUE(is_same(source, "target")) << writes;
    EXPECT_EQ(mounted_->unmount(), 0) << writes;
  }
}

class StoppedFlushOnWriteOnceDiscTest : public StoppedFlushTest {
 protected:
  void SetUp() override {
    set_up_disc(kProfileBdR);
    if (image_ == nullptr) {
      return;
    }
    mount();
    ASSERT_GT(fill_except(9 * kMiB), 0U);
    ASSERT_EQ(mounted_->unmount(), 0);
  }
};

// TE-12-11
TEST_F(StoppedFlushOnWriteOnceDiscTest, FailsToMountWhenTheRestoredFileDoesNotFit) {
  // Given
  mount();
  const std::filesystem::path source = make_large_source();
  ASSERT_EQ(mounted_->unmount(), 0);
  save_disc();

  int refused = 0;
  bool was_stopped = true;
  for (int writes = last_data_write(source); was_stopped; ++writes) {
    // When
    mount_stopping_at(writes);
    ASSERT_EQ(copy(source, "new").exit_code, 0) << writes;
    ASSERT_TRUE(synchronized("new")) << writes;
    was_stopped = is_stopped_while_flushing();
    const std::string message = refusal_of_a_mount();

    // Then
    if (message.empty()) {
      EXPECT_TRUE(is_same(source, "new")) << writes;
      EXPECT_EQ(mounted_->unmount(), 0) << writes;
      continue;
    }
    ++refused;
    EXPECT_NE(message.find("-o recovery=partial"), std::string::npos) << message;
    EXPECT_TRUE(refused > 1 || refusal_of_a_mount() == message) << writes;
  }
  EXPECT_GT(refused, 0);
}

// TE-12-12
TEST_F(StoppedFlushOnWriteOnceDiscTest, MountsWithPartialRecoveryAndThenNormally) {
  // Given: 書いた場所を使えないため、戻す内容が入らない時点で止める
  mount();
  const std::filesystem::path source = make_large_source();
  ASSERT_EQ(mounted_->unmount(), 0);
  save_disc();
  std::string refusal;
  for (int writes = last_data_write(source); refusal.empty(); ++writes) {
    mount_stopping_at(writes);
    ASSERT_EQ(copy(source, "new").exit_code, 0) << writes;
    ASSERT_TRUE(synchronized("new")) << writes;
    ASSERT_TRUE(is_stopped_while_flushing()) << writes;
    refusal = refusal_of_a_mount();
  }

  // When
  mount({"-o", "recovery=partial"});
  const int removed = ::unlink(file("new").c_str());
  const int partial = mounted_->unmount();
  mount();

  // Then
  EXPECT_EQ(removed, 0);
  EXPECT_EQ(partial, 0);
  EXPECT_FALSE(std::filesystem::exists(file("new")));
  EXPECT_EQ(mounted_->unmount(), 0);
}

class FullWriteOnceDiscTest : public FullDiscTest {
 protected:
  void SetUp() override { set_up_disc(kProfileBdR); }
};

// TE-14-09
TEST_F(FullWriteOnceDiscTest, RecordsARemovalAndARenameAfterTheDiscIsFull) {
  // Given
  mount();
  ASSERT_EQ(copy(make_source("small", kMiB), "removed").exit_code, 0);
  ASSERT_EQ(copy(outside_ / "small", "before").exit_code, 0);
  const std::filesystem::path source = make_source("large", free_bytes() + (4 * kMiB));
  ASSERT_TRUE(is_no_space(copy(source, "large")));
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();

  // When
  ASSERT_EQ(::unlink(file("removed").c_str()), 0);
  ASSERT_EQ(::rename(file("before").c_str(), file("after").c_str()), 0);
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(exit_code, 0);
  EXPECT_FALSE(std::filesystem::exists(file("removed")));
  EXPECT_TRUE(is_same(outside_ / "small", "after"));
}

// TE-14-10
TEST_F(FullDiscTest, KeepsAReservationOfTheSpaceOfAFileJustRemoved) {
  // Given
  mount();
  ASSERT_GT(fill_except(8 * kMiB), 20 * kMiB);

  // When
  ASSERT_EQ(::unlink(file("old").c_str()), 0);
  ASSERT_EQ(reserve_until_it_fits(file("reserved"), 20 * kMiB), 0);
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(exit_code, 0);
  struct stat attributes{};
  ASSERT_EQ(::stat(file("reserved").c_str(), &attributes), 0);
  EXPECT_EQ(static_cast<std::uint64_t>(attributes.st_blocks) * 512, 20 * kMiB);
}

// TE-14-11
TEST_F(FullDiscTest, RecordsManyEmptyFilesAfterRemovingAnOldFile) {
  // Given
  mount();
  ASSERT_GT(fill_except(kMiB), 20 * kMiB);

  // When
  ASSERT_EQ(::unlink(file("old").c_str()), 0);
  const int made = make_files(kNewFiles);
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(made, kNewFiles);
  EXPECT_EQ(exit_code, 0);
  EXPECT_EQ(count_files(), kNewFiles);
}

// TE-14-12
TEST_F(FullDiscTest, RecordsManyAttributesAfterRemovingAnOldFile) {
  // Given
  mount();
  ASSERT_EQ(make_files(kExistingFiles), kExistingFiles);
  ASSERT_GT(fill_except(kMiB), 20 * kMiB);

  // When
  ASSERT_EQ(::unlink(file("old").c_str()), 0);
  for (int index = 0; index < kExistingFiles; ++index) {
    ASSERT_EQ(set_attribute_until_it_fits(numbered(index), index), 0) << index;
  }
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(exit_code, 0);
  for (int index = 0; index < kExistingFiles; ++index) {
    EXPECT_TRUE(has_attribute(numbered(index), index)) << index;
  }
}

// TE-14-13
TEST_F(FullDiscTest, RecordsEverySmallFileWhoseCopySucceeded) {
  // Given
  constexpr int kCopies = 6000;
  mount();
  ASSERT_GT(fill_except(10 * kMiB), 20 * kMiB);
  std::filesystem::create_directory(outside_ / "small");
  for (int index = 0; index < kCopies; ++index) {
    static_cast<void>(make_source("small/" + std::to_string(index), 6000));
  }

  // When
  const ProcessResult result =
      run_program("/bin/cp", {"-r", (outside_ / "small").string(), file("small").string()});
  const int exit_code = remount_read_only();

  // Then
  EXPECT_TRUE(is_no_space(result));
  EXPECT_EQ(exit_code, 0);
  int copied = 0;
  for (int index = 0; index < kCopies; ++index) {
    const std::string name = "small/" + std::to_string(index);
    // cp は、コピーできなかったファイルのパスを引用符で囲んで標準エラー出力に書く
    if (result.stderr_output.find(name + "'") == std::string::npos) {
      ++copied;
      EXPECT_TRUE(is_same(outside_ / name, name)) << name;
    }
  }
  EXPECT_GT(copied, 0);
}

// TE-14-14
TEST_F(FullDiscTest, RecordsEveryAttributeSetUntilTheDiscIsFull) {
  // Given
  mount();
  ASSERT_EQ(make_files(kExistingFiles), kExistingFiles);
  ASSERT_GT(fill_except(4 * kMiB), 20 * kMiB);

  // When
  int set = 0;
  int error = set_attribute(numbered(0), 0);
  while (error == 0 && set + 1 < kExistingFiles) {
    ++set;
    error = set_attribute(numbered(set), set);
  }
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(error, ENOSPC);
  EXPECT_GT(set, 0);
  EXPECT_EQ(exit_code, 0);
  for (int index = 0; index < set; ++index) {
    EXPECT_TRUE(has_attribute(numbered(index), index)) << index;
  }
}

// TE-14-15
TEST_F(FullDiscTest, RecordsEveryLinkMadeUntilTheDiscIsFull) {
  // Given
  constexpr int kMaxLinks = 10000;
  mount();
  ASSERT_EQ(make_files(kExistingFiles), kExistingFiles);
  ASSERT_GT(fill_except(2 * kMiB), 20 * kMiB);
  const std::string prefix = "files/" + std::string(200, 'n');

  // When
  int linked = 0;
  int error = 0;
  while (error == 0 && linked < kMaxLinks) {
    const std::string name = prefix + std::to_string(linked);
    if (::link(numbered(linked % kExistingFiles).c_str(), file(name).c_str()) == 0) {
      ++linked;
    } else {
      error = errno;
    }
  }
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(error, ENOSPC);
  EXPECT_GT(linked, 0);
  EXPECT_EQ(exit_code, 0);
  EXPECT_EQ(count_files(), kExistingFiles + linked);
}

// TE-14-16
TEST_F(FullDiscTest, RecordsManyEmptyFilesInScatteredFreeSpace) {
  // Given
  constexpr off_t kEccBlockSize = 65536;
  constexpr int kHoles = 480;
  mount();
  ASSERT_GT(fill_except(kMiB), 20 * kMiB);
  {
    const FileDescriptor filler(file("filler"), O_WRONLY);
    for (int hole = 0; hole < kHoles; ++hole) {
      ASSERT_EQ(::fallocate(filler.get(), FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                            off_t{hole} * 2 * kEccBlockSize, kEccBlockSize),
                0);
    }
  }
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();

  // When
  const int made = make_files(kNewFiles);
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(made, kNewFiles);
  EXPECT_EQ(exit_code, 0);
  EXPECT_EQ(count_files(), kNewFiles);
}

constexpr std::uint64_t kKiB = 1024;
constexpr std::size_t kSmallSize = 10000;

// `path` の `offset` から、`letter` を `length` バイト書く。
bool wrote_at(const std::filesystem::path& path, std::uint64_t offset, std::size_t length,
              char letter) {
  const FileDescriptor opened(path, O_CREAT | O_WRONLY);
  const std::string data(length, letter);
  return std::cmp_equal(
      ::pwrite(opened.get(), data.data(), data.size(), static_cast<off_t>(offset)), length);
}

bool reserved_at(const std::filesystem::path& path, int mode, std::uint64_t offset,
                 std::uint64_t length) {
  const FileDescriptor opened(path, O_CREAT | O_WRONLY);
  return ::fallocate(opened.get(), mode, static_cast<off_t>(offset), static_cast<off_t>(length)) ==
         0;
}

bool reads_as(const std::filesystem::path& path, std::uint64_t offset, std::size_t length,
              char letter) {
  const FileDescriptor opened(path, O_RDONLY);
  std::string data(length, '\0');
  return std::cmp_equal(::pread(opened.get(), data.data(), data.size(), static_cast<off_t>(offset)),
                        length) &&
         data == std::string(length, letter);
}

class ReservedOnFullDiscTest : public FullDiscTest {
 protected:
  // 予約を記録した後、残りの空きをすべて使う。空きが無くなったか。
  [[nodiscard]] bool use_up() {
    if (mounted_->unmount() != 0) {
      return false;
    }
    mount();
    const std::uint64_t reserved = std::filesystem::file_size(file("filler"));
    const bool is_used = reserved_at(file("filler"), 0, reserved, free_bytes());
    if (!is_used || mounted_->unmount() != 0) {
      return false;
    }
    mount();
    return free_bytes() == 0;
  }

  // 10,000 バイトのファイルの直後を予約し、空きを使い切った後に、予約した位置へ書いて確かめる。
  void write_behind_a_small_file(int mode) {
    // Given
    constexpr std::uint64_t kReserved = 256 * kKiB;
    mount();
    ASSERT_TRUE(wrote_at(file("small"), 0, kSmallSize, 'a'));
    ASSERT_EQ(mounted_->unmount(), 0);
    mount();
    ASSERT_TRUE(reserved_at(file("small"), mode, kSmallSize, kReserved));
    ASSERT_TRUE(use_up());

    // When
    const bool is_written = wrote_at(file("small"), kSmallSize, kReserved, 'b');
    const int exit_code = remount_read_only();

    // Then
    EXPECT_TRUE(is_written);
    EXPECT_EQ(exit_code, 0);
    EXPECT_TRUE(reads_as(file("small"), 0, kSmallSize, 'a'));
    EXPECT_TRUE(reads_as(file("small"), kSmallSize, kReserved, 'b'));
  }

  // それぞれ `length` バイトを予約した `count` 個のファイルを作り、空きを使い切る。
  [[nodiscard]] bool reserve_files(int count, std::uint64_t length) {
    if (make_files(count) != count) {
      return false;
    }
    bool is_reserved = true;
    for (int index = 0; index < count; ++index) {
      is_reserved = is_reserved && reserved_at(numbered(index), FALLOC_FL_KEEP_SIZE, 0, length);
    }
    return is_reserved && use_up();
  }

  // `count` 個のどのファイルにも、`offset` から書く。
  [[nodiscard]] bool write_files(int count, std::uint64_t offset, std::size_t length) const {
    bool is_written = true;
    for (int index = 0; index < count; ++index) {
      is_written = is_written && wrote_at(numbered(index), offset, length, 'c');
    }
    return is_written;
  }

  [[nodiscard]] int count_written(int count, std::size_t length) const {
    int written = 0;
    for (int index = 0; index < count; ++index) {
      written += reads_as(numbered(index), 0, length, 'c') ? 1 : 0;
    }
    return written;
  }
};

// TE-14-17
TEST_F(ReservedOnFullDiscTest, RecordsAWriteToAReservationThatKeepsTheSize) {
  write_behind_a_small_file(FALLOC_FL_KEEP_SIZE);
}

// TE-14-18
TEST_F(ReservedOnFullDiscTest, RecordsAWriteToAReservationThatGrowsTheFile) {
  write_behind_a_small_file(0);
}

// TE-14-19
TEST_F(ReservedOnFullDiscTest, RecordsReservedFilesWrittenInThreeSessions) {
  // Given
  constexpr int kFiles = 60;
  constexpr std::size_t kPart = 20000;
  mount();
  ASSERT_TRUE(reserve_files(kFiles, 3 * kPart));

  // When
  for (std::size_t part = 0; part < 3; ++part) {
    EXPECT_TRUE(write_files(kFiles, part * kPart, kPart));
    EXPECT_EQ(mounted_->unmount(), 0);
    mount();
  }

  // Then
  EXPECT_EQ(count_written(kFiles, 3 * kPart), kFiles);
}

// TE-14-20
TEST_F(ReservedOnFullDiscTest, RecordsManyReservedFilesWrittenInTurn) {
  // Given
  constexpr int kFiles = 300;
  mount();
  ASSERT_TRUE(reserve_files(kFiles, kSmallSize));

  // When
  const bool is_written = write_files(kFiles, 0, kSmallSize);
  const int exit_code = remount_read_only();

  // Then
  EXPECT_TRUE(is_written);
  EXPECT_EQ(exit_code, 0);
  EXPECT_EQ(count_written(kFiles, kSmallSize), kFiles);
}

// TE-14-21
TEST_F(ReservedOnFullDiscTest, RecordsScatteredWritesToALargeReservation) {
  // Given
  constexpr std::uint64_t kParts = 160;
  constexpr std::uint64_t kStep = 100 * kKiB;
  constexpr std::size_t kLength = 4096;
  mount();
  ASSERT_TRUE(reserved_at(file("large"), FALLOC_FL_KEEP_SIZE, 0, kParts * kStep));
  ASSERT_TRUE(use_up());

  // When
  for (std::uint64_t round = 0; round < 3; ++round) {
    for (std::uint64_t part = 0; part < kParts; ++part) {
      EXPECT_TRUE(wrote_at(file("large"), (part * kStep) + (round * 2 * kLength), kLength, 'd'));
    }
    EXPECT_EQ(mounted_->unmount(), 0);
    mount();
  }

  // Then
  for (std::uint64_t part = 0; part < kParts; ++part) {
    for (std::uint64_t round = 0; round < 3; ++round) {
      EXPECT_TRUE(reads_as(file("large"), (part * kStep) + (round * 2 * kLength), kLength, 'd'));
    }
  }
}

// TE-14-22
TEST_F(ReservedOnFullDiscTest, RecordsWritesToAReservationFollowedByAModeChange) {
  // Given
  constexpr std::uint64_t kParts = 40;
  constexpr std::uint64_t kPart = 64 * kKiB;
  constexpr std::size_t kLength = 5000;
  mount();
  ASSERT_TRUE(reserved_at(file("parts"), FALLOC_FL_KEEP_SIZE, 0, kParts * kPart));
  ASSERT_TRUE(use_up());
  for (std::uint64_t part = 0; part < kParts; ++part) {
    ASSERT_TRUE(wrote_at(file("parts"), part * kPart, kLength, 'a'));
  }
  ASSERT_EQ(mounted_->unmount(), 0);
  mount();

  // When
  bool is_written = true;
  for (std::uint64_t part = 0; part < kParts; ++part) {
    is_written = is_written && wrote_at(file("parts"), (part * kPart) + kLength, kLength, 'b');
  }
  const int changed = ::chmod(file("parts").c_str(), 0600);
  const int exit_code = remount_read_only();

  // Then
  EXPECT_TRUE(is_written);
  EXPECT_EQ(changed, 0);
  EXPECT_EQ(exit_code, 0);
  for (std::uint64_t part = 0; part < kParts; ++part) {
    EXPECT_TRUE(reads_as(file("parts"), part * kPart, kLength, 'a'));
    EXPECT_TRUE(reads_as(file("parts"), (part * kPart) + kLength, kLength, 'b'));
  }
}

// TE-14-23
TEST_F(ReservedOnFullDiscTest, RecordsAWriteToAFileCutAndReservedAgain) {
  // Given
  constexpr std::uint64_t kPart = 64 * kKiB;
  constexpr std::uint64_t kCut = 3000;
  mount();
  ASSERT_TRUE(wrote_at(file("cut"), 0, 30 * kPart, 'a'));
  ASSERT_TRUE(use_up());

  // When
  const int cut = ::truncate(file("cut").c_str(), static_cast<off_t>(kCut));
  const int reserved = reserve_until_it_fits(file("cut"), 14 * kPart);
  const bool is_written = wrote_at(file("cut"), 2 * kPart, 100, 'b');
  const int exit_code = remount_read_only();

  // Then
  EXPECT_EQ(cut, 0);
  EXPECT_EQ(reserved, 0);
  EXPECT_TRUE(is_written);
  EXPECT_EQ(exit_code, 0);
  EXPECT_EQ(std::filesystem::file_size(file("cut")), 14 * kPart);
  EXPECT_TRUE(reads_as(file("cut"), 0, kCut, 'a'));
  EXPECT_TRUE(reads_as(file("cut"), kCut, (2 * kPart) - kCut, '\0'));
  EXPECT_TRUE(reads_as(file("cut"), 2 * kPart, 100, 'b'));
}

}  // namespace
}  // namespace rurifs::e2e
