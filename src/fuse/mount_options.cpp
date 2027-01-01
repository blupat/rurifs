#include "rurifs/fuse/mount_options.hpp"

#include <grp.h>
#include <pwd.h>
#include <unistd.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "rurifs/common/version.hpp"

namespace rurifs {
namespace {

Error invalid_option(std::string detail) {
  return Error{.code = ErrorCode::kInvalidOption,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

template <typename T>
Result<T> parse_decimal(std::string_view text) {
  T value{};
  const char* const begin = text.data();
  const char* const end = text.data() + text.size();
  const std::from_chars_result parsed = std::from_chars(begin, end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end) {
    return invalid_option("not a number: " + std::string{text});
  }
  return value;
}

Result<double> parse_double(std::string_view text) {
  double value = 0;
  const char* const begin = text.data();
  const char* const end = text.data() + text.size();
  const std::from_chars_result parsed = std::from_chars(begin, end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end) {
    return invalid_option("not a number: " + std::string{text});
  }
  return value;
}

Result<std::size_t> parse_byte_size(std::string_view text) {
  if (text.empty()) {
    return invalid_option("empty size");
  }
  std::uint64_t multiplier = 1;
  std::string_view digits = text;
  const char suffix = text.back();
  if (suffix == 'K' || suffix == 'k') {
    multiplier = std::uint64_t{1} << 10U;
    digits = text.substr(0, text.size() - 1);
  } else if (suffix == 'M' || suffix == 'm') {
    multiplier = std::uint64_t{1} << 20U;
    digits = text.substr(0, text.size() - 1);
  } else if (suffix == 'G' || suffix == 'g') {
    multiplier = std::uint64_t{1} << 30U;
    digits = text.substr(0, text.size() - 1);
  }
  const Result<std::uint64_t> count = parse_decimal<std::uint64_t>(digits);
  const std::uint64_t* value = count.value_or_null();
  if (value == nullptr) {
    return *count.error_if_failed();
  }
  return static_cast<std::size_t>(*value * multiplier);
}

Result<std::uint32_t> parse_octal_mask(std::string_view text) {
  std::uint32_t value = 0;
  const char* const begin = text.data();
  const char* const end = text.data() + text.size();
  const std::from_chars_result parsed = std::from_chars(begin, end, value, 8);
  if (parsed.ec != std::errc{} || parsed.ptr != end) {
    return invalid_option("not an octal number: " + std::string{text});
  }
  if (value > 0777U) {
    return invalid_option("mask exceeds 0777: " + std::string{text});
  }
  return value;
}

Result<std::uint32_t> resolve_uid(std::string_view text) {
  const Result<std::uint32_t> numeric = parse_decimal<std::uint32_t>(text);
  const std::uint32_t* direct = numeric.value_or_null();
  if (direct != nullptr) {
    return *direct;
  }
  const std::string name{text};
  const passwd* entry = getpwnam(name.c_str());
  if (entry == nullptr) {
    return invalid_option("unknown user: " + name);
  }
  return static_cast<std::uint32_t>(entry->pw_uid);
}

Result<std::uint32_t> resolve_gid(std::string_view text) {
  const Result<std::uint32_t> numeric = parse_decimal<std::uint32_t>(text);
  const std::uint32_t* direct = numeric.value_or_null();
  if (direct != nullptr) {
    return *direct;
  }
  const std::string name{text};
  const group* entry = getgrnam(name.c_str());
  if (entry == nullptr) {
    return invalid_option("unknown group: " + name);
  }
  return static_cast<std::uint32_t>(entry->gr_gid);
}

Result<LogLevel> parse_log_level(std::string_view text) {
  if (text == "error") {
    return LogLevel::kError;
  }
  if (text == "warn") {
    return LogLevel::kWarn;
  }
  if (text == "info") {
    return LogLevel::kInfo;
  }
  if (text == "debug") {
    return LogLevel::kDebug;
  }
  if (text == "trace") {
    return LogLevel::kTrace;
  }
  return invalid_option("unknown log_level value: " + std::string{text});
}

bool apply_flag(MountOptions& opts, std::string_view key) {
  if (key == "allow_other") {
    opts.allow_other = true;
    return true;
  }
  if (key == "ro") {
    opts.access = AccessMode::kReadOnly;
    return true;
  }
  if (key == "rw") {
    opts.access = AccessMode::kReadWrite;
    return true;
  }
  if (key == "load_medium") {
    opts.load_medium = true;
    return true;
  }
  if (key == "eject_on_unmount") {
    opts.eject_on_unmount = true;
    return true;
  }
  if (key == "verify_data") {
    opts.verify_data = true;
    return true;
  }
  return false;
}

struct Uint32Option {
  std::string_view name;
  std::uint32_t MountOptions::* field;
};

constexpr std::array<Uint32Option, 2> kUint32Options{{
    {.name = "ready_timeout", .field = &MountOptions::ready_timeout_sec},
    {.name = "flush_interval", .field = &MountOptions::flush_interval_sec},
}};

struct SizeOption {
  std::string_view name;
  std::size_t MountOptions::* field;
};

constexpr std::size_t kCacheSizeUnit = std::size_t{32} * 1024 * 1024;

constexpr std::array<SizeOption, 3> kSizeOptions{{
    {.name = "cache_size", .field = &MountOptions::cache_size},
    {.name = "dirty_limit", .field = &MountOptions::dirty_limit},
    {.name = "journal_limit", .field = &MountOptions::journal_limit},
}};

struct DoubleOption {
  std::string_view name;
  double MountOptions::* field;
};

constexpr std::array<DoubleOption, 2> kDoubleOptions{{
    {.name = "attr_timeout", .field = &MountOptions::attr_timeout_sec},
    {.name = "entry_timeout", .field = &MountOptions::entry_timeout_sec},
}};

struct MaskOption {
  std::string_view name;
  std::optional<std::uint32_t> MountOptions::* field;
};

constexpr std::array<MaskOption, 2> kOptionalMaskOptions{{
    {.name = "fmask", .field = &MountOptions::fmask},
    {.name = "dmask", .field = &MountOptions::dmask},
}};

bool try_apply_uint32(MountOptions& opts, std::string_view key, std::string_view value,
                      Result<void>& outcome) {
  for (const Uint32Option& option : kUint32Options) {
    if (key != option.name) {
      continue;
    }
    const Result<std::uint32_t> parsed = parse_decimal<std::uint32_t>(value);
    const std::uint32_t* count = parsed.value_or_null();
    outcome = (count == nullptr) ? Result<void>{*parsed.error_if_failed()} : Result<void>{};
    if (count != nullptr) {
      opts.*option.field = *count;
    }
    return true;
  }
  return false;
}

bool try_apply_size(MountOptions& opts, std::string_view key, std::string_view value,
                    Result<void>& outcome) {
  for (const SizeOption& option : kSizeOptions) {
    if (key != option.name) {
      continue;
    }
    const Result<std::size_t> parsed = parse_byte_size(value);
    const std::size_t* count = parsed.value_or_null();
    outcome = (count == nullptr) ? Result<void>{*parsed.error_if_failed()} : Result<void>{};
    if (count != nullptr) {
      opts.*option.field = *count;
    }
    return true;
  }
  return false;
}

bool try_apply_double(MountOptions& opts, std::string_view key, std::string_view value,
                      Result<void>& outcome) {
  for (const DoubleOption& option : kDoubleOptions) {
    if (key != option.name) {
      continue;
    }
    const Result<double> parsed = parse_double(value);
    const double* seconds = parsed.value_or_null();
    outcome = (seconds == nullptr) ? Result<void>{*parsed.error_if_failed()} : Result<void>{};
    if (seconds != nullptr) {
      opts.*option.field = *seconds;
    }
    return true;
  }
  return false;
}

bool try_apply_optional_mask(MountOptions& opts, std::string_view key, std::string_view value,
                             Result<void>& outcome) {
  for (const MaskOption& option : kOptionalMaskOptions) {
    if (key != option.name) {
      continue;
    }
    const Result<std::uint32_t> parsed = parse_octal_mask(value);
    const std::uint32_t* mask = parsed.value_or_null();
    outcome = (mask == nullptr) ? Result<void>{*parsed.error_if_failed()} : Result<void>{};
    if (mask != nullptr) {
      opts.*option.field = *mask;
    }
    return true;
  }
  return false;
}

Result<void> apply_recovery_option(MountOptions& opts, std::string_view value) {
  if (value != "partial") {
    return invalid_option("unknown recovery value: " + std::string{value});
  }
  opts.recovers_partially = true;
  return {};
}

Result<void> apply_remaining_value_option(MountOptions& opts, std::string_view key,
                                          std::string_view value) {
  if (key == "log_level") {
    const Result<LogLevel> level = parse_log_level(value);
    const LogLevel* parsed = level.value_or_null();
    if (parsed == nullptr) {
      return *level.error_if_failed();
    }
    opts.log_level = *parsed;
    return {};
  }
  if (key == "journal_dir") {
    opts.journal_dir = std::string{value};
    return {};
  }
  if (key == "recovery") {
    return apply_recovery_option(opts, value);
  }
  if (key == "umask") {
    const Result<std::uint32_t> parsed = parse_octal_mask(value);
    const std::uint32_t* mask = parsed.value_or_null();
    if (mask == nullptr) {
      return *parsed.error_if_failed();
    }
    opts.umask = *mask;
    return {};
  }
  if (key == "uid") {
    const Result<std::uint32_t> resolved = resolve_uid(value);
    const std::uint32_t* uid = resolved.value_or_null();
    if (uid == nullptr) {
      return *resolved.error_if_failed();
    }
    opts.force_uid = *uid;
    return {};
  }
  if (key == "gid") {
    const Result<std::uint32_t> resolved = resolve_gid(value);
    const std::uint32_t* gid = resolved.value_or_null();
    if (gid == nullptr) {
      return *resolved.error_if_failed();
    }
    opts.force_gid = *gid;
    return {};
  }
  return invalid_option("unknown option: " + std::string{key});
}

Result<void> apply_value_option(MountOptions& opts, std::string_view key, std::string_view value) {
  Result<void> outcome{};
  if (try_apply_uint32(opts, key, value, outcome)) {
    return outcome;
  }
  if (try_apply_size(opts, key, value, outcome)) {
    return outcome;
  }
  if (try_apply_double(opts, key, value, outcome)) {
    return outcome;
  }
  if (try_apply_optional_mask(opts, key, value, outcome)) {
    return outcome;
  }
  return apply_remaining_value_option(opts, key, value);
}

Result<void> apply_suboption(MountOptions& opts, std::string_view token) {
  const std::size_t separator = token.find('=');
  const std::string_view key = token.substr(0, separator);
  const bool has_value = separator != std::string_view::npos;

  if (apply_flag(opts, key)) {
    return {};
  }
  if (!has_value) {
    return invalid_option("option requires a value: " + std::string{key});
  }
  return apply_value_option(opts, key, token.substr(separator + 1));
}

Result<void> apply_o_group(MountOptions& opts, std::string_view group) {
  std::size_t start = 0;
  // `start` は毎回、直前に見つけた comma の次の位置（`group.size()` 以下）
  // からしか再開しない。`comma == npos` のときは分岐末尾で必ず `break` する
  // ため、`start <= group.size()` が偽になって抜ける経路は無い。ループ条件に
  // 書くと到達不能な偽側が MC/DC 上に残るため `for (;;)` にする。
  for (;;) {
    const std::size_t comma = group.find(',', start);
    const std::string_view token = group.substr(
        start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
    if (!token.empty()) {
      const Result<void> applied = apply_suboption(opts, token);
      const Error* failed = applied.error_if_failed();
      if (failed != nullptr) {
        return *failed;
      }
    }
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  return {};
}

struct ParseState {
  MountOptions options;
  std::vector<std::string> positionals;
};

bool apply_request(MountOptions& opts, std::string_view current) {
  if (current == "-h" || current == "--help") {
    opts.help_requested = true;
    return true;
  }
  if (current == "-V" || current == "--version") {
    opts.version_requested = true;
    return true;
  }
  return false;
}

Result<void> apply_argument(ParseState& state, std::span<const char* const> args,
                            std::size_t& index) {
  const std::string_view current{args[index]};

  if (apply_request(state.options, current)) {
    return {};
  }

  if (current == "-f") {
    state.options.foreground = true;
    return {};
  }
  if (current == "-d") {
    state.options.debug = true;
    state.options.foreground = true;
    state.options.log_level = LogLevel::kTrace;
    return {};
  }
  if (current == "-s") {
    state.options.single_threaded = true;
    return {};
  }
  if (current == "-o") {
    if (index + 1 >= args.size()) {
      return invalid_option("-o requires a value");
    }
    ++index;
    return apply_o_group(state.options, std::string_view{args[index]});
  }
  // `current == "-o"`（長さ 2）は直前の分岐で必ず処理済みのため、ここに来る
  // "-o" 始まりの文字列は常に 2 文字より長い。`size() > 2` を重ねて書くと
  // 「"-o" で始まり、かつ長さが 2 以下」という到達不能な組み合わせが
  // MC/DC 上に残る。
  if (current.starts_with("-o")) {
    return apply_o_group(state.options, current.substr(2));
  }
  if (current.starts_with("-")) {
    return invalid_option("unknown option: " + std::string{current});
  }
  state.positionals.emplace_back(current);
  return {};
}

Result<void> finish(ParseState& state) {
  constexpr std::size_t kNeeded = 2;
  if (state.positionals.size() > kNeeded) {
    return invalid_option("too many arguments");
  }
  if (state.options.help_requested || state.options.version_requested) {
    return {};
  }
  if (state.positionals.size() < kNeeded) {
    return invalid_option("missing mountpoint");
  }
  state.options.device_path = state.positionals[0];
  state.options.mountpoint = state.positionals[1];
  return {};
}

constexpr std::size_t kDirtyLimitUnit = std::size_t{64} * 1024;

Result<void> validate_flush_options(const MountOptions& opts) {
  if (opts.dirty_limit < kDirtyLimitUnit || opts.dirty_limit % kDirtyLimitUnit != 0) {
    return invalid_option("dirty_limit must be 64K or a larger multiple of 64K: " +
                          std::to_string(opts.dirty_limit));
  }
  if (opts.flush_interval_sec == 0) {
    return invalid_option("flush_interval must be 1 or more");
  }
  return {};
}

constexpr std::size_t kMinJournalLimit = std::size_t{64} * 1024 * 1024;

Result<void> validate_journal_limit(std::size_t bytes) {
  if (bytes >= kMinJournalLimit) {
    return {};
  }
  return invalid_option("journal_limit must be 64M or more: " + std::to_string(bytes));
}

// 作業ディレクトリから数えた絶対パス。デーモンになると作業ディレクトリが / に変わるため、
// 起動したときに直す。空ならそのまま
std::string absolute_dir(const std::string& path) {
  if (path.empty()) {
    return path;
  }
  // 作業ディレクトリを求められなければ空になり、ジャーナルを使わない動作になる
  std::error_code ignored;
  return std::filesystem::absolute(path, ignored).lexically_normal().string();
}

// journal_dir の既定。XDG_STATE_HOME、無ければ HOME の下。どちらも無ければ空
std::string default_journal_dir() {
  const char* state = std::getenv("XDG_STATE_HOME");
  if (state != nullptr && *state != '\0') {
    return std::string{state} + "/rurifs";
  }
  const char* home = std::getenv("HOME");
  if (home != nullptr && *home != '\0') {
    return std::string{home} + "/.local/state/rurifs";
  }
  return {};
}

Result<void> validate_cache_size(std::size_t bytes) {
  if (bytes >= kCacheSizeUnit && bytes % kCacheSizeUnit == 0) {
    return {};
  }
  return invalid_option("cache_size must be 32M or a larger multiple of 32M: " +
                        std::to_string(bytes));
}

}  // namespace

Result<MountOptions> MountOptions::parse(int argc, const char* const* argv) {
  ParseState state;
  const std::span<const char* const> arguments(argv, static_cast<std::size_t>(argc));
  for (std::size_t index = 1; index < arguments.size(); ++index) {
    const Result<void> applied = apply_argument(state, arguments, index);
    const Error* failed = applied.error_if_failed();
    if (failed != nullptr) {
      return *failed;
    }
  }
  const Result<void> finished = finish(state);
  const Error* incomplete = finished.error_if_failed();
  if (incomplete != nullptr) {
    return *incomplete;
  }
  const Result<void> sized = validate_cache_size(state.options.cache_size);
  const Error* unsized = sized.error_if_failed();
  if (unsized != nullptr) {
    return *unsized;
  }
  const Result<void> flushing = validate_flush_options(state.options);
  const Error* unflushable = flushing.error_if_failed();
  if (unflushable != nullptr) {
    return *unflushable;
  }
  const Result<void> limited = validate_journal_limit(state.options.journal_limit);
  const Error* unlimited = limited.error_if_failed();
  if (unlimited != nullptr) {
    return *unlimited;
  }
  if (state.options.journal_dir.empty()) {
    state.options.journal_dir = default_journal_dir();
  }
  state.options.journal_dir = absolute_dir(state.options.journal_dir);
  return std::move(state.options);
}

std::string_view MountOptions::help_text() {
  return "usage: rurifs [FUSE options] [-o mount-options] <device> <mountpoint>\n"
         "       rurifs -h | --help | -V | --version\n"
         "\n"
         "FUSE options:\n"
         "  -h, --help                show this message\n"
         "  -V, --version             show the version\n"
         "  -f                        run in foreground\n"
         "  -d                        debug (implies -f, log_level=trace)\n"
         "  -s                        single-threaded session loop\n"
         "  -o allow_other            allow access by other users\n"
         "  -o ro                     mount read-only\n"
         "  -o rw                     mount read-write; fails unless rurifs can write the "
         "disc\n"
         "                            without -o ro or -o rw, the disc is mounted read-write\n"
         "                            if rurifs can write it, and read-only otherwise\n"
         "                            fsync(2) does not wait until the data is recorded on the\n"
         "                            disc; it synchronizes the host journal, which keeps the\n"
         "                            changes not yet recorded and is applied at the next\n"
         "                            read-write mount after an abnormal exit\n"
         "                            the journal holds user data in plain text; it cannot\n"
         "                            tell a bit-for-bit copy of the disc from the original,\n"
         "                            and it cannot detect every change made by another\n"
         "                            implementation (such as rewriting a used area in place\n"
         "                            on BD-RE)\n"
         "\n"
         "rurifs mount options (-o key=value[,key=value...]):\n"
         "  log_level=<level>         error|warn|info|debug|trace (default: info)\n"
         "  cache_size=<size>         K/M/G suffix, a multiple of 32M, at least 32M (default: "
         "256M)\n"
         "  ready_timeout=<sec>       (default: 90)\n"
         "  load_medium               close an open tray while waiting for the drive\n"
         "  eject_on_unmount          eject the medium on unmount\n"
         "  attr_timeout=<sec>        (default: 1.0)\n"
         "  entry_timeout=<sec>       (default: 1.0)\n"
         "  verify_data               record file data with the drive's verify-after-write;\n"
         "                            without it, the verification is skipped when the drive\n"
         "                            supports that (VNR on BD-R, the Streaming bit on BD-RE)\n"
         "  dirty_limit=<size>        K/M/G suffix, a multiple of 64K, at least 64K (default: "
         "256M)\n"
         "  flush_interval=<sec>      (default: 300)\n"
         "  journal_dir=<path>        where the host journal is kept, mode 0700 (default:\n"
         "                            $XDG_STATE_HOME/rurifs or ~/.local/state/rurifs)\n"
         "  journal_limit=<size>      K/M/G suffix, at least 64M; total size of journal_dir\n"
         "                            (default: 2G)\n"
         "  recovery=partial          when the journal left by a crash cannot be applied, restore\n"
         "                            what can be restored instead of failing to mount; the\n"
         "                            journal is kept as <key>.rejected-<date>\n"
         "  uid=<n|name>              override st_uid for every file\n"
         "  gid=<n|name>              override st_gid for every file\n"
         "  umask=<octal>             (default: 0000)\n"
         "  fmask=<octal>             files only, overrides umask\n"
         "  dmask=<octal>             directories only, overrides umask\n"
         "\n"
         "capacity consumption on BD-R:\n"
         "  a location on a BD-R cannot be used again once it has been recorded, so:\n"
         "  - rewriting a file does not free the space used by the old contents\n"
         "  - deleting or shortening a file, or punching a hole with fallocate(2), does not\n"
         "    free space\n"
         "  - data is recorded in units of 64 KiB, and the unused part of a unit cannot be\n"
         "    used later\n"
         "  - rewriting a fragmented file to bring its parts together does not free the\n"
         "    original space\n"
         "  in addition:\n"
         "  - writing into a hole created by extending a file uses new space\n"
         "  - fallocate(2) only checks the free space and does not reserve any; a later\n"
         "    write can still run out of space\n"
         "\n"
         "exit status:\n"
         "  0  unmounted normally, or -h / -V\n"
         "  1  mount failed (device, permission, medium, bad option)\n"
         "  2  fatal error while mounted (unmounted while invalidated), or writing at\n"
         "     unmount failed\n";
}

std::string MountOptions::version_text() { return "rurifs " + std::string{kVersion} + "\n"; }

AttrPolicy MountOptions::attr_policy() const {
  return AttrPolicy{.force_uid = force_uid,
                    .force_gid = force_gid,
                    .fallback_uid = static_cast<std::uint32_t>(geteuid()),
                    .fallback_gid = static_cast<std::uint32_t>(getegid()),
                    .file_mask = fmask.value_or(umask),
                    .dir_mask = dmask.value_or(umask)};
}

std::vector<std::string> MountOptions::build_fuse_args(bool is_writable,
                                                       std::string_view source) const {
  std::vector<std::string> args{"rurifs"};
  std::string suboptions = "default_permissions,fsname=" + std::string{source};
  if (!is_writable) {
    suboptions += ",ro";
  }
  if (allow_other) {
    suboptions += ",allow_other";
  }
  args.emplace_back("-o");
  args.push_back(std::move(suboptions));
  if (debug) {
    args.emplace_back("-d");
  }
  return args;
}

}  // namespace rurifs
