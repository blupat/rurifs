#!/usr/bin/env python3
"""PR で公開リポジトリに入る内容に、公開してはならないものが含まれていないかを検査する。

検査する範囲は PR の統合方法で決まる。
- squash: head のツリーと、squash commit のメッセージになる PR のタイトル・説明
- merge: 上に加えて base..head の各コミット（メッセージ・作者・コミッター・差分）。
  base を省くと head から辿れるすべてのコミット

終了コード: 0 = 違反なし、1 = 違反あり、2 = 検査を実行できなかった
"""

from __future__ import annotations

import argparse
import fnmatch
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from dataclasses import dataclass
from pathlib import Path

ALLOWED_WORK_RECORDS = {".steering/.gitkeep", "ideas/initial-requirements.md"}
DESIGN_DOC_DIRS = ("docs/prd/", "docs/plan/", "docs/design/")
ALLOWLIST_PATH = ".github/publication-check-allow.txt"

# `unversioned/` の直後にパスの文字が続くものだけを、配下のファイルへの参照とみなす。
# ディレクトリそのものへの言及（`unversioned/` の後に記号・空白・行末が続く）は規則に反しない。
UNVERSIONED_REF = re.compile(r"unversioned/[A-Za-z0-9._{-]")
EMAIL = re.compile(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}")
HOME_PATH = re.compile(r"(?:/home|/Users)/[A-Za-z0-9_][A-Za-z0-9._-]*/")

# Git がバイナリと判定するのと同じ基準（先頭 8000 バイトに NUL を含む）を使う。
BINARY_SNIFF_BYTES = 8000


@dataclass
class Violation:
    check: str
    location: str
    message: str
    path: str | None = None
    line: int | None = None


class Checker:
    def __init__(self, allowlist: list[tuple[str, str]]) -> None:
        self.allowlist = allowlist
        self.allowed_emails = [
            re.compile(re.escape(value).replace(r"\*", "[A-Za-z0-9._+-]+"), re.IGNORECASE)
            for key, value in allowlist if key == "email"
        ]
        self.allowed_homes = {f"/home/{value}/" for key, value in allowlist if key == "home-user"}
        self.violations: list[Violation] = []

    def add(self, v: Violation) -> None:
        if v.path is not None:
            for check, pattern in self.allowlist:
                if check == v.check and fnmatch.fnmatchcase(v.path, pattern):
                    return
        self.violations.append(v)

    def is_allowed_email(self, email: str) -> bool:
        return any(pattern.fullmatch(email) for pattern in self.allowed_emails)


def git(*args: str, binary: bool = False) -> str | bytes:
    out = subprocess.run(["git", *args], check=True, capture_output=True)
    return out.stdout if binary else out.stdout.decode("utf-8", errors="replace")


def load_allowlist(tree_dir: Path) -> list[tuple[str, str]]:
    path = tree_dir / ALLOWLIST_PATH
    if not path.is_file():
        return []
    entries = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if line:
            check, pattern = line.split(maxsplit=1)
            entries.append((check, pattern))
    return entries


def export_tree(rev: str, dest: Path) -> list[str]:
    archive = dest.parent / "tree.tar"
    archive.write_bytes(git("archive", "--format=tar", rev, binary=True))
    with tarfile.open(archive) as tar:
        tar.extractall(dest, filter="data")
    archive.unlink()
    return [p for p in git("ls-tree", "-r", "-z", "--name-only", rev).split("\0") if p]


def scan_text(checker: Checker, text: str, location: str, path: str | None) -> None:
    for lineno, line in enumerate(text.splitlines(), start=1):
        loc = f"{location}:{lineno}" if path is None else location
        for m in EMAIL.finditer(line):
            if not checker.is_allowed_email(m.group(0)):
                checker.add(Violation("personal-info", loc, f"メールアドレス `{m.group(0)}` を含む", path, lineno))
        for m in HOME_PATH.finditer(line):
            if m.group(0) not in checker.allowed_homes:
                checker.add(Violation("personal-info", loc, f"ホームディレクトリの絶対パス `{m.group(0)}` を含む", path, lineno))
        if path is not None and path.startswith(DESIGN_DOC_DIRS) and UNVERSIONED_REF.search(line):
            checker.add(Violation("unversioned", loc, "unversioned/ 配下へのパス・リンクを含む", path, lineno))


def check_tree(checker: Checker, tree_dir: Path, files: list[str]) -> None:
    for path in files:
        top = path.split("/", 1)[0]
        if top in (".steering", "ideas") and path not in ALLOWED_WORK_RECORDS:
            checker.add(Violation("work-record", path, "作業記録が残っている（.steering/ には .gitkeep、ideas/ には initial-requirements.md だけを残す）", path))
            continue
        if top == "unversioned":
            checker.add(Violation("unversioned", path, "unversioned/ 配下のファイルを追跡している", path))
            continue
        full = tree_dir / path
        if full.is_symlink() or not full.is_file():
            continue
        data = full.read_bytes()
        if not data:
            continue
        if b"\0" in data[:BINARY_SNIFF_BYTES]:
            checker.add(Violation("binary", path, "バイナリファイルを含む", path))
            continue
        scan_text(checker, data.decode("utf-8", errors="replace"), path, path)


def check_commits(checker: Checker, commit_range: str) -> None:
    for sha in git("rev-list", commit_range).split():
        author, committer, message = git("show", "-s", "--format=%ae%x00%ce%x00%B", sha).split("\0", 2)
        short = sha[:12]
        for role, email in (("作者", author), ("コミッター", committer)):
            if not checker.is_allowed_email(email.strip()):
                checker.add(Violation("personal-info", f"commit {short}", f"{role}のメールアドレス `{email.strip()}` が公開用（noreply）ではない"))
        scan_text(checker, message, f"commit {short} のメッセージ", None)


def run_gitleaks(gitleaks: str, args: list[str], strip_prefix: str | None, location_label: str) -> list[Violation]:
    with tempfile.NamedTemporaryFile(suffix=".json", delete=False) as report:
        report_path = report.name
    try:
        result = subprocess.run(
            [gitleaks, *args, "--no-banner", "--redact", "--log-level", "error",
             "--report-format", "json", "--report-path", report_path],
            capture_output=True, text=True,
        )
        if result.returncode not in (0, 1):
            sys.stderr.write(result.stderr)
            raise RuntimeError(f"gitleaks が失敗した（終了コード {result.returncode}）")
        findings = json.loads(Path(report_path).read_text() or "[]")
    finally:
        os.unlink(report_path)
    out = []
    for f in findings:
        path = f.get("File") or None
        if path and strip_prefix and path.startswith(strip_prefix):
            path = path[len(strip_prefix):]
        commit = (f.get("Commit") or "")[:12]
        where = f"commit {commit} の {path}" if commit else (path or location_label)
        out.append(Violation("secret", where, f"秘密情報の可能性（gitleaks: {f.get('RuleID')}）", path, f.get("StartLine")))
    return out


def report(violations: list[Violation]) -> None:
    in_actions = os.environ.get("GITHUB_ACTIONS") == "true"
    for v in violations:
        text = f"[{v.check}] {v.message}"
        if in_actions:
            props = []
            if v.path:
                props.append(f"file={v.path}")
                if v.line:
                    props.append(f"line={v.line}")
            prefix = "::error " + ",".join(props) if props else "::error"
            print(f"{prefix}::{v.location}: {text}")
        else:
            where = f"{v.location}:{v.line}" if v.path and v.line else v.location
            print(f"{where}: {text}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", help="統合先のリビジョン（例: origin/develop）。merge で省くと head の全履歴を検査する")
    parser.add_argument("--head", default="HEAD", help="統合するリビジョン（既定: HEAD）")
    parser.add_argument("--mode", required=True, choices=("squash", "merge"),
                        help="squash: integrate/* → develop、merge: develop → main")
    parser.add_argument("--gitleaks", default=os.environ.get("GITLEAKS", "gitleaks"), help="gitleaks の実行ファイル")
    args = parser.parse_args()

    if shutil.which(args.gitleaks) is None:
        print(f"gitleaks が見つからない: {args.gitleaks}", file=sys.stderr)
        return 2

    # PR のタイトルと説明は環境変数で受け取る。ローカルで PR を作る前に実行するときは空でよい。
    pr_text = "\n".join(s for s in (os.environ.get("PR_TITLE", ""), os.environ.get("PR_BODY", "")) if s)

    try:
        head = git("rev-parse", "--verify", f"{args.head}^{{commit}}").strip()
        if args.base is None and args.mode == "squash":
            parser.error("--mode squash には --base が要る")
        base = git("rev-parse", "--verify", f"{args.base}^{{commit}}").strip() if args.base else None
        commit_range = f"{base}..{head}" if base else head
        with tempfile.TemporaryDirectory() as work:
            work_dir = Path(work)
            tree_dir = work_dir / "tree"
            tree_dir.mkdir()
            files = export_tree(head, tree_dir)
            checker = Checker(load_allowlist(tree_dir))

            check_tree(checker, tree_dir, files)
            for v in run_gitleaks(args.gitleaks, ["dir", str(tree_dir)], f"{tree_dir}/", "ツリー"):
                checker.add(v)

            if pr_text:
                scan_text(checker, pr_text, "PR のタイトル・説明", None)
                pr_dir = work_dir / "pr"
                pr_dir.mkdir()
                (pr_dir / "pr.txt").write_text(pr_text, encoding="utf-8")
                for v in run_gitleaks(args.gitleaks, ["dir", str(pr_dir)], None, "PR のタイトル・説明"):
                    v.path = None
                    v.location = "PR のタイトル・説明"
                    checker.add(v)

            if args.mode == "merge":
                check_commits(checker, commit_range)
                config = ["--config", str(tree_dir / ".gitleaks.toml")] if (tree_dir / ".gitleaks.toml").is_file() else []
                for v in run_gitleaks(args.gitleaks, ["git", *config, f"--log-opts={commit_range}", "."], None, "コミット"):
                    checker.add(v)
    except (subprocess.CalledProcessError, RuntimeError, ValueError) as e:
        detail = e.stderr.decode(errors="replace") if isinstance(e, subprocess.CalledProcessError) and e.stderr else str(e)
        print(f"検査を実行できなかった: {detail}", file=sys.stderr)
        return 2

    report(checker.violations)
    if checker.violations:
        print(f"{len(checker.violations)} 件の違反がある", file=sys.stderr)
        return 1
    print("違反なし")
    return 0


if __name__ == "__main__":
    sys.exit(main())
