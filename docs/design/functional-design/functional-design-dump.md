# 機能設計書: `rurifs-dump`

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
デバッグ用 CLI **`rurifs-dump`** のクラス設計（コンポーネント設計・主要フロー）を定める。

親文書との境界は次のとおり:

- **本書に書く**: `rurifs-dump` にしか現れないクラスの設計
- **親文書に残す**: `rurifs` 本体の設計が依存する記述。レイヤー構成の制約 (F-11)。解析結果を保持するデータモデルは
  `functional-design-data-model.md`、Descriptor具象クラスは
  `functional-design-udf-descriptor.md`にある
- **[functional-design-dump-output.md](functional-design-dump-output.md)に残す**:
  CLI オプション・終了ステータス・テキスト出力の体裁・JSON 出力スキーマ
  （利用者・スクリプトから見える出力の外部仕様）

---

## 位置づけ

`rurifs-dump` は、UDF 解析の結果を人間とスクリプトの双方が検証できる形で出力する
非対話の CLI である (F-11)。

- **FUSE レイヤーを一切リンクしない**。M1 / M2 の段階で UDF 解析の正しさを
  FUSE の複雑さから切り離して検証できる（親文書「レイヤー間の規則」が定める制約）
- UDF レイヤー以下は `rurifs` と同じコードを共有する（`architecture.md`「ビルドターゲット構成」）
- 解析に失敗した descriptor があっても処理を継続し、失敗箇所を出力に含める

---

## コンポーネント設計

> 本節が定義するのは **`rurifs-dump` にしか現れないクラス**のみである。
> `VolumeProbe` / `DirectoryTreeBuilder` / `DeviceOpener` / `ScsiOpticalDevice` / `DeviceSession` /
> `ParseFailureLog` / `VolumeLayout` / `MetadataTree` / `Statistics` は
> `rurifs` と共有するクラスであり、定義は各レイヤーのサブドキュメント
>（`functional-design-udf.md`・`functional-design-device.md`・
> `functional-design-common.md`）および`functional-design-data-model.md`にある。

### クラス図

```mermaid
classDiagram
    class DumpCli {
        +parse(argc, argv) Result~ParsedCommand~
        +write_usage(out) void
        +write_version(out) void
        +run(opts, out, err) int
        -DeviceOpener& opener_
    }
    class ParsedCommand {
        +options: DumpOptions
        +help_requested: bool
        +version_requested: bool
    }
    class DumpOptions {
        +target: string
        +section: Section
        +format: Format
        +hexdump: optional~HexdumpRequest~
        +exclusive: bool
    }
    class DumpResult {
        +media: optional~MediaInfo~
        +layout: optional~VolumeLayout~
        +recorded_range: optional~RecordedRange~
        +file_set: optional~FileSetInfo~
        +tree: optional~TreeNode~
        +files_referencing_unrecorded: optional~uint64~
        +format_support: optional~FormatSupport~
        +xattr: optional~XattrDump~
        +capacity: optional~CapacityStats~
        +failures: ParseFailureLog
        +statistics: StatisticsView
        +hexdump: vector~byte~
        +annotated: optional~vector~AnnotatedBlock~~
    }
    class CapacityStats {
        +unrecoverable_bytes: uint64
        +padding_bytes: uint64
        +file_count: uint64
        +extent_count: uint64
        +max_extents: uint64
    }
    class XattrDump {
        +targets: vector~XattrTarget~
        +scanned_files: uint64
    }
    class XattrTarget {
        +path: string
        +ino: Ino
        +kind: FileKind
        +raw: vector~RawExtendedAttribute~
        +mapped: vector~XattrEntry~
    }
    class TreeNode {
        +name: string
        +ino: Ino
        +kind: FileKind
        +extents: vector~FileExtent~
        +symlink_target: optional~string~
        +children: vector~TreeNode~
    }
    class TreeView {
        +root: TreeNode
        +files_referencing_unrecorded: uint64
    }
    class Reporter {
        <<interface>>
        +render(result, opts, out) void
    }
    class TextReporter
    class JsonReporter
    class JsonWriter
    class ObjectScope
    class ArrayScope

    Reporter <|.. TextReporter
    Reporter <|.. JsonReporter
    DumpResult *-- TreeNode
    DumpResult *-- XattrDump
    DumpResult *-- CapacityStats
    DumpCli ..> CapacityStats
    XattrDump *-- XattrTarget
    TreeView *-- TreeNode
    DumpCli ..> TreeView
    DumpCli ..> ParsedCommand
    ParsedCommand *-- DumpOptions
    DumpCli ..> DumpResult
    DumpCli ..> Reporter
    DumpCli --> DeviceOpener
    JsonReporter ..> JsonWriter
    JsonWriter ..> ObjectScope
    JsonWriter ..> ArrayScope
```

### build_tree_view

**説明**: `Reporter`はファイルシステムレイヤーの型（`MetadataTree`/`Node`）を見ない。
見せると出力のテストがツリーの構築経路（デバイス・UDFレイヤー）を通らないと
書けなくなる。写す作業を`tree_view.hpp`の一群の関数へ1か所に集め、`Reporter`は
`DumpResult`だけを消費する。

**責務**: `DirectoryTreeBuilder` が返した `MetadataTree` を、表示用の値 (`TreeNode`) へ写す。
記録済み範囲の外を指すエクステントを持つファイルを数えるのもここで行う (F-19)。

```cpp
struct TreeView {
    TreeNode      root;
    std::uint64_t files_referencing_unrecorded = 0;  // 1 ファイルに複数該当しても 1
};

// range が nullptr のときは範囲外を数えない (F-19)
[[nodiscard]] TreeView build_tree_view(const MetadataTree& tree, const PartitionMapper& partitions,
                                       const RecordedRangeMap* range);

// 指定したノードを根とする部分木だけを写す (--section=tree --path=<path>)
[[nodiscard]] TreeView build_tree_view(const MetadataTree& tree, const PartitionMapper& partitions,
                                       const RecordedRangeMap* range, const Node& root,
                                       std::string name);

// 絶対パスが指すノードを引く (--path)。名前の比較はバイト列として行い、正規化しない
[[nodiscard]] const Node* resolve_path(const MetadataTree& tree, std::string_view path);

// 1 ファイル分の Extended Attribute を解析して写す (F-15)。Node の生バイト列を解析するだけでディスクは読まない
[[nodiscard]] XattrTarget build_xattr_target(const Node& node, std::string path, Logger& logger);

// ツリーを歩き、Extended Attribute を 1 件以上持つファイルを集める (F-15)。持たないファイルは targets に入れない
[[nodiscard]] XattrDump build_xattr_dump(const MetadataTree& tree, Logger& logger);
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `build_tree_view`（全木版） | `tree`: 元のツリー。`partitions`: partition mapping（`extents[].partition`の解決に使う）。`range`: 記録済み範囲（`nullptr`なら範囲外を数えず 0 とする）。範囲外かどうかは`refers_to_unrecorded()`（`functional-design-fs.md`「unrecorded_check」）で判定する | ルートから全体を写した`TreeView` | 失敗しない |
| `build_tree_view`（部分木版） | `root`: 部分木の根（`tree`に属するノードであること）。`name`: 根として表示する名前（絶対パスをそのまま渡してよい） | 部分木だけを写した`TreeView`。`files_referencing_unrecorded`は部分木の中だけを数える | 失敗しない |
| `resolve_path` | `path`: `/`で始まる絶対パス。連続する`/`と末尾の`/`は無視する。`"/"`はルート自身を指す | 見つかったノードへのポインタ | 見つからなければ`nullptr` |
| `build_xattr_target` | `path`: 表示する絶対パス | 解析結果（`XattrTarget`） | 解析・マッピングの失敗は記録しない（同じ失敗はツリー構築時に`ParseFailureLog`へ入っている） |
| `build_xattr_dump` | なし | Extended Attribute を持つファイルの一覧（`XattrDump`）。同じinoには1度しか入らない（ハードリンクを二重に数えない）。持たないファイルは`targets`に入れない（BDの実ディスクでは Extended Attribute を持たないファイルが数千件並び、探しているものが見えなくなるため） | 失敗しない |
| `convert`（匿名名前空間） | `walk`: 走査の状態（ツリー・変換・記録済み範囲・範囲外のファイル数・祖先の ino）。`node`: 写すノード。`name`/`hidden`: 表示する名前と隠し属性 | 属性を写し、`fill_content`で内容を、`append_children`で子を埋めた`TreeNode`。解決できた長さがファイル長に届かなければ`extents_truncated`を立てる | 失敗しない |
| `fill_content`（匿名名前空間） | `walk`: 同上。`content`: ノードの内容。`out`: 書き込み先 | なし（`void`）。エクステントの列ならそれを写し、`counts_as_unrecorded`が真ならファイル数を 1 つ増やす。リンク先ならそれを写す。埋め込みデータは所在を持たないため何も写さない | 失敗しない |
| `counts_as_unrecorded`（匿名名前空間） | `walk`: 同上。`extents`: エクステントの列 | 記録済み範囲があり、`refers_to_unrecorded()`が真なら`true`。範囲が無ければ`false` | 失敗しない |
| `append_children`（匿名名前空間） | `walk`/`node`/`out`: 同上 | なし（`void`）。子を`convert`で写して積む。本体の無い子と祖先に戻る子は飛ばす | 失敗しない |
| `split_path`（匿名名前空間） | `path`: パス | `/`で区切った空でない要素の列 | 失敗しない |
| `find_child`（匿名名前空間） | `children`: 子の列。`name`: 名前 | 名前がバイト列として一致する子 | 無ければ`nullptr` |
| `make_xattr_target`（匿名名前空間） | `tools`: 解析とマッピングの部品と、失敗を捨てる記録先。`node`: ノード。`path`: 表示するパス | ノードの 2 つの Extended Attribute の領域を`append_attributes`で解析した属性と、それを写した結果を持つ`XattrTarget` | 失敗しない |
| `append_attributes`（匿名名前空間） | `tools`: 同上。`out`: 積み先。`space`: 領域。`origin`: どちらの領域か。`path`: 記録に載せるパス | なし（`void`）。空でなければ解析して積む | 失敗しない |
| `scan_xattr`（匿名名前空間） | `walk`: 走査の状態（ツリー・部品・結果・辿った ino）。`node`: ノード。`path`: そのパス | なし（`void`）。まだ辿っていない ino なら数え、Extended Attribute を 1 件以上持てば`targets`へ積み、子を`scan_xattr_child`で辿る | 失敗しない |
| `scan_xattr_child`（匿名名前空間） | `walk`: 同上。`entry`: 子。`path`: 親のパス | なし（`void`）。本体があれば`join_path`で作ったパスで`scan_xattr`を呼ぶ | 失敗しない |
| `join_path`（匿名名前空間） | `parent`: 親のパス。`name`: 名前 | 親が`/`で終わっていなければ`/`を挟んでつないだパス | 失敗しない |

非メンバ関数群でありクラスではないため、アクセス列・フィールド一覧の対象外
（`functional-design-udf-descriptor.md`の`crc_ccitt`/`pathname`等と同じ扱い）。`TreeView`も同様にメソッドを
持たない値型のため、独立見出しの対象外とする（当初のタスク記載の誤り）。

**設計上の要点**:
- **`Reporter` にファイルシステムレイヤーの型 (`MetadataTree` / `Node`) を見せない**。
  見せると、出力のテストがツリーの構築経路 (デバイス・UDF レイヤー) を通らないと書けなくなる。
  写す作業をこの 1 か所へ集め、`Reporter` は `DumpResult` だけを消費する
- ルートの名前は `/` とする。`Node` は自分の名前を持たない (名前は親の FID 側にある)
- 同じ ino が祖先に現れる枝はそこで打ち切る。`DirectoryTreeBuilder` の出力では
  循環が構築時に切られているため起きないが、`MetadataTree` を直接組み立てた値も
  受け取れるため、入力が循環していても停止することを保証する

### compute_capacity

**説明**: BD-R の容量の消費（回収できなくなった量・パディングによる浪費・エクステント数）を、ディスクの内容から求める。`rurifs-dump`は別のプロセスでマウントしていないディスクを読むため、マウント中のプロセスが数えた値は使えない。

**責務**: ツリーが指す領域と、記録済みの範囲を突き合わせて`CapacityStats`を返す。ディスクを読まない。`CapacityStats`は`DumpResult`が持つ値型なので`reporter.hpp`に置く（`Reporter`がファイルシステムレイヤーの型を見ないため）。

```cpp
struct CapacityStats {
    std::uint64_t unrecoverable_bytes = 0;  // 回収不能バイト数
    std::uint64_t padding_bytes = 0;        // パディングによる浪費バイト数
    std::uint64_t file_count = 0;           // 実データのエクステントを持つ通常ファイルの数
    std::uint64_t extent_count = 0;         // その実データのエクステントの合計
    std::uint64_t max_extents = 0;          // 1 ファイルあたりの最大
};

[[nodiscard]] CapacityStats compute_capacity(const MetadataTree& tree,
                                             const PartitionMapper& partitions,
                                             const RecordedRangeMap& range);
```

**値の求め方**: 単位は ECC ブロック（32 論理ブロック）で、バイト数は論理ブロック数 × 2,048 である。

1. 範囲は、データの Partition（`PartitionEntry`の`starting_location`から`length_blocks`）の中の、`range.recorded_parts()`が返す記録済みの部分である。Partition の外（ボリューム構造）は数えない
2. 使用中とするのは、ファイルの種別 0（`kRecorded`）のエクステントの物理範囲（長さは論理ブロックへ切り上げる）、`PartitionMapper::metadata_extents()`（Metadata File の領域）、Metadata File・Mirror・Bitmap File の File Entry（`PartitionEntry::metadata_payload`の ICB を`to_physical()`で写した位置）である
3. 記録済みの ECC ブロックごとに、使用中の論理ブロック数`u`を数える。`u`が 0 なら 64 KiB を回収不能バイト数に足す。`0 < u < 32`なら、残りの`32 − u`ブロックをパディングによる浪費バイト数に足す
4. エクステント数は、実データのエクステントを 1 つ以上持つ通常ファイルについて数える。ハードリンクは ino ごとに 1 ファイルと数える。穴（種別 1・2）は数えない

回収不能に入るのは、書き換え前の領域、縮小・`O_TRUNC`・`PUNCH_HOLE`で外れた領域、POW の置き換え先（File Entry の上書きは記録のたび、LVID の上書きは書き込みをしたマウントごとに、NWA が進む分）、Metadata File から外れた古いメタデータ、Metadata File の Allocation Extent Descriptor である。Allocation Extent Descriptor は位置を取り出す関数が無く、使用中に数えられない（連鎖 1 つにつき ECC ブロック 1 つ）。経路別には分けない。ディスクの上では旧領域と縮小などを見分けられないためである。

使用中の物理範囲を集めて整列・結合し、記録済みの部分の ECC ブロックごとに`u`を求める。メモリは使用中の範囲の数に比例し、計算量は記録済みの ECC ブロックの数と使用中の範囲の数の和に比例する（ECC ブロックは昇順に処理し、結合した範囲の走査位置を ECC ブロックの間で持ち越す）。

**メソッド一覧**:

| メソッド／関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `compute_capacity` | `public` | `tree`: ツリー。`partitions`: 論理位置を物理位置へ写す部品。`range`: トラックごとの記録済み範囲を読んだ`RecordedRangeMap` | `CapacityStats`。上の求め方による | 失敗しない。写せないエクステントは使用中に数えない（`ParseFailureLog`に記録済み） |
| `Interval` | `-`（匿名名前空間） | `start`/`end`: 物理 LBA の半開区間 | 使用中の範囲 1 つ | - |
| `add_blocks` | `-`（匿名名前空間） | `used`: 使用中の範囲。`start`/`count`: 物理 LBA と論理ブロック数 | なし（`void`）。範囲を足す | 失敗しない |
| `add_physical_extent` | `-`（匿名名前空間） | `used`/`extent`: 同上と物理範囲 | なし（`void`）。`add_blocks`を呼ぶ | 失敗しない |
| `add_icb` | `-`（匿名名前空間） | `used`/`partitions`/`icb`: 同上と ICB の論理位置 | なし（`void`）。物理位置へ写せたら 1 ブロックを足す | 写せなければ足さない |
| `add_metadata_file_entries` | `-`（匿名名前空間） | `used`/`partitions`: 同上 | なし（`void`）。Metadata Partition の Metadata File・Mirror・Bitmap File の ICB を`add_icb`で足す | 失敗しない |
| `add_file_extents` | `-`（匿名名前空間） | `used`/`partitions`/`extents`: 同上とファイルのエクステント列 | 実データ（`kRecorded`）のエクステントの数。写せたものの範囲を足す | 写せないエクステントは数えるが範囲に足さない |
| `count_extents` | `-`（匿名名前空間） | `stats`: 結果。`recorded`: 実データのエクステントの数 | なし（`void`）。0 でなければ、ファイル数・合計・最大を更新する | 失敗しない |
| `visit_node` | `-`（匿名名前空間） | `node`/`partitions`/`used`/`stats`: ノードと部品と結果 | なし（`void`）。外部エクステントを持つノードの使用中の範囲を足し、通常ファイルならエクステント数を数える | 失敗しない |
| `merged` | `-`（匿名名前空間） | `used`: 使用中の範囲 | 開始位置で整列し、重なり・隣接を結合した範囲 | 失敗しない |
| `used_blocks` | `-`（匿名名前空間） | `used`: 結合した範囲。`cursor`: 走査の開始位置（呼び出しの間で持ち越す）。`first`/`last`: 数える範囲 | その範囲の中の使用中の論理ブロック数。`first`より前で終わる範囲を`cursor`で読み飛ばす | 失敗しない |
| `count_ecc_block` | `-`（匿名名前空間） | `used`/`cursor`/`first`/`last`/`stats`: 同上と結果 | なし（`void`）。使用中が 0 なら回収不能に、一部ならパディングに足す | 失敗しない |
| `count_recorded_part` | `-`（匿名名前空間） | `used`/`cursor`/`part`/`stats`: 同上と記録済みの部分 | なし（`void`）。部分を ECC ブロックに分けて`count_ecc_block`を呼ぶ | 失敗しない |

### annotate_block

**説明**: `--hexdump --annotate` のために、ブロックの先頭の descriptor（File Identifier Descriptor なら続く File Identifier Descriptor も）を解釈し、フィールドごとの
位置・長さ・名前・解釈した値を返す (F-11)。`Reporter` はこれをバイト列と並べて出す。

```cpp
[[nodiscard]] std::vector<AnnotatedBlock> annotate_block(std::span<const std::byte> block, Lba lba);
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `annotate_block` | `block`: 1 論理ブロック分（読めた分が短ければそれまで）。`lba`: その位置（ボリューム構造の descriptor の Tag Location の照合と`problem`の位置に使う。ファイル構造の descriptor（タグ 256 以上）の Tag Location は partition 内の論理ブロック番号であり、ブロックの位置から求めるには Partition Map が要るため、記録された値で照合する） | 解釈した`AnnotatedBlock`の並び。先頭は offset 0 の descriptor で、それが File Identifier Descriptor（FID）なら、記録長ずつ進めて続く FID も要素にする（次の位置が FID でない・記録長が求められない（タグの検査（Tag Checksum・CRC・Descriptor Version）に通らない）・記録長がブロックの終わりを越えるところで止め、そこは要素にも`problem`にもしない。ディレクトリの終わりより後ろは descriptor ではなく、ディレクトリが次のブロックへ続くときは最後の FID がブロックの終わりで切れうるためである。タグの検査に通る FID は、名前を復号できないなど`problem`を持っても要素にする）。各要素は、全ゼロなら`all_zero`だけを立てる。タグの checksum が合わない・Tag Identifier が未知・タグより短いブロックは、`descriptor`と`fields`を空にして`problem`に理由を入れる。それ以外は種類の名前とフィールドを入れ、`DescriptorFactory::parse()`が CRC・Tag Location などの不一致を返したら`problem`にも入れる | 失敗しない（解釈できないことは`problem`で返す） |
| `annotate_at`（匿名名前空間） | `whole`: ブロック。`offset`: descriptor の位置。`lba`: ブロックの位置 | `offset`から始まる descriptor 1 つを`annotate_block`の仕様どおりに解釈した`AnnotatedBlock`。フィールドの位置はブロックの先頭からにする | 失敗しない |
| `next_file_identifier`（匿名名前空間） | `block`: ブロック。`current`: 直前の要素 | `current`が FID で、その記録長の後ろにも記録長を求められる FID があれば、それを`annotate_at`で解釈した要素 | 続かなければ`std::nullopt` |
| `record_length_at`（匿名名前空間） | `block`: ブロック。`offset`: 位置 | 記録された Tag Location で照合して`DescriptorFactory::recover_record_length()`が返した記録長 | タグを検査できない、または記録長がブロックの残りを越えれば`std::nullopt` |
| `find_layout`（匿名名前空間） | `tag_identifier`: Tag Identifier | 種類ごとの表（名前・ICB Tag を持つか・フィールドの並び） | 未知なら`nullptr` |
| `append_fields`（匿名名前空間） | `block`: ブロック。`specs`: フィールドの並び（位置・長さ・名前・値を解釈する関数）。`fields`: 積み先 | `specs`を先頭から`append_field`で積み、すべて積めれば`true` | `append_field`が`false`を返したところで止めて`false` |
| `append_field`（匿名名前空間） | `block`: ブロック。`spec`: フィールド 1 つ。`fields`: 積み先 | 長さ 0 なら積まずに`true`。それ以外は`spec`の位置から長さ分を切り出し、位置・長さ・名前と、`spec`の関数で解釈した値を積んで`true` | 位置か長さがブロックに収まらなければ積まずに`false` |
| `append_integrity_tables`（匿名名前空間） | `block`: LVID のブロック。`fields`: 積み先 | なし（`void`）。Number of Partitions から位置を求め、Free Space Table・Size Table と、続く Implementation Use の各フィールドを積む | 失敗しない（収まらない分は積まない） |
| `append_file_identifier_parts`（匿名名前空間） | `block`: FID から始まるバイト列。`fields`: 積み先 | なし（`void`）。Implementation Use・File Identifier・Padding（4 バイト境界まで）を積む | 失敗しない（同上） |
| `append_rest`（匿名名前空間） | `block`: ブロック。`fields`: 最後の要素のフィールド | なし（`void`）。最後のフィールドの後ろがあれば`(rest)`として積む | 失敗しない |
| `unsigned_field`（匿名名前空間） | `block`: 使わない。`field`: フィールド | `field_integer`で読んだ値の 10 進 | 失敗しない |
| `checksum_field`（匿名名前空間） | `block`: ブロック。`field`: Tag Checksum | 記録値の 10 進に、ブロックの先頭 16 バイトのうち 5 バイト目を除く和の下位 8 ビットと合えば` (ok)`、合わなければ` (mismatch)`を付けた文字列（ブロックに無いバイトは 0 とする） | 失敗しない |
| `crc_field`（匿名名前空間） | `block`: ブロック。`field`: Descriptor CRC | 記録値の 10 進に、タグの後ろから Descriptor CRC Length バイトの`crc_ccitt`と合えば` (ok)`、合わなければ` (mismatch)`を付けた文字列 | CRC の範囲がブロックを越えれば、記録値に` (crc length exceeds the block)`を付けた文字列 |
| `extent_field`（匿名名前空間） | `block`: 使わない。`field`: extent_ad | `length=<長さ> location=<位置>` | 失敗しない |
| `lb_addr_field`（匿名名前空間） | `block`: 使わない。`field`: lb_addr | `lb_addr_text`の文字列 | 失敗しない |
| `long_ad_field`（匿名名前空間） | `block`: 使わない。`field`: long_ad | `length=<長さ> `に続けて`lb_addr_text`の文字列 | 失敗しない |
| `timestamp_field`（匿名名前空間） | `block`: 使わない。`field`: timestamp | `to_time_point()`で UTC にした ISO 8601 の文字列 | 欄が範囲外（`has_out_of_range_fields()`）なら`std::nullopt` |
| `regid_field`（匿名名前空間） | `block`: 使わない。`field`: regid | Identifier を`EntityId::identifier_string()`で文字列にし、`"`で囲んだもの | 失敗しない |
| `dstring_field`（匿名名前空間） | `block`: 使わない。`field`: dstring | `OstaCompressedUnicode::decode_dstring`で復号した文字列を`"`で囲んだもの | 復号できなければ`(not a valid dstring)` |
| `charspec_field`（匿名名前空間） | `block`: 使わない。`field`: charspec | `type=<Character Set Type>` | 失敗しない |
| `file_identifier_field`（匿名名前空間） | `block`: 使わない。`field`: File Identifier | `OstaCompressedUnicode::decode_cs0`で復号した文字列を`"`で囲んだもの | 復号できなければ`(not a valid file identifier)` |
| `bytes_field`（匿名名前空間） | `block`: 使わない。`field`: バイト列 | すべて 0 なら`(all zero)`、それ以外は`-` | 失敗しない |
| `lb_addr_text`（匿名名前空間） | `reader`: lb_addr の先頭を指す読み出し位置 | `lbn=<番号> partition=<番号>` | 失敗しない（読めない欄は 0） |
| `read_little_endian`（匿名名前空間） | `reader`: 読み出し位置。`length`: バイト数 | リトルエンディアンで組み立てた値 | 読めなければ`std::nullopt` |
| `field_integer`（匿名名前空間） | `field`: フィールド | フィールド全体を`read_little_endian`で読んだ値 | 失敗しない（読めなければ 0） |
| `integer_at`（匿名名前空間） | `block`: ブロック。`offset`: 位置。`length`: バイト数 | `offset`から`length`バイトを`read_little_endian`で読んだ値 | 失敗しない（読めなければ 0） |
| `is_all_zero`（匿名名前空間） | `bytes`: バイト列 | すべて 0 なら`true` | 失敗しない |
| `ok_or_mismatch`（匿名名前空間） | `matches`: 一致したか | ` (ok)`か` (mismatch)` | 失敗しない |
| `block_problem`（匿名名前空間） | `lba`/`code`/`detail`: 位置・種別・理由 | `problem`に入れる`Error` | 失敗しない |

非メンバ関数でありクラスではないため、アクセス列・フィールド一覧の対象外。

**設計上の要点**:
- **descriptor の種類はタグの Tag Identifier で見分ける**。利用者に種類を指定させない。
  `DescriptorFactory` が解析する 20 種類（タグ 1〜9、256〜266）を対象にする
- フィールドの並びは、種類ごとの表（位置・長さ・名前・値を解釈する関数）で持つ。値はフィールドの型（数値・checksum・CRC・extent_ad・
  long_ad・lb_addr・timestamp・regid・dstring・charspec・バイト列）ごとに共通の解釈で出す。checksum と CRC は、
  ブロックから計算し直した値と合うかも示す。ICB Tag を持つ種類は ICB Tag の各フィールドも出す
- LVID は Number of Partitions に応じて長さの変わる表の後に、UDF が定める Implementation Use（ファイル数・
  ディレクトリ数など）を持つ。この部分も位置を計算してフィールドとして出す
- 決まった部分より後ろ（Allocation Descriptor の並び、Implementation Use など長さが変わる部分）は、
  1 つの「残り」(`(rest)`) のフィールドとして Raw データで示す。「残り」はブロックの最後の descriptor にだけ付ける。
  ブロックに収まらないフィールドは出さない
- File Entry などのアドレスは partition の中の論理アドレスのまま出す。物理位置へのマッピングには、
  ボリュームの情報（Partition Map）が要るためである
- `--count` で複数ブロックを指定したら、各ブロックの先頭を descriptor として解釈する。続く FID も要素にするのは、
  ディレクトリの中身では FID が詰めて並び、先頭の 1 つだけでは名前が読めないためである。FID の可変部（Implementation Use・
  File Identifier・Padding）も位置を計算してフィールドとして出し、File Identifier は名前に復号する

### DumpCli

**説明**: `rurifs-dump`のフロントエンド。本ツールにおける構成の起点
（composition root）であり、デバイスレイヤーとUDFレイヤーの部品を直接組み立てる。
FUSEレイヤーには依存しない。ファイルシステムレイヤーの型（`MetadataTree`）は
`DirectoryTreeBuilder::build()`の戻り値として実装ファイル（`dump_cli.cpp`）にのみ
現れ、ヘッダと`Reporter`は表示用の値（`DumpResult`）だけを扱う。

**責務**: CLI オプションを解析し、解析パイプラインを組み立て、結果を `Reporter` へ渡す。
本ツールにおける**構成の起点 (composition root)** であり、デバイスレイヤーと
UDF レイヤーの部品を直接扱う（親文書「レイヤー間の規則」）。

`Section`/`Format`/`DumpOptions`/`DumpResult`等の値型は`reporter.hpp`に
あり、`Reporter`と共有する（「Reporter」節を参照。ここでは再掲しない）。

```cpp
// parse() の結果。--help / --version を DumpOptions に持たせないのは、それが**実行条件ではない**
// ためである。どちらも解析に成功したうえで「実行しない」ことを表す
struct ParsedCommand {
    DumpOptions options;
    bool        help_requested = false;     // -h / --help
    bool        version_requested = false;  // -V / --version
};

inline constexpr int kExitSuccess = 0;
inline constexpr int kExitFailure = 1;         // 起動失敗
inline constexpr int kExitParseFailures = 3;   // 解析を完走したが、失敗した descriptor がある
inline constexpr std::uint32_t kMaxHexdumpBlocks = 128;    // --count の上限
inline constexpr std::size_t kMaxRecordedFailures = 64;    // 記録する解析失敗の件数の上限

class DumpCli {
public:
    explicit DumpCli(DeviceOpener& opener) noexcept;

    // 値は --name=value 形式でのみ受け取る。--name value を認めないのは、
    // 「値を取り忘れたオプション」と「値を持たないオプション」を綴りだけで
    // 区別できるようにするためである
    [[nodiscard]] static Result<ParsedCommand> parse(int argc, const char* const* argv);

    static void write_usage(std::ostream& out);

    static void write_version(std::ostream& out);

    // 戻り値がそのままプロセスの終了ステータスになる (0 / 1 / 3)
    [[nodiscard]] int run(const DumpOptions& options, std::ostream& out, std::ostream& err);

private:
    DeviceOpener& opener_;
};

struct FileTreeInputs {
    DeviceIoLock&            lock;
    const RecordedRangeMap&  range;
    Statistics&              statistics;
    Logger&                  logger;
    const VolumeLayout&      layout;
    const RecordedRangeMap*  capacity_range = nullptr;  // --section=capacity で BD-R のときだけ値を持つ。トラックを読んだ範囲
};

// 色付けを行うかを返すプレディケート関数。外界を触らない純関数にしてあるのは、
// TTY と環境変数の組み合わせをテストから直接与えられるようにするためである
bool should_colorize(Format format, bool tty, bool no_color) noexcept;

// FileTreeInputs（走査の起点で組み立てた部品一式。どれも所有しない）を受け、
// File Set を読み、要求されていればツリーも歩いて DumpResult を埋める。
// ここが rurifs-dump における block / UDF / ファイルシステムレイヤーの
// 組み立て場所である (F-11 の構成の起点)。DumpCli::run() から呼ぶ
Result<void> collect_file_tree(const FileTreeInputs& inputs, const DumpOptions& options,
                               DumpResult& result);
```

> **M2-c 時点の実装**:
> - `--section` は `xattr` を含むすべての区間を受け付ける。拒否される綴りは無い
> - `--path` は `--section=xattr` / `tree` にだけ付けられる。他の区間に付けると
>   `kInvalidOption` として弾く。区間が対象を 1 件に絞る意味を持たないためである
> - `run()` は `err` を引数で受け取る。`std::cerr` を直に書くとテストから検証できないため
> - `--hexdump` は一度に読める論理ブロック数を `kMaxHexdumpBlocks`(128) までに制限し、
>   1 コマンドの転送上限 (A-11) を超える要求は I/O を発行する前に弾く

**メソッド一覧**:

| メソッド／関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `DumpCli()`（コンストラクタ） | `public explicit` | `opener`: 対象を開く`DeviceOpener` | - | - |
| `parse` | `public static` | `argc`/`argv`: コマンドライン引数。値は`--name=value`形式でのみ受け取る。`-h`/`-V`は`--help`/`--version`と同じに扱う | 解析結果（`ParsedCommand`）。ヘルプか版の要求が立っていれば対象を求めない | 誤りがあれば`kInvalidOption`（`detail`に理由を入れる）。ヘルプか版の要求があっても、ほかのオプションの誤りはエラーにする |
| `write_usage` | `public static` | `out`: 出力先 | なし（`void`） | 失敗しない |
| `write_version` | `public static` | `out`: 出力先 | なし（`void`）。`rurifs-dump <版>`の 1 行を書く。版は CMake の`project()`の`VERSION`（`kVersion`） | 失敗しない |
| `run` | `public` | `options`: 実行条件。`out`/`err`: 出力先 | プロセスの終了ステータス（0/1/3）。`journal`があれば`report_journal()`の戻り値を返す。無ければ`opener_.open(options.target, options.exclusive)`で対象を開いてから解析する | 開けなければ`err`へ理由を出して 1 |
| `collect_file_tree`（非メンバ関数） | `public` | `inputs`: 組み立てに使う部品一式。`options`: 要求された区間と`--path`（ツリーを歩くのは`kTree`・`kXattr`・`kCapacity`のときだけ）。`result`: 書き足す先 | なし（`Result<void>`） | `--path`が指すノードが無ければ`kNotFound`。媒体側の解析失敗は`result.failures`へ積み、ここでは返さない |
| `should_colorize`（非メンバ関数） | `public` | `format`: 出力形式（JSONは常に色を付けない）。`tty`: 出力先が端末か。`no_color`: `NO_COLOR`環境変数の有無 | 色付けを行うかどうか | 失敗しない |
| `apply_argument` | `-`（匿名名前空間） | `state`: 解析中の`ParsedCommand`と、`--hexdump`まわりの指定。`argument`: 引数 1 つ | なし（`Result<void>`）。`=`の手前の名前で`find_option`が引いたオプションなら`invoke_option`へ、`--`で始まらなければ`set_target`へ渡す | 未知のオプションは`kInvalidOption`。渡した先の失敗はその`Error` |
| `find_option` | `-`（匿名名前空間） | `name`: オプション名 | オプションの表（名前・値を取るか・ハンドラ）の行 | 無ければ`nullptr` |
| `invoke_option` | `-`（匿名名前空間） | `spec`: 表の行。`state`: 同上。`argument`: 引数。`separator`: `=`の位置 | なし（`Result<void>`）。値を取るかが表と合えば、ハンドラへ値（無ければ空）を渡す | 合わなければ`kInvalidOption`。ハンドラの失敗はその`Error` |
| `handle_format` | `-`（匿名名前空間） | `state`: 解析中の状態。`value`: `--format`の値 | なし（`Result<void>`）。`text`/`json`に応じて出力形式を書く | それ以外の値は`kInvalidOption` |
| `handle_section` | `-`（匿名名前空間） | `state`: 同上。`value`: `--section`の値 | なし（`Result<void>`）。`parse_section()`で引いた区間を書く | 未知の区間は`kInvalidOption` |
| `handle_path` | `-`（匿名名前空間） | `state`: 同上。`value`: `--path`の値 | なし（`Result<void>`）。パスを書く。区間との組み合わせは、オプションの並び順に依存させないため`finish`で見る | `/`で始まらなければ`kInvalidOption` |
| `handle_lba` | `-`（匿名名前空間） | `state`: 同上。`value`: `--lba`の値 | なし（`Result<void>`）。`to_number`で読んだ値を書く | `to_number`の失敗 |
| `handle_count` | `-`（匿名名前空間） | `state`: 同上。`value`: `--count`の値 | なし（`Result<void>`）。`to_number`で読んだ値を書く | `to_number`の失敗。0、または`kMaxHexdumpBlocks`を超えれば`kInvalidOption` |
| `handle_session` | `-`（匿名名前空間） | `state`: 同上。`value`: `--session`の値 | なし（`Result<void>`）。`to_number`で読んだ値をセッション番号として書く | `to_number`の失敗。0、または 65535 を超えれば`kInvalidOption` |
| `handle_hexdump` | `-`（匿名名前空間） | `state`: 同上。`value`: 使わない | なし（`Result<void>`）。`--hexdump`の指定を立てる | 失敗しない |
| `handle_annotate` | `-`（匿名名前空間） | `state`: 同上。`value`: 使わない | なし（`Result<void>`）。`--annotate`の指定を立てる | 失敗しない |
| `handle_no_exclusive` | `-`（匿名名前空間） | `state`: 同上。`value`: 使わない | なし（`Result<void>`）。`exclusive`を`false`にする | 失敗しない |
| `handle_journal` | `-`（匿名名前空間） | `state`: 同上。`value`: ディレクトリ | なし（`Result<void>`）。`journal`に入れる | 空なら`kInvalidOption` |
| `finish_journal` | `-`（匿名名前空間） | `state`: 引数を読み終えた状態 | なし（`Result<void>`）。`journal`があるとき`finish`が呼ぶ | 対象か、ディスクを読むときだけ意味を持つオプション（オプションの表の`reads_disc`。`--format`・`--journal`・`--help`・`--version`のほかすべて）があれば`kInvalidOption` |
| `handle_help` | `-`（匿名名前空間） | `state`: 同上。`value`: 使わない | なし（`Result<void>`）。ヘルプの要求を立てる（`-h`も同じ） | 失敗しない |
| `handle_version` | `-`（匿名名前空間） | `state`: 同上。`value`: 使わない | なし（`Result<void>`）。版の要求を立てる（`-V`も同じ） | 失敗しない |
| `to_number` | `-`（匿名名前空間） | `text`: 文字列 | 全体を 10 進数として読んだ値 | 読めない、または読み残しがあれば`kInvalidOption` |
| `set_target` | `-`（匿名名前空間） | `state`: 同上。`argument`: 対象 | なし（`Result<void>`）。対象を書く | 2 つ目の対象なら`kInvalidOption` |
| `finish` | `-`（匿名名前空間） | `state`: 引数を読み終えた状態 | なし（`Result<void>`）。ヘルプか版の要求があれば何も確かめない。`journal`があれば`finish_journal`だけを行う。それ以外は対象があることを確かめ、`reject_stray_path`と`finish_hexdump`を順に行う | 対象が無ければ`kInvalidOption`。呼び先の失敗はその`Error` |
| `reject_stray_path` | `-`（匿名名前空間） | `state`: 同上 | なし（`Result<void>`） | `--path`があり、区間が`accepts_path`に当たらなければ`kInvalidOption` |
| `accepts_path` | `-`（匿名名前空間） | `section`: 区間 | `kXattr`か`kTree`なら`true` | 失敗しない |
| `finish_hexdump` | `-`（匿名名前空間） | `state`: 同上 | なし（`Result<void>`）。`--hexdump`があれば`--lba`・`--count`（既定 1）・`--annotate`から`HexdumpRequest`を作る。無ければ`reject_stray_hexdump_options`を行う | `--hexdump`に`--lba`が無い、または`--session`と併せたら`kInvalidOption` |
| `reject_stray_hexdump_options` | `-`（匿名名前空間） | `state`: 同上 | なし（`Result<void>`） | `--hexdump`無しで`--lba`・`--count`・`--annotate`のどれかがあれば`kInvalidOption` |
| `invalid_option` | `-`（匿名名前空間） | `detail`: 理由 | `kInvalidOption`の`Error` | 失敗しない |
| `analyse` | `-`（匿名名前空間） | `options`: 実行条件。`device`: 開いた対象。`out`/`err`: 出力先 | 終了ステータス。`collect`で`DumpResult`を埋め、統計を写して`render`し、`exit_status`を返す | `collect`が失敗すれば（出す対象が決まらない）、解析結果を書かずに`err`へ理由を出して 1 |
| `collect` | `-`（匿名名前空間） | `options`: 実行条件。`lock`/`statistics`/`logger`: 部品。`result`: 書き込み先 | なし（`Result<void>`）。`--hexdump`なら`read_hexdump`、それ以外は`probe_volume`を行う | `probe_volume`の失敗 |
| `probe_volume` | `-`（匿名名前空間） | 同上 | なし（`Result<void>`）。媒体を識別し、`collect_recorded_range`・`VolumeProbe::probe()`（`--session`が無ければ`TreeStartAcceptance`を渡す）・`classify_format()`（失敗時は`classify_partial`）を行い、`--section=summary`なら`collect_session`を行う。対応する形式で`wants_file_set`が真なら`walk_file_tree`を呼ぶ（`--section=capacity`で BD-R でなければ File Set もツリーも読まない） | `--session`の番号がセッションの一覧に無ければ`kNotFound`（一覧を読めなかったときはその失敗に説明を足した`Error`）。`collect_file_tree`の失敗はその`Error`。媒体の識別と探索の失敗は`result.failures`へ積み、成功を返す |
| `collect_recorded_range` | `-`（匿名名前空間） | `lock`: 部品。`range`: 読み込み先。`result`: 書き込み先 | なし（`Result<void>`）。`refresh()`した記録済み範囲とトラックごとの範囲を`result.recorded_range`へ写す | `refresh()`の失敗を`RecordedRange`として記録して返す |
| `collect_session` | `-`（匿名名前空間） | `lock`: 部品。`layout`: 読んだボリューム。`result`: 書き込み先 | なし（`void`）。`layout.session`があればそれを、無ければ READ TRACK INFORMATION のトラック 1 のセッション番号と開始位置を`result.session`へ書く | 問い合わせの失敗は`Session`として記録する |
| `classify_partial` | `-`（匿名名前空間） | `attempt`: 探索に失敗したボリュームの読めた段階まで。`media`: 媒体情報 | Blu-ray 以外の媒体（`is_unsupported_media()`）なら`kUnsupportedMedia`。ブランクなら`kBlankMedium`。VRS を読み終えて AVDP を読めていなければ`classify_format()`の判定 | それ以外は`std::nullopt`（判定しない） |
| `dump_tree_build_config` | `-`（匿名名前空間） | なし | メタデータの上限を 256 MiB にした`TreeBuildConfig` | 失敗しない |
| `wants_tree` | `-`（匿名名前空間） | `section`: 区間 | `kTree`・`kXattr`・`kCapacity`なら`true` | 失敗しない |
| `wants_file_set` | `-`（匿名名前空間） | `section`: 区間 | `kFileSet`・`kSummary`か、`wants_tree`が真なら`true` | 失敗しない |
| `collect_capacity` | `-`（匿名名前空間） | `tree`/`partitions`: ツリーと部品。`range`: `capacity_range`。`result`: 書き込み先 | なし（`void`）。`compute_capacity()`の結果を`result.capacity`へ書く | 失敗しない |
| `walk_file_tree` | `-`（匿名名前空間） | `options`/`lock`/`range`/`media`/`layout`/`statistics`/`logger`/`result`: 実行条件と部品 | なし（`Result<void>`）。`--section=capacity`で媒体が BD-R でなければ何もしない。BD-R なら、`sequential_without_pow`を立てた`media`の写しで`RecordedRangeMap`を作り、`read_capacity_range`で読んで`FileTreeInputs::capacity_range`に入れ、`collect_file_tree`を呼ぶ。他の区間では範囲を作らない | `collect_file_tree`の失敗。`read_capacity_range`が失敗したら`collect_file_tree`を呼ばず成功を返す（失敗は`failures`にある） |
| `read_capacity_range` | `-`（匿名名前空間） | `lock`: 部品。`range`: 読み込み先。`result`: 書き込み先 | なし（`Result<void>`）。渡された`RecordedRangeMap`へ、トラックごとの範囲を`refresh()`で読む | 失敗は`RecordedRange`の失敗と同じく`failures`へ`CapacityRange`として積んで返す |
| `read_hexdump` | `-`（匿名名前空間） | `lock`: 部品。`request`: 読む範囲。`result`: 書き込み先 | なし（`void`）。READ(10) で読んだ分を`result.hexdump`へ書き、`--annotate`なら`annotate_blocks`を行う | 読めなければ`HexDump`として記録する |
| `annotate_blocks` | `-`（匿名名前空間） | `request`: 読んだ範囲。`result`: 書き込み先 | なし（`void`）。ブロックごとに`annotate_block()`した要素を`result.annotated`へ積む | 要素が`problem`を持てば、その descriptor の名前（無ければ`Descriptor`）で記録する |
| `render` | `-`（匿名名前空間） | `options`: 実行条件。`result`: 結果。`out`: 出力先 | なし（`void`）。JSON なら`JsonReporter`、テキストなら標準出力が端末かと`NO_COLOR`から`should_colorize()`で決めた`TextReporter`で出す | 失敗しない |
| `exit_status` | `-`（匿名名前空間） | `failures`: 解析の失敗 | 空なら 0、それ以外は 3 | 失敗しない |
| `collect_tree` | `-`（匿名名前空間） | `tree`/`partitions`/`range`: ツリーと部品。`options`: 実行条件。`result`: 書き込み先 | なし（`Result<void>`）。`--path`があればその部分木、無ければ全体を`build_tree_view()`で写し、`store_tree`で書く。記録済み範囲を読めていなければ範囲を渡さない（`range_if_known`） | `--path`が指すノードが無ければ`kNotFound` |
| `collect_xattr` | `-`（匿名名前空間） | `tree`/`options`/`result`: 同上。`logger`: 出力先 | なし（`Result<void>`）。`--path`があればそのファイル 1 件を Extended Attribute が無くても対象として、無ければ`build_xattr_dump()`の結果を書く | 同上 |
| `range_if_known` | `-`（匿名名前空間） | `range`: 記録済み範囲。`result`: 結果 | 記録済み範囲を読めていれば`range`、読めていなければ`nullptr` | 失敗しない |
| `store_tree` | `-`（匿名名前空間） | `view`: 写したツリー。`result`: 書き込み先 | なし（`void`）。根を書き、記録済み範囲を読めていれば範囲外を指すファイルの数も書く | 失敗しない |
| `path_not_found` | `-`（匿名名前空間） | `path`: パス | `kNotFound`の`Error` | 失敗しない |
| `record_error` | `-`（匿名名前空間） | `failures`: 記録先。`descriptor`: ラベル。`error`: 失敗 | なし（`void`）。`kExcluded`の記録を積む | 失敗しない |
| `main`（`src/dump/main.cpp`） | - | `argc`/`argv`: コマンドライン引数 | 終了ステータス。`parse`し、ヘルプか版の要求ならそれを標準出力へ出して 0、それ以外は`PosixSystemCalls`と`make_device_opener(calls)`で作った開き方を`DumpCli`へ渡した`run`の戻り値 | `parse`が失敗すれば理由と使用法を標準エラー出力へ出して 1 |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `opener_` | `private` | 対象を開く`DeviceOpener`。テスト用でないプログラムでは実ドライブを開く`ScsiDeviceOpener` |

**依存関係**: `DeviceOpener` / `DeviceSession`(デバイスレイヤー)、
`VolumeProbe` / `TreeStartAcceptance` / `PartitionMapper` / `AllocationDescriptorReader` / `DirectoryTreeBuilder`
(UDF レイヤー)、`build_tree_view()`、`Reporter`。
**ファイルシステムレイヤーのマウント機構 (`FileSystem` / `SnapshotSource` / `Snapshot` /
`AttrPolicy` / `XattrView`) と FUSE レイヤーには依存しない** (F-11)。
`DirectoryTreeBuilder` が返す `MetadataTree` / `Node` は値として読むだけであり、
読むのは、表示用の値へ写す `tree_view.hpp` の関数と、容量を求める `compute_capacity()`（`capacity.hpp`）に限る

**設計上の要点**:
- **`--journal=`はディスクを開かない別の経路である**。`run()`は、`--journal=`があれば`DeviceOpener`を使わず、`report_journal()`（`src/dump/journal_report.cpp`）で出力する（functional-design-dump-output.md「ジャーナルの出力（`--journal=`）」）。`report_journal(directory, format, out, err)`は、ディレクトリ名から`journal_key_of_directory()`で識別鍵を求め（16 進 32 文字。`.rejected-`以降は見ない）、`PosixFileCalls`の`JournalStore::open_for_reading()`で`.seg`を読み（`lock`を取らない）、`decode_changes()`・`decode_discs()`で解いて出す。出力は`TextReporter`・`JsonReporter`を通さない（レコードの一覧はディスクの解析結果`DumpResult`と別の形のため）。ディレクトリでない・名前が識別鍵でない・`.seg`を読めない・先頭が合わなければ`err`へ理由を出して 1

- 記録済み範囲を読めなかった（`recorded_range`が`nullopt`）ときは、範囲外を指すファイルを数えない（`build_tree_view()`へ`nullptr`を渡し、
  `DumpResult::files_referencing_unrecorded`を`nullopt`のままにする）。数えないことを 0 件と区別するためである (F-19)
- `recorded_range.tracks`は`RecordedRangeMap::tracks()`をそのまま写す。SRM-POW の BD-R ではセッションごとに LRA が異なり、
  最後のトラックの値（`lra`・`recorded_end`）だけでは途中のトラックの未記録が分からないためである
- **終了ステータスは `run()` が単独で決める**。0 = `failures` が空 / 3 = `failures` が非空。
  1 は `parse()` の失敗とデバイスを開けなかった場合と、`--path`・`--session` が指す対象が媒体に無い場合
  （`--session` ではセッションの一覧を読めなかった場合を含む）である
- `--session`を指定しなければ、`VolumeProbe::probe()`に`TreeStartAcceptance`を渡す。マウントと同じ規則で、
  ツリーの起点を読めない候補のセッションも飛ばし、マウントと同じセッションを読むためである (F-11)。
  `TreeStartAcceptance`と`collect_file_tree()`は、無名名前空間の`dump_tree_build_config()`が返す同じ`TreeBuildConfig`を使う。
  飛ばした候補は`ParseFailureLog`に載るため、終了ステータスは 3 になる
- `--session` に`RecordedRangeMap::has_session()`が偽の番号を指定したら、`VolumeProbe::probe()`を呼ぶ前に`kNotFound`を返す。
  読む対象が決まらないため、解析結果を出さない（終了ステータス 1）。
  `RecordedRangeMap::refresh()`が失敗していたときは、`kNotFound`ではなく`refresh()`のエラーを、
  セッションの一覧を読めなかったという説明を付けて返す。番号が無いのではなく一覧を得られなかったことを区別するためである
- 読んだセッション（`DumpResult::session`）は`--section=summary`のときだけ、ボリュームを読めたかによらず求める。`VolumeLayout::session`があればその値を使い、
  無ければ（セッションの一覧を持たない媒体）READ TRACK INFORMATION でトラック 1 のセッション番号と開始位置を得る。
  失敗したら`nullopt`のままにし、`record_error()`で`"Session"`として記録する（`recorded_range`と同じ扱い）。
  マウントのコマンドを増やさないため、この問い合わせを`RecordedRangeMap`に持たせない
- `DeviceOpener::open()` に排他（`O_EXCL`）を求めるのは、`--no-exclusive` 未指定のときだけである。イジェクトは抑止しない
  （抑止せず、`MediumWatch::start_watching()` も呼ばないため、`DeviceSession` はメディア交換を検出せず、UNIT ATTENTION は出し直す）
- `DirectoryTreeBuilder::build()` を呼ぶのは `--section=tree` / `xattr` / `capacity` のときだけとする。
  `--section=summary` でツリー全体を読むと、確認したいだけの利用者に不要な I/O を強いる
- `--section=fileset` / `summary` では `DirectoryTreeBuilder::read_file_set()` だけを呼び、
  ツリーを組み立てない。File Set Descriptor は 1 ブロックで読めるため、
  `summary` に含めても読み出しの量は増えない。`--section=tree` でも `file_set` を
  出すのは、ツリーの起点が File Set Descriptor だからである
- 解析が途中で失敗しても `DumpResult` を組み立てて `Reporter` へ渡す。
  `VolumeProbe::probe()`が失敗したときも、`VolumeProbe::last_attempt()`を`layout`にして、読めた段階までを出す (F-11)。
  媒体の情報は`media`に`layout`と別に持ち、ボリュームを読めなくても出す。`layout`が`std::nullopt`なのは
  媒体を識別できずボリュームを探さなかったときだけで、そのときも`failures`を出力するために描画は必ず行う
- `probe()`が失敗したときの F-04 の判定（`format_support`）は、無名名前空間の`classify_partial()`が決める。
  Blu-ray 以外の媒体なら`kUnsupportedMedia`、ブランクなら`kBlankMedium`、VRS を読み終えて AVDP を読めていなければ`classify_format()`の判定（`kNotUdf`・`kNoAnchor`）、
  それ以外は判定しない（`nullopt`）。AVDP より後の段階で失敗したボリュームは、欠けた descriptor のために
  判定が別の理由（Domain Identifier が違うなど）に化けるためである。読めなかった理由は`failures`が持つ
- `MountLifecycle` と異なり**ステートマシンを持たない**。一度きりの直線的な処理であり、
  メディア交換による無効化に相当する状態遷移が存在しないため
- `collect_file_tree()` は、`MountLifecycle` と共有する `TreeBuildPipeline`（[functional-design-udf-tree.md](functional-design-udf-tree.md)
  「TreeBuildPipeline」）を自分のスタックに置いて部品を組み立てる。`TransferUnit`/`MetadataPartition`の2つの
  失敗点を区別する`TreeBuildFailure::stage`を見て、`"TransferUnit"`/`"MetadataPartition"`
  いずれかのラベルで`record_error()`する
- ツリー構築中に持つメタデータの上限（`TreeBuildConfig::metadata_cache_bytes`）は 256 MiB とする。
  `rurifs-dump` には`cache_size`の起動オプションが無いため、`rurifs`の`cache_size`の既定と同じ値を使う

### Reporter

**説明**: `Reporter`が`DumpResult`/`DumpOptions`/`std::ostream`だけに依存するのは、
**テストが`DumpResult`を直接組み立てて全出力を検証できる**ようにするためである。
実デバイスも仮想ディスクイメージも要らず、出力の分岐を品質ゲートに乗せられる。
`Section`/`Format`等の値型と、それらを扱う非メンバ関数群
（`to_string`/`parse_section`/`to_hex`/`to_octal`/`format_iso8601`等）も
`Reporter`と同じヘッダ（`reporter.hpp`）にあり、`TextReporter`/`JsonReporter`の
双方が使うためここで扱う。

**責務**: `DumpResult` を人間可読テキストまたは JSON へ整形する抽象を定める。**解析は一切行わない。**

```cpp
enum class Section : std::uint8_t {
    kVrs, kAnchor, kVds, kPartition, kFileSet, kTree, kXattr, kCapacity, kSummary,
};

inline constexpr std::array<Section, 9> kAllSections{
    Section::kVrs,  Section::kAnchor, Section::kVds,      Section::kPartition, Section::kFileSet,
    Section::kTree, Section::kXattr,  Section::kCapacity, Section::kSummary,
};

enum class Format : std::uint8_t { kText, kJson };

[[nodiscard]] std::string_view to_string(Section section) noexcept;
[[nodiscard]] std::optional<Section> parse_section(std::string_view name) noexcept;
[[nodiscard]] bool is_mapped(PartitionMapKind kind) noexcept;
[[nodiscard]] std::string to_hex(std::span<const std::byte> bytes);
[[nodiscard]] std::string to_hex(std::uint64_t value, std::size_t digits);
[[nodiscard]] std::string to_octal(std::uint32_t value, std::size_t digits);
[[nodiscard]] std::string format_iso8601(FileTime time);
[[nodiscard]] std::span<const std::byte> block_bytes(std::span<const std::byte> hexdump,
                                                     const AnnotatedBlock& block,
                                                     const HexdumpRequest& request) noexcept;

struct HexdumpRequest {
    std::uint64_t lba = 0;
    std::uint32_t count = 1;    // 論理ブロック数。既定 1
    bool          annotate = false;  // --annotate。フィールドごとに解釈して出す
};

struct DumpOptions {
    std::string                   target;      // ブロックデバイスノード
                                               // (sg 文字デバイスは受け付けない。A-12)
    Section                       section{Section::kSummary};
    Format                        format{Format::kText};
    std::optional<HexdumpRequest> hexdump;     // --hexdump
    std::optional<std::string>    path;        // --path。xattr / tree の対象を 1 件に絞る
    std::optional<std::uint16_t>  session = std::nullopt;  // --session。読むセッション。nullopt ならマウントと同じ規則で選ぶ
    bool                          exclusive{true};   // --no-exclusive で false
    std::optional<std::string>    journal;     // --journal=。ジャーナルのディレクトリ（ディスクを開かない）
};

struct RecordedTrackView {
    std::uint16_t      session = 0;
    Lba                start = 0;
    std::optional<Lba> last_recorded_address;   // LRA が無効なら nullopt
    std::optional<Lba> recorded_end;            // トラック全域が記録済みなら nullopt
};

struct RecordedRange {
    std::optional<Lba>             last_recorded_address;
    std::optional<Lba>             recorded_end;
    std::vector<RecordedTrackView> tracks;       // SRM-POW の BD-R 以外では空
};

// 読んだセッション。JSON の session になる
struct ReadSession {
    std::uint16_t number = 0;
    Lba           start = 0;
};

// 表示用のツリーノード。ファイルシステムレイヤーの型 (MetadataTree / Node) はここに
// 現れない。写す作業は build_tree_view() が行う（「build_tree_view」節を参照）
struct TreeNode {
    std::string                name;
    Ino                        ino = 0;
    FileKind                   kind = FileKind::kUnsupported;
    std::uint64_t               size = 0;
    bool                        hidden = false;
    std::uint32_t               link_count = 1;
    std::uint32_t               uid = 0;
    std::uint32_t               gid = 0;
    std::uint32_t               mode = 0;
    std::uint64_t               blocks = 0;
    bool                        has_named_streams = false;
    std::uint64_t               covered_length = 0;
    bool                        extents_truncated = false;
    bool                        refers_to_unrecorded = false;  // 記録済み範囲の外を指す (F-19)
    Timestamps                  times;
    std::vector<FileExtent>     extents;
    std::optional<std::string>  symlink_target;
    std::vector<TreeNode>       children;
};

struct XattrTarget {
    std::string                       path;    // 絶対パス。ルートは "/"
    Ino                               ino = 0;
    FileKind                          kind = FileKind::kUnsupported;
    std::vector<RawExtendedAttribute> raw;     // 媒体上の Extended Attribute。マッピングされないものも含む
    std::vector<XattrEntry>           mapped;  // マッピング後の xattr
};

struct XattrDump {
    std::vector<XattrTarget> targets;
    std::uint64_t            scanned_files = 0;  // 走査したファイル数。--path 指定時は 1
};

// --hexdump --annotate が解釈した 1 フィールド。バイト列は持たず、offset・length はそのブロックの中の範囲を表す
struct AnnotatedField {
    std::size_t offset = 0;     // ブロックの先頭からの位置
    std::size_t length = 0;
    std::string name;
    std::optional<std::string> value;  // 解釈した値。無効な日時のときだけ nullopt
};

// --hexdump --annotate が解釈した 1 つの descriptor (解釈できなければそのブロック)
struct AnnotatedBlock {
    Lba                   lba = 0;
    std::size_t           offset = 0;   // ブロックの中での descriptor の先頭位置
    std::string_view      descriptor;   // descriptor の種類の名前。解釈できなければ空。静的な文字列を指す
    bool                  all_zero = false;
    std::optional<Error>  problem;      // 解釈できない理由、または検査の不一致 (CRC・Tag Location)
    std::vector<AnnotatedField> fields; // descriptor でなければ空
};

struct DumpResult {
    std::optional<MediaInfo>     media;        // identify_media() の結果。識別できなければ nullopt
    std::optional<VolumeLayout>  layout;       // 読めた段階まで (stages)。ボリュームを探さなかったときだけ nullopt
    std::optional<RecordedRange> recorded_range;  // 媒体を識別できないか、記録済み範囲を読むコマンドが失敗すれば nullopt
    std::optional<ReadSession>   session;      // --section=summary で媒体を識別できたときだけ値を持つ。READ TRACK INFORMATION が失敗すれば nullopt
    std::optional<FileSetInfo>   file_set;     // 読まなかった / 読めなかった場合は nullopt
    std::optional<TreeNode>      tree;         // --section=tree のときだけ値を持つ
    std::optional<std::uint64_t> files_referencing_unrecorded;  // --section=tree でツリーを作れ、記録済み範囲を読めたときだけ値を持つ
    std::optional<FormatSupport> format_support;  // F-04 の判定。識別できないか、判定しない (classify_partial) ときは nullopt
    std::optional<XattrDump>     xattr;        // --section=xattr のときだけ値を持つ
    std::optional<CapacityStats> capacity;     // --section=capacity で、媒体が BD-R で求められたときだけ値を持つ
    ParseFailureLog              failures{0};
    StatisticsView               statistics;   // Statistics は atomic を持ちコピーできない
    std::vector<std::byte>       hexdump;      // --hexdump で読み出せたバイト列
    std::optional<std::vector<AnnotatedBlock>> annotated;  // --hexdump --annotate で読めたときだけ値を持つ。要素の位置は lba と offset が示す
};

class Reporter {
public:
    Reporter() = default;
    Reporter(const Reporter&) = delete;
    Reporter& operator=(const Reporter&) = delete;
    virtual ~Reporter() = default;

    virtual void render(const DumpResult& result,
                        const DumpOptions& options,
                        std::ostream&      out) = 0;
};
```

**メソッド一覧**:

| メソッド／関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `Reporter()`（コンストラクタ） | `public` | なし | - | - |
| `~Reporter()`（デストラクタ） | `public virtual` | なし | なし | - |
| `render` | `public pure virtual` | `result`: 整形対象。`options`: 実行条件。`out`: 出力先 | なし（`void`） | 実装依存（解析は一切行わない） |
| `to_string(Section)`（非メンバ関数） | `public` | 変換したい列挙値 | 空でないASCII文字列 | 失敗しない |
| `parse_section`（非メンバ関数） | `public` | `name`: CLIの`--section`指定名 | 対応する`Section` | 未知の綴りなら`std::nullopt` |
| `is_mapped`（非メンバ関数） | `public` | `kind`: `PartitionMapKind` | rurifsが partition mapping を実装している種別かどうか（`kind: "virtual"`と`kind: "sparable"`は`false`） | 失敗しない |
| `to_hex`（`span<const std::byte>`、非メンバ関数） | `public` | `bytes`: 変換対象 | 小文字16進の文字列（JSONの`_hex`接尾辞の値になる） | 失敗しない |
| `to_hex`（`uint64_t, digits`、非メンバ関数） | `public` | `value`: 変換対象。`digits`: 桁数 | `digits`桁の小文字16進の文字列。上位はゼロで埋める | 失敗しない |
| `to_octal`（非メンバ関数） | `public` | `value`: 変換対象（`st_mode`）。`digits`: 桁数 | `digits`桁の8進文字列。テキスト出力とJSON出力で綴りを1つに保つため、JSONでも数値ではなく文字列にする（先頭のゼロが数値では失われるため） | `st_mode`の種別ビットは`digits`に収まらず落ちるが、種別は別途`kind`が伝える |
| `format_iso8601`（非メンバ関数） | `public` | `time`: 変換対象 | ISO 8601のUTC表記（`YYYY-MM-DDTHH:MM:SSZ`。年の桁数は`functional-design-dump-output.md`の JSON 出力の規則に従う） | 失敗しない |
| `block_bytes`（非メンバ関数） | `public` | `hexdump`: `--hexdump` で読めたバイト列。`block`: `annotated` の要素。`request`: `--hexdump` の要求 | `(block.lba - request.lba) * 論理ブロック長` から最大 1 論理ブロック分。`hexdump` の外なら空 | 失敗しない |
| `hex_digit`（`reporter.cpp`の匿名名前空間） | `-` | `nibble`: 0〜15 | 小文字の 16 進の 1 桁 | 失敗しない |
| `append_padded`（匿名名前空間） | `-` | `text`: 積み先。`value`: 値。`digits`: 桁数 | なし（`void`）。`value`を`digits`桁の 10 進で、上位をゼロで埋めて積む（`format_iso8601`が使う） | 失敗しない |

**依存関係**: `DumpResult` / `DumpOptions` / `std::ostream` のみ。
デバイスレイヤーにも UDF レイヤーにも依存しない

**設計上の要点**:

- Reporter が値型だけに依存するのは、**テストが `DumpResult` を直接組み立てて
  全出力を検証できる**ようにするためである。実デバイスも仮想ディスクイメージも要らず、
  出力の分岐（解析失敗あり / なし、色付けあり / なし、各 `--section`）を
  構造カバレッジ 100% の品質ゲートに乗せられる
- **`Reporter` はコピーを `delete` する**（多態基底の切り取り防止）。ムーブ演算は
  宣言しない。コピーを `delete` するとムーブは暗黙にも宣言されず、右辺値は delete した
  コピーに束縛されるため、**ムーブを書かなくても複製は防げる**からである。
  `Reporter` は基底として参照で扱う型であり、値としてムーブする用途がない
  （ムーブ演算を宣言しない選択が構造カバレッジの都合だった時期があるが、
  その制約は ADR A-13 の廃止とともに消えている。[architecture.md](../architecture.md)）

### TextReporter

**説明**: `DumpResult`を人間可読なテキストへ整形する`Reporter`の実装。TTY判定と
`NO_COLOR`の解釈は`DumpCli`が行い、結果を`bool color`として渡す（`isatty(3)`を
直接呼ぶとテストから色付き出力を検証できなくなるため）。

**責務**: `DumpResult`を人間可読テキストへ整形する。**解析は一切行わない。**

```cpp
class TextReporter final : public Reporter {
public:
    explicit TextReporter(bool color) noexcept;   // 色付けの可否は呼び出し元が決める

    void render(const DumpResult& result, const DumpOptions& options,
                std::ostream& out) override;

private:
    bool color_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `TextReporter()`（コンストラクタ） | `public explicit` | `color`: ANSIエスケープを用いるか（呼び出し元が決める） | - | - |
| `render` | `public override` | `result`: 整形対象。`options`: 実行条件。`out`: 出力先 | なし（`void`） | 失敗しない（解析は一切行わない） |

以下はすべて`text_reporter.cpp`の匿名名前空間の関数で、アクセスは`-`である。書く内容の形は
[functional-design-dump-output.md](functional-design-dump-output.md)「テキスト出力」が定める。`palette`は色付けの有無を
値の差として持つ見出しと失敗の色（色を付けないときは空文字列）であり、描画側に色の分岐を置かない。
いずれも失敗しない。

| 関数 | 引数の意味 | 戻り値の意味 |
|---|---|---|
| `write_body` | `result`/`options`: `render`と同じ | なし（`void`）。ボリュームを読めていなければ空の`VolumeLayout`で`write_section`を呼ぶ |
| `write_section` | `layout`: 読めたボリューム。ほかは同上 | なし（`void`）。区間に応じて`write_summary`か、`write_skipped_reason`に続けて区間の節を書く。列挙に無い区間は、使えないことを書く |
| `write_summary` | 同上 | なし（`void`）。対象・媒体・形式の判定・セッション・記録済み範囲と、VRS から File Set Descriptor までの各節を書く |
| `write_skipped_reason` | `support`: 形式の判定 | なし（`void`）。判定が`kSupported`でなければ`write_format_support`を呼ぶ |
| `write_format_support` | `palette`: 色。`support`: 形式の判定 | なし（`void`）。判定が無ければ何も書かない。`kSupported`なら`supported`、それ以外は失敗の色で`not supported`と理由（`to_string(FormatSupport)`）を書く |
| `write_media` | `media`: 媒体情報 | なし（`void`）。種類とブロック数の行と、Disc Status の行を書く。無ければ`(not read)`と書く |
| `write_session` | `session`: 読んだセッション | なし（`void`）。番号と開始位置を書く。無ければ何も書かない |
| `write_recorded` | `range`: 記録済み範囲 | なし（`void`）。LRA と記録済みの終わりの行に続け、トラックごとに番号・セッション・開始位置・LRA・記録済みの終わり（無ければ`whole track`）を書く。範囲が無ければ何も書かない |
| `write_optional_lba` | `value`: 位置 | なし（`void`）。位置を書く。無ければ`unknown`と書く |
| `write_recognition` | `palette`: 色。`layout`: ボリューム | なし（`void`）。見出しに続け、VRS の識別子と位置を 1 行ずつ書く。VRS を読めていなければ`write_not_read` |
| `write_anchors` | `palette`/`layout`: 同上 | なし（`void`）。見出しに続け、AVDP ごとに位置と Main / Reserve VDS の長さ・位置を書く。読めていなければ`write_not_read` |
| `write_descriptors` | `palette`/`layout`: 同上 | なし（`void`）。見出しに続け、PVD の行（ボリューム識別子・ボリュームセット識別子の 16 進・Implementation Identifier）、LVD の行（Logical Volume Identifier・File Set の位置）、`write_partitions`、`write_integrity`を書く。読めていなければ`write_not_read` |
| `write_partition_maps` | `palette`/`layout`: 同上 | なし（`void`）。見出しに続け、partition ごとに`write_partition_line`と`write_metadata_payload`を書く。読めていなければ`write_not_read` |
| `write_file_set` | `palette`: 色。`file_set`: File Set Descriptor の要点 | なし（`void`）。見出しに続け、位置とルートの ICB の位置の行、File Set Identifier・Logical Volume Identifier・File Set Number の行を書く。無ければ`write_not_read` |
| `write_partitions` | `layout`: ボリューム | なし（`void`）。partition ごとに`write_partition_line`を呼ぶ |
| `write_partition_line` | `partition`: partition | なし（`void`）。Partition Reference Number・種別・開始位置・ブロック数・空きブロック数と`write_support_note`の 1 行を書く |
| `write_support_note` | `kind`: 種別 | なし（`void`）。partition mapping を実装していない種別（`is_mapped()`が偽）なら`(not supported)`を書く |
| `write_metadata_payload` | `payload`: Metadata Partition の要素 | なし（`void`）。Metadata File の位置と Allocation Unit Size・Alignment Unit Size の行、Mirror File の位置の行、`write_bitmap_icb`、Duplicate Flag の行を書く。無ければ何も書かない |
| `write_bitmap_icb` | `icb`: Bitmap File の位置 | なし（`void`）。位置の行を書く。無ければ何も書かない |
| `write_logical_address` | `address`: 論理アドレス | なし（`void`）。`(partition, 論理ブロック番号)`を書く |
| `write_integrity` | `layout`: ボリューム | なし（`void`）。LVID の種別（`integrity_type_name`）・ファイル数・ディレクトリ数・Next Unique ID の行を書く。LVID が無ければ何も書かない |
| `integrity_type_name` | `type`: Integrity Type | 0 なら`open`、1 なら`close`、それ以外は`unknown` |
| `write_heading` | `palette`: 色。`title`: 見出し | なし（`void`）。見出しの色で`title`の 1 行を書く |
| `write_not_read` | なし | なし（`void`）。`(not read)`の 1 行を書く |
| `write_tree` | `result`: 結果 | なし（`void`）。ツリーを`write_tree_node`で書き、`count_tree`の数と`write_failure_count`・`write_unrecorded_note`の注記を続ける。ツリーが無ければその旨を書く |
| `write_tree_node` | `node`: ノード。`line_prefix`: その行の罫線。`child_prefix`: 子の行に続ける罫線 | なし（`void`）。`write_tree_line`でノードの行を書き、`write_tree_children`で子を書く |
| `write_tree_children` | `node`: ノード。`prefix`: 罫線 | なし（`void`）。子ごとに、最後の子なら`└── `と空白、それ以外は`├── `と`│`を罫線に足して`write_tree_node`を呼ぶ |
| `write_tree_line` | `node`/`prefix`: 同上 | なし（`void`）。名前・種別・大きさ・更新日時・ino・エクステント数・モード・所有者の 1 行を、桁をそろえて書く |
| `name_column` | `node`: ノード。`prefix`: 罫線 | 罫線に、`append_escaped`した名前と、`append_directory_mark`・`append_symlink_target`・`append_hidden_mark`・`append_unrecorded_mark`の印を続けた文字列 |
| `append_escaped` | `text`: 積み先。`name`: 文字列 | なし（`void`）。0x20 未満のバイトは`\x`と 16 進 2 桁、0x7F は`\x7f`、それ以外はそのまま積む |
| `append_directory_mark` | `text`: 積み先。`node`: ノード | なし（`void`）。ルート（名前が`/`）以外のディレクトリなら`/`を積む |
| `append_symlink_target` | `text`: 積み先。`target`: リンク先 | なし（`void`）。リンク先があれば` -> `と、`append_escaped`したリンク先を積む |
| `append_hidden_mark` | `text`: 積み先。`hidden`: 隠し属性 | なし（`void`）。隠しなら` [hidden]`を積む |
| `append_unrecorded_mark` | `text`: 積み先。`refers_to_unrecorded`: 記録済み範囲の外を指すか | なし（`void`）。指すなら` [unrecorded]`を積む |
| `size_column` | `node`: ノード | シンボリックリンクなら`-`、それ以外は`format_size`で書いた大きさ |
| `format_size` | `bytes`: バイト数 | 1 MiB 未満はバイト数の 10 進。それ以上は`format_scaled`で、1 GiB 未満は`MiB`、1 TiB 未満は`GiB`、それ以上は`TiB`の単位 |
| `format_scaled` | `bytes`: バイト数。`unit`: 単位のバイト数。`suffix`: 単位の名前 | `bytes ÷ unit`の整数部、小数 1 桁（切り捨て）、空白、`suffix`を並べた文字列 |
| `modify_column` | `times`: 日時 | 更新日時の ISO 8601。無効なら`-` |
| `short_kind_name` | `kind`: 種別 | 種別の短い名前（`dir`・`file`等。未対応は`?`） |
| `display_width` | `text`: UTF-8 の文字列 | UTF-8 の後続バイト（上位 2 ビットが`10`）を数えないバイト数 |
| `pad_to` | `text`: 文字列。`width`: 幅 | なし（`void`）。`display_width`が`width`に満たなければ空白で埋め、届いていれば空白を 1 つ足す |
| `write_right_aligned` | `text`: 文字列。`width`: 幅 | なし（`void`）。`text`のバイト数が`width`に満たなければ左を空白で埋めて書く |
| `write_extent_count` | `node`: ノード | なし（`void`）。エクステントが 2 つ以上なら`extents=<数>`を書く |
| `write_owner_id` | `identifier`: uid / gid | なし（`void`）。未設定（`kUnsetOwnerId`）なら`-`、それ以外は値を書く |
| `count_tree` | `node`: 根。`counts`: 積み先 | なし（`void`）。ディレクトリとそれ以外の数を数える |
| `write_failure_count` | `failures`: 解析の失敗 | なし（`void`）。1 件以上なら`, <件数> parse failures (see below)`を書く |
| `write_unrecorded_note` | `count`: 範囲外を指すファイルの数 | なし（`void`）。数えていれば`<数> files reference unrecorded areas`の行を書く |
| `write_xattr` | `palette`: 色。`result`: 結果 | なし（`void`）。見出しに続け、対象ごとに`write_xattr_target`を書き、最後に持つファイルの数と走査した数を書く。読めていなければ`(not read)`と書く |
| `write_capacity` | `palette`: 色。`result`: 結果 | なし（`void`）。`[Capacity]`の見出しの下に、回収不能・パディングのバイト数とエクステント数の平均・最大・ファイル数を書く。値が無ければ、媒体が BD-R なら`(not read)`、そうでなければ`(BD-R only)`を書く |
| `write_extents_average` | `out`: 出力先。`stats`: 容量 | なし（`void`）。`extent_count ÷ file_count`を小数点以下 2 桁に四捨五入して書く。ファイルが 0 件なら`0.00` |
| `write_xattr_target` | `target`: 対象 1 件 | なし（`void`）。パス・ino・種別の行、`raw`の件数と`write_raw_attribute`、`mapped`の件数と`write_mapped_attribute`を書く |
| `write_raw_attribute` | `attribute`: 解析した属性 | なし（`void`）。Type・Subtype・Length・領域・識別子（`write_xattr_identifier`）・可変部のバイト数の行を書く |
| `write_mapped_attribute` | `entry`: 写した属性 | なし（`void`）。名前・値のバイト数・読み取り専用の印と`write_xattr_value`の行を書く |
| `write_xattr_identifier` | `identifier`: 識別子 | なし（`void`）。あれば`"`で囲んで、無ければ`-`を書く |
| `write_xattr_value` | `value`: 値 | なし（`void`）。先頭 32 バイトを 16 進で書き、それより長ければ`...`を続ける（1 件 64 KiB まであり、全部を書くと端末が値で埋まる） |
| `write_failures` | `palette`: 色。`failures`: 解析の失敗 | なし（`void`）。1 件以上あれば、見出しに続けて`write_failure`を 1 件ずつ書き、`write_truncation`を書く |
| `write_failure` | `palette`: 色。`failure`: 失敗 1 件 | なし（`void`）。失敗の色の位置・descriptor 名・種別・扱いと`write_detail`の 1 行を書く |
| `write_detail` | `detail`: 詳細 | なし（`void`）。空でなければ`: `に続けて書く |
| `write_truncation` | `failures`: 解析の失敗 | なし（`void`）。上限で捨てた件数があれば、記録した総数と示した数の行を書く |
| `write_hexdump` | `palette`: 色。`data`: 読んだバイト列。`request`: 読んだ範囲 | なし（`void`）。見出しに続け、`--lba`の位置をバイトにした値を先頭の位置として`write_hexdump_lines`を書く |
| `write_hexdump_lines` | `data`: バイト列。`base`: 先頭の位置（バイト） | なし（`void`）。16 バイトずつ`write_hexdump_line`で書く。位置の桁数は最後の行の位置から`offset_digits`で決める |
| `write_hexdump_line` | `offset`: 位置。`line`: 16 バイト以下。`digits`: 位置の桁数 | なし（`void`）。位置の 16 進、各バイトの 16 進 2 桁、縦棒で囲んだ`printable`の文字の 1 行を書く |
| `offset_digits` | `last_offset`: 最後の行の位置 | その位置の 16 進の桁数。8 より少なければ 8 |
| `printable` | `value`: 1 バイト | 0x20 以上 0x7F 未満ならその文字、それ以外は`.` |
| `write_annotated` | `palette`: 色。`result`: 結果。`request`: 読んだ範囲 | なし（`void`）。見出しに続け、要素ごとに`write_block_heading`を書く。フィールドがあれば`write_annotated_field`を 1 つずつ、無ければ全ゼロでない限り`write_hexdump_lines`でその要素のバイト列を書く。解釈の結果が無ければ`write_not_read` |
| `write_block_heading` | `palette`: 色。`block`: 要素 | なし（`void`）。LBA と、0 でなければ要素の位置（16 進 4 桁）に続け、全ゼロなら`(all zero)`、それ以外は種類の名前（無ければ`(not a descriptor)`）と、問題があれば失敗の色でその種別と詳細を書く |
| `write_annotated_field` | `block`: 要素のバイト列。`field`: フィールド | なし（`void`）。位置（16 進 4 桁）・`field_bytes`・名前・値（無ければ`(invalid)`）を、桁をそろえて 1 行に書く |
| `field_bytes` | `bytes`: フィールドのバイト列 | 先頭 8 バイトを 16 進 2 桁と空白で並べ、それより長ければ`...`を続けた文字列 |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `color_` | `private` | ANSIエスケープを用いるか |

**依存関係**: `Reporter`（基底）

**設計上の要点**:
- **TTY 判定と `NO_COLOR` の解釈は `DumpCli` が行い、結果を `bool color` として渡す。**
  `TextReporter` が `isatty(3)` を直接呼ぶと、テストから色付き出力を検証できなくなる。
  判定そのものは純関数 `should_colorize()` に切り出し、外界に触れる `isatty(3)` /
  `getenv(3)` の呼び出しだけを `DumpCli` に残す

### JsonReporter

**説明**: `DumpResult`をJSONへ整形する`Reporter`の実装。色付けの概念を持たない。

**責務**: `DumpResult`をJSONへ整形する。**解析は一切行わない。**

```cpp
class JsonReporter final : public Reporter {
public:
    static constexpr std::uint64_t kSchemaVersion = 5;   // 後述「スキーマの規約」

    void render(const DumpResult& result, const DumpOptions& options,
                std::ostream& out) override;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `render` | `public override` | `result`: 整形対象。`options`: 実行条件。`out`: 出力先 | なし（`void`） | 失敗しない（解析は一切行わない） |

以下はすべて`json_reporter.cpp`の匿名名前空間の関数で、アクセスは`-`である。書くキーと値の形は
[functional-design-dump-output.md](functional-design-dump-output.md)「JSON 出力スキーマ」が定める。いずれも失敗しない。

| 関数 | 引数の意味 | 戻り値の意味 |
|---|---|---|
| `wants` | `section`: 要求された区間。`wanted`: キーの区間 | `section`が`summary`か`wanted`なら`true` |
| `wants_partition_maps` | `section`: 要求された区間 | `partition`か、`wants(section, vds)`が真なら`true` |
| `wants_file_set` | `section`: 要求された区間 | `tree`・`xattr`か、`wants(section, fileset)`が真なら`true` |
| `read_stage` | `layout`: 読めたボリューム。`stage`: 段階の印 | その段階を読めていればボリューム、読めていなければ`nullptr`（キーを`null`にする） |
| `write_source` | `options`: 実行条件 | なし（`void`）。`source`に対象のパスを書く |
| `write_media` | `media`: 媒体情報。`section`: 区間 | なし（`void`）。`summary`のときだけ、`media`に種類・Disc Status・ブロック数を書く（無ければ`null`） |
| `write_recorded_range` | `range`: 記録済み範囲。`section`: 区間 | なし（`void`）。`summary`のときだけ、`recorded_range`に LRA・記録済みの終わり・`write_recorded_tracks`を書く（無ければ`null`） |
| `write_recorded_tracks` | `tracks`: トラックごとの範囲 | なし（`void`）。`tracks`の配列に、セッション・開始位置・LRA・記録済みの終わり（分からなければ`null`）を書く |
| `write_session` | `session`: 読んだセッション。`section`: 区間 | なし（`void`）。`summary`のときだけ、`session`に番号と開始位置を書く（無ければ`null`） |
| `write_recognition` | `layout`: ボリューム。`section`: 区間 | なし（`void`）。`vrs`か`summary`のとき、`volume_recognition_sequence`の配列に位置と識別子を書く（読めていなければ`null`） |
| `write_anchors` | `layout`/`section`: 同上 | なし（`void`）。`anchor`か`summary`のとき、`anchors`の配列に位置と Main / Reserve VDS（`write_extent`）を書く（読めていなければ`null`） |
| `write_primary` | `layout`/`section`: 同上 | なし（`void`）。`vds`か`summary`のとき、`primary_volume_descriptor`にボリューム識別子・ボリュームセット識別子の 16 進・Implementation Identifier・Logical Volume Identifier・File Set の位置と`write_integrity`を書く（読めていなければ`null`） |
| `write_integrity` | `integrity`: LVID の要点 | なし（`void`）。`logical_volume_integrity`に種別・ファイル数・ディレクトリ数・Next Unique ID・3 つのリビジョンを書く（無ければ`null`） |
| `write_partition_maps` | `layout`/`section`: 同上 | なし（`void`）。`wants_partition_maps`が真のとき、`partition_maps`の配列に、番号・Type（`map_type`）・種別・partition mapping を実装しているか・Partition Reference Number・開始位置・ブロック数・空きブロック数と`write_metadata_payload`を書く。非対応の種別も並べる（読めていなければ`null`） |
| `write_metadata_payload` | `payload`: Metadata Partition の要素 | なし（`void`）。Metadata File・Mirror File・Bitmap File（あれば）の位置と、Allocation Unit Size・Alignment Unit Size・Duplicate Flag を書く。無ければ何も書かない |
| `map_type` | `kind`: 種別 | Physical なら 1、それ以外は 2（Partition Map の Type） |
| `write_file_set` | `file_set`: File Set Descriptor の要点。`section`: 区間 | なし（`void`）。`wants_file_set`が真のとき、`file_set`に位置・ルートの ICB の位置・Logical Volume Identifier・File Set Identifier・File Set Number を書く（無ければ`null`） |
| `write_tree` | `tree`: 表示用ツリー。`section`: 区間 | なし（`void`）。`tree`のときだけ、`tree`に`write_tree_node`で根を書く（無ければ`null`） |
| `write_tree_node` | `node`: ノード | なし（`void`）。名前・ino・種別・大きさ・隠し属性・リンク数・uid / gid（`entry_owner_id`）・モードの 8 進の文字列・ブロック数・Named Stream の有無・`write_times`・リンク先・`write_extents`・エクステント数・読み出せる長さ・打ち切ったか・範囲外を指すかと、`write_tree_children`を書く |
| `write_tree_children` | `node`: ノード | なし（`void`）。`children`の配列に、子を`write_tree_node`で書く |
| `write_times` | `times`: 日時 | なし（`void`）。`times`にアクセス・更新・属性変更・生成の日時を書く（生成日時は`entry_optional_time`） |
| `write_extents` | `extents`: エクステント | なし（`void`）。`extents`の配列に、ファイル内の位置・長さ・partition・論理ブロック番号・種別を書く |
| `write_unrecorded_count` | `count`: 範囲外を指すファイルの数。`section`: 区間 | なし（`void`）。`tree`のときだけ`files_referencing_unrecorded`に書く（数えていなければ`null`） |
| `write_xattr` | `xattr`: Extended Attribute の結果。`section`: 区間 | なし（`void`）。`xattr`のときだけ、`xattr`に走査したファイル数と、`targets`の配列に`write_xattr_target`を書く（無ければ`null`） |
| `write_capacity` | `root`: ルート。`capacity`: 容量。`section`: 区間 | なし（`void`）。`capacity`の区間のときだけ書く。値が無ければ`null`、あれば`unrecoverable_bytes`・`padding_bytes`・`files`・`extents`・`extents_max` |
| `write_xattr_target` | `target`: 対象 1 件 | なし（`void`）。パス・ino・種別と、`raw`の配列に`write_raw_attribute`、`mapped`の配列に`write_mapped_attribute`を書く |
| `write_raw_attribute` | `attribute`: 解析した属性 | なし（`void`）。Type・Subtype・Length・領域・識別子（無ければ`null`）・可変部の長さと 16 進を書く |
| `write_mapped_attribute` | `entry`: 写した属性 | なし（`void`）。名前・値の長さと 16 進・読み取り専用かを書く |
| `write_format_support` | `support`: 形式の判定 | なし（`void`）。`format_support`に対応するかと理由（`to_string(FormatSupport)`）を書く（判定が無ければ`null`） |
| `write_path` | `path`: パス | なし（`void`）。`path`に書く（無ければ`null`） |
| `write_failures` | `failures`: 解析の失敗 | なし（`void`）。`parse_failures`の配列に位置・descriptor 名・種別・扱い・パス・詳細を書き、総数と、上限で捨てたかを書く |
| `write_statistics` | `statistics`: 統計 | なし（`void`）。`statistics`に統計の各値を書く |
| `write_hexdump` | `result`: 結果。`options`: 実行条件 | なし（`void`）。`--hexdump`のときだけ、`hexdump`に LBA・ブロック数・読んだバイト列の 16 進を書く |
| `write_annotated` | `result`/`options`: 同上 | なし（`void`）。`--hexdump --annotate`のときだけ、`annotated`の配列に要素ごとの LBA・位置・種類の名前（無ければ`null`）・全ゼロか・問題（無ければ`null`）と`write_annotated_fields`を書く（解釈の結果が無ければ`null`） |
| `write_annotated_fields` | `block`: 要素のバイト列。`fields`: フィールド | なし（`void`）。`fields`の配列に位置・長さ・バイト列の 16 進・名前・値（無ければ`null`）を書く |
| `write_block_address` | `parent`/`key`: 書き込み先。`address`: 論理アドレス | なし（`void`）。`partition`と`block`のオブジェクトを書く |
| `write_extent` | `parent`/`key`: 書き込み先。`extent`: extent_ad | なし（`void`）。`location`と`length`のオブジェクトを書く |
| `entry_number` | `scope`/`key`: 書き込み先。`number`: 64 ビットの符号無し整数 | なし（`void`）。`ObjectScope::entry()`へそのまま渡す。仮引数の型を固定し、多重定義の解決のためのキャストを呼び出し側から無くす |
| `entry_text` | `scope`/`key`: 同上。`text`: 文字列 | なし（`void`）。同上 |
| `entry_flag` | `scope`/`key`: 同上。`flag`: 真偽値 | なし（`void`）。同上 |
| `entry_optional_lba` | `scope`/`key`: 同上。`value`: 位置 | なし（`void`）。位置を書く（無ければ`null`） |
| `entry_time` | `scope`/`key`: 同上。`time`: 日時。`invalid`: 無効の印 | なし（`void`）。ISO 8601 の文字列を書く（無効なら`null`） |
| `entry_optional_time` | `scope`/`key`: 同上。`time`: 日時。`invalid`: 無効の印 | なし（`void`）。`entry_time`で書く（日時が無ければ`null`） |
| `entry_owner_id` | `scope`/`key`: 同上。`identifier`: uid / gid | なし（`void`）。値を書く（未設定の`kUnsetOwnerId`なら`null`） |
| `entry_symlink_target` | `scope`: 同上。`target`: リンク先 | なし（`void`）。`symlink_target`に書く（無ければ`null`） |

**フィールド一覧**: なし（データメンバを持たない。`kSchemaVersion`は`static constexpr`であり
インスタンス状態ではない）

**依存関係**: `Reporter`（基底）

**設計上の要点**:
- `JsonReporter` は色付けの概念を持たない（後述「カラーコーディング」）。
  `should_colorize()` が `Format` を受け取り、JSON なら常に false を返す

### JsonWriter

**説明**: JSONを逐次書き出すシリアライザ。出力先を所有せず、生存期間は呼び出し側
が保証する。ネストの整合は実行時に検査しない。入れ物は`ObjectScope`/`ArrayScope`
が開き、そのデストラクタが閉じる。閉じ方の取り違え・配列へのキー付け・
オブジェクトへのキー無しの値の書き込みは、いずれもコンパイルが通らない
（ADR A-22）。区切りの`,`と`:`は本クラスとスコープ型が補う。低レベルな書き込み
（`write_value`/`write_null`/`write_quoted`/`write_raw`）は`ObjectScope`/`ArrayScope`
からだけ呼ばれるため`private`とし、両者を`friend`にする。

**責務**: JSON を**書き出す**ための最小実装。外部ライブラリを使わない
（採用理由は親文書「技術スタック」および `architecture.md`「採用しない技術と理由」）。

```cpp
class ObjectScope;
class ArrayScope;

class JsonWriter {
public:
    explicit JsonWriter(std::ostream& out) noexcept;

    [[nodiscard]] ObjectScope object();   // デストラクタが } を書く
    [[nodiscard]] ArrayScope  array();    // デストラクタが ] を書く

private:
    friend class ObjectScope;
    friend class ArrayScope;

    void write_value(std::string_view text);
    // `const char*` は `bool` へ標準変換されるため、この多重定義がないと
    // `write_value("text")` が `write_value(true)` に解決されてしまう。
    void write_value(const char* text);
    void write_value(std::uint64_t number);
    void write_value(std::int64_t number);
    void write_value(bool flag);
    void write_null();
    void write_quoted(std::string_view text);   // 制御文字と " \ をエスケープ
    void write_raw(char character);

    std::ostream& out_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `JsonWriter()`（コンストラクタ） | `public explicit` | `out`: 書き出し先。所有せず、生存期間は呼び出し側が保証する | - | - |
| `object` | `public` | なし | オブジェクトのスコープ（`ObjectScope`。デストラクタが`}`を書く） | 失敗しない |
| `array` | `public` | なし | 配列のスコープ（`ArrayScope`。デストラクタが`]`を書く） | 失敗しない |
| `write_value`（5多重定義） | `private` | 書き出す値（文字列/整数/真偽値） | なし（`void`） | 失敗しない |
| `write_null` | `private` | なし | なし（`void`）。`null`を書く | 失敗しない |
| `write_quoted` | `private` | `text`: 書き出す文字列 | なし（`void`）。制御文字と`"`\`をエスケープし、0x7F以上は`\u00XX`へ逃がす | 失敗しない |
| `write_raw` | `private` | `character`: 書き出す1文字 | なし（`void`）。区切りの`,`/`:`等をエスケープせずそのまま書く | 失敗しない |
| `write_escaped` | `-`（匿名名前空間） | `out`: 書き出し先。`character`: 1 バイト | なし（`void`）。`"`・`\`・改行・復帰・タブは`\`付きの形、`needs_unicode_escape`に当たるバイトは`write_unicode_escape`、それ以外はそのまま書く | 失敗しない |
| `needs_unicode_escape` | `-`（匿名名前空間） | `character`: 1 バイト | 符号無しとして 0x20 未満か 0x7F 以上なら`true` | 失敗しない |
| `write_unicode_escape` | `-`（匿名名前空間） | `out`/`character`: 同上 | なし（`void`）。`\u00`と小文字 16 進 2 桁を書く | 失敗しない |
| `hex_digit`（`json_writer.cpp`の匿名名前空間） | `-`（匿名名前空間） | `nibble`: 0〜15 | 小文字の 16 進の 1 桁 | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `out_` | `private` | 書き出し先。所有しない参照 |

**依存関係**: `std::ostream` / `ObjectScope`（`friend`） / `ArrayScope`（`friend`）

**設計上の要点**:
- **パーサーを持たない。** rurifs から見て JSON は一方向の出力にすぎない
- 数値は文字列化せずそのまま出力する（後述「スキーマの規約」）
- **ネストの整合を実行時に検査しない**。入れ物を開くのは `object()` / `array()` だけで、
  閉じるのはスコープ型のデストラクタだけである。閉じ忘れ・閉じ方の取り違え・
  配列にキーを付けること・オブジェクトにキー無しの値を書くことは、いずれも
  コンパイルが通らない（[architecture.md](../architecture.md) A-22）
- 区切りの `,` と `:` はスコープ型が補う。呼び出し側は要素の並びだけを指示する
- 0x7F 以上のバイトも`\u00XX`へ逃がす。文字列の出どころはディスクであり、正しい UTF-8 である保証が無い。
  そのまま書くと不正な UTF-8 を含む JSON になり、多くのパーサーが読めない。バイト単位で逃がせば、
  出力は常に ASCII で、元のバイト列も復元できる

### ObjectScope

**説明**: 開いているオブジェクト。生きている間だけ、その中へ要素を書ける。
`JsonWriter::object()`（または`ObjectScope::object(key)`/`ArrayScope::object()`）
からのみ構築できる。

**責務**: JSONオブジェクトの開始・終了と、キー付き要素の書き込みを保証する。

```cpp
class ObjectScope {
public:
    ~ObjectScope();                       // } を書く。閉じる操作は他に無い

    ObjectScope(const ObjectScope&) = delete;
    ObjectScope(ObjectScope&&) = delete;
    ObjectScope& operator=(const ObjectScope&) = delete;
    ObjectScope& operator=(ObjectScope&&) = delete;

    void entry(std::string_view key, std::string_view text);   // 制御文字と " \ をエスケープ
    void entry(std::string_view key, const char* text);
    void entry(std::string_view key, std::uint64_t number);
    void entry(std::string_view key, std::int64_t number);
    void entry(std::string_view key, bool flag);
    void null_entry(std::string_view key);

    [[nodiscard]] ObjectScope object(std::string_view key);
    [[nodiscard]] ArrayScope  array(std::string_view key);

private:
    friend class JsonWriter;
    friend class ArrayScope;

    explicit ObjectScope(JsonWriter& writer);

    void write_key(std::string_view key);

    JsonWriter& writer_;
    bool        empty_ = true;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~ObjectScope()`（デストラクタ） | `public` | なし | なし。`}`を書く。閉じる操作は他に無い | - |
| `entry`（5多重定義） | `public` | `key`: キー。値: 文字列/整数/真偽値のいずれか | なし（`void`）。キーと値を1回の呼び出しで対にする | 失敗しない |
| `null_entry` | `public` | `key`: キー | なし（`void`）。値を`null`にする | 失敗しない |
| `object` | `public` | `key`: キー | 子オブジェクトのスコープ | 失敗しない |
| `array` | `public` | `key`: キー | 子配列のスコープ | 失敗しない |
| `ObjectScope()`（コンストラクタ） | `private explicit` | `writer`: 書き出し先 | - | - |
| `write_key` | `private` | `key`: 書き出すキー | なし（`void`）。区切りの`,`を補ってからキーと`:`を書く | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `writer_` | `private` | 実際に書き出す`JsonWriter` |
| `empty_` | `private` | まだ1件も書いていないか（区切りの`,`を先頭要素の前には書かないため） |

**依存関係**: `JsonWriter`

**設計上の要点**:
- **コピーもムーブもできない**。移動できると、開いた入れ物とそれを閉じる位置が
  呼び出し側の都合で離れ、対応関係がソース上で読めなくなる
- **キーと値は `entry()` の 1 回の呼び出しで対にする**。分けて書けるようにすると
  「キーだけ書いて値を書かない」が表現できてしまう

### ArrayScope

**説明**: 開いている配列。生きている間だけ、その中へ値を書ける。
`JsonWriter::array()`（または`ObjectScope::array(key)`/`ArrayScope::array()`）
からのみ構築できる。

**責務**: JSON配列の開始・終了と、キー無し要素の書き込みを保証する。

```cpp
class ArrayScope {
public:
    ~ArrayScope();                        // ] を書く

    ArrayScope(const ArrayScope&) = delete;
    ArrayScope(ArrayScope&&) = delete;
    ArrayScope& operator=(const ArrayScope&) = delete;
    ArrayScope& operator=(ArrayScope&&) = delete;

    void value(std::string_view text);
    void value(const char* text);
    void value(std::uint64_t number);
    void value(std::int64_t number);
    void value(bool flag);
    void null_value();

    [[nodiscard]] ObjectScope object();
    [[nodiscard]] ArrayScope  array();

private:
    friend class JsonWriter;
    friend class ObjectScope;

    explicit ArrayScope(JsonWriter& writer);

    void write_separator();

    JsonWriter& writer_;
    bool        empty_ = true;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~ArrayScope()`（デストラクタ） | `public` | なし | なし。`]`を書く | - |
| `value`（5多重定義） | `public` | 文字列/整数/真偽値のいずれか | なし（`void`） | 失敗しない |
| `null_value` | `public` | なし | なし（`void`）。`null`を1件書く | 失敗しない |
| `object` | `public` | なし | 子オブジェクトのスコープ | 失敗しない |
| `array` | `public` | なし | 子配列のスコープ | 失敗しない |
| `ArrayScope()`（コンストラクタ） | `private explicit` | `writer`: 書き出し先 | - | - |
| `write_separator` | `private` | なし | なし（`void`）。2件目以降の要素の前に`,`を補う | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `writer_` | `private` | 実際に書き出す`JsonWriter` |
| `empty_` | `private` | まだ1件も書いていないか（区切りの`,`を先頭要素の前には書かないため） |

**依存関係**: `JsonWriter`

**設計上の要点**:
- **コピーもムーブもできない**。理由は`ObjectScope`と同じ

### 非メンバ関数: journal_report（`journal_report.hpp`）

**説明**: `--journal=`の出力。ホスト側ジャーナルのディレクトリのレコードを読み、一覧を書く（functional-design-dump-output.md「ジャーナルの出力（`--journal=`）」）。

**インターフェース**:
```cpp
[[nodiscard]] std::optional<JournalKey> journal_key_of_directory(std::string_view name);
[[nodiscard]] int report_journal(const std::string& directory, Format format, std::ostream& out,
                                 std::ostream& err);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `journal_key_of_directory` | `public` | `name`: ディレクトリの名前 | 識別鍵（先頭の 16 進 32 文字。`.rejected-`以降は見ない） | 32 文字の 16 進でなければ値なし |
| `report_journal` | `public` | `directory`: ジャーナルのディレクトリ。`format`: 出力形式。`out`/`err`: 出力先 | 終了ステータス。2 本のログを読んで`lines_of()`で表示の形にし、`write_text()`か`write_json()`で書く | ディレクトリでない・名前が識別鍵でない・読めなければ、理由を`err`に書いて`kExitFailure` |
| `Field` / `Line` | `-`（匿名名前空間） | - | 欄 1 つ（名前と、数・真偽・文字列・文字列の列のどれか）と、レコード 1 件の表示（通し番号・種類・欄の列） | - |
| `Describe` | `-`（匿名名前空間） | レコード | レコードの種類ごとに、種類の名前と欄を入れた`Line` | 失敗しない |
| `append_candidates` / `blocks_in` | `-`（匿名名前空間） | `line`: 足す先。`candidates`: 候補。`ranges`: 範囲の列 | 候補のブロックの数の欄を足す / ブロックの数の和 | 失敗しない |
| `stop_reason_name` / `mode_name` / `changed_names` | `-`（匿名名前空間） | 書くのをやめた理由、領域の操作、変えた属性 | 出力に書く名前 | 失敗しない |
| `TextValue` / `JsonValue` | `-`（匿名名前空間） | 欄の値 | テキストの文字列にする / JSON のオブジェクトに書く | 失敗しない |
| `lines_of` | `-`（匿名名前空間） | `records`: 読んだレコード | `Describe`で作った`Line`の列 | 失敗しない |
| `write_text` / `write_json` / `write_lines` | `-`（匿名名前空間） | `out`/`directory`/`changes`/`discs`: 出力先と 2 本のログの表示 | なし（`void`）。テキスト / JSON で書く。`write_lines`は`write_json`が 1 本のログに使う | 失敗しない |
| `read_records` | `-`（匿名名前空間） | `store`/`log`/`key`: 読むログ。`decode`: `decode_changes`か`decode_discs` | 1 本のログの全`.seg`のレコード | 読めない・先頭が合わなければ値なし |
| `kKeyNameLength` / `kRejectedInfix` | `-`（匿名名前空間） | - | 識別鍵の名前の長さ（32）と、名前を変えたジャーナルの名前に入る文字列 | - |

**依存関係**: `JournalStore` / `journal_format`（ファイルシステムレイヤー） / `PosixFileCalls`（デバイスレイヤー） / `JsonWriter`

---

## 主要フロー（シーケンス図）

### `--section=tree`

```mermaid
sequenceDiagram
    actor User
    participant Cli as DumpCli
    participant Dev as ScsiOpticalDevice
    participant Probe as VolumeProbe
    participant Tree as DirectoryTreeBuilder
    participant Rep as Reporter

    User->>Cli: rurifs-dump --section=tree --format=json /dev/sr0
    activate Cli
    Cli->>Dev: open (DeviceOpener 経由。--no-exclusive が無ければ O_EXCL)
    Cli->>Probe: probe(media, range, --session の値)<br/>指定が無ければ probe(media, range, failures, TreeStartAcceptance)
    Probe-->>Cli: VolumeLayout (失敗箇所があれば記録して継続)
    Cli->>Tree: build(layout)
    Tree-->>Cli: MetadataTree + 解析失敗の一覧
    Cli->>Cli: build_tree_view(tree, partitions, range)
    Cli->>Rep: render(DumpResult)
    activate Rep
    Note over Rep: TextReporter / JsonReporter を切り替え
    Rep-->>Cli: 出力文字列
    deactivate Rep
    Cli-->>User: stdout
    deactivate Cli
```

`VolumeProbe` / `DirectoryTreeBuilder` は `rurifs` と共有する UDF レイヤーのクラスであり、
定義は`functional-design-udf.md`と`functional-design-udf-tree.md`にある。`DumpCli` / `Reporter` は本ツール専用である。

> **M2-c 時点の実装**: `--section=tree` の流れは
> `acquire → probe → read_file_set → build → build_tree_view → render` である。
> `--section=fileset` / `summary` は `read_file_set` までで止まり、
> `build` と `build_tree_view` を行わない。
> それ以外のツリーを読まない区間は `acquire → probe → render` の 3 段であり、
> `--hexdump` 指定時のみ `probe` の代わりに `DeviceSession::read10()` を直接呼ぶ。
> `--annotate` を併せて指定すると、読んだ各ブロックを `annotate_block()` に通し、問題のあるブロックを解析失敗に記録する。

### `--section=xattr`

```mermaid
sequenceDiagram
    actor User
    participant Cli as DumpCli
    participant Tree as DirectoryTreeBuilder
    participant View as build_xattr_dump
    participant Map as XattrMapper
    participant Rep as Reporter

    User->>Cli: rurifs-dump --section=xattr --path=/BDMV/index.bdmv /dev/sr0
    activate Cli
    Cli->>Tree: build(layout)
    Note over Tree: 各ノードの Extended Attribute は<br/>ExtendedAttributeReader が<br/>木の構築中に読み終えている
    Tree-->>Cli: MetadataTree + 解析失敗の一覧
    Cli->>Cli: resolve_path(tree, "/BDMV/index.bdmv")
    Cli->>View: build_xattr_target(node, path)
    activate View
    View->>View: Node::xattr_spaces() のバイト列を ExtendedAttributeParser で解く
    View->>Map: map(解いた属性の列)
    Map-->>View: マッピング後の xattr
    View-->>Cli: XattrTarget (raw と mapped の双方)
    deactivate View
    Cli->>Rep: render(DumpResult)
    Rep-->>Cli: 出力文字列
    Cli-->>User: stdout
    deactivate Cli
```

**設計上の要点**:

- **Extended Attribute を読むために媒体を読み直さない**。`--section=xattr` が `build()` を呼ぶのは、
  Extended Attribute が `MetadataTree` のノードに載っているためである。木を組み立てた時点で
  読み終えており、`XattrMapper` はメモリ上の値だけを見る（F-15）
- `--path` を指定した場合は、その 1 件に Extended Attribute が無くても対象として出す。
  「指定した対象に何も無かった」と「パスの綴りを誤った」を利用者が区別できるようにする。
  綴りを誤った場合は `kNotFound` を返して終了ステータス 1 とする
- `--path` を指定しない場合は木全体を歩き、Extended Attribute を 1 件以上持つノードだけを
  `targets` に載せる。歩いた数は `scanned_files` に出す

---

出力仕様（CLI オプション・終了ステータス・テキスト出力・JSON 出力スキーマ）は
[functional-design-dump-output.md](functional-design-dump-output.md) を参照。
