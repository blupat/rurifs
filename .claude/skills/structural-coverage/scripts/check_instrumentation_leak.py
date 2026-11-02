#!/usr/bin/env python3
"""計装漏れ検知ゲート（ゲート5）。

MC/DC の計装が静かに落ちていないことを、2つの独立した観点から確かめる。

  5a. 診断パス（主）
      計測対象の翻訳単位を `compile_commands.json` の指定どおりに再コンパイルし、
      Clang が `unsupported MC/DC boolean expression` を出さないことを確かめる。
      この警告こそ「計装を諦めた」という Clang 自身の申告であり、
      ゲートが検知したい事象そのものである。

  5b. 照合パス（従）
      計測対象の実コード中の `&&`/`||` の個数と、`parse_coverage.py` が報告する
      「MC/DC 条件総数 − 判定文数」（＝複合判定文に現れる二項演算子の理論数）を
      照合する。Clang が警告を出さないまま計装から漏れた演算子を拾うための裏取り。

いずれかが破れた時点で非ゼロ終了する。

## なぜ診断パスが必要か（ビルドログを見るのでは足りない理由）

`unsupported MC/DC boolean expression` は CodeGen が無条件に出す警告であり、
**通常の診断制御を一切受け付けない**。clang-20 で実測した結果:

    -w                 抑止できない
    -Wno-everything    抑止できない
    -Werror            エラーに昇格しない
    -Wfatal-errors     致命的にならない

つまり「ビルドを失敗させる」形では捕まえられず、テキストとして読み取るしかない。
一方、通常のビルドログを読むのでは不十分である。Ninja は変更のあった翻訳単位しか
再コンパイルしないため、警告を含むファイルが前回のビルドで処理済みだと、
今回のログには何も現れない。**ログが空であることが健全さを意味しない**。
そこで本スクリプトは、計測対象の全翻訳単位を毎回自前でコンパイルし直す
（`-o /dev/null`。ビルドツリーには触れない）。

## なぜ照合パスは AST で数えるか（字句で数えない理由）

`grep -oE '&&|\\|\\|'` 相当の字句一致で数えると、右辺値参照 `T&&` や
`Args&&...` を論理積として誤カウントする。
`&&` が論理演算子か右辺値参照かは字句では決まらず、構文解析を経て初めて定まる。
そのため `clang-query` で AST を問い合わせ、`binaryOperator` として現れたものだけを数える。

数え上げは「ソース上の座標」の集合として行い、重複を畳む。同じ演算子が

  - 複数の翻訳単位から include されるヘッダにある
  - テンプレートの実体化ごとに別ノードとして現れる

場合でも、ソース上の字面は1つだからである。比較の右辺（`files.tsv` の 8・9 列目）も
`parse_coverage.py` が座標で畳んだ値であり、両辺の数え方が揃う。

座標として使うのは演算子ノード自身の開始位置ではなく、**右オペランドの開始位置**
である（`CLANG_QUERY_COMMANDS` の `match` 行）。`a && b && c` のような左結合の連鎖
（`(a && b) && c` と解釈される）では、外側・内側どちらの演算子ノードも最も左の項
（`a`）の位置から始まり、演算子ノード自身の開始位置では区別できない。右オペランドは
演算子トークンの直後から始まるため、演算子ごとに必ず異なる位置になる。この性質は
括弧を付けずに `&&`/`||` を混在させた場合も含め、演算子の左オペランドが括弧の無い
別の `&&`/`||` であるときに一般的に成り立つ。

### 照合パスの既知の限界

Clang が MC/DC 計装の対象にしない文脈にある論理演算子は、AST には現れるが
llvm-cov には現れないため、**偽陽性**になる。既知のもの:

  - `static_assert` の条件式
  - `if constexpr` の条件式、`constexpr`/`consteval` 関数のうち定数評価だけで
    使われるもの
  - 一度も実体化されないテンプレートの本体

不一致が出たときは、まず 5a が通っているかを見る。5a が通っていて 5b だけが
破れている場合は、上記の文脈に該当する演算子が増えていないかを疑う
（本スクリプトは不一致時に AST 側の座標を全件出力する）。

使い方:
    check_instrumentation_leak.py <files.tsv> <ビルドディレクトリ> <計測対象ファイル>...
      exit 0 = 計装漏れなし / exit 1 = 計装漏れの疑い / exit 2 = 検査自体が実施できない

計測対象ファイルは可変長のため、固定引数を先頭に置く。
"""

import concurrent.futures
import json
import os
import re
import shlex
import subprocess
import sys

# clang-query の `set output diag` が1件ごとに出す行。
# 例: /abs/path/foo.cpp:12:7: note: "op" binds here
RE_BIND = re.compile(r'^(?P<path>.+?):(?P<line>\d+):(?P<column>\d+): note: "op" binds here$')

# 2種類ある警告（ネストした論理式 / 条件数が上限超過）に共通する接頭辞。
MCDC_WARNING_MARKER = "unsupported MC/DC boolean expression"

# 論理演算子だけを拾う。IgnoreUnlessSpelledInSource でテンプレート実体化の重複を避ける。
#
# バインドする対象を演算子ノード自身ではなく右オペランド（hasRHS）にしているのは、
# 演算子ノードの開始位置が左結合の連鎖で衝突するためである。`BinaryOperator` の
# ソース範囲は常に左オペランドの先頭トークンから始まるため、`a && b && c`
# （左結合で `(a && b) && c` と解釈される）の外側・内側の演算子ノードはどちらも
# 最も左の項（`a`）の位置から始まり、開始位置だけでは区別できない。右オペランドは
# 演算子トークンの直後から始まるため、演算子ごとに必ず異なる位置になる。
# `hasRHS(expr())` は「右オペランドが式であること」を要求するが、二項演算子の
# 右オペランドは常に式なので絞り込みとしては働かない。バインドする位置を
# 移しているだけである。
CLANG_QUERY_COMMANDS = (
    "set traversal IgnoreUnlessSpelledInSource",
    "set output diag",
    "set bind-root false",
    'match binaryOperator(hasAnyOperatorName("&&","||"), hasRHS(expr().bind("op")))',
)

# 依存ファイル生成の指示。診断のためだけの再コンパイルでビルドツリーの .d を
# 書き換えないよう取り除く。値を伴うものは次の引数ごと落とす。
DEPENDENCY_FLAGS_WITHOUT_VALUE = frozenset({"-MD", "-MMD", "-M", "-MM", "-MP", "-MG"})
DEPENDENCY_FLAGS_WITH_VALUE = frozenset({"-MF", "-MT", "-MQ"})


def real_path(path):
    """比較のためにパスを正規化する（compile_commands と find の表記揺れを吸収）。"""
    return os.path.realpath(path)


def load_compile_commands(build_dir):
    """compile_commands.json を {正規化済みソースパス: (作業ディレクトリ, 引数列)} で返す。"""
    database_path = os.path.join(build_dir, "compile_commands.json")
    if not os.path.exists(database_path):
        sys.exit(f"error: {database_path} がありません（ゲート5を実施できません）")
    with open(database_path, encoding="utf-8") as handle:
        entries = json.load(handle)

    commands = {}
    for entry in entries:
        directory = entry["directory"]
        source = real_path(os.path.join(directory, entry["file"]))
        if "arguments" in entry:
            arguments = list(entry["arguments"])
        else:
            arguments = shlex.split(entry["command"])
        commands[source] = (directory, arguments)
    return commands


def to_diagnostic_command(arguments):
    """コンパイル引数を「診断だけを取りに行く」形に組み替える。

    出力を /dev/null へ捨て、依存ファイルの生成を止める。それ以外はビルド時と
    同一の引数を使う（`-fcoverage-mcdc` の有無が変われば検査の意味がなくなるため）。
    """
    rewritten = []
    skip_next = False
    for argument in arguments:
        if skip_next:
            skip_next = False
            continue
        if argument == "-o":
            skip_next = True
            continue
        if argument.startswith("-o") and len(argument) > 2:
            continue
        if argument in DEPENDENCY_FLAGS_WITHOUT_VALUE:
            continue
        if argument in DEPENDENCY_FLAGS_WITH_VALUE:
            skip_next = True
            continue
        rewritten.append(argument)
    rewritten += ["-o", os.devnull]
    return rewritten


def collect_mcdc_warnings(build_dir, translation_units):
    """全翻訳単位を再コンパイルし、MC/DC 計装を諦めた旨の警告行を集めて返す。"""
    commands = load_compile_commands(build_dir)

    targets = []
    for source in translation_units:
        entry = commands.get(source)
        if entry is not None:
            targets.append((source, entry))

    if not targets:
        sys.exit(
            "error: 計測対象のうち compile_commands.json に載っている翻訳単位が"
            f" 1件もありません（{build_dir}）"
        )

    def compile_one(target):
        _, (directory, arguments) = target
        completed = subprocess.run(
            to_diagnostic_command(arguments),
            cwd=directory,
            capture_output=True,
            text=True,
            check=False,
        )
        return completed

    warnings = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        for completed in pool.map(compile_one, targets):
            for line in completed.stderr.splitlines():
                if MCDC_WARNING_MARKER in line:
                    warnings.append(line.strip())

    # 同じヘッダを複数の翻訳単位が include すると同じ警告が何度も出る。
    return sorted(set(warnings))


def collect_operator_locations(build_dir, translation_units, measured_files):
    """計測対象ファイル内の `&&`/`||` 論理演算子の座標集合を返す。"""
    commands = load_compile_commands(build_dir)
    measured = set(measured_files)

    def query_one(source):
        argv = ["clang-query-20", "-p", build_dir, source]
        for command in CLANG_QUERY_COMMANDS:
            argv += ["-c", command]
        return subprocess.run(argv, capture_output=True, text=True, check=False).stdout

    sources = [source for source in translation_units if source in commands]
    locations = set()
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        for stdout in pool.map(query_one, sources):
            for line in stdout.splitlines():
                matched = RE_BIND.match(line)
                if matched is None:
                    continue
                path = real_path(matched.group("path"))
                # システムヘッダや tests/ 側の演算子は計測対象ではない。
                if path not in measured:
                    continue
                locations.add((path, int(matched.group("line")), int(matched.group("column"))))
    return locations


def sum_decisions_and_conditions(files_tsv_path):
    """files.tsv の8列目(判定文数)・9列目(条件総数)の合計を返す。"""
    decisions = 0
    conditions = 0
    with open(files_tsv_path, encoding="utf-8") as handle:
        for line in handle:
            if not line.strip():
                continue
            columns = line.rstrip("\n").split("\t")
            decisions += int(columns[7])
            conditions += int(columns[8])
    return decisions, conditions


def report_warnings(warnings):
    """5a の結果を表示し、合格なら True を返す。"""
    if not warnings:
        print("Instrumentation check (5a): no 'unsupported MC/DC' diagnostics")
        return True

    print(f"Instrumentation check (5a): {len(warnings)} 'unsupported MC/DC' diagnostics")
    sys.stdout.flush()
    print(
        "error: Clang が MC/DC 計装を諦めた論理式があります。"
        "これらの式はカバレッジに計上されません:",
        file=sys.stderr,
    )
    for warning in warnings:
        print(f"  {warning}", file=sys.stderr)
    print(
        "  対処: 否定された複合式のネストを解くか、条件を一時変数に分けて"
        "判定文を単純化してください。",
        file=sys.stderr,
    )
    return False


def report_count(locations, decision_count, condition_total):
    """5b の結果を表示し、合格なら True を返す。"""
    operator_count = len(locations)
    expected_operators = condition_total - decision_count

    print(
        f"Instrumentation check (5b): && / || in measured sources = {operator_count}, "
        f"MC/DC conditions({condition_total}) - decisions({decision_count}) "
        f"= {expected_operators}"
    )

    if operator_count == expected_operators:
        return True

    sys.stdout.flush()
    print(
        "error: 論理演算子の個数が MC/DC 計装済みの演算子数と一致しません。"
        "計装から漏れた演算子がある疑いがあります。",
        file=sys.stderr,
    )
    print(
        "  AST 上で見つかった論理演算子（座標は右オペランドの位置。演算子自身の位置ではない）:",
        file=sys.stderr,
    )
    for path, line, column in sorted(locations):
        print(f"    {path}:{line}:{column}", file=sys.stderr)
    print(
        "  5a が通っている場合は、MC/DC 計装の対象外の文脈"
        "（static_assert / if constexpr / 未実体化テンプレート）に"
        "論理演算子が無いかを確認してください。",
        file=sys.stderr,
    )
    return False


def main():
    if len(sys.argv) < 4:
        sys.exit(f"usage: {sys.argv[0]} <files.tsv> <ビルドディレクトリ> <計測対象ファイル>...")
    files_tsv_path = sys.argv[1]
    build_dir = sys.argv[2]
    measured_files = [real_path(path) for path in sys.argv[3:]]

    commands = load_compile_commands(build_dir)
    translation_units = [path for path in measured_files if path in commands]

    warnings_ok = report_warnings(collect_mcdc_warnings(build_dir, translation_units))

    locations = collect_operator_locations(build_dir, translation_units, measured_files)
    decision_count, condition_total = sum_decisions_and_conditions(files_tsv_path)
    count_ok = report_count(locations, decision_count, condition_total)

    if not (warnings_ok and count_ok):
        sys.exit(1)


if __name__ == "__main__":
    main()
