# 3クライテリアの算出根拠

`SKILL.md` の判定基準セクションは算出式のみを示す早見表にしてある。このファイルは
「なぜその式で正しいのか」の証明・反例・実装上の注意を保持する。ゲートが失敗した
値の妥当性を疑うとき、`parse_coverage.py` / `check_coverage_gates.py` の実装を
レビュー・変更するとき、計装漏れゲートが偽陽性を出したときの原因調査などで参照する。

## RC%（Region Coverage / リージョン網羅）

llvm-cov のネイティブな **Region Coverage** 値をそのまま使う
（`llvm-cov export --summary-only` の `summary.regions`）。分母は CodeRegion の数で、
Skipped・Gap リージョンは含まれない。

リージョンは文より細かい単位（1つの文が複数リージョンに分かれることはあっても、
複数の文が1リージョンにまとめられることはない）であるため、**Region Coverage 100% は
真の命令網羅 100% を含意する**。誤差は常に実際より低い値が出る向きに働くため、
命令網羅の見逃しは生じない。

## BC%（Branch Coverage / 分岐網羅）

各判定文が True/False の両方の結果を取ることを要求する。MC/DC と同じ
`llvm-cov show` の出力を情報源とし、判定文ではなく**アウトカム**（判定式全体が
True になる場合と False になる場合の2通り）を単位に数える。

- **複合判定文**: `Executed MC/DC Test Vectors` の `Result` 列に現れた相異なる値の数
  （0〜2）が分子、分母は常に 2。1度も実行されていない判定文はベクタ行が無く 0/2 になる
- **単一条件判定文**: 非 `Folded` 側のうち実行回数が非ゼロの数が分子、非 `Folded` 側の
  数（1 または 2）が分母

```
BC% = 実行されたアウトカム数 ÷ 到達可能なアウトカム数 × 100
```

### 独立性ペア（`Cn-Pair`）を使わない理由

独立性ペアは「他の条件を固定したまま単独で判定結果を変えられるか」という
**MC/DC 固有**の問いであり、「判定文全体が True と False の両方を取ったか」という
分岐網羅の問いとは別物である。ペアが covered なら両アウトカムは必ず実行済みだが、
逆は成り立たない。

```cpp
if ((a > 0 && b > 0) || (c > 0 && d > 0)) { ... }
```

これを `mixed(0, 0, 1, 1)` と `mixed(1, 0, 0, 0)` の2回だけ実行すると:

```
|     C1, C2, C3, C4    Result
|  1 { T,  F,  F,  -  = F      }
|  2 { F,  -,  T,  T  = T      }
|
|  C1-Pair: not covered
|  C2-Pair: not covered
|  C3-Pair: not covered
|  C4-Pair: not covered
```

4つのペアがすべて not covered でありながら、`Result` 列には `T` と `F` の両方が
現れている。この判定文は分岐網羅としては充足しており、ペアを基準にすると
分岐網羅を過小評価する（AND と OR が混在する判定文で起きる）。

BC の未達は MC/DC の未達の部分集合になる（両アウトカムを踏んでいない判定文からは
独立性ペアも取れない）。したがって BC 専用のテストケースが必要になることは無く、
BC ゲートは MC/DC の例外登録が過剰でないか（アウトカムまるごと未実行のものが
紛れていないか）を確認する役割を持つ。

### llvm-cov ネイティブの `Branch Coverage` をそのまま使ってはならない

`llvm-cov show --format=html` や `report` が出す **`Branch Coverage`** 列
（例: `Branch Coverage 100.00% (4/4)`）は、**複合判定文では個々の条件（leaf）ごとに**
数えられている。判定文全体のアウトカムを単位とする BC% とは粒度が異なるため、
この値を BC% として扱ってはならない。

`a > 0 && b > 0` の場合、`Branch` 領域は判定文単位ではなく条件単位で出る:

```
Branch (8:9):  [True: 2, False: 1]   ← 条件 a > 0 単体の True/False
Branch (8:18): [True: 1, False: 1]   ← 条件 b > 0 単体の True/False
```

`b > 0` 側の `False: 1` は短絡評価で `a > 0` が True だったときにしか到達せず、
判定文全体のアウトカムとは対応しない。この2行を「判定文の True/False 実行回数」と
誤読すると、判定文全体では一度も False になっていないケースを 100% と誤判定しうる。
そのため複合判定文の BC% は `Branch` 領域ではなく `Executed MC/DC Test Vectors` の
`Result` 列から算出する。

単一条件判定文にはこの問題が無い（条件＝判定文なので `Branch` の True/False が
そのままアウトカムになる）。BC% が `Branch` を使うのは単一条件側だけである。

## MC/DC%（Modified Condition/Decision Coverage）

MC/DC の正式な定義は次の4条件をすべて満たすことを要求する。

1. 各判定文（decision）中の各条件（condition）がTrue/Falseの両方の結果を取る
2. **各判定文がTrue/Falseの両方の結果を取る**
3. 各エントリ・エグジットポイントが起動される
4. 各条件が、他の条件を固定したまま単独で判定結果を変えられることが示される

llvm-cov の `-fcoverage-mcdc` は **2個以上の条件を持つ複合判定文のみ**を計装し、
`llvm-cov show --show-mcdc` の出力中に `MC/DC Decision Region` と、条件ごとの
独立性ペア（`Cn-Pair` covered/total）として現れる。単一条件の判定文（`if (p)` など）は
MC/DC計装の対象外で、`--show-branches=count` の `Branch` 領域としてのみ現れる。
つまり **複合判定文の Cn-Pair だけを見ると、単一条件判定文がTrue/Falseの両方を取ること
（上記の条件2）が検証されない**ため、判定文を以下の2種類に**重複なく**分離してから
合算する。

- **複合判定文**（条件2個以上）: `MC/DC Decision Region` に紐づく `Cn-Pair` の
  covered/total を使う（独立性ペア単位で判定）
- **単一条件判定文**（条件1個、`--show-mcdc` の対象外）: どの `MC/DC Decision Region`
  にも属さない `Branch` 領域を使う（True/False 両踏みで判定）

```
MC/DC% = (複合判定文の Cn-Pair covered + 単一条件判定文の Branch covered)
       ÷ (複合判定文の Cn-Pair 総数   + 単一条件判定文の Branch 総数) × 100
```

複合判定文の部分条件は `Branch` 領域としても出力されるため、`MC/DC Decision Region`
の座標に属する `Branch` 行を除外して重複計上を防ぐ（座標マッチング）。

## 判定対象外の扱い

MC/DC も Branch も持たないファイル（複合・単一とも `0/0`）は BC・MC/DC の判定対象外
としてスキップし、`BC%`・`MC/DC%` 列に `-` を表示する。合格判定にも TOTAL にも
影響しない（RC は全ファイルが対象）。

## ヘッダと複数回の実体化

ヘッダ内の `inline` 関数やテンプレートは複数の翻訳単位で実体化されうる。
`llvm-cov show` の出力はこのとき2種類の構造を取る（いずれも実測で確認済み）。

- **同一実体が複数TUで生成される場合**（C の `static inline`、C++ の `inline`）:
  カウンタはマージされ、本体ビューに1つの判定文として現れる。その後ろに実体化ごとの
  サブビュー（`|` が2段の再掲）が続くが、これは本体ビューの再掲なので読み飛ばす。
- **テンプレートが異なる型で実体化される場合**: 本体ビューに同一座標の判定文が
  実体化の数だけ並ぶ。実体化ごとに別の機械語が生成される以上、BC・MC/DC は
  実体化ごとに数える（例: 2型で実体化した2条件の判定文は `4/4`）。

いずれの場合も過小評価にはならない。ただし計装漏れ検知ゲートだけは、ソース上の座標と
比較する都合上、座標で重複を畳んだ数を使う（次項）。

## 補助ゲートの内部ロジック

- **functionsカバレッジゲート（DO-178C 条件1相当）**: `llvm-cov export --summary-only`
  の `functions.covered`/`functions.count` を比較し、一度も実行されていない関数が
  あれば非ゼロ終了する（RC ゲートと同じ JSON を共有する）。
- **計装漏れ検知ゲート**: 2つの独立した観点で確かめ、いずれかが破れれば非ゼロ終了する。

  **5a（主）— Clang の申告を読む。**
  計測対象の翻訳単位を `compile_commands.json` のとおりに再コンパイルし
  （`-o /dev/null`。ビルドツリーには触れない）、`unsupported MC/DC boolean expression`
  が出ないことを確かめる。この警告は「この式の計装を諦めた」という Clang 自身の申告で
  あり、ゲートが検知したい事象そのものである。文言は2通りあるが接頭辞は共通:

      unsupported MC/DC boolean expression; contains an operation with a nested
        boolean expression. Expression will not be covered
      unsupported MC/DC boolean expression; number of conditions (N) exceeds max (M).
        Expression will not be covered

  この警告を**ビルドの失敗として捕まえることはできない**。CodeGen が通常の診断制御を
  経由せずに出すため、clang-20 で実測した限り `-w`・`-Wno-everything` で抑止できず、
  `-Werror`・`-Wfatal-errors` でも昇格しない。テキストとして読むしかない。

  また、**通常のビルドログを読むのでは足りない**。Ninja は変更のあった翻訳単位しか
  再コンパイルしないため、警告を含むファイルが前回のビルドで処理済みなら今回のログには
  何も出ない。「ログが空である」ことが健全さを意味しないので、毎回自前で回す。

  **5b（従）— 個数を突き合わせる。**
  計測対象の実コード中の `&&`/`||` の個数と、`parse_coverage.py` が報告する
  「MC/DC 条件総数 − 判定文数」（＝複合判定文に現れる二項演算子の理論数）を照合する。
  警告を伴わずに計装から漏れた演算子を拾うための裏取りである。

  左辺は `clang-query` で AST を問い合わせて数える（`binaryOperator` かつ
  `hasAnyOperatorName("&&","||")`）。**字句では数えない**。`&&` が論理積か右辺値参照かは
  字句では決まらず構文解析を経て初めて定まるため、字句一致では `T&&` や `Args&&...` を
  論理積として誤カウントしてしまう。

  比較の両辺とも、ソース座標で重複除去した数を使う。ヘッダ内のテンプレートは実体化ごとに
  同一座標の判定文が報告される一方、ソース上の字面は1つだからである。

  5b には既知の偽陽性がある。次の文脈の論理演算子は AST には現れるが MC/DC 計装の
  対象にならない: `static_assert` の条件式、`if constexpr` の条件式、定数評価だけで
  使われる `constexpr`・`consteval` 関数、一度も実体化されないテンプレートの本体。
  5a が通っていて 5b だけが落ちたときは、まずこれらを疑う。
