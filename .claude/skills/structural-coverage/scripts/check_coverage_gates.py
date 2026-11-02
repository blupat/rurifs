#!/usr/bin/env python3
"""構造カバレッジ3クライテリア（RC・BC・MC/DC）の集計・表示・合否判定。

`parse_coverage.py` が出力した `files.tsv`（BC・MC/DC の元データ）と
`llvm-cov export --summary-only` の JSON（RC の元データ）を突き合わせ、ファイルごとの
カバー状況をテーブルで出力したうえで、クライテリア別の例外リスト（下限値）と照合して
合否を判定する。

例外リストは `load_coverage_config.py` を import して直接取得する
（bash 側で連想配列を中間ファイルに直列化して渡す必要は無い）。

使い方:
    check_coverage_gates.py <files.tsv> <summary.json> <config.yaml>
      exit 0 = 3クライテリアすべて通過
      exit 1 = 未達あり（後続のゲート4・5は実行してよい）
      exit 2 = 入力が壊れており集計自体が成立しない（呼び出し元は後続ゲートを
               実行せずただちに終了すること。→ EXIT_FATAL のコメント参照）

出力の使い分け:
    stdout … 集計テーブル・TOTAL 行・例外適用の Note
    stderr … 各種エラーと未達ファイルの一覧

判定のルール:
    - `total == 0`（判定対象を持たないファイル）と `covered == total`（100%）は合格。
      100% 判定を整数比較で行うのは、パーセントへ変換した際の丸め誤差を避けるため。
    - 100% 未満のファイルは、パスの**末尾一致**で例外リストを引き、実測値が下限値以上なら
      Note に、下回るなら退行として失敗一覧に積む。
    - 例外リストに無ければ失敗一覧に積む。
"""

import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from load_coverage_config import load_config  # noqa: E402

# 集計テーブルの書式。Filename 列だけ左寄せで、以降は右寄せ。
ROW_FORMAT = "{0:<47} {1:>11} {2:>8} {3:>9} {4:>9} {5:>9} {6:>11} {7:>8}"
HEADER = ("Filename", "Region", "RC%", "Outcome", "BC%", "Composite", "Single", "MC/DC%")

# 「集計が成立しない」ことを呼び出し元へ伝える終了コード。
# 通常の未達（exit 1）と区別するのは、後続のゲート4・5を実行してよいかが違うため。
# 入力が壊れている状態で functions 数や計装漏れの照合結果を出しても意味がなく、
# むしろ `Functions: 0/0 covered` のような無害に見える行が出てエラーを埋もれさせる。
EXIT_FATAL = 2


def fatal(*lines):
    """集計を続行できないエラーを stderr へ出し、EXIT_FATAL で終了する。"""
    for line in lines:
        print(line, file=sys.stderr)
    sys.exit(EXIT_FATAL)


def percent_text(covered, total):
    """表示用のパーセント文字列。判定対象を持たないファイルは「-」。"""
    return f"{covered * 100.0 / total:.2f}%" if total > 0 else "-"


def percent_value(covered, total):
    """例外リストとの比較用のパーセント値。

    小数第2位までに丸めた値を比較対象にするのは、例外リストへ登録する下限値が
    表示された実測値（小数第2位まで）であり、内部の高精度値と比較すると
    「表示は下限と同じなのに失敗する」という直感に反する挙動になるため。
    丸めは表示用の `%.2f`（round-half-even）ではなく round-half-up で行う。
    """
    return int(covered * 10000.0 / total + 0.5) / 100 if total > 0 else 0


def relative_path(path, root):
    """絶対パスをプロジェクトルートからの相対パスに直す。

    走査対象ディレクトリ名に依存しないよう、正規表現ではなく前方一致の除去で行う
    （パスに含まれうる正規表現メタ文字が誤って解釈されるのを避けるため）。
    """
    return path[len(root):] if path.startswith(root) else path


def read_region_summaries(summary_path):
    """summary.json から パス -> (covered, count) を取り出す。"""
    with open(summary_path, encoding="utf-8") as handle:
        data = json.load(handle)
    return {
        entry["filename"]: (entry["summary"]["regions"]["covered"], entry["summary"]["regions"]["count"])
        for entry in data["data"][0]["files"]
    }


def read_parsed_files(files_tsv_path):
    """files.tsv から (パス, 先頭6値) のリストを読む（行順を保つ）。"""
    rows = []
    with open(files_tsv_path, encoding="utf-8") as handle:
        for line in handle:
            if not line.strip():
                continue
            columns = line.rstrip("\n").split("\t")
            rows.append((columns[0], [int(value) for value in columns[1:7]]))
    return rows


def find_floor(exceptions, display_path):
    """例外リストを末尾一致で引き、最初に一致した下限値を返す（無ければ None）。"""
    for source_path, floor in exceptions.items():
        if display_path.endswith(source_path):
            return floor
    return None


def judge(criterion, display_path, covered, total, exceptions, applied, failures):
    """1クライテリア分の合否を判定し、applied[] または failures[] に積む。"""
    if total == 0 or covered == total:
        return
    measured = percent_value(covered, total)
    floor = find_floor(exceptions, display_path)
    if floor is None:
        failures.append(
            f"  [{criterion:<5}] {display_path}: {measured:.2f}% ({covered}/{total} covered)"
        )
    elif measured >= floor:
        applied.append(f"  [{criterion:<5}] {display_path} ({measured:.2f}% >= {floor:.2f}%)")
    else:
        failures.append(
            f"  [{criterion:<5}] {display_path}: {measured:.2f}%"
            f" (regressed below accepted floor {floor:.2f}%)"
        )


def report_missing_in_show(rows, regions):
    """export には現れるのに show の解析結果に無いファイルを検出する。

    この状態は解析側が見出し行 `<絶対パス>:` を認識できなかったことを意味し、そのファイルは
    RC・BC・MC/DC のどのゲートにも掛からないまま合格扱いになる（＝カバレッジの過大評価）。
    逆方向（files.tsv にあって export に無い）は集計ループ側で個別に検出する。
    宣言のみのヘッダは show・export のどちらにも現れないため誤検知しない。
    """
    parsed = {path for path, _ in rows}
    missing = [path for path in regions if path not in parsed]
    if not missing:
        return
    fatal(
        "error: 以下のファイルは llvm-cov export には現れますが、show 出力の解析結果に"
        "含まれていません:",
        *(f"  {path}" for path in missing),
        "  parse_coverage.py が見出し行を認識できていません。extensions に",
        "  追加した拡張子が collect_source_files.sh から parse_coverage.py へ伝わっているか",
        "  (環境変数 STRUCTURAL_COVERAGE_RESOLVED_EXTENSIONS)、あるいは llvm-cov の出力書式が",
        "  変わっていないかを確認してください。",
    )


def main():
    if len(sys.argv) != 4:
        sys.exit(f"usage: {sys.argv[0]} <files.tsv> <summary.json> <config.yaml>")
    files_tsv_path, summary_path, config_path = sys.argv[1:4]

    rows = read_parsed_files(files_tsv_path)
    if not rows:
        fatal("error: 計測対象のファイルがカバレッジレポートに1件も含まれていません")

    regions = read_region_summaries(summary_path)
    report_missing_in_show(rows, regions)

    exceptions = load_config(config_path)["exceptions"]
    root = str(Path.cwd()) + "/"

    applied = []
    failures = []
    missing = False
    totals = dict.fromkeys(
        ("composite_covered", "composite_total", "single_covered", "single_total",
         "bc_covered", "bc_total", "region_covered", "region_total"),
        0,
    )

    print(ROW_FORMAT.format(*HEADER))

    for path, (comp_cov, comp_cnt, sng_cov, sng_cnt, bc_cov, bc_cnt) in rows:
        if path not in regions:
            print(f"error: {path} が llvm-cov export の出力に含まれていません", file=sys.stderr)
            missing = True
            continue
        reg_cov, reg_cnt = regions[path]
        display_path = relative_path(path, root)

        mcdc_cov = comp_cov + sng_cov
        mcdc_cnt = comp_cnt + sng_cnt

        totals["composite_covered"] += comp_cov
        totals["composite_total"] += comp_cnt
        totals["single_covered"] += sng_cov
        totals["single_total"] += sng_cnt
        totals["bc_covered"] += bc_cov
        totals["bc_total"] += bc_cnt
        totals["region_covered"] += reg_cov
        totals["region_total"] += reg_cnt

        print(
            ROW_FORMAT.format(
                display_path,
                f"{reg_cov}/{reg_cnt}",
                percent_text(reg_cov, reg_cnt),
                f"{bc_cov}/{bc_cnt}",
                percent_text(bc_cov, bc_cnt),
                f"{comp_cov}/{comp_cnt}",
                f"{sng_cov}/{sng_cnt}",
                percent_text(mcdc_cov, mcdc_cnt),
            )
        )

        judge("RC", display_path, reg_cov, reg_cnt, exceptions["rc"], applied, failures)
        judge("BC", display_path, bc_cov, bc_cnt, exceptions["bc"], applied, failures)
        judge("MC/DC", display_path, mcdc_cov, mcdc_cnt, exceptions["mcdc"], applied, failures)

    # export に無いファイルがあった時点で集計値は信用できないため、TOTAL を出さずに終える。
    if missing:
        sys.exit(1)

    total_mcdc_cov = totals["composite_covered"] + totals["single_covered"]
    total_mcdc_cnt = totals["composite_total"] + totals["single_total"]
    print(
        ROW_FORMAT.format(
            "TOTAL",
            f"{totals['region_covered']}/{totals['region_total']}",
            percent_text(totals["region_covered"], totals["region_total"]),
            f"{totals['bc_covered']}/{totals['bc_total']}",
            percent_text(totals["bc_covered"], totals["bc_total"]),
            f"{totals['composite_covered']}/{totals['composite_total']}",
            f"{totals['single_covered']}/{totals['single_total']}",
            percent_text(total_mcdc_cov, total_mcdc_cnt),
        )
    )
    print()

    if applied:
        print("Note: the following files are below 100% but within their documented accepted floor:")
        for line in applied:
            print(line)
        print()

    if failures:
        sys.stdout.flush()
        print("Structural coverage is below 100% for the following files:", file=sys.stderr)
        for line in failures:
            print(line, file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
