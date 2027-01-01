#!/usr/bin/env python3
"""テスト仕様書の行とテストコードの対応を検査するゲート。

テスト仕様書（親と全サブドキュメント）の表にある ID と、テストコードの
`TEST(...)` 直前行に書かれた ID を突き合わせ、次の 4 項目を検査する。

  1. すべてのテストマクロ（TEST / TEST_F / TEST_P / TYPED_TEST / TYPED_TEST_P）の
     直前行が、ID を 1 つだけ持つコメント行（`// TU-01-02` の形）である
  2. テストコードの ID がすべて仕様書の表に存在する
  3. 仕様書の表の ID がすべてテストコードに 1 件以上存在する
  4. 仕様書の表で同じ ID が 2 回以上定義されていない

ID として数えるのは 1 の形で書かれた行だけである。本文や区切りコメントに
現れる ID（範囲表記 `TU-47-03 〜 TU-47-09` など）は数えない。数えると、
テストに ID が付いていなくても 3 が通ってしまう。

使い方:
    check_test_traceability.py [--spec-glob GLOB] [--tests-dir DIR] [--id-pattern REGEX]
      exit 0 = 違反なし / exit 1 = 違反あり / exit 2 = 引数または入力の誤り
"""

import argparse
import glob
import os
import re
import sys
from collections import defaultdict

TEST_MACROS = ("TEST", "TEST_F", "TEST_P", "TYPED_TEST", "TYPED_TEST_P")
SOURCE_SUFFIXES = (".cpp", ".cc", ".cxx", ".hpp", ".h")


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument(
        "--spec-glob",
        default="docs/design/**/test-specification*.md",
        help="テスト仕様書のグロブ（親と全サブドキュメントを含める）",
    )
    parser.add_argument("--tests-dir", default="tests", help="テストコードのディレクトリ")
    parser.add_argument(
        "--id-pattern",
        default=r"(?:TU-\d+-\d+[a-z]?|TI-\d+|TE-\d+-\d+)",
        help="テスト ID の正規表現（キャプチャグループを含めない）。"
        "既定はテスト仕様書スキルの番号体系（TU-クラス-番号[枝番] / TI-番号 / TE-ファイル-番号）",
    )
    return parser.parse_args()


def collect_spec_ids(spec_glob, id_regex):
    """表の行 `| <ID> |` から ID を集める。戻り値は ID -> [(file, line)]。"""
    row_regex = re.compile(r"^\|\s*(" + id_regex + r")\s*\|")
    found = defaultdict(list)
    files = sorted(glob.glob(spec_glob, recursive=True))
    for path in files:
        with open(path, encoding="utf-8") as handle:
            for number, line in enumerate(handle, start=1):
                match = row_regex.match(line)
                if match:
                    found[match.group(1)].append((path, number))
    return files, found


def iter_source_files(tests_dir):
    for root, _dirs, names in os.walk(tests_dir):
        for name in sorted(names):
            if name.endswith(SOURCE_SUFFIXES):
                yield os.path.join(root, name)


def collect_code_ids(tests_dir, id_regex):
    """テストマクロ直前行の ID を集める。

    戻り値: (ID -> [(file, line)], 直前行が ID 行でないテストの [(file, line, 直前行)])
    """
    macro_regex = re.compile(r"^\s*(?:" + "|".join(TEST_MACROS) + r")\s*\(")
    id_line_regex = re.compile(r"^\s*//\s*(" + id_regex + r")\s*$")
    found = defaultdict(list)
    missing = []
    for path in iter_source_files(tests_dir):
        with open(path, encoding="utf-8") as handle:
            lines = handle.read().split("\n")
        for index, line in enumerate(lines):
            if not macro_regex.match(line):
                continue
            previous = lines[index - 1] if index > 0 else ""
            match = id_line_regex.match(previous)
            if match:
                found[match.group(1)].append((path, index + 1))
            else:
                missing.append((path, index + 1, previous.strip()))
    return found, missing


def fail_usage(message):
    print(f"error: {message}", file=sys.stderr)
    sys.exit(2)


def report(title, items):
    sys.stdout.flush()
    print(f"error: {title} ({len(items)} 件):", file=sys.stderr)
    for item in items:
        print(f"  {item}", file=sys.stderr)


def main():
    args = parse_args()
    try:
        re.compile(args.id_pattern)
    except re.error as error:
        fail_usage(f"--id-pattern が正規表現として不正です: {error}")
    if not os.path.isdir(args.tests_dir):
        fail_usage(f"--tests-dir が見つかりません: {args.tests_dir}")

    spec_files, spec_ids = collect_spec_ids(args.spec_glob, args.id_pattern)
    if not spec_files:
        fail_usage(f"--spec-glob に一致するファイルがありません: {args.spec_glob}")

    code_ids, missing_id_line = collect_code_ids(args.tests_dir, args.id_pattern)

    test_count = sum(len(v) for v in code_ids.values()) + len(missing_id_line)
    print(f"仕様書: {len(spec_files)} ファイル、ID {len(spec_ids)} 件")
    print(f"テストコード: テスト {test_count} 件、ID 行あり {test_count - len(missing_id_line)} 件、"
          f"ID {len(code_ids)} 種")

    failed = False

    if missing_id_line:
        failed = True
        report(
            "直前行に ID コメント（`// TU-01-02` の形。ID は 1 つ）が無いテスト",
            [f"{path}:{line}  直前行: {previous!r}" for path, line, previous in missing_id_line],
        )

    unknown = sorted(set(code_ids) - set(spec_ids))
    if unknown:
        failed = True
        report(
            "テストコードにあって仕様書の表に無い ID",
            [f"{test_id}  {path}:{line}" for test_id in unknown for path, line in code_ids[test_id]],
        )

    unimplemented = sorted(set(spec_ids) - set(code_ids))
    if unimplemented:
        failed = True
        report(
            "仕様書の表にあってテストコードに無い ID（未実装、または ID 行の書き漏れ）",
            [f"{test_id}  {path}:{line}" for test_id in unimplemented for path, line in spec_ids[test_id]],
        )

    duplicated = sorted(test_id for test_id, places in spec_ids.items() if len(places) > 1)
    if duplicated:
        failed = True
        report(
            "仕様書の表で 2 回以上定義されている ID",
            [f"{test_id}  " + ", ".join(f"{p}:{n}" for p, n in spec_ids[test_id]) for test_id in duplicated],
        )

    if failed:
        sys.exit(1)
    print("OK: 仕様書の行とテストコードの対応に違反はありません")


if __name__ == "__main__":
    main()
