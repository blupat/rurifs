#!/usr/bin/env bash
# clang-tidy をビルドに統合して実行する。
#
# 実行そのものは static-analysis スキルのスクリプトが持つ。
# ここは人間がリポジトリルートから叩くための入口にとどめる。
#
# 第 1 引数でビルドディレクトリを変更できる（既定は build-tidy）。
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${repo_root}"

runner=".claude/skills/static-analysis/scripts/run_clang_tidy.sh"

bash "${runner}" "$@"
