#ifndef RURIFS_DEVICE_SYSTEM_CALLS_HPP
#define RURIFS_DEVICE_SYSTEM_CALLS_HPP

namespace rurifs {

class SystemCalls {
 public:
  virtual ~SystemCalls() = default;

  virtual int open_device(const char* path, int flags) = 0;

  virtual int close_device(int fd) = 0;

  virtual int sg_io(int fd, void* header) = 0;

  virtual int block_sect_get(int fd, unsigned int* out) = 0;

  virtual int stat_mode(const char* path, unsigned int* mode) = 0;

  [[nodiscard]] virtual int last_errno() const = 0;
};

class PosixSystemCalls final : public SystemCalls {
 public:
  int open_device(const char* path, int flags) override;
  int close_device(int fd) override;
  int sg_io(int fd, void* header) override;
  int block_sect_get(int fd, unsigned int* out) override;
  int stat_mode(const char* path, unsigned int* mode) override;
  [[nodiscard]] int last_errno() const override;
};

}  // namespace rurifs

#endif  // RURIFS_DEVICE_SYSTEM_CALLS_HPP
