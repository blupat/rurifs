#!/usr/bin/env python3
"""llvm-cov show の出力を解析する共有モジュール。

`check_structural_coverage.sh`（合否判定）と `append_coverage_columns.py`（HTMLレポート列）の
両方から使われる、BC（分岐網羅）カバレッジと MC/DC カバレッジの唯一の解析実装。
判定文を「複合（条件が2個以上。`MC/DC Decision Region` として報告される）」と
「単一（`Branch` エントリのうち、複合判定文の条件位置と座標が一致しないもの）」に
分離して返す。

複合側だけを MC/DC 列、単一側だけを Branch 列で判定する。両方をまとめて合算すると、
複合判定文の条件が MC/DC と Branch の双方に数えられ、二重計上になる。

MC/DC と BC では同じ判定文を別の単位で数える。MC/DC は「独立性ペアが取れたか」を
問うのに対し、BC は「判定文全体が True と False の両方を取ったか」を問う。
そのため BC は判定文ではなくアウトカム（判定式全体の True / False の2通り）を
単位として集計する（詳細は parse_show の docstring を参照）。

CLI として実行した場合は標準入力から `llvm-cov show --show-branches=count
--show-mcdc` の出力を読み、ファイルごとの TSV
(path\tcomposite_covered\tcomposite_total\tsingle_covered\tsingle_total
\tbc_covered\tbc_total\tdistinct_decisions\tdistinct_conditions)
を標準出力に書く。末尾2列は計装漏れ検知ゲート専用で、実体化による座標の重複を
畳んだ数（詳細は parse_show の docstring を参照）。

使い方:
    llvm-cov-20 show ... --show-branches=count --show-mcdc <srcファイル...> \
      | parse_coverage.py [計測対象が1件のときのファイルパス]

省略可能な引数は見出し行の補完に使う（詳細は parse_show の docstring を参照）。
"""

import os
import re
import sys

# 見出し行 `<絶対パス>:` の判別に使う拡張子。collect_source_files.sh が収集した
# ファイルと同じ集合でなければならない（収集されたのに解析されない拡張子があると、
# そのファイルは files.tsv に現れず RC・BC・MC/DC のどのゲートにも掛からない＝
# カバレッジを過大評価する）。そのため実行時は collect_source_files.sh が解決した
# リストを環境変数で受け取り、単体実行時のみ既定値にフォールバックする。
DEFAULT_EXTENSIONS = ("c", "cc", "cpp", "cxx", "h", "hpp", "hxx")
_EXTENSIONS = os.environ.get("STRUCTURAL_COVERAGE_RESOLVED_EXTENSIONS", "").split() or list(
    DEFAULT_EXTENSIONS
)
RE_FILE = re.compile(r"^(/.*\.(?:" + "|".join(re.escape(e) for e in _EXTENSIONS) + r")):$")
RE_BRANCH = re.compile(r"^\s*\|\s*Branch \((\d+):(\d+)\): \[(.+?), (.+?)\]\s*$")
# ヘッダ内の関数が複数の翻訳単位で実体化されると(C の `static inline`、
# C++ のテンプレートなど)、llvm-cov はマージ済みの本体ビューに続けて実体化ごとの
# サブビューを `  |  |---> ...` のように `|` を1段深くして出力する。
# サブビューは本体ビューの再掲であり、拾うと判定文を二重計上してしまうため、
# `|` が1段だけの行に限定して本体ビューのみを読む(他の正規表現は `\|\s*` の形で
# 既に1段限定になっている)。
RE_DECISION = re.compile(r"^\s*\|---> MC/DC Decision Region \((\d+):(\d+)\)")
RE_CONDITION = re.compile(r"^\s*\|\s*Condition C(\d+) --> \((\d+):(\d+)\)\s*$")
RE_PAIR = re.compile(r"^\s*\|\s*C(\d+)-Pair: (covered|not covered)")
# `Executed MC/DC Test Vectors:` の1行 (例: `  |  1 { T,  F  = F      }`)。
# 末尾の `= T` / `= F` が判定文全体のアウトカムで、BC はこの列だけを使う。
# 見出し行 (`|     C1, C2    Result`) と未実行時の `|     None.` は `{` を
# 持たないためマッチしない。
RE_TEST_VECTOR = re.compile(r"^\s*\|\s*\d+\s*\{.*=\s*([TF])\s*\}\s*$")


def _with_synthetic_header(stream, fallback):
    """見出し行が1行も無い出力に、合成した見出し行を補って返す。

    `llvm-cov show` はレポート対象が2ファイル以上のときだけ `<絶対パス>:` の見出し行を
    出力し、1ファイルしか該当しない場合は見出しを省く。このモジュールは見出しで
    ファイルを識別するため、そのままだと解析結果が空になってしまう。

    見出しが1行も無いかどうかは入力を最後まで見ないと判断できないため、この関数だけは
    ストリームを一度リストに展開する。
    """
    lines = list(stream)
    if not lines or any(RE_FILE.match(line) for line in lines):
        return lines
    return [f"{fallback}:\n"] + lines


def parse_show(stream, single_file_fallback=None):
    """ファイルごとの集計結果を dict で返す。

    `single_file_fallback` には、計測対象が1ファイルだけのときにそのファイルの絶対パスを
    渡す。`llvm-cov show` が見出し行を省略した場合の補完に使う（呼び出し元は
    `collect_source_files.sh` が列挙した計測対象が1件のときだけ渡す）。

    各値の意味:
      composite_covered / composite_total
        複合判定文の独立性ペアのカバー数／総数（MC/DC の分子・分母の複合側）。
      single_covered / single_total
        単一条件判定文のカバー数／総数（MC/DC の分子・分母の単一側）。
        True/False の両方を踏んだ判定文だけを covered として数える。
      bc_covered / bc_total
        BC（分岐網羅）の実行済みアウトカム数／到達可能なアウトカム数。
        複合判定文は `Executed MC/DC Test Vectors` の `Result` 列に現れた
        相異なる値の数（0〜2）を分子、2 を分母とする。単一条件判定文は
        非 Folded 側のうち実行回数が非ゼロの数を分子、非 Folded 側の数
        （1 または 2）を分母とする。

    BC で独立性ペア（`Cn-Pair`）を使わないのは、それが「他の条件を固定したまま
    単独で判定結果を変えられるか」という MC/DC 固有の問いであり、「判定文全体が
    True と False の両方を取ったか」という分岐網羅の問いとは別物だからである。
    実際 `(a > 0 && b > 0) || (c > 0 && d > 0)` は、全ペアが not covered のまま
    `Result` 列に `T` と `F` の両方を出しうる（AND と OR が混在する判定文で起きる）。

    単一条件側は「Branch エントリの開始位置が MC/DC 条件の位置集合に
    含まれないもの」で抽出する。この1つの規則で、複合判定文の葉の除外と、
    一部の複合判定文に付随する「判定式全体を覆う BranchRegion」の除去が
    同時に達成される。
    """
    if single_file_fallback is not None:
        stream = _with_synthetic_header(stream, single_file_fallback)

    files = {}
    current = None
    n_conditions = 0
    n_pairs = 0

    for line in stream:
        matched = RE_FILE.match(line)
        if matched:
            current = matched.group(1)
            files.setdefault(
                current,
                {
                    "branches": {},
                    "conditions": set(),
                    "decisions": [],
                    "decision_outcomes": [],
                    "decision_locations": set(),
                },
            )
            continue
        if current is None:
            continue

        matched = RE_BRANCH.match(line)
        if matched:
            location = (int(matched.group(1)), int(matched.group(2)))
            entry = (matched.group(3).strip(), matched.group(4).strip())
            files[current]["branches"].setdefault(location, []).append(entry)
            continue

        # 複合判定文の開始。以降に現れるテストベクタと Cn-Pair はこの判定文に属する。
        matched = RE_DECISION.match(line)
        if matched:
            files[current]["decisions"].append([])
            files[current]["decision_outcomes"].append(set())
            # テンプレートが複数回実体化されると、同一座標の判定文が実体化の数だけ
            # 本体ビューに並ぶ。カバー判定は実体化ごと(＝生成される機械語ごと)に
            # 行うが、ソース上の演算子数と突き合わせる計装漏れ検知には座標の
            # 重複を除いた数が要るため、両方を保持する。
            files[current]["decision_locations"].add(
                (int(matched.group(1)), int(matched.group(2)))
            )
            continue

        matched = RE_CONDITION.match(line)
        if matched:
            n_conditions += 1
            files[current]["conditions"].add((int(matched.group(2)), int(matched.group(3))))
            continue

        matched = RE_TEST_VECTOR.match(line)
        if matched:
            if not files[current]["decision_outcomes"]:
                sys.exit(
                    "error: テストベクタ行が MC/DC Decision Region 行より先に現れました。\n"
                    "  llvm-cov の出力書式が変わった可能性があります。"
                )
            files[current]["decision_outcomes"][-1].add(matched.group(1))
            continue

        matched = RE_PAIR.match(line)
        if matched:
            n_pairs += 1
            if not files[current]["decisions"]:
                sys.exit(
                    "error: Cn-Pair 行が MC/DC Decision Region 行より先に現れました。\n"
                    "  llvm-cov の出力書式が変わった可能性があります。"
                )
            files[current]["decisions"][-1].append(matched.group(2) == "covered")

    # 健全性チェック: 出力書式の変更を静かに通さない。
    # 「条件が0件」はここでは異常としない。`&&`/`||` を一切使わないプロジェクトが
    # 正当に該当するためで、--show-mcdc の付け忘れ(条件が消える)は呼び出し側の
    # 計装漏れ検知ゲートが「ソース上の演算子数 > 0 なのに条件数が0」として捕まえる。
    if n_conditions != n_pairs:
        sys.exit(
            f"error: 条件の数({n_conditions})とペア判定の数({n_pairs})が一致しません。\n"
            "  llvm-cov の出力書式が変わった可能性があります。"
        )

    result = {}
    for path, data in files.items():
        for decision in data["decisions"]:
            if not decision:
                sys.exit(
                    f"error: {path} に Cn-Pair を1つも持たない MC/DC Decision Region が"
                    "あります。\n  llvm-cov の出力書式が変わった可能性があります。"
                )
        composite_total = sum(len(d) for d in data["decisions"])
        composite_covered = sum(sum(d) for d in data["decisions"])
        single_total = 0
        single_covered = 0
        # 単一条件判定文の BC。判定文単位ではなくアウトカム単位で数えるため、
        # MC/DC 側 (single_*) とは分子・分母がともに異なる。
        bc_single_total = 0
        bc_single_covered = 0
        for location, entries in data["branches"].items():
            if location in data["conditions"]:
                continue  # MC/DC 条件の葉 / 判定式全体の重複
            for true_side, false_side in entries:
                # 定数畳み込みされた側(Folded)は分母から除外する。
                # export の JSON には現れず、show の出力にしか無い情報。
                sides = [s for s in (true_side, false_side) if not s.startswith("Folded")]
                if not sides:
                    continue  # 両側 folded
                executed = [s for s in sides if s.split(":", 1)[1].strip() != "0"]
                single_total += 1
                if len(executed) == len(sides):
                    single_covered += 1
                bc_single_total += len(sides)
                bc_single_covered += len(executed)
        result[path] = {
            "composite_covered": composite_covered,
            "composite_total": composite_total,
            "single_covered": single_covered,
            "single_total": single_total,
            # 複合判定文のアウトカムは Result 列に現れた相異なる値の数(0〜2)。
            # 1度も実行されていない判定文はベクタ行が無く 0 になる。分母は常に 2。
            "bc_covered": sum(len(o) for o in data["decision_outcomes"]) + bc_single_covered,
            "bc_total": 2 * len(data["decision_outcomes"]) + bc_single_total,
            # 計装漏れ検知ゲート専用。ソース上の `&&`/`||` の字面の数と比較するため、
            # 実体化による重複を座標で畳んだ数を使う。
            "distinct_decisions": len(data["decision_locations"]),
            "distinct_conditions": len(data["conditions"]),
        }
    return result


def main():
    if len(sys.argv) > 2:
        sys.exit(f"usage: {sys.argv[0]} [計測対象が1件のときのファイルパス]  (llvm-cov show の出力を標準入力から読む)")
    result = parse_show(sys.stdin, sys.argv[1] if len(sys.argv) == 2 else None)
    for path in sorted(result):
        entry = result[path]
        print(
            f"{path}\t{entry['composite_covered']}\t{entry['composite_total']}"
            f"\t{entry['single_covered']}\t{entry['single_total']}"
            f"\t{entry['bc_covered']}\t{entry['bc_total']}"
            f"\t{entry['distinct_decisions']}\t{entry['distinct_conditions']}"
        )


if __name__ == "__main__":
    main()
