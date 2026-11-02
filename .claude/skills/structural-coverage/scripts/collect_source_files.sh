#!/usr/bin/env bash
# 構造カバレッジの計測対象ファイルを列挙する共有モジュール。
#
# check_structural_coverage.sh(合否判定)と generate_coverage_html_report.sh
# (HTMLレポート)の両方から `source` して使う。収集ロジックを1箇所に集約するのは、
# 解析ロジックを parse_coverage.py で共有しているのと同じ理由で、二重実装による
# 乖離(片方だけがヘッダを見る等)を防ぐため。
#
# このファイルは単体では実行しない(`source` 専用)。
#
# 使い方:
#   source "${SCRIPT_DIR}/collect_source_files.sh"
#   collect_source_files                             # → COVERAGE_SOURCE_FILES[] に格納
#
# 対象ディレクトリ・対象拡張子の決定(既定値の適用・存在チェック・空リストの検出)は
# load_coverage_config.py が行い、このモジュールはその結果を使って `find` を実行するだけの
# オーケストレーションに徹する。プロジェクト固有設定は
# プロジェクトルートの `.structural-coverage-config.yaml` で上書きできる:
#
#   dirs        走査対象ディレクトリ  (既定: src include)
#   extensions  対象拡張子(ドット無し) (既定: c cc cpp cxx h hpp hxx)

# load_coverage_config.py の位置は呼び出し元の SCRIPT_DIR に依存させず、このモジュール
# 自身の位置から解決する(呼び出し元が変数名を変えても壊れないようにするため)。
_STRUCTURAL_COVERAGE_SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"

# 計測対象ファイルを COVERAGE_SOURCE_FILES 配列(絶対パス・ソート済み)に格納する。
collect_source_files() {
  # プロセス置換(`< <(...)`)では python3 の失敗を set -e / pipefail が捕まえられず、
  # 配列が空になるだけで無関係なエラーに化けるため、コマンド置換で終了ステータスを
  # 明示的に確認する。
  local dirs_output extensions_output
  if ! dirs_output="$(python3 "${_STRUCTURAL_COVERAGE_SCRIPT_DIR}/load_coverage_config.py" --dirs)"; then
    return 1
  fi
  if ! extensions_output="$(python3 "${_STRUCTURAL_COVERAGE_SCRIPT_DIR}/load_coverage_config.py" --extensions)"; then
    return 1
  fi

  local -a dirs=() extensions=()
  mapfile -t dirs <<< "${dirs_output}"
  mapfile -t extensions <<< "${extensions_output}"

  # 解決済みの拡張子リストを parse_coverage.py に引き継ぐ。同スクリプトは
  # llvm-cov show の `<絶対パス>:` 見出し行を拡張子で判別しており、ここと食い違うと
  # 「収集はしたが解析されない」ファイルが生まれてカバレッジを過大評価してしまう。
  # 拡張子という同じ知識を2箇所に持たせないため、環境変数で一方向に渡す。
  export STRUCTURAL_COVERAGE_RESOLVED_EXTENSIONS="${extensions[*]}"

  # find の述語 \( -name '*.c' -o -name '*.cpp' ... \) を拡張子リストから組み立てる。
  local -a name_predicates=()
  local extension
  for extension in "${extensions[@]}"; do
    [[ ${#name_predicates[@]} -gt 0 ]] && name_predicates+=(-o)
    name_predicates+=(-name "*.${extension}")
  done

  # llvm-cov に渡すパスは絶対パスに揃える(show/export の出力パスと突き合わせるため)。
  local -a search_roots=()
  local dir
  for dir in "${dirs[@]}"; do
    search_roots+=("${PWD}/${dir}")
  done

  mapfile -t COVERAGE_SOURCE_FILES < <(
    find "${search_roots[@]}" -type f \( "${name_predicates[@]}" \) | sort
  )

  if [[ ${#COVERAGE_SOURCE_FILES[@]} -eq 0 ]]; then
    echo "error: 計測対象のソースファイルが1件も見つかりませんでした" >&2
    echo "  走査したディレクトリ: ${dirs[*]}" >&2
    echo "  対象拡張子: ${extensions[*]}" >&2
    echo "  ヒント: プロジェクトルートで実行しているか、.structural-coverage-config.yaml の" >&2
    echo "    dirs / extensions を確認してください" >&2
    return 1
  fi

  return 0
}
