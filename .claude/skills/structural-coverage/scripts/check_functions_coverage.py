#!/usr/bin/env python3
"""functions カバレッジゲート（DO-178C 条件1: 各関数が最低1回実行されること）。

`llvm-cov export --summary-only` の JSON から `summary.functions` を集計し、
一度も実行されていない関数があれば非ゼロ終了する（RC ゲートと同じ JSON を共有する）。

このゲートに例外リストは無い。到達不能なコードは、単体テストではなくこのゲート自体の
対象から個別に除外すべきものではないため。

使い方:
    check_functions_coverage.py <summary.json>
      exit 0 = 全関数が実行済み / exit 1 = 未実行の関数あり
"""

import json
import sys


def main():
    if len(sys.argv) != 2:
        sys.exit(f"usage: {sys.argv[0]} <summary.json>")

    with open(sys.argv[1], encoding="utf-8") as handle:
        data = json.load(handle)

    total_covered = 0
    total_count = 0
    uncovered = []
    for entry in data["data"][0]["files"]:
        functions = entry["summary"]["functions"]
        covered, count = functions["covered"], functions["count"]
        total_covered += covered
        total_count += count
        if covered != count:
            uncovered.append((entry["filename"], covered, count))

    print(f"Functions: {total_covered}/{total_count} covered")
    if total_covered != total_count:
        sys.stdout.flush()
        print(
            "error: not all functions in the measured sources were executed by the unit tests "
            "(DO-178C condition 1 violation):",
            file=sys.stderr,
        )
        for filename, covered, count in sorted(uncovered):
            print(f"  {filename}: {covered}/{count}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
