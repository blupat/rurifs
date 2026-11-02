#!/usr/bin/env bash
# Claude Code の会話ログ・設定・認証情報を、リビルドで消えない場所へ退避する。
#
# 対象: ~/.claude/ と ~/.claude.json
# 退避先: リポジトリ直下の unversioned/claude-home と unversioned/claude-home.json
#         （環境変数 CLAUDE_BACKUP_DIR で変更できる）
#
# devcontainer をリビルドするとコンテナのファイルシステムは作り直される。
# ホームディレクトリはコンテナのレイヤー上にあるため消えるが、
# ホストからバインドマウントされたワークスペースは残る。
#
# ★ リビルドの直前に実行すること。
#   会話ログは進行中に追記されるため、早く取ると途中までのものになる。
#
# ★ Claude Code を終了してから実行すること。
#   起動中は ~/.claude.json が書き換わり続ける。
#
# 使い方:
#   ./scripts/claude-backup.sh                   すべて退避する
#   ./scripts/claude-backup.sh --no-credentials  認証情報を除いて退避する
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
dest="${backup_dir}/claude-home"

if [[ ! -d "${HOME}/.claude" ]]; then
  echo "error: ${HOME}/.claude がありません" >&2
  exit 1
fi

# 退避先がコミットされる場所だと、会話ログと OAuth トークンが
# リポジトリに入ってしまう。リポジトリの中を指しているなら、
# gitignore されていることを確かめてから書き出す。
if [[ -n "${repo_root}" && "${dest}" == "${repo_root}/"* ]]; then
  if ! git -C "${repo_root}" check-ignore -q -- "${dest}"; then
    echo "error: ${dest} は git の管理対象です。" >&2
    echo "       このまま退避すると、会話ログと認証情報をコミットしうる状態になります。" >&2
    echo "       .gitignore に加えるか、CLAUDE_BACKUP_DIR で別の場所を指定してください。" >&2
    exit 1
  fi
fi

mkdir -p "${backup_dir}"

# 退避先がリビルドで消える場所だと、退避した意味がなくなる。
# findmnt はどのマウントに属するかを返す。ルート (/) ならコンテナのレイヤー上である。
if command -v findmnt >/dev/null 2>&1; then
  mount_point="$(findmnt -n -o TARGET -T "${backup_dir}" 2>/dev/null || true)"
  if [[ "${mount_point}" == "/" ]]; then
    echo "warning: ${backup_dir} はコンテナのルートファイルシステム上にあります。" >&2
    echo "         リビルドすると退避先ごと消えます。" >&2
    echo "         ホストからバインドマウントされた場所を CLAUDE_BACKUP_DIR に指定してください。" >&2
  fi
fi

rm -rf "${dest}"
mkdir -p "${dest}"

cp -a "${HOME}/.claude/." "${dest}/"
if [[ -f "${HOME}/.claude.json" ]]; then
  cp -a "${HOME}/.claude.json" "${dest}.json"
else
  echo "warning: ${HOME}/.claude.json がありません。ディレクトリのみ退避します" >&2
fi

if [[ "${1:-}" == "--no-credentials" ]]; then
  rm -f "${dest}/.credentials.json"
  echo "認証情報は除外しました（書き戻した後に再ログインが必要です）"
fi

echo "退避しました:"
echo "  ${dest}       <- ${HOME}/.claude"
echo "  ${dest}.json  <- ${HOME}/.claude.json"
du -sh "${dest}"
