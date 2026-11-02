#!/usr/bin/env python3
"""C / C++ ソースの変更がコメントと空白だけであることを確かめる。

変更前（git の比較元）と変更後のファイルを clang の生トークン列で比べる。
種別 comment のトークンと空白だけのトークンを除いた並びが一致すれば、
コメントと空白だけの変更である。字句解析を clang に任せるため、文字列リテラル中の
`//` や raw string を取り違えない。生トークン列はプリプロセスを行わないため、
インクルードパスや定義を渡さずに動く。

終了コード: 0 = すべてコメントと空白だけの変更 / 1 = それ以外の変更がある / 2 = 実行できない
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile

SOURCE_EXTENSIONS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".ipp", ".inl"}
TOKEN = re.compile(r"^(\w+) '(.*?)'\t", re.MULTILINE | re.DOTALL)


def run(args, **kwargs):
    return subprocess.run(args, capture_output=True, text=True, check=False, **kwargs)


def changed_files(base):
    """比較元から変わった C / C++ ファイルと、その状態（M / A / D など）。"""
    result = run(["git", "diff", "--name-status", "--no-renames", base, "--"])
    if result.returncode != 0:
        sys.exit(f"error: git diff failed: {result.stderr.strip()}")
    files = []
    for line in result.stdout.splitlines():
        status, path = line.split("\t", 1)
        if os.path.splitext(path)[1] in SOURCE_EXTENSIONS:
            files.append((status, path))
    untracked = run(["git", "ls-files", "--others", "--exclude-standard"]).stdout.splitlines()
    files += [("A", path) for path in untracked if os.path.splitext(path)[1] in SOURCE_EXTENSIONS]
    return files


def tokens(compiler, path):
    """コメントと空白を除いた (種別, 綴り) の並び。"""
    language = "c" if path.endswith(".c") else "c++"
    result = run([compiler, "-x", language, "-fsyntax-only", "-Xclang", "-dump-raw-tokens", path])
    if result.returncode != 0 and not result.stderr:
        sys.exit(f"error: {compiler} failed on {path}")
    kept = []
    for match in TOKEN.finditer(result.stderr):
        kind, text = match.group(1), match.group(2)
        if kind == "comment" or (kind == "unknown" and text.strip() == ""):
            continue
        kept.append((kind, text))
    return kept


def base_tokens(compiler, base, path):
    content = run(["git", "show", f"{base}:{path}"])
    if content.returncode != 0:
        sys.exit(f"error: git show {base}:{path} failed: {content.stderr.strip()}")
    suffix = os.path.splitext(path)[1]
    with tempfile.NamedTemporaryFile("w", suffix=suffix, delete=False, encoding="utf-8") as handle:
        handle.write(content.stdout)
        temporary = handle.name
    try:
        return tokens(compiler, temporary)
    finally:
        os.unlink(temporary)


def first_difference(before, after):
    for index, (old, new) in enumerate(zip(before, after)):
        if old != new:
            return index, old, new
    index = min(len(before), len(after))
    old = before[index] if index < len(before) else None
    new = after[index] if index < len(after) else None
    return index, old, new


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--base", default="HEAD", help="比較元の git リビジョン（既定 HEAD）")
    parser.add_argument("paths", nargs="*", help="確かめるファイル（省略時は比較元から変わった C / C++ ファイルすべて）")
    options = parser.parse_args()
    compiler = os.environ.get("COMMENT_CHECK_CXX", "clang++-20")

    if run(["git", "rev-parse", "--verify", options.base]).returncode != 0:
        print(f"error: unknown revision {options.base}", file=sys.stderr)
        return 2
    if run([compiler, "--version"]).returncode != 0:
        print(f"error: {compiler} is not available (set COMMENT_CHECK_CXX)", file=sys.stderr)
        return 2

    targets = [("M", path) for path in options.paths] if options.paths else changed_files(options.base)
    violations = 0
    for status, path in targets:
        if status != "M":
            print(f"NG {path}: file was {'added' if status == 'A' else 'deleted'} (only comments may change)")
            violations += 1
            continue
        before = base_tokens(compiler, options.base, path)
        after = tokens(compiler, path)
        if before == after:
            print(f"OK {path}")
            continue
        index, old, new = first_difference(before, after)
        print(f"NG {path}: token {index} differs: before={old} after={new}")
        violations += 1

    print(f"checked {len(targets)} file(s), {violations} with non-comment changes")
    return 1 if violations else 0


if __name__ == "__main__":
    sys.exit(main())
