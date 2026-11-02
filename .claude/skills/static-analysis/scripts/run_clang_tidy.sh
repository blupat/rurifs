#!/usr/bin/env bash
# clang-tidy をビルドに統合して実行する。
#
# CMAKE_CXX_CLANG_TIDY を指定した専用のビルドツリーを構成してビルドする。
# clang-tidy は各翻訳単位のコンパイルと同時に起動し、`.clang-tidy` の
# WarningsAsErrors に該当する診断が出るとその翻訳単位のビルドが失敗する。
#
# 解析対象を列挙しないのは、列挙するとどの .cpp からもインクルードされない
# ヘッダが一度も解析されないためである。ビルドグラフが対象を決める。
#
# 構成を CMakePresets.json に書かないのは、構成のレシピがプリセットと本スクリプトの
# 2 か所に分かれるためである。片方だけが更新されると、同じ名前の構成が経路によって
# 別のものを指す。CMAKE_CXX_CLANG_TIDY は CMake の組み込み変数であり、
# プロジェクト側の CMake コードによる対応を必要としない。
#
# 第 1 引数でビルドディレクトリを変更できる（既定は build-tidy）。
# 以下の環境変数で構成を上書きできる:
#   TIDY_CXX_COMPILER  C++ コンパイラ（既定 clang++-20）
#   TIDY_CXX_BINARY    C++ 用の clang-tidy（既定 clang-tidy-20）
#   TIDY_C_COMPILER    C コンパイラ。設定したときだけ C 側も解析する
#   TIDY_C_BINARY      C 用の clang-tidy（既定は TIDY_CXX_BINARY と同じ）
#   TIDY_BUILD_TYPE    CMAKE_BUILD_TYPE（既定 Debug）
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
cd "${repo_root}"

build_dir="${1:-build-tidy}"

cxx_compiler="${TIDY_CXX_COMPILER:-clang++-20}"
cxx_binary="${TIDY_CXX_BINARY:-clang-tidy-20}"
build_type="${TIDY_BUILD_TYPE:-Debug}"

configure_args=(
  -B "${build_dir}"
  -S .
  -G Ninja
  -DCMAKE_CXX_COMPILER="${cxx_compiler}"
  -DCMAKE_BUILD_TYPE="${build_type}"
  -DCMAKE_CXX_CLANG_TIDY="${cxx_binary}"
)

# C を含まないプロジェクトへ CMAKE_C_COMPILER を渡すと CMake が
# 「指定された変数が使われていない」と警告するため、明示されたときだけ渡す。
if [[ -n "${TIDY_C_COMPILER:-}" ]]; then
  configure_args+=(
    -DCMAKE_C_COMPILER="${TIDY_C_COMPILER}"
    -DCMAKE_C_CLANG_TIDY="${TIDY_C_BINARY:-${cxx_binary}}"
  )
fi

cmake "${configure_args[@]}"

cmake --build "${build_dir}"
