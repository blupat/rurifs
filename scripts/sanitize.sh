#!/usr/bin/env bash
# ASan/UBSan と TSan でテストを実行する。
#
# 実行そのものは sanitizers スキルのスクリプトが持つ。
# ここは人間がリポジトリルートから叩くための入口にとどめる。
#
# 第 1 引数で対象を絞れる（asan / tsan / all。既定は all）。
#
# 終了コード 2 は「環境の問題で TSan を実行できない」を意味する。
# 「データ競合が無かった」ではないため、0 と同じに扱わない。
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${repo_root}"

runner=".claude/skills/sanitizers/scripts/run_sanitizers.sh"

bash "${runner}" "$@"
