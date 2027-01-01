#include "rurifs/fs/journal_store.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <source_location>
#include <string_view>
#include <utility>

#include "rurifs/udf/journal_key.hpp"

namespace rurifs {
namespace {

constexpr unsigned int kDirectoryMode = 0700;
constexpr unsigned int kFileMode = 0600;
constexpr unsigned int kGroupOrOtherWrite = 0022;
constexpr std::size_t kReadChunk = std::size_t{1} * 1024 * 1024;
constexpr std::string_view kLockName = "lock";
constexpr std::string_view kSegmentSuffix = ".seg";
constexpr std::string_view kRejectedInfix = ".rejected-";
constexpr std::size_t kSegmentDigits = 8;

std::string_view prefix_of(JournalLog log) noexcept {
  return log == JournalLog::kChanges ? "changes-" : "disc-";
}

std::size_t index_of(JournalLog log) noexcept { return log == JournalLog::kChanges ? 0 : 1; }

// `name` が `prefix` で始まる .seg なら、その番号
std::optional<std::uint32_t> segment_number(std::string_view name, std::string_view prefix) {
  const bool is_segment = name.starts_with(prefix) && name.ends_with(kSegmentSuffix) &&
                          name.size() > prefix.size() + kSegmentSuffix.size();
  if (!is_segment) {
    return std::nullopt;
  }
  const std::string_view digits =
      name.substr(prefix.size(), name.size() - prefix.size() - kSegmentSuffix.size());
  std::uint32_t number = 0;
  const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), number);
  if (error != std::errc{} || end != digits.data() + digits.size()) {
    return std::nullopt;
  }
  return number;
}

// `value` を 10 進で、`width` 桁に満たなければ先頭を 0 で埋めて書く
std::string padded(std::uint64_t value, std::size_t width) {
  std::string text = std::to_string(value);
  if (text.size() < width) {
    text.insert(0, width - text.size(), '0');
  }
  return text;
}

std::string utc_stamp() {
  const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
  const auto day = std::chrono::floor<std::chrono::days>(now);
  const std::chrono::year_month_day date{day};
  const std::chrono::hh_mm_ss time{now - day};
  std::string stamp = padded(static_cast<std::uint64_t>(static_cast<int>(date.year())), 4);
  stamp += padded(static_cast<unsigned int>(date.month()), 2);
  stamp += padded(static_cast<unsigned int>(date.day()), 2);
  stamp += 'T';
  stamp += padded(static_cast<std::uint64_t>(time.hours().count()), 2);
  stamp += padded(static_cast<std::uint64_t>(time.minutes().count()), 2);
  stamp += padded(static_cast<std::uint64_t>(time.seconds().count()), 2);
  return stamp;
}

struct Candidate {
  std::int64_t newest = 0;
  std::uint64_t bytes = 0;
  std::string path;
};

}  // namespace

JournalStore::JournalStore(FileCalls& calls, Logger& logger, std::string root,
                           std::uint64_t limit_bytes, std::uint64_t segment_bytes) noexcept
    : calls_(calls),
      logger_(logger),
      root_(std::move(root)),
      limit_bytes_(limit_bytes),
      segment_bytes_(segment_bytes) {}

JournalStore::~JournalStore() { close(); }

Error JournalStore::host_error(const std::string& what) const {
  return Error{.code = ErrorCode::kHostIo,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = what + " (errno " + std::to_string(calls_.last_errno()) + ")"};
}

JournalStore::Log& JournalStore::log_of(JournalLog log) noexcept { return logs_.at(index_of(log)); }

std::string JournalStore::segment_path(JournalLog log, std::uint32_t number) const {
  std::string path = directory_;
  path += '/';
  path += prefix_of(log);
  path += padded(number, kSegmentDigits);
  path += kSegmentSuffix;
  return path;
}

Result<void> JournalStore::make_directories(const std::string& path) {
  for (std::size_t slash = path.find('/', 1);; slash = path.find('/', slash + 1)) {
    const std::string prefix = path.substr(0, slash);
    FileStatus status;
    const bool exists = calls_.status(prefix.c_str(), &status) == 0;
    if (!exists && calls_.make_directory(prefix.c_str(), kDirectoryMode) != 0) {
      return host_error("cannot create the journal directory " + prefix);
    }
    if (slash == std::string::npos) {
      return {};
    }
  }
}

Result<void> JournalStore::check_root(const FileStatus& status) {
  if (!S_ISDIR(status.mode)) {
    return Error{.code = ErrorCode::kHostIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the journal directory " + root_ + " is not a directory"};
  }
  if (status.uid != calls_.current_uid()) {
    return Error{.code = ErrorCode::kPermissionDenied,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the journal directory " + root_ + " is owned by another user"};
  }
  if ((status.mode & kGroupOrOtherWrite) == 0) {
    return {};
  }
  if (calls_.change_mode(root_.c_str(), kDirectoryMode) != 0) {
    return host_error("cannot restrict the journal directory " + root_);
  }
  warn("the journal directory " + root_ + " was writable by others; its mode was changed to 0700");
  return {};
}

void JournalStore::warn(const std::string& message) {
  if (logger_.enabled(LogLevel::kWarn)) {
    logger_.log(LogLevel::kWarn, std::source_location::current(), message);
  }
}

Result<void> JournalStore::prepare_root() {
  FileStatus status;
  if (calls_.status(root_.c_str(), &status) != 0) {
    return make_directories(root_);
  }
  return check_root(status);
}

bool JournalStore::has_any_journal() {
  constexpr std::size_t kNameLength = 2 * kJournalKeyBytes;
  return std::ranges::any_of(entries_of(root_), [](const std::string& name) {
    return name.size() == kNameLength &&
           name.find_first_not_of("0123456789abcdef") == std::string::npos;
  });
}

bool JournalStore::has_journal(const JournalKey& key) {
  FileStatus status;
  const std::string path = root_ + "/" + journal_key_name(key);
  return calls_.status(path.c_str(), &status) == 0;
}

std::vector<std::string> JournalStore::entries_of(const std::string& path) {
  std::vector<std::string> names;
  void* listing = calls_.open_directory(path.c_str());
  if (listing == nullptr) {
    return names;
  }
  for (const char* name = calls_.next_entry(listing); name != nullptr;
       name = calls_.next_entry(listing)) {
    const std::string_view entry{name};
    if (entry != "." && entry != "..") {
      names.emplace_back(entry);
    }
  }
  static_cast<void>(calls_.close_directory(listing));
  return names;
}

void JournalStore::scan_segments() {
  for (const JournalLog kind : {JournalLog::kChanges, JournalLog::kDisc}) {
    Log& log = log_of(kind);
    log.numbers.clear();
    for (const std::string& name : entries_of(directory_)) {
      const std::optional<std::uint32_t> number = segment_number(name, prefix_of(kind));
      if (number.has_value()) {
        log.numbers.push_back(*number);
      }
    }
    std::ranges::sort(log.numbers);
    log.number = log.numbers.empty() ? 0 : log.numbers.back();
  }
}

Result<void> JournalStore::open(const JournalKey& key, bool create) {
  key_ = key;
  directory_ = root_ + "/" + journal_key_name(key);
  if (create && calls_.make_directory(directory_.c_str(), kDirectoryMode) != 0 &&
      calls_.last_errno() != EEXIST) {
    return host_error("cannot create the journal " + directory_);
  }
  const std::string lock = directory_ + "/" + std::string{kLockName};
  lock_fd_ = calls_.open_file(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, kFileMode);
  if (lock_fd_ < 0) {
    return host_error("cannot open " + lock);
  }
  if (calls_.lock_file(lock_fd_, LOCK_EX | LOCK_NB) != 0) {
    const Error error = host_error("the journal " + directory_ + " is used by another mount");
    static_cast<void>(calls_.close_file(lock_fd_));
    lock_fd_ = -1;
    is_used_elsewhere_ = true;
    return error;
  }
  scan_segments();
  return {};
}

void JournalStore::open_for_reading(std::string directory, const JournalKey& key) {
  key_ = key;
  directory_ = std::move(directory);
  scan_segments();
}

Result<std::vector<std::byte>> JournalStore::read_file(const std::string& path) {
  const int fd = calls_.open_file(path.c_str(), O_RDONLY | O_CLOEXEC, 0);
  if (fd < 0) {
    return host_error("cannot open " + path);
  }
  std::vector<std::byte> bytes;
  std::vector<std::byte> chunk(kReadChunk);
  long read = calls_.read_some(fd, chunk.data(), chunk.size());
  while (read > 0) {
    bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + read);
    read = calls_.read_some(fd, chunk.data(), chunk.size());
  }
  const Error error = host_error("cannot read " + path);
  static_cast<void>(calls_.close_file(fd));
  if (read < 0) {
    return error;
  }
  return bytes;
}

Result<std::vector<std::vector<std::byte>>> JournalStore::read_log(JournalLog log) {
  std::vector<std::vector<std::byte>> segments;
  for (const std::uint32_t number : log_of(log).numbers) {
    Result<std::vector<std::byte>> read = read_file(segment_path(log, number));
    std::vector<std::byte>* bytes = read.value_or_null();
    if (bytes == nullptr) {
      return *read.error_if_failed();
    }
    segments.push_back(std::move(*bytes));
  }
  return segments;
}

Result<void> JournalStore::write_all(int fd, std::span<const std::span<const std::byte>> pieces) {
  for (std::span<const std::byte> bytes : pieces) {
    while (!bytes.empty()) {
      const long written = calls_.write_some(fd, bytes.data(), bytes.size());
      if (written <= 0) {
        return host_error("cannot write the journal " + directory_);
      }
      bytes = bytes.subspan(static_cast<std::size_t>(written));
    }
  }
  return {};
}

Result<void> JournalStore::open_segment(JournalLog kind, std::uint32_t number,
                                        std::uint64_t first_sequence) {
  Log& log = log_of(kind);
  const std::string path = segment_path(kind, number);
  const int fd =
      calls_.open_file(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC, kFileMode);
  if (fd < 0) {
    return host_error("cannot create " + path);
  }
  if (log.fd >= 0) {
    // 次の同期が同期してから閉じる（その前に消せば、消すときに閉じる）
    log.retired.emplace(log.number, log.fd);
    if (std::ranges::find(log.unsynced, log.fd) == log.unsynced.end()) {
      log.unsynced.push_back(log.fd);
    }
  }
  log.unsynced.push_back(fd);
  log.is_directory_dirty = true;
  log.fd = fd;
  log.number = number;
  log.numbers.push_back(number);
  log.written = kSegmentHeaderBytes;
  const std::vector<std::byte> header = encode_segment_header(
      SegmentHeader{.log = kind, .number = number, .key = key_, .first_sequence = first_sequence});
  return write_all(fd, std::array{std::span{header}});
}

Result<bool> JournalStore::start_log(JournalLog kind, std::uint64_t first_sequence) {
  if (kind == JournalLog::kChanges) {
    const Result<bool> room = make_room();
    const bool* has_room = room.value_or_null();
    if (has_room == nullptr || !*has_room) {
      return room;
    }
  }
  const Result<void> opened = open_segment(kind, log_of(kind).number + 1, first_sequence);
  const Error* unopened = opened.error_if_failed();
  if (unopened != nullptr) {
    return *unopened;
  }
  return true;
}

JournalStore::Usage JournalStore::directory_usage(const std::string& path) {
  Usage usage;
  for (const std::string& name : entries_of(path)) {
    FileStatus status;
    std::string file = path;
    file += '/';
    file += name;
    // 一覧の後に消えたファイルは、大きさ 0 として数える（status は失敗すると 0 を入れる）
    static_cast<void>(calls_.status(file.c_str(), &status));
    usage.bytes += status.size / std::max<std::uint64_t>(status.links, 1);
    usage.newest = std::max(usage.newest, status.modified_ns);
  }
  return usage;
}

std::uint64_t JournalStore::total_bytes() {
  std::uint64_t bytes = 0;
  for (const std::string& name : entries_of(root_)) {
    bytes += directory_usage(root_ + "/" + name).bytes;
  }
  return bytes;
}

bool JournalStore::is_unused(const std::string& path) {
  const std::string lock = path + "/" + std::string{kLockName};
  const int fd = calls_.open_file(lock.c_str(), O_RDWR | O_CLOEXEC, 0);
  if (fd < 0) {
    return true;
  }
  const bool is_free = calls_.lock_file(fd, LOCK_EX | LOCK_NB) == 0;
  static_cast<void>(calls_.close_file(fd));
  return is_free;
}

Result<void> JournalStore::remove_tree(const std::string& path) {
  for (const std::string& name : entries_of(path)) {
    std::string file = path;
    file += '/';
    file += name;
    if (calls_.remove_file(file.c_str()) != 0) {
      return host_error("cannot remove " + file);
    }
  }
  if (calls_.remove_directory(path.c_str()) != 0) {
    return host_error("cannot remove " + path);
  }
  return {};
}

Result<bool> JournalStore::make_room() {
  std::uint64_t total = total_bytes();
  if (total <= limit_bytes_) {
    return true;
  }
  std::vector<Candidate> candidates;
  const std::string own = directory_.substr(directory_.rfind('/') + 1);
  for (const std::string& name : entries_of(root_)) {
    const std::string path = root_ + "/" + name;
    if (name == own || !is_unused(path)) {
      continue;
    }
    const Usage usage = directory_usage(path);
    candidates.push_back(Candidate{.newest = usage.newest, .bytes = usage.bytes, .path = path});
  }
  std::ranges::sort(candidates, {}, &Candidate::newest);
  for (const Candidate& candidate : candidates) {
    const Result<void> removed = remove_tree(candidate.path);
    const Error* unremoved = removed.error_if_failed();
    if (unremoved != nullptr) {
      return *unremoved;
    }
    warn("removed the unused journal " + candidate.path + " to keep within journal_limit");
    total -= candidate.bytes;
    if (total <= limit_bytes_) {
      return true;
    }
  }
  return false;
}

Result<bool> JournalStore::append(JournalLog kind,
                                  std::span<const std::span<const std::byte>> pieces,
                                  std::uint64_t sequence, bool rotates) {
  Log& log = log_of(kind);
  std::uint64_t record_bytes = 0;
  for (const std::span<const std::byte> piece : pieces) {
    record_bytes += piece.size();
  }
  const bool is_full = rotates && log.written + record_bytes > segment_bytes_;
  if (is_full && kind == JournalLog::kChanges) {
    const Result<bool> room = make_room();
    const bool* has_room = room.value_or_null();
    if (has_room == nullptr || !*has_room) {
      return room;
    }
  }
  if (is_full) {
    const Result<void> opened = open_segment(kind, log.number + 1, sequence);
    const Error* unopened = opened.error_if_failed();
    if (unopened != nullptr) {
      return *unopened;
    }
  }
  const Result<void> written = write_all(log.fd, pieces);
  const Error* unwritten = written.error_if_failed();
  if (unwritten != nullptr) {
    return *unwritten;
  }
  log.written += record_bytes;
  if (std::ranges::find(log.unsynced, log.fd) == log.unsynced.end()) {
    log.unsynced.push_back(log.fd);
  }
  return true;
}

SyncPlan JournalStore::prepare_sync(JournalLog kind) {
  Log& log = log_of(kind);
  SyncPlan plan;
  plan.segments = std::move(log.unsynced);
  log.unsynced.clear();
  for (const auto& [number, fd] : log.retired) {
    plan.closing.push_back(fd);
  }
  log.retired.clear();
  plan.syncs_directory = log.is_directory_dirty;
  log.is_directory_dirty = false;
  return plan;
}

Result<void> JournalStore::run_sync(const SyncPlan& plan) {
  bool is_synced = true;
  for (const int fd : plan.segments) {
    is_synced = is_synced && calls_.data_sync(fd) == 0;
  }
  const Error segment_error = host_error("cannot synchronize the journal " + directory_);
  for (const int fd : plan.closing) {
    static_cast<void>(calls_.close_file(fd));
  }
  if (!is_synced) {
    return segment_error;
  }
  if (!plan.syncs_directory) {
    return {};
  }
  const int directory = calls_.open_file(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
  const bool is_directory_synced = directory >= 0 && calls_.data_sync(directory) == 0;
  const Error error = host_error("cannot synchronize the journal directory " + directory_);
  if (directory >= 0) {
    static_cast<void>(calls_.close_file(directory));
  }
  if (!is_directory_synced) {
    return error;
  }
  return {};
}

Result<void> JournalStore::sync(JournalLog kind) { return run_sync(prepare_sync(kind)); }

bool JournalStore::is_open() const noexcept { return lock_fd_ >= 0; }

std::vector<std::uint32_t> JournalStore::segments(JournalLog log) const {
  return logs_.at(index_of(log)).numbers;
}

// 消した .seg を開いたままにすると、ホストのファイルシステムが領域を解放しないので閉じる
void JournalStore::close_removed(Log& log, std::uint32_t number) noexcept {
  const auto retired = log.retired.find(number);
  if (retired != log.retired.end()) {
    std::erase(log.unsynced, retired->second);
    static_cast<void>(calls_.close_file(retired->second));
    log.retired.erase(retired);
    return;
  }
  if (number == log.number && log.fd >= 0) {
    std::erase(log.unsynced, log.fd);
    static_cast<void>(calls_.close_file(log.fd));
    log.fd = -1;
  }
}

Result<void> JournalStore::remove_segments_before(JournalLog kind, std::uint32_t number) {
  Log& log = log_of(kind);
  while (!log.numbers.empty() && log.numbers.front() < number) {
    const std::uint32_t removed = log.numbers.front();
    const std::string path = segment_path(kind, removed);
    if (calls_.remove_file(path.c_str()) != 0) {
      return host_error("cannot remove " + path);
    }
    log.numbers.erase(log.numbers.begin());
    // 消した .seg を開いたままにすると、ホストのファイルシステムが領域を解放しない
    close_removed(log, removed);
  }
  return {};
}

std::uint32_t JournalStore::current_segment(JournalLog log) const noexcept {
  return logs_.at(index_of(log)).number;
}

void JournalStore::close_log(Log& log) noexcept {
  for (const auto& [number, fd] : log.retired) {
    static_cast<void>(calls_.close_file(fd));
  }
  log.retired.clear();
  log.unsynced.clear();
  if (log.fd >= 0) {
    static_cast<void>(calls_.close_file(log.fd));
  }
  log.fd = -1;
}

void JournalStore::close() noexcept {
  for (Log& log : logs_) {
    close_log(log);
  }
  if (lock_fd_ >= 0) {
    static_cast<void>(calls_.close_file(lock_fd_));
  }
  lock_fd_ = -1;
}

bool JournalStore::is_used_elsewhere() const noexcept { return is_used_elsewhere_; }

Result<std::string> JournalStore::keep_copy() {
  std::string kept = directory_ + std::string{kRejectedInfix} + utc_stamp();
  if (calls_.make_directory(kept.c_str(), kDirectoryMode) != 0) {
    return host_error("cannot create " + kept);
  }
  for (const JournalLog log : {JournalLog::kChanges, JournalLog::kDisc}) {
    for (const std::uint32_t number : segments(log)) {
      const std::string source = segment_path(log, number);
      const std::string target = kept + source.substr(directory_.size());
      if (calls_.link_path(source.c_str(), target.c_str()) != 0) {
        return host_error("cannot link " + target);
      }
    }
  }
  return kept;
}

Result<std::string> JournalStore::reject(const JournalKey& key) {
  close();
  const std::string directory = root_ + "/" + journal_key_name(key);
  const std::string rejected = directory + std::string{kRejectedInfix} + utc_stamp();
  if (calls_.rename_path(directory.c_str(), rejected.c_str()) != 0) {
    return host_error("cannot rename " + directory);
  }
  return rejected;
}

Result<void> JournalStore::remove() {
  close();
  return remove_tree(directory_);
}

const std::string& JournalStore::directory() const noexcept { return directory_; }

}  // namespace rurifs
