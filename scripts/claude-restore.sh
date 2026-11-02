#!/usr/bin/env bash
# claude-backup.sh で退避したものを書き戻す。
#
# 書き戻し元: リポジトリ直下の unversioned/claude-home と unversioned/claude-home.json
#             （環境変数 CLAUDE_BACKUP_DIR で変更できる。退避時と同じ値を指定する）
# 書き戻し先: ~/.claude/ と ~/.claude.json
#
# ★ Claude Code を終了した状態で、素のターミナルから実行すること。
#   Claude Code の起動中に書き戻すと、終了時に ~/.claude.json が
#   起動中の状態で上書きされ、書き戻した内容が消える。
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

repo_root=""
if resolved_root="$(git -C "${script_dir}" rev-parse --show-toplevel 2>/dev/null)"; then
  repo_root="${resolved_root}"
fi

# 退避先を決める。指定がなければリポジトリ直下の unversioned/ を使う。
# git の管理下でない場所へ置かれた場合はスクリプトの隣を使う。
backup_dir="${CLAUDE_BACKUP_DIR:-}"
if [[ -z "${backup_dir}" ]]; then
  if [[ -n "${repo_root}" ]]; then
    backup_dir="${repo_root}/unversioned"
  else
    backup_dir="${script_dir}"
  fi
fi
backup_dir="$(realpath -m "${backup_dir}")"
src="${backup_dir}/claude-home"

if [[ ! -d "${src}" ]]; then
  echo "error: ${src} がありません。先に claude-backup.sh を実行してください" >&2
  exit 1
fi

if pgrep -u "$(id -u)" -f 'claude' >/dev/null 2>&1; then
  echo "warning: claude らしきプロセスが動いています。終了してから実行してください" >&2
  echo "  確認: pgrep -a -u \"\$(id -u)\" -f claude" >&2
fi

mkdir -p "${HOME}/.claude"
cp -a "${src}/." "${HOME}/.claude/"
[[ -f "${src}.json" ]] && cp -a "${src}.json" "${HOME}/.claude.json"

# --no-credentials で退避した場合は .credentials.json が無いため、失敗を許容する。
chmod 600 "${HOME}/.claude.json" 2>/dev/null || true
chmod 600 "${HOME}/.claude/.credentials.json" 2>/dev/null || true

echo "書き戻しました。会話の再開:"
echo "  claude --resume"
