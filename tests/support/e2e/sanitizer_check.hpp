#ifndef BLURAYFS_TESTS_SUPPORT_E2E_SANITIZER_CHECK_HPP
#define BLURAYFS_TESTS_SUPPORT_E2E_SANITIZER_CHECK_HPP

namespace blurayfs::e2e {

// デーモンの終了コードと、`BLURAYFS_SANITIZER_LOG_PREFIX`
// (tests/e2e/CMakeLists.txt) が指す `log_path` 出力を検査し、異常があれば
// GTestの非致命的失敗 (`ADD_FAILURE()`) を記録する。sanitizer無効ビルドでは
// 単に該当ファイルが存在しないため、`log_path` の検査は実質的に無害な
// no-opになる（`exit_code` の検査は常に行う）。
//
// デーモンの出力を検査しないと、sanitizerが検出しても呼び出し元のE2Eテストが
// 緑のまま通過してしまう。
void check_sanitizer_result(int exit_code);

}  // namespace blurayfs::e2e

#endif  // BLURAYFS_TESTS_SUPPORT_E2E_SANITIZER_CHECK_HPP
