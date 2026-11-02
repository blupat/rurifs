#include <fcntl.h>
#include <linux/fs.h>
#include <scsi/sg.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

#include "blurayfs/device/system_calls.hpp"

namespace blurayfs {

// 本ファイルの各関数は分岐を持たない。分岐を足したくなったら、それは
// ScsiOpticalDevice 側に属するロジックである (system_calls.hpp の表を参照)。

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

}  // namespace blurayfs
