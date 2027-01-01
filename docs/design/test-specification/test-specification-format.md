# テスト仕様書: rurifs-format

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、`rurifs-format`に属する対象クラスのユニットテストの観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## FormatCli

`run()` の行は、イメージファイルを対象にするときは `ImageDeviceOpener` を、デバイスを対象にするときは `ScsiDeviceOpener` を `FormatCli` へ渡す。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-75-01 | 対象 1 つ | `parse()` を呼ぶ | `target` が対象で、`force` が偽 |
| TU-75-02 | `--force` と対象 | `parse()` を呼ぶ | `force` が真 |
| TU-75-03 | `--help` | `parse()` を呼ぶ | `help_requested` が真 |
| TU-75-04 | `-V` | `parse()` を呼ぶ | `version_requested` が真 |
| TU-75-05 | 引数なし | `parse()` を呼ぶ | `kInvalidOption` |
| TU-75-06 | 未知のオプション | `parse()` を呼ぶ | `kInvalidOption` |
| TU-75-07 | 対象 2 つ | `parse()` を呼ぶ | `kInvalidOption` |
| TU-75-08 | なし | `write_usage()` と `write_version()` を呼ぶ | 使い方に `--force`、版に `rurifs-format` がある |
| TU-75-09 | Blank の BD-RE のイメージファイル | `run()` を 2 回呼ぶ | 1 回目は `kFormatExitSuccess`、2 回目は Blank でないので `kFormatExitFailure` |
| TU-75-10 | 存在しないイメージファイル | `run()` を呼ぶ | `kFormatExitFailure` で、エラーを `err` へ書き、ファイルを作らない |
| TU-75-11 | 開けないデバイス | `run()` を呼ぶ | `kFormatExitFailure` |
| TU-75-12 | 開けるがコマンドが失敗するデバイス | `run()` を呼ぶ | `kFormatExitFailure` |
| TU-75-13 | `argc` が 0 | `parse()` を呼ぶ | `kInvalidOption` |

## DiscFormatter

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-76-01 | Blank の BD-RE | `format()` の後にツリーを読む | `FORMAT UNIT` を 1 回発行し、ルートは子を持たない |
| TU-76-02 | Blank の BD-R | `format()` の後にツリーを読む | `FORMAT UNIT` を 1 回発行し、ルートは子を持たない |
| TU-76-03 | 物理フォーマット済みで何も記録していない BD-RE | `format()` を呼ぶ | `kInvalidOption` で、`FORMAT UNIT` を発行せず、何も記録しない |
| TU-76-04 | 論理フォーマット済みの BD-R と `force` | `format()` を呼ぶ | `kUnsupportedFormat` で、何も記録しない |
| TU-76-05 | 論理フォーマット済みの BD-RE | `format()` を呼ぶ | `kInvalidOption` で、何も記録しない |
| TU-76-06 | 論理フォーマット済みの BD-RE と `force` | `format()` を呼ぶ | 成功し、`FORMAT UNIT` を 1 回発行する |
| TU-76-07 | BD-ROM | `format()` を呼ぶ | `kUnsupportedFormat` で、何も記録しない |
| TU-76-08 | Descriptor Type 11b を返す BD-R | `format()` を呼ぶ | `kUnsupportedFormat` で、何も記録しない |
| TU-76-09 | クローズドセッションのある SRM-POW の BD-R | `format()` を呼ぶ | `kUnsupportedFormat` で、何も記録しない |
| TU-76-10 | `FORMAT UNIT` が失敗するデバイス | `format()` を呼ぶ | 失敗を返し、何も記録しない |
| TU-76-11 | 物理フォーマットの終わりに失敗するイメージ | `format()` を呼ぶ | `kDeviceIo` でセンスを持ち、何も記録しない |
| TU-76-12 | 待つ間に `REQUEST SENSE` が Unit Attention を返すデバイス | `format()` を呼ぶ | `kMediaChanged` で、何も記録しない |
| TU-76-13 | 待つ間に `REQUEST SENSE` が失敗するデバイス | `format()` を呼ぶ | 失敗を返し、何も記録しない |
| TU-76-14 | Test Unit Ready がメディアなしを返すデバイス | `format()` を呼ぶ | `kNoMedium` |
| TU-76-15 | イジェクト抑止が失敗するデバイス | `format()` を呼ぶ | 失敗を返し、何も記録しない |
| TU-76-19 | READ FORMAT CAPACITIES が失敗するデバイス | `format()` を呼ぶ | 失敗を返す |
| TU-76-20 | READ CAPACITY が失敗する物理フォーマット済みの BD-RE | `format()` を呼ぶ | `kInvalidOption` で、何も記録しない |
| TU-76-21 | READ CAPACITY が失敗する Blank の BD-RE | `format()` を呼ぶ | `FORMAT UNIT` の後に失敗を返し、何も記録しない |
| TU-76-22 | Blank の BD-RE と読めない乱数のファイル | `format()` を呼ぶ | `kDeviceIo` で、何も記録しない |
| TU-76-23 | WRITE(12) が失敗する Blank の BD-RE | `format()` を呼ぶ | 失敗を返し、イジェクト抑止を解く |
| TU-76-24 | イジェクト抑止の解除が失敗する Blank の BD-RE | `format()` を呼ぶ | 成功し、WARN のログを出す |
| TU-76-25 | 物理フォーマットの後も POW 機能が current でない BD-R | `format()` を呼ぶ | `kUnsupportedFormat` で、何も記録しない |
| TU-76-28 | Blank の BD-RE と端末 | `format()` を呼ぶ | 物理フォーマット、その進捗、論理フォーマット、完了の順に出る |
| TU-76-29 | 物理フォーマットだけがされている BD-R と `force` と端末 | `format()` を呼ぶ | 物理フォーマットの表示が出ない |
| TU-76-43 | LBA 16 の READ(10) が Medium Error を返す論理フォーマット済みの BD-RE と `force` | `format()` を呼ぶ | 成功し、`FORMAT UNIT` を 1 回発行し、READ(10) を発行しない |
| TU-76-46 | 物理フォーマットだけがされている BD-R | `format()` を呼ぶ | `kInvalidOption` で、何も記録しない |
| TU-76-47 | 物理フォーマットだけがされている BD-R と `force` | `format()` の後にツリーを読む | `FORMAT UNIT` を発行せず、ルートは子を持たない |
| TU-76-48 | トラックが 1 本で NWA が 0 でない BD-R と `force` | `format()` を呼ぶ | `kUnsupportedFormat` で、何も記録しない |
| TU-76-49 | トラックが 1 本で NWA が無効な BD-R と `force` | `format()` を呼ぶ | `kUnsupportedFormat` で、何も記録しない |
| TU-76-50 | READ DISC INFORMATION が失敗する物理フォーマット済みの BD-R と `force` | `format()` を呼ぶ | 失敗を返し、何も記録しない |
| TU-76-51 | READ TRACK INFORMATION が失敗する物理フォーマット済みの BD-R と `force` | `format()` を呼ぶ | 失敗を返し、何も記録しない |
| TU-76-52 | Descriptor Type 11b を返す BD-RE | `format()` を呼ぶ | `kInvalidOption` で、何も記録しない |
| TU-76-53 | Descriptor Type 11b を返す BD-RE と `force` | `format()` を呼ぶ | 成功し、`FORMAT UNIT` を 1 回発行する |
| TU-76-54 | READ FORMAT CAPACITIES が失敗する BD-RE と `force` | `format()` を呼ぶ | 成功し、READ FORMAT CAPACITIES を発行しない |
| TU-76-55 | 論理フォーマット済みの BD-R | `format()` を呼ぶ | `kUnsupportedFormat` で、何も記録しない |
| TU-76-56 | `FORMAT UNIT` の前だけ READ CAPACITY が失敗する BD-RE と `force` | `format()` を呼ぶ | 成功し、`FORMAT UNIT` を 1 回発行する |
| TU-76-57 | TEST UNIT READY が 3/31/00 を返す BD-RE と `force` | `format()` を呼ぶ | 成功し、`FORMAT UNIT` を 1 回発行する |
| TU-76-58 | TEST UNIT READY が 3/31/00 を返す BD-RE | `format()` を呼ぶ | `kDeviceIo` で、何も記録しない |
| TU-76-59 | TEST UNIT READY が 3/31/00 を返す BD-R と `force` | `format()` を呼ぶ | `kDeviceIo` で、`FORMAT UNIT` を発行せず、何も記録しない |
| TU-76-60 | TEST UNIT READY が 3/31/00 を返す BD-ROM と `force` | `format()` を呼ぶ | `kDeviceIo` でセンスを持ち、何も記録しない |
| TU-76-61 | TEST UNIT READY がメディアなしを返す BD-RE と `force` | `format()` を呼ぶ | `kNoMedium` |
| TU-76-62 | TEST UNIT READY がセンスの無い失敗を返す BD-RE と `force` | `format()` を呼ぶ | `kDeviceIo` で、何も記録しない |

## FormatProgress

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-77-01 | 端末 | `begin_physical()`、`begin_logical()`、`finish()` を呼ぶ | 段階と完了が標準出力に出て、ログに出ない |
| TU-77-02 | 端末で進捗 32768 | `report_physical()` を呼ぶ | `50%` を出す |
| TU-77-03 | 端末で同じ百分率の進捗を 2 回 | `report_physical()` を呼ぶ | 1 行だけ出す |
| TU-77-04 | 端末で進捗なし | `report_physical()` を呼ぶ | 何も出さない |
| TU-77-05 | 端末でない | すべてを呼ぶ | 標準出力に何も出さず、段階と完了を INFO のログに出す |
