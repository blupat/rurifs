#!/usr/bin/env bash
# 構造カバレッジ (RC / BC / MC/DC) の計装ビルド・実行・判定を一度に行う。
#
# 実行そのものは structural-coverage スキルのスクリプトが持つ。
# ここは人間がリポジトリルートから叩くための入口にとどめる。
#
# 第 1 引数でビルドディレクトリを変更できる（既定は build-coverage）。
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${repo_root}"

runner=".claude/skills/structural-coverage/scripts/run_coverage.sh"

bash "${runner}" "$@"
