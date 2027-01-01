#!/usr/bin/env bash
# リリースのタグを作り、main とタグを非公開リポジトリと公開リポジトリへ送る。
# 手順は docs/design/development-guidelines.md「リリース」に従う。
#
# 使い方:
#   ./tools/release.sh vX.Y.Z
#
# 公開してよいかの検査に gitleaks を使う。PATH に無ければ環境変数 GITLEAKS でパスを渡す。
set -euo pipefail

usage() {
  echo "使い方: $0 vX.Y.Z" >&2
  exit 2
}

fail() {
  echo "中止: $*" >&2
  exit 1
}

[[ $# -eq 1 ]] || usage
version="$1"
[[ "${version}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail "バージョンは vX.Y.Z の形で指定する: ${version}"

repo_root="$(git -C "$(dirname "${BASH_SOURCE[0]}")" rev-parse --show-toplevel)"
cd "${repo_root}"

# 途中で止まったときに、どのリポジトリにも同名のタグが残っていない状態から始める。
if git rev-parse -q --verify "refs/tags/${version}" >/dev/null; then
  fail "タグ ${version} がローカルに既にある"
fi
for remote in origin public-repo; do
  if [[ -n "$(git ls-remote --tags "${remote}" "refs/tags/${version}")" ]]; then
    fail "タグ ${version} が ${remote} に既にある"
  fi
done

echo "== 1. ローカルの main を origin/main まで fast-forward する"
git fetch origin main
if [[ "$(git symbolic-ref -q --short HEAD || true)" == main ]]; then
  git merge --ff-only origin/main
else
  git fetch origin main:main
fi

echo "== 2. main を Release 構成でビルドしてテストする"
# 作業ツリーではなく main の内容を検査する。チェックアウト中のブランチや未コミットの変更は
# タグを付ける内容ではないため。
release_tree="$(mktemp -d)"
trap 'rm -rf "${release_tree}"' EXIT
git archive main | tar -x -C "${release_tree}"
# || の左辺では set -e が効かないため、3 つのコマンドを && でつなぎ、どれが失敗しても止める。
(cd "${release_tree}" &&
  CXX=clang++ cmake --preset release -DBUILD_TESTING=ON -DCMAKE_COMPILE_WARNING_AS_ERROR=ON &&
  cmake --build --preset release &&
  ctest --preset release) || fail "main の Release 構成でのビルドかテストが失敗した"

echo "== 3. 公開リポジトリへ送るコミットを検査する"
git fetch public-repo
check_args=(--head main --mode merge)
if git rev-parse -q --verify refs/remotes/public-repo/main >/dev/null; then
  check_args+=(--base public-repo/main)
  range="public-repo/main..main"
else
  range="main"
fi
python3 .github/scripts/publication_check.py "${check_args[@]}" || fail "公開してよいかの検査に通らなかった"

# タグは develop → main の PR の merge commit に付ける。main の先頭がそうでなければ、
# main に PR を経ないコミットが入っているか、PR をまだ統合していない。
main_commit="$(git rev-parse main)"
parent_count="$(git rev-list --parents -n 1 "${main_commit}" | wc -w)"
[[ "${parent_count}" -eq 3 ]] || fail "main の先頭 ${main_commit:0:12} が merge commit ではない"

echo "== 4. 注釈付きタグ ${version} を作る"
git tag -a "${version}" -m "${version}" "${main_commit}"

echo "== 5. タグが main に含まれることを確かめる"
git merge-base --is-ancestor "${version}" main || fail "タグ ${version} が main に含まれない"

echo "  ブランチ:   main (${main_commit:0:12})"
echo "  タグ:       ${version}"
echo "  コミット数: $(git rev-list --count "${range}") (${range})"
read -r -p "非公開リポジトリと公開リポジトリへ送りますか？ [y/N] " answer
[[ "${answer}" == y ]] || fail "どのリポジトリへも送っていない。タグ ${version} はローカルに残っている"

echo "== 6. タグを非公開リポジトリへ送る"
git push origin "${version}"

echo "== 7. main とタグを公開リポジトリへ送る"
git push --no-verify public-repo main "${version}"
echo "完了: ${version} を公開リポジトリへ送った"
