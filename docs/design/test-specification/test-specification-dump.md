# テスト仕様書: rurifs-dump

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
rurifs-dumpに属する対象クラスのユニットテストの観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## JsonWriter

`JsonWriter` はスコープ型 (`ObjectScope` / `ArrayScope`) で入れ物を開く。
閉じるのはスコープ型のデストラクタであり、`end_object()` / `end_array()` に
相当する API は無い（ADR A-22）。キーと値は `entry(key, value)` の 1 呼び出しで書く。

**出力の期待値は API の変更前後で変わらない。**シナリオの列だけが変わる。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-18-01 | 空のオブジェクト | `writer.object()` のスコープを開いてすぐ閉じる | `{}` を出力する |
| TU-18-02 | 空の配列 | `writer.array()` のスコープを開いてすぐ閉じる | `[]` を出力する |
| TU-18-03 | 1 組のキーと文字列値 | `entry("k", "v")` | `{"k":"v"}` を出力する |
| TU-18-04 | 2 組のキーと値 | `entry()` を 2 回呼ぶ | 要素間に `,` が入る |
| TU-18-05 | 入れ子のオブジェクトと配列 | `object(key)` / `array(key)` で入れ子のスコープを開く | 対応する括弧が正しく閉じる |
| TU-18-06 | `"` と `\` を含む文字列 | 出力する | `\"` と `\\` へエスケープされる |
| TU-18-07 | 制御文字 (0x00〜0x1F) を含む文字列 | 出力する | `\u00XX` 形式へエスケープされる |
| TU-18-08 | `\n` / `\t` / `\r` | 出力する | それぞれ短縮エスケープで出力される |
| TU-18-09 | `std::uint64_t` の最大値 | 出力する | 桁落ちせず 10 進で出力される |
| TU-18-10 | 負の `std::int64_t` | 出力する | 符号付きで出力される |
| TU-18-11 | `true` / `false` | 出力する | `true` / `false` を出力する |
| TU-18-12 | 値の無い要素 | `null_entry(key)` / `null_value()` | `null` を出力する |
| TU-18-13 | 配列内の値 | `ArrayScope::value()` を複数回呼ぶ | 値の間に `,` が入り、キーは付かない |
| TU-18-14 | UTF-8 のマルチバイト文字 | 出力する | 1 バイトずつ `\u00XX` へエスケープされる |
| TU-18-19 | 文字列リテラル (`const char*`) | `entry()` / `value()` に渡す | 文字列として出力する（`bool` へ解決されない） |
| TU-18-20 | 0x7F (DEL) を含む文字列 | 出力する | `\u007f` へエスケープされる |

> **TU-18-15〜18（`JsonWriterDeathTest` 4 件）を削除した。**
> 旧 API の 3 つの事前条件は、次のとおり検査点ごと無くなる。
>
> | 旧テスト | 旧 API での違反 | 新 API での扱い |
> |---|---|---|
> | TU-18-15 / TU-18-16 | 閉じ方の取り違え・多重の閉じ | `end_*` が無い。閉じるのは開いた型のデストラクタ |
> | TU-18-17 | 配列の中で `key()` | `ArrayScope` にキー付きの要素を書くメンバが無い（コンパイルエラー。`src/dump/json_writer.cpp` の `static_assert` が確かめる） |
> | TU-18-18 | キー無しでオブジェクト直下に値 | `ObjectScope` にキー無しの値を書くメンバが無い（同上） |
>
> **番号 TU-18-15〜18 は欠番とし、再利用しない。**
>
> **番号 TU-18-21〜23 は欠番とし、再利用しない。** スコープ型の API とコピー・ムーブ
> 禁止の検証は、型の制約として `src/dump/json_writer.cpp` の `static_assert` へ移した
> （[development-guidelines.md](../development-guidelines.md)「型の制約は `static_assert`
> で表明する」）。

## TextReporter

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-19-01 | `layout` を持つ `DumpResult`、`--section=summary` | `render()` を呼ぶ | デバイス・メディア・VRS・AVDP・VDS の各見出しを含む |
| TU-19-02 | 同上、`--section=vrs` | `render()` を呼ぶ | VRS の項目のみを出力する |
| TU-19-03 | 同上、`--section=anchor` | `render()` を呼ぶ | AVDP の位置と Main / Reserve VDS の位置を出力する |
| TU-19-04 | 同上、`--section=vds` | `render()` を呼ぶ | PVD / LVD / PD / LVID の各行を出力する |
| TU-19-05 | `layout` と `media` が `std::nullopt`、`--section=summary` | `render()` を呼ぶ | `Media       : (not read)` を出し、VRS・AVDP・VDS・Partition Map・File Set の各見出しの下に `(not read)` を出す |
| TU-19-06 | `failures` が非空 | `render()` を呼ぶ | `[Parse failures]` 節に位置・descriptor 名・エラー名・処置を出力する |
| TU-19-07 | `failures` が `truncated()` | `render()` を呼ぶ | 打ち切り件数を明示する |
| TU-19-08 | `color = true` | `render()` を呼ぶ | ANSI エスケープを含む |
| TU-19-09 | `color = false` | `render()` を呼ぶ | ANSI エスケープを含まない |
| TU-19-10 | `hexdump` を持つ `DumpOptions` | `render()` を呼ぶ | 16 バイトごとにオフセット・16 進・ASCII を出力する |
| TU-19-11 | hexdump の対象に非表示文字を含む | `render()` を呼ぶ | ASCII 欄で `.` に置換される |
| TU-19-12 | 出力全体 | 全バイトを検査する | すべて ASCII である（言語ポリシー） |
| TU-19-13 | LVID を持たない `layout` | `--section=vds` で `render()` | LVID 行を省略し、他の行は出力する |
| TU-19-14 | Partition Map に非対応種別を含む | `render()` を呼ぶ | 非対応である旨を付して列挙する |
| TU-19-15 | 生 EA 2 件とマッピング後の xattr 1 件を持つ `XattrTarget` 1 件 | `--section=xattr` で `render()` を呼ぶ | 対象パス・生 EA の属性種別と識別子・ xattr の名前と値の長さ・読み取り専用かを出力する |
| TU-19-16 | LVID の `integrity_type` が 0 / 1 / それ以外 | `render()` を呼ぶ | `open` / `close` / `unknown` を出力する |
| TU-19-17 | 範囲外の値を `PartitionMapKind` へキャスト | `render()` を呼ぶ | 非対応として列挙する |
| TU-19-18 | M2-b で解禁した区間（`partition` / `fileset` / `tree`）を持つ `DumpOptions` | `render()` を呼ぶ | 区間ごとに対応する見出し（またはツリー）を出力する |
| TU-19-19 | 範囲外の値を `Section` へキャスト | `render()` を呼ぶ | `unknown` として「利用できない区間」である旨を出力する |
| TU-19-20 | `recorded_range` を持つ `DumpResult`、`--section=summary` | `render()` を呼ぶ | `Recorded` 行に LRA と記録済み終端を出力する |
| TU-19-21 | `recorded_range` が `std::nullopt` | `render()` を呼ぶ | `Recorded` 行を出力しない |
| TU-19-22 | LRA が不明な `recorded_range` | `render()` を呼ぶ | 該当欄に `unknown` を出力する |
| TU-19-23 | Metadata Partition 1 件を持つ `layout`、`--section=partition` | `render()` を呼ぶ | `[Partition Maps]` に Metadata File / Mirror / Bitmap の ICB 位置、割り当て単位・整列単位、Duplicate Flag を出力する |
| TU-19-24 | Metadata Bitmap File ICB を持たない Metadata Partition | `render()` を呼ぶ | bitmap の行そのものを出力しない |
| TU-19-25 | `file_set` を持つ `DumpResult`、`--section=fileset` | `render()` を呼ぶ | `[File Set Descriptor]` に位置・ルート ICB 位置・識別子・File Set 番号を出力する |
| TU-19-26 | `file_set` が `std::nullopt` | `render()` を呼ぶ | 見出しを出したうえで `(not read)` と書く |
| TU-19-27 | ルートのみの `tree`、`--section=tree` | `render()` を呼ぶ | 行頭が `/ ` になり（ルートには `/` を重ねない）、種別・ino・アクセス権・件数の行を出力する |
| TU-19-28 | 入れ子のある `tree` | `render()` を呼ぶ | 末尾以外の子が `├── `、末尾の子が `└── `、孫が `│   ` の継続罫線で始まる |
| TU-19-29 | 隠しビットの立つ子 | `render()` を呼ぶ | 名前の後ろに `[hidden]` を付す |
| TU-19-30 | シンボリックリンクの子（リンク先あり） | `render()` を呼ぶ | 名前の後ろに `-> <リンク先>`、サイズ欄に `-` を出力する |
| TU-19-31 | エクステント 1 本のファイルと 2 本のファイル | `render()` を呼ぶ | 2 本以上のときだけ `extents=<n>` を出力する |
| TU-19-32 | サイズ 1023 / 1.5 MiB / 3.0 GiB / 2.0 TiB のファイル | `render()` を呼ぶ | 1 MiB 未満はバイト数、以上は単位付きで出力する |
| TU-19-33 | `FileKind` の全列挙値の子 | `render()` を呼ぶ | `dir` / `file` / `link` / `blk` / `chr` / `fifo` / `sock` / `?` を出力する |
| TU-19-34 | 制御文字を含む名前 | `render()` を呼ぶ | `\xNN` へエスケープする |
| TU-19-35 | 名前欄の幅を超える名前 | `render()` を呼ぶ | 欄を詰めきらず、種別欄との間に空白を 1 つ残す |
| TU-19-36 | uid / gid が `kUnsetOwnerId` の子 | `render()` を呼ぶ | `0644 -:-` の形で出力する |
| TU-19-37 | 解析失敗を持つ `DumpResult`、`--section=tree` | `render()` を呼ぶ | 件数行の末尾に `, <n> parse failures (see below)` を付す |
| TU-19-38 | `files_referencing_unrecorded` を持つ `DumpResult`、`--section=tree` | `render()` を呼ぶ | `<n> files reference unrecorded areas` を出力する |
| TU-19-39 | `DumpResult` の `files_referencing_unrecorded` が `std::nullopt`、`--section=tree` | `render()` を呼ぶ | 当該行を出力しない |
| TU-19-40 | `tree` が `std::nullopt`、`--section=tree` | `render()` を呼ぶ | `No directory tree could be read.` を出力する |
| TU-19-41 | サイズ欄の幅（9 桁）に収まらない表示になるファイル（1000.0 TiB） | `render()` を呼ぶ | 右寄せの詰め物を入れず、種別欄の直後にそのまま続けて書く |
| TU-19-42 | `mode` に種別ビットを含むノード（`0040755` / `0100644`） | `--section=tree` で `render()` を呼ぶ | 6 桁 8 進数（`040755` / `100644`）で出力する |
| TU-19-43 | `xattr` が `std::nullopt` の `DumpResult` | `--section=xattr` で `render()` を呼ぶ | 対象が無い旨の 1 行を出力し、クラッシュしない |
| TU-19-44 | `targets` が空で `scanned_files` が 5 の `XattrDump` | `--section=xattr` で `render()` を呼ぶ | 走査したファイル数を出力し、Extended Attribute を持つファイルが無い旨を出力する |
| TU-19-45 | マッピングされない生 EA だけを持つ `XattrTarget` | `--section=xattr` で `render()` を呼ぶ | 生 EA は出力し、xattr の一覧は空である旨を出力する |
| TU-19-46 | `format_support` が `kSupported` 以外の `DumpResult` | `--section=summary` で `render()` を呼ぶ | 非対応と判定した理由を 1 行出力する |
| TU-19-47 | `format_support` が `kSupported` の `DumpResult` | `--section=summary` で `render()` を呼ぶ | 非対応の行を出力しない |
| TU-19-49 | 32 バイトを超える値を持つ Extended Attribute | `--section=xattr` で `render()` を呼ぶ | 先頭 32 バイトだけを 16 進で出し、残りを `...` に畳む |
| TU-19-50 | `read_only` が真の Extended Attribute | `--section=xattr` で `render()` を呼ぶ | 値の前に `read-only` を出力する |
| TU-19-51 | 更新日時に無効の印が付いたノード | `--section=tree` を描画する | 更新日時の列が `-` になり、後続の列の位置がずれない |
| TU-19-52 | `format_support` が `kSupported` 以外 / `kSupported` で、`file_set`・`tree`・`xattr` が `std::nullopt` の `DumpResult` | `--section=fileset` / `tree` / `xattr` で `render()` を呼ぶ | `kSupported` 以外のときは区間の出力の前に非対応と判定した理由を 1 行出力し、`kSupported` のときは `Format` 行を出力しない |
| TU-19-53 | トラックの一覧を持つ `recorded_range`（LRA 有効のトラックと、LRA が不明でトラック全域が記録済みのトラック）、`--section=summary` | `render()` を呼ぶ | `Recorded` 行の後にトラックごとの行を出し、セッション番号・開始位置・LRA・記録済みの終わりを示す。LRA が不明なら `unknown`、全域なら `whole track` と書く |
| TU-19-54 | トラックの一覧が空の `recorded_range` | `render()` を呼ぶ | トラックの行を出さない |
| TU-19-55 | 記録済み範囲の外を指すノード（`refers_to_unrecorded` が真） | `render()` を呼ぶ | 名前の後ろに `[unrecorded]` を付す |
| TU-19-56 | `session` を持つ `DumpResult`、`--section=summary` | `render()` を呼ぶ | `Session     : <番号> (start=<開始位置>)` の行が出る |
| TU-19-57 | `session` を持たない `DumpResult`、`--section=summary` | `render()` を呼ぶ | `Session` の行を出さない |
| TU-19-58 | VRS だけが読めた `layout`、`--section=summary` | `render()` を呼ぶ | VRS の並びを出し、AVDP・VDS・Partition Map の見出しの下に `(not read)` を出す |
| TU-19-59 | AVDP が読めていない `layout`、Format が `kNoAnchor`、`--section=anchor` | `render()` を呼ぶ | Format 行（`not supported`）、AVDP の見出し、`(not read)` を出す |
| TU-19-60 | `media` を持ち `layout` が `std::nullopt`、`--section=summary` | `render()` を呼ぶ | `media` の種別・ブロック数・Disc status を出す |
| TU-19-61 | `annotated` を持つ `DumpResult`、`--hexdump --annotate` | `render()` を呼ぶ | `[Annotated dump]` の下に、ブロックごとに LBA と descriptor 名の行、フィールドごとに位置・バイト列・名前・値の行を出す。8 バイトより長いフィールドのバイト列は `...` で省く |
| TU-19-62 | descriptor でないブロックを含む `annotated` | `render()` を呼ぶ | そのブロックは問題の理由を示し、`--hexdump` と同じ形の 16 進の行で出す |
| TU-19-63 | LBA 2,097,808 からの `hexdump` | `render()` を呼ぶ | 行頭のオフセットが `100148000` と 9 桁で出る |
| TU-19-64 | 全ゼロのブロックを含む `annotated` | `render()` を呼ぶ | そのブロックは `(all zero)` とだけ出し、16 進の行を出さない |
| TU-19-65 | LBA 2,097,151 からの 1 ブロックの `hexdump`（最後の行のオフセットが `fffffff0`） | `render()` を呼ぶ | 行頭のオフセットが 8 桁で出る（桁数は最後の行のオフセットで決まり、データの終端位置では決まらない） |
| TU-19-66 | 値を持たない（無効な日時の）フィールドを含む `annotated` | `render()` を呼ぶ | そのフィールドの値を `(invalid)` と出す |
| TU-19-67 | 同じ LBA に offset 0 と offset 40 の 2 つの要素を持つ `annotated` | `render()` を呼ぶ | 2 つ目の見出しを `LBA <n> +0028: <種類>` とし、そのフィールドのバイト列をブロックの中の位置から出す |
| TU-19-68 | `--hexdump --annotate` で `annotated` が `std::nullopt` の `DumpResult` | `render()` を呼ぶ | `[Annotated dump]` の見出しの下に `  (not read)` を出し、`[Hex dump]` を出さない |
| TU-19-69 | `capacity` に回収不能 1,048,576・パディング 262,144・ファイル 4・エクステント合計 6・最大 3 を持つ `DumpResult`、`--section=capacity` | `render()` を呼ぶ | `[Capacity]` の下に回収不能とパディングのバイト数、エクステント数の平均 `1.50` と最大 `3`（ファイル 4 件）を出す |
| TU-19-70 | `capacity` が `std::nullopt` の `DumpResult`、`--section=capacity` | `render()` を呼ぶ | `[Capacity]` の下に `(BD-R only)` の 1 行だけを出す |
| TU-19-73 | `capacity` が `std::nullopt` で、媒体が BD-R の `DumpResult`、`--section=capacity` | `render()` を呼ぶ | `[Capacity]` の下に `(not read)` の 1 行だけを出す |
| TU-19-74 | `capacity` が `std::nullopt` で、`media` も `std::nullopt` の `DumpResult`、`--section=capacity` | `render()` を呼ぶ | `[Capacity]` の下に `(BD-R only)` の 1 行だけを出す |
| TU-19-71 | `capacity` のファイルが 0 件の `DumpResult`、`--section=capacity` | `render()` を呼ぶ | エクステント数の平均を `0.00` と出し、クラッシュしない |
| TU-19-72 | `capacity` を持つ `DumpResult`、`--section=summary` | `render()` を呼ぶ | `[Capacity]` を出さない |

> **番号 TU-19-48 は欠番とし、再利用しない。**層数の取得と READ DISC STRUCTURE の発行を削除した（functional-design-device.md「MediaInfo / identify_media」）。

## JsonReporter

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-20-01 | `layout` を持つ `DumpResult` | `render()` を呼ぶ | `schema_version` が 5 |
| TU-20-02 | イメージファイル対象 | `render()` を呼ぶ | `source.path` が対象パスで、`source` は `path` だけを持つ |
| TU-20-04 | `layout` を持つ | `render()` を呼ぶ | `media` に `type` / `total_blocks` / `disc_status` が出て、`layers` のキーは出ない |
| TU-20-05 | VRS を持つ | `render()` を呼ぶ | `volume_recognition_sequence` が `lba` / `identifier` の配列になる |
| TU-20-06 | AVDP を持つ | `render()` を呼ぶ | `anchors` に `lba` / `main_vds` / `reserve_vds` が出る |
| TU-20-07 | PVD を持つ | `render()` を呼ぶ | `primary_volume_descriptor` の `volume_set_identifier_hex` が小文字 16 進になる |
| TU-20-08 | Partition Map を持つ | `render()` を呼ぶ | `partition_maps` に `index` / `type` / `kind` / `supported` が出る |
| TU-20-09 | Virtual Partition Map を持つ | `render()` を呼ぶ | `supported` が `false` で、列挙自体は行われる |
| TU-20-10 | `failures` が非空 | `render()` を呼ぶ | `parse_failures` に `location` / `descriptor` / `error` / `action` が出る |
| TU-20-11 | `layout` と `media` が `std::nullopt` | `render()` を呼ぶ | `media` と区間のキーが `null` になり、`parse_failures` は出力される |
| TU-20-12 | `statistics` | `render()` を呼ぶ | `commands_issued` / `bytes_read` などが数値で出る |
| TU-20-13 | `--section=vrs` | `render()` を呼ぶ | 指定した節に対応するキーのみを出力する |
| TU-20-14 | 出力全体 | 括弧の対応を検査する | すべての `{` `[` が閉じている |
| TU-20-15 | 出力全体 | 全バイトを検査する | すべて ASCII である |
| TU-20-16 | `--hexdump` を指定 | `render()` を呼ぶ | `hexdump` に `lba` / `block_count` / `data_hex` が出る |
| TU-20-17 | `--hexdump` を指定しない | `render()` を呼ぶ | `hexdump` キーを出力しない |
| TU-20-18 | LVID を持たない `layout` | `--section=vds` で `render()` | `logical_volume_integrity` キーを `null` で出力する（鍵の有無で節の対象外と区別する） |
| TU-20-19 | `recorded_range` を持つ `DumpResult` | `render()` を呼ぶ | `recorded_range` に `lra` / `recorded_end` が数値で出て、`files_referencing_unrecorded` を持たない |
| TU-20-20 | `recorded_range` が `std::nullopt` | `render()` を呼ぶ | `recorded_range` キーを `null` で出力する |
| TU-20-21 | LRA が不明な `recorded_range` | `render()` を呼ぶ | `lra` が `null` になる |
| TU-20-22 | `statistics` | `render()` を呼ぶ | `unit_attention_retries` が数値で出る |
| TU-20-23 | `files_referencing_unrecorded` を持つ `DumpResult`、`--section=tree` | `render()` を呼ぶ | トップレベルの `files_referencing_unrecorded` に件数が数値で出る |
| TU-20-24 | Metadata Partition 1 件を持つ `layout`、`--section=partition` | `render()` を呼ぶ | `partition_maps` に `index` / `type` / `kind` / `supported` と、Metadata Partition の ICB 位置・割り当て単位・整列単位・`duplicate_flag` が出る |
| TU-20-25 | Metadata Bitmap File ICB を持たない Metadata Partition | `render()` を呼ぶ | `metadata_bitmap_icb` キーを出力しない |
| TU-20-26 | `layout` が `std::nullopt`、`--section=partition` | `render()` を呼ぶ | `partition_maps` を `null` で出力する |
| TU-20-27 | `--section=vrs` | `render()` を呼ぶ | `partition_maps` キーそのものを出力しない |
| TU-20-28 | `file_set` を持つ `DumpResult`、`--section=fileset` | `render()` を呼ぶ | `file_set` に位置・ルート ICB 位置・Logical Volume Identifier・File Set Identifier・番号が出る |
| TU-20-29 | `file_set` が `std::nullopt`、`--section=tree` | `render()` を呼ぶ | `file_set` を `null` で出力する（ツリーの起点であるため tree の区間でも出す） |
| TU-20-30 | `--section=vrs` | `render()` を呼ぶ | `file_set` キーそのものを出力しない |
| TU-20-31 | ルートのみの `tree`、`--section=tree` | `render()` を呼ぶ | `name` / `ino` / `kind` / `size` / `hidden` / `nlink` / `uid` / `gid` / `mode` / `blocks` / `has_named_streams` / `symlink_target` / `extents` / `extent_count` / `covered_length` / `extents_truncated` / `refers_to_unrecorded` / `children` が出る |
| TU-20-32 | 作成日時を持たないノード | `render()` を呼ぶ | `times` の `access` / `modify` / `attribute` が ISO 8601 (UTC)、`create` が `null` になる |
| TU-20-33 | 作成日時を持つノード | `render()` を呼ぶ | `times.create` に ISO 8601 (UTC) が出る |
| TU-20-34 | uid / gid が `kUnsetOwnerId` の子を持つ `tree` | `render()` を呼ぶ | `children` に子が並び、`uid` / `gid` が `null` になる |
| TU-20-35 | エクステント 2 本のファイルとシンボリックリンクを持つ `tree` | `render()` を呼ぶ | `extents` が `file_offset` / `length` / `partition` / `block` / `kind` の配列になり、`symlink_target` にリンク先が出る |
| TU-20-36 | `tree` が `std::nullopt` | `--section=tree` と `--section=summary` で `render()` を呼ぶ | `tree` の区間では `null`、それ以外の区間ではキーそのものを出力しない |
| TU-20-37 | 生 EA 2 件とマッピング後の xattr 1 件を持つ `XattrTarget` 1 件 | `--section=xattr` で `render()` を呼ぶ | `xattr.targets[]` に `path` / `ino` / `kind` / `raw[]` / `mapped[]` が出る |
| TU-20-38 | 同上 | 同上 | `raw[]` の各要素が `type` / `subtype` / `length` / `space` / `identifier` / `payload_length` / `payload_hex` を持つ |
| TU-20-39 | 同上 | 同上 | `mapped[]` の各要素が `name` / `value_length` / `value_hex`（16 進文字列） / `read_only` を持つ |
| TU-20-40 | `identifier` を持たない生 EA | `--section=xattr` で `render()` を呼ぶ | `identifier` が `null` になる |
| TU-20-41 | `xattr` が `std::nullopt` | `--section=xattr` と `--section=summary` で `render()` を呼ぶ | `xattr` の区間では `null`、それ以外の区間ではキーそのものを出力しない |
| TU-20-42 | `mode` に種別ビットを含むノード | `--section=tree` で `render()` を呼ぶ | `mode` が 6 桁 8 進数の文字列になる |
| TU-20-43 | `format_support` が `kSupported` 以外 / `kSupported` / `std::nullopt` | `render()` を呼ぶ | それぞれ理由の文字列 / `supported` / `null` を出力する |
| TU-20-45 | 更新日時に無効の印が付いたノード | `render()` を呼ぶ | `times` の `modify` が `null` になり、他の日時は ISO 8601 (UTC) のまま |
| TU-20-46 | 生成日時を持ち、生成日時に無効の印が付いたノード | `render()` を呼ぶ | `times` の `create` が `null` になる |
| TU-20-47 | トラックの一覧を持つ `recorded_range` | `render()` を呼ぶ | `recorded_range.tracks` に、トラックごとの `session`・`start`・`lra`・`recorded_end` を持つオブジェクトの配列が出る。不明な値は `null` になる |
| TU-20-48 | トラックの一覧が空の `recorded_range` | `render()` を呼ぶ | `recorded_range.tracks` が空配列になる |
| TU-20-49 | 記録済み範囲の外を指すノード（`refers_to_unrecorded` が真） | `render()` を呼ぶ | ノードの `refers_to_unrecorded` が `true` になる |
| TU-20-50 | `files_referencing_unrecorded` が `std::nullopt` の `DumpResult` | `--section=tree` と `--section=summary` で `render()` を呼ぶ | `tree` ではトップレベルに `null` で出て、`summary` ではキーを出さない |
| TU-20-51 | `session` を持つ / 持たない `DumpResult`、`--section=summary` | `render()` を呼ぶ | 前者は `session` に `number` と `start`、後者は `session` が `null` |
| TU-20-52 | `session` を持つ `DumpResult`、`--section=vds` | `render()` を呼ぶ | `session` のキーを出さない |
| TU-20-53 | `media` を持ち `layout` が `std::nullopt`、`--section=summary` | `render()` を呼ぶ | `media` に種別・状態・ブロック数が出る |
| TU-20-54 | VRS だけが読めた `layout`、`--section=summary` | `render()` を呼ぶ | `volume_recognition_sequence` に値が出て、`anchors`・`primary_volume_descriptor`・`partition_maps` が `null` になる |
| TU-20-55 | `annotated` を持つ `DumpResult`、`--hexdump --annotate` | `render()` を呼ぶ | `annotated` に `lba`・`descriptor`・`all_zero`・`problem`・`fields`（`offset`・`length`・`bytes_hex`・`name`・`value`）が出る |
| TU-20-56 | `--hexdump` だけ（`--annotate` なし） | `render()` を呼ぶ | `annotated` キーを出力しない |
| TU-20-57 | 値を持たない（無効な日時の）フィールドを含む `annotated` | `render()` を呼ぶ | そのフィールドの `value` が `null` |
| TU-20-58 | offset 40 の要素を持つ `annotated` | `render()` を呼ぶ | 要素の `offset` が 40 で、`bytes_hex` がブロックの中の位置のバイト列 |
| TU-20-59 | `--hexdump --annotate` で `annotated` が `std::nullopt` の `DumpResult` | `render()` を呼ぶ | `annotated` が `null` で出る |
| TU-20-60 | `capacity` に回収不能 1,048,576・パディング 262,144・ファイル 4・エクステント合計 6・最大 3 を持つ `DumpResult`、`--section=capacity` | `render()` を呼ぶ | `capacity` が `unrecoverable_bytes`・`padding_bytes`・`files`（4）・`extents`（6）・`extents_max`（3）を持つ。経路別の項目を持たない |
| TU-20-61 | `capacity` が `std::nullopt` の `DumpResult`、`--section=capacity` | `render()` を呼ぶ | `capacity` が `null` で出る |
| TU-20-62 | `capacity` を持つ `DumpResult`、`--section=summary` | `render()` を呼ぶ | `capacity` のキーを出さない |

> **番号 TU-20-03 は欠番とし、再利用しない。**`source.kind` を削除した。テスト用でないプログラムは対象がイメージかデバイスかを知らない（PRD F-06。architecture.md A-25）。

> **番号 TU-20-44 は欠番とし、再利用しない。**層数の取得と READ DISC STRUCTURE の発行を削除した（functional-design-device.md「MediaInfo / identify_media」）。

## Reporter（`Section` の名前変換）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-21-30 | `Section` の全列挙値 | `to_string()` を呼ぶ | CLI の指定名と同じ綴りの ASCII 文字列を返す |
| TU-21-115 | `Section` の全列挙値 | `to_string()` を呼ぶ | 綴りがすべて異なる |
| TU-21-31 | 範囲外の値を `Section` へキャスト | `to_string()` を呼ぶ | 既定の文字列 `unknown` を返す |
| TU-21-32 | `Section` の全列挙値の綴り | `parse_section()` を呼ぶ | 元の列挙値に戻る |
| TU-21-33 | 未知の綴り | `parse_section()` を呼ぶ | `std::nullopt` を返す |
| TU-21-37 | `PartitionMapKind` の全列挙値 | `is_mapped()` を呼ぶ | 物理 / メタデータのみ `true` を返す（Virtual / Sparable Partitionは非サポート） |
| TU-21-38 | 範囲外の値を `PartitionMapKind` へキャスト | `is_mapped()` を呼ぶ | `false` を返す |
| TU-21-39 | バイト列 `00 0f a0 ff` | `to_hex()` を呼ぶ | `000fa0ff` を返す（小文字・区切りなし） |
| TU-21-40 | 空のバイト列 | `to_hex()` を呼ぶ | 空文字列を返す |
| TU-21-41 | 値 `0x1234` と桁数 8 | `to_hex()` を呼ぶ | `00001234` を返す（上位はゼロ埋め） |
| TU-21-49 | `std::unique_ptr<Reporter>` で保持した `TextReporter` | `render()` 後に基底ポインタで破棄する | 派生の解体子が走る（基底の解体子が仮想である） |
| TU-21-55 | 値 `0644` / `0` / `07777` / `0100644` と桁数 4 | `to_octal()` を呼ぶ | `0644` / `0000` / `7777` / `0644` を返す（桁が足りなければ上位を捨てる） |
| TU-21-56 | 2024-06-01 10:05:09 UTC と 1900-01-02 00:00:00 UTC | `format_iso8601()` を呼ぶ | `2024-06-01T10:05:09Z` / `1900-01-02T00:00:00Z` を返す |
| TU-21-84 | 0000-01-01 00:00:00 UTC と 10000-01-01 00:00:00 UTC | `format_iso8601()` を呼ぶ | `0000-01-01T00:00:00Z` / `10000-01-01T00:00:00Z` を返す |
| TU-21-67 | 値 `0100644` / `0040755` と桁数 6 | `to_octal()` を呼ぶ | `100644` / `040755` を返す（種別ビットが落ちない） |

> **番号 TU-21-36 は欠番とし、再利用しない。**`TargetKind` を削除した（TU-20-03 と同じ理由）。

> **番号 TU-21-34 / TU-21-35 は欠番とし、再利用しない。**`is_supported()` は M2-c で
> 全区間が `true` を返すようになり、判定の役に立たなくなったため関数ごと削除した。
> 過去のコミットと作業記録に残る ID が別のテストを指すことを避ける。

> **番号 TU-21-68 / TU-21-69 は欠番とし、再利用しない。** `FormatSupport::to_string()`
> の全列挙値の網羅性・範囲外値の既定文字列は、`FormatSupport` 自身の観点である
> TU-42-14 / TU-42-15（[test-specification-udf.md](test-specification-udf.md)）が
> 検証済みである。DumpCli 側の Reporter は `to_string()` の戻り値をそのまま
> 埋め込むだけで値ごとの分岐を持たないため、DumpCli 層で同じ網羅を繰り返しても
> 新しい検証にならない。

## DumpCli

### parse

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-21-01 | `["rurifs-dump", "img"]` | `parse()` を呼ぶ | `target == "img"`、`section == kSummary`、`format == kText`、`exclusive == true` |
| TU-21-02 | `--format=json` | `parse()` を呼ぶ | `format == kJson` |
| TU-21-03 | `--format=xml` | `parse()` を呼ぶ | `kInvalidOption` を返し、`detail` に許容値を含む |
| TU-21-04 | `--section=vrs` / `anchor` / `vds` / `summary` / `partition` / `fileset` / `tree` / `xattr` / `capacity` | `parse()` を呼ぶ | 対応する `Section` になる |
| TU-21-05 | `--section=xattr` | `parse()` を呼ぶ | 拒否されず `section == kXattr` になる |
| TU-21-06 | `--section=bogus` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-07 | `--hexdump --lba=10 --count=2` | `parse()` を呼ぶ | `hexdump` に `lba == 10` / `count == 2` が入る |
| TU-21-08 | `--hexdump --lba=10` | `parse()` を呼ぶ | `count` が既定値 1 になる |
| TU-21-09 | `--hexdump`（`--lba` なし） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-10 | `--lba=10`（`--hexdump` なし） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-11 | `--lba=abc` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-12 | `--count=0` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-13 | `--no-exclusive` | `parse()` を呼ぶ | `exclusive == false` |
| TU-21-14 | 対象を指定しない | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-15 | 対象を 2 つ指定する | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-16 | 未知のオプション `--bogus` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-17 | `--help` | `parse()` を呼ぶ | ヘルプ要求として扱われ、使用法を出力して終了ステータス 0 になる |
| TU-21-18 | `--format` に値がない (`--format`) | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-42 | `--count` が 1 コマンドの転送上限を超える | `parse()` を呼ぶ | `kInvalidOption` を返す（I/O を発行しない） |
| TU-21-43 | 値を取らないオプションに値を付ける (`--hexdump=1`) | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-44 | `--count=2`（`--hexdump` なし） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-45 | 数値の後ろに余分な文字がある (`--lba=12x`) | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-50 | 数字で始まらない `--count=abc` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-70 | `--section=xattr --path=/BDMV/index.bdmv` | `parse()` を呼ぶ | `section == kXattr`、`path == "/BDMV/index.bdmv"` になる |
| TU-21-71 | `--section=tree --path=/BDMV` | `parse()` を呼ぶ | `section == kTree`、`path` が入る |
| TU-21-72 | `--section=vrs --path=/x` | `parse()` を呼ぶ | `kInvalidOption` を返し、`detail` に対応する区間名を含む |
| TU-21-73 | `--path=/x`（`--section` を省略。既定は `summary`） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-74 | `--path=/a --path=/b` | `parse()` を呼ぶ | 後の指定が残る（他の値付きオプションと同じ規則） |
| TU-21-75 | `--path`（値なし） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-76 | `--path=/BDMV --section=tree` の順で指定 | `parse()` を呼ぶ | 受理される（組み合わせの検査は全オプションを読み終えた後に行う） |
| TU-21-80 | `--section=tree --path=BDMV`（`/` で始まらない） | `parse()` を呼ぶ | `kInvalidOption` を返し、`detail` に絶対パスである必要を含む |
| TU-21-87 | `--session=2` | `parse()` を呼ぶ | `session == 2` |
| TU-21-88 | `--session=0` / `--session=65536` / `--session=x` | `parse()` を呼ぶ | いずれも `kInvalidOption` を返す |
| TU-21-89 | `--hexdump --lba=0 --session=1` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-102 | `--annotate`（`--hexdump` なし） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-103 | `--hexdump --annotate --lba=256` | `parse()` を呼ぶ | `HexdumpRequest` の `annotate` が真になる |
| TU-21-109 | `-h` | `parse()` を呼ぶ | 対象なしで成功し、ヘルプの要求が立つ |
| TU-21-110 | `--version` / `-V` | `parse()` を呼ぶ | 対象なしで成功し、版の要求が立つ |
| TU-21-111 | `--version --section=bogus` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-21-114 | `-V --section=tree img` | `parse()` を呼ぶ | 成功し、版の要求が立つ（ほかの正しいオプション・対象と一緒でもよい） |
| TU-21-119 | `--section=capacity --path=/` | `parse()` を呼ぶ | `kInvalidOption` を返す |

### write_usage / write_version

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-21-112 | 引数なし | `write_usage()` を呼ぶ | `-h, --help` と `-V, --version` の行、使い方の 2 行目を含む |
| TU-21-113 | 引数なし | `write_version()` を呼ぶ | `rurifs-dump <CMake の版>` の 1 行 |

### 色付けの決定

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-21-19 | TTY かつ `NO_COLOR` 未設定かつ `--format=text` | 色付け判定を行う | `true` |
| TU-21-20 | TTY かつ `NO_COLOR` 設定済み | 色付け判定を行う | `false` |
| TU-21-21 | 非 TTY | 色付け判定を行う | `false` |
| TU-21-22 | `--format=json` | 色付け判定を行う | 常に `false` |

> **番号 TU-21-46 / TU-21-116 は欠番とし、再利用しない。**`is_block_device_path()` を削除した。対象を開く `DeviceOpener` が実装ごとに開き方を決め、`DumpCli` は対象の種別を判定しない（PRD F-06。architecture.md A-25）。

### run

イメージファイルを対象にする行は `ImageDeviceOpener` を、デバイスノードを対象にする行は `FakeSystemCalls` を渡した `ScsiDeviceOpener` を `DumpCli` へ渡す。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-21-23 | 正常なイメージファイル、`--section=vds` | `run()` を呼ぶ | 0 を返し、VDS の内容を出力する |
| TU-21-24 | 破損した descriptor を含むイメージ | `run()` を呼ぶ | 3 を返し、失敗箇所を出力に含む |
| TU-21-25 | 存在しないファイル | `run()` を呼ぶ | 1 を返し、stderr にメッセージを出す |
| TU-21-26 | 空ファイル（0 バイト） | `run()` を呼ぶ | 3 を返し、解析できなかった旨を出力する |
| TU-21-27 | `--format=json` の正常イメージ | `run()` を呼ぶ | 0 を返し、JSON を出力する |
| TU-21-28 | `--hexdump --lba=0` の正常イメージ | `run()` を呼ぶ | 0 を返し、16 進ダンプを出力する |
| TU-21-29 | `--hexdump` で範囲外 LBA | `run()` を呼ぶ | 3 を返し、読み出し失敗を記録する |
| TU-21-47 | `FakeSystemCalls` を渡した `ScsiDeviceOpener` | `run()` を呼ぶ | `ScsiOpticalDevice` 経由で読み、3 を返す |
| TU-21-48 | デバイスノードを開けない (`open` が -1) | `run()` を呼ぶ | 1 を返し、stderr にメッセージを出す |
| TU-21-51 | 正常なイメージ、`--section=summary` | `run()` を呼ぶ | 0 を返し、`Media` 行に識別した種別と状態を出力する |
| TU-21-52 | 正常なイメージ、`--section=summary` | `run()` を呼ぶ | 0 を返し、`Recorded` 行に記録済み終端を出力する |
| TU-21-53 | すべての SCSI コマンドがゼロを返すデバイスノード、`--format=json` | `run()` を呼ぶ | ボリュームを解析できなくても `recorded_range` を出力する（媒体の走査とボリュームの走査は別である） |
| TU-21-54 | READ TRACK INFORMATION だけが失敗するデバイスノード、`--format=json` | `run()` を呼ぶ | 走査を続け、`recorded_range` が `null` になる |
| TU-21-57 | 正常なイメージ、`--section=fileset` | `run()` を呼ぶ | 0 を返し、`[File Set Descriptor]` とルートディレクトリ ICB の位置を出力する |
| TU-21-58 | 正常なイメージ、`--section=partition` | `run()` を呼ぶ | 0 を返し、`[Partition Maps]` を出力する |
| TU-21-59 | 正常なイメージ、`--section=tree` | `run()` を呼ぶ | 0 を返し、ルート直下のファイル名・ディレクトリ名と件数行を出力する |
| TU-21-60 | File Set を置かないイメージ、`--section=tree` | `run()` を呼ぶ | 3 を返し、`FileSetDescriptor` の失敗と `No directory tree could be read.` を出力する |
| TU-21-78 | 存在しないパスを指す `--path` | `run()` を呼ぶ | 1 を返し、stderr にパスが見つからない旨を書く |
| TU-21-79 | 非対応と判定されるイメージ（Metadata Partition を持たない） | `--section=tree` で `run()` を呼ぶ | 0 を返し、File Set の読み出しを行わずツリーを空にし、非対応と判定した理由を出力する（`ParseFailureLog` は空のまま） |
| TU-21-85 | SRM-POW の BD-R として 2 トラックを答えるドライブ、`--section=summary --format=json` | `run()` を呼ぶ | `recorded_range.tracks` に 2 トラックの値が出る |
| TU-21-86 | 仮想ディスクイメージ、`--section=tree --format=json` | `run()` を呼ぶ | `statistics.chunk_bytes` が 1 MiB（1048576）になる |
| TU-21-90 | SRM-POW の BD-R として 2 つのクローズドセッションを答えるドライブ、`--section=summary --format=json` | `run()` を呼ぶ | `session` がセッション 2 とその開始位置になり、`anchors` の先頭がセッション 2 の S+256 になる |
| TU-21-91 | 同上、`--session=1` | `run()` を呼ぶ | `session` がセッション 1 になり、`anchors` の先頭が 256 になる |
| TU-21-92 | 同上、`--session=3` | `run()` を呼ぶ | 1 を返し、stderr にセッションが無い旨を書く |
| TU-21-93 | 正常なイメージ（セッションの一覧を持たない）、`--section=summary` | `run()` を呼ぶ | 0 を返し、READ TRACK INFORMATION で得た `Session     : 1 (start=0)` の行を出す |
| TU-21-94 | BD-RE として答え、READ TRACK INFORMATION だけが失敗するドライブ、`--section=summary --format=json` | `run()` を呼ぶ | 3 を返し、`session` が `null` になり、`Session` の解析失敗を記録する |
| TU-21-95 | 正常なイメージ、`--session=1` / `--session=2` | `run()` を呼ぶ | 前者は 0 を返し、後者は 1 を返す |
| TU-21-96 | SRM-POW の 2 つのクローズドセッションのうち、セッション 2 に VRS が無い偽ドライブ | `--section=summary --format=json` で `run()` を呼ぶ | 終了ステータス 3、`session` がセッション 1、`parse_failures` に `VolumeLayout` の記録 |
| TU-21-97 | SRM-POW の 2 つのクローズドセッションを答え、READ TRACK INFORMATION だけが失敗する偽ドライブ | `--session=2` で `run()` を呼ぶ | 終了ステータス 1、標準エラーにセッションの一覧を読めなかった理由が出て、`no such session` は出ない |
| TU-21-98 | ブランクの媒体（Disc Status が空）を答える偽ドライブ | `--section=summary` で `run()` を呼ぶ | 終了ステータス 3。テキストに Media・Disc status・Format（blank medium）・Session を出し、VRS の見出しの下に `(not read)` を出す。JSON の `media` に値が出る |
| TU-21-117 | Current Profile が 0010h（DVD-ROM）を答える偽ドライブ | `--section=summary` で `run()` を呼ぶ | 終了ステータス 3。テキストに `Media       : DVD` と `Format      : not supported (not a Blu-ray disc)` を出し、VRS 以降を `(not read)` と出す |
| TU-21-118 | 書式の誤った状態のファイルを隣に置いたイメージ | `run()` を呼ぶ | 終了ステータス 1、標準エラーに `device_io` が出る（状態のファイルを読んで開く） |
| TU-21-99 | VRS を持ち AVDP を持たないイメージ | `--section=vrs`、`--section=anchor --format=json` で `run()` を呼ぶ | どちらも終了ステータス 3。`vrs` は VRS の並びを出し、JSON の `anchors` は `null`、`format_support` の理由は AVDP が無いこと |
| TU-21-100 | VDS を持たないイメージ（AVDP は読める） | `--section=summary --format=json` で `run()` を呼ぶ | 終了ステータス 3。`anchors` に値が出て、`primary_volume_descriptor` は `null`、`format_support` は `null`（判定しない） |
| TU-21-101 | READ(10) がすべて失敗する偽ドライブ（VRS を読み終えられない） | `--section=summary --format=json` で `run()` を呼ぶ | 終了ステータス 3。`volume_recognition_sequence` が `null`、`format_support` が `null`（判定しない） |
| TU-21-104 | 既定のイメージに `--hexdump --annotate --lba=256` | `run()` を呼ぶ | 終了ステータス 0。AVDP のフィールドの行が出る |
| TU-21-105 | 既定のイメージに `--hexdump --annotate --lba=16 --count=2`（VRS のブロック） | `run()` を呼ぶ | 終了ステータス 3。descriptor でないブロックの理由が出て、`parse_failures` に記録される |
| TU-21-106 | 256 の AVDP の CRC を壊したイメージに `--hexdump --annotate --lba=256` | `run()` を呼ぶ | 終了ステータス 3。フィールドの行が出て、`parse_failures` にその descriptor 名で記録される |
| TU-21-107 | 既定のイメージの外の LBA に `--hexdump --annotate` | `run()` を呼ぶ | 終了ステータス 3。`[Annotated dump]` の下に `(not read)` が出る |
| TU-21-108 | 既定のイメージの LBA 94（ルートの中身）の 2 つ目の FID の名前を壊した（タグと CRC は合う）イメージに `--hexdump --annotate --lba=94` | `run()` を呼ぶ | 終了ステータス 3。`parse_failures` に `FileIdentifierDescriptor` で記録され、3 つ目の FID の名前 `"DIR"` が出る |
| TU-21-120 | 論理フォーマットを終えた仮想 BD-R に、ファイルを書いて書き換えたもの。`--section=capacity --format=json` | `run()` を呼ぶ | 終了ステータス 0。`capacity` の回収不能が、書き換え前の領域の ECC ブロックの分以上になる |
| TU-21-121 | 論理フォーマットした仮想 BD-R のファイルに 5,000 バイトを書いたもの | `run()` を呼ぶ | `capacity` のパディングが書く前より、そのファイルの使っていない論理ブロック（29 個）の分以上増え、ファイルが 1 つになる |
| TU-21-122 | 論理フォーマットを終えた直後の仮想 BD-R | `run()` を呼ぶ | `capacity` の回収不能が 0。パディングは、Metadata File・Mirror の File Entry の ECC ブロックの残り（31 論理ブロック × 2）のバイト数 |
| TU-21-123 | 既定の検証用イメージ（BD-RE）に `--section=capacity --format=json` | `run()` を呼ぶ | 終了ステータス 0。`capacity` が `null`。発行したコマンドの数が、`--section=fileset` より少ない（File Set を読まない） |
| TU-21-124 | READ TRACK INFORMATION が失敗する BD-R に `--section=capacity` | `run()` を呼ぶ | 終了ステータス 3。`CapacityRange` の失敗が記録され、`capacity` を持たない |
| TU-21-125 | 仮想 BD-R に、ファイルを書いて `PUNCH_HOLE` で一部を穴にしたもの。`--section=capacity` | `run()` を呼ぶ | 回収不能が、穴にした ECC ブロックの分以上増える（記録で上書きした分も増える） |

### collect_file_tree

`run()` からは既定の設定でしか対象を開けないため、転送単位・Metadata Partition・
ツリー構築の失敗経路は `collect_file_tree()` を直接呼んで作る。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-21-61 | 1 コマンドの転送上限が ECC ブロック（64 KiB）に満たないデバイス | `collect_file_tree()` を呼ぶ | `TransferUnit` の失敗が記録され、`file_set` も `tree` も持たない |
| TU-21-62 | Metadata File / Mirror File のどちらの ICB も descriptor ではない位置を指す Metadata Partition | `collect_file_tree()` を呼ぶ | `MetadataPartition` の失敗が記録され、`file_set` を持たない |
| TU-21-63 | 正常なイメージ、`Section::kFileSet` | `collect_file_tree()` を呼ぶ | `file_set` だけを読み、`tree` は持たない（ツリーの走査は要求された区間でのみ行う） |
| TU-21-64 | `recorded_range` を持つ `DumpResult` | `collect_file_tree()` を呼ぶ | `DumpResult` の `files_referencing_unrecorded` が値を持つ（数えるのはデバイスの記録済み範囲であり、検証用イメージのエクステントはその中にあるため 0 件） |
| TU-21-65 | ルートディレクトリの File Entry の Tag Checksum を壊したイメージ | `collect_file_tree()` を呼ぶ | `file_set` は読めるが `DirectoryTree` の失敗が記録され、`tree` を持たない |
| TU-21-66 | `recorded_range` を持たない `DumpResult` | `collect_file_tree()` を呼ぶ | ツリーを構築でき、ルートの子が 3 件になり、`files_referencing_unrecorded` は `std::nullopt` のまま（範囲が無いため数えない） |
| TU-21-77 | `--section=xattr` を指定した `DumpOptions` | `collect_file_tree()` を呼ぶ | ツリーを構築する（`kTree` と同じ経路を通る） |
| TU-21-81 | `--section=xattr --path=<通常ファイル>` | `collect_file_tree()` を呼ぶ | `scanned_files` が 1 になり、Extended Attribute を持たなくても対象として出す |
| TU-21-82 | `--section=tree --path=<サブディレクトリ>` | `collect_file_tree()` を呼ぶ | `tree` の根の名前が指定したパスになる |
| TU-21-83 | 媒体上に無い `--path`、`kTree` と `kXattr` | `collect_file_tree()` を呼ぶ | どちらも `kNotFound` を返し、`detail` にパスを含む |
| TU-21-126 | `capacity_range` を渡さない `FileTreeInputs`、`kCapacity` | `collect_file_tree()` を呼ぶ | `capacity` を持たない |
| TU-21-127 | `--format=json --journal=/tmp/j` | `parse()` を呼ぶ | `journal` が `/tmp/j`、`format` が `kJson` |
| TU-21-128 | `--journal=/tmp/j /dev/sr0` | `parse()` を呼ぶ | `kInvalidOption`（対象を取らない） |
| TU-21-129 | `--journal=/tmp/j --section=tree` | `parse()` を呼ぶ | `kInvalidOption`（`--format` のほかと併せない） |
| TU-21-130 | `--journal=` | `parse()` を呼ぶ | `kInvalidOption` |
| TU-21-131 | 無いジャーナルのディレクトリを指す `journal` | `run()` を呼ぶ | デバイスを開かずに終了ステータス 1 |
| TU-21-132 | 引数なし | `write_usage()` を呼ぶ | `--journal=<dir>` の行を含む |

## annotate_block（descriptor のフィールドの解釈）

`--hexdump --annotate` が、ブロックの中の descriptor（File Identifier Descriptor なら続く File Identifier Descriptor も）を解釈し、フィールドごとの位置・長さ・名前・解釈した値を返すテストである。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-62-01 | AVDP のブロック | `annotate_block()` を呼ぶ | descriptor 名が AVDP で、問題が無い。Tag Identifier（位置 0、長さ 2、値 2）と Main VDS（位置 16、長さ 8、値 `length=32768 location=32`）のフィールドがある。Tag Checksum と Descriptor CRC の値は一致を示す |
| TU-62-02 | LVID のブロック（Partition 2 つ） | `annotate_block()` を呼ぶ | Number of Files と Number of Directories のフィールドが、Implementation Use の中の位置にあり、記録した値を持つ |
| TU-62-03 | タグの checksum が合わないブロック | `annotate_block()` を呼ぶ | descriptor 名が無く、フィールドが無く、問題として理由を持つ |
| TU-62-04 | 全ゼロのブロック | `annotate_block()` を呼ぶ | `all_zero` が立ち、descriptor 名・フィールド・問題を持たない |
| TU-62-05 | 本文の CRC だけが合わない AVDP のブロック | `annotate_block()` を呼ぶ | descriptor 名とフィールドを持ち、問題として CRC の不一致を持つ。Descriptor CRC のフィールドの値が不一致を示す |
| TU-62-06 | File Entry のブロック | `annotate_block()` を呼ぶ | ICB Tag の File Type と Information Length のフィールドがあり、決まった部分の後ろが 1 つの「残り」のフィールドになる |
| TU-62-07 | 20 種類の Tag Identifier それぞれについて、タグだけが正しいブロック | `annotate_block()` を呼ぶ | どの種類も descriptor 名を持ち、フィールドが位置 0 から隙間も重なりも無く並び、ブロックの外へ出ない |
| TU-62-08 | 記録されていない Tag Identifier（タグの checksum は合う） | `annotate_block()` を呼ぶ | descriptor 名とフィールドが無く、問題として未知の種類であることを持つ |
| TU-62-09 | Descriptor CRC Length がブロックを超えるタグ | `annotate_block()` を呼ぶ | Descriptor CRC のフィールドの値が、CRC の対象がブロックを超えることを示す |
| TU-62-10 | dstring の圧縮 ID が不正な Primary Volume Descriptor | `annotate_block()` を呼ぶ | そのフィールドの値が、dstring として解釈できないことを示す |
| TU-62-11 | 決まった部分の途中で終わる短いブロック（300 バイトの AVDP） | `annotate_block()` を呼ぶ | ブロックに収まらないフィールドは出さず、収まった最後のフィールドの後ろを 1 つの「残り」のフィールドにする |
| TU-62-12 | 決まった部分とちょうど同じ長さのブロック（512 バイトの AVDP） | `annotate_block()` を呼ぶ | 「残り」のフィールドを出さない |
| TU-62-13 | 16 バイトより短く、全ゼロでないブロック | `annotate_block()` を呼ぶ | descriptor 名とフィールドが無く、問題としてタグより短いことを持つ |
| TU-62-14 | LVID の先頭 40・74・76 バイトだけのブロック（Number of Partitions の手前で終わる・途中で終わる・直後で終わる） | `annotate_block()` を呼ぶ | Free Space Table 以降のフィールドを出さず、どのフィールドもブロックの外へ出ない |
| TU-62-15 | Tag Location に partition 内の論理ブロック番号 0 を記録した、LBA 92 の File Set Descriptor | `annotate_block()` を呼ぶ | 問題を持たない（ファイル構造の descriptor は、記録された Tag Location で照合する） |
| TU-62-16 | File Set Descriptor と Logical Volume Descriptor のブロック | `annotate_block()` を呼ぶ | 時刻を `2026-08-29T12:00:00Z`、long_ad を `length=2048 lbn=1 partition=1`、dstring を `"RURIFS TEST FILE SET"`、regid を `"*OSTA UDF Compliant"` の形で値に持つ |
| TU-62-17 | 4 つの FID を持つディレクトリの中身のブロック | `annotate_block()` を呼ぶ | offset 0・40・88・132 の 4 つの要素を返し、2 つ目の File Identifier の値が `"FILE.TXT"`。「残り」のフィールドは最後の要素にだけある |
| TU-62-18 | FID の後ろが全ゼロのブロック | `annotate_block()` を呼ぶ | 要素を 1 つだけ返し、問題を持たない（全ゼロの部分は要素にも問題にもしない） |
| TU-62-19 | Descriptor CRC が合わない FID | `annotate_block()` を呼ぶ | 要素を 1 つだけ返し、問題として CRC の不一致を持つ（記録長を求められないため次へ進まない） |
| TU-62-20 | FID の後ろに別の種類の descriptor（タグは正しい）があるブロック | `annotate_block()` を呼ぶ | FID の要素だけを返し、別の種類の descriptor は要素にも問題にもしない |
| TU-62-21 | File Identifier の圧縮 ID が不正な FID | `annotate_block()` を呼ぶ | File Identifier の値が、名前として解釈できないことを示す |
| TU-62-22 | 時差 +540 分の日時を持つ File Entry | `annotate_block()` を呼ぶ | 日時の値が UTC に直した `2026-08-29T03:00:00Z` |
| TU-62-23 | 月が 13 の日時を持つ File Entry | `annotate_block()` を呼ぶ | 日時のフィールドが値を持たない |
| TU-62-24 | 最後の FID がブロックの終わりで切れているブロック（ディレクトリが次のブロックへ続く） | `annotate_block()` を呼ぶ | 切れた FID を要素にも問題にもせず、その手前の FID までを返す |
| TU-62-25 | 2 つ目の FID の Descriptor CRC が合わないブロック | `annotate_block()` を呼ぶ | 要素を 1 つだけ返し、問題を持たない |
| TU-62-26 | 2 つ目の FID の File Identifier の圧縮 ID が不正（タグと CRC は合う）な、3 つの FID を持つブロック | `annotate_block()` を呼ぶ | 3 つの要素を返し、2 つ目が問題を持ち、3 つ目の File Identifier が解釈される |
| TU-62-27 | 2 つ目の FID の CRC の対象はブロックに収まるが、4 バイト境界までの記録長がブロックの終わりを越える短いブロック | `annotate_block()` を呼ぶ | 要素を 1 つだけ返す |

## TreeView（表示用ツリーへの変換）

`MetadataTree` を `rurifs-dump` の表示用の値 (`TreeNode`) へ写す
`build_tree_view()` のテストである。`Reporter` 系がファイルシステムレイヤーの型に
触れないための境界であり (F-11)、ここでの変換が唯一の接点になる。

未記録領域を参照するファイルの件数もここで数える。記録済み終端が分かっている
ときだけ数え、1 ファイルにいくつ該当エクステントがあっても 1 件と数える。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-37-01 | ルートのみの `MetadataTree` | `build_tree_view()` を呼ぶ | ルートの名前が `/`、ino がルートの ino になる |
| TU-37-02 | ルートを持たない `MetadataTree` | `build_tree_view()` を呼ぶ | 空のノードが返り、クラッシュしない |
| TU-37-03 | 隠しビットの立つ子 1 件 | `build_tree_view()` を呼ぶ | 子の名前と隠しフラグがそのまま写る |
| TU-37-04 | uid / gid / mode / nlink / 名前付きストリーム / `covered_length` を設定したノード | `build_tree_view()` を呼ぶ | すべて同じ値が写り、`covered_length < size` のとき `extents_truncated` が真になる |
| TU-37-05 | エクステント 2 本を持つ通常ファイル | `build_tree_view()` を呼ぶ | `extents` に同じ順序で写り、`file_offset` が積算される |
| TU-37-06 | シンボリックリンク | `build_tree_view()` を呼ぶ | `symlink_target` にリンク先が写る |
| TU-37-07 | immediate allocation のファイル | `build_tree_view()` を呼ぶ | `extents` が空になる（ディスク上の位置を持たないため） |
| TU-37-08 | 記録済み範囲の外を指すエクステントを持つファイル | `build_tree_view()` を呼ぶ | `files_referencing_unrecorded` が 1 になる |
| TU-37-09 | 記録済み範囲を渡さない | `build_tree_view()` を呼ぶ | 件数を数えない（`files_referencing_unrecorded` が 0） |
| TU-37-10 | `kNotRecorded` / `kNotAllocated` のエクステントだけを持つファイル | `build_tree_view()` を呼ぶ | 媒体上の位置を持たないため数えない |
| TU-37-11 | 存在しない Partition Reference Number を指すエクステント | `build_tree_view()` を呼ぶ | 物理位置に写せないため数えない |
| TU-37-12 | 記録済み終端より後ろを指すエクステントを 2 本持つファイル | `build_tree_view()` を呼ぶ | 件数は 1 になる（ファイル単位で数える） |
| TU-37-13 | 子として登録された ino のノードが `MetadataTree` に無い | `build_tree_view()` を呼ぶ | その子だけを飛ばし、他の子は写る |
| TU-37-14 | 祖先の ino へ戻る子 | `build_tree_view()` を呼ぶ | その枝で打ち切る（無限に降りない） |

`--path` が指すノードを引く `resolve_path()`、部分木だけを写す
`build_tree_view()` の多重定義、Extended Attribute を写す `build_xattr_target()` /
`build_xattr_dump()` も同じファイルに置く。`MetadataTree` を直接組み立てられる
このテストからしか、子の ino に対応するノードが無い場合や循環した木を与えられない
ためである。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-37-15 | 子と孫を持つ `MetadataTree` | `resolve_path()` に `"/dir/file"` を渡す | 孫のノードが返る |
| TU-37-16 | 任意の `MetadataTree` | `resolve_path()` に `"/"` を渡す | ルート自身が返る |
| TU-37-17 | 子を持つ `MetadataTree` | `resolve_path()` に `"//dir//"` を渡す | 連続する `/` と末尾の `/` を無視し、`"/dir"` と同じノードが返る |
| TU-37-18 | 子を持つ `MetadataTree` | `resolve_path()` に存在しない名前を渡す | nullptr が返る |
| TU-37-19 | 子として登録された ino のノードが無い `MetadataTree` | `resolve_path()` にその子を含むパスを渡す | nullptr が返る（ノードを引けないため） |
| TU-37-20 | ルートを持たない `MetadataTree` | `resolve_path()` に `"/dir"` を渡す | nullptr が返る |
| TU-37-21 | 子を 2 件持つディレクトリ | 部分木の `build_tree_view()` にその子の 1 つを根として渡す | 根の名前が渡した名前になり、もう一方の子は現れない |
| TU-37-22 | 記録済み範囲の外を指すエクステントが部分木の外にだけある | 部分木の `build_tree_view()` を呼ぶ | `files_referencing_unrecorded` が 0 になる（部分木の中だけを数える） |
| TU-37-23 | Extended Attribute を持たないノード | `build_xattr_target()` を呼ぶ | `path` / `ino` / `kind` が写り、`raw` と `mapped` が空になる |
| TU-37-24 | File Entry に embedded された Extended Attributes Space と Extended Attribute ICB が指す Extended Attributes Space の双方に属性を持つノード | `build_xattr_target()` を呼ぶ | 双方の属性が `raw` に入り、`space` が由来を区別する |
| TU-37-25 | マッピングできる属性を持つノード | `build_xattr_target()` を呼ぶ | `mapped` に xattr 名と値が入る |
| TU-37-26 | 解析に失敗する Extended Attributes Space を持つノード | `build_xattr_target()` を呼ぶ | 例外を送出せず、解析できた分だけが `raw` に入る |
| TU-37-27 | Extended Attribute を持つファイルと持たないファイルが 1 件ずつある木 | `build_xattr_dump()` を呼ぶ | `targets` は持つファイルの 1 件だけ、`scanned_files` は 2 になる |
| TU-37-28 | 同じ ino を 2 つの名前で参照する木（ハードリンク） | `build_xattr_dump()` を呼ぶ | `targets` にも `scanned_files` にも 1 度しか数えない |
| TU-37-29 | 祖先の ino へ戻る子を持つ木 | `build_xattr_dump()` を呼ぶ | その枝で打ち切り、停止する |
| TU-37-30 | 子として登録された ino のノードが無い木 | `build_xattr_dump()` を呼ぶ | その子だけを飛ばし、他の子は走査する |
| TU-37-31 | ルートを持たない `MetadataTree` | `build_xattr_dump()` を呼ぶ | 空の `XattrDump` が返り、クラッシュしない |
| TU-37-32 | 記録済み範囲の外を指すファイルと中を指すファイルを持つツリー、記録済み範囲あり / なし | `build_tree_view()` を呼ぶ | 範囲ありでは外を指すノードだけ `refers_to_unrecorded` が真になる。範囲なしではどのノードも偽になる |

---

## compute_capacity（BD-R の容量の消費）

TU-94。ツリー・`PartitionMapper`・トラックごとの記録済み範囲を組み立てて、`CapacityStats` を検証する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-94-01 | 記録済みの ECC ブロック 1 つの全部をファイルのエクステントが指す | `compute_capacity()` を呼ぶ | 回収不能 0・パディング 0 |
| TU-94-02 | ファイルが記録済みの ECC ブロックの先頭 10 論理ブロックだけを使う | 同上 | パディングが 22 論理ブロック分のバイト数。回収不能 0 |
| TU-94-03 | 記録済みの ECC ブロックをどのエクステントも指さない | 同上 | 回収不能が 65,536 バイト |
| TU-94-04 | 使用中だが記録済みではない ECC ブロック（トラックの記録済みの終わりより先） | 同上 | 回収不能にも、パディングにも数えない |
| TU-94-05 | 2 つのファイルが同じ ECC ブロックの別の論理ブロックを使う | 同上 | その ECC ブロックのパディングが、どちらも使っていない論理ブロックの分だけ |
| TU-94-06 | 論理フォーマットを終えた直後の仮想 BD-R（Metadata File の領域と、Metadata File・Mirror の File Entry を含む） | 同上 | 回収不能が 0（Metadata File の領域を使用中に数える） |
| TU-94-07 | Metadata Partition の File Entry の ICB が、記録済みの ECC ブロックの 1 論理ブロックだけを指す | 同上 | その ECC ブロックを回収不能に数えず、残りの 31 論理ブロック分をパディングに数える |
| TU-94-08 | 記録済みの範囲が Partition の手前から始まる（Partition の外に ECC ブロック 2 つ、中に 3 つ） | 同上 | Partition の中の 3 つだけを回収不能に数える |
| TU-94-09 | 穴（種別 1・2）のエクステントだけを持つファイル | 同上 | 使用中に数えず、エクステント数にも数えない |
| TU-94-10 | エクステントを 1・3・2 個持つ 3 ファイルと、1 つ目へのハードリンク | 同上 | ファイル 3、エクステント合計 6、最大 3 |
| TU-94-11 | 通常ファイルを持たないツリー | 同上 | ファイル 0、エクステント 0、最大 0 |
| TU-94-12 | ファイルのエクステントの長さが論理ブロックの途中で終わる | 同上 | 長さを論理ブロックへ切り上げた範囲を使用中にする |
| TU-94-13 | 論理位置を物理位置へ写せないエクステント | 同上 | そのエクステントを使用中に数えず、クラッシュしない |
| TU-94-14 | 2 つのファイルのエクステントが重なる | 同上 | 重なった論理ブロックを 1 回だけ使用中に数える |
| TU-94-15 | 記録済みの範囲が複数のトラックに分かれ、その間に未記録の範囲がある | 同上 | 未記録の範囲を数えず、記録済みの範囲ごとに求める |
| TU-94-17 | 外部エクステントを持つディレクトリ | 同上 | そのエクステントを使用中に数え、ファイル数・エクステント数には数えない |
| TU-94-16 | Metadata Partition の File Entry の ICB が、写せない Partition を指す | 同上 | その ICB を使用中に数えない |

## report_journal（`journal_report.cpp`）

TU-107。`--journal=` の出力（functional-design-dump-output.md「ジャーナルの出力（`--journal=`）」）を確かめる。一時ディレクトリに `Journal` で書いたジャーナルを読む（以前の版が書いたレコードは `.seg` に直接書く）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-107-01 | 変更のログに 7 種類のレコード、ディスクのログにディスクの状態・書き込みの予告（以前の版が書いたもの）・上書き | テキストで`report_journal()` | 終了ステータス 0。ディレクトリの行、ログごとに通し番号の順の 1 行ずつで、種類ごとの欄が表のとおり。書き込まれたデータの中身を出さない |
| TU-107-02 | mode を変えた属性の変更 | JSON で`report_journal()` | `kind`・`changed`（名前の配列）・真偽値・`recorded_blocks` を持つ |
| TU-107-03 | 記録済みのブロックの数の無いディスクの状態 | テキストで`report_journal()` | `recorded_blocks` の欄を出さない |
| TU-107-04 | `.rejected-<日時>` に名前を変えたジャーナル | 同上 | 終了ステータス 0 で読める |
| TU-107-05 | 無いディレクトリ | 同上 | 終了ステータス 1 |
| TU-107-06 | 名前が識別鍵でないディレクトリ | 同上 | 終了ステータス 1 |
| TU-107-07 | 別の識別鍵の名前に変えたジャーナル | 同上 | 終了ステータス 1（`.seg` の先頭が合わない） |
| TU-107-08 | 末尾に `/` を付けたパス | 同上 | 終了ステータス 0 |
| TU-107-09 | 16 進でない 32 文字 | `journal_key_of_directory()` | 値なし |
| TU-107-10 | `ab` を 16 回並べた名前 | `journal_key_of_directory()` | 全バイトが 0xAB の識別鍵 |
| TU-107-11 | 予約・サイズを変えない予約・ゼロ・サイズを変えないゼロ・知らない操作の領域の操作 | テキストで`report_journal()` | `mode=`がそれぞれ`reserve`・`reserve_keep_size`・`zero`・`zero_keep_size`・`unsupported` |
| TU-107-12 | 所有者・グループ・アクセス日時を変えた属性の変更 | 同上 | `changed=uid,gid,atime` |
| TU-107-13 | 理由が上限の書くのをやめた印 | 同上 | `reason=limit` |
| TU-107-14 | ECC ブロックの無いメタデータの上書きのレコード | 同上 | `ecc_blocks=0`だけで`lba`を出さない |
| TU-107-15 | 穴あけの領域の操作 | JSON で`report_journal()` | `mode`が文字列`punch_hole` |
| TU-107-16 | 読めない`.seg`（許可なし。root で実行するときは飛ばす） | テキストで`report_journal()` | 終了ステータス 1 |
| TU-107-17 | 2 文字目が 16 進でない 32 文字 | `journal_key_of_directory()` | 値なし |
| TU-107-18 | ディスクのログの`.seg`の先頭の識別鍵だけを変えた | テキストで`report_journal()` | 終了ステータス 1 |
| TU-107-19 | 読めないディスクのログの`.seg`（許可なし。root で実行するときは飛ばす） | テキストで`report_journal()` | 終了ステータス 1 |
| TU-107-20 | 理由が「戻さなかった」の書くのをやめた印 | テキストで`report_journal()` | `reason=not_replayed` |
| TU-107-21 | 列に inode が 1 つある記録した印 | テキストで`report_journal()` | `recorded through=<通し番号> unrecorded=1` |
| TU-107-22 | Physical Partition の 3 ブロックと Metadata Partition の 2 ブロックの、空きに戻す候補 | テキストで`report_journal()` | `candidates physical_blocks=3 metadata_blocks=2` |
| TU-107-23 | 同じ候補が残るディスクの状態 | テキストで`report_journal()` | `state`の行に`physical_blocks=3 metadata_blocks=2`がある |
