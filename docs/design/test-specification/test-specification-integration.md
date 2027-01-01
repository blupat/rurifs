# テスト仕様書: 統合テスト

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
統合テスト（`tests/integration/`）の観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## 統合テスト

`tests/integration/` に置く。`DumpCli::run()` を境界とし、内部の部品を 1 つも
差し替えずに `ImageDeviceOpener` でイメージファイルを開くところから出力文字列までを一続きで通す。
対象は `image::ImageBuilder` が組み立てたイメージファイルであり、実ドライブは
要らない。

**構造化カバレッジの測定対象には含めない。** 測定は `tests/unit/` からのみ行う
(development-guidelines.md)。統合テストを含めると、単体で到達できない分岐が
測定上は覆われたことになってしまうため、実行ファイルの出力先も
`<build>/tests/integration` に分ける。

### rurifs-dump（ディレクトリツリー）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TI-01 | 既定の検証用イメージ | `--section=tree --format=text` で `run()` を呼ぶ | 0 を返し、ルート行・罫線付きの子 3 件・件数行・未記録参照の件数行を出力する |
| TI-02 | 同上 | `--section=tree --format=json` で `run()` を呼ぶ | 0 を返し、`file_set` と `tree`（ルートと子 3 件の属性）を出力する |
| TI-03 | File Set を置かないイメージ | `--section=tree` で `run()` を呼ぶ | 3 を返し、`No directory tree could be read.` と `FileSetDescriptor` の失敗を出力する |
| TI-04 | 既定の検証用イメージ | `--section=partition` で `run()` を呼ぶ | 0 を返し、`[Partition Maps]` を出力する。ツリーは歩かない |
| TI-05 | 同上 | `--section=fileset --format=json` で `run()` を呼ぶ | 0 を返し、`file_set` を出力する。`tree` キーは出さない |
| TI-06 | Metadata Partition Map と健全な Metadata File を持つイメージ | `--section=tree` で `run()` を呼ぶ | 0 を返し、ツリーを出力する（Metadata Partition の解決が走査の前段で成功する） |
| TI-07 | 同上 | `--section=partition` で `run()` を呼ぶ | 0 を返し、Metadata File / Mirror の ICB 位置と Duplicate Flag を出力する。Bitmap の行は出さない |
| TI-08 | Tag Checksum を破壊した Metadata File、健全な Mirror File | `--section=tree` で `run()` を呼ぶ | 3 を返すがツリーは出力する（Mirror File へフォールバックし、その事実を `[Parse failures]` に残す） |
| TI-09 | Metadata File と Mirror File の双方を破壊 | `--section=tree` で `run()` を呼ぶ | 3 を返し、`MetadataPartition` の失敗と `No directory tree could be read.` を出力する |

### rurifs-dump（Extended Attribute）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TI-10 | `*rurifs Linux XATTR` を Extended Attributes Space に持つファイルを持つイメージ | `--section=xattr --format=text` で `run()` を呼ぶ | 0 を返し、対象パス・生 EA・マッピング後の `user.foo` を出力する |
| TI-11 | 同上 | `--section=xattr --format=json` で `run()` を呼ぶ | 0 を返し、`xattr.targets[]` に `raw[]` と `mapped[]` を出力する |
| TI-12 | 同上 | Extended Attribute を持つファイルを指す `--path` と `--section=xattr` で `run()` を呼ぶ | 0 を返し、対象が 1 件だけになる |
| TI-13 | Extended Attribute を持たないファイルを指す `--path` | `--section=xattr` で `run()` を呼ぶ | 0 を返し、対象 1 件を属性 0 件として出力する |
| TI-14 | 存在しないパスを指す `--path` | `--section=xattr` で `run()` を呼ぶ | 1 を返し、stderr にパスが見つからない旨を出力する |
| TI-15 | Extended Attribute を持つファイルと持たないファイルを含むイメージ | `--section=xattr`（`--path` 無し） で `run()` を呼ぶ | 0 を返し、属性を持つファイルだけを並べ、走査したファイル数を出力する |
| TI-16 | 既定の検証用イメージ（Extended Attribute なし） | `--section=xattr` で `run()` を呼ぶ | 0 を返し、Extended Attribute を持つファイルが無い旨を出力する |
| TI-17 | Attribute Length を壊した EA を Extended Attributes Space に持つイメージ | `--section=xattr` で `run()` を呼ぶ | 3 を返し、`ExtendedAttribute` の失敗を出力する |
| TI-18 | 同上 | ディレクトリを指す `--path` と `--section=tree` で `run()` を呼ぶ | 0 を返し、そのディレクトリを根とする部分木だけを出力する |

### rurifs-dump（非対応フォーマットと媒体情報）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TI-19 | NSR02 も NSR03 も持たないイメージ | `--section=summary --format=json` で `run()` を呼ぶ | 3 を返し、`format_support.reason` が `not a UDF volume` になり、走査を打ち切った理由を `failures` に残す |
| TI-20 | Metadata Partition Map を持たないイメージ | `--section=summary` で `run()` を呼ぶ | 0 を返し、Metadata Partition が無い旨を出力する |
| TI-21 | 同上 | `--section=tree` で `run()` を呼ぶ | 0 を返し、ツリーを出力せず、非対応と判定した理由を出力する |
| TI-22 | Virtual Partition Map を持つイメージ | `--section=summary` で `run()` を呼ぶ | 0 を返し、非対応の理由 `virtual partition map (write-once UDF)` と `kind=virtual` の partition を出力する |
| TI-23 | AVDP を持たないイメージ | `--section=summary` で `run()` を呼ぶ | 3 を返し、`no anchor volume descriptor pointer found` を解析失敗として出力する |
| TI-24 | イメージファイルを対象にした実行 | `--section=summary --format=text` で `run()` を呼ぶ | 0 を返し、`Disc status : finalized` を出力し、`layers=` を出力しない |
| TI-25 | 同上 | `--section=summary --format=json` で `run()` を呼ぶ | 0 を返し、`media` に `layers` のキーが無い |
| TI-26 | Device Specification EA を持つキャラクタ型デバイスファイルを含むイメージ | `--section=tree --format=json` で `run()` を呼ぶ | 0 を返し、`kind` が `char_device`、`mode` が 6 桁 8 進数の `020000` になる |
| TI-27 | Sparable Partition Map を持つイメージ | `--section=summary` で `run()` を呼ぶ | 0 を返し、非対応の理由 `sparable partition map (sparing table)` と `kind=sparable` の partition を出力する |
| TI-28 | Metadata Partition を持つイメージ | `--section=tree --format=json` と `--section=summary --format=json` で `run()` を呼ぶ | `tree` では `statistics.metadata_extent_bytes` が Metadata File の記録済みの大きさになり、`summary` では 0 になる（`summary` は Metadata File を一括して読まない） |
