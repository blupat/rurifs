# 全ターゲットに共通するコンパイルオプションを定義する。
#
# 構成ごとの差分は CMakePresets.json が選び、フラグの中身はこのファイルが持つ
# (repository-structure.md 「cmake/」)。

# 共通の警告設定とインクルードパスを運ぶインターフェースライブラリ。
# 直接フラグを足すのではなくターゲット経由にすることで、
# 適用先を target_link_libraries の一覧として読めるようにする。
add_library(blurayfs_compiler_options INTERFACE)

# 数値変換の警告は clang-tidy の bugprone-narrowing-conversions が担う。
# ここではコンパイラでしか検出できないものに絞る。
target_compile_options(
  blurayfs_compiler_options
  INTERFACE -Wall
            -Wextra
            -Wpedantic
            -Werror
            -Wshadow
            -Wnon-virtual-dtor
            -Woverloaded-virtual
            -Wnull-dereference)

target_include_directories(blurayfs_compiler_options
                           INTERFACE "${PROJECT_SOURCE_DIR}/include")
