// `rurifs` をサブプロセスとして起動するE2Eテスト用の支援コード。
#ifndef RURIFS_TESTS_SUPPORT_E2E_MOUNTED_FIXTURE_HPP
#define RURIFS_TESTS_SUPPORT_E2E_MOUNTED_FIXTURE_HPP

#include <sys/types.h>

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace rurifs::e2e {

// `/dev/fuse` を開けるかどうかを返す。開けない環境ではE2Eテストを
// `GTEST_SKIP()` する（M3-c 実装方針メモ「論点2」）。`fuse_session_mount()`
// 到達前に失敗する起動失敗系テストはこの確認を行わない。
[[nodiscard]] bool fuse_device_available();

// テスト用の `rurifs` を `<image_path> <mountpoint> -f` で起動し、マウント完了
// まで待つ RAII フィクスチャ。デストラクタで `fusermount3 -u` を実行する。
// マウントに失敗した場合はコンストラクタが例外を送出する
// （GTestのFatal assertionはコンストラクタで使えないため）。
class MountedImage {
 public:
  // `extra_args` は `-f` の後ろに追加で渡すマウントオプション（例: `-o uid=`）。
  // `extra_environment` はデーモンの環境に足す `名前=値`（例: 仮想ディスクの記録の待ち時間
  // `RURIFS_TEST_WRITE_DELAY_MS=100`）。`log_path`
  // を渡すと、デーモンの標準エラー出力をそこへ書く。
  explicit MountedImage(const std::filesystem::path& image_path,
                        std::vector<std::string> extra_args = {},
                        std::vector<std::string> extra_environment = {},
                        const std::filesystem::path& log_path = {});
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

  // ほかの手段（`rurifs-umount` など）で外したマウントのデーモンが終わるのを待ち、終了コードを
  // 返す。以降の `unmount()` は同じ結果を返す。`expected` は正しい終了コード。
  int wait_for_exit(int expected = 0);

  // `fusermount3 -u` を実行し、デーモンが終わるのを待たない。後で `wait_for_exit()` を呼ぶ。
  void detach() const;

  // `stop_with_signal()` でデーモンが終わった後も、マウントが残っていたか。
  [[nodiscard]] bool left_mounted_after_signal() const noexcept;

  // デーモンが SIGKILL で止まるのを待ち、残ったマウントを外す。SIGKILL で止まったか。
  // 異常終了を作るテスト（仮想ディスクの RURIFS_TEST_KILL_AFTER_WRITES）が使う。
  // 終了コードを検査しない。以降の `unmount()` は -1 を返す
  bool wait_until_killed();

  // デーモンへ SIGKILL を送り、`wait_until_killed()` する
  bool kill();

 private:
  int wait_for_daemon(int expected = 0);

  std::filesystem::path mountpoint_;
  ::pid_t daemon_pid_ = -1;
  bool unmounted_ = false;
  int exit_code_ = -1;
  bool left_mounted_after_signal_ = false;
};

// `-o log_level=debug` でマウントしたデーモンのログ `log_path`
// で、データを書いた書き出しのラウンドが `rounds` 回終わるまで待つ。10
// 秒のうちに終わったか。空きは書いた直後に変わるので、書き出しを待つのに使えない。
[[nodiscard]] bool wait_for_flushes(const std::filesystem::path& log_path, std::size_t rounds);

// サブプロセスの実行結果。
struct ProcessResult {
  int exit_code = -1;
  std::string stderr_output;
};

// `rurifs` を `args` で起動し、終了まで待って結果を返す。マウントの成立を
// 前提にしないため、起動失敗系テスト（実際にマウントされない経路）に使う。
[[nodiscard]] ProcessResult run_rurifs(const std::vector<std::string>& args);

// `binary` を `args` で起動し、終了まで待って結果を返す。
[[nodiscard]] ProcessResult run_program(const char* binary, const std::vector<std::string>& args);

}  // namespace rurifs::e2e

#endif  // RURIFS_TESTS_SUPPORT_E2E_MOUNTED_FIXTURE_HPP
