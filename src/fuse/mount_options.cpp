#include "blurayfs/fuse/mount_options.hpp"

#include <grp.h>
#include <pwd.h>
#include <unistd.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "blurayfs/common/version.hpp"

namespace blurayfs {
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
    // マウントは常に読み取り専用のため、指定は受理するだけで何も変えない (F-01)。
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
  if (key == "ignore_unrecorded") {
    opts.ignore_unrecorded = true;
    return true;
  }
  return false;
}

struct Uint32Option {
  std::string_view name;
  std::uint32_t MountOptions::* field;
};

constexpr std::array<Uint32Option, 7> kUint32Options{{
    {.name = "read_retries", .field = &MountOptions::read_retries},
    {.name = "retry_backoff_ms", .field = &MountOptions::retry_backoff_ms},
    {.name = "retry_backoff_max_ms", .field = &MountOptions::retry_backoff_max_ms},
    {.name = "ready_timeout", .field = &MountOptions::ready_timeout_sec},
    {.name = "ua_retry_limit", .field = &MountOptions::ua_retry_limit},
    {.name = "max_extents_per_file", .field = &MountOptions::max_extents_per_file},
    {.name = "max_ad_chain", .field = &MountOptions::max_ad_chain},
}};

struct SizeOption {
  std::string_view name;
  std::size_t MountOptions::* field;
};

constexpr std::size_t kCacheSizeUnit = std::size_t{32} * 1024 * 1024;

constexpr std::array<SizeOption, 1> kSizeOptions{{
    {.name = "cache_size", .field = &MountOptions::cache_size},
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
  if (current == "--image") {
    if (index + 1 >= args.size()) {
      return invalid_option("--image requires a path");
    }
    if (state.options.image_path.has_value()) {
      return invalid_option("--image specified more than once");
    }
    ++index;
    state.options.image_path = std::string{args[index]};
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
  const bool has_image = state.options.image_path.has_value();
  const std::size_t needed = has_image ? 1 : 2;
  if (state.positionals.size() > needed) {
    return invalid_option("too many arguments");
  }
  if (state.options.help_requested || state.options.version_requested) {
    return {};
  }
  if (state.positionals.size() < needed) {
    return invalid_option("missing mountpoint");
  }
  if (!has_image) {
    state.options.device_path = state.positionals[0];
    state.options.mountpoint = state.positionals[1];
  } else {
    state.options.mountpoint = state.positionals[0];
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
  return std::move(state.options);
}

std::string_view MountOptions::help_text() {
  return "usage: blurayfs [FUSE options] [-o mount-options] <device|--image <path>> "
         "<mountpoint>\n"
         "       blurayfs -h | --help | -V | --version\n"
         "\n"
         "FUSE options:\n"
         "  -h, --help                show this message\n"
         "  -V, --version             show the version\n"
         "  -f                        run in foreground\n"
         "  -d                        debug (implies -f, log_level=trace)\n"
         "  -s                        single-threaded session loop\n"
         "  -o allow_other            allow access by other users\n"
         "  -o ro                     read-only (always in effect)\n"
         "\n"
         "blurayfs options:\n"
         "  --image <path>            mount a disc image file instead of a device\n"
         "\n"
         "blurayfs mount options (-o key=value[,key=value...]):\n"
         "  log_level=<level>         error|warn|info|debug|trace (default: info)\n"
         "  cache_size=<size>         K/M/G suffix, a multiple of 32M, at least 32M (default: "
         "256M)\n"
         "  read_retries=<n>          (default: 3)\n"
         "  retry_backoff_ms=<ms>     (default: 100)\n"
         "  retry_backoff_max_ms=<ms> (default: 2000)\n"
         "  ready_timeout=<sec>       (default: 90)\n"
         "  load_medium               close an open tray while waiting for the drive\n"
         "  eject_on_unmount          eject the medium on unmount\n"
         "  ua_retry_limit=<n>        (default: 8)\n"
         "  attr_timeout=<sec>        (default: 1.0)\n"
         "  entry_timeout=<sec>       (default: 1.0)\n"
         "  ignore_unrecorded         zero-fill unrecorded ranges instead of EIO\n"
         "  max_extents_per_file=<n>  (default: 65536)\n"
         "  max_ad_chain=<n>          (default: 1024)\n"
         "  uid=<n|name>              override st_uid for every file\n"
         "  gid=<n|name>              override st_gid for every file\n"
         "  umask=<octal>             (default: 0000)\n"
         "  fmask=<octal>             files only, overrides umask\n"
         "  dmask=<octal>             directories only, overrides umask\n"
         "\n"
         "exit status:\n"
         "  0  unmounted normally, or -h / -V\n"
         "  1  mount failed (device, permission, medium, bad option)\n"
         "  2  fatal error while mounted (unmounted while invalidated)\n";
}

std::string MountOptions::version_text() { return "blurayfs " + std::string{kVersion} + "\n"; }

AttrPolicy MountOptions::attr_policy() const {
  return AttrPolicy{.force_uid = force_uid,
                    .force_gid = force_gid,
                    .fallback_uid = static_cast<std::uint32_t>(geteuid()),
                    .fallback_gid = static_cast<std::uint32_t>(getegid()),
                    .file_mask = fmask.value_or(umask),
                    .dir_mask = dmask.value_or(umask)};
}

std::vector<std::string> MountOptions::build_fuse_args() const {
  std::vector<std::string> args{"blurayfs"};
  std::string suboptions = "default_permissions,ro";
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

}  // namespace blurayfs
