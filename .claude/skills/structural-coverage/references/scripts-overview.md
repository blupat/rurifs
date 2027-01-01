# 同梱スクリプトの内部構成

`SKILL.md` の実行手順で使うのはエントリポイントの2本
（`run_coverage.sh` / `generate_coverage_html_report.sh`）のみで、
通常のスキル実行ではこれ以上の内部構造を知る必要はない。このファイルは、内部の
スクリプトを修正・デバッグ・レビューするとき（例: あるゲートの判定ロジックを
変更する、パーサのバグを追う）に、どのファイルを見ればよいかを示す。

**bash と Python の責務は明確に分けてある。** bash（`.sh`）は外部コマンド
（`llvm-profdata` / `llvm-cov` / `find`）の呼び出しと結果ファイルの受け渡しに徹し、
集計・判定・文字列/数値処理・設定の解釈といった処理ロジックはすべて Python（`.py`）側にある。
判定ロジックを変更・レビューする際は Python 側だけを見ればよい。

**構成・実行と判定は別のスクリプトに分けてある。** `run_coverage.sh` が計装ビルドを
作ってテストを流し、`check_structural_coverage.sh` がその結果を判定する。分けているのは、
判定だけを既存のビルドツリーに対して繰り返し実行できるようにするためである
（テストを追加して再計測するとき、ビルドをやり直す必要はない）。

| スクリプト | 役割 |
|-----------|------|
| `run_coverage.sh [ビルドディレクトリ]` | **エントリポイント**。計装ビルドを構成・ビルドし、profraw を作り直して単体テストを実行し、`check_structural_coverage.sh` を呼ぶ。計装フラグはCMakeの組み込み変数（`CMAKE_CXX_FLAGS` / `CMAKE_EXE_LINKER_FLAGS`）で直接渡すため、プロジェクト側のCMakeコードによる対応を必要としない |
| `check_structural_coverage.sh [ビルドディレクトリ]` | **判定**。llvm-cov を呼び、下記のPythonスクリプトへ結果を渡して5ゲートの合否を集約する（未達があれば非ゼロ終了）。`run_coverage.sh` から呼ばれるほか、既存のビルドツリーに対して単独でも実行できる |
| `generate_coverage_html_report.sh [ビルドディレクトリ] [出力先]` | 判定条件ごとのカバー状況を確認できるHTMLレポートを生成（サマリ表を3クライテリアの列に組み替える） |
| `collect_source_files.sh` | 計測対象ファイルを `find` で列挙する共有モジュール（`source` 専用。対象の決定自体は `load_coverage_config.py` が行う） |
| `load_coverage_config.py` | `.structural-coverage-config.yaml` を読み、計測対象の範囲・除外するファイル・例外リストを解決する共有モジュール（bashからは `--dirs`/`--extensions`/`--exclude` のCLIで、Pythonからは `load_config()` のimportで使う） |
| `parse_coverage.py` | `llvm-cov show` 出力を複合/単一に分離してパースし、BC と MC/DC の値を返す共有モジュール（`check_structural_coverage.sh` と `append_coverage_columns.py` が共有） |
| `check_coverage_gates.py` | ゲート1〜3（RC・BC・MC/DC）の集計・テーブル出力・例外リスト照合・合否判定 |
| `check_functions_coverage.py` | ゲート4（functions カバレッジ） |
| `check_instrumentation_leak.py` | ゲート5（計装漏れ検知）。5a は計測対象の翻訳単位を再コンパイルして `unsupported MC/DC` 警告を集め、5b は `clang-query` で数えた論理演算子の個数を MC/DC の計装数と照合する |
| `append_coverage_columns.py` | `parse_coverage.py` を用いてHTMLレポートのサマリ表から Line/Branch 列を削除し、BC・MC/DC 列を追加する（`generate_coverage_html_report.sh` から呼ばれる） |

## データソース

llvm-cov の呼び出しは2回のみで、ゲート1〜4とゲート5bの右辺がこれを共有する。

| 呼び出し | 供給する値 |
|---------|-----------|
| `export --summary-only` | RC(Region)・functions |
| `show --show-branches=count --show-mcdc` | BC%・MC/DC%・ゲート5bの右辺 |

BC と MC/DC を `export` の JSON から算出することはできない。定数畳み込みされた枝を
示す `Folded` が JSON に表現されないためである。

ゲート5だけは、プロファイルではなく**ソースそのもの**を情報源にする。llvm-cov は
「計装されたもの」しか報告しないので、計装から漏れたものはプロファイル側には
原理的に現れないためである。

| 情報源 | 供給する値 |
|--------|-----------|
| `compile_commands.json` 由来の再コンパイル（`-o /dev/null`） | ゲート5a（`unsupported MC/DC` 警告） |
| `clang-query` による AST 問い合わせ | ゲート5bの左辺（`&&`/`\|\|` の座標集合。座標は演算子自身ではなく右オペランドの位置。左結合の連鎖で演算子自身の開始位置が衝突するため） |

`show` 出力の解析ロジックは `parse_coverage.py` に一元化されており、閾値チェック
（`check_structural_coverage.sh`）とHTMLレポート（`generate_coverage_html_report.sh` →
`append_coverage_columns.py`）の両方がこれを共有する（解析ロジックの二重実装を排除し、
算出値の乖離を防ぐ）。
