#include "support/e2e/sanitizer_check.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

namespace rurifs::e2e {

void check_sanitizer_result(int exit_code, int expected) {
  if (exit_code != expected) {
    ADD_FAILURE() << "rurifs daemon exited with code " << exit_code
                  << " (a sanitizer may have aborted it, or fusermount3 -u failed)";
  }

  // `RURIFS_SANITIZER_LOG_PREFIX` (tests/e2e/CMakeLists.txt) は
  // `MountedImage` (mounted_fixture.cpp) が子プロセスへ `ASAN_OPTIONS`/
  // `UBSAN_OPTIONS`/`TSAN_OPTIONS` の `log_path` として設定する接頭辞と同じ
  // 値。sanitizer無効ビルドでも常に定義されており、その場合は単に
  // マッチするファイルが見つからない。
  const std::filesystem::path prefix_path(RURIFS_SANITIZER_LOG_PREFIX);
  const std::filesystem::path directory = prefix_path.parent_path();
  const std::string filename_prefix = prefix_path.filename().string();
  std::error_code list_error;
  if (!std::filesystem::exists(directory, list_error)) {
    return;
  }

  for (const auto& entry : std::filesystem::directory_iterator(directory, list_error)) {
    if (!entry.path().filename().string().starts_with(filename_prefix)) {
      continue;
    }
    std::ifstream report(entry.path());
    std::ostringstream content;
    content << report.rdbuf();
    // LeakSanitizerは抑制が効いた場合でも「Suppressions used:」という無害な
    // 集計を`log_path`へ書き出す（`lsan_suppressions.txt`によるlibfuse3内部
    // リークの抑制。エラーではない）。実際の検出報告には全sanitizer共通で
    // `SUMMARY:` 行が付くため、これが無い場合は無害なファイルとして
    // 削除だけ行い、失敗にはしない。
    if (content.str().find("SUMMARY:") != std::string::npos) {
      ADD_FAILURE() << "sanitizer report found at " << entry.path() << ":\n" << content.str();
    }
    // 次回実行時に古い報告と取り違えないよう、読み終えたら削除する。
    std::error_code remove_error;
    std::filesystem::remove(entry.path(), remove_error);
  }
}

}  // namespace rurifs::e2e
