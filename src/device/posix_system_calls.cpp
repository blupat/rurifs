#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <scsi/sg.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>

#include "rurifs/device/file_calls.hpp"
#include "rurifs/device/system_calls.hpp"

namespace rurifs {

// 本ファイルの各関数は、PosixFileCalls::next_entry() が項目の無いことを nullptr で返す分岐の
// ほかに分岐を持たない。分岐を足したくなったら、それは呼び出し側に属するロジックである。

int PosixSystemCalls::open_device(const char* path, int flags) { return ::open(path, flags); }

int PosixSystemCalls::close_device(int fd) { return ::close(fd); }

int PosixSystemCalls::sg_io(int fd, void* header) { return ::ioctl(fd, SG_IO, header); }

int PosixSystemCalls::block_sect_get(int fd, unsigned int* out) {
  return ::ioctl(fd, BLKSECTGET, out);
}

int PosixSystemCalls::stat_mode(const char* path, unsigned int* mode) {
  struct stat status{};
  const int result = ::stat(path, &status);
  *mode = status.st_mode;
  return result;
}

int PosixSystemCalls::last_errno() const { return errno; }

int PosixFileCalls::open_file(const char* path, int flags, unsigned int mode) {
  return ::open(path, flags, mode);
}

int PosixFileCalls::close_file(int fd) { return ::close(fd); }

long PosixFileCalls::write_some(int fd, const void* data, std::size_t size) {
  return ::write(fd, data, size);
}

long PosixFileCalls::read_some(int fd, void* data, std::size_t size) {
  return ::read(fd, data, size);
}

int PosixFileCalls::data_sync(int fd) { return ::fdatasync(fd); }

int PosixFileCalls::lock_file(int fd, int operation) { return ::flock(fd, operation); }

int PosixFileCalls::make_directory(const char* path, unsigned int mode) {
  return ::mkdir(path, mode);
}

int PosixFileCalls::change_mode(const char* path, unsigned int mode) { return ::chmod(path, mode); }

int PosixFileCalls::status(const char* path, FileStatus* out) {
  struct stat status{};
  const int result = ::lstat(path, &status);
  out->mode = status.st_mode;
  out->uid = status.st_uid;
  out->size = static_cast<std::uint64_t>(status.st_size);
  out->modified_ns =
      (static_cast<std::int64_t>(status.st_mtim.tv_sec) * 1'000'000'000) + status.st_mtim.tv_nsec;
  out->links = status.st_nlink;
  return result;
}

int PosixFileCalls::rename_path(const char* source, const char* target) {
  return ::rename(source, target);
}

int PosixFileCalls::link_path(const char* source, const char* target) {
  return ::link(source, target);
}

int PosixFileCalls::remove_file(const char* path) { return ::unlink(path); }

int PosixFileCalls::remove_directory(const char* path) { return ::rmdir(path); }

void* PosixFileCalls::open_directory(const char* path) { return ::opendir(path); }

const char* PosixFileCalls::next_entry(void* directory) {
  const dirent* entry = ::readdir(static_cast<DIR*>(directory));
  return entry == nullptr ? nullptr : static_cast<const char*>(entry->d_name);
}

int PosixFileCalls::close_directory(void* directory) {
  return ::closedir(static_cast<DIR*>(directory));
}

unsigned int PosixFileCalls::current_uid() const { return ::geteuid(); }

long PosixFileCalls::get_random(void* data, std::size_t size) { return ::getrandom(data, size, 0); }

int PosixFileCalls::last_errno() const { return errno; }

}  // namespace rurifs
