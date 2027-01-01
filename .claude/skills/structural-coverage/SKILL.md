---
name: structural-coverage
description: 構造カバレッジ3クライテリア（RC(リージョン網羅)・BC(分岐網羅)・MC/DC）の計装ビルド・計測・閾値チェック・HTMLレポート生成を行うスキル。Clang 20（llvm-profdata/llvm-cov）を前提とし、C・C++のどちらのプロジェクトでも使える。`llvm-cov show --show-branches=count --show-mcdc` から BC% と MC/DC% を、`llvm-cov export --summary-only` から RC(Region Coverage) と functions を算出する。自動テスト実行時の構造カバレッジ確認、カバー状況の目視確認にのみ使用。
allowed-tools: Bash, Edit, Write
---

# 構造カバレッジ計測スキル

計測対象ディレクトリ（既定は `src/` と `include/`）配下について**構造カバレッジ3クライテリア
（RC・BC・MC/DC）がいずれも100%**であることを、単体テスト(`tests/unit/`)の実行結果のみから
検証するスキルです。

対象ディレクトリと対象拡張子はプロジェクトごとに変更でき（→「プロジェクト固有設定」）、
既定値のままで C・C++ の主要な構成（`.c`/`.h` のC専業、`.h` にC++ヘッダを書く構成など）を
カバーする。ヘッダ内に書かれた `inline` 関数やテンプレートも計測対象になる。

## 判定基準: 3つのクライテリア

DO-178C の構造カバレッジは MC/DC ⊇ BC ⊇ SC の包含関係にあり、上位を満たせば下位も
理論上は満たされる。ただし本スキルの MC/DC% は判定文（decision）単位の指標であり、
判定文を含まない直線コードのカバーを表さない。そのため3つを独立に計測・判定する。

また SC（命令網羅）は直接計測せず、llvm-cov の Region Coverage を代用指標とする。
本スキルが実際に計測・判定する3つ目のクライテリアは RC（リージョン網羅）であり、
出力・設定・ログではすべて `RC` と表記する。`SC` の語は「本来満たしたい基準」を
指す場合にのみ用いる。

| クライテリア | 定義 | 算出式 |
|---|---|---|
| RC%（リージョン網羅） | llvm-cov ネイティブの Region Coverage（SC の代用指標、100%はSC 100%を含意） | Region covered ÷ Region 総数 × 100 |
| BC%（分岐網羅） | 各判定文が True/False 両方のアウトカムを取ったか | 実行されたアウトカム数 ÷ 到達可能なアウトカム数 × 100 |
| MC/DC% | 複合判定文は独立性ペア、単一条件判定文は True/False 両踏みで判定し合算 | (複合Cn-Pair covered + 単一Branch covered) ÷ (複合Cn-Pair総数 + 単一Branch総数) × 100 |

判定文を「複合（条件2個以上、`-fcoverage-mcdc` の計装対象）」と「単一条件
（`--show-mcdc` の対象外、`Branch` 領域のみに現れる）」に重複なく分離する点、
BC% が独立性ペア（`Cn-Pair`）ではなく `Executed MC/DC Test Vectors` の `Result` 列を
使う点、llvm-cov ネイティブの `Branch Coverage` 列をそのまま BC% として使ってはいけない
点は、いずれも一見自然に見える誤った実装に陥りやすい。各式の証明・反例・実装上の
注意は [references/criteria-rationale.md](references/criteria-rationale.md) を参照
（ゲート失敗値の妥当性を疑うときや、パーサ実装をレビュー・変更するときに読む）。

### 判定対象外

MC/DC も Branch も持たないファイル（複合・単一とも `0/0`）は BC・MC/DC の判定対象外
としてスキップし、`BC%`・`MC/DC%` 列に `-` を表示する。合格判定にも TOTAL にも
影響しない（RC は全ファイルが対象）。

### ヘッダと複数回の実体化

ヘッダ内の `inline` 関数やテンプレートは複数の翻訳単位で実体化されうるが、
いずれの場合も過小評価にはならない（詳細は
[references/criteria-rationale.md](references/criteria-rationale.md)）。ただし
計装漏れ検知ゲート（5b）だけは、ソース上の座標と比較する都合上、座標で重複を畳んだ数を使う。
同じ演算子が複数の翻訳単位から見えても、ソース上の字面は1つだからである。

### 補助ゲート

上記3クライテリアに加え、以下2つの補助ゲートを併用する（いずれも
`check_structural_coverage.sh` に統合済み）。

- **functionsカバレッジゲート（DO-178C 条件1相当）**: 一度も実行されていない関数が
  あれば非ゼロ終了する。
- **計装漏れ検知ゲート**: Clangが計装を諦めた論理演算子を検知する。2段構えで確かめる。
  - **5a（主）**: 計測対象の翻訳単位を `compile_commands.json` のとおりに再コンパイルし、
    `unsupported MC/DC boolean expression` 警告が出ないことを確かめる。この警告は
    Clangが「計装を諦めた」と自ら申告するものであり、検知したい事象そのものである。
  - **5b（従）**: 計測対象の実コード中の `&&`/`||` 出現数と、MC/DC 計装済みの
    条件数を照合する。警告を伴わずに漏れた演算子を拾うための裏取り。
    出現数は `clang-query` で AST を問い合わせて数える（後述）。

## 前提

- 計装ビルドは **Clang が必須**（`-fcoverage-mcdc` はClang専用のフラグ）。C++なら
  `clang++`、Cなら `clang` を使う。`-fcoverage-mcdc` はClangフロントエンドの機能であり
  C++固有ではないため、C専業プロジェクトでも同じ手順で計測できる。Clang以外を指定した
  場合は `run_coverage.sh` が構成前に検出して非ゼロ終了する。
- LLVM のツール（`clang++`・`llvm-profdata`・`llvm-cov`・`clang-query`）は版の付かない名前で呼ぶ。
  計装ビルドが書く計測データの形式は LLVM の版で変わるため、これらの名前がすべて同じ版を指すように
  環境を整えておく（`update-alternatives` など）。コンパイラだけを環境変数で別の版にすると、集計が失敗しうる。
- `jq` は不要。チェックスクリプトは `llvm-cov show` のテキスト出力を
  `parse_coverage.py` でパースし、`llvm-cov export --summary-only` のJSONを
  標準ライブラリ `json`（python3）で読む。
- python3 と **PyYAML**（`pyyaml`）が必要。プロジェクト固有設定
  （`.structural-coverage-config.yaml`）の読み込みに使う。
- 計装漏れ検知ゲートは **`clang-query`** と、計装ビルドディレクトリ直下の
  **`compile_commands.json`** を使う。前者は `clang-tools-<版>` パッケージに含まれる。
  後者は CMake なら `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`（Ninja ジェネレータでは既定で有効）
  で生成される。
- 通常ビルド（`build/`）と計装ビルド（`build-coverage/`）は独立したディレクトリで管理する。
- 集計対象は単体テストの実行結果のみ（`build-coverage/profraw/unit/`）。`run_coverage.sh` は
  統合テスト・E2Eテストを実行しない。
- `tests/CMakeLists.txt` は `unit/`・`integration/`・`e2e/` それぞれ独立したCMakeLists.txtに
  `add_subdirectory` で委譲しており、ビルド成果物も `build-coverage/tests/unit/` ・
  `build-coverage/tests/integration/` に物理的に分かれる。同梱スクリプトはこの構成を前提に
  `tests/unit/` 配下のバイナリのみを対象にする。

## 同梱スクリプトについて

スクリプトは `.claude/skills/structural-coverage/scripts/` にのみ存在する
（リポジトリルートの `scripts/` 配下にはコピーを置かない）。実行時は必ずこのパスを使用する。
実行手順で直接呼ぶのは `run_coverage.sh`（エントリポイント）と
`generate_coverage_html_report.sh` の2本のみで、内部で使われる各スクリプトの役割・
責務分担は [references/scripts-overview.md](references/scripts-overview.md) を参照
（スクリプト自体を修正・デバッグ・レビューするときに読む）。

`run_coverage.sh` は計装ビルドの構成・ビルド・テスト実行までを行い、判定は
`check_structural_coverage.sh` に委ねる。**計装の指定はこのスクリプトの中にあり、
プロジェクト側のCMakeコードには存在しない。** 計装フラグをCMakeの組み込み変数
（`CMAKE_CXX_FLAGS` / `CMAKE_EXE_LINKER_FLAGS`）で直接渡すため、プロジェクト側の
対応を必要としない。プロジェクト固有のオプションに頼ると、それを持たないプロジェクトでは
**警告のみで終了コード0となり、計装されていないビルドができあがる**
（失敗として現れないため気づけない）。

計装の構成をCMakePresets.jsonにも書かないのは、構成のレシピがプリセットと
このスクリプトの2か所に分かれるためである。片方だけが更新されたとき、
同じ名前の構成が経路によって別のものを指す。

## プロジェクト固有設定

このスキルはプロジェクト非依存の処理（計装ビルド・計測・閾値判定のロジック）のみを持ち、
プロジェクトごとに異なる入力（計測対象の範囲・除外するファイル・クライテリア別の例外リスト）はプロジェクト
ルートの `.structural-coverage-config.yaml` 1ファイルにまとめる。`load_coverage_config.py` が
プロジェクトルートからの相対パスでこのファイルを読み込み、無ければ既定値のみで動く
（対象は `src/` と `include/`、例外なしで3クライテリアとも100%を無条件に要求）。

設定ファイルはYAML（`yaml.safe_load` で読む）である。任意コードが実行される余地はない。

### 計測対象の範囲

```yaml
dirs: [src, include]                            # 既定値
extensions: [c, cc, cpp, cxx, h, hpp, hxx]      # 既定値
```

- `dirs`: 走査対象ディレクトリ（プロジェクトルートからの相対パス）
- `extensions`: 対象拡張子（先頭のドットは付けない）

ディレクトリの存在チェックは**意図的に非対称**にしてある。

- **キー自体を書かない（既定値を使用）**: 存在しないディレクトリは黙ってスキップする。
  `include/` を持たずヘッダも `src/` に同居させる構成を、設定ファイル無しで扱うため。
- **明示設定**: 存在しないディレクトリはエラーにする。設定のタイポで計測対象が黙って
  欠落し、カバレッジを過大評価してしまう事故を防ぐため（安全側に倒す）。
  空リスト（`dirs: []` / `extensions: []`）も同様にエラーとして扱う。

なお、宣言だけのヘッダは llvm-cov がカバレッジデータを持たないため一覧に現れず、
合否判定にも影響しない。対象に含めても害はない。

`extensions` に既定値以外の拡張子（`.ipp` など）を追加した場合、
その拡張子は環境変数 `STRUCTURAL_COVERAGE_RESOLVED_EXTENSIONS` として
`parse_coverage.py` にも自動的に引き継がれる。加えて、`llvm-cov export` には現れるのに
`show` 出力の解析結果に含まれないファイルがあれば、`check_structural_coverage.sh` は
その時点でエラー終了する。**収集はされたが解析されない**ファイルはどのゲートにも
掛からずカバレッジを過大評価するため、エラーにせず処理を続けることはしない。

### 計測対象から外すファイル

```yaml
exclude:
  - src/path/to/main.cpp
```

- 単体テストのバイナリに含まれないファイル（`main()` を持つ翻訳単位など）を、
  計測対象から外す。外したファイルは RC・BC・MC/DC・functions・計装漏れ検知のどのゲートにも
  掛からず、HTMLレポートにも現れない
- 値: プロジェクトルートからの相対パス。完全一致で照合し、パターンは使えない
- 存在しないパスはエラーにする。`exceptions` に同じパスがある場合もエラーにする
- 単体テストのバイナリに含まれないファイルは `llvm-cov` の結果に現れず、AST 側だけが
  `&&`/`||` を数えるため、計装漏れ検知ゲート（5b）が不一致になる。そのようなファイルは
  `exclude` に載せる

### クライテリア別の例外リスト

`exceptions` の下に、クライテリアごとに独立した3つのマッピングを持つ。
使えるキーは `rc` / `bc` / `mcdc` の3つだけで、それ以外のキーはタイポ検出のため
エラーになる。

```yaml
exceptions:
  # RC%（リージョン網羅 / Region Coverage）の例外。
  rc:
    src/path/to/file.cpp: 97.20

  # BC%（分岐網羅）の例外。
  bc:
    src/path/to/file.cpp: 93.10

  # MC/DC% 100%が到達不能と個別に調査・立証済みの例外ファイル（下限値付き）。
  mcdc:
    src/path/to/file.cpp: 91.90
```

- 3つのマッピングに共通のフォーマット
  - キー: プロジェクトルートからの相対パス（末尾一致で照合されるため、ルートからの
    フルパスを推奨）。`include/foo/bar.hpp` や `.c`/`.h` のパスもそのまま指定できる
  - 値: そのクライテリアの下限値（%）。数値で書く（`91.90` のようにクォートしない）。
    実測値がこれを下回ると退行としてエラーになる。
    到達不能分を除いた実測値をそのまま登録するため、到達可能な判定文・リージョンが
    1つでも未網羅に戻れば必ず検知される
- マッピングが空、またはキー自体が存在しない場合は、そのクライテリアの100%を例外なく要求する
- functionsゲート・計装漏れ検知ゲートに例外は無い

> 単体/統合/E2Eテストの分類は設定ファイルではなく `tests/CMakeLists.txt` のディレクトリ構成
> （`tests/unit/`・`tests/integration/`・`tests/e2e/` の独立したCMakeLists.txt）で表現される。
> 新しいテストを追加する場合は、対応するディレクトリの `CMakeLists.txt` にターゲットを追加すれば
> 自動的に正しく分類される。

## 実行手順

1. 同梱のスクリプトを実行する。計装ビルドの構成・ビルド・単体テストの実行・
   5ゲートの判定までを通しで行う。
   ```bash
   Bash('.claude/skills/structural-coverage/scripts/run_coverage.sh')
   ```
   第1引数でビルドディレクトリを変更できる（既定は `build-coverage`）。
   C++ コンパイラは環境変数 `COVERAGE_CXX_COMPILER` で上書きできる（既定 `clang++`）。
   C専業プロジェクト、またはCとC++の両方を含むプロジェクトでは
   `COVERAGE_C_COMPILER` も設定する。
   ```bash
   Bash('COVERAGE_C_COMPILER=clang .claude/skills/structural-coverage/scripts/run_coverage.sh')
   ```
   > `CMAKE_C_COMPILER` を既定で渡さないのは、Cを含まないプロジェクト
   > （`project(... LANGUAGES CXX)`）へ渡すとCMakeが「指定された変数が使われていない」
   > と警告するためである。

2. 出力を確認する。ファイルごとに `Region`（Region covered/総数）・`RC%`・`Outcome`
   （実行済みアウトカム数/到達可能なアウトカム数）・`BC%`・`Composite`（複合判定文の
   Cn-Pair）・`Single`（単一条件判定文の Branch）・`MC/DC%`（合算値）の列が並ぶ。
   `Outcome` という列名は、llvm-cov ネイティブの `Branch Coverage`（条件単位）との
   混同を避けるため、あえて `Branch` を使っていない。

   ファイル名はプロジェクトルートからの相対パスで表示される。

   ```
   Filename                                             Region      RC%   Outcome       BC% Composite      Single   MC/DC%
   include/divcheck/analysis/division_finder_visitor.hpp         1/1  100.00%       0/0         -       0/0         0/0        -
   src/analysis/condition_folder.cpp                   144/144  100.00%   100/100   100.00%     12/12       44/44  100.00%
   src/analysis/div_check_action.cpp                     22/22  100.00%       0/0         -       0/0         0/0        -
   src/analysis/divisor_tracer.cpp                     462/477   96.86%   280/299    93.65%     44/51     110/128   86.03%
   TOTAL                                               629/644   97.67%   380/399    95.24%     56/63     154/172   89.36%

   Note: the following files are below 100% but within their documented accepted floor:
     [RC   ] src/analysis/divisor_tracer.cpp (96.86% >= 96.86%)
     [BC   ] src/analysis/divisor_tracer.cpp (93.65% >= 93.65%)
     [MC/DC] src/analysis/divisor_tracer.cpp (86.03% >= 86.03%)

   Functions: 124/124 covered

   Instrumentation check (5a): no 'unsupported MC/DC' diagnostics
   Instrumentation check (5b): && / || in measured sources = 76, MC/DC conditions(134) - decisions(58) = 76

   OK: RC・BC・MC/DC はすべての計測対象ファイルで 100% です(単体テストのみで計測。上記の文書化済み例外を除く)。全関数が実行され、計装漏れも検出されませんでした。
   ```

   - `OK: RC・BC・MC/DC はすべての計測対象ファイルで 100% です ...` が表示されれば合格
     （5つのゲート: RC・BC・MC/DC・functions・計装漏れ検知のすべてを満たしている）。
   - クライテリアのいずれかが非ゼロ終了の場合、`Structural coverage is below 100% for
     the following files:` 以下に未達ファイルと実測値が、どのクライテリアかを示す
     `[RC]` / `[BC]` / `[MC/DC]` のタグ付きで列挙される。例外登録済みファイルが下限を
     割った場合は `(regressed below accepted floor NN.NN%)` が付く。
   - functionsゲートが非ゼロ終了の場合、未実行の関数を含むファイルが列挙される。
     `WriteCollector::shouldVisitTemplateInstantiations()` のようにテンプレート
     インスタンス化本体でのみ実行される関数は、テンプレートを実際にインスタンス化
     する単体テストケースを追加しないと `covered` に計上されない点に注意。
   - 計装漏れ検知ゲートが非ゼロ終了の場合、まず **5a を見る**。5a は Clang の警告文を
     そのまま `ファイル:行:列` 付きで列挙するので、直す対象が一意に決まる。
     否定された複合式のネスト（`a && !(b || c)` など）を解くか、条件を一時変数に
     分けて判定文を単純化する。
   - 5a が通っていて **5b だけ**が落ちた場合は、MC/DC 計装の対象にならない文脈へ
     論理演算子が入った疑いがある。5b は不一致時に AST 側で見つけた演算子の座標を
     全件出力するので、突き合わせて特定する。
     > **既知の限界（5b）**: 次の文脈の論理演算子は AST には現れるが llvm-cov には
     > 現れないため、5b が偽陽性になる。
     > `static_assert` の条件式 / `if constexpr` の条件式 / 定数評価だけで使われる
     > `constexpr`・`consteval` 関数 / 一度も実体化されないテンプレートの本体。
     >
     > 右辺値参照（`T&& t` や `Args&&... args`）は**偽陽性にならない**。5b は
     > `clang-query` で `binaryOperator` を問い合わせており、型の綴りは数えない。
3. （任意）カバー状況を目視確認したい場合は、HTMLレポートを生成する。
   ```bash
   Bash('.claude/skills/structural-coverage/scripts/generate_coverage_html_report.sh build-coverage coverage_html')
   ```
   `coverage_html/index.html` にレポートが出力される。サマリ表は
   `Filename | Function | Region | BC Coverage | MC/DC Coverage` の構成に組み替えられて
   おり、`Region` が RC、`BC Coverage` が BC の指標に対応する。llvm-cov ネイティブの
   `Branch Coverage` 列は BC とは粒度が違うため削除してある。

## 未達時の対応

1. 未達ファイルの未網羅箇所を特定し、それを網羅する単体テストケースを追加する
   （`tests/unit/` 配下、既存の命名・配置パターンに従う）。
   個々のギャップの行・列は以下で確認できる（`Branch (515:9)` の列番号が
   複合条件のどの部分条件かを示す）。RC のギャップは HTMLレポートの詳細ページで
   赤く表示されるリージョンから特定する。
   ```bash
   Bash('llvm-cov show <テストバイナリ> -instr-profile=<profdata> --show-branches=count --show-mcdc <ソースファイル>')
   ```
2. テストを追加したら手順1〜3を再実行し、100%達成を確認する。
3. **到達不能なギャップであると個別に調査・立証できた場合のみ**、以下の手順で例外登録する。
   - プロジェクトルートの `.structural-coverage-config.yaml`（無ければ新規作成、フォーマットは
     上記「プロジェクト固有設定」参照）の、**未達になったクライテリアに対応するキー**
     （`exceptions.rc` / `exceptions.bc` / `exceptions.mcdc`）に、
     対象ファイルと実測値（下限値）を追記する。1ファイルが複数のクライテリアで未達に
     なる場合は、それぞれのキーに別々の下限値を登録する。
   - 呼び出し元の作業ドキュメント（例: `.steering/[日付]-[機能名]/tasklist.md`）に、
     到達不能と判断した理由の調査記録を残す。
   - 例外リストの下限値を実測値が下回った場合（退行）は、スクリプトが自動的にエラー扱いにする。
   - **推測で「到達不能」と断じないこと。** 実際にプローブコードを書いて Clang の挙動を
     実測し、その結果を調査記録に残す（過去に「ローカル変数のUSR生成は失敗する」など
     複数の仮説が実測で否定されている）。

## 使用しないケース

- 計測対象ソースを含まないドキュメントのみの変更
- 統合テスト・E2Eテストのみのカバレッジ確認（このスクリプトは単体テストのみを対象とする）
