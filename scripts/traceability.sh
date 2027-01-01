#!/usr/bin/env bash
# テスト仕様書の行とテストコードの ID の対応を検査する。
#
# 検査そのものは test-traceability スキルのスクリプトが持つ。
# ここは人間がリポジトリルートから叩くための入口にとどめる。
#
# 引数はそのままスクリプトへ渡す（--spec-glob / --tests-dir / --id-pattern）。
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${repo_root}"

checker=".claude/skills/test-traceability/scripts/check_test_traceability.py"

python3 "${checker}" "$@"
