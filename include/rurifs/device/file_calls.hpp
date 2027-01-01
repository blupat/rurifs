#ifndef RURIFS_DEVICE_FILE_CALLS_HPP
#define RURIFS_DEVICE_FILE_CALLS_HPP

#include <cstddef>
#include <cstdint>

namespace rurifs {

struct FileStatus {
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint64_t size = 0;
  std::int64_t modified_ns = 0;
  std::uint64_t links = 1;
};

class FileCalls {
 public:
  FileCalls() = default;
  FileCalls(const FileCalls&) = delete;
  FileCalls& operator=(const FileCalls&) = delete;
  virtual ~FileCalls() = default;

  virtual int open_file(const char* path, int flags, unsigned int mode) = 0;
  virtual int close_file(int fd) = 0;
  virtual long write_some(int fd, const void* data, std::size_t size) = 0;
  virtual long read_some(int fd, void* data, std::size_t size) = 0;
  virtual int data_sync(int fd) = 0;
  virtual int lock_file(int fd, int operation) = 0;
  virtual int make_directory(const char* path, unsigned int mode) = 0;
  virtual int change_mode(const char* path, unsigned int mode) = 0;
  virtual int status(const char* path, FileStatus* out) = 0;
  virtual int rename_path(const char* source, const char* target) = 0;
  virtual int link_path(const char* source, const char* target) = 0;
  virtual int remove_file(const char* path) = 0;
  virtual int remove_directory(const char* path) = 0;
  virtual void* open_directory(const char* path) = 0;
  virtual const char* next_entry(void* directory) = 0;
  virtual int close_directory(void* directory) = 0;
  [[nodiscard]] virtual unsigned int current_uid() const = 0;
  virtual long get_random(void* data, std::size_t size) = 0;
  [[nodiscard]] virtual int last_errno() const = 0;
};

class PosixFileCalls final : public FileCalls {
 public:
  int open_file(const char* path, int flags, unsigned int mode) override;
  int close_file(int fd) override;
  long write_some(int fd, const void* data, std::size_t size) override;
  long read_some(int fd, void* data, std::size_t size) override;
  int data_sync(int fd) override;
  int lock_file(int fd, int operation) override;
  int make_directory(const char* path, unsigned int mode) override;
  int change_mode(const char* path, unsigned int mode) override;
  int status(const char* path, FileStatus* out) override;
  int rename_path(const char* source, const char* target) override;
  int link_path(const char* source, const char* target) override;
  int remove_file(const char* path) override;
  int remove_directory(const char* path) override;
  void* open_directory(const char* path) override;
  const char* next_entry(void* directory) override;
  int close_directory(void* directory) override;
  [[nodiscard]] unsigned int current_uid() const override;
  long get_random(void* data, std::size_t size) override;
  [[nodiscard]] int last_errno() const override;
};

}  // namespace rurifs

#endif  // RURIFS_DEVICE_FILE_CALLS_HPP
