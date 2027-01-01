# 機能設計書: `rurifs-dump` の出力仕様

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
デバッグ用 CLI **`rurifs-dump`** の出力仕様（CLI オプション・終了ステータス・
テキスト出力の体裁・JSON 出力スキーマ）を定める。

親文書との境界は次のとおり:

- **本書に書く**: 利用者・スクリプトから見える`rurifs-dump`の外部仕様。
  CLI オプション、終了ステータス、テキスト出力の体裁、JSON 出力スキーマ
- **親文書に残す**: `rurifs` 本体の設計が依存する記述。レイヤー構成の制約 (F-11)
- **[functional-design-dump.md](functional-design-dump.md)に残す**:
  `rurifs-dump`のクラス設計（コンポーネント設計・主要フロー）。
  本書はそれらが生成する出力の見え方だけを定める

---

## API 設計

### CLI

```
rurifs-dump [--format=text|json] [--section=<name>] [--path=<path>] [--session=<n>]
              [--hexdump --lba=<n> [--count=<n>] [--annotate]] <device>
rurifs-dump [--format=text|json] --journal=<ディレクトリ>
rurifs-dump -h | --help | -V | --version
```

| オプション | 既定値 | 意味 |
|-----------|--------|------|
| `--format=<text\|json>` | `text` | 出力形式 (F-11) |
| `--section=<name>` | `summary` | `vrs` / `anchor` / `vds` / `partition` / `fileset` / `tree` / `xattr` / `capacity` / `summary` |
| `--path=<path>` | — | `--section=xattr` / `tree` の対象をファイル 1 件に絞る |
| `--session=<n>` | — | 読むセッションの番号（1〜65535）。オープンでもクローズドでも読む。省略すると `rurifs` のマウントと同じ規則でセッションを選ぶ (F-02) |
| `--journal=<ディレクトリ>` | — | ホスト側ジャーナルのディレクトリ（識別鍵の名前のディレクトリか、`.rejected-` のディレクトリ）のレコードの一覧を出す（F-30）。ディスクを開かず、`<device>` を取らない。`--format` のほかのオプションと併せると弾く |
| `--hexdump` | 無効 | 生セクタの 16 進ダンプモード |
| `--lba=<n>` | — | `--hexdump` の開始 LBA |
| `--count=<n>` | `1` | `--hexdump` の論理ブロック数 |
| `--annotate` | 無効 | `--hexdump` で、各ブロックの descriptor をフィールドごとに、Raw データと名前・解釈した値を並べて出す (F-11) |
| `--no-exclusive` | 無効 | 実デバイスに対して `O_EXCL` を用いない(rurifs でマウント中のディスクを別ターミナルから観察する用途。`--help` に、排他で開かないことを書く) |
| `-h` / `--help` | — | 使用法を stdout へ書いて終了する (F-34) |
| `-V` / `--version` | — | `rurifs-dump <版>` を stdout へ書いて終了する (F-34)。`--help` と両方あれば `--help` を出す |

**終了ステータス**: 0 = 全区間の解析に成功（`-h`/`--help`・`-V`/`--version` で表示して終えた場合も 0） / 1 = 起動失敗 / **3 = 解析を完走したが失敗した descriptor がある**
(F-11 の「解析に失敗した descriptor があっても処理を継続し、失敗箇所を出力に含める」を
スクリプトから判定できるようにする)

> **M2-c 時点の実装**:
> - `--section` が受け付けるのは `vrs` / `anchor` / `vds` / `partition` / `fileset` /
>   `tree` / `xattr` / `capacity` / `summary` の 9 つ。拒否される綴りは無い
> - `--path` は `--section=xattr` / `tree` にだけ付けられる。他の区間に付けると
>   `--path requires --section=xattr or --section=tree` を添えて弾く。
>   黙って無視すると、利用者は 1 件に絞れたと思い込んだまま全体の出力を読むことになる
> - `--path` が媒体上に無い場合は `kNotFound` を返し、終了ステータス 1 で終わる
> - `--session` が媒体上に無いセッションを指す場合も `kNotFound` を返し、終了ステータス 1 で終わる。
>   セッションの一覧を持たない媒体（SRM-POW 以外の BD-R・BD-RE・BD-ROM）はセッション 1 だけを持つものとして扱う。
>   `--hexdump` と併せて指定すると弾く。16 進ダンプは LBA を直接読み、ボリュームを読まない
> - 値は `--name=value` 形式でのみ受け取る。`--name value` を認めないのは、
>   「値を取り忘れたオプション」と「値を持たないオプション」を綴りだけで
>   区別できるようにするためである
> - `--count` の上限は 128 論理ブロック。1 コマンドの転送上限 (A-11) を超える要求は
>   I/O を発行する前に弾く
> - `--annotate` は `--hexdump` と併せたときだけ受け付け、無ければ `--lba`・`--count` と同じく弾く

---

## UI 設計

### テキスト出力

`--section=summary`(既定)の出力例:

```
Target      : /dev/sr0
Media       : BD-RE, blocks=12219392
Disc status : finalized
Format      : supported
Session     : 1 (start=0)
Recorded    : lra=unknown  recorded_end=12219392

[Volume Recognition Sequence]
  BEA01 @ 16
  NSR03 @ 17
  TEA01 @ 18

[Anchor Volume Descriptor Pointer]
  found @ 256  main VDS: 32768 bytes @ 32  reserve VDS: 32768 bytes @ 12219360
  found @ 12219135  main VDS: 32768 bytes @ 32  reserve VDS: 32768 bytes @ 12219360
  found @ 12219391  main VDS: 32768 bytes @ 32  reserve VDS: 32768 bytes @ 12219360

[Volume Descriptor Sequence]
  Primary Volume Descriptor        vol="BACKUP_2024"  volset=4f2a...c19b  impl="*rurifs"
  Logical Volume Descriptor        lvol="BACKUP"  fileset=(1, 0)
  Partition #0                     kind=physical  start=288  blocks=12218816  free=11000000
  Partition #1                     kind=metadata  start=288  blocks=12218816  free=0
  Logical Volume Integrity Desc.   type=close  files=10432  dirs=311  next_unique_id=10760

[Partition Maps]
  Partition #0                     kind=physical  start=288  blocks=12218816  free=11000000
  Partition #1                     kind=metadata  start=288  blocks=12218816  free=0
        metadata file      ICB @ (0, 768)  allocation unit=32 blocks  alignment unit=32 blocks
        metadata mirror    ICB @ (0, 12218784)
        metadata bitmap    ICB @ (0, 769)
        duplicate flag=0

[File Set Descriptor]
  @ (1, 0)   root directory ICB @ (1, 1)
  fileset="BACKUP"  lvol="BACKUP"  number=0
```

`Format` 行は F-04 の判定であり、
対応外のときは `not supported (<理由>)` と書く。**対応内でも行を出す**のは、
非対応のときだけ現れる行では「判定していない」と区別が付かないためである。
判定しなかった場合（媒体を識別できなかった場合、VRS を読み終えられなかった場合、AVDP より後の段階でボリュームを読めなかった場合）は行ごと出さない。
`summary` 以外の区間でも、対応外と判定した場合は区間の出力の前に同じ `Format` 行を出し、対応内のときは出さない。
行が無いのは対応内か判定しなかった場合であり、判定しなかった理由は `[Parse failures]` に出る。
対応外と判定すると `fileset` / `tree` / `xattr` / `capacity` の区間は読まず、`rurifs-dump` はログを出さないため、ここに出さなければ読まなかった理由が利用者に届かない。

`Media` 行と `Disc status` 行は、ボリュームを読めたかによらず、媒体を識別できれば出す。
媒体を識別できなかった場合は `Media       : (not read)` と書き、`Disc status` 行は出さない。

`Session` 行は読んだ（ボリュームを読めなかった場合は最後に試した）セッションの番号と開始位置である。セッションの区切りを持たない媒体も
セッション 1 として、READ TRACK INFORMATION で得た値を書く。値を得られなかった場合は行ごと出さない。

VRS・AVDP・VDS・Partition Map・File Set Descriptor の各見出しは、その段階を読まなかった / 読めなかった場合も出し、`  (not read)` と書く。
見出しごと落とすと、読めなかったことと区間の対象外であることを区別できない。
段階を読めたかは `VolumeLayout::stages`（File Set Descriptor は `file_set` の有無）で決め、欄が空かどうかでは決めない。
途中で失敗したボリュームでは、読めた段階は値を、読めなかった段階は `(not read)` を出す。

`--section=tree` の出力例:

```
/                                       dir        4096  2024-06-01T10:00:00Z  ino=1  040755 1000:1000
├── BDMV/                               dir        4096  2024-06-01T10:00:12Z  ino=131  040755 1000:1000
│   ├── index.bdmv                      file        256  2024-06-01T10:00:12Z  ino=137  100644 1000:1000
│   └── STREAM/                         dir        4096  2024-06-01T10:00:20Z  ino=140  040755 1000:1000
│       └── 00000.m2ts                  file    1.2 GiB  2024-06-01T10:04:51Z  ino=153  extents=3  100644 1000:1000
├── .hidden_note.txt [hidden]           file         42  2024-06-01T10:11:03Z  ino=201  100644 -:-
└── link_to_bdmv -> /BDMV               link          -  2024-06-01T10:12:00Z  ino=205  120777 1000:1000

10432 files, 311 directories, 2 parse failures (see below)
1 files reference unrecorded areas

[Parse failures]
  (1, 8842)  FileEntry  bad_tag_crc -> skipped: crc mismatch
  (1, 9001)  ExtendedFileEntry  unsupported_file_type -> excluded
```

ルートの inode 番号は常に 1 である (F-09)。名前欄の桁は UTF-8 の符号位置で数えるため、
全角文字を含む名前では欄がずれる。桁をそろえることより、名前をそのまま出すことを優先している。

**表示項目**:

| 項目 | 説明 | フォーマット |
|------|------|-------------|
| 名前 | ツリー構造をボックス罫線で表現 | UTF-8。制御文字は `\xNN` へエスケープ |
| フラグ | 隠し属性等 | 名前の後ろに ` [hidden]`。記録済み範囲の外を指すファイルは ` [unrecorded]`。シンボリックリンクは ` -> <リンク先>` |
| 種別 | `dir` / `file` / `link` / `blk` / `chr` / `fifo` / `sock` | 固定幅 |
| サイズ | 1 MiB 以上は単位付き、未満はバイト数 | 右寄せ。シンボリックリンクは `-`（リンク先の長さを書いても意味が無い） |
| 更新日時 | UDF の変更日時 | ISO 8601 の UTC 表記 `YYYY-MM-DDTHH:MM:SSZ`。JSON 出力と同じ `format_iso8601()` を使う（表記が 2 つあると突き合わせに手間がかかる）。無効な日時（範囲外の値の欄を持つ）は `-` とし、列の幅は保つ。年 10000 の日時はその行だけ列が 1 文字右へずれる |
| inode | F-09 が算出した番号 | `ino=<n>` |
| エクステント数 | 2 個以上のときのみ表示 | `extents=<n>` |
| 所有者・アクセス権 | **ディスク上の生の値**。マウントオプションを適用する前の値である (F-21) | `100644 1000:1000`。種別ビット (`S_IFMT`) を含む 6 桁の 8 進表記。未設定 (`0xFFFFFFFF`) は `-:-` |

`--section=capacity` の出力例（BD-R）:

```
[Capacity]
  Unrecoverable : 1048576 bytes
  Padding       : 262144 bytes
  Extents/file  : avg 1.50, max 3 (4 files)
```

BD-R 以外の媒体では `  (BD-R only)` の 1 行だけを出す。BD-R で読めなかったときは `  (not read)` の 1 行だけを出す。BD-RE は削除・縮小・`PUNCH_HOLE` で空きが戻るため、求めない。

`Unrecoverable` は、記録済みなのにどのファイルも指さない領域（書き換え前・縮小・`O_TRUNC`・`PUNCH_HOLE` で外れた領域など）の合計で、回収できない。`Padding` は、ECC ブロックの一部だけが使われているときの、使われていない残りの合計である。求め方は [functional-design-dump.md](functional-design-dump.md)「compute_capacity」にある。

`--section=xattr` の出力例:

```
[Extended Attributes]
  /BDMV/index.bdmv  ino=137  regular
  raw (2):
    type=2048  subtype=1  len=64  space=embedded  id="*rurifs Linux XATTR"  payload=44 bytes
    type=12  subtype=1  len=32  space=icb  id=-  payload=8 bytes
  mapped (1):
    user.comment  11 bytes  68656c6c6f2c20776f726c64
  /BDMV/STREAM/00000.m2ts  ino=153  regular
  raw (1):
    type=2048  subtype=1  len=48  space=embedded  id="*UDF DVD CGMS Info"  payload=4 bytes
  mapped (1):
    user.udf.dvd_cgms_info  4 bytes  read-only  00000000

2 of 10432 files carry extended attributes
```

**表示項目**:

| 項目 | 説明 | フォーマット |
|------|------|-------------|
| 対象 | Extended Attribute を持つファイル 1 件 | `<絶対パス>  ino=<n>  <種別>` |
| `raw` | **媒体上の Extended Attribute**。マッピングされないものも書く | `type` / `subtype` / `len` / `space` / `id` / `payload` の並び |
| `space` | どちらの Extended Attributes Space から読んだか | `embedded`（File Entry 内） / `icb`（Extended Attribute ICB） |
| `id` | Implementation Use / Application Use の識別子 | 識別子を持たない種別（Device Specification など）は `-` |
| `mapped` | マッピング後の xattr | `<名前>  <長さ> bytes[  read-only]  <値の先頭 32 バイトの 16 進>` |
| 末尾 | Extended Attribute を持つファイル数と走査したファイル数 | `<n> of <m> files carry extended attributes` |

`raw` と `mapped` の双方を出すのは、**マッピング規則で公開されない Extended Attribute が媒体上に存在すること**を
確認できるようにするためである。`mapped` だけでは、属性が無いのか公開されないのかが分からない。
値は 32 バイトを超えると切り詰め、末尾に `...` を付ける。

Extended Attribute を読まなかった / 読めなかった場合も見出しは出し、`  (not read)` と書く。

`--hexdump` の出力は、16 バイトごとに `<オフセット> <16 進> |<表示できる文字>|` の行を出す。
オフセットはバイト位置で、最後の行のオフセットが収まる桁数（最小 8 桁）で書く。

`--hexdump --annotate` の出力例:

```
[Annotated dump]
LBA 256: AnchorVolumeDescriptorPointer
  0000  02 00                       Tag Identifier                                    2
  0002  03 00                       Descriptor Version                                3
  0004  d0                          Tag Checksum                                      208 (ok)
  0005  00                          Reserved                                          (all zero)
  0006  01 00                       Tag Serial Number                                 1
  0008  01 d7                       Descriptor CRC                                    55041 (ok)
  000a  f0 01                       Descriptor CRC Length                             496
  000c  00 01 00 00                 Tag Location                                      256
  0010  00 80 00 00 20 00 00 00     Main Volume Descriptor Sequence Extent            length=32768 location=32
  0018  00 80 00 00 30 00 00 00     Reserve Volume Descriptor Sequence Extent         length=32768 location=48
  0020  00 00 00 00 00 00 00 00 ... Reserved                                          (all zero)
  0200  00 00 00 00 00 00 00 00 ... (rest)                                            (all zero)
LBA 257: (not a descriptor)  bad_tag_checksum: descriptor tag checksum mismatch
00080800 42 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  |B...............|
00080810 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  |................|
LBA 258: (all zero)
```

LBA 257 の 16 進の行は先頭の 2 行だけを載せた。実際は 1 ブロック分（128 行）を出す。

- ブロックごとに `LBA <n>: <descriptor の種類>` の行を出し、続けてフィールドごとに `<位置> <バイト列> <名前> <値>` の行を出す。
  バイト列は先頭 8 バイトまでを出し、長いフィールドは `...` で省く
- ディレクトリの中身のように File Identifier Descriptor が詰めて並ぶブロックでは、続く File Identifier Descriptor もそれぞれ解釈する。
  2 つ目以降の見出しは `LBA <n> +<ブロックの中の位置（4 桁の 16 進）>: <descriptor の種類>` とし、「残り」(`(rest)`) は最後の descriptor にだけ付ける
- 日時は `--section=tree` と同じ UTC の ISO 8601 で書き、無効な日時は `(invalid)` と書く
- descriptor として解釈できないブロックは、見出しの行に理由を書き、`--hexdump` と同じ 16 進の行で出す。全ゼロのブロックは `(all zero)` とだけ書く
- 指定した範囲を読めなかった場合は、見出しの下に `  (not read)` と書く
- CRC や Tag Location が合わない、名前を復号できないなどの問題を持つ descriptor は、フィールドを出したうえで、見出しの行に問題を書く。
  解釈できないブロックと問題を持つ descriptor は、`[Parse failures]` にも記録する

### カラーコーディング

**出力先が TTY のときのみ ANSI エスケープを用いる**(パイプ・リダイレクト時は無効化する。
`--format=json` では常に無効)。

- 緑: 見出し
- 赤: 失敗（対応外の判定、解析に失敗した箇所）

`NO_COLOR` 環境変数が設定されている場合は色付けを行わない。

### インタラクティブモード

提供しない。本ツールは非対話のフィルタとして動作する
(PRD の「GUI はスコープ外」および「シェルスクリプトからの利用」を優先)。

---

## ファイル構造

本節は `rurifs-dump --format=json` の出力スキーマを定義する (F-11)。

### JSON 出力スキーマ

```json
{
  "schema_version": 5,
  "source": { "path": "/dev/sr0" },
  "media": {
    "type": "BD-RE",
    "total_blocks": 12219392,
    "disc_status": "finalized"
  },
  "format_support": { "supported": true, "reason": "supported" },
  "volume_recognition_sequence": [
    { "lba": 16, "identifier": "BEA01" },
    { "lba": 17, "identifier": "NSR03" },
    { "lba": 18, "identifier": "TEA01" }
  ],
  "anchors": [
    { "lba": 256, "main_vds": { "location": 288, "length": 65536 },
                  "reserve_vds": { "location": 320, "length": 65536 } }
  ],
  "primary_volume_descriptor": {
    "volume_identifier": "BACKUP_2024",
    "volume_set_identifier_hex": "4f2a...c19b",
    "implementation_id": "*rurifs",
    "logical_volume_identifier": "BACKUP",
    "file_set_location": { "partition": 0, "block": 0 },
    "logical_volume_integrity": {
      "integrity_type": 1,
      "file_count": 137,
      "directory_count": 12,
      "next_unique_id": 4096,
      "minimum_read_revision": 592,
      "minimum_write_revision": 592,
      "maximum_write_revision": 592
    }
  },
  "partition_maps": [
    { "index": 0, "type": 1, "kind": "physical", "supported": true,
      "reference_number": 0, "starting_location": 288,
      "length_blocks": 12218880, "free_blocks": 0 },
    { "index": 1, "type": 2, "kind": "metadata", "supported": true,
      "reference_number": 1, "starting_location": 288,
      "length_blocks": 12218880, "free_blocks": 0,
      "metadata_file_icb":   { "partition": 1, "block": 32 },
      "metadata_mirror_icb": { "partition": 1, "block": 64 },
      "metadata_bitmap_icb": { "partition": 1, "block": 96 },
      "allocation_unit_size": 32,
      "alignment_unit_size": 32,
      "duplicate_flag": true }
  ],
  "hexdump": {
    "lba": 256, "block_count": 1, "data_hex": "0002000002000000..."
  },
  "annotated": [
    { "lba": 256, "offset": 0, "descriptor": "AnchorVolumeDescriptorPointer", "all_zero": false, "problem": null,
      "fields": [
        { "offset": 0, "length": 2, "bytes_hex": "0200", "name": "Tag Identifier", "value": "2" }
      ] }
  ],
  "file_set": {
    "location": { "partition": 0, "block": 0 },
    "root_directory_icb": { "partition": 0, "block": 32 },
    "logical_volume_identifier": "BACKUP",
    "file_set_identifier": "BACKUP",
    "file_set_number": 0
  },
  "tree": {
    "name": "/", "ino": 1, "kind": "directory", "size": 4096,
    "hidden": false, "nlink": 3,
    "uid": 1000, "gid": 1000, "mode": "040755", "blocks": 8,
    "has_named_streams": false,
    "times": { "access": "2024-06-01T10:00:00Z",
               "modify": "2024-06-01T10:00:00Z",
               "attribute": "2024-06-01T10:00:00Z",
               "create": "2024-06-01T10:00:00Z" },
    "symlink_target": null,
    "extents": [ { "file_offset": 0, "length": 4096,
                   "partition": 0, "block": 33, "kind": "recorded" } ],
    "extent_count": 1,
    "covered_length": 4096,
    "extents_truncated": false,
    "refers_to_unrecorded": false,
    "children": [
      { "name": "index.bdmv", "ino": 137, "kind": "regular", "size": 256,
        "hidden": false, "nlink": 1,
        "uid": 1000, "gid": 1000, "mode": "100644", "blocks": 8,
        "has_named_streams": false,
        "times": { "access": "2024-06-01T10:00:12Z",
                   "modify": "2024-06-01T10:00:12Z",
                   "attribute": "2024-06-01T10:00:12Z",
                   "create": "2024-06-01T10:00:12Z" },
        "symlink_target": null,
        "extents": [ { "file_offset": 0, "length": 256,
                       "partition": 0, "block": 4096, "kind": "recorded" } ],
        "extent_count": 1,
        "covered_length": 256,
        "extents_truncated": false,
        "refers_to_unrecorded": false,
        "children": [] }
    ]
  },
  "files_referencing_unrecorded": 0,
  "capacity": {
    "unrecoverable_bytes": 1048576,
    "padding_bytes": 262144,
    "files": 4,
    "extents": 6,
    "extents_max": 3
  },
  "xattr": {
    "scanned_files": 10432,
    "targets": [
      { "path": "/BDMV/index.bdmv", "ino": 137, "kind": "regular",
        "raw": [
          { "type": 2048, "subtype": 1, "length": 64, "space": "embedded",
            "identifier": "*rurifs Linux XATTR",
            "payload_length": 44, "payload_hex": "08000000..." },
          { "type": 12, "subtype": 1, "length": 32, "space": "icb",
            "identifier": null,
            "payload_length": 8, "payload_hex": "0800000001000000" }
        ],
        "mapped": [
          { "name": "user.comment", "value_length": 11,
            "value_hex": "68656c6c6f2c20776f726c64", "read_only": false }
        ] }
    ]
  },
  "recorded_range": {
    "lra": 2097151,
    "recorded_end": 2097152,
    "tracks": [
      { "session": 1, "start": 0, "lra": 2097151, "recorded_end": 2097152 }
    ]
  },
  "session": { "number": 1, "start": 0 },
  "parse_failures": [
    { "location": { "partition": 1, "block": 8842 },
      "descriptor": "FileEntry", "error": "bad_tag_crc", "action": "skipped",
      "path": null, "detail": "crc mismatch" }
  ],
  "parse_failures_total": 1,
  "parse_failures_truncated": false,
  "statistics": {
    "commands_issued": 42,
    "bytes_read": 176160768,
    "bytes_used": 91750400,
    "cache_hits": 0,
    "cache_misses": 0,
    "retries": 0,
    "unit_attention_retries": 0,
    "metadata_extent_bytes": 88080384,
    "chunk_bytes": 1048576,
    "transfer_bytes": 131072
  }
}
```

> **キーを出す条件**:
> `xattr` は `--section=xattr` のときだけ出す。読めなかった場合は `null` とする。
> `capacity` は `--section=capacity` のときだけ出す（`summary` を含む他の区間では出さない）。BD-R 以外の媒体と、読めなかった場合は `null` とする。`files` は実データのエクステントを持つ通常ファイルの数、`extents` はそのエクステントの合計、`extents_max` は 1 ファイルあたりの最大である。平均値は `extents ÷ files` で求める（JSON writer が小数を書かないため、割る前の値を出す）。テキストは平均値を小数点以下 2 桁で出し、ファイルが 0 件なら 0.00 とする。
> `format_support` はすべての区間で出し、判定しなかった場合（テキスト出力の `Format` 行と同じ）は
> `null` とする（F-04）。
> `session` は `--section=summary` のときだけ出し、値を得られなかった場合は `null` とする（値の意味は下の箇条）。
> `recorded_range` は `--section=summary` のときだけ、トップレベルの `files_referencing_unrecorded` は `--section=tree` のときだけ出す（値の意味は下の箇条）。
> `statistics` の `metadata_extent_bytes` / `chunk_bytes` / `transfer_bytes` は、ツリーを歩く `--section=tree` / `xattr` / `capacity` のときだけ値を持ち、
> それ以外の区間では 0 になる。メタデータ読み込みの KPI は `--section=tree` の値で判定する。
> `file_set` は `--section=fileset` / `tree` / `xattr` / `summary` で出す。
> File Set Descriptor は 1 ブロック読むだけで得られるため、`summary` に含めても
> 読み出しの量は増えない。
> `tree` は `--section=tree` のときだけ出す。読めなかった場合は `null` とする。
> `file_set_location` は `primary_volume_descriptor` の中にも残してある。
> Partition Map と同じ VDS 由来の情報であり、独立した節にする理由がない。
> `file_set` オブジェクトのほうは File Set Descriptor を実際に読んだ結果である。
>
> `hexdump` は `--hexdump` を指定したときだけ現れる。`annotated` は `--hexdump --annotate` を指定したときだけ現れ、読めなかった場合は `null` とする。
> `offset` は descriptor のブロックの中での先頭位置、`descriptor` は解釈できなければ `null`、`problem` は問題が無ければ `null`、
> `value` は無効な日時のとき `null` とし、`bytes_hex` はそのフィールドのバイト列の全体である。
> `media` /
> `volume_recognition_sequence` / `anchors` / `primary_volume_descriptor` /
> `partition_maps` は `--section` が要求した区間だけを出す。
> `media` は媒体を識別できなかった場合に `null` とする。ほかの 4 つは、その段階を読めなかった場合に `null` とする
> （テキスト出力の `(not read)` と同じ規則）。
> **`parse_failures` は区間の指定によらず必ず出す**。黙って落とすと成功と区別できない。

**スキーマの規約**:

- `schema_version` は互換性のない変更を行うときにのみ増やす。フィールドの追加は増やさない。
  **現在の値は 5 である**。4 から 5 の変更は、`source.kind` の削除である。3 から 4 の変更は、`media.layers` の削除である。
  2 から 3 の変更は、範囲外のファイルの件数を `recorded_range` の中からトップレベル（`--section=tree` のときだけ）へ移したことである。
  `recorded_range.files_referencing_unrecorded` を読む読み手が値を得られなくなるため、互換性のない変更として扱う。
  1 から 2 の変更は `mode` の桁数であり、種別ビット (`S_IFMT`) を
  含む 6 桁の 8 進表記になった。既存の読み手が下 4 桁だけを見ていると値がずれるため、
  フィールドの追加ではなく互換性のない変更として扱う
- LBA・ブロック番号・サイズは JSON の数値で表現する。
  **2^53 を超えうる値(バイト数)は文字列にせず数値のままとする**が、
  BD の最大容量 128 GB は 2^53 を大きく下回るため精度の問題は生じない
- バイト列(ボリューム集合識別子等)は `_hex` 接尾辞を付けた小文字 16 進文字列とする
- **出力は常に ASCII のみからなる。** 0x7F 以上のバイトは `\u00XX` へ逃がす。
  ディスク由来の文字列に何が入っていても、出力が端末やパイプ先の文字コード設定に
  依存しないようにするためである
- `parse_failures[].error` は `ErrorCode` の snake_case 表記
  (`bad_tag_crc` / `truncated_descriptor` など)。列挙子の綴り (`kBadTagCrc`) は用いない
- 日時は ISO 8601 の UTC 表記。UDF の日時が無効な場合（範囲外の値の欄を持つ）は `null`。
  年は 4 桁に満たなければゼロで埋め、10000 以上はそのまま書く（有効な日時でも TimeZone の差で年 0・10000 に届きうる）。
  年 10000 の表記は ISO 8601 の 4 桁の年の表記から外れ、4 桁の年を前提とする日時の解析では読めない。
  到達するのは 9999-12-31 に UTC より西の TimeZone を持つ日時だけであり、表記の規則を増やさない
- 解析に失敗した箇所は該当オブジェクトを省略せず、`parse_failures` に記録したうえで
  当該フィールドを `null` とする (F-11)
- `extents[].kind` は `"recorded"` / `"not_recorded"` / `"not_allocated"` のいずれかとし、
  Allocation Descriptor の種別 0 / 1 / 2 に対応する。種別 3 は AED 連鎖の継続であり、
  `AllocationDescriptorReader` が次の descriptor 列を読むために消費するため、
  エクステントとしては現れない。**辿った AED の個数を出すフィールドは設けない**。
  読者が使えるのは連鎖の長さではなく、解決を打ち切ったかどうか
  (`extents_truncated`) と打ち切った理由 (`parse_failures`) だからである
- `covered_length` が `size` より小さいノードは、Allocation Descriptor の解決が打ち切られたことを示す
  (`extents_truncated` が `true`)。打ち切りの理由は `parse_failures` に記録する (F-02)
- `extents` は**外部エクステントだけ**を並べる。immediate allocation (ICB Flags = 3) のファイルと
  シンボリックリンクでは空の配列になる。実体が ICB の中にあり、指すべき位置が無いためである
- `uid` / `gid` / `mode` は **ディスク上の生の値**であり、`-o uid=` / `gid=` / `umask=` 等の
  マウントオプションを適用する前の値である (F-21)。未設定 (`0xFFFFFFFF`) は `null` とする。
  `mode` は 8 進表記の文字列とする(先頭のゼロが数値では失われるため)
- `blocks` は、記録済みのファイルの `st_blocks` と同じ値(種別 0 と種別 1 の和。embedded data のファイルは中身の長さ)であり、
  File Entry の `LogicalBlocksRecorded` とは異なる (F-02)
- `has_named_streams` は Stream Directory ICB を持つノードで `true` となる。
  rurifs はストリームを解釈しないため、`true` は「表示していない情報がある」ことを意味する (F-02)
- **`tree` のノードは Extended Attribute を出さない**。Extended Attribute は `--section=xattr` が
  `xattr` オブジェクトとして出す。ツリーの各ノードに混ぜると、一覧を見たいだけの
  利用者にも読む必要のない出力を渡すことになる。
  なお `MetadataTree` のノード自体は Extended Attribute を保持しており (F-15)、
  `--section=xattr` が媒体を読み直すことはない
- `symlink_target` はシンボリックリンクの復元済みリンク先であり、他の種別では `null` とする。
  テキスト出力の `-> <リンク先>` と同じ値である
- `recorded_range.lra` / `recorded_end` は、記録済み範囲をトラックごとに持つ媒体（BD-R の SRM-POW）では
  `tracks` の最後の要素（開始位置が最も後ろのトラック）の `lra` / `recorded_end` と同じ値である。
  それ以外の媒体では記録済み範囲のためのトラック情報を読まず、`lra` は `null`、`recorded_end` は総ブロック数になる (F-19)。
  テキスト出力の `Recorded` 行では `null` を `unknown` と書く。`0` と書くと記録済みの位置と区別できない
- `recorded_range.tracks` は SRM-POW でだけ要素を持ち、それ以外の媒体では空配列になる。
  各要素の `lra` は切り上げ前の LRA で、LRA_V が無効なら `null` である。`recorded_end` は LRA を ECC ブロック境界へ
  切り上げた位置で、LRA_V が無効で NWA_V が有効なら NWA、どちらも無効（トラック全域を記録済みとする）なら `null` である。
  テキスト出力では `Recorded` 行の後に、トラックごとに
  `  track <n> (session <s>): start=<start> lra=<lra|unknown> recorded_end=<end|whole track>` を出す
- SRM-POW でドライブがトラックを 1 つも答えない場合は、`lra` / `recorded_end` がどちらも `null` になり、
  全域を記録済みとして扱う (F-19)
- 媒体を識別できなかった場合と、記録済み範囲を読むコマンド（READ DISC INFORMATION / READ TRACK INFORMATION）が失敗した場合は、
  `recorded_range` の値ごと `null` にし（後者は解析失敗 `RecordedRange` として記録する）、テキスト出力では `Recorded` 行を出さない
- トップレベルの `files_referencing_unrecorded` は、マウント時の一括検証と同じ判定で数えた、記録済み範囲の外を指すファイルの数である。
  `--section=tree` のときだけ出し、記録済み範囲を読めなかったときとツリーを読めなかったときは `null` になる
  （数えていないことと 0 件を区別するため）。`--path` を付けたときは部分木の中だけを数える。
  テキスト出力では `--section=tree` の末尾に `<n> files reference unrecorded areas` の行として出し、`null` なら行を出さない
- ツリーの各ノードの `refers_to_unrecorded`（テキストでは ` [unrecorded]`）は、そのファイルが `files_referencing_unrecorded` に
  数えられたことを示す。記録済み範囲を読めなかったときは常に `false` である
- `session.number` / `session.start` は、読んだ（ボリュームを読めなかった場合は最後に試した）セッションの番号とその開始位置（VRS・AVDP の基準）である。
  SRM-POW の BD-R ではボリュームを読んだ（読めなかった場合は最後に試した）セッションの値、それ以外の媒体では READ TRACK INFORMATION でトラック 1 から得た値になる。
  媒体を識別できなかった場合と、READ TRACK INFORMATION が失敗した場合（解析失敗 `Session` として記録する）は `null` である
- `partition_maps[].supported` は rurifs が partition mapping を実装しているかを示す。
  Virtual Partition Map (`"kind": "virtual"`) と Sparable Partition Map (`"kind": "sparable"`) は常に `false` となる(非サポート。A-7・A-24)。
  非サポートの Partition Map も**列挙は行う**(利用者がディスクの構成を把握できるようにするため)

**C++ 側のシリアライズ方針**:
- 自作 `JsonWriter`(書き出し専用、外部ライブラリなし)
- `enum class` ↔ 文字列変換は `to_string(FileKind)` 等の非メンバ関数を各 enum の隣に置き、
  `switch` の網羅性を `-Wswitch` で強制する(既定値ラベルを書かない)
- `FileTime` ↔ ISO 8601 は `format_iso8601()` に集約する。
  **ローカルタイムを使わない**のは、同じディスクをどの環境で読んでも同じ出力になる
  ようにするためである

### ジャーナルの出力（`--journal=`）

ジャーナルの 2 本のログを、ログごとに通し番号の順に 1 行（JSON では 1 要素）ずつ出す。テキストは`#<通し番号> <種類>`の後に`<欄>=<値>`を並べ、真偽値は`yes`/`no`、名前の列は`,`でつなぐ。データの中身とメタデータの上書きのレコードの中身は出さない（ユーザーデータを画面やファイルに写さないため）。読むのをやめたところより後は出さない（functional-design-journal-format.md「レコードの見出し」）。

テキストの例:

```
journal: /home/u/.local/state/rurifs/3f2a…
changes:
  #1 begin resumed=no
  #2 namespace entries=1 nodes=2 removed=0
  #3 data ino=20 offset=0 length=5
disc:
  #1 state blocks=1 recorded_blocks=600000 applicable=yes
  #2 append lba=600000 blocks=32
  #3 overwrite ecc_blocks=1 lba=25600
```

JSON:

```json
{
  "journal": "/home/u/.local/state/rurifs/3f2a…",
  "changes": [
    { "sequence": 3, "kind": "data", "ino": 20, "offset": 0, "length": 5 }
  ],
  "disc": [
    { "sequence": 1, "kind": "state", "blocks": 1, "recorded_blocks": 600000, "applicable": true }
  ]
}
```

| 種類 | テキストと JSON の欄 |
|---|---|
| `data` | `ino`・`offset`・`length` |
| `namespace` | `entries`・`nodes`・`removed`（それぞれの数） |
| `attributes` | `ino`・`changed`（変えた属性の名前の列: `size`・`mode`・`uid`・`gid`・`atime`・`mtime`） |
| `allocate` | `ino`・`mode`（`reserve`・`reserve_keep_size`・`punch_hole`・`zero`・`zero_keep_size`）・`offset`・`length` |
| `node` | `ino` |
| `begin` | `resumed`（真偽） |
| `stop` | `reason`（`limit`・`host_io`・`not_replayed`） |
| `recorded` | `through`（判定した最後の通し番号）・`unrecorded`（記録していない変更が残る inode の数） |
| `state` | `blocks`（見張る ECC ブロックの数）・`recorded_blocks`（無ければ出さない）・`applicable`・`physical_blocks` と `metadata_blocks`（残っている空きに戻す候補のブロックの数。候補が無ければ出さない） |
| `append` | `lba`・`blocks` |
| `overwrite` | `ecc_blocks`・`lba`（最初の ECC ブロック） |
| `candidates` | `physical_blocks`・`metadata_blocks`（空きに戻す候補に足した、Physical Partition と Metadata Partition のブロックの数） |

読めない（ディレクトリが無い、`.seg` の先頭が合わない）ときは終了ステータス 1 で終わる。

