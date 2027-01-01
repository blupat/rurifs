#ifndef RURIFS_FUSE_MOUNT_OPTIONS_HPP
#define RURIFS_FUSE_MOUNT_OPTIONS_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/fs/attr_policy.hpp"

namespace rurifs {

inline constexpr int kMountExitSuccess = 0;

inline constexpr int kMountExitFailure = 1;

inline constexpr int kMountExitFatal = 2;

enum class AccessMode : std::uint8_t {
  kDefault,
  kReadWrite,
  kReadOnly,
};

struct MountOptions {
  // --- 対象とマウント先 ---------------------------------------------------
  std::string device_path;
  std::string mountpoint;

  // --- 使い方・版の表示の要求 ---------------------------------------------
  bool help_requested = false;
  bool version_requested = false;

  // --- FUSE 標準オプション（そのまま保持する。libfuse へは渡さない。
  //     FuseAdapter がこれらの値からセッションの実行形態を決める） -----------
  bool foreground = false;
  bool debug = false;
  bool single_threaded = false;
  bool allow_other = false;
  AccessMode access = AccessMode::kDefault;

  // --- rurifs 固有オプション ---------------------------------------------
  LogLevel log_level = LogLevel::kInfo;
  std::size_t cache_size = std::size_t{256} * 1024 * 1024;
  std::uint32_t ready_timeout_sec = 90;
  bool load_medium = false;
  bool eject_on_unmount = false;
  double attr_timeout_sec = 1.0;
  double entry_timeout_sec = 1.0;
  bool verify_data = false;
  std::size_t dirty_limit = std::size_t{256} * 1024 * 1024;
  std::uint32_t flush_interval_sec = 300;
  // F-30。空なら置き場所が無い（ジャーナルを使わない動作で続ける）
  std::string journal_dir;
  std::size_t journal_limit = std::size_t{2} * 1024 * 1024 * 1024;
  bool recovers_partially = false;

  // F-21。名前解決 (`getpwnam(3)`/`getgrnam(3)`) は解析中に済ませ、以降の層は
  // 数値だけを見る。
  std::optional<std::uint32_t> force_uid;
  std::optional<std::uint32_t> force_gid;
  std::uint32_t umask = 0;
  std::optional<std::uint32_t> fmask;
  std::optional<std::uint32_t> dmask;

  [[nodiscard]] static Result<MountOptions> parse(int argc, const char* const* argv);

  static std::string_view help_text();

  [[nodiscard]] static std::string version_text();

  [[nodiscard]] AttrPolicy attr_policy() const;

  [[nodiscard]] std::vector<std::string> build_fuse_args(bool is_writable,
                                                         std::string_view source) const;
};

}  // namespace rurifs

#endif  // RURIFS_FUSE_MOUNT_OPTIONS_HPP
