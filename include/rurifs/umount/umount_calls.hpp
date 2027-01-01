#ifndef RURIFS_UMOUNT_UMOUNT_CALLS_HPP
#define RURIFS_UMOUNT_UMOUNT_CALLS_HPP

#include <string>
#include <vector>

#include "rurifs/common/mount_table.hpp"
#include "rurifs/common/result.hpp"

namespace rurifs {

class UmountCalls {
 public:
  UmountCalls() = default;
  UmountCalls(const UmountCalls&) = delete;
  UmountCalls& operator=(const UmountCalls&) = delete;
  virtual ~UmountCalls() = default;

  [[nodiscard]] virtual Result<std::string> canonical_path(const std::string& path) = 0;
  [[nodiscard]] virtual std::vector<MountEntry> mount_table() = 0;
  [[nodiscard]] virtual Result<void> unmount(const std::string& mountpoint) = 0;
  [[nodiscard]] virtual int open_process(int pid) = 0;
  virtual void ask_to_finish(int process_fd) = 0;
};

class PosixUmountCalls final : public UmountCalls {
 public:
  explicit PosixUmountCalls(std::string program = "fusermount3");

  [[nodiscard]] Result<std::string> canonical_path(const std::string& path) override;
  [[nodiscard]] std::vector<MountEntry> mount_table() override;
  [[nodiscard]] Result<void> unmount(const std::string& mountpoint) override;
  [[nodiscard]] int open_process(int pid) override;
  void ask_to_finish(int process_fd) override;

 private:
  std::string program_;
};

}  // namespace rurifs

#endif  // RURIFS_UMOUNT_UMOUNT_CALLS_HPP
