#include "rurifs/fuse/fuse_adapter.hpp"

#include <linux/falloc.h>
#include <sys/stat.h>
#include <sys/xattr.h>

#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <source_location>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fuse/errno_map.hpp"

namespace rurifs {
namespace {

// CAP_SYS_ADMIN の bit 位置 (`<linux/capability.h>` の `CAP_SYS_ADMIN`)。
constexpr int kCapSysAdminBit = 21;

struct RequestedCapability {
  unsigned bit;
  std::string_view name;
};

constexpr std::array<RequestedCapability, 7> kRequestedCapabilities{{
    {.bit = FUSE_CAP_EXPORT_SUPPORT, .name = "FUSE_CAP_EXPORT_SUPPORT"},
    {.bit = FUSE_CAP_READDIRPLUS, .name = "FUSE_CAP_READDIRPLUS"},
    {.bit = FUSE_CAP_READDIRPLUS_AUTO, .name = "FUSE_CAP_READDIRPLUS_AUTO"},
    {.bit = FUSE_CAP_PARALLEL_DIROPS, .name = "FUSE_CAP_PARALLEL_DIROPS"},
    {.bit = FUSE_CAP_ASYNC_READ, .name = "FUSE_CAP_ASYNC_READ"},
    {.bit = FUSE_CAP_POSIX_ACL, .name = "FUSE_CAP_POSIX_ACL"},
    {.bit = FUSE_CAP_DONT_MASK, .name = "FUSE_CAP_DONT_MASK"},
}};

std::string describe_capabilities(unsigned capable) {
  std::string supported;
  std::string not_supported;
  for (const RequestedCapability& capability : kRequestedCapabilities) {
    std::string& names = (capable & capability.bit) != 0 ? supported : not_supported;
    names.append(" ");
    names.append(capability.name);
  }
  std::string line = "FUSE capabilities supported by kernel:";
  line.append(supported.empty() ? " none" : supported);
  line.append("; not supported:");
  line.append(not_supported.empty() ? " none" : not_supported);
  return line;
}

class WriteReply final : public ThrottledReply {
 public:
  WriteReply(ReplySink& sink, fuse_req_t req, std::size_t written) noexcept
      : sink_(sink), req_(req), written_(written) {}

  void complete() override { sink_.write(req_, written_); }
  void refuse() override { sink_.err(req_, to_errno(ErrorCode::kDeviceIo)); }

 private:
  ReplySink& sink_;
  fuse_req_t req_;
  std::size_t written_;
};

class ErrnoReply final : public PendingReply {
 public:
  ErrnoReply(ReplySink& sink, fuse_req_t req) noexcept : sink_(sink), req_(req) {}

  void complete() override { sink_.err(req_, 0); }

 private:
  ReplySink& sink_;
  fuse_req_t req_;
};

class AttrReply final : public PendingReply {
 public:
  AttrReply(ReplySink& sink, fuse_req_t req, const struct stat& attr, double timeout_sec) noexcept
      : sink_(sink), req_(req), attr_(attr), timeout_sec_(timeout_sec) {}

  void complete() override { sink_.attr(req_, attr_, timeout_sec_); }

 private:
  ReplySink& sink_;
  fuse_req_t req_;
  struct stat attr_;
  double timeout_sec_;
};

}  // namespace

bool parse_cap_sys_admin(std::istream& status) {
  std::string line;
  while (std::getline(status, line)) {
    if (!line.starts_with("CapEff:")) {
      continue;
    }
    std::istringstream field{line.substr(line.find(':') + 1)};
    std::uint64_t mask = 0;
    field >> std::hex >> mask;
    if (field.fail()) {
      return false;
    }
    return ((mask >> kCapSysAdminBit) & 1U) != 0;
  }
  return false;
}

bool has_cap_sys_admin(pid_t pid) {
  std::ifstream status("/proc/" + std::to_string(pid) + "/status");
  if (!status.is_open()) {
    return false;
  }
  return parse_cap_sys_admin(status);
}

unsigned negotiate_want(unsigned capable) noexcept {
  unsigned wanted = 0;
  for (const RequestedCapability& capability : kRequestedCapabilities) {
    wanted |= capability.bit;
  }
  return capable & wanted;
}

void configure_connection(fuse_conn_info& conn) noexcept {
  conn.want = (conn.want | negotiate_want(conn.capable)) &
              ~unsigned{FUSE_CAP_ATOMIC_O_TRUNC | FUSE_CAP_SPLICE_READ};
  conn.max_write = kEccBlockSize;
}

namespace {

std::uint64_t to_handle(Snapshot* snapshot) noexcept {
  static_assert(sizeof(Snapshot*) == sizeof(std::uint64_t));
  return std::bit_cast<std::uint64_t>(snapshot);
}

Snapshot& snapshot_of(const fuse_file_info& info) { return *std::bit_cast<Snapshot*>(info.fh); }

struct timespec to_timespec(FileTime point) noexcept {
  const auto duration = point.time_since_epoch();
  auto seconds = std::chrono::duration_cast<std::chrono::seconds>(duration);
  auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(duration - seconds);
  if (nanos < std::chrono::nanoseconds{0}) {
    seconds -= std::chrono::seconds{1};
    nanos += std::chrono::seconds{1};
  }
  return timespec{.tv_sec = static_cast<time_t>(seconds.count()),
                  .tv_nsec = static_cast<long>(nanos.count())};
}

FileTime file_time_of(const timespec& value) noexcept {
  return std::chrono::floor<std::chrono::microseconds>(
      FileTime{std::chrono::seconds{value.tv_sec}} +
      std::chrono::duration_cast<FileTime::duration>(std::chrono::nanoseconds{value.tv_nsec}));
}

}  // namespace

FallocateMode fallocate_mode_of(int mode) noexcept {
  switch (mode) {
    case 0:
      return FallocateMode::kReserve;
    case FALLOC_FL_KEEP_SIZE:
      return FallocateMode::kReserveKeepSize;
    case FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE:
      return FallocateMode::kPunchHole;
    case FALLOC_FL_ZERO_RANGE:
      return FallocateMode::kZeroRange;
    case FALLOC_FL_ZERO_RANGE | FALLOC_FL_KEEP_SIZE:
      return FallocateMode::kZeroRangeKeepSize;
    default:
      return FallocateMode::kUnsupported;
  }
}

AttrChange attr_change_of(const struct stat& attr, int to_set, FileTime now) noexcept {
  AttrChange change;
  if ((to_set & FUSE_SET_ATTR_SIZE) != 0) {
    change.size = static_cast<std::uint64_t>(attr.st_size);
  }
  if ((to_set & FUSE_SET_ATTR_MODE) != 0) {
    change.mode = attr.st_mode;
  }
  if ((to_set & FUSE_SET_ATTR_UID) != 0) {
    change.uid = attr.st_uid;
  }
  if ((to_set & FUSE_SET_ATTR_GID) != 0) {
    change.gid = attr.st_gid;
  }
  if ((to_set & FUSE_SET_ATTR_ATIME_NOW) != 0) {
    change.access = now;
  } else if ((to_set & FUSE_SET_ATTR_ATIME) != 0) {
    change.access = file_time_of(attr.st_atim);
  }
  if ((to_set & FUSE_SET_ATTR_MTIME_NOW) != 0) {
    change.modify = now;
  } else if ((to_set & FUSE_SET_ATTR_MTIME) != 0) {
    change.modify = file_time_of(attr.st_mtim);
  }
  return change;
}

FuseAdapter::FuseAdapter(FileSystem& filesystem, const MountOptions& opts, Logger& log,
                         Statistics& statistics, ReplySink& sink, Flusher* flusher,
                         FileEditor* editor, NamespaceEditor* namespaces,
                         XattrEditor* xattrs) noexcept
    : fs_(filesystem),
      opts_(opts),
      log_(log),
      statistics_(statistics),
      sink_(sink),
      attr_policy_(opts.attr_policy()),
      flusher_(flusher),
      editor_(editor),
      namespaces_(namespaces),
      xattr_editor_(xattrs) {}

struct stat FuseAdapter::to_stat(const InodeAttr& attr) noexcept {
  struct stat out{};
  out.st_ino = attr.ino;
  out.st_mode = attr.mode;
  out.st_nlink = attr.link_count;
  out.st_uid = attr.uid;
  out.st_gid = attr.gid;
  out.st_rdev = attr.rdev;
  out.st_size = static_cast<off_t>(attr.size);
  out.st_blksize = static_cast<blksize_t>(kEccBlockSize);  // ECC ブロック長 (F-31)。
                                                           // statfs の f_bsize とは別の値
  out.st_blocks = static_cast<blkcnt_t>(attr.blocks);
  out.st_atim = to_timespec(attr.times.access);
  out.st_mtim = to_timespec(attr.times.modify);
  out.st_ctim = to_timespec(attr.times.attribute);
  return out;
}

fuse_entry_param FuseAdapter::to_entry_param(const InodeAttr& attr) const noexcept {
  fuse_entry_param entry{};
  entry.ino = attr.ino;
  entry.generation = 0;  // inode 番号は UniqueID から決まり、再利用されない (F-09)。世代は使わない
  entry.attr = to_stat(attr);
  entry.attr_timeout = opts_.attr_timeout_sec;
  entry.entry_timeout = opts_.entry_timeout_sec;
  return entry;
}

RequestContext FuseAdapter::build_context(const Caller& caller) const noexcept {
  return RequestContext{.uid = caller.uid,
                        .gid = caller.gid,
                        .has_cap_sys_admin = caller.has_cap_sys_admin,
                        .attr_policy = attr_policy_,
                        .stats = statistics_,
                        .log = log_};
}

const Node* FuseAdapter::find_or_reply(fuse_req_t req, const Snapshot& snap, Ino ino) {
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    sink_.err(req, to_errno(ErrorCode::kNotFound));
    return nullptr;
  }
  return node;
}

bool FuseAdapter::reply_if_medium_changed(fuse_req_t req) {
  if (!fs_.medium_changed()) {
    return false;
  }
  sink_.err(req, to_errno(ErrorCode::kMediaChanged));
  return true;
}

void FuseAdapter::do_lookup(fuse_req_t req, Ino parent, std::string_view name) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  const Snapshot snap = fs_.acquire_snapshot();
  const Result<InodeAttr> result = fs_.lookup(snap, parent, name);
  const InodeAttr* attr = result.value_or_null();
  if (attr == nullptr) {
    sink_.err(req, to_errno(result.error_if_failed()->code));
    return;
  }
  sink_.entry(req, to_entry_param(*attr));
}

void FuseAdapter::do_getattr(fuse_req_t req, Ino ino) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  const Snapshot snap = fs_.acquire_snapshot();
  const Result<InodeAttr> result = fs_.getattr(snap, ino);
  const InodeAttr* attr = result.value_or_null();
  if (attr == nullptr) {
    sink_.err(req, to_errno(result.error_if_failed()->code));
    return;
  }
  sink_.attr(req, to_stat(*attr), opts_.attr_timeout_sec);
}

void FuseAdapter::do_readlink(fuse_req_t req, Ino ino) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  const Snapshot snap = fs_.acquire_snapshot();
  const Result<std::string_view> result = fs_.readlink(snap, ino);
  const std::string_view* target = result.value_or_null();
  if (target == nullptr) {
    sink_.err(req, to_errno(result.error_if_failed()->code));
    return;
  }
  sink_.readlink(req, std::string{*target});
}

void FuseAdapter::do_open(fuse_req_t req, Ino ino, fuse_file_info& info) {
  int refused = O_TRUNC | O_CREAT;
  if (flusher_ == nullptr) {
    refused |= O_WRONLY | O_RDWR;
  }
  if ((info.flags & refused) != 0) {
    sink_.err(req, to_errno(ErrorCode::kReadOnly));
    return;
  }
  if (reply_if_medium_changed(req)) {
    return;
  }
  if (!is_openable(req, ino)) {
    return;
  }
  info.keep_cache = 1;
  std::unique_ptr<ReadAhead> ahead = std::make_unique<ReadAhead>();
  info.fh = std::bit_cast<std::uint64_t>(ahead.get());
  if (sink_.open(req, info) == 0) {
    [[maybe_unused]] const ReadAhead* released = ahead.release();
    return;
  }
  info.fh = 0;
  if (namespaces_ != nullptr) {
    static_cast<void>(namespaces_->release(ino));
  }
}

void FuseAdapter::log_read_failure(Ino ino, std::uint64_t offset, const Error& error) {
  std::string message = "read failed: ino=" + std::to_string(ino) +
                        " offset=" + std::to_string(offset) + " " +
                        std::string{to_string(error.code)};
  if (error.lba.has_value()) {
    message += " lba=" + std::to_string(*error.lba);
  }
  message += " " + error.detail;
  log_.log(LogLevel::kError, std::source_location::current(), message);
}

void FuseAdapter::do_read(fuse_req_t req, Ino ino, std::size_t size, off_t off,
                          const fuse_file_info& info) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  std::vector<char> buffer(size);
  ReadOrder::Turn turn = fs_.begin_read();
  const auto offset = static_cast<std::uint64_t>(off);
  const Result<std::size_t> result =
      fs_.read_file(ino, offset, std::as_writable_bytes(std::span<char>{buffer}), turn);
  const std::size_t* filled = result.value_or_null();
  if (filled == nullptr) {
    const Error& error = *result.error_if_failed();
    const int errno_value = to_errno(error.code);
    if (errno_value == EIO) {
      log_read_failure(ino, offset, error);
    }
    sink_.err(req, errno_value);
    return;
  }
  ReadAheadRange range;
  if (info.fh != 0) {
    range = std::bit_cast<ReadAhead*>(info.fh)->on_read(offset, *filled);
  }
  sink_.buf(req, std::span<const char>{buffer.data(), *filled});
  fs_.read_ahead(ino, range, turn);
}

void FuseAdapter::do_opendir(fuse_req_t req, fuse_file_info& info) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  // 1 回の readdir ループ全体が単一バージョンを見るよう、opendir で確保した
  // Snapshot を releasedir まで生存させる (F-20)。readdir/readdirplus は
  // 自前で acquire_snapshot() を呼ばない。
  // kernel が open 応答を受け取れなかった場合 releasedir は呼ばれないため、
  // その場合はここで確保した Snapshot をこの場で解放する (F-20)。
  std::unique_ptr<Snapshot> snapshot = std::make_unique<Snapshot>(fs_.acquire_snapshot());
  info.fh = to_handle(snapshot.get());
  info.cache_readdir = 1;
  if (sink_.open(req, info) == 0) {
    // 応答が届いたので kernel 側へ所有権を移す。ポインタは info.fh に
    // 既に格納済みのため、release() の戻り値そのものは要らない。
    [[maybe_unused]] const Snapshot* released = snapshot.release();
  } else {
    // unique_ptr のスコープを抜けるときに Snapshot を解放する。info.fh は
    // この時点で解放済みポインタを指すため、誤って使われないよう 0 に戻す
    // (kernel は応答を受け取れていないため、この後 info.fh を読むことはない)。
    info.fh = 0;
  }
}

void FuseAdapter::do_releasedir(fuse_req_t req, const fuse_file_info& info) {
  // unique_ptr で受け直し、スコープを抜けるときに解放する (new/delete を書かない)。
  const std::unique_ptr<Snapshot> owned{std::bit_cast<Snapshot*>(info.fh)};
  sink_.err(req, 0);
}

void FuseAdapter::do_readdir(fuse_req_t req, Ino ino, std::size_t size, std::uint64_t cookie,
                             const fuse_file_info& info) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  const Snapshot& snap = snapshot_of(info);
  const Result<DirSpan> result = fs_.readdir(snap, ino, cookie);
  const DirSpan* span = result.value_or_null();
  if (span == nullptr) {
    sink_.err(req, to_errno(result.error_if_failed()->code));
    return;
  }
  std::vector<char> buffer(size);
  std::size_t used = 0;
  for (std::size_t index = 0; index < span->entries.size(); ++index) {
    const DirEntry& child = span->entries[index];
    struct stat stub{};
    stub.st_ino = child.ino;
    stub.st_mode = static_cast<mode_t>(child.kind == FileKind::kDirectory ? S_IFDIR : S_IFREG);
    const std::uint64_t next_cookie = span->first_cookie + index + 1;
    const std::size_t needed = fuse_add_direntry(req, nullptr, 0, child.name.c_str(), nullptr, 0);
    if (used + needed > buffer.size()) {
      break;
    }
    used +=
        fuse_add_direntry(req, std::span<char>{buffer}.subspan(used).data(), buffer.size() - used,
                          child.name.c_str(), &stub, static_cast<off_t>(next_cookie));
  }
  sink_.buf(req, std::span<const char>{buffer.data(), used});
}

void FuseAdapter::do_readdirplus(fuse_req_t req, Ino ino, std::size_t size, std::uint64_t cookie,
                                 const fuse_file_info& info) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  const Snapshot& snap = snapshot_of(info);
  const Result<DirSpan> result = fs_.readdir(snap, ino, cookie);
  const DirSpan* span = result.value_or_null();
  if (span == nullptr) {
    sink_.err(req, to_errno(result.error_if_failed()->code));
    return;
  }
  std::vector<char> buffer(size);
  std::size_t used = 0;
  for (std::size_t index = 0; index < span->entries.size(); ++index) {
    const DirEntry& child = span->entries[index];
    // 属性は getattr と同じ経路 (AttrPolicy::apply() 適用済み) から得る (F-21)
    const Result<InodeAttr> attr_result = fs_.getattr(snap, child.ino);
    const InodeAttr* attr = attr_result.value_or_null();
    if (attr == nullptr) {
      continue;  // 個別のノードの取得失敗は列挙全体を止めない
    }
    const fuse_entry_param entry = to_entry_param(*attr);
    const std::uint64_t next_cookie = span->first_cookie + index + 1;
    const std::size_t needed =
        fuse_add_direntry_plus(req, nullptr, 0, child.name.c_str(), nullptr, 0);
    if (used + needed > buffer.size()) {
      break;
    }
    used += fuse_add_direntry_plus(req, std::span<char>{buffer}.subspan(used).data(),
                                   buffer.size() - used, child.name.c_str(), &entry,
                                   static_cast<off_t>(next_cookie));
  }
  sink_.buf(req, std::span<const char>{buffer.data(), used});
}

void FuseAdapter::do_statfs(fuse_req_t req) {
  const FsStat stat = fs_.statfs();
  struct statvfs out{};
  out.f_bsize = stat.block_size;
  out.f_frsize = stat.block_size;
  out.f_blocks = stat.total_blocks;
  out.f_bfree = stat.free_blocks;
  out.f_bavail = stat.free_blocks;
  out.f_files = stat.total_files;
  out.f_ffree = stat.free_files;
  out.f_favail = stat.free_files;
  out.f_namemax = stat.name_max;
  sink_.statfs(req, out);
}

void FuseAdapter::do_getxattr(fuse_req_t req, Ino ino, std::string_view name, std::size_t size,
                              const Caller& caller) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  const Snapshot snap = fs_.acquire_snapshot();
  const Node* node = find_or_reply(req, snap, ino);
  if (node == nullptr) {
    return;
  }
  const RequestContext context = build_context(caller);
  const XattrView view(*node, context);
  if (size == 0) {
    const Result<std::size_t> needed = view.get(name, std::span<std::byte>{});
    const std::size_t* count = needed.value_or_null();
    if (count == nullptr) {
      sink_.err(req, to_errno(needed.error_if_failed()->code));
      return;
    }
    sink_.xattr_size(req, *count);
    return;
  }
  std::vector<char> buffer(size);
  const Result<std::size_t> result =
      view.get(name, std::as_writable_bytes(std::span<char>{buffer}));
  const std::size_t* written = result.value_or_null();
  if (written == nullptr) {
    sink_.err(req, to_errno(result.error_if_failed()->code));
    return;
  }
  sink_.buf(req, std::span<const char>{buffer.data(), *written});
}

void FuseAdapter::do_listxattr(fuse_req_t req, Ino ino, std::size_t size, const Caller& caller) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  const Snapshot snap = fs_.acquire_snapshot();
  const Node* node = find_or_reply(req, snap, ino);
  if (node == nullptr) {
    return;
  }
  const RequestContext context = build_context(caller);
  const XattrView view(*node, context);
  if (size == 0) {
    // 大きさ 0 のスパンは必要バイト数の問い合わせであり、XattrView::list() は
    // この形では失敗しない（名前を探さないため `kNoXattr` の余地が無い。
    // do_getxattr() の size==0 分岐とは異なる）。エラー分岐を書くと到達不能になる。
    const Result<std::size_t> needed = view.list(std::span<char>{});
    sink_.xattr_size(req, *needed.value_or_null());
    return;
  }
  std::vector<char> buffer(size);
  const Result<std::size_t> result = view.list(buffer);
  const std::size_t* written = result.value_or_null();
  if (written == nullptr) {
    sink_.err(req, to_errno(result.error_if_failed()->code));
    return;
  }
  sink_.buf(req, std::span<const char>{buffer.data(), *written});
}

void FuseAdapter::do_lseek(fuse_req_t req, Ino ino, off_t off, int whence,
                           const fuse_file_info& /*info*/) {
  if (reply_if_medium_changed(req)) {
    return;
  }
  if (off < 0) {
    sink_.err(req, to_errno(ErrorCode::kNoDataAtOffset));
    return;
  }
  const Snapshot snap = fs_.acquire_snapshot();
  const auto target =
      (whence == SEEK_HOLE) ? FileSystem::SeekTarget::kHole : FileSystem::SeekTarget::kData;
  const Result<std::uint64_t> result =
      fs_.lseek(snap, ino, static_cast<std::uint64_t>(off), target);
  const std::uint64_t* position = result.value_or_null();
  if (position == nullptr) {
    sink_.err(req, to_errno(result.error_if_failed()->code));
    return;
  }
  sink_.lseek(req, static_cast<off_t>(*position));
}

void FuseAdapter::do_forget(fuse_req_t req) const {
  // lookup count を保持しない。メタデータツリーはマウント中ずっと生存し、
  // inode 番号は UniqueID から決まるため、解放すべき資源が無い (F-09)
  sink_.none(req);
}

void FuseAdapter::do_write(fuse_req_t req, Ino ino, std::span<const std::byte> data, off_t off) {
  if (flusher_ == nullptr) {
    reply_readonly(req);
    return;
  }
  if (reply_if_change_refused(req)) {
    return;
  }
  if (off < 0) {
    sink_.err(req, EINVAL);
    return;
  }
  prepare_for_change();
  const Result<FileSystem::WriteOutcome> result =
      fs_.write_file(ino, static_cast<std::uint64_t>(off), data);
  const FileSystem::WriteOutcome* outcome = result.value_or_null();
  if (outcome == nullptr) {
    reply_error(req, *result.error_if_failed());
    return;
  }
  flusher_->on_written(outcome->effect);
  flusher_->reply_when_admitted(std::make_unique<WriteReply>(sink_, req, outcome->written));
}

void FuseAdapter::do_flush(fuse_req_t req) const {
  if (flusher_ != nullptr && flusher_->has_failed()) {
    sink_.err(req, to_errno(ErrorCode::kDeviceIo));
    return;
  }
  sink_.err(req, 0);
}

void FuseAdapter::do_release(fuse_req_t req, Ino ino, const fuse_file_info& info) {
  const std::unique_ptr<ReadAhead> owned{std::bit_cast<ReadAhead*>(info.fh)};
  if (namespaces_ != nullptr && namespaces_->release(ino)) {
    flusher_->on_edited(ino);
  }
  sink_.err(req, 0);
}

bool FuseAdapter::is_openable(fuse_req_t req, Ino ino) {
  if (namespaces_ == nullptr) {
    return find_or_reply(req, fs_.acquire_snapshot(), ino) != nullptr;
  }
  const Result<void> opened = namespaces_->open(ino);
  const Error* unopened = opened.error_if_failed();
  if (unopened != nullptr) {
    sink_.err(req, to_errno(unopened->code));
    return false;
  }
  return true;
}

bool FuseAdapter::reply_if_not_writable(fuse_req_t req) {
  if (namespaces_ == nullptr) {
    reply_readonly(req);
    return true;
  }
  if (reply_if_change_refused(req)) {
    return true;
  }
  prepare_for_change();
  return false;
}

// 書き出せない変更を、メモリに載せる前に断る
bool FuseAdapter::reply_if_change_refused(fuse_req_t req) {
  if (reply_if_medium_changed(req)) {
    return true;
  }
  if (!flusher_->refuses_changes()) {
    return false;
  }
  sink_.err(req, to_errno(ErrorCode::kDeviceIo));
  return true;
}

void FuseAdapter::set_journal(Journal* journal) noexcept { journal_ = journal; }

// ファイルを変更する操作の前に呼ぶ。識別鍵の無いディスクでは、記録を終えるまで待つ
void FuseAdapter::prepare_for_change() const {
  if (journal_ != nullptr) {
    journal_->prepare_for_change();
  }
}

// 変更する操作の失敗を返す。空きが足りないなら、書き出しのスレッドに知らせる。
void FuseAdapter::reply_error(fuse_req_t req, const Error& error) {
  if (error.code == ErrorCode::kNoSpace) {
    flusher_->on_refused();
  }
  sink_.err(req, to_errno(error.code));
}

void FuseAdapter::reply_entry(fuse_req_t req, const Result<InodeAttr>& result, Ino parent) {
  const InodeAttr* attr = result.value_or_null();
  if (attr == nullptr) {
    reply_error(req, *result.error_if_failed());
    return;
  }
  flusher_->on_edited(parent);
  sink_.entry(req, to_entry_param(*attr));
}

void FuseAdapter::reply_done(fuse_req_t req, const Result<void>& result, Ino parent,
                             Ino new_parent) {
  const Error* refused = result.error_if_failed();
  if (refused != nullptr) {
    reply_error(req, *refused);
    return;
  }
  flusher_->on_edited(parent);
  flusher_->on_edited(new_parent);
  sink_.err(req, 0);
}

void FuseAdapter::do_create(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                            fuse_file_info& info, const Caller& caller) {
  if (reply_if_not_writable(req)) {
    return;
  }
  const Result<InodeAttr> result = namespaces_->create(
      parent, name,
      NewOwner{.mode = mode, .uid = caller.uid, .gid = caller.gid, .umask = caller.umask});
  const InodeAttr* attr = result.value_or_null();
  if (attr == nullptr) {
    reply_error(req, *result.error_if_failed());
    return;
  }
  flusher_->on_edited(parent);
  info.keep_cache = 1;
  std::unique_ptr<ReadAhead> ahead = std::make_unique<ReadAhead>();
  info.fh = std::bit_cast<std::uint64_t>(ahead.get());
  if (sink_.create(req, to_entry_param(*attr), info) == 0) {
    [[maybe_unused]] const ReadAhead* released = ahead.release();
    return;
  }
  info.fh = 0;
  static_cast<void>(namespaces_->release(attr->ino));
}

void FuseAdapter::do_mknod(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                           const Caller& caller) {
  if (!S_ISREG(mode)) {
    reply_readonly(req);
    return;
  }
  if (reply_if_not_writable(req)) {
    return;
  }
  reply_entry(
      req,
      namespaces_->make_file(
          parent, name,
          NewOwner{.mode = mode, .uid = caller.uid, .gid = caller.gid, .umask = caller.umask}),
      parent);
}

void FuseAdapter::do_mkdir(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                           const Caller& caller) {
  if (reply_if_not_writable(req)) {
    return;
  }
  reply_entry(
      req,
      namespaces_->make_directory(
          parent, name,
          NewOwner{.mode = mode, .uid = caller.uid, .gid = caller.gid, .umask = caller.umask}),
      parent);
}

void FuseAdapter::do_symlink(fuse_req_t req, std::string_view target, Ino parent,
                             std::string_view name, const Caller& caller) {
  if (reply_if_not_writable(req)) {
    return;
  }
  reply_entry(req,
              namespaces_->make_symlink(parent, name, target,
                                        NewOwner{.mode = 0, .uid = caller.uid, .gid = caller.gid}),
              parent);
}

void FuseAdapter::do_link(fuse_req_t req, Ino ino, Ino parent, std::string_view name) {
  if (reply_if_not_writable(req)) {
    return;
  }
  reply_entry(req, namespaces_->link(ino, parent, name), parent);
}

void FuseAdapter::do_unlink(fuse_req_t req, Ino parent, std::string_view name) {
  if (reply_if_not_writable(req)) {
    return;
  }
  reply_done(req, namespaces_->unlink(parent, name), parent, parent);
}

void FuseAdapter::do_rmdir(fuse_req_t req, Ino parent, std::string_view name) {
  if (reply_if_not_writable(req)) {
    return;
  }
  reply_done(req, namespaces_->remove_directory(parent, name), parent, parent);
}

void FuseAdapter::do_rename(fuse_req_t req, Ino parent, std::string_view name, Ino new_parent,
                            std::string_view new_name, unsigned int flags) {
  if (reply_if_not_writable(req)) {
    return;
  }
  if ((flags & ~unsigned{RENAME_NOREPLACE}) != 0) {
    sink_.err(req, EINVAL);
    return;
  }
  const RenameMode mode = flags == 0 ? RenameMode::kReplace : RenameMode::kNoReplace;
  reply_done(req, namespaces_->rename(parent, name, new_parent, new_name, mode), parent,
             new_parent);
}

void FuseAdapter::do_fsync(fuse_req_t req, Ino /*ino*/) const {
  if (flusher_ == nullptr) {
    sink_.err(req, 0);
    return;
  }
  if (flusher_->has_failed()) {
    sink_.err(req, to_errno(ErrorCode::kDeviceIo));
    return;
  }
  if (journal_ != nullptr) {
    journal_->sync();
  }
  sink_.err(req, 0);
}

void FuseAdapter::do_setattr(fuse_req_t req, Ino ino, const struct stat& attr, int to_set) {
  if (editor_ == nullptr) {
    reply_readonly(req);
    return;
  }
  if (reply_if_change_refused(req)) {
    return;
  }
  if ((to_set & FUSE_SET_ATTR_SIZE) != 0 && attr.st_size < 0) {
    sink_.err(req, EINVAL);
    return;
  }
  prepare_for_change();
  const FileTime now =
      std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
  const Result<InodeAttr> result = editor_->set_attributes(ino, attr_change_of(attr, to_set, now));
  const InodeAttr* changed = result.value_or_null();
  if (changed == nullptr) {
    reply_error(req, *result.error_if_failed());
    return;
  }
  flusher_->on_edited(ino);
  auto reply = std::make_unique<AttrReply>(sink_, req, to_stat(*changed), opts_.attr_timeout_sec);
  if ((to_set & FUSE_SET_ATTR_SIZE) == 0) {
    reply->complete();
    return;
  }
  flusher_->reply_to_edit(ino, std::move(reply));
}

void FuseAdapter::do_fallocate(fuse_req_t req, Ino ino, int mode, off_t offset, off_t length) {
  if (editor_ == nullptr) {
    reply_readonly(req);
    return;
  }
  if (reply_if_change_refused(req)) {
    return;
  }
  if (offset < 0 || length <= 0) {
    sink_.err(req, EINVAL);
    return;
  }
  prepare_for_change();
  const Result<void> result =
      editor_->allocate(ino, fallocate_mode_of(mode), static_cast<std::uint64_t>(offset),
                        static_cast<std::uint64_t>(length));
  const Error* refused = result.error_if_failed();
  if (refused != nullptr) {
    reply_error(req, *refused);
    return;
  }
  flusher_->on_edited(ino);
  flusher_->reply_to_edit(ino, std::make_unique<ErrnoReply>(sink_, req));
}

void FuseAdapter::do_setxattr(fuse_req_t req, Ino ino, std::string_view name,
                              std::span<const std::byte> value, int flags) {
  if (xattr_editor_ == nullptr) {
    reply_readonly(req);
    return;
  }
  if (reply_if_change_refused(req)) {
    return;
  }
  XattrSetMode mode = XattrSetMode::kAny;
  if ((flags & XATTR_CREATE) != 0) {
    mode = XattrSetMode::kCreate;
  } else if ((flags & XATTR_REPLACE) != 0) {
    mode = XattrSetMode::kReplace;
  }
  prepare_for_change();
  reply_xattr_edit(req, ino, xattr_editor_->set(ino, name, value, mode));
}

void FuseAdapter::do_removexattr(fuse_req_t req, Ino ino, std::string_view name) {
  if (xattr_editor_ == nullptr) {
    reply_readonly(req);
    return;
  }
  if (reply_if_change_refused(req)) {
    return;
  }
  prepare_for_change();
  reply_xattr_edit(req, ino, xattr_editor_->remove(ino, name));
}

void FuseAdapter::reply_xattr_edit(fuse_req_t req, Ino ino, const Result<void>& result) {
  const Error* refused = result.error_if_failed();
  if (refused != nullptr) {
    reply_error(req, *refused);
    return;
  }
  flusher_->on_edited(ino);
  sink_.err(req, 0);
}

void FuseAdapter::do_init(fuse_conn_info& conn) {
  configure_connection(conn);
  if (!log_.enabled(LogLevel::kInfo)) {
    return;
  }
  log_.log(LogLevel::kInfo, std::source_location::current(), describe_capabilities(conn.capable));
}

void FuseAdapter::reply_readonly(fuse_req_t req) const {
  sink_.err(req, to_errno(ErrorCode::kReadOnly));
}

}  // namespace rurifs
