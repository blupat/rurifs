#!/usr/bin/env bash
# 構造カバレッジ (RC / BC / MC/DC) の計装ビルド・テスト実行・5 ゲート判定を通しで行う。
#
# 計装フラグを CMake の組み込み変数 (CMAKE_CXX_FLAGS / CMAKE_EXE_LINKER_FLAGS) で
# 直接渡す。プロジェクト側の CMake コードによる対応を必要としないため、
# テンプレート由来のプロジェクトでもそのまま動く。
#
# プロジェクト側のオプション (以前の ENABLE_COVERAGE) に頼らないのは、
# オプションが存在しないプロジェクトへ -D で渡しても CMake が
# 「Manually-specified variables were not used」の警告を出すだけで
# 終了コード 0 で成功し、計装されていないビルドができあがるためである。
# 失敗として現れないため、カバレッジが測れていないことに気づけない。
#
# 計装の構成を CMakePresets.json に書かないのは、構成のレシピがプリセットと
# 本スクリプトの 2 か所に分かれるためである。片方だけが更新されると、
# 同じ名前の構成が経路によって別のものを指す。
#
# 判定は check_structural_coverage.sh が持つ。本スクリプトの責務は、
# 判定に必要な入力 (計装済みバイナリと profraw) を揃えることである。
#
# 第 1 引数でビルドディレクトリを変更できる（既定は build-coverage）。
# 以下の環境変数で構成を上書きできる:
#   COVERAGE_CXX_COMPILER  C++ コンパイラ（既定 clang++）
#   COVERAGE_C_COMPILER    C コンパイラ。設定したときだけ C 側も構成する
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${script_dir}/../../../.." && pwd)"
cd "${repo_root}"

build_dir="${1:-build-coverage}"
cxx_compiler="${COVERAGE_CXX_COMPILER:-clang++}"

# -fcoverage-mcdc は Clang 専用のフラグであり、他のコンパイラでは計装されない。
# 計装されないまま測ると、網羅していない判定を網羅したものとして扱うため、
# 構成の前に判定して止める。
if ! "${cxx_compiler}" --version 2>/dev/null | grep -qi clang; then
  echo "error: 構造カバレッジの計装には Clang が必要です (-fcoverage-mcdc)" >&2
  echo "  指定されたコンパイラ: ${cxx_compiler}" >&2
  echo "  COVERAGE_CXX_COMPILER で変更できます" >&2
  exit 1
fi

# -O0 は計装の精度のために指定する。最適化で判定文が畳み込まれると
# MC/DC の条件が消え、網羅したかどうかを測れなくなる。
#
# -fprofile-update=atomic は、複数のスレッドが同じ箇所を同時に通っても回数を数え漏らさない
# ために指定する。回数がずれると、通った箇所が 0 回と計算され、未達と判定されることがある。
instrument_flags="-fprofile-instr-generate -fcoverage-mapping -fcoverage-mcdc -fprofile-update=atomic -O0 -g"
link_flags="-fprofile-instr-generate -fcoverage-mapping"

configure_args=(
  -B "${build_dir}"
  -S .
  -G Ninja
  -DCMAKE_CXX_COMPILER="${cxx_compiler}"
  -DCMAKE_BUILD_TYPE=Debug
  -DCMAKE_CXX_FLAGS="${instrument_flags}"
  -DCMAKE_EXE_LINKER_FLAGS="${link_flags}"
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
)

# C を含まないプロジェクトへ CMAKE_C_COMPILER を渡すと CMake が
# 「指定された変数が使われていない」と警告するため、明示されたときだけ渡す。
if [[ -n "${COVERAGE_C_COMPILER:-}" ]]; then
  configure_args+=(
    -DCMAKE_C_COMPILER="${COVERAGE_C_COMPILER}"
    -DCMAKE_C_FLAGS="${instrument_flags}"
  )
fi

# CMAKE_BUILD_TYPE に Debug を固定するため、CMAKE_CXX_FLAGS_DEBUG に -DNDEBUG は
# 入らない。assert が有効なまま計装され、事前条件違反の分岐も計測対象になる。
cmake "${configure_args[@]}"

cmake --build "${build_dir}"

# 前回のプロファイルが残っていると、削除したテストの実行結果が混ざり
# カバレッジを過大評価する。毎回作り直す。
profraw_dir="${repo_root}/${build_dir}/profraw/unit"
rm -rf "${profraw_dir}"
mkdir -p "${profraw_dir}"

# %p (プロセス ID) と %m (バイナリの署名) を含めるのは、テストごとに別プロセスが
# 起動するため。同じ名前へ書くと後から起動したプロセスが上書きする。
# 絶対パスにするのは、ctest が各テストを別の作業ディレクトリで起動するためである。
#
# 単体テストだけを実行する。ほかのテストも実行すると、その結果が同じディレクトリに入り、
# 単体テストが通っていない箇所を網羅したものとして数える。
LLVM_PROFILE_FILE="${profraw_dir}/%p-%m.profraw" \
  ctest --test-dir "${build_dir}/tests/unit" --output-on-failure

bash "${script_dir}/check_structural_coverage.sh" "${build_dir}"
