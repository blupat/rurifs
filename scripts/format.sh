#!/usr/bin/env bash
# clang-format を src/ include/ tests/ に一括適用する。
#
# 検査のみ行う場合は --check を渡す（CI と同じ判定になる）。
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${repo_root}"

# 新規プロジェクトにはソースがまだ無い。これは異常ではなく初期状態であるため、
# 対象が 0 件のときは何もせず終了コード 0 で終える。
# 探索先も存在するディレクトリだけに絞る。存在しないディレクトリを find に渡すと
# エラーを表示するが、プロセス置換の中なので set -e では止まらず表示だけが残る。
search_dirs=()
for dir in src include tests; do
  [[ -d "${dir}" ]] && search_dirs+=("${dir}")
done

if [[ ${#search_dirs[@]} -eq 0 ]]; then
  echo "整形対象のディレクトリがありません。何もしません。"
  exit 0
fi

mapfile -t sources < <(find "${search_dirs[@]}" -type f \
  \( -name '*.cpp' -o -name '*.hpp' \) | sort)

if [[ ${#sources[@]} -eq 0 ]]; then
  echo "整形対象のソースがありません。何もしません。"
  exit 0
fi

if [[ ${1:-} == "--check" ]]; then
  clang-format --dry-run --Werror "${sources[@]}"
else
  clang-format -i "${sources[@]}"
fi
