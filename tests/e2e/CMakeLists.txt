# E2Eテストの実行ファイル。
#
# 製品ライブラリ (rurifs_core/rurifs_fuse/rurifs_dump_cli) をリンクしない。
# テスト用と利用者向けの実行バイナリをプロセスとして起動して検証するため
# (architecture.md「ビルドターゲット構成」)。構造カバレッジの計測対象は
# tests/unit/ のバイナリだけなので、ここを足してもカバレッジの数字は動かない
# (動いたら分離できていない兆候)。

include(GoogleTest)

add_executable(
  rurifs_e2e_tests
  mount_and_read_test.cpp
  startup_failure_test.cpp
  concurrent_read_test.cpp
  d1_memory_test.cpp
  format_command_test.cpp
  product_program_test.cpp
  write_test.cpp
  namespace_test.cpp
  journal_test.cpp
  xattr_acl_test.cpp
  packing_test.cpp
  concurrent_write_test.cpp
  copy_command_test.cpp
  full_disc_test.cpp
  umount_command_test.cpp
  ../support/e2e/blank_image.cpp
  ../support/e2e/cached_image.cpp
  ../support/e2e/mounted_fixture.cpp
  ../support/e2e/sanitizer_check.cpp
  ../support/e2e/sha256_file.cpp
  ../support/e2e/writable_image.cpp)

target_include_directories(rurifs_e2e_tests PRIVATE "${CMAKE_SOURCE_DIR}/tests")

# `ASAN_OPTIONS`/`UBSAN_OPTIONS`/`TSAN_OPTIONS` の `log_path` は、ここでは
# 環境変数として渡さない。`gtest_discover_tests()` の `ENVIRONMENT` に
# 複数の値（`VAR=value` を`;`で連結した1つの文字列）を渡すと、内部の
# `cmake_parse_arguments`・`set(properties ${_TEST_PROPERTIES})` という
# 非quote展開を2段階経由するため、`;`が値の区切りとして再解釈されて
# 個々の「ENVIRONMENT」プロパティが1件分の値しか受け取れなくなる
# （2026-09-13、design-reviewer指摘への対応中に実測で発見。`\;`エスケープも
# `$<SEMICOLON>`ジェネレータ式も、間に挟まる`add_custom_command`のCOMMAND引数
# 評価で早期に実体化してしまい効かない。`LSAN_OPTIONS`だけが正しく渡っていたのは
# ENVIRONMENTの値が1件だけだったため）。
# 代わりに `RURIFS_SANITIZER_LOG_PREFIX` を1つのコンパイル定義として渡し、
# `MountedImage`(tests/support/e2e/mounted_fixture.cpp)がfork後・exec前に
# 明示的に構築した`envp`を`execve()`へ渡すことで子プロセスへ個別に設定する
# （`setenv()`+`execv()`では、TSan計装ビルドで`execve`自体には正しい環境が
# 渡るにもかかわらず子プロセス側のTSanが`log_path`を認識しない現象を実測で
# 確認したため採らない。詳細は同ファイルのコメント参照）。コンパイル定義は
# `;`を含まない単一の文字列なので、上記の問題を構造的に回避できる。
set(RURIFS_E2E_SANITIZER_LOG_DIR "${CMAKE_CURRENT_BINARY_DIR}/sanitizer-logs")
file(MAKE_DIRECTORY "${RURIFS_E2E_SANITIZER_LOG_DIR}")

target_compile_definitions(
  rurifs_e2e_tests PRIVATE RURIFS_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                            RURIFS_BINARY_PATH="$<TARGET_FILE:rurifs_test_mount>"
                            RURIFS_DUMP_BINARY_PATH="$<TARGET_FILE:rurifs_test_dump>"
                            RURIFS_FORMAT_BINARY_PATH="$<TARGET_FILE:rurifs_test_format>"
                            RURIFS_PRODUCT_BINARY_PATH="$<TARGET_FILE:rurifs>"
                            RURIFS_PRODUCT_DUMP_BINARY_PATH="$<TARGET_FILE:rurifs-dump>"
                            RURIFS_PRODUCT_FORMAT_BINARY_PATH="$<TARGET_FILE:rurifs-format>"
                            RURIFS_PRODUCT_UMOUNT_BINARY_PATH="$<TARGET_FILE:rurifs-umount>"
                            RURIFS_SANITIZER_LOG_PREFIX="${RURIFS_E2E_SANITIZER_LOG_DIR}/san")

target_link_libraries(rurifs_e2e_tests PRIVATE rurifs_image_support GTest::gtest
                                                 GTest::gtest_main)

# `lsan_suppressions.txt` は libfuse3 自身の内部リーク（fuse_opt_add_arg
# 経由。抑制の理由と調査記録は同ファイルのコメントを参照）を抑制する。
# `LSAN_OPTIONS` は fork/exec した `rurifs` プロセスへも継承される
# （値が1件だけのため上記の問題は起きない）。
gtest_discover_tests(
  rurifs_e2e_tests DISCOVERY_TIMEOUT 120 PROPERTIES
  ENVIRONMENT "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan_suppressions.txt")
