#include "support/e2e/mounted_fixture.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <thread>

#include "support/e2e/sanitizer_check.hpp"

// `environ`(POSIXがプロセスの環境変数配列として定める`extern char **environ;`)
// は glibc の `<unistd.h>` が宣言する。`execve()` へ渡す `envp` を現在の環境
// から組み立てるために使う。

namespace rurifs::e2e {
namespace {

// テストのプロセスごとに、ホスト側ジャーナルの置き場所（XDG_STATE_HOME）を一時ディレクトリにする。
// 起動する rurifs が利用者のホームにジャーナルを作らないためである。子プロセスは環境を受け継ぐ
class TemporaryStateHome {
 public:
  TemporaryStateHome() {
    std::string pattern =
        (std::filesystem::temp_directory_path() / "rurifs-e2e-state-XXXXXX").string();
    if (::mkdtemp(pattern.data()) != nullptr) {
      directory_ = pattern;
      ::setenv("XDG_STATE_HOME", pattern.c_str(), 1);
    }
  }
  TemporaryStateHome(const TemporaryStateHome&) = delete;
  TemporaryStateHome& operator=(const TemporaryStateHome&) = delete;
  TemporaryStateHome(TemporaryStateHome&&) = delete;
  TemporaryStateHome& operator=(TemporaryStateHome&&) = delete;
  ~TemporaryStateHome() {
    std::error_code ignored;
    std::filesystem::remove_all(directory_, ignored);
  }

 private:
  std::filesystem::path directory_;
};

const TemporaryStateHome kStateHome;

constexpr std::chrono::milliseconds kMountPollInterval{20};
// メタデータ常駐メモリ実測用の10万ファイル規模のイメージは、実際にツリーを構築するため
// マウントに時間がかかる(通常ビルドで実測: 約15秒、TSan計装ビルドでは
// 計装のオーバーヘッドでさらに遅くなり実測: 約106秒)。ポーリングで早期に
// 抜けるため、通常サイズのイメージのテスト実行時間には影響しない。
constexpr std::chrono::seconds kMountTimeout{180};

bool is_mounted(const std::filesystem::path& mountpoint) {
  std::ifstream mounts("/proc/mounts");
  std::string line;
  while (std::getline(mounts, line)) {
    if (line.find(mountpoint.string()) != std::string::npos) {
      return true;
    }
  }
  return false;
}

void run_fusermount_unmount(const std::filesystem::path& mountpoint) {
  const ::pid_t pid = ::fork();
  if (pid == 0) {
    ::execlp("fusermount3", "fusermount3", "-u", mountpoint.c_str(), nullptr);
    ::_exit(127);
  }
  if (pid > 0) {
    int status = 0;
    ::waitpid(pid, &status, 0);
  }
}

// `/proc/mounts` に `mountpoint` を指すエントリが現れるまで待つ。
// 現れる前にデーモンが終了していれば、それ以上待たずに失敗として扱う。
bool wait_until_mounted(const std::filesystem::path& mountpoint, ::pid_t daemon_pid) {
  const auto deadline = std::chrono::steady_clock::now() + kMountTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    int status = 0;
    const ::pid_t reaped = ::waitpid(daemon_pid, &status, WNOHANG);
    if (reaped == daemon_pid) {
      return false;
    }

    if (is_mounted(mountpoint)) {
      return true;
    }
    std::this_thread::sleep_for(kMountPollInterval);
  }
  return false;
}

std::filesystem::path make_temp_mountpoint() {
  std::filesystem::path pattern = std::filesystem::temp_directory_path() / "rurifs-e2e-XXXXXX";
  std::string pattern_string = pattern.string();
  // mkdtemp は末尾の "XXXXXX" をその場で一意な名前へ書き換える。
  if (::mkdtemp(pattern_string.data()) == nullptr) {
    throw std::runtime_error("failed to create a temporary mountpoint directory");
  }
  return std::filesystem::path{pattern_string};
}

// 現在の環境変数に `ASAN_OPTIONS`/`UBSAN_OPTIONS`/`TSAN_OPTIONS` の `log_path`
// と `extra`（`名前=値`）を追加した `envp` を組み立てる。`storage` はそのバイト列の所有者であり、
// 戻り値のポインタが指す間は生きていなければならない。
//
// `setenv()` を呼んでから `execv()`（内部で現在の `environ` を読む）する方式は
// 採らない。TSan計装ビルドの `rurifs_e2e_tests` からこの方式で子プロセスを
// 起動すると、execve自体には正しい環境が渡る（straceで実測確認済み）にも
// かかわらず、子プロセス側のTSanが`log_path`を認識せず標準エラー出力へ
// レポートしてしまうことを実測で確認した（2026-09-13、design-reviewer指摘
// への対応中に発見。原因はTSan計装下での`setenv()`または`execv()`の
// インターセプタの相互作用と見られるが特定には至っていない）。`execve()`へ
// 明示的に構築した `envp` を渡す方式に変えたところ、同じTSan計装ビルドでも
// 確実に `log_path` が機能することを実測で確認した。
std::vector<char*> build_envp_with_sanitizer_options(std::vector<std::string>& storage,
                                                     std::vector<std::string> extra) {
  const std::string log_path_option = std::string("log_path=") + RURIFS_SANITIZER_LOG_PREFIX;
  storage.push_back("ASAN_OPTIONS=" + log_path_option);
  storage.push_back("UBSAN_OPTIONS=" + log_path_option);
  storage.push_back("TSAN_OPTIONS=" + log_path_option);
  for (std::string& entry : extra) {
    storage.push_back(std::move(entry));
  }

  std::vector<char*> envp;
  for (char** entry = ::environ; *entry != nullptr; ++entry) {
    envp.push_back(*entry);
  }
  for (std::string& extra : storage) {
    envp.push_back(extra.data());
  }
  envp.push_back(nullptr);
  return envp;
}

}  // namespace

bool fuse_device_available() {
  const int fd = ::open("/dev/fuse", O_RDWR);
  if (fd < 0) {
    return false;
  }
  ::close(fd);
  return true;
}

bool wait_for_flushes(const std::filesystem::path& log_path, std::size_t rounds) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
  while (std::chrono::steady_clock::now() < deadline) {
    std::ifstream log(log_path);
    std::string line;
    std::size_t finished = 0;
    while (std::getline(log, line)) {
      finished += line.find("flush statistics:") == std::string::npos ? 0 : 1;
    }
    if (finished >= rounds) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
  }
  return false;
}

MountedImage::MountedImage(const std::filesystem::path& image_path,
                           std::vector<std::string> extra_args,
                           std::vector<std::string> extra_environment,
                           const std::filesystem::path& log_path)
    : mountpoint_(make_temp_mountpoint()) {
  const ::pid_t pid = ::fork();
  if (pid < 0) {
    throw std::runtime_error("fork() failed while starting rurifs");
  }
  if (pid == 0) {
    if (!log_path.empty()) {
      const int log = ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (log < 0) {
        ::_exit(127);
      }
      ::dup2(log, STDERR_FILENO);
      ::close(log);
    }
    std::vector<std::string> args{RURIFS_BINARY_PATH, image_path.string(), mountpoint_.string(),
                                  "-f"};
    for (std::string& extra : extra_args) {
      args.push_back(std::move(extra));
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (std::string& arg : args) {
      argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    std::vector<std::string> envp_storage;
    const std::vector<char*> envp =
        build_envp_with_sanitizer_options(envp_storage, std::move(extra_environment));
    ::execve(RURIFS_BINARY_PATH, argv.data(), envp.data());
    // execve が戻るのは失敗時のみ。テストプロセスを巻き込まないよう
    // すぐに終了する。
    ::_exit(127);
  }
  daemon_pid_ = pid;

  if (!wait_until_mounted(mountpoint_, daemon_pid_)) {
    // コンストラクタが例外を送出するとデストラクタは呼ばれないため、
    // ここでデーモンの回収とマウントポイントの削除を行う。
    ::kill(daemon_pid_, SIGKILL);
    int status = 0;
    ::waitpid(daemon_pid_, &status, 0);
    std::error_code ignored;
    std::filesystem::remove(mountpoint_, ignored);
    throw std::runtime_error("rurifs did not mount within the timeout: " + mountpoint_.string());
  }
}

MountedImage::~MountedImage() {
  unmount();
  std::error_code ignored;
  std::filesystem::remove(mountpoint_, ignored);
}

const std::filesystem::path& MountedImage::mountpoint() const noexcept { return mountpoint_; }

::pid_t MountedImage::daemon_pid() const noexcept { return daemon_pid_; }

int MountedImage::unmount() {
  if (unmounted_) {
    return exit_code_;
  }
  unmounted_ = true;
  run_fusermount_unmount(mountpoint_);
  return wait_for_daemon();
}

int MountedImage::wait_for_exit(int expected) {
  if (unmounted_) {
    return exit_code_;
  }
  unmounted_ = true;
  return wait_for_daemon(expected);
}

void MountedImage::detach() const { run_fusermount_unmount(mountpoint_); }

int MountedImage::stop_with_signal(int signal) {
  if (unmounted_) {
    return exit_code_;
  }
  unmounted_ = true;
  ::kill(daemon_pid_, signal);
  const int exit_code = wait_for_daemon();
  // 後始末が壊れていると接続の切れたマウントが残り、テストのたびに溜まるため外す。
  left_mounted_after_signal_ = is_mounted(mountpoint_);
  if (left_mounted_after_signal_) {
    run_fusermount_unmount(mountpoint_);
  }
  return exit_code;
}

bool MountedImage::left_mounted_after_signal() const noexcept { return left_mounted_after_signal_; }

bool MountedImage::wait_until_killed() {
  if (unmounted_) {
    return false;
  }
  unmounted_ = true;
  int status = 0;
  ::waitpid(daemon_pid_, &status, 0);
  exit_code_ = -1;
  if (is_mounted(mountpoint_)) {
    run_fusermount_unmount(mountpoint_);
  }
  return WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
}

bool MountedImage::kill() {
  if (!unmounted_) {
    ::kill(daemon_pid_, SIGKILL);
  }
  return wait_until_killed();
}

int MountedImage::wait_for_daemon(int expected) {
  int status = 0;
  ::waitpid(daemon_pid_, &status, 0);
  exit_code_ = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  // `unmounted_` の二重実行防止ガードにより1回だけ呼ばれる。デストラクタが
  // 戻り値を捨てて `unmount()` を呼んでも、ここで検査済みになる。
  check_sanitizer_result(exit_code_, expected);
  return exit_code_;
}

ProcessResult run_rurifs(const std::vector<std::string>& args) {
  return run_program(RURIFS_BINARY_PATH, args);
}

ProcessResult run_program(const char* binary, const std::vector<std::string>& args) {
  std::array<int, 2> stderr_pipe{-1, -1};
  if (::pipe(stderr_pipe.data()) != 0) {
    throw std::runtime_error("pipe() failed while starting rurifs");
  }

  const ::pid_t pid = ::fork();
  if (pid < 0) {
    throw std::runtime_error("fork() failed while starting rurifs");
  }
  if (pid == 0) {
    ::close(stderr_pipe[0]);
    ::dup2(stderr_pipe[1], STDERR_FILENO);
    ::close(stderr_pipe[1]);

    std::vector<std::string> full_args{binary};
    full_args.insert(full_args.end(), args.begin(), args.end());
    std::vector<char*> argv;
    argv.reserve(full_args.size() + 1);
    for (std::string& arg : full_args) {
      argv.push_back(arg.data());
    }
    argv.push_back(nullptr);
    ::execv(binary, argv.data());
    ::_exit(127);
  }

  ::close(stderr_pipe[1]);
  std::ostringstream captured;
  std::array<char, 4096> buffer{};
  ssize_t read_count = 0;
  while ((read_count = ::read(stderr_pipe[0], buffer.data(), buffer.size())) > 0) {
    captured.write(buffer.data(), read_count);
  }
  ::close(stderr_pipe[0]);

  int status = 0;
  ::waitpid(pid, &status, 0);

  ProcessResult result;
  result.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  result.stderr_output = captured.str();
  return result;
}

}  // namespace rurifs::e2e
