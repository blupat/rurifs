// `blurayfs` をサブプロセスとして起動するE2Eテスト用の支援コード。
#ifndef BLURAYFS_TESTS_SUPPORT_E2E_MOUNTED_FIXTURE_HPP
#define BLURAYFS_TESTS_SUPPORT_E2E_MOUNTED_FIXTURE_HPP

#include <sys/types.h>

#include <filesystem>
#include <string>
#include <vector>

namespace blurayfs::e2e {

// `/dev/fuse` を開けるかどうかを返す。開けない環境ではE2Eテストを
// `GTEST_SKIP()` する（M3-c 実装方針メモ「論点2」）。`fuse_session_mount()`
// 到達前に失敗する起動失敗系テストはこの確認を行わない。
[[nodiscard]] bool fuse_device_available();

// `blurayfs --image <image_path> <mountpoint> -f` を起動し、マウント完了
// まで待つ RAII フィクスチャ。デストラクタで `fusermount3 -u` を実行する。
// マウントに失敗した場合はコンストラクタが例外を送出する
// （GTestのFatal assertionはコンストラクタで使えないため）。
class MountedImage {
 public:
  // `extra_args` は `-f` の後ろに追加で渡すマウントオプション（例:
  // `-o uid=`・`-o allow_other`）を検証する将来のE2Eテスト向けに用意した
  // 拡張点であり、現時点の呼び出し元はすべて省略値（空）を使う。
  explicit MountedImage(const std::filesystem::path& image_path,
                        std::vector<std::string> extra_args = {});
  ~MountedImage();

  MountedImage(const MountedImage&) = delete;
  MountedImage& operator=(const MountedImage&) = delete;
  MountedImage(MountedImage&&) = delete;
  MountedImage& operator=(MountedImage&&) = delete;

  [[nodiscard]] const std::filesystem::path& mountpoint() const noexcept;

  // マウントデーモンのプロセスID。メタデータ常駐メモリの実測(RSS計測)のように、
  // デーモン自身の資源を直接調べたいテストのために公開する。
  [[nodiscard]] ::pid_t daemon_pid() const noexcept;

  // `fusermount3 -u` を実行し、デーモンプロセスの終了コードを返す。
  // 二重に呼んでも安全（2回目以降は前回の結果をそのまま返す）。
  int unmount();

  // `fusermount3 -u` を使わずにデーモンへ `signal` を送り、終わるのを待って終了コードを返す。
  // シグナルで後始末して終わる経路を確かめるため。以降の `unmount()` は同じ結果を返す。
  int stop_with_signal(int signal);

  // `stop_with_signal()` でデーモンが終わった後も、マウントが残っていたか。
  [[nodiscard]] bool left_mounted_after_signal() const noexcept;

 private:
  int wait_for_daemon();

  std::filesystem::path mountpoint_;
  ::pid_t daemon_pid_ = -1;
  bool unmounted_ = false;
  int exit_code_ = -1;
  bool left_mounted_after_signal_ = false;
};

// サブプロセスの実行結果。
struct ProcessResult {
  int exit_code = -1;
  std::string stderr_output;
};

// `blurayfs` を `args` で起動し、終了まで待って結果を返す。マウントの成立を
// 前提にしないため、起動失敗系テスト（実際にマウントされない経路）に使う。
[[nodiscard]] ProcessResult run_blurayfs(const std::vector<std::string>& args);

}  // namespace blurayfs::e2e

#endif  // BLURAYFS_TESTS_SUPPORT_E2E_MOUNTED_FIXTURE_HPP
