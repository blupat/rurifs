#!/usr/bin/env bash
# 単体テストのプロファイル(profraw/unit/)から、計測対象ディレクトリ
# (既定: src/ と include/)配下の構造カバレッジ(RC・BC・MC/DC)を確認できる
# HTMLレポートを生成する。対象ディレクトリ・対象拡張子は
# collect_source_files.sh が決定する(.structural-coverage-config.yaml で上書き可能)。
#
# 単体テストバイナリは build-coverage/tests/unit/ 配下から取得する
# (tests/CMakeLists.txt が unit/integration/e2e をそれぞれ独立した
# CMakeLists.txt に分けており、ビルド成果物も物理的に分離されるため、
# テストターゲット名のハードコードは不要)。
#
# 使い方: generate_coverage_html_report.sh [ビルドディレクトリ(既定: build-coverage)] [出力先(既定: coverage_html)]
set -euo pipefail

BUILD_DIR="${1:-build-coverage}"
OUTPUT_DIR="${2:-coverage_html}"
PROFRAW_DIR="${BUILD_DIR}/profraw/unit"
PROFDATA="${BUILD_DIR}/unit.profdata"

if [[ ! -f "${PROFDATA}" ]]; then
  if ! compgen -G "${PROFRAW_DIR}"/*.profraw > /dev/null; then
    echo "error: no .profraw files found in ${PROFRAW_DIR}" >&2
    echo "  ヒント: ctest --test-dir ${BUILD_DIR} を実行してから再度呼び出してください" >&2
    exit 1
  fi
  llvm-profdata-20 merge -o "${PROFDATA}" "${PROFRAW_DIR}"/*.profraw
fi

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

llvm-cov-20 show "${FIRST_BIN}" "${OBJECT_ARGS[@]}" \
  -instr-profile="${PROFDATA}" \
  --format=html \
  --show-mcdc \
  --ignore-filename-regex='/usr/.*|.*/(tests|gtest|googletest)/.*' \
  -o "${OUTPUT_DIR}"

echo "OK: HTML report generated at ${OUTPUT_DIR}/index.html"

# llvm-cov のHTMLインデックスは Function / Line / Region / Branch の4列で、
# 本プロジェクトのクライテリア(RC・BC・MC/DC)に対応しない Line / Branch を含み、
# BC と MC/DC の列を持たない(MC/DC は各ファイルの詳細ページにしか出ない)。
# テキスト出力を解析して Function / Region / BC / MC/DC の構成に組み替える。
# BC・MC/DC の計測対象は計測対象ディレクトリ配下のみで、それ以外のファイル
# (LLVM/Clang のヘッダなど)は「-」と表示される。
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=collect_source_files.sh
source "${SCRIPT_DIR}/collect_source_files.sh"

if ! collect_source_files; then
  echo "warning: 計測対象ファイルを収集できないためサマリ表の列の組み替えをスキップします" >&2
  exit 0
fi

# llvm-cov show はレポート対象が2ファイル以上のときだけ `<絶対パス>:` の見出し行を
# 出力し、1ファイルしか該当しない場合は見出しを省く。解析側(parse_coverage.py)は
# 見出しでファイルを識別するため、計測対象が1件のときだけフォールバック値として
# そのファイルのパスを渡す(渡さないとサマリ表が丸ごと「-」表示になる)。
SINGLE_FILE_FALLBACK=()
if [[ ${#COVERAGE_SOURCE_FILES[@]} -eq 1 ]]; then
  SINGLE_FILE_FALLBACK=("${COVERAGE_SOURCE_FILES[0]}")
fi

llvm-cov-20 show "${FIRST_BIN}" "${OBJECT_ARGS[@]}" \
  -instr-profile="${PROFDATA}" \
  --show-branches=count \
  --show-mcdc \
  "${COVERAGE_SOURCE_FILES[@]}" \
  | python3 "${SCRIPT_DIR}/append_coverage_columns.py" \
      "${OUTPUT_DIR}/index.html" "${SINGLE_FILE_FALLBACK[@]}"
