#include <pthread.h>
#include <sys/stat.h>
#include <syslog.h>

#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/device/system_calls.hpp"
#include "blurayfs/fs/file_system.hpp"
#include "blurayfs/fuse/fuse_adapter.hpp"
#include "blurayfs/fuse/mount_diagnostics.hpp"
#include "blurayfs/fuse/mount_lifecycle.hpp"
#include "blurayfs/fuse/mount_options.hpp"

namespace blurayfs {

class LibfuseReplySink final : public ReplySink {
 public:
  void err(fuse_req_t req, int errnum) override { fuse_reply_err(req, errnum); }

  void entry(fuse_req_t req, const fuse_entry_param& entry) override {
    fuse_reply_entry(req, &entry);
  }

  void attr(fuse_req_t req, const struct stat& attr, double timeout) override {
    fuse_reply_attr(req, &attr, timeout);
  }

  void readlink(fuse_req_t req, const std::string& target) override {
    fuse_reply_readlink(req, target.c_str());
  }

  int open(fuse_req_t req, const fuse_file_info& info) override {
    return fuse_reply_open(req, &info);
  }

  void buf(fuse_req_t req, std::span<const char> data) override {
    fuse_reply_buf(req, data.data(), data.size());
  }

  void statfs(fuse_req_t req, const struct statvfs& stat) override {
    fuse_reply_statfs(req, &stat);
  }

  void xattr_size(fuse_req_t req, std::size_t count) override { fuse_reply_xattr(req, count); }

  void lseek(fuse_req_t req, off_t offset) override { fuse_reply_lseek(req, offset); }

  void none(fuse_req_t req) override { fuse_reply_none(req); }
};

class LibfuseKernelCacheNotifier final : public KernelCacheNotifier {
 public:
  explicit LibfuseKernelCacheNotifier(fuse_session* session) noexcept : session_(session) {}

  void invalidate_inode(Ino ino) override {
    static_cast<void>(fuse_lowlevel_notify_inval_inode(session_, ino, 0, 0));
  }

 private:
  fuse_session* session_;
};

namespace {

Caller caller_of(fuse_req_t req) {
  const fuse_ctx* ctx = fuse_req_ctx(req);
  return Caller{.uid = ctx->uid, .gid = ctx->gid, .has_cap_sys_admin = has_cap_sys_admin(ctx->pid)};
}

FuseAdapter& adapter_of(fuse_req_t req) {
  return *static_cast<FuseAdapter*>(fuse_req_userdata(req));
}

// --- 読み取り系 ---------------------------------------------------------------

void on_lookup(fuse_req_t req, fuse_ino_t parent, const char* name) {
  adapter_of(req).do_lookup(req, parent, name);
}

void on_getattr(fuse_req_t req, fuse_ino_t ino, fuse_file_info* /*info*/) {
  adapter_of(req).do_getattr(req, ino);
}

void on_readlink(fuse_req_t req, fuse_ino_t ino) { adapter_of(req).do_readlink(req, ino); }

void on_open(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
  adapter_of(req).do_open(req, ino, *info);
}

void on_read(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, fuse_file_info* info) {
  adapter_of(req).do_read(req, ino, size, off, *info);
}

void on_opendir(fuse_req_t req, fuse_ino_t /*ino*/, fuse_file_info* info) {
  adapter_of(req).do_opendir(req, *info);
}

void on_releasedir(fuse_req_t req, fuse_ino_t /*ino*/, fuse_file_info* info) {
  adapter_of(req).do_releasedir(req, *info);
}

void on_readdir(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, fuse_file_info* info) {
  adapter_of(req).do_readdir(req, ino, size, static_cast<std::uint64_t>(off), *info);
}

void on_readdirplus(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off, fuse_file_info* info) {
  adapter_of(req).do_readdirplus(req, ino, size, static_cast<std::uint64_t>(off), *info);
}

void on_statfs(fuse_req_t req, fuse_ino_t /*ino*/) { adapter_of(req).do_statfs(req); }

void on_getxattr(fuse_req_t req, fuse_ino_t ino, const char* name, size_t size) {
  adapter_of(req).do_getxattr(req, ino, name, size, caller_of(req));
}

void on_listxattr(fuse_req_t req, fuse_ino_t ino, size_t size) {
  adapter_of(req).do_listxattr(req, ino, size, caller_of(req));
}

void on_lseek(fuse_req_t req, fuse_ino_t ino, off_t off, int whence, fuse_file_info* info) {
  adapter_of(req).do_lseek(req, ino, off, whence, *info);
}

void on_forget(fuse_req_t req, fuse_ino_t /*ino*/, uint64_t /*nlookup*/) {
  adapter_of(req).do_forget(req);
}

void on_forget_multi(fuse_req_t req, size_t /*count*/, fuse_forget_data* /*forgets*/) {
  adapter_of(req).do_forget(req);
}

void on_flush(fuse_req_t req, fuse_ino_t /*ino*/, fuse_file_info* /*info*/) {
  adapter_of(req).do_flush(req);
}

void on_release(fuse_req_t req, fuse_ino_t /*ino*/, fuse_file_info* info) {
  adapter_of(req).do_release(req, *info);
}

void on_fsync(fuse_req_t req, fuse_ino_t /*ino*/, int /*datasync*/, fuse_file_info* /*info*/) {
  adapter_of(req).do_fsync(req);
}

void on_fsyncdir(fuse_req_t req, fuse_ino_t /*ino*/, int /*datasync*/, fuse_file_info* /*info*/) {
  adapter_of(req).do_fsync(req);
}

// --- 書き込み系。すべて EROFS (F-01) ------------------------------------------

void on_setattr(fuse_req_t req, fuse_ino_t /*ino*/, struct stat* /*attr*/, int /*to_set*/,
                fuse_file_info* /*info*/) {
  adapter_of(req).reply_readonly(req);
}

void on_mknod(fuse_req_t req, fuse_ino_t /*parent*/, const char* /*name*/, mode_t /*mode*/,
              dev_t /*rdev*/) {
  adapter_of(req).reply_readonly(req);
}

void on_mkdir(fuse_req_t req, fuse_ino_t /*parent*/, const char* /*name*/, mode_t /*mode*/) {
  adapter_of(req).reply_readonly(req);
}

void on_unlink(fuse_req_t req, fuse_ino_t /*parent*/, const char* /*name*/) {
  adapter_of(req).reply_readonly(req);
}

void on_rmdir(fuse_req_t req, fuse_ino_t /*parent*/, const char* /*name*/) {
  adapter_of(req).reply_readonly(req);
}

void on_symlink(fuse_req_t req, const char* /*link*/, fuse_ino_t /*parent*/, const char* /*name*/) {
  adapter_of(req).reply_readonly(req);
}

void on_rename(fuse_req_t req, fuse_ino_t /*parent*/, const char* /*name*/,
               fuse_ino_t /*newparent*/, const char* /*newname*/, unsigned int /*flags*/) {
  adapter_of(req).reply_readonly(req);
}

void on_link(fuse_req_t req, fuse_ino_t /*ino*/, fuse_ino_t /*newparent*/,
             const char* /*newname*/) {
  adapter_of(req).reply_readonly(req);
}

void on_create(fuse_req_t req, fuse_ino_t /*parent*/, const char* /*name*/, mode_t /*mode*/,
               fuse_file_info* /*info*/) {
  adapter_of(req).reply_readonly(req);
}

void on_write(fuse_req_t req, fuse_ino_t /*ino*/, const char* /*buf*/, size_t /*size*/,
              off_t /*off*/, fuse_file_info* /*info*/) {
  adapter_of(req).reply_readonly(req);
}

void on_write_buf(fuse_req_t req, fuse_ino_t /*ino*/, fuse_bufvec* /*bufv*/, off_t /*off*/,
                  fuse_file_info* /*info*/) {
  adapter_of(req).reply_readonly(req);
}

void on_setxattr(fuse_req_t req, fuse_ino_t /*ino*/, const char* /*name*/, const char* /*value*/,
                 size_t /*size*/, int /*flags*/) {
  adapter_of(req).reply_readonly(req);
}

void on_removexattr(fuse_req_t req, fuse_ino_t /*ino*/, const char* /*name*/) {
  adapter_of(req).reply_readonly(req);
}

void on_fallocate(fuse_req_t req, fuse_ino_t /*ino*/, int /*mode*/, off_t /*offset*/,
                  off_t /*length*/, fuse_file_info* /*info*/) {
  adapter_of(req).reply_readonly(req);
}

void on_copy_file_range(fuse_req_t req, fuse_ino_t /*ino_in*/, off_t /*off_in*/,
                        fuse_file_info* /*fi_in*/, fuse_ino_t /*ino_out*/, off_t /*off_out*/,
                        fuse_file_info* /*fi_out*/, size_t /*len*/, int /*flags*/) {
  adapter_of(req).reply_readonly(req);
}

// --- ライフサイクル -----------------------------------------------------------

void on_init(void* userdata, fuse_conn_info* conn) {
  static_cast<FuseAdapter*>(userdata)->do_init(*conn);
}

void on_destroy(void* userdata) { static_cast<void>(userdata); }

fuse_lowlevel_ops make_operations() {
  fuse_lowlevel_ops ops{};
  ops.init = on_init;
  ops.destroy = on_destroy;
  ops.lookup = on_lookup;
  ops.forget = on_forget;
  ops.getattr = on_getattr;
  ops.setattr = on_setattr;
  ops.readlink = on_readlink;
  ops.mknod = on_mknod;
  ops.mkdir = on_mkdir;
  ops.unlink = on_unlink;
  ops.rmdir = on_rmdir;
  ops.symlink = on_symlink;
  ops.rename = on_rename;
  ops.link = on_link;
  ops.open = on_open;
  ops.read = on_read;
  ops.write = on_write;
  ops.flush = on_flush;
  ops.release = on_release;
  ops.fsync = on_fsync;
  ops.opendir = on_opendir;
  ops.readdir = on_readdir;
  ops.releasedir = on_releasedir;
  ops.fsyncdir = on_fsyncdir;
  ops.statfs = on_statfs;
  ops.setxattr = on_setxattr;
  ops.getxattr = on_getxattr;
  ops.listxattr = on_listxattr;
  ops.removexattr = on_removexattr;
  // access / getlk / setlk / bmap / ioctl / poll / retrieve_reply / flock は意図的に登録しない。
  ops.create = on_create;
  ops.write_buf = on_write_buf;
  ops.forget_multi = on_forget_multi;
  ops.fallocate = on_fallocate;
  ops.readdirplus = on_readdirplus;
  ops.copy_file_range = on_copy_file_range;
  ops.lseek = on_lseek;
  return ops;
}

const fuse_lowlevel_ops& operations() {
  static const fuse_lowlevel_ops table = make_operations();
  return table;
}

bool mount_with_signal_handlers(fuse_session* session, const std::string& mountpoint) {
  if (fuse_set_signal_handlers(session) != 0) {
    std::cerr << "blurayfs: failed to install the signal handlers\n";
    return false;
  }
  if (fuse_session_mount(session, mountpoint.c_str()) != 0) {
    std::cerr << "blurayfs: failed to mount at " << mountpoint << '\n';
    fuse_remove_signal_handlers(session);
    return false;
  }
  return true;
}

void start_watcher_with_signals_blocked(MountLifecycle& lifecycle, FileSystemHandle& handle,
                                        KernelCacheNotifier& notifier) {
  sigset_t blocked;
  sigset_t previous;
  sigemptyset(&blocked);
  sigaddset(&blocked, SIGHUP);
  sigaddset(&blocked, SIGINT);
  sigaddset(&blocked, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &blocked, &previous);
  lifecycle.watch_medium(handle, notifier);
  pthread_sigmask(SIG_SETMASK, &previous, nullptr);
}

}  // namespace

}  // namespace blurayfs

int main(int argc, char** argv) {
  const blurayfs::Result<blurayfs::MountOptions> parsed = blurayfs::MountOptions::parse(argc, argv);
  const blurayfs::MountOptions* opts = parsed.value_or_null();
  if (opts == nullptr) {
    std::cerr << "blurayfs: " << parsed.error_if_failed()->detail << "\n\n";
    std::cerr << blurayfs::MountOptions::help_text();
    return blurayfs::kMountExitFailure;
  }
  if (opts->help_requested) {
    std::cout << blurayfs::MountOptions::help_text();
    return blurayfs::kMountExitSuccess;
  }
  if (opts->version_requested) {
    std::cout << blurayfs::MountOptions::version_text();
    return blurayfs::kMountExitSuccess;
  }

  blurayfs::Statistics statistics;
  // マウント処理中のログも残すため、startup() より前に出力先を決める。
  // LOG_PID は書くたびに PID を取るため、fuse_daemonize() の fork 後も正しい値になる。
  openlog("blurayfs", LOG_PID, LOG_DAEMON);
  blurayfs::Logger logger;
  logger.set_level(opts->log_level);
  logger.add_sink(blurayfs::make_default_sink(opts->foreground));
  blurayfs::ParseFailureLog failures(64);
  blurayfs::PosixSystemCalls calls;
  blurayfs::MountLifecycle lifecycle(calls);

  blurayfs::Result<blurayfs::FileSystemHandle> mounted =
      lifecycle.startup(*opts, statistics, logger, failures);
  blurayfs::FileSystemHandle* handle = mounted.value_or_null();
  if (handle == nullptr) {
    std::cerr << blurayfs::describe_mount_failure(*mounted.error_if_failed()) << '\n';
    return blurayfs::kMountExitFailure;
  }

  blurayfs::BlockCache::Config cache_config{
      .limit_bytes = opts->cache_size,
      .medium_blocks = handle->medium_blocks,
      .before_device_read = &blurayfs::BlockCache::no_barrier};
  blurayfs::RetryingBlockReader::Config retry_config{
      .retry_limit = opts->read_retries,
      .initial_backoff = std::chrono::milliseconds{opts->retry_backoff_ms},
      .max_backoff = std::chrono::milliseconds{opts->retry_backoff_max_ms}};
  blurayfs::RetryingBlockReader reader(statistics, logger, retry_config,
                                       &blurayfs::RetryingBlockReader::sleep_for);
  blurayfs::BlockCache cache(*handle->lock, reader, statistics, cache_config);
  blurayfs::ReadOrder read_order;
  blurayfs::FileSystem filesystem(*handle->tree_source, cache, read_order, handle->partitions,
                                  opts->attr_policy(), handle->drive_free_blocks);

  blurayfs::LibfuseReplySink sink;
  blurayfs::FuseAdapter adapter(filesystem, *opts, logger, statistics, sink);

  // std::string::data() は C++17 以降、非 const な文字列に対しては非 const な
  // char* を返す。const_cast を避けるため arg_strings を非 const で持つ。
  std::vector<std::string> arg_strings = opts->build_fuse_args();
  std::vector<char*> arg_pointers;
  arg_pointers.reserve(arg_strings.size());
  for (std::string& value : arg_strings) {
    arg_pointers.push_back(value.data());
  }
  fuse_args args = FUSE_ARGS_INIT(static_cast<int>(arg_pointers.size()), arg_pointers.data());

  fuse_session* session =
      fuse_session_new(&args, &blurayfs::operations(), sizeof(blurayfs::operations()), &adapter);
  if (session == nullptr) {
    std::cerr << "blurayfs: failed to create the FUSE session\n";
    return blurayfs::kMountExitFailure;
  }
  if (!blurayfs::mount_with_signal_handlers(session, opts->mountpoint)) {
    fuse_session_destroy(session);
    return blurayfs::kMountExitFailure;
  }

  fuse_daemonize(opts->foreground ? 1 : 0);

  blurayfs::LibfuseKernelCacheNotifier notifier(session);
  blurayfs::start_watcher_with_signals_blocked(lifecycle, *handle, notifier);

  int loop_result = 0;
  if (opts->single_threaded) {
    loop_result = fuse_session_loop(session);
  } else {
    fuse_loop_config* loop_config = fuse_loop_cfg_create();
    loop_result = fuse_session_loop_mt(session, loop_config);
    fuse_loop_cfg_destroy(loop_config);
  }

  fuse_session_unmount(session);
  const bool medium_changed = handle->lock->medium().has_changed();
  lifecycle.shutdown(*handle, *opts, logger);
  fuse_remove_signal_handlers(session);
  fuse_session_destroy(session);

  if (loop_result < 0) {
    return blurayfs::kMountExitFatal;
  }
  if (medium_changed) {
    return blurayfs::kMountExitFatal;
  }
  return blurayfs::kMountExitSuccess;
}
