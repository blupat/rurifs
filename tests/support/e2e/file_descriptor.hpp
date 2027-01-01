// E2Eテストが開くファイル記述子を、スコープを抜けるときに閉じる。
#ifndef RURIFS_TESTS_SUPPORT_E2E_FILE_DESCRIPTOR_HPP
#define RURIFS_TESTS_SUPPORT_E2E_FILE_DESCRIPTOR_HPP

#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

#include <filesystem>

namespace rurifs::e2e {

// `::open(path, flags, mode)` で開いた記述子を持ち、デストラクタで閉じる。開けなければ `get()`
// が負。
class FileDescriptor {
 public:
  FileDescriptor(const std::filesystem::path& path, int flags, ::mode_t mode = 0644)
      : fd_(::open(path.c_str(), flags, mode)) {}
  ~FileDescriptor() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }

  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  FileDescriptor(FileDescriptor&&) = delete;
  FileDescriptor& operator=(FileDescriptor&&) = delete;

  [[nodiscard]] int get() const noexcept { return fd_; }

 private:
  int fd_;
};

}  // namespace rurifs::e2e

#endif  // RURIFS_TESTS_SUPPORT_E2E_FILE_DESCRIPTOR_HPP
