#!/usr/bin/env bash
#
# ThreadSanitizer 用の seccomp プロファイルを生成する。
#
# Docker の既定プロファイルへ、personality(2) に ADDR_NO_RANDOMIZE を渡す
# 呼び出しを許可する規則を 1 件だけ追加したものを出力する。
#
# なぜ必要か:
#   ThreadSanitizer はシャドウメモリを固定アドレスに置くため、共有ライブラリと
#   メインスレッドのスタックが 0x7e8000000000 以上に配置されている必要がある。
#   この環境の ASLR (Address Space Layout Randomization、アドレス空間配置の
#   ランダム化) はエントロピーが TSan の想定を超えており、条件を満たさない
#   配置になることが多い。LLVM 18.1 以降の TSan は ASLR を無効化して自身を
#   再実行することで回避するが、その際に発行する personality(ADDR_NO_RANDOMIZE)
#   を Docker の既定 seccomp プロファイルが EPERM で拒否するため機能しない。
#
# 生成物 (.devcontainer/seccomp-tsan.json) はリポジトリにコミットする。
# コンテナの起動時にネットワーク取得が走ると、オフラインで devcontainer を
# 起動できなくなるためである。このスクリプトは上流の更新を取り込み直すときに
# 実行する。
#
# 使い方:
#   bash .devcontainer/make-seccomp-profile.sh
#
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
output="${script_dir}/seccomp-tsan.json"

# moby (Docker) が配布する既定プロファイル。
# ファイルは vendor 配下にあり、リポジトリ直下の profiles/ ではない。
upstream_url="https://raw.githubusercontent.com/moby/moby/master/vendor/github.com/moby/profiles/seccomp/default.json"

tmpdir="$(mktemp -d)"
trap 'rm -rf "${tmpdir}"' EXIT
upstream="${tmpdir}/default.json"

echo "上流の既定プロファイルを取得します: ${upstream_url}"
curl -fsSL "${upstream_url}" -o "${upstream}"

python3 - "${upstream}" "${output}" <<'PY'
import json
import sys

upstream_path, output_path = sys.argv[1], sys.argv[2]

with open(upstream_path, encoding="utf-8") as f:
    profile = json.load(f)

# 既定プロファイルは defaultAction が SCMP_ACT_ERRNO (既定で拒否) である。
# 前提が変わっていたら、規則を 1 件足すという操作の意味が変わるので止める。
if profile.get("defaultAction") != "SCMP_ACT_ERRNO":
    sys.exit(
        f"上流の defaultAction が SCMP_ACT_ERRNO ではありません: "
        f"{profile.get('defaultAction')!r}"
    )

syscalls = profile["syscalls"]
before = len(syscalls)

# ADDR_NO_RANDOMIZE = 0x0040000
ADDR_NO_RANDOMIZE = 0x0040000

# 既に許可されていないことを確かめる。上流が許可を足したなら、この
# スクリプト自体が不要になっている。
for rule in syscalls:
    if "personality" not in rule.get("names", []):
        continue
    if rule.get("action") != "SCMP_ACT_ALLOW":
        continue
    for arg in rule.get("args") or []:
        if (
            arg.get("index") == 0
            and arg.get("op") == "SCMP_CMP_EQ"
            and arg.get("value") == ADDR_NO_RANDOMIZE
        ):
            sys.exit(
                "上流の既定プロファイルが既に personality(ADDR_NO_RANDOMIZE) を "
                "許可しています。このスクリプトは不要です。"
            )

syscalls.append(
    {
        "names": ["personality"],
        "action": "SCMP_ACT_ALLOW",
        "args": [
            {
                "index": 0,
                "value": ADDR_NO_RANDOMIZE,
                "op": "SCMP_CMP_EQ",
            }
        ],
    }
)

after = len(syscalls)
if after != before + 1:
    sys.exit(f"規則の追加数が 1 件ではありません: {before} -> {after}")

with open(output_path, "w", encoding="utf-8") as f:
    json.dump(profile, f, indent=2, ensure_ascii=False)
    f.write("\n")

print(f"生成しました: {output_path}")
print(f"  規則ブロック数: {before} -> {after}")
PY

echo
echo "devcontainer をリビルドすると反映されます。"
