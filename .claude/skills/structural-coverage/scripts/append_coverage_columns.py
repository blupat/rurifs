#!/usr/bin/env python3
"""llvm-cov が生成した index.html のサマリ表を、構造カバレッジ3クライテリアの列に組み替える。

llvm-cov のHTMLインデックスは Function / Line / Region / Branch の4列を出すが、
本プロジェクトのクライテリアは RC(リージョン網羅)・BC(分岐網羅)・MC/DC の3つであり、
Line Coverage と Branch Coverage はいずれのクライテリアにも対応しない。llvm-cov の
Branch Coverage が BC(分岐網羅)に見えるのは紛らわしいが、複合判定文では個々の条件
(leaf)単位で数えられており、判定文全体のアウトカムを単位とする BC とは粒度が違う。
そこでこの2列を削除し、`llvm-cov show --show-branches=count --show-mcdc` のテキスト
出力から算出した BC Coverage・MC/DC Coverage の2列を追加する。

    変更前: Filename | Function | Line | Region | Branch
    変更後: Filename | Function | Region | BC | MC/DC

Region Coverage はそのまま RC(リージョン網羅)の指標として使う。

計測対象は標準入力の show 出力に含まれるソース(collect_source_files.sh が列挙した
計測対象ディレクトリ配下)のみ。それ以外のファイル(LLVM/Clang のヘッダなど)は
BC・MC/DC とも「-」を表示して未計測であることを示す。

使い方:
    llvm-cov-20 show ... --show-branches=count --show-mcdc <srcファイル...> \
      | append_coverage_columns.py <index.html> [計測対象が1件のときのファイルパス]

解析処理は parse_coverage.py を import して共有する(check_structural_coverage.sh と
同一の実装)。省略可能な第2引数は、llvm-cov show が見出し行を省略する「計測対象が
1ファイルだけ」のケースで解析結果が空になるのを防ぐためのフォールバック
(詳細は parse_coverage.parse_show の docstring を参照)。
"""

import html
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from parse_coverage import parse_show  # noqa: E402

# llvm-cov が出力するサマリ表の列。追記前に削除する2列の位置。
COLUMN_LINE = 2
COLUMN_BRANCH = 4
BASE_COLUMN_COUNT = 5


def coverage_totals(stream, single_file_fallback=None):
    """パス -> ((MC/DC covered, total), (BC covered, total)) を返す。"""
    result = {}
    for path, entry in parse_show(stream, single_file_fallback).items():
        result[path] = (
            (
                entry["composite_covered"] + entry["single_covered"],
                entry["composite_total"] + entry["single_total"],
            ),
            (entry["bc_covered"], entry["bc_total"]),
        )
    return result


# --- index.html の書き換え --------------------------------------------------
RE_ROW = re.compile(r"<tr[^>]*>.*?</tr>", re.DOTALL)
RE_CELL = re.compile(r"<td\b.*?</td>", re.DOTALL)
RE_HREF = re.compile(r"<a href='coverage/(.*?)\.html'")

NOT_MEASURED = "<td class='column-entry-gray'><pre>-</pre></td>"


def cell(covered, total):
    if total == 0:
        return "<td class='column-entry-gray'><pre>- (0/0)</pre></td>"
    percentage = covered / total * 100
    # llvm-cov 本体と同じ配色基準(100% で緑, 80%以上で黄, それ未満で赤)
    if percentage >= 100.0:
        color = "green"
    elif percentage >= 80.0:
        color = "yellow"
    else:
        color = "red"
    return (
        f"<td class='column-entry-{color}'><pre>"
        f"{percentage:>7.2f}% ({covered}/{total})</pre></td>"
    )


def split_row(text):
    """行を (開始タグ, セルのリスト, 終了タグ) に分解する。"""
    cells = list(RE_CELL.finditer(text))
    if len(cells) != BASE_COLUMN_COUNT:
        sys.exit(
            f"error: サマリ表の列数が想定と異なります(期待 {BASE_COLUMN_COUNT} 列, "
            f"実際 {len(cells)} 列)。llvm-cov の出力書式が変わった可能性があります。"
        )
    return text[: cells[0].start()], [c.group(0) for c in cells], text[cells[-1].end() :]


def rebuild_row(text, extra_cells):
    """Line/Branch の列を削除し、末尾に extra_cells を足した行を返す。"""
    prefix, cells, suffix = split_row(text)
    kept = [c for i, c in enumerate(cells) if i not in (COLUMN_LINE, COLUMN_BRANCH)]
    return prefix + "".join(kept) + "".join(extra_cells) + suffix


def rewrite(document, coverage):
    end = document.index("</table>")  # 先頭のテーブル(ファイル一覧)のみ対象
    table, rest = document[:end], document[end:]

    totals = {"mcdc": [0, 0], "bc": [0, 0]}
    rows = []

    for row in RE_ROW.finditer(table):
        text = row.group(0)
        if "column-entry-bold" in text:  # ヘッダ行
            new_row = rebuild_row(
                text,
                [
                    "<td class='column-entry-bold'>BC Coverage</td>",
                    "<td class='column-entry-bold'>MC/DC Coverage</td>",
                ],
            )
        elif "<pre>Totals</pre>" in text:  # 合計行。値は全行を数えたあとで埋める
            new_row = rebuild_row(text, ["\0BC\0", "\0MCDC\0"])
        else:
            href = RE_HREF.search(text)
            path = "/" + html.unescape(href.group(1)) if href else None
            if path in coverage:
                (mcdc_cov, mcdc_total), (bc_cov, bc_total) = coverage[path]
                totals["mcdc"][0] += mcdc_cov
                totals["mcdc"][1] += mcdc_total
                totals["bc"][0] += bc_cov
                totals["bc"][1] += bc_total
                new_row = rebuild_row(text, [cell(bc_cov, bc_total), cell(mcdc_cov, mcdc_total)])
            else:
                new_row = rebuild_row(text, [NOT_MEASURED, NOT_MEASURED])
        rows.append((row.span(), new_row))

    for (start, stop), new_row in reversed(rows):
        new_row = new_row.replace("\0BC\0", cell(*totals["bc"]))
        new_row = new_row.replace("\0MCDC\0", cell(*totals["mcdc"]))
        table = table[:start] + new_row + table[stop:]

    note = (
        "<p>Region Coverage は RC(リージョン網羅)の指標です。"
        "BC Coverage は分岐網羅で、判定文が取りうるアウトカム(判定式全体の "
        "True / False)を単位に数えます。複合判定文のアウトカムは "
        "Executed MC/DC Test Vectors の Result 列から求めており、llvm-cov が出す"
        "ネイティブの Branch Coverage(条件単位)とは別物です。"
        "MC/DC Coverage は複合判定文の独立性ペアと単一条件判定文の True/False 両踏みを"
        "合算した値です。BC・MC/DC の計測対象外のファイルは「-」と表示されます。</p>"
    )
    return table + rest.replace("</table></div>", "</table>" + note + "</div>", 1)


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(
            f"usage: {sys.argv[0]} <index.html> [計測対象が1件のときのファイルパス]"
            "  (llvm-cov show の出力を標準入力から読む)"
        )
    index_path = sys.argv[1]
    single_file_fallback = sys.argv[2] if len(sys.argv) == 3 else None

    # 二重適用の判定を標準入力の解析より先に行う(解析側のエラーに紛れさせないため)。
    with open(index_path, encoding="utf-8") as handle:
        document = handle.read()
    if "BC Coverage</td>" in document:
        sys.exit(f"error: {index_path} には既に構造カバレッジの列が追記されています。")

    coverage = coverage_totals(sys.stdin, single_file_fallback)

    with open(index_path, "w", encoding="utf-8") as handle:
        handle.write(rewrite(document, coverage))

    measured = sum(1 for value in coverage.values() if value[0][1] > 0)
    print(f"OK: BC / MC/DC の列を追記し、Line / Branch の列を削除しました ({measured} ファイル計測)")


if __name__ == "__main__":
    main()
