#!/usr/bin/env bash
# 計測対象ディレクトリ(既定: src/ と include/)配下の構造カバレッジを、
# 単体テスト(tests/unit/)の実行結果のみから検証する。
# 統合テスト・E2Eテストのプロファイルは対象外(profraw/unit/ のみ使用)。
#
# 対象ディレクトリ・対象拡張子は collect_source_files.sh が決定する
# (プロジェクトごとに .structural-coverage-config.yaml で上書き可能)。
#
# 検証する5つのゲート:
#
#   1. RC%     リージョン網羅。llvm-cov のネイティブ Region Coverage 値をそのまま
#              使う。リージョンは文より細かい単位のため、Region 100% は真の命令
#              網羅(SC)100% を含意する(誤差は実際より低い値が出る向きに働くため
#              見逃しは生じない)。
#   2. BC%     分岐網羅。判定文が取りうるアウトカム(判定式全体が True / False に
#              なる2通り)を単位に数える。複合は Executed MC/DC Test Vectors の
#              Result 列に現れた相異なる値の数(0〜2)を分子・2を分母とし、単一は
#              非Folded側のうち実行回数が非ゼロの数を分子・非Folded側の数を分母と
#              する。独立性ペア(Cn-Pair)は MC/DC 固有の概念なので BC には使わない。
#                BC% = 実行されたアウトカム数 ÷ 到達可能なアウトカム数 × 100
#   3. MC/DC%  判定文を複合(条件2個以上)と単一(条件1個)に分離して合算する。
#              複合は各条件の独立性ペア(Cn-Pair)の covered数/総数、単一は
#              True/False 両踏みで1件covered・分母1件として数える。
#                MC/DC% = (複合の Cn-Pair covered + 単一の Branch covered)
#                       ÷ (複合の Cn-Pair 総数   + 単一の Branch 総数) × 100
#   4. functions カバレッジ(DO-178C 条件1: 各関数が最低1回実行されること)。
#   5. 計装漏れ検知。2つの観点で確かめる。
#      5a. 計測対象の翻訳単位を compile_commands.json のとおりに再コンパイルし、
#          Clang が `unsupported MC/DC boolean expression` を出さないことを確かめる。
#          この警告は -w / -Werror のいずれも受け付けないため、ビルドを失敗させる形では
#          捕まえられない。またビルドログを読むのでは、Ninja が再コンパイルしなかった
#          ファイルの警告が現れず「ログが空＝健全」と誤読するため、毎回自前で回す。
#      5b. 計測対象の実コード中の `&&`/`||` の個数(clang-query による AST 問い合わせ)と、
#          MC/DC条件総数から判定文数を引いた値(=複合判定文に現れる二項演算子の理論数)を
#          照合し、不一致であれば計装漏れの疑いとしてエラーにする。
#
# 情報源は llvm-cov の2回の呼び出しのみ:
#   - `export --summary-only`                  → RC(Region)・functions
#   - `show --show-branches=count --show-mcdc` → BC・MC/DC
#     (定数畳み込みされた枝を示す Folded は JSON に出ないため、この2つは
#      export では算出できない)
#
# 【このスクリプトの責務】
# 本スクリプトは外部コマンド(llvm-profdata-20 / llvm-cov-20 / find)の呼び出しと、
# その結果ファイルを各Pythonスクリプトへ受け渡すオーケストレーションに徹する。
# 集計・判定・文字列/数値処理といった処理ロジックは、レビュー容易性のためすべて
# Python側に置く(bashにawk・sed・bash算術による判定を書かない)。
#
#   collect_source_files.sh        計測対象ファイルの列挙(load_coverage_config.py 経由)
#   parse_coverage.py              show 出力の解析(ゲート2〜3の元データ) → files.tsv
#   check_coverage_gates.py        ゲート1〜3(RC・BC・MC/DC)の集計・表示・合否判定
#   check_functions_coverage.py    ゲート4(functions カバレッジ)
#   check_instrumentation_leak.py  ゲート5(計装漏れ検知)
#
# show 出力の解析ロジックは parse_coverage.py に切り出してあり、本スクリプト
# (合否判定)と append_coverage_columns.py(HTMLレポート列)の両方が同一実装を
# 共有する(二重実装による乖離を防ぐため)。
#
# 単体テストバイナリは build-coverage/tests/unit/ 配下から取得する
# (tests/CMakeLists.txt が unit/integration/e2e をそれぞれ独立した
# CMakeLists.txt に分けており、ビルド成果物も物理的に分離されるため、
# テストターゲット名のハードコードは不要)。
#
# 例外リストは、プロジェクトルートの .structural-coverage-config.yaml
# (存在する場合のみ)で exceptions.mcdc / exceptions.bc / exceptions.rc の3つの
# マッピングとして定義する。値はそれぞれのクライテリアの下限値(%)として解釈される
# (functionsゲート・計装漏れ検知に例外は無い。到達不能なコードは単体テストではなく、
# この2つのゲート自体の対象から個別に除外すべきものではないため)。
# 読み込みは check_coverage_gates.py が load_coverage_config.py 経由で直接行う。
#
# 使い方: check_structural_coverage.sh [ビルドディレクトリ(既定: build-coverage)]
#         プロジェクトルートで実行すること(.structural-coverage-config.yaml をカレントディレクトリから探すため)。
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${1:-build-coverage}"
PROFRAW_DIR="${BUILD_DIR}/profraw/unit"
PROFDATA="${BUILD_DIR}/unit.profdata"
CONFIG_FILE=".structural-coverage-config.yaml"

# shellcheck source=collect_source_files.sh
source "${SCRIPT_DIR}/collect_source_files.sh"

# 計測対象ファイルの収集(対象ディレクトリ・拡張子は設定で上書き可能)。
# 設定ミスは profdata のマージなど重い処理の前に弾きたいので、最初に呼ぶ。
collect_source_files

if ! compgen -G "${PROFRAW_DIR}"/*.profraw > /dev/null; then
  echo "error: no .profraw files found in ${PROFRAW_DIR}" >&2
  echo "  ヒント: ctest --test-dir ${BUILD_DIR} を実行してから再度呼び出してください" >&2
  exit 1
fi

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "${WORK_DIR}"' EXIT

llvm-profdata-20 merge -o "${PROFDATA}" "${PROFRAW_DIR}"/*.profraw

mapfile -t UNIT_BINS < <(find "${BUILD_DIR}/tests/unit" -maxdepth 1 -type f -executable -name '*_test' | sort)

if [[ ${#UNIT_BINS[@]} -eq 0 ]]; then
  echo "error: no unit test binaries found under ${BUILD_DIR}/tests/unit" >&2
  exit 1
fi

FIRST_BIN="${UNIT_BINS[0]}"
OBJECT_ARGS=()
for bin in "${UNIT_BINS[@]:1}"; do
  OBJECT_ARGS+=("-object=${bin}")
done

# ============================================================================
# 情報源の取得
# ============================================================================

llvm-cov-20 show "${FIRST_BIN}" "${OBJECT_ARGS[@]}" \
  -instr-profile="${PROFDATA}" \
  --show-branches=count --show-mcdc \
  "${COVERAGE_SOURCE_FILES[@]}" \
  > "${WORK_DIR}/show.txt"

llvm-cov-20 export "${FIRST_BIN}" "${OBJECT_ARGS[@]}" \
  -instr-profile="${PROFDATA}" \
  --summary-only \
  "${COVERAGE_SOURCE_FILES[@]}" \
  > "${WORK_DIR}/summary.json"

# llvm-cov show はレポート対象が2ファイル以上のときだけ `<絶対パス>:` の見出し行を
# 出力し、1ファイルしか該当しない場合は見出しを省く。計測対象が1件のときだけ、
# 見出しを補うためのフォールバック値として、そのファイルのパスを渡す。
SINGLE_FILE_FALLBACK=()
if [[ ${#COVERAGE_SOURCE_FILES[@]} -eq 1 ]]; then
  SINGLE_FILE_FALLBACK=("${COVERAGE_SOURCE_FILES[0]}")
fi

python3 "${SCRIPT_DIR}/parse_coverage.py" "${SINGLE_FILE_FALLBACK[@]}" \
  < "${WORK_DIR}/show.txt" > "${WORK_DIR}/files.tsv"

# ============================================================================
# ゲート1〜3: RC% ・ BC% ・ MC/DC%
# ============================================================================

COVERAGE_OK=1
GATES_STATUS=0
# `|| GATES_STATUS=$?` で受けるのは、set -e に殺されずに終了コードを見分けるため
# (`if ! cmd; then` の形だと本体に入った時点で $? が 0 に潰れてしまう)。
python3 "${SCRIPT_DIR}/check_coverage_gates.py" \
  "${WORK_DIR}/files.tsv" "${WORK_DIR}/summary.json" "${CONFIG_FILE}" || GATES_STATUS=$?

# exit 2 は入力が壊れていて集計自体が成立しなかったことを示す。この状態で後続ゲートを
# 走らせても意味のある値は出ず、かえってエラーが埋もれるため、ここで打ち切る。
if [[ "${GATES_STATUS}" -eq 2 ]]; then
  exit 1
elif [[ "${GATES_STATUS}" -ne 0 ]]; then
  COVERAGE_OK=0
fi

echo ""

# ============================================================================
# ゲート4: functions カバレッジ (DO-178C 条件1)
# ============================================================================

FUNCTIONS_OK=1
if ! python3 "${SCRIPT_DIR}/check_functions_coverage.py" "${WORK_DIR}/summary.json"; then
  FUNCTIONS_OK=0
fi

echo ""

# ============================================================================
# ゲート5: 計装漏れ検知(&&/|| 演算子数 と MC/DC条件総数-判定文数の照合)
# ============================================================================

LEAK_OK=1
if ! python3 "${SCRIPT_DIR}/check_instrumentation_leak.py" \
  "${WORK_DIR}/files.tsv" "${BUILD_DIR}" "${COVERAGE_SOURCE_FILES[@]}"; then
  LEAK_OK=0
fi

echo ""

if [[ "${COVERAGE_OK}" -eq 1 && "${FUNCTIONS_OK}" -eq 1 && "${LEAK_OK}" -eq 1 ]]; then
  echo "OK: RC・BC・MC/DC はすべての計測対象ファイルで 100% です(単体テストのみで計測。上記の文書化済み例外を除く)。全関数が実行され、計装漏れも検出されませんでした。"
else
  exit 1
fi
