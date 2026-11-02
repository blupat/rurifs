#!/usr/bin/env bash
# sanitizer によるテスト実行を通しで行う。
#
# ASan/UBSan (AddressSanitizer / UndefinedBehaviorSanitizer) と
# TSan (ThreadSanitizer) を、それぞれ別のビルドディレクトリで構成・ビルドし、
# ctest を実行する。両者は同時に有効化できないため構成を分ける。
#
# sanitizer のフラグは CMake の組み込み変数 (CMAKE_CXX_FLAGS /
# CMAKE_EXE_LINKER_FLAGS) で直接渡す。プロジェクト側の CMake コードによる
# 対応を必要としないため、テンプレート由来のプロジェクトでもそのまま動く。
#
# プロジェクト固有のオプション (ENABLE_ASAN / ENABLE_TSAN) に頼らないのは、
# オプションが存在しないプロジェクトへ -D で渡しても CMake が
# 「Manually-specified variables were not used」の警告を出すだけで
# 終了コード 0 で成功し、sanitizer 無しのビルドができあがるためである。
# テストは通るが何も検証していない状態になる。
#
# 使い方:
#   bash .claude/skills/sanitizers/scripts/run_sanitizers.sh [asan|tsan|all]
#
# 環境変数で構成を上書きできる:
#   SANITIZER_CXX_COMPILER  C++ コンパイラ（既定 clang++-20）
#   SANITIZER_C_COMPILER    C コンパイラ。設定したときだけ C 側も構成する
#
# 終了コード:
#   0  すべてのテストが通った
#   1  sanitizer が問題を検出した、またはビルド・テストが失敗した
#   2  環境の問題で TSan を実行できない（ASLR を無効化できない）
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${script_dir}/../../../.." && pwd)"
cd "${repo_root}"

target="${1:-all}"
cxx_compiler="${SANITIZER_CXX_COMPILER:-clang++-20}"

case "${target}" in
  asan | tsan | all) ;;
  *)
    echo "error: 引数は asan / tsan / all のいずれかです: ${target}" >&2
    exit 1
    ;;
esac

# ---------------------------------------------------------------------------
# TSan の事前条件: ASLR を無効化できるか
# ---------------------------------------------------------------------------
#
# TSan はシャドウメモリを固定アドレスに置くため、共有ライブラリとメインスレッドの
# スタックが特定の領域に配置されている必要がある。ASLR (Address Space Layout
# Randomization、アドレス空間配置のランダム化) のエントロピーが TSan の想定を
# 超える環境では条件を満たさない配置になり、TSan は起動時に異常終了する。
#
# LLVM 18.1 以降の TSan は personality(ADDR_NO_RANDOMIZE) で ASLR を無効化して
# 自身を再実行することで回避する。コンテナの seccomp (secure computing mode)
# がこのシステムコールを拒否すると、回避が働かない。
#
# setarch -R は TSan のランタイムと同じ personality(ADDR_NO_RANDOMIZE) を発行する。
# TSan を介さずに、同じ条件を判定できる。
#
# このチェックを置くのは、失敗を「データ競合が無かった」と取り違えないためである。
# TSan が起動に失敗した場合でも一部のテストは成功するため、出力を読み飛ばすと
# 検証したつもりで何も検証していない状態になる。
check_aslr_can_be_disabled() {
  if ! command -v setarch >/dev/null 2>&1; then
    echo "warning: setarch が見つかりません。ASLR の事前条件を判定できません。" >&2
    echo "  TSan の実行は続行します（util-linux を入れると判定できます）。" >&2
    return 0
  fi

  local stderr_output
  if stderr_output="$(setarch "$(uname -m)" -R /bin/true 2>&1 >/dev/null)"; then
    return 0
  fi

  # EPERM 以外の失敗（アーキテクチャ名を setarch が知らない等）は、
  # ASLR を無効化できないことの証明にならない。判定不能として続行する。
  if ! printf '%s' "${stderr_output}" | grep -qi 'not permitted'; then
    echo "warning: setarch が想定外の理由で失敗しました。判定不能として続行します。" >&2
    echo "  ${stderr_output}" >&2
    return 0
  fi

  return 1
}

# ---------------------------------------------------------------------------
# ビルドと実行
# ---------------------------------------------------------------------------
run_one() {
  local name="$1"
  local build_dir="$2"
  local sanitize_flags="$3"

  echo
  echo "=== ${name} ==="

  local configure_args=(
    -B "${build_dir}"
    -S .
    -G Ninja
    -DCMAKE_CXX_COMPILER="${cxx_compiler}"
    -DCMAKE_BUILD_TYPE=Debug
    -DCMAKE_CXX_FLAGS="${sanitize_flags}"
    -DCMAKE_EXE_LINKER_FLAGS="${sanitize_flags}"
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
  )

  # C を含まないプロジェクトへ CMAKE_C_COMPILER を渡すと CMake が
  # 「指定された変数が使われていない」と警告するため、明示されたときだけ渡す。
  if [[ -n "${SANITIZER_C_COMPILER:-}" ]]; then
    configure_args+=(
      -DCMAKE_C_COMPILER="${SANITIZER_C_COMPILER}"
      -DCMAKE_C_FLAGS="${sanitize_flags}"
    )
  fi

  cmake "${configure_args[@]}"
  cmake --build "${build_dir}"
  ctest --test-dir "${build_dir}" --output-on-failure
}

# UBSan は既定では違反を報告して実行を継続するため、テストが緑のまま通過する。
# -fno-sanitize-recover=all で最初の違反を異常終了に変える。
asan_flags="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"
tsan_flags="-fsanitize=thread -fno-omit-frame-pointer"

tsan_blocked=0
if [[ "${target}" == "tsan" || "${target}" == "all" ]]; then
  if ! check_aslr_can_be_disabled; then
    tsan_blocked=1
    echo
    echo "=== ThreadSanitizer をスキップします ===" >&2
    echo "この環境は ASLR を無効化できません。seccomp が" >&2
    echo "personality(ADDR_NO_RANDOMIZE) を拒否しています。" >&2
    echo >&2
    echo "TSan はシャドウメモリを固定アドレスに置くため、ASLR を無効化できないと" >&2
    echo "起動に失敗します。この状態で実行しても、結果は「データ競合が無い」ことを" >&2
    echo "意味しません。検証できていない状態です。" >&2
    echo >&2
    echo "対処: .devcontainer/seccomp-tsan.json を適用して devcontainer を" >&2
    echo "リビルドしてください。プロファイルが無い場合は" >&2
    echo "bash .devcontainer/make-seccomp-profile.sh で生成します。" >&2
  fi
fi

if [[ "${target}" == "asan" || "${target}" == "all" ]]; then
  run_one "AddressSanitizer + UndefinedBehaviorSanitizer" build-sanitize-asan "${asan_flags}"
fi

if [[ "${target}" == "tsan" || "${target}" == "all" ]] && [[ "${tsan_blocked}" -eq 0 ]]; then
  run_one "ThreadSanitizer" build-sanitize-tsan "${tsan_flags}"
fi

echo
if [[ "${tsan_blocked}" -eq 1 ]]; then
  echo "結果: ThreadSanitizer は環境の問題で実行していません。"
  exit 2
fi
echo "結果: 指定した sanitizer のテストがすべて通りました。"
