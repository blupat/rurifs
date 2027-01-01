#include <pthread.h>
#include <sys/stat.h>
#include <syslog.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <source_location>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/socket_calls.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/common/unmount_report.hpp"
#include "rurifs/device/device_opener.hpp"
#include "rurifs/device/system_calls.hpp"
#include "rurifs/fs/file_system.hpp"
#include "rurifs/fs/flusher.hpp"
#include "rurifs/fs/journal_replayer.hpp"
#include "rurifs/fs/namespace_editor.hpp"
#include "rurifs/fs/space_account.hpp"
#include "rurifs/fuse/fuse_adapter.hpp"
#include "rurifs/fuse/mount_diagnostics.hpp"
#include "rurifs/fuse/mount_journal.hpp"
#include "rurifs/fuse/mount_lifecycle.hpp"
#include "rurifs/fuse/mount_options.hpp"
#include "rurifs/fuse/unmount_endpoint.hpp"

namespace rurifs {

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

  void write(fuse_req_t req, std::size_t count) override { fuse_reply_write(req, count); }
  [[nodiscard]] int create(fuse_req_t req, const fuse_entry_param& entry,
                           const fuse_file_info& info) override {
    return fuse_reply_create(req, &entry, &info);
  }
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

void on_release(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
  adapter_of(req).do_release(req, ino, *info);
}

void on_fsync(fuse_req_t req, fuse_ino_t ino, int /*datasync*/, fuse_file_info* /*info*/) {
  adapter_of(req).do_fsync(req, ino);
}

void on_fsyncdir(fuse_req_t req, fuse_ino_t ino, int /*datasync*/, fuse_file_info* /*info*/) {
  adapter_of(req).do_fsync(req, ino);
}

void on_setattr(fuse_req_t req, fuse_ino_t ino, struct stat* attr, int to_set,
                fuse_file_info* /*info*/) {
  adapter_of(req).do_setattr(req, ino, *attr, to_set);
}

// 作る要求の uid・gid。CAP_SYS_ADMIN は見ない（/proc を読まない）。
Caller creator_of(fuse_req_t req) {
  const fuse_ctx* ctx = fuse_req_ctx(req);
  return Caller{.uid = ctx->uid, .gid = ctx->gid, .has_cap_sys_admin = false, .umask = ctx->umask};
}

void on_mknod(fuse_req_t req, fuse_ino_t parent, const char* name, mode_t mode, dev_t /*rdev*/) {
  adapter_of(req).do_mknod(req, parent, name, mode, creator_of(req));
}

void on_mkdir(fuse_req_t req, fuse_ino_t parent, const char* name, mode_t mode) {
  adapter_of(req).do_mkdir(req, parent, name, mode, creator_of(req));
}

void on_unlink(fuse_req_t req, fuse_ino_t parent, const char* name) {
  adapter_of(req).do_unlink(req, parent, name);
}

void on_rmdir(fuse_req_t req, fuse_ino_t parent, const char* name) {
  adapter_of(req).do_rmdir(req, parent, name);
}

void on_symlink(fuse_req_t req, const char* link, fuse_ino_t parent, const char* name) {
  adapter_of(req).do_symlink(req, link, parent, name, creator_of(req));
}

void on_rename(fuse_req_t req, fuse_ino_t parent, const char* name, fuse_ino_t newparent,
               const char* newname, unsigned int flags) {
  adapter_of(req).do_rename(req, parent, name, newparent, newname, flags);
}

void on_link(fuse_req_t req, fuse_ino_t ino, fuse_ino_t newparent, const char* newname) {
  adapter_of(req).do_link(req, ino, newparent, newname);
}

void on_create(fuse_req_t req, fuse_ino_t parent, const char* name, mode_t mode,
               fuse_file_info* info) {
  adapter_of(req).do_create(req, parent, name, mode, *info, creator_of(req));
}

void on_write(fuse_req_t req, fuse_ino_t ino, const char* buf, size_t size, off_t off,
              fuse_file_info* /*info*/) {
  adapter_of(req).do_write(req, ino, std::as_bytes(std::span<const char>{buf, size}), off);
}

void on_write_buf(fuse_req_t req, fuse_ino_t ino, fuse_bufvec* bufv, off_t off,
                  fuse_file_info* /*info*/) {
  std::vector<std::byte> data(fuse_buf_size(bufv));
  fuse_bufvec destination{};
  destination.count = 1;
  destination.buf[0].size = data.size();
  destination.buf[0].mem = data.data();
  destination.buf[0].fd = -1;
  const ssize_t copied = fuse_buf_copy(&destination, bufv, fuse_buf_copy_flags{});
  if (copied < 0) {
    fuse_reply_err(req, EIO);
    return;
  }
  adapter_of(req).do_write(
      req, ino, std::span<const std::byte>{data.data(), static_cast<std::size_t>(copied)}, off);
}

void on_setxattr(fuse_req_t req, fuse_ino_t ino, const char* name, const char* value, size_t size,
                 int flags) {
  adapter_of(req).do_setxattr(req, ino, name, std::as_bytes(std::span<const char>{value, size}),
                              flags);
}

void on_removexattr(fuse_req_t req, fuse_ino_t ino, const char* name) {
  adapter_of(req).do_removexattr(req, ino, name);
}

void on_fallocate(fuse_req_t req, fuse_ino_t ino, int mode, off_t offset, off_t length,
                  fuse_file_info* /*info*/) {
  adapter_of(req).do_fallocate(req, ino, mode, offset, length);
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
  // access / getlk / setlk / bmap / ioctl / poll / retrieve_reply / flock / copy_file_range は
  // 意図的に登録しない。
  ops.create = on_create;
  ops.write_buf = on_write_buf;
  ops.forget_multi = on_forget_multi;
  ops.fallocate = on_fallocate;
  ops.readdirplus = on_readdirplus;
  ops.lseek = on_lseek;
  return ops;
}

const fuse_lowlevel_ops& operations() {
  static const fuse_lowlevel_ops table = make_operations();
  return table;
}

bool mount_with_signal_handlers(fuse_session* session, const std::string& mountpoint) {
  if (fuse_set_signal_handlers(session) != 0) {
    std::cerr << "rurifs: failed to install the signal handlers\n";
    return false;
  }
  if (fuse_session_mount(session, mountpoint.c_str()) != 0) {
    std::cerr << "rurifs: failed to mount at " << mountpoint << '\n';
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

// 書き出しのスレッドを、セッションを終わらせるシグナルを止めた状態で起こす（待ち受けのスレッドと同じ理由）。
void start_flusher_with_signals_blocked(Flusher& flusher) {
  sigset_t blocked;
  sigset_t previous;
  sigemptyset(&blocked);
  sigaddset(&blocked, SIGHUP);
  sigaddset(&blocked, SIGINT);
  sigaddset(&blocked, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &blocked, &previous);
  flusher.start();
  pthread_sigmask(SIG_SETMASK, &previous, nullptr);
}

void block_session_signals() {
  sigset_t blocked;
  sigemptyset(&blocked);
  sigaddset(&blocked, SIGHUP);
  sigaddset(&blocked, SIGINT);
  sigaddset(&blocked, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &blocked, nullptr);
}

bool print_requested_text(const MountOptions& opts) {
  if (opts.help_requested) {
    std::cout << MountOptions::help_text();
    return true;
  }
  if (opts.version_requested) {
    std::cout << MountOptions::version_text();
    return true;
  }
  return false;
}

// ジャーナルを変更を載せる部品・書き出し・記録・FUSE の要求につなぐ
void attach_journal(FileSystemHandle& handle, DirtyLayer& dirty, Flusher& flusher,
                    NamespaceEditor& namespaces, XattrEditor& xattrs, FuseAdapter& adapter) {
  Journal& journal = *handle.journal;
  dirty.set_journal(&journal);
  namespaces.set_journal(&journal);
  xattrs.set_journal(&journal);
  flusher.set_journal(&journal);
  journal.set_key_recorder(&flusher);
  adapter.set_journal(&journal);
}

// 残っていた変更のログを、FUSE のセッションを作る前に RAM に戻す
ReplayOutcome replay_journal(FileSystemHandle& handle, FileSystem& filesystem, FileEditor& files,
                             NamespaceEditor& namespaces, XattrEditor& xattrs, Flusher& flusher,
                             SpaceAccount& space, Logger& logger) {
  if (handle.replay.empty()) {
    ReplayOutcome unchanged;
    unchanged.second_names = handle.second_names;
    return unchanged;
  }
  JournalReplayer replayer(filesystem, files, namespaces, xattrs, flusher, space, logger);
  ReplayOutcome outcome = replayer.replay(handle.replay, handle.second_names);
  handle.replay.clear();
  return outcome;
}

// ジャーナルを使う読み書きできるマウントなら、残っていた変更を戻してからジャーナルを始める
Result<void> set_up_journal(FileSystemHandle& handle, FileSystem& filesystem, DirtyLayer& dirty,
                            Flusher* flusher, FileEditor* files, NamespaceEditor* namespaces,
                            XattrEditor* xattrs, SpaceAccount* space, FuseAdapter& adapter,
                            const MountOptions& opts, Logger& logger) {
  if (flusher == nullptr || handle.journal == nullptr) {
    return {};
  }
  attach_journal(handle, dirty, *flusher, *namespaces, *xattrs, adapter);
  const ReplayOutcome replayed =
      replay_journal(handle, filesystem, *files, *namespaces, *xattrs, *flusher, *space, logger);
  return start_journal(handle, replayed, opts, logger);
}

// 書き出しに成功して正常にアンマウントできたら、ジャーナルがあれば消す
void remove_journal(bool is_flushed, Journal* journal, Logger& logger) {
  if (!is_flushed || journal == nullptr) {
    return;
  }
  const Result<void> removed = journal->finish_clean();
  const Error* unremoved = removed.error_if_failed();
  if (unremoved != nullptr && logger.enabled(LogLevel::kWarn)) {
    logger.log(LogLevel::kWarn, std::source_location::current(),
               "the journal cannot be removed: " + unremoved->detail);
  }
}

void unmount_after_closing_replies(fuse_session* session, Flusher* flusher) {
  if (flusher != nullptr) {
    flusher->close_replies();
  }
  fuse_session_unmount(session);
}

}  // namespace

}  // namespace rurifs

int main(int argc, char** argv) {
  const rurifs::Result<rurifs::MountOptions> parsed = rurifs::MountOptions::parse(argc, argv);
  const rurifs::MountOptions* opts = parsed.value_or_null();
  if (opts == nullptr) {
    std::cerr << "rurifs: " << parsed.error_if_failed()->detail << "\n\n";
    std::cerr << rurifs::MountOptions::help_text();
    return rurifs::kMountExitFailure;
  }
  if (rurifs::print_requested_text(*opts)) {
    return rurifs::kMountExitSuccess;
  }

  rurifs::PosixSocketCalls socket_calls;
  // `mounted` より前に宣言する。後に壊れるので、ドライブとジャーナルを放した後に結果が送られる。
  rurifs::UnmountEndpoint endpoint(socket_calls);

  rurifs::Statistics statistics;
  // マウント処理中のログも残すため、startup() より前に出力先を決める。
  // LOG_PID は書くたびに PID を取るため、fuse_daemonize() の fork 後も正しい値になる。
  openlog("rurifs", LOG_PID, LOG_DAEMON);
  rurifs::Logger logger;
  logger.set_level(opts->log_level);
  logger.add_sink(rurifs::make_default_sink(opts->foreground));
  rurifs::ParseFailureLog failures(64);
  rurifs::PosixSystemCalls calls;
  const std::unique_ptr<rurifs::DeviceOpener> opener = rurifs::make_device_opener(calls);
  rurifs::MountLifecycle lifecycle(*opener);

  rurifs::Result<rurifs::FileSystemHandle> mounted =
      lifecycle.startup(*opts, statistics, logger, failures);
  rurifs::FileSystemHandle* handle = mounted.value_or_null();
  if (handle == nullptr) {
    std::cerr << rurifs::describe_mount_failure(*mounted.error_if_failed()) << '\n';
    return rurifs::kMountExitFailure;
  }

  rurifs::BlockCache::Config cache_config{.limit_bytes = opts->cache_size,
                                          .medium_blocks = handle->medium_blocks,
                                          .before_device_read = &rurifs::BlockCache::no_barrier};
  rurifs::RetryingBlockReader reader(statistics, logger, rurifs::RetryingBlockReader::Config{},
                                     &rurifs::RetryingBlockReader::sleep_for);
  rurifs::BlockCache cache(*handle->lock, reader, statistics, cache_config);
  rurifs::ReadOrder read_order;
  rurifs::DirtyLayer dirty;
  rurifs::FileSystem filesystem(*handle->tree_source, cache, read_order, handle->partitions, dirty,
                                opts->attr_policy(), handle->drive_free_blocks,
                                rurifs::kMaxExtentsPerFile);

  rurifs::LibfuseReplySink sink;

  // 読み書きできるマウントのときだけ書き出しを作る。スレッドは fuse_daemonize() の後に起こす。
  std::unique_ptr<rurifs::SpaceAccount> space;
  std::unique_ptr<rurifs::Flusher> flusher;
  std::unique_ptr<rurifs::FileEditor> editor;
  std::unique_ptr<rurifs::NamespaceEditor> namespaces;
  std::unique_ptr<rurifs::XattrEditor> xattrs;
  if (handle->is_writable) {
    rurifs::Flusher::Config flush_config;
    flush_config.dirty_limit = opts->dirty_limit;
    flush_config.flush_interval = std::chrono::seconds{opts->flush_interval_sec};
    space = std::make_unique<rurifs::SpaceAccount>(
        dirty, *handle->tree_source, *handle->metadata_committer, flush_config.max_extents,
        flush_config.packs_tails);
    filesystem.set_space(space.get());
    flusher = std::make_unique<rurifs::Flusher>(filesystem, dirty, *handle->tree_source, cache,
                                                read_order, *handle->lock, *handle->tree_writer,
                                                *handle->metadata_committer, *space, statistics,
                                                logger, flush_config);
    editor = std::make_unique<rurifs::FileEditor>(*handle->tree_source, dirty, *handle->tree_writer,
                                                  *handle->metadata_committer, *space, filesystem,
                                                  statistics, rurifs::kMaxExtentsPerFile);
    namespaces = std::make_unique<rurifs::NamespaceEditor>(
        *handle->tree_source, dirty, *handle->tree_writer, *space, filesystem);
    xattrs = std::make_unique<rurifs::XattrEditor>(*handle->tree_source, *handle->tree_writer,
                                                   *space, logger);
  }

  rurifs::FuseAdapter adapter(filesystem, *opts, logger, statistics, sink, flusher.get(),
                              editor.get(), namespaces.get(), xattrs.get());
  const rurifs::Result<void> journaled =
      rurifs::set_up_journal(*handle, filesystem, dirty, flusher.get(), editor.get(),
                             namespaces.get(), xattrs.get(), space.get(), adapter, *opts, logger);
  const rurifs::Error* unjournaled = journaled.error_if_failed();
  if (unjournaled != nullptr) {
    std::cerr << rurifs::describe_mount_failure(*unjournaled) << '\n';
    return rurifs::kMountExitFailure;
  }

  // std::string::data() は C++17 以降、非 const な文字列に対しては非 const な
  // char* を返す。const_cast を避けるため arg_strings を非 const で持つ。
  const std::string mount_source = rurifs::new_mount_source();
  std::vector<std::string> arg_strings = opts->build_fuse_args(handle->is_writable, mount_source);
  std::vector<char*> arg_pointers;
  arg_pointers.reserve(arg_strings.size());
  for (std::string& value : arg_strings) {
    arg_pointers.push_back(value.data());
  }
  fuse_args args = FUSE_ARGS_INIT(static_cast<int>(arg_pointers.size()), arg_pointers.data());

  fuse_session* session =
      fuse_session_new(&args, &rurifs::operations(), sizeof(rurifs::operations()), &adapter);
  if (session == nullptr) {
    std::cerr << "rurifs: failed to create the FUSE session\n";
    return rurifs::kMountExitFailure;
  }
  if (!rurifs::mount_with_signal_handlers(session, opts->mountpoint)) {
    fuse_session_destroy(session);
    return rurifs::kMountExitFailure;
  }

  fuse_daemonize(opts->foreground ? 1 : 0);
  rurifs::open_unmount_endpoint(endpoint, mount_source, logger);
  if (flusher != nullptr) {
    rurifs::start_flusher_with_signals_blocked(*flusher);
  }

  rurifs::LibfuseKernelCacheNotifier notifier(session);
  rurifs::start_watcher_with_signals_blocked(lifecycle, *handle, notifier);

  int loop_result = 0;
  if (opts->single_threaded) {
    loop_result = fuse_session_loop(session);
  } else {
    fuse_loop_config* loop_config = fuse_loop_cfg_create();
    loop_result = fuse_session_loop_mt(session, loop_config);
    fuse_loop_cfg_destroy(loop_config);
  }

  endpoint.stop_accepting();
  rurifs::unmount_after_closing_replies(session, flusher.get());
  const bool medium_changed = handle->lock->medium().has_changed();
  const bool is_flushed = lifecycle.shutdown(*handle, *opts, logger, flusher.get());
  rurifs::remove_journal(is_flushed, handle->journal.get(), logger);
  rurifs::block_session_signals();
  fuse_remove_signal_handlers(session);
  fuse_session_destroy(session);

  const rurifs::UnmountOutcome outcome =
      rurifs::unmount_outcome_of(loop_result, medium_changed, is_flushed);
  endpoint.set_outcome(outcome);
  return outcome == rurifs::UnmountOutcome::kSucceeded ? rurifs::kMountExitSuccess
                                                       : rurifs::kMountExitFatal;
}
