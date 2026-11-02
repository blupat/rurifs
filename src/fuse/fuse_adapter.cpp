#include "blurayfs/fuse/fuse_adapter.hpp"

#include <sys/stat.h>

#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <source_location>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "blurayfs/common/types.hpp"
#include "blurayfs/fuse/errno_map.hpp"

namespace blurayfs {
namespace {

// CAP_SYS_ADMIN の bit 位置 (`<linux/capability.h>` の `CAP_SYS_ADMIN`)。
constexpr int kCapSysAdminBit = 21;

struct RequestedCapability {
  unsigned bit;
  std::string_view name;
};

constexpr std::array<RequestedCapability, 8> kRequestedCapabilities{{
    {.bit = FUSE_CAP_EXPORT_SUPPORT, .name = "FUSE_CAP_EXPORT_SUPPORT"},
    {.bit = FUSE_CAP_READDIRPLUS, .name = "FUSE_CAP_READDIRPLUS"},
    {.bit = FUSE_CAP_READDIRPLUS_AUTO, .name = "FUSE_CAP_READDIRPLUS_AUTO"},
    {.bit = FUSE_CAP_PARALLEL_DIROPS, .name = "FUSE_CAP_PARALLEL_DIROPS"},
    {.bit = FUSE_CAP_ASYNC_READ, .name = "FUSE_CAP_ASYNC_READ"},
    {.bit = FUSE_CAP_SPLICE_READ, .name = "FUSE_CAP_SPLICE_READ"},
    {.bit = FUSE_CAP_SPLICE_WRITE, .name = "FUSE_CAP_SPLICE_WRITE"},
    {.bit = FUSE_CAP_SPLICE_MOVE, .name = "FUSE_CAP_SPLICE_MOVE"},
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
  conn.want |= negotiate_want(conn.capable);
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

}  // namespace

FuseAdapter::FuseAdapter(FileSystem& filesystem, const MountOptions& opts, Logger& log,
                         Statistics& statistics, ReplySink& sink) noexcept
    : fs_(filesystem),
      opts_(opts),
      log_(log),
      statistics_(statistics),
      sink_(sink),
      attr_policy_(opts.attr_policy()) {}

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
  entry.generation = 0;  // inode 番号は ICB 位置から決定的に定まる (F-09)。世代は使わない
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
  // F-01: 書き込みを伴うフラグはオープン時点で EROFS。読み取り専用マウントであることを
  // open(2) の呼び出し元へ即座に伝える (書き込みまで失敗を遅延させない)
  if ((info.flags & (O_WRONLY | O_RDWR | O_TRUNC | O_CREAT)) != 0) {
    sink_.err(req, to_errno(ErrorCode::kReadOnly));
    return;
  }
  if (reply_if_medium_changed(req)) {
    return;
  }
  const Snapshot snap = fs_.acquire_snapshot();
  const Node* node = find_or_reply(req, snap, ino);
  if (node == nullptr) {
    return;
  }
  info.keep_cache = 1;
  std::unique_ptr<ReadAhead> ahead = std::make_unique<ReadAhead>();
  info.fh = std::bit_cast<std::uint64_t>(ahead.get());
  if (sink_.open(req, info) == 0) {
    [[maybe_unused]] const ReadAhead* released = ahead.release();
  } else {
    info.fh = 0;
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
  const Snapshot snap = fs_.acquire_snapshot();
  std::vector<char> buffer(size);
  ReadOrder::Turn turn = fs_.begin_read();
  const auto offset = static_cast<std::uint64_t>(off);
  const Result<std::size_t> result =
      fs_.read_file(snap, ino, offset, std::as_writable_bytes(std::span<char>{buffer}), turn);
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
  fs_.read_ahead(snap, ino, range, turn);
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
  // inode 番号は ICB 位置から決定的に定まるため、解放すべき資源が無い (F-09)
  sink_.none(req);
}

void FuseAdapter::do_flush(fuse_req_t req) const { sink_.err(req, 0); }

void FuseAdapter::do_release(fuse_req_t req, const fuse_file_info& info) {
  const std::unique_ptr<ReadAhead> owned{std::bit_cast<ReadAhead*>(info.fh)};
  sink_.err(req, 0);
}

void FuseAdapter::do_fsync(fuse_req_t req) const {
  // dirty データが存在しないため何もせず成功を返す (F-01)。EROFS を返すと
  // rsync 等が不要な失敗を報告する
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

}  // namespace blurayfs
