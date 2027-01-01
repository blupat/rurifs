#ifndef RURIFS_FUSE_FUSE_ADAPTER_HPP
#define RURIFS_FUSE_FUSE_ADAPTER_HPP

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

#include "rurifs/common/logger.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/fs/attr_policy.hpp"
#include "rurifs/fs/file_editor.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/journal.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/fuse/mount_options.hpp"

namespace rurifs {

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
  virtual void write(fuse_req_t req, std::size_t count) = 0;
  [[nodiscard]] virtual int create(fuse_req_t req, const fuse_entry_param& entry,
                                   const fuse_file_info& info) = 0;
};

struct Caller {
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  bool has_cap_sys_admin = false;
  std::uint32_t umask = 0;
};

[[nodiscard]] bool parse_cap_sys_admin(std::istream& status);

[[nodiscard]] bool has_cap_sys_admin(pid_t pid);

[[nodiscard]] unsigned negotiate_want(unsigned capable) noexcept;

void configure_connection(fuse_conn_info& conn) noexcept;

[[nodiscard]] FallocateMode fallocate_mode_of(int mode) noexcept;

[[nodiscard]] AttrChange attr_change_of(const struct stat& attr, int to_set, FileTime now) noexcept;

class FuseAdapter {
 public:
  FuseAdapter(FileSystem& filesystem, const MountOptions& opts, Logger& log, Statistics& statistics,
              ReplySink& sink, Flusher* flusher, FileEditor* editor, NamespaceEditor* namespaces,
              XattrEditor* xattrs) noexcept;

  FuseAdapter(const FuseAdapter&) = delete;
  FuseAdapter& operator=(const FuseAdapter&) = delete;

  // F-30。セッションを作る前に入れる
  void set_journal(Journal* journal) noexcept;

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
  void do_write(fuse_req_t req, Ino ino, std::span<const std::byte> data, off_t off);
  void do_flush(fuse_req_t req) const;
  void do_release(fuse_req_t req, Ino ino, const fuse_file_info& info);
  void do_create(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                 fuse_file_info& info, const Caller& caller);
  void do_mknod(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                const Caller& caller);
  void do_mkdir(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                const Caller& caller);
  void do_symlink(fuse_req_t req, std::string_view target, Ino parent, std::string_view name,
                  const Caller& caller);
  void do_link(fuse_req_t req, Ino ino, Ino parent, std::string_view name);
  void do_unlink(fuse_req_t req, Ino parent, std::string_view name);
  void do_rmdir(fuse_req_t req, Ino parent, std::string_view name);
  void do_rename(fuse_req_t req, Ino parent, std::string_view name, Ino new_parent,
                 std::string_view new_name, unsigned int flags);
  void do_fsync(fuse_req_t req, Ino ino) const;
  void do_setattr(fuse_req_t req, Ino ino, const struct stat& attr, int to_set);
  void do_fallocate(fuse_req_t req, Ino ino, int mode, off_t offset, off_t length);
  void do_setxattr(fuse_req_t req, Ino ino, std::string_view name, std::span<const std::byte> value,
                   int flags);
  void do_removexattr(fuse_req_t req, Ino ino, std::string_view name);
  void do_init(fuse_conn_info& conn);

  void reply_readonly(fuse_req_t req) const;

 private:
  [[nodiscard]] const Node* find_or_reply(fuse_req_t req, const Snapshot& snap, Ino ino);

  [[nodiscard]] bool reply_if_medium_changed(fuse_req_t req);
  [[nodiscard]] bool reply_if_change_refused(fuse_req_t req);

  [[nodiscard]] fuse_entry_param to_entry_param(const InodeAttr& attr) const noexcept;
  [[nodiscard]] static struct stat to_stat(const InodeAttr& attr) noexcept;
  [[nodiscard]] RequestContext build_context(const Caller& caller) const noexcept;

  void log_read_failure(Ino ino, std::uint64_t offset, const Error& error);
  [[nodiscard]] bool is_openable(fuse_req_t req, Ino ino);
  [[nodiscard]] bool reply_if_not_writable(fuse_req_t req);
  void prepare_for_change() const;
  void reply_error(fuse_req_t req, const Error& error);
  void reply_entry(fuse_req_t req, const Result<InodeAttr>& result, Ino parent);
  void reply_done(fuse_req_t req, const Result<void>& result, Ino parent, Ino new_parent);
  void reply_xattr_edit(fuse_req_t req, Ino ino, const Result<void>& result);

  FileSystem& fs_;
  const MountOptions& opts_;
  Logger& log_;
  Statistics& statistics_;
  ReplySink& sink_;
  AttrPolicy attr_policy_;
  Flusher* flusher_;
  Journal* journal_ = nullptr;
  FileEditor* editor_;
  NamespaceEditor* namespaces_;
  XattrEditor* xattr_editor_;
};

}  // namespace rurifs

#endif  // RURIFS_FUSE_FUSE_ADAPTER_HPP
