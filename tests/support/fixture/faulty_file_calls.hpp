#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_FAULTY_FILE_CALLS_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_FAULTY_FILE_CALLS_HPP

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstddef>
#include <limits>
#include <map>
#include <mutex>
#include <optional>

#include "rurifs/device/file_calls.hpp"

namespace rurifs::fixture {

// PosixFileCalls に処理を任せ、指定した呼び出しだけを失敗させる FileCalls。
// 失敗させた呼び出しは -1（ポインタを返すものは nullptr）を返し、last_errno() は EIO を返す。
// current_uid() を別の値に見せることもできる。
class FaultyFileCalls final : public FileCalls {
 public:
  enum class Call {
    kOpen,
    kWrite,
    kRead,
    kSync,
    kLock,
    kMakeDirectory,
    kChangeMode,
    kRename,
    kLink,
    kRemoveFile,
    kRemoveDirectory,
    kOpenDirectory,
    kRandom,
  };

  // `call` の呼び出しのうち、`skip` 回を通した後の呼び出しをすべて失敗させる
  void fail(Call call, std::size_t skip = 0) { failing_[call] = skip; }
  // write_some() が 1 回に書くバイト数の上限
  void limit_write(std::size_t bytes) { write_limit_ = bytes; }
  void pretend_uid(unsigned int uid) { uid_ = uid; }

  [[nodiscard]] std::size_t count(Call call) const {
    const auto found = counts_.find(call);
    return found == counts_.end() ? 0 : found->second;
  }

  int open_file(const char* path, int flags, unsigned int mode) override {
    return should_fail(Call::kOpen) ? -1 : inner_.open_file(path, flags, mode);
  }
  int close_file(int fd) override { return inner_.close_file(fd); }
  long write_some(int fd, const void* data, std::size_t size) override {
    return should_fail(Call::kWrite) ? -1
                                     : inner_.write_some(fd, data, std::min(size, write_limit_));
  }
  long read_some(int fd, void* data, std::size_t size) override {
    return should_fail(Call::kRead) ? -1 : inner_.read_some(fd, data, size);
  }
  int data_sync(int fd) override {
    wait_while_paused();
    return should_fail(Call::kSync) ? -1 : inner_.data_sync(fd);
  }

  // 次の data_sync を、resume_syncs() まで止める
  void pause_syncs() {
    const std::scoped_lock held(pause_lock_);
    is_pausing_ = true;
  }
  // data_sync が止まるまで待つ
  void wait_until_paused() {
    std::unique_lock held(pause_lock_);
    while (!is_paused_) {
      paused_.wait(held);
    }
  }
  void resume_syncs() {
    const std::scoped_lock held(pause_lock_);
    is_pausing_ = false;
    paused_.notify_all();
  }
  int lock_file(int fd, int operation) override {
    return should_fail(Call::kLock) ? -1 : inner_.lock_file(fd, operation);
  }
  int make_directory(const char* path, unsigned int mode) override {
    return should_fail(Call::kMakeDirectory) ? -1 : inner_.make_directory(path, mode);
  }
  int change_mode(const char* path, unsigned int mode) override {
    return should_fail(Call::kChangeMode) ? -1 : inner_.change_mode(path, mode);
  }
  int status(const char* path, FileStatus* out) override { return inner_.status(path, out); }
  int rename_path(const char* source, const char* target) override {
    return should_fail(Call::kRename) ? -1 : inner_.rename_path(source, target);
  }
  int link_path(const char* source, const char* target) override {
    return should_fail(Call::kLink) ? -1 : inner_.link_path(source, target);
  }
  int remove_file(const char* path) override {
    return should_fail(Call::kRemoveFile) ? -1 : inner_.remove_file(path);
  }
  int remove_directory(const char* path) override {
    return should_fail(Call::kRemoveDirectory) ? -1 : inner_.remove_directory(path);
  }
  void* open_directory(const char* path) override {
    return should_fail(Call::kOpenDirectory) ? nullptr : inner_.open_directory(path);
  }
  const char* next_entry(void* directory) override { return inner_.next_entry(directory); }
  int close_directory(void* directory) override { return inner_.close_directory(directory); }
  [[nodiscard]] unsigned int current_uid() const override {
    return uid_.value_or(inner_.current_uid());
  }
  long get_random(void* data, std::size_t size) override {
    return should_fail(Call::kRandom) ? -1 : inner_.get_random(data, size);
  }
  [[nodiscard]] int last_errno() const override { return is_failed_ ? EIO : inner_.last_errno(); }

 private:
  bool should_fail(Call call) {
    ++counts_[call];
    const auto found = failing_.find(call);
    is_failed_ = found != failing_.end() && counts_[call] > found->second;
    return is_failed_;
  }

  void wait_while_paused() {
    std::unique_lock held(pause_lock_);
    if (!is_pausing_) {
      return;
    }
    is_paused_ = true;
    paused_.notify_all();
    while (is_pausing_) {
      paused_.wait(held);
    }
    is_paused_ = false;
  }

  PosixFileCalls inner_;
  std::mutex pause_lock_;
  std::condition_variable paused_;
  bool is_pausing_ = false;
  bool is_paused_ = false;
  std::map<Call, std::size_t> failing_;
  std::map<Call, std::size_t> counts_;
  std::optional<unsigned int> uid_;
  bool is_failed_ = false;
  std::size_t write_limit_ = std::numeric_limits<std::size_t>::max();
};

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_FAULTY_FILE_CALLS_HPP
