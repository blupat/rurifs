#ifndef BLURAYFS_FUSE_FUSE_ADAPTER_HPP
#define BLURAYFS_FUSE_FUSE_ADAPTER_HPP

#ifndef FUSE_USE_VERSION
#define FUSE_USE_VERSION 317
#endif
#include <fuse_lowlevel.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <istream>
#include <span>
#include <string>
#include <string_view>

#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/fs/attr_policy.hpp"
#include "blurayfs/fs/file_system.hpp"
#include "blurayfs/fs/xattr_view.hpp"
#include "blurayfs/fuse/mount_options.hpp"

namespace blurayfs {

class ReplySink {
 public:
  virtual ~ReplySink() = default;

  virtual void err(fuse_req_t req, int errnum) = 0;
  virtual void entry(fuse_req_t req, const fuse_entry_param& entry) = 0;
  virtual void attr(fuse_req_t req, const struct stat& attr, double timeout) = 0;
  virtual void readlink(fuse_req_t req, const std::string& target) = 0;
  [[nodiscard]] virtual int open(fuse_req_t req, const fuse_file_info& info) = 0;
  virtual void buf(fuse_req_t req, std::span<const char> data) = 0;
  virtual void statfs(fuse_req_t req, const struct statvfs& stat) = 0;
  virtual void xattr_size(fuse_req_t req, std::size_t count) = 0;
  virtual void lseek(fuse_req_t req, off_t offset) = 0;
  virtual void none(fuse_req_t req) = 0;
};

struct Caller {
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  bool has_cap_sys_admin = false;
};

[[nodiscard]] bool parse_cap_sys_admin(std::istream& status);

[[nodiscard]] bool has_cap_sys_admin(pid_t pid);

[[nodiscard]] unsigned negotiate_want(unsigned capable) noexcept;

void configure_connection(fuse_conn_info& conn) noexcept;

class FuseAdapter {
 public:
  FuseAdapter(FileSystem& filesystem, const MountOptions& opts, Logger& log, Statistics& statistics,
              ReplySink& sink) noexcept;

  FuseAdapter(const FuseAdapter&) = delete;
  FuseAdapter& operator=(const FuseAdapter&) = delete;

  // --- 読み取り系ハンドラの本体 -------------------------------------------

  void do_lookup(fuse_req_t req, Ino parent, std::string_view name);
  void do_getattr(fuse_req_t req, Ino ino);
  void do_readlink(fuse_req_t req, Ino ino);
  void do_open(fuse_req_t req, Ino ino, fuse_file_info& info);
  void do_read(fuse_req_t req, Ino ino, std::size_t size, off_t off, const fuse_file_info& info);
  void do_opendir(fuse_req_t req, fuse_file_info& info);
  void do_releasedir(fuse_req_t req, const fuse_file_info& info);
  void do_readdir(fuse_req_t req, Ino ino, std::size_t size, std::uint64_t cookie,
                  const fuse_file_info& info);
  void do_readdirplus(fuse_req_t req, Ino ino, std::size_t size, std::uint64_t cookie,
                      const fuse_file_info& info);
  void do_statfs(fuse_req_t req);
  void do_getxattr(fuse_req_t req, Ino ino, std::string_view name, std::size_t size,
                   const Caller& caller);
  void do_listxattr(fuse_req_t req, Ino ino, std::size_t size, const Caller& caller);
  void do_lseek(fuse_req_t req, Ino ino, off_t off, int whence, const fuse_file_info& info);
  void do_forget(fuse_req_t req) const;
  void do_flush(fuse_req_t req) const;
  void do_release(fuse_req_t req, const fuse_file_info& info);
  void do_fsync(fuse_req_t req) const;
  void do_init(fuse_conn_info& conn);

  void reply_readonly(fuse_req_t req) const;

 private:
  [[nodiscard]] const Node* find_or_reply(fuse_req_t req, const Snapshot& snap, Ino ino);

  [[nodiscard]] bool reply_if_medium_changed(fuse_req_t req);

  [[nodiscard]] fuse_entry_param to_entry_param(const InodeAttr& attr) const noexcept;
  [[nodiscard]] static struct stat to_stat(const InodeAttr& attr) noexcept;
  [[nodiscard]] RequestContext build_context(const Caller& caller) const noexcept;

  void log_read_failure(Ino ino, std::uint64_t offset, const Error& error);

  FileSystem& fs_;
  const MountOptions& opts_;
  Logger& log_;
  Statistics& statistics_;
  ReplySink& sink_;
  AttrPolicy attr_policy_;
};

}  // namespace blurayfs

#endif  // BLURAYFS_FUSE_FUSE_ADAPTER_HPP
