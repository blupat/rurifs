# 機能設計書: UDF レイヤー（ファイル構造とツリー構築）

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
UDF レイヤーのうち、ファイル構造（File Set Descriptor から下）を読み、メタデータツリーを
組み立てる部品のクラス詳細を定める。UDF レイヤーのクラス図は [functional-design-udf.md](functional-design-udf.md) にある。

---

## DirectoryTreeBuilder

**説明**: File Set Descriptor (FSD)から辿り、ディレクトリツリー全体
（`MetadataTree`）を構築する。`MetadataPrefetcher`によるチャンク単位の一括
読み出しを使い、ICBごとのランダムアクセスを避ける。**inode番号採番
（`InodeAllocator`）はコンストラクタの外部依存にしない**。ルートICBの位置は
FSDを読むまで分からないため、`build()`の内部でFSDを読んだ直後に構築する。
レイヤ規則の唯一の例外として`src/udf/`から`src/fs/`のヘッダを直接includeする。

**責務**:
- File Set Descriptor を起点にディレクトリ階層を再構築し、`MetadataTree` を組み立てる
- ICB を辿る走査を `MetadataPrefetcher` の一括読み込みの上で行い、
  ランダムアクセスを発生させない (F-19)
- 解析に失敗したエントリを飛ばして走査を続け、失敗を `ParseFailureLog` へ積む (F-04 / F-11)

**インターフェース**:
```cpp
class DirectoryTreeBuilder {
 public:
  DirectoryTreeBuilder(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                       AllocationDescriptorReader& reader, Logger& log) noexcept;

  // FSD 自体、またはルートディレクトリの File Entry が読めない場合のみエラーを返す。
  // それ以外の子孫の破損は、ツリーからの除去ではなく ParseFailureLog への記録と
  // 打ち切りで表現する (F-04 / F-11)
  [[nodiscard]] Result<MetadataTree> build(const VolumeLayout& layout, ParseFailureLog& failures);

  // File Set Descriptor だけを読む。build() も走査の起点を得るためにこれを呼ぶ。
  // ツリーを組み立てずに File Set の情報だけを表示する経路
  // (blurayfs-dump --section=fileset) があるため、独立して呼べる形にしてある
  [[nodiscard]] Result<FileSetInfo> read_file_set(const VolumeLayout& layout);

  [[nodiscard]] Result<FileSetInfo> read_tree_start(const VolumeLayout& layout);

 private:
  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  AllocationDescriptorReader& reader_;
  Logger& logger_;

  ExtendedAttributeReader xattr_reader_;
  ExtendedAttributeParser xattr_parser_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `DirectoryTreeBuilder`(コンストラクタ) | `public` | `prefetcher`/`partitions`/`reader`/`log`: 走査を通じて使い回す協力者 | - | - |
| `build` | `public` | `layout`: `VolumeProbe::probe()`の結果（`file_set_location`からFSDを読み、その`root_directory_icb`から走査を始める）。`failures`: 打ち切り・警告・除外の記録先 | 構築した`MetadataTree`。最初に`prefetcher_.cache(partitions_.metadata_extents())`を呼び、Metadata File をキャッシュする範囲として渡す | FSD自体、またはルートディレクトリのFile Entryが読めないか、その File Type がマッピングの表に無い場合のみ`Error`（それ以外の子孫の破損はツリーからの除去ではなく`ParseFailureLog`への記録と打ち切りで表現する） |
| `read_file_set` | `public` | `layout`: `VolumeProbe::probe()`の結果（`file_set_location`を読む） | FSDの要点（`FileSetInfo`） | 位置を物理LBAへ写せない・読み出しに失敗した・その位置にあるのがFSDでない、のいずれかで`Error` |
| `read_tree_start` | `public` | `layout`: `read_file_set`と同じ | FSDの要点（`FileSetInfo`）。FSDに加えて、その`root_directory_icb`が File Entry / Extended File Entry として読めることを確かめる。ツリーは作らず、Metadata File のキャッシュも行わない | `read_file_set`の失敗、ルートの ICB を物理LBAへ写せない・読み出しに失敗した（その`Error`）、File Entry / Extended File Entry でない（`kUnknownDescriptor`）、File Type がマッピングの表に無い（`kUnsupportedFileType`）のいずれかで`Error` |
| `build_node` | `-`（匿名名前空間） | `walk`: 走査で使う協力者と状態（`Walk`）。`icb_addr`: ICB の位置。`depth`: ルートからの深さ。`path`: 記録に載せるパス | ICB を読んで組み立てた`Node`と inode 番号。構築済みのファイルなら読み直さずに再利用する。ディレクトリなら`resolve_content`を通じて`enumerate_directory`を呼び、子を先に組み立てる（相互再帰） | 構築済みのディレクトリを再び指す・深さが 1024 を超える（`kIcbCycleDetected`）、ICB を物理 LBA へ写せない・読めない、File Entry / Extended File Entry でない（`kUnknownDescriptor`）、`admits_kind`が拒んだ、のいずれかで記録して`std::nullopt` |
| `admits_kind` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`file_type`: File Type。`kind`: 写した種別 | 木に入れてよければ`true`。ディレクトリなら構築中の集合に加える | マッピングの表に無い（`kUnsupportedFileType`）、構築中のディレクトリに再びたどり着いた（`kIcbCycleDetected`）なら`kExcluded`で記録して`false` |
| `file_kind_of` | `-`（匿名名前空間） | `file_type`: File Type | PRD F-02「ファイル種別のマッピング」の`FileKind`（249 は`kRegular`）。表に無い値は`kUnsupported` | 失敗しない |
| `resolve_content` | `-`（匿名名前空間） | `walk`/`icb_addr`/`depth`/`path`: 同上。`fields`: ICB の共通フィールド。`kind`: 種別 | 内容（エクステントの列・埋め込みデータ・リンク先）、ディレクトリなら子の列、読み出せる長さ、ブロック数（`ResolvedContent`）。Embedded Data（ICB Flags の下位 3 ビットが 3）は ICB の中を内容とし、ブロック数を 0 にする。ディレクトリ以外で、ICB Flags の下位 3 ビットが 0（`short_ad`）、ICB の partition が Metadata Partition（`is_metadata_partition`）なら、解決せずに`reject_content`の結果を返す。それ以外は`AllocationDescriptorReader::resolve`で解決する。解決した後、ディレクトリ以外で ICB の partition が Metadata Partition であり、Metadata Partition が参照する partition（`PartitionMapper::metadata_base_partition()`）と、中身を置いてよい read-only の partition（`PartitionMapper::metadata_read_only_partition()`）のどちらでもない partition を指すエクステント（未記録・未割当を含む）があれば（`has_extent_outside`）、`reject_content`の結果を返す | 失敗しない。`short_ad` を Metadata Partition で使ったファイルと、中身のエクステントが参照先と read-only の partition のどちらでもない partition を指すファイルは`reject_content`が記録する（ほかの失敗は呼び先が記録する） |
| `is_metadata_partition` | `-`（匿名名前空間） | `partitions`: partition mapping（`PartitionMapper`）。`reference`: Partition Reference Number | その番号の partition が Metadata Partition なら`true` | 失敗しない（番号が無ければ`false`） |
| `has_extent_outside` | `-`（匿名名前空間） | `extents`: 解決したエクステント。`base`: Metadata Partition が参照する partition の Partition Reference Number。`read_only`: 中身を置いてよい read-only の partition の Partition Reference Number | `base`とも`read_only`とも違う partition を指すエクステントが 1 つでもあれば`true`。どちらも無ければ、エクステントがあれば`true` | 失敗しない |
| `reject_content` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`kind`: 種別。`detail`: 記録に載せる理由 | 読み出せる長さ 0・ブロック数 0 で、エクステントの無い内容（シンボリックリンクなら空の埋め込みデータ）を持つ`ResolvedContent` | 失敗しない。`kCorruptExtentList`・`kTruncated`で記録する |
| `extent_blocks` | `-`（匿名名前空間） | `extents`: 解決したエクステント | 記録済みと未記録のエクステントの長さの合計を 512 バイト単位に切り上げた数（`st_blocks`） | 失敗しない |
| `read_directory_bytes` | `-`（匿名名前空間） | `walk`: 同上。`extents`: 解決したエクステント | 記録済みのエクステントを順に読んでつないだバイト列と、各範囲の先頭の partition 相対の Logical Block Number（`DirectoryBytes`）。未記録・未割当は読み飛ばす | 物理 LBA へ写せない・読めない・記録済みでない範囲に当たったら、そこまでの分を返す |
| `enumerate_directory` | `-`（匿名名前空間） | `walk`/`depth`/`path`: 同上。`dir_bytes`: ディレクトリの内容。`dir_icb_addr`: ディレクトリの ICB の位置。`out_children`: 積み先 | なし（`void`）。FID を`parse_one_fid`で順に読み、`append_child`で子を積み、最後に名前の昇順に並べる | FID を解析できなければ記録する。記録長が分かりディレクトリに収まれば`kExcluded`として次へ進み、分からなければ`kTruncated`として残りを打ち切る |
| `parse_one_fid` | `-`（匿名名前空間） | `dir_bytes`: ディレクトリの内容。`offset`: FID の位置 | FID と、4 バイト境界へ切り上げた記録長（`FidRecord`） | 解析できない・FID でない・記録長がディレクトリを超えるなら、FID を持たず、失敗の種別と理由を持つ記録。タグを検証できれば記録長も持つ（`recover_record_length`） |
| `partition_relative_lbn_for_offset` | `-`（匿名名前空間） | `ranges`: `DirectoryBytes`の範囲。`raw_offset`: ディレクトリの内容の中の位置 | その位置を含む論理ブロックの partition 相対の Logical Block Number（タグの Tag Location と照合する） | 失敗しない |
| `append_child` | `-`（匿名名前空間） | `walk`/`depth`: 同上。`fid`: FID。`parent_path`: 親のパス。`out_children`: 積み先 | なし（`void`）。削除済みと親を指す FID は飛ばす。それ以外は`build_node`で子を組み立て、名前・inode 番号・種別・隠し属性（Existence ビット）を積む | 名前が`unrepresentable_name_reason`に当たれば`kUnsupportedFormat`・`kExcluded`で記録して積まない |
| `unrepresentable_name_reason` | `-`（匿名名前空間） | `name`: 名前 | FUSE で表現できない理由（空・`/`を含む・NUL を含む）。表現できれば`nullptr` | 失敗しない |
| `read_symlink_content` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`extents`: 解決したエクステント。`covered_length`: 読み出せる長さ | `read_directory_bytes`で読んだ`covered_length`分を`decode_symlink_content`で復元したリンク先 | 全体を読めなければ`kTruncatedDescriptor`・`kTruncated`で記録して空の埋め込みデータ |
| `decode_symlink_content` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`raw`: Path Component の列 | `decode_pathname`で復元したリンク先（`SymlinkTarget`） | 復元できなければ`kTruncated`で記録して空の埋め込みデータ |
| `parse_xattr_spaces` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`spaces`: 読んだ Extended Attribute の領域 | ICB に埋め込まれた領域、続いて EA 用 ICB の領域を`ExtendedAttributeParser::parse`で解析した属性の列 | 失敗しない（失敗は呼び先が記録する） |
| `device_id_of` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`kind`: 種別。`attributes`: 属性の列 | デバイスファイルなら Device Specification 属性の番号を`makedev`で組み立てた値。デバイスファイル以外は 0（属性があっても無視する） | デバイスファイルに使える属性が無ければ`kUnsupportedFormat`・`kContinued`で記録して 0 |
| `creation_time_from` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`attributes`: 属性の列 | File Times 属性のうち最初に生成日時を持つものの値 | 無ければ`std::nullopt`。生成日時の手前で終わる属性は`kSkipped`で記録して次を見る |
| `report_timestamp_issues` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`found`: 日時の問題 | なし（`void`）。問題があれば種類ごとに並べた`detail`で 1 件だけ`kInvalidTimestamp`・`kContinued`の記録を積む（「設計上の要点」の日時の問題の記録） | 失敗しない |
| `report_failure` | `-`（匿名名前空間） | `walk`: 同上。`location`/`descriptor_label`/`code`/`action`/`detail`: 記録する内容。`path`: パス（空なら記録の`path`を持たない） | なし（`void`）。記録を積み、WARNING の水準が有効なら`detail`とパスを出す | 失敗しない |

**依存関係**: `MetadataPrefetcher` / `PartitionMapper` / `AllocationDescriptorReader` /
`DescriptorFactory` / `Logger`。`InodeAllocator` は**協力者として受け取らず、`build()` の中で
構築する**。採番の基準となるルート ICB の位置は FSD を読むまで分からないため、コンストラクタ
引数にすると「ルート未設定の `InodeAllocator`」を渡せる形になり、その検査が ADR A-22 の
禁じる表明になる

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `prefetcher_` | `private` | コンストラクタで受け取る。ICB の一括読み込みに使う |
| `partitions_` | `private` | コンストラクタで受け取る。論理→物理アドレス変換に使う |
| `reader_` | `private` | コンストラクタで受け取る。Allocation Descriptor の解決に使う |
| `logger_` | `private` | コンストラクタで受け取る。解析失敗を記録する |
| `xattr_reader_` | `private` | 外部から受け取らず、`prefetcher_`/`partitions_`/`reader_`/`logger_`の4つを渡してここで組み立てる。この4つ以外に依存を持たず、差し替えの余地が無いためである |
| `xattr_parser_` | `private` | `logger_`だけを渡して組み立てる。差し替えの余地が無い点は`xattr_reader_`と同じ |

**設計上の要点**:
- **Metadata File をキャッシュする範囲として渡すのは`build()`の中である** (F-19)。Metadata Partition の論理アドレスはすべて
  Metadata File の範囲へ写るため、その範囲を持てば Metadata Partition 経由で指す ICB はすべて含まれる。
  `build()`で渡すのは、`blurayfs-dump --section=summary` / `fileset`（`read_file_set()`だけを呼ぶ）の読み出し量を増やさないためである
- **構築中のディレクトリの ICB 位置の集合**を `build()` の 1 回の呼び出しに閉じて保持し、
  そこへ再度たどり着いたら循環として当該枝を切る。階層の深さ上限は 1024。
  この集合は `AllocationDescriptorReader` の AED 巡回検出用の集合とは別物であり、
  スコープも重ならない (こちらはディレクトリの親子関係、あちらは 1 ファイルの
  Allocation Descriptor 連鎖の循環を見る)
- **同一 ICB を指す複数の FID (ハードリンク) では、構築済みノードを再利用する**。
  inode 番号が ICB 位置から決定的に決まる (`InodeAllocator::from_icb()`) ため、
  完成済みノードの表を inode 番号で引けば重複読み出しを避けられる
- **再利用するのはファイルだけである**。構築済みのディレクトリを 2 つ目以降の FID が指した場合は、
  その名前を `kIcbCycleDetected`・`kExcluded` の解析失敗として除く。UDF はディレクトリのハードリンクを禁じており、
  再利用すると 1 つのディレクトリが複数の親を持ち、パスごとに辿る処理（マウント時の一括検証・dump の表示用ツリー）の回数が
  段数について指数で増える
- **タグが検証できる FID の解析失敗は、当該 FID 1 件だけを除外し、ディレクトリの
  残りの列挙を続ける**(`FailureAction::kExcluded`)。FID の記録長は
  Descriptor Tag の `descriptor_crc_length` から決まるため、名前の復号(CS0)が
  失敗しても次の FID の位置は計算できる。タグ自体が壊れている場合と、その位置に
  FID でない descriptor がある場合は、次の位置を計算する根拠が無いため、従来どおり
  ディレクトリの残り全部を打ち切る(`FailureAction::kTruncated`。
  `DescriptorFactory::recover_record_length`を参照)
- 1 ファイルあたりのエクステント数と AED 連鎖長の上限は `AllocationDescriptorReader` が扱う。
  上限超過や連鎖の破損が起きても**ファイルを木から除外しない**。
  `readdir` と `getattr` は従来通り成功し、解決できなかった範囲への `read(2)` だけが `EIO` となる
- **Metadata Partition の中の、ディレクトリ以外の File Entry が規格に反する形で中身を書いていたら、中身を読ませない**（`resolve_content()`）。
  ファイルは木に残し、大きさは Information Length のままにして、そのファイルへの `read(2)` を `EIO` にする。
  規格は、Metadata Partition を持つディスクでファイルの中身を immediate か、Metadata Partition が参照する partition を指す `long_ad` で書くと定めている。
  ただし read-only の partition と overwritable の partition を 1 つずつ持つボリュームでは、中身を read-only の partition に置いてもよい（`VolumeProbe` の `find_read_only_partition` が判定する）。
  これに反する形のうち、次の 2 つを判定する。
  - `short_ad`（ICB Flags の下位 3 ビットが 0）。Allocation Descriptor が無くても、ICB Flags が示す Allocation Descriptor の種別で判定する
  - `long_ad` が、Metadata Partition が参照する partition と、上の read-only の partition のどちらでもない partition を指す。未記録・未割当のエクステントも対象にする。
    規格の文はファイルの中身を表すすべての `long_ad` にかかるためである。継続（Extent Type 3）は AED を指し、中身ではないため対象にしない

  どちらの形も、Metadata Partition の中を指せば Metadata File の中（File Entry やディレクトリの中身）を指す。そのまま読むと、メタデータのバイトをファイルの中身として返しうる。
- **File Type 249（Real-Time ファイル）は通常のファイル（`kRegular`）として扱い、READ(10) で読む**（`file_kind_of()`）。
  規格は Real-Time ファイルの読み出しにストリーミング用のコマンドを求め、それを使えない処理系にはデータ領域を読ませない。
  しかしストリーミング用の読み出しが変えるのはエラーの回復処理とタイムアウトであり、返すデータは変わらない。
  blurayfs はデータの読み出しに READ(10) だけを使う（`architecture.md` A-10）ため、規格に従うと
  BD-Video の映像本体（`.m2ts`）が読めなくなるだけである
- **マッピングの表（PRD F-02「ファイル種別のマッピング」）に無い File Type のエントリは木に入れない**。
  `kUnsupportedFileType`・`kExcluded` の解析失敗として記録し、WARNING を出す（`admits_kind()`）
- `Node::children_` は名前のバイト列昇順に整列してから確定させる(`lookup` の二分探索のため)
- **空の名前、および`/`またはNULを含む名前はFUSEから表現できないため棄却し、
  `FailureAction::kExcluded` として記録する**（`append_child()`が判定する）。
  置換や切り詰めで見せかけると、利用者が実在しないパスを開こうとして失敗する。
  空の名前は、規格違反の媒体（削除ビットが立っていないFIDに圧縮ID254/255が
  使われている場合等）で生じうる
- **Named Stream (Stream Directory) は P0 では解釈しない** (F-02)。
  (Extended) File Entry の Stream Directory ICB が非ゼロでも**辿らず**、
  本体データの Allocation Descriptor だけを読む。ストリームはツリーにも xattr にも現れない。
  「解釈していない情報が存在する」ことを利用者が判別できるよう、
  当該ノードに印を付けて `blurayfs-dump` から `has_named_streams` として出力する
  (P1 で 64 KiB を超える xattr 値の格納先として採用しうるため。課題管理表 I-10)
- **日時の問題の記録**: 日時の TimeZone が規格の範囲外（`icb_reader` 節の `has_out_of_range_timezone()`）、
  または欄が規格の範囲外（同 `has_out_of_range_fields()`）のとき、`kInvalidTimestamp`・
  `FailureAction::kContinued` で記録する。記録は **File Entry 1 つにつき 1 件まで**とし、
  File Entry の各日時と、生成日時として使った File Times Extended Attribute の値のどれかに問題があれば
  1 件だけ記録する。`detail` には日時の種類ごとに問題（TimeZone の値、または元の欄の値）を並べる。
  生成日時を Attribute Time で補うときは、Attribute Time の無効の印も引き継ぐ。
  日時ごとに記録すると、全ファイルに範囲外の値を書く実装のディスクで、`ParseFailureLog` が内容を
  保持する上限件数を日時の記録が占め、構造の破損の記録が押し出されるためである。
  規格に反する値を置き換えて読み続ける点で、デバイス番号を持たないデバイスファイルを
  `kContinued` で記録する扱いと揃える
- 本クラスは UDF レイヤーに属しながら、上位のファイルシステムレイヤーの型(`MetadataTree` / `Node` /
  `InodeAllocator`)を include する。これは`functional-design.md`「レイヤー間の規則」の唯一の例外である。
  **`build()` から返した時点で所有権は呼び出し元(`MountLifecycle`)へ移り、本クラスはツリーへの参照を一切保持しない**。
  構築後に UDF レイヤーからツリーが変更されることはない

## AllocationDescriptorReader

**説明**: ICBのAllocation Descriptor の列（short_ad/long_ad）とAllocation Extent
Descriptor（AED）の連鎖を辿り、`FileExtent`の列へ解決する。打ち切り
（`truncated=true`）は`Result`のエラーにしない。`getattr`/`st_size`はFile
Entryの情報長をそのまま使うため影響を受けない。`covered_length`を超える
readだけが`EIO`になる（呼び出し側の責務）。

**責務**: File Entry / Extended File Entry の Allocation Descriptor 領域を解析し、`FileExtent` の列へ解決する。
**続きエクステント (Allocation Extent Descriptor) の連鎖を辿る**のはこのクラスだけである
(F-02)。

```cpp
class AllocationDescriptorReader {
public:
    struct Limits {
        std::uint32_t max_extents_per_file = 65536;   // F-02 / F-25
        std::uint32_t max_chain_length     = 1024;    // AED 連鎖長の上限
    };

    // 打ち切りが起きた場合でもここまでに解決できた列を返す。
    // ファイルを木から消さないため、呼び出し元はエラーにしない (案 A)
    struct Resolved {
        std::vector<FileExtent> extents;
        bool          truncated = false;   // 破損 / 循環 / 上限超過で打ち切った
        std::uint64_t covered_length = 0;  // 解決できたバイト長。これ以降の read は EIO
    };

    AllocationDescriptorReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                               Logger& logger) noexcept;

    // @param path ParseFailureLog へ記録するパス (不明なら空)
    Resolved resolve(const IcbEntry& icb, ParseFailureLog& failures, std::string_view path);

private:
    MetadataPrefetcher& prefetcher_;
    PartitionMapper&    partitions_;
    Logger&             logger_;
    Limits              limits_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `AllocationDescriptorReader`(コンストラクタ) | `public` | `prefetcher`/`partitions`/`logger`: 走査を通じて使い回す協力者 | - | - |
| `resolve` | `public` | `icb`: 対象ICBのAllocation Descriptor の情報（`icb.icb_flags`がEmbedded Dataを示す場合は呼んではならない）。`failures`: 記録先。`path`: `ParseFailureLog`へ記録するパス（不明なら空） | 解決した`Resolved`（`extents`/`truncated`/`covered_length`） | 失敗しても`Resolved`を返す（打ち切りは`Result`のエラーにしない） |
| `entry_size_of` | `-`（匿名名前空間） | `icb_flags`: ICB Tag の Flags | 下位 3 ビットが 0 なら short_ad の 8、1 なら long_ad の 16 | それ以外（Extended Allocation Descriptor・Embedded Data 等）は`std::nullopt`。`resolve`は打ち切りとして記録する |
| `walk_descriptors` | `-`（匿名名前空間） | `walk`: 走査の状態。`entry_size`: 1 項目の長さ。`implicit_partition`: short_ad が暗に指す partition。`icb_location`: 記録に載せる位置。`result`: 書き込み先 | なし（`void`）。項目を順に読み、継続（種別 3）なら`follow_continuation`で次の列へ移り、それ以外はファイル内の位置を積み上げて`result.extents`へ積む。最後に`covered_length`を書く | 列の末尾に項目の長さに満たない端数がある・エクステント数が`max_extents_per_file`に達する・継続を辿れないのいずれかで、記録して`result.truncated`を立てて止める |
| `follow_continuation` | `-`（匿名名前空間） | `walk`: 走査の状態。`decoded`: 継続を表す項目。`resolved_extent_count`: 記録に載せる、ここまでに解決した数 | 継続先の AED を読み、その Allocation Descriptor の列を`walk`の現在の列にできれば`true`。読んだ AED は`walk.storage`が持ち、列はその一部を指す | 継続先が 1 論理ブロックより長い・連鎖が`max_chain_length`を超える・物理 LBA へ写せない・既に辿った位置（循環）・読めない・記録済みでない・タグを検証できない・AED でないのいずれかで、`report_truncation`で記録して`false` |
| `decode_ad` | `-`（匿名名前空間） | `data`: 列。`offset`: 項目の位置。`entry_size`: 8 か 16。`implicit_partition`: short_ad が暗に指す partition | `entry_size`が 8 なら`decode_short_ad`、それ以外は`decode_long_ad`の結果 | 失敗しない |
| `decode_short_ad` | `-`（匿名名前空間） | `data`/`offset`: 同上。`implicit_partition`: short_ad が暗に指す partition | 種別（長さ欄の上位 2 ビット）・長さ（下位 30 ビット）・位置（Logical Block Number と`implicit_partition`） | 失敗しない（範囲は`walk_descriptors`が確かめる） |
| `decode_long_ad` | `-`（匿名名前空間） | `data`/`offset`: 同上 | 種別（長さ欄の上位 2 ビット）・長さ（下位 30 ビット）・位置（Logical Block Number と、項目が持つ Partition Reference Number） | 同上 |
| `read_le32` | `-`（匿名名前空間） | `data`/`offset`: 同上 | `offset`から 4 バイトをリトルエンディアンで読んだ値 | 失敗しない（同上） |
| `kind_of` | `-`（匿名名前空間） | `type`: 項目の種別 | 0 なら`kRecorded`、1 なら`kNotRecorded`、それ以外は`kNotAllocated`（継続の 3 は`walk_descriptors`が先に分ける） | 失敗しない |
| `report_truncation` | `-`（匿名名前空間） | `context`: 記録先・ログ・パス。`location`: 位置。`code`: 種別。`resolved_extent_count`: ここまでに解決した数。`detail`: 理由 | なし（`void`）。`kTruncated`の記録を積み、WARNING の水準が有効ならパス・理由・解決した数を出す | 失敗しない |
| `report_warning` | `-`（匿名名前空間） | `context`/`location`/`detail`: 同上 | なし（`void`）。`kCorruptExtentList`・`kContinued`の記録を積み、WARNING の水準が有効ならパスと理由を出す | 失敗しない |
| `report_non_final_extent_lengths` | `-`（匿名名前空間） | `context`: 同上。`extents`: 解決したエクステント | なし（`void`）。最後以外で長さが論理ブロックの倍数でないエクステントごとに`report_warning`する | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `prefetcher_` | `private` | コンストラクタで受け取る。AEDの読み出しに使う |
| `partitions_` | `private` | コンストラクタで受け取る。AED継続位置の論理→物理変換に使う |
| `logger_` | `private` | コンストラクタで受け取る |
| `limits_` | `private` | `max_extents_per_file`/`max_chain_length`の上限値（既定値のまま） |

**`Limits`のフィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `max_extents_per_file` | `public` | 1ファイルあたりのエクステント数の上限（既定65536、F-02/F-25） |
| `max_chain_length` | `public` | AED連鎖長の上限（既定1024） |

**`Resolved`のフィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `extents` | `public` | 解決できた`FileExtent`の列（打ち切りが起きた場合でもここまでの分を返す） |
| `truncated` | `public` | 破損・循環・上限超過で打ち切ったか |
| `covered_length` | `public` | 解決できたバイト長。これ以降への`read(2)`は`EIO` |

**設計上の要点**:
- Allocation Descriptor の長さフィールドは**下位 30 ビットがバイト長、上位 2 ビットが種別**である。
  種別 3 のみ `FileExtent` にせず、連鎖の継続として消費する
- AED の `DescriptorTag` を検証する(Tag Identifier = 258、Tag Checksum、Descriptor CRC、
  Tag Location と実際の読み出し位置の一致)。**検証に失敗した AED は連鎖の終端**として扱い、
  `truncated = true` とする
- **AED を格納するエクステントの長さが `kMaxAedExtentBytes` を超える場合も打ち切る**(UDF の規定)
- **AED を格納するエクステントの長さの上限は 1 Logical Block Size (2048 バイト) とする**
- 訪問済みブロック位置の集合により循環を検出する。この集合は `resolve()` 1 回の走査に
  閉じた局所変数であり、メンバに持たない (呼び出しをまたいで状態が残ると、別のファイルの
  同じ AED を訪問済みと誤判定する)。連鎖長・エクステント数のいずれかが上限に達しても打ち切る
- **打ち切りは `Result` のエラーにしない**。`getattr` は File Entry の情報長をそのまま返し、
  `st_size` を切り詰めない。`covered_length` 以降への `read(2)` のみ `EIO` となる
  (ファイルを木から消すと、読める前半すら救出できなくなるため)
- 打ち切り時はファイルパス・理由・解決できたエクステント数を `ParseFailureLog` と WARNING へ記録する
- 最後以外のエクステント長が 2048 の整数倍でない場合、
  **読み出しは継続**しつつ `ParseFailureLog` へ記録する
- 長さの総和が情報長と一致しない場合は**情報長を正**とし、WARNING を記録する

**依存関係**: `DescriptorFactory`(AED の検証・解析)/ `MetadataPrefetcher`(AED の読み出し)/
`PartitionMapper`(AED 継続位置の論理→物理変換)/ `Logger`。
AED 継続位置 (種別 3) は partition 内の Logical Block Number で表されるため、`MetadataPrefetcher::plan()`
へ渡すには物理 LBA への変換が要る。その変換を行えるのは `PartitionMapper` だけである

---

## TreeBuildPipeline

**説明**: ディレクトリツリーの構築に使う部品（`RetryingBlockReader` → `MetadataPrefetcher` →
`PartitionMapper::resolve_metadata()` → `AllocationDescriptorReader` → `DirectoryTreeBuilder`）を組み立てて持つ。
`MountLifecycle::startup()`（[functional-design-fuse.md](functional-design-fuse.md)「MountLifecycle」）、
`DumpCli::collect_file_tree()`（[functional-design-dump.md](functional-design-dump.md)「DumpCli」）、
`TreeStartAcceptance`の 3 か所が同じ組み立てを使う。部品は互いのアドレスを持つため、呼び出し側は
本クラスを自分のスタックに置き、組み立てた`DirectoryTreeBuilder`を本クラスが生きている間だけ使う。

**責務**: 部品を組み立てて保持し、組み立ての 2 か所の失敗（`TransferUnit::create()`と
`PartitionMapper::resolve_metadata()`）を呼び出し元が区別できる形で返す。

**インターフェース**:
```cpp
struct TreeBuildConfig {
  ChunkSize chunk = ChunkSize::from_bytes(std::size_t{1} * 1024 * 1024);
  RetryingBlockReader::Config retry;
  AllocationDescriptorReader::Limits limits;
  std::uint64_t metadata_cache_bytes = 0;
};

enum class TreeBuildStage : std::uint8_t { kTransferUnit, kMetadataPartition };

struct TreeBuildFailure {
  TreeBuildStage stage;
  Error error;
};

using TreeBuildWiring =
    std::variant<TreeBuildFailure, std::reference_wrapper<DirectoryTreeBuilder>>;

class TreeBuildPipeline {
 public:
  TreeBuildPipeline(DeviceIoLock& lock, const RecordedRangeMap& range, Statistics& statistics,
                    Logger& logger, const TreeBuildConfig& config) noexcept;

  TreeBuildPipeline(const TreeBuildPipeline&) = delete;
  TreeBuildPipeline(TreeBuildPipeline&&) = delete;
  TreeBuildPipeline& operator=(const TreeBuildPipeline&) = delete;
  TreeBuildPipeline& operator=(TreeBuildPipeline&&) = delete;
  ~TreeBuildPipeline() = default;

  [[nodiscard]] TreeBuildWiring wire(PartitionMapper& partitions, ParseFailureLog& failures);

 private:
  DeviceIoLock& lock_;
  const RecordedRangeMap& range_;
  Statistics& statistics_;
  Logger& logger_;
  const TreeBuildConfig& config_;
  std::optional<RetryingBlockReader> reader_;
  std::optional<MetadataPrefetcher> prefetcher_;
  std::optional<AllocationDescriptorReader> descriptors_;
  std::optional<DirectoryTreeBuilder> builder_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `TreeBuildPipeline()`（コンストラクタ） | `public` | `lock`/`range`/`statistics`/`logger`: 部品へ渡す協力者。`config`: 呼び出し元ごとに異なるチャンクの大きさ・リトライの構成・Allocation Descriptor の上限・キャッシュの上限。いずれも本クラスより長く生きること | 部品を持たない状態で構築する | - |
| `wire` | `public` | `partitions`: 呼び出し元が構築した`PartitionMapper`（組み立ての後も`resolve_metadata()`済みの状態で使われ続ける）。`failures`: Metadata Partition の解決で起きた失敗の記録先 | 組み立てた`DirectoryTreeBuilder`への参照。本クラスが生きている間、次に`wire()`を呼ぶまで使える。持っていた部品は捨ててから組み立て直す。`DeviceSession`を開いて転送上限を得てから閉じ、転送単位を作り、読み出し口・prefetcher（キャッシュの上限を`set_cache_limit()`で渡す）・Allocation Descriptor の読み取りを作り、`resolve_metadata()`を呼ぶ | `TransferUnit::create()`が失敗すれば`stage`が`kTransferUnit`の`TreeBuildFailure`、`resolve_metadata()`が失敗すれば`stage`が`kMetadataPartition`の`TreeBuildFailure`。どちらも`DirectoryTreeBuilder`を作らない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `lock_` | `private` | 転送上限を得るためと、prefetcher へ渡すためのロック |
| `range_` | `private` | prefetcher へ渡す記録済み範囲 |
| `statistics_` | `private` | 読み出し口と prefetcher へ渡す統計の記録先 |
| `logger_` | `private` | 部品へ渡すログの出力先 |
| `config_` | `private` | 組み立ての構成 |
| `reader_` | `private` | 読み出し口。`wire()`が転送単位を作れたときだけ値を持つ |
| `prefetcher_` | `private` | メタデータの一括読み込み。`reader_`を参照する |
| `descriptors_` | `private` | Allocation Descriptor の読み取り。`prefetcher_`を参照する |
| `builder_` | `private` | 組み立てた`DirectoryTreeBuilder`。`prefetcher_`と`descriptors_`を参照する。`wire()`が成功したときだけ値を持つ |

`TreeBuildConfig`のフィールドはいずれも`public`で、`chunk`は計画の単位（既定 1 MiB）、`retry`は読み出しのリトライの構成、
`limits`は Allocation Descriptor の上限、`metadata_cache_bytes`は`MetadataPrefetcher`のキャッシュの上限（既定 0）である。
`TreeBuildFailure`の`stage`は失敗した段階、`error`はその原因である。

**依存関係**: `DeviceIoLock` / `RecordedRangeMap` / `Statistics` / `Logger` / `RetryingBlockReader` / `MetadataPrefetcher` /
`AllocationDescriptorReader` / `DirectoryTreeBuilder` / `PartitionMapper`（`wire`の引数）

**設計上の要点**:
- **部品を本クラスのメンバーに持ち、呼び出し側のスタックに置かせる**。部品は互いのアドレスを持つため、関数の中で
  作って値で返すことはできない。本クラスを呼び出し側が持てば、部品は呼び出し側の関数の終わりまで生き、
  組み立てた`DirectoryTreeBuilder`を呼び出し側の普通の文で使える。コピーとムーブを禁じる（部品のアドレスが変わるため）。
  禁じていることは`src/udf/tree_build_pipeline.cpp`の`static_assert`が表明する
- 部品は`wire()`の中で順に作る（転送単位を作れたかで後の部品を作るかが決まる）ため、`std::optional`で持つ。
  メンバーの宣言順を参照される側から並べ、破棄が参照する側から行われるようにする
- **`wire()`は失敗の段階と組み立てた部品のどちらか一方だけを返す**（`std::variant`）。部品は`std::reference_wrapper`で
  返し、`nullptr`の状態を作らない。部品を取り出す別のメソッドにすると、`wire()`の前に呼ばれたときの戻り値が要る
- **失敗を2段階に分けるのは、`DumpCli`側が`TransferUnit`失敗と`MetadataPartition`
  失敗を異なる`ParseFailureLog`の`descriptor`ラベルで区別する必要があるためである**
  （`DumpCli::collect_file_tree()`のTU-21-61/TU-21-62が検証する）。`TreeStartAcceptance`も、
  転送単位の失敗だけはセッションによらないため受け入れるのに`stage`を見る。`MountLifecycle`側は
  どちらも`TreeBuildFailure::error`をマウントの失敗として返すため、`stage`を見ない
- mount と dump は`TreeBuildConfig::chunk`の既定値（1 MiB）を使う。チャンクの大きさを
  1 か所で決め、mount と dump で食い違わないようにするためである
- 2 つのフロントエンドが同じ組み立てを使うため、`blurayfs_core`（`src/udf/`）に置く
  （[architecture.md](../architecture.md)「共有したいコードが生じた場合は `blurayfs_core` または `blurayfs_common` へ降ろす」）

---

## TreeStartAcceptance

**説明**: `VolumeAcceptance`の実装（`tree_build_pipeline.hpp`）。候補のボリュームのファイルツリーの起点
（Metadata Partition・File Set Descriptor・ルートディレクトリの File Entry）を読めるかで、`VolumeProbe::probe()`が
前の候補へ移るかを決める。マウント（`MountLifecycle::startup()`）と、`--session`を指定しない`blurayfs-dump`が使う。

**責務**: 候補のボリュームのツリーの起点を読めるかを確かめる。

**インターフェース**:
```cpp
class TreeStartAcceptance final : public VolumeAcceptance {
 public:
  TreeStartAcceptance(DeviceIoLock& lock, const RecordedRangeMap& range, Statistics& statistics,
                      Logger& logger, const MediaInfo& media, const TreeBuildConfig& config) noexcept;

  [[nodiscard]] Result<void> accept(const VolumeLayout& layout) override;

 private:
  DeviceIoLock& lock_;
  const RecordedRangeMap& range_;
  Statistics& statistics_;
  Logger& logger_;
  const MediaInfo& media_;
  const TreeBuildConfig& config_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `TreeStartAcceptance`（コンストラクタ） | `public` | `lock`/`range`/`statistics`/`logger`/`config`: `TreeBuildPipeline`へ渡す部品。`media`: `classify_format()`へ渡す媒体情報 | - | - |
| `accept` | `public` | `layout`: 候補のボリューム | なし（`Result<void>`）。`classify_format()`が`kSupported`以外なら読まずに成功。そうでなければ`TreeBuildPipeline::wire()`で組み立てた`DirectoryTreeBuilder`の`read_tree_start()`を呼ぶ。転送単位を作れない（`TreeBuildStage::kTransferUnit`）場合も成功 | Metadata Partition を解決できない（`TreeBuildFailure::error`）か、`read_tree_start()`の失敗の`Error` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `lock_` | `private` | ディスクを読むためのロック |
| `range_` | `private` | 記録済み範囲 |
| `statistics_` | `private` | 読み出しの統計の記録先 |
| `logger_` | `private` | ログの出力先 |
| `media_` | `private` | `classify_format()`へ渡す媒体情報 |
| `config_` | `private` | 呼び出し側のツリー構築と同じ`TreeBuildConfig` |

**依存関係**: `VolumeAcceptance` / `TreeBuildPipeline` / `DirectoryTreeBuilder` / `PartitionMapper` / `classify_format()`

**設計上の要点**:
- 非対応形式のボリュームは受け入れる。形式の非対応では前のセッションへ移らず、呼び出し側が`classify_format()`で
  マウントを失敗させる (F-04)
- 転送単位を作れないのはドライブの問題であり、どのセッションでも同じなので受け入れる。呼び出し側のツリー構築が同じ失敗を返す
- 検査で読んだ箇所の解析失敗は、`accept()`の中で作って捨てる`ParseFailureLog`へ積む。採ったボリュームは呼び出し側の
  ツリー構築で同じ箇所を読み直して記録するため、呼び出し側の記録に二重に載せない

## ExtendedAttributeReader

**説明**: Extended Attributes Space をマウント時に集め、生バイト列のまま返す
（`getxattr`/`listxattr`の時点でディスクを読まないため）。Extended Attribute
(F-15) の読み出し・解析・マッピングは3段に分かれており、本クラスは第1段
(読み出し)を担う。段ごとに扱う対象が異なり、後段は前段の結果だけを見る。

| 段 | クラス | 入力 | 出力 |
|----|--------|------|------|
| 1 | `ExtendedAttributeReader`(本節) | File Entry の Extended Attributes 欄と Extended Attribute ICB の位置 | `ExtendedAttributeSpaces` (生バイト列 2 本) |
| 2 | `ExtendedAttributeParser` | Extended Attributes Space 1 本のバイト列 | `RawExtendedAttribute` の列 |
| 3 | `XattrMapper` | `RawExtendedAttribute` の列 | `XattrEntry` の列 |

**責務**: File Entry の Extended Attributes 欄と Extended Attribute ICB の
2つの領域から Extended Attribute の生バイト列を集める。

**インターフェース**:
```cpp
class ExtendedAttributeReader {
 public:
  ExtendedAttributeReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                          AllocationDescriptorReader& reader, Logger& logger) noexcept;

  [[nodiscard]] ExtendedAttributeSpaces read_spaces(std::span<const std::byte> embedded,
                                                    const LogicalBlockAddress& ea_icb,
                                                    ParseFailureLog& failures,
                                                    std::string_view path);

 private:
  [[nodiscard]] std::vector<std::byte> read_icb_space(const LogicalBlockAddress& ea_icb,
                                                      std::size_t budget, ParseFailureLog& failures,
                                                      std::string_view path);

  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  AllocationDescriptorReader& reader_;
  Logger& logger_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ExtendedAttributeReader`(コンストラクタ) | `public` | `prefetcher`/`partitions`/`reader`/`logger`: `DirectoryTreeBuilder`がFile Entryを読むときと同じ協力者 | - | - |
| `read_spaces` | `public` | `embedded`: File Entryの Extended Attributes欄。`ea_icb`: Extended Attribute ICBの位置（両欄が0なら領域は無い）。`failures`/`path`: 記録先 | 集めた`ExtendedAttributeSpaces`（2つの領域を連結しない） | 合計が`kMaxExtendedAttributeBytes`を超える分は読まずに捨て`kTruncated`で記録。EA ICBを読めなくてもembedded 側の Extended Attributes Space だけを持つ結果を返す（ファイルをツリーから除外しない） |
| `read_icb_space` | `private` | `ea_icb`: Extended Attribute ICBの位置。`budget`: 読める残りバイト数（`kMaxExtendedAttributeBytes`から embedded 側の消費分を引いた値）。`failures`/`path`: 記録先 | 読めたバイト列（`budget`を超える分は読まない） | ICBを読めなければ空のバイト列を返し`failures`へ記録する |
| `append_extent` | `-`（匿名名前空間） | `extent`: EA 用 ICB のエクステント 1 つ。`wanted`: 集める長さ。`context`: 記録先・ログ・位置・パス。`prefetcher`/`partitions`: 読み出しと変換。`space`: 積み先 | エクステントを読み、`wanted`に届くまでの分を`space`へ積めれば`true` | 物理 LBA へ写せない・読めない・記録済みでないなら`kTruncated`で記録して`false` |
| `report` | `-`（匿名名前空間） | `context`: 同上。`code`/`action`/`detail`: 記録する内容 | なし（`void`）。記録を積み、WARNING の水準が有効ならパスと理由を出す | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `prefetcher_` | `private` | コンストラクタで受け取る。ICB/エクステントの読み出しに使う |
| `partitions_` | `private` | コンストラクタで受け取る。論理→物理アドレス変換に使う |
| `reader_` | `private` | コンストラクタで受け取る。Extended Attribute ICBの Allocation Descriptor を解決する |
| `logger_` | `private` | コンストラクタで受け取る |

**依存関係**: `MetadataPrefetcher` / `PartitionMapper` / `AllocationDescriptorReader` / `Logger`

**設計上の要点**:
- **読み出しはマウント時に 1 度だけ行う (F-15)**。`ExtendedAttributeReader` を呼ぶのは
  `DirectoryTreeBuilder` であり、結果は `Node` が `ExtendedAttributeSpaces` として持つ。
  `getxattr` / `listxattr` の時点でディスクを読む経路は持たない
- **`Node` が持つのは解析結果ではなく生バイト列である**。F-28 の書き戻しで、他 OS が
  記録した Extended Attribute を識別子・Subtype・ヘッダチェックサムまで含めてバイト単位で保存する
  必要があり、また Extended Attribute ICB への退避要否は空間の実バイト数で決まるためである
- **2 つの Extended Attributes Space を連結しない**。embedded 側と ICB 側はそれぞれが独自の
  Extended Attribute Header Descriptor を持つ。連結すると
  2 本目のヘッダが属性の先頭に見える
- 1 ファイルが持つ Extended Attributes Space の合計は `kMaxExtendedAttributeBytes` (256 KiB、F-28 と同値) で
  頭打ちにする。超過分は読まずに捨て、`FailureAction::kTruncated` として記録する。
  壊れた媒体が巨大なエクステントを宣言してもメモリが際限なく増えないようにするためである
- 新しい読み出し経路を作らない。`MetadataPrefetcher` / `PartitionMapper` /
  `AllocationDescriptorReader` は `DirectoryTreeBuilder` が File Entry を
  読むときと同じものを使う

## ExtendedAttributeParser

**説明**: EA空間のバイト列を`RawExtendedAttribute`の列へ解析する（次のEAの
位置が決まらなくなる失敗ではそのEA空間の走査を打ち切り、1件の中身だけが
壊れている失敗ではその1件を捨てて走査を続ける）。Extended Attribute 処理3段の第2段
(`ExtendedAttributeReader`「説明」の表を参照)。

**責務**: EA空間1本のバイト列を`RawExtendedAttribute`の列へ解析する。

**インターフェース**:
```cpp
inline constexpr std::uint32_t kAlternatePermissionsAttributeType = 3;
inline constexpr std::uint32_t kFileTimesAttributeType = 5;
inline constexpr std::uint32_t kDeviceSpecificationAttributeType = 12;
inline constexpr std::uint32_t kImplementationUseAttributeType = 2048;
inline constexpr std::uint32_t kApplicationUseAttributeType = 65536;

inline constexpr std::uint32_t kFileTimeExistenceCreation = 0x01;

struct DeviceNumbers {
  std::uint32_t major = 0;
  std::uint32_t minor = 0;
};

class ExtendedAttributeParser {
 public:
  struct Limits {
    std::uint32_t max_attributes = 1024;
  };

  explicit ExtendedAttributeParser(Logger& logger) noexcept;
  ExtendedAttributeParser(Logger& logger, Limits limits) noexcept;

  [[nodiscard]] std::vector<RawExtendedAttribute> parse(std::span<const std::byte> space,
                                                        ExtendedAttributeSpace origin,
                                                        const LogicalBlockAddress& location,
                                                        ParseFailureLog& failures,
                                                        std::string_view path) const;

 private:
  Logger& logger_;
  Limits limits_;
};

[[nodiscard]] std::optional<DeviceNumbers> device_numbers_of(const RawExtendedAttribute& attribute);

[[nodiscard]] Result<std::optional<Timestamp>> creation_time_of(
    const RawExtendedAttribute& attribute);
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ExtendedAttributeParser`(コンストラクタ) | `public` | `logger`: ログ出力先。`limits`: 省略時は既定値(`max_attributes=1024`) | - | - |
| `parse` | `public` | `space`: EA空間の先頭から始まるバイト列。`origin`: どちらの領域か。`location`/`failures`/`path`: 記録用 | 解析した`RawExtendedAttribute`の列 | 個々の失敗は`failures`へ記録し、走査は継続する（戻り値自体は常に返る） |
| `device_numbers_of` | `public`(非メンバ関数) | `attribute`: Device Specification Extended Attribute（型12） | デバイス番号（`DeviceNumbers`。`major`/`minor`） | 可変部が必須の欄に足りなければ`std::nullopt` |
| `creation_time_of` | `public`(非メンバ関数) | `attribute`: File Times Extended Attribute（型5） | 生成日時（`Timestamp`）。「記録されていない」場合は空の値で返す（呼び出し側が「可変部が足りない」場合と区別できるようにするため） | 可変部が足りなければ`Error` |
| `has_header_descriptor` | `-`（匿名名前空間） | `space`: EA 空間 | 先頭に Extended Attribute Header Descriptor（Tag 262、24 バイト）があれば`true`。`parse`はその直後から、無ければ先頭から属性をたどる | 失敗しない |
| `is_usable_length` | `-`（匿名名前空間） | `length`: Attribute Length。`remaining`: 空間の残り | 共通部（12 バイト）以上・4 の倍数・残りに収まる、のすべてを満たせば`true`（次の属性の位置が決まる） | 失敗しない |
| `build_attribute` | `-`（匿名名前空間） | `header`: 共通部の Type・Subtype・Length。`attribute`: 属性 1 件。`origin`: 領域。`context`: 記録先・ログ・位置・パス | `RawExtendedAttribute`。Implementation Use / Application Use は`fill_use_area`で識別子と可変部を取り出し、それ以外は共通部の後ろ全体を可変部とする | Alternate Permissions（記録してはならない）は`kUnsupportedFormat`・`kSkipped`で記録して`std::nullopt`。`fill_use_area`が失敗すれば`std::nullopt` |
| `fill_use_area` | `-`（匿名名前空間） | `target`: 書き込み先。`attribute`/`context`: 同上 | Implementation Use Length の範囲を取り出し、ヘッダチェックサムが合えば Implementation Identifier と、チェックサムの後ろの可変部を`target`へ書いて`true` | 固定部より短い・長さが属性を超える（`kTruncatedDescriptor`）、チェックサムが合わない（`kBadTagChecksum`）なら`kSkipped`で記録して`false` |
| `use_area_checksum` | `-`（匿名名前空間） | `attribute`: 属性 | 先頭 48 バイトの和の下位 16 ビット | 失敗しない |
| `read_regid` | `-`（匿名名前空間） | `attribute`: 属性 | 16 バイト目からの 32 バイトを読んだ`EntityId` | 失敗しない（長さは`fill_use_area`が確かめる） |
| `copy_into` | `-`（匿名名前空間） | `out`: 固定長の配列。`source`: 写すバイト列 | なし（`void`）。短い方の長さだけ写す | 失敗しない |
| `read_le32` | `-`（匿名名前空間） | `data`/`offset`: バイト列と位置 | `offset`から 4 バイトをリトルエンディアンで読んだ値 | 失敗しない（範囲は呼び出し側が確かめる） |
| `read_le16` | `-`（匿名名前空間） | `data`/`offset`: バイト列と位置 | `offset`から 2 バイトをリトルエンディアンで読んだ値 | 同上 |
| `report` | `-`（匿名名前空間） | `context`: 同上。`code`/`action`/`detail`: 記録する内容 | なし（`void`）。記録を積み、WARNING の水準が有効ならパスと理由を出す | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `logger_` | `private` | コンストラクタで受け取る |
| `limits_` | `private` | `max_attributes`(1つのEA空間から取り出す Extended Attribute 件数の上限。既定1024)を保持する |

`Limits::max_attributes`(`public`)は壊れた媒体が際限なく属性を並べていても
走査が終わるようにするための上限。`DeviceNumbers`(`major`/`minor`の2
フィールドを持つ値型、いずれも`public`)はDevice Specification Extended Attribute から
取り出したデバイス番号を表す。

**依存関係**: I/O を行わず、`Logger` と `ParseFailureLog` のみに依存する

**設計上の要点**:
- **解析の失敗は 2 段階で扱う**。Attribute Length が不正で次の属性の位置が決まらない場合は
  **その Extended Attributes Space の走査を打ち切る**。1 件の中身だけが壊れている場合はその 1 件を捨てて続ける
- Device Specification (Attribute Type 12) は xattr ではなく
  `InodeAttr::rdev` の出どころになる。File Times の生成日時も同様に
  `Timestamps::create` へ入る
- この 2 種の**固定欄が足りているかは、値を取り出す側(`device_numbers_of`/
  `creation_time_of`)が確かめる**。`parse`自体は種別に依存しない欄しか知らないため、
  Attribute Type ごとの最小長を持たない。足りない場合はその 1 件だけを捨てて
  次の属性へ進み、`ParseFailureLog` に記録する。記録しないと、生成日時が
  Attribute Time へ落ちた理由を利用者が確かめられない。
  なお「生成日時が記録されていない」File Times EA (File Time Existence の
  ビット 0 が立たない) は媒体として正常であり、記録の対象にしない

## XattrMapper

**説明**: `RawExtendedAttribute`の並びを`XattrEntry`の並びへ写す（写すのは
`*blurayfs Linux XATTR`とUDF 2.60が定める識別子に対応する`user.udf.*`の2系統だけ。
値は解釈しない）。Extended Attribute 処理3段の第3段(`ExtendedAttributeReader`「説明」の
表を参照)。

**責務**: `RawExtendedAttribute`の列を`XattrEntry`の列へ写す。

**インターフェース**:
```cpp
inline constexpr std::string_view kBlurayfsXattrIdentifier = "*blurayfs Linux XATTR";

class XattrMapper {
 public:
  struct Limits {
    std::size_t max_value_bytes = std::size_t{64} * 1024;
  };

  explicit XattrMapper(Logger& logger) noexcept;
  XattrMapper(Logger& logger, Limits limits) noexcept;

  [[nodiscard]] std::vector<XattrEntry> map(std::span<const RawExtendedAttribute> attributes,
                                            const LogicalBlockAddress& location,
                                            ParseFailureLog& failures, std::string_view path) const;

 private:
  Logger& logger_;
  Limits limits_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `XattrMapper`(コンストラクタ) | `public` | `logger`: ログ出力先。`limits`: 省略時は既定値(`max_value_bytes=64KiB`) | - | - |
| `map` | `public` | `attributes`: 解析済みの Extended Attribute（記録順）。`location`/`failures`/`path`: 記録用 | 写せた属性（`XattrEntry`の列、記録順・名前重複なし） | 写せなかった属性は`failures`へ記録し、`mapped`からは除く |
| `map_attribute` | `-`（匿名名前空間） | `attribute`: 属性 1 件。`max_value_bytes`: 値の上限。`context`: 記録先・ログ・位置・パス | 写した`XattrEntry`。`*blurayfs Linux XATTR`は`decode_blurayfs_xattr`で、既知の UDF の識別子は`known_udf_name`の名前で読み取り専用として写す | Implementation Use でない・識別子を持たない・未知の識別子なら記録せずに`std::nullopt`。値が上限を超えれば`kUnsupportedFormat`で記録して`std::nullopt` |
| `decode_blurayfs_xattr` | `-`（匿名名前空間） | `attribute`/`max_value_bytes`/`context`: 同上 | 可変部の名前長・値長に続く名前と値から作った`XattrEntry` | 名前長・値長が読めない・名前と値が属性を超える（`kTruncatedDescriptor`）、値が上限を超える（`kUnsupportedFormat`）なら記録して`std::nullopt`。名前が`is_exposable_name`に当たらなければ記録せずに`std::nullopt` |
| `is_exposable_name` | `-`（匿名名前空間） | `name`: xattr 名 | 空でなく 255 バイト以下で、`user.`/`security.`/`trusted.`のいずれかで始まれば`true`（`system.`は POSIX ACL の名前空間であり扱わない） | 失敗しない |
| `known_udf_name` | `-`（匿名名前空間） | `identifier`: Implementation Identifier | 既知の UDF の識別子に対応する xattr 名（`user.udf.`で始まる）。未知なら空 | 失敗しない |
| `report` | `-`（匿名名前空間） | `context`: 同上。`code`/`detail`: 記録する内容 | なし（`void`）。`kSkipped`の記録を積み、WARNING の水準が有効ならパスと理由を出す | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `logger_` | `private` | コンストラクタで受け取る |
| `limits_` | `private` | `max_value_bytes`(1属性の値の大きさの上限)を保持する |

**`XattrMapper::Limits`のフィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `max_value_bytes` | `public` | 1属性の値の大きさの上限(バイト)。既定値64KiB。Linuxの xattr 値の上限に合わせる |

**依存関係**: I/O を行わず、`Logger` と `ParseFailureLog` のみに依存する

**設計上の要点**:
- **`XattrMapper` が公開するのは 2 系統だけ**である。本プロジェクトが記録した
  `*blurayfs Linux XATTR` (Implementation Use、識別子は `kBlurayfsXattrIdentifier`) と、
  UDF 2.60 が定める既知の識別子に対応する `user.udf.*` である。後者は `read_only`
  を立てる。名前を決められない属性は公開しない (媒体上には存在するため、
  `blurayfs-dump --section=xattr` の raw 側には現れる)。`*UDF FreeEASpace` /
  `*UDF FreeAppEASpace` は空き領域であり中身を持たないため、既知の識別子の対応表には
  含めない
- **`kBlurayfsXattrIdentifier` を専用の識別子とする**。UDF は Linux の xattr を運ぶ形式を
  定めていないため、本プロジェクトが定めた形式を他の実装が書いたものと取り違えないよう、
  専用の識別子を使う
- xattr の名前の長さの上限は 255 バイト (`kMaxNameLength`、Linux VFS の
  `XATTR_NAME_MAX`) とする
- **値は解釈しない**。`security.NTACL` のように中身を解釈してはならない属性があるため、
  名前ごとの分岐を持たないことでその規則を満たす
- Alternate Permissions は写さない。UDF 2.60 が記録を
  禁じており、記録されていたとしても許可ビットの出どころにしない

---

## icb_reader: read_icb_descriptor / icb_fields_of

**説明**: `DirectoryTreeBuilder`と`ExtendedAttributeReader`が同じ手順でICBを
読む。読み出しの単位（1論理ブロック）と失敗の表し方をここに1つだけ置く。
`common_fields_of<Entry>()`は`FileEntry`と`ExtendedFileEntry`が継承関係を
持たないが同名・同型の欄を持つため、テンプレートで1つに書く。

**責務**: ICB 1 個を物理 LBA から読み、File Entry と Extended File Entry の
どちらであっても同じ形 (`CommonIcbFields`) で扱えるようにする。

```cpp
// 物理 LBA から ICB を 1 個読み、Descriptor として返す
[[nodiscard]] Result<std::unique_ptr<Descriptor>>
    read_icb_descriptor(Lba physical_lba, std::uint32_t expected_lbn, MetadataPrefetcher& prefetcher);

// File Entry / Extended File Entry に共通する欄だけを取り出す。
// どちらでもない descriptor では std::nullopt を返す
[[nodiscard]] std::optional<CommonIcbFields> icb_fields_of(const Descriptor& descriptor);

// ディスク上の timestamp を UTC を基準にした時点へ変換する
[[nodiscard]] FileTime to_time_point(const Timestamp& stamp) noexcept;

// Type 1 の TimeZone が規格の範囲 (−1440〜1440) の外にあり、「指定なし」(−2047) でもないとき true
[[nodiscard]] bool has_out_of_range_timezone(const Timestamp& stamp) noexcept;

// 年・月・日・時・分・秒のいずれかが範囲の外にあるとき true
[[nodiscard]] bool has_out_of_range_fields(const Timestamp& stamp) noexcept;

// 範囲外の TimeZone・範囲外の欄を持つ日時を found へ積む
void collect_timestamp_issues(std::vector<TimestampIssue>& found, std::string_view field,
                              const Timestamp& stamp);

struct TimestampIssue {
    std::string_view field;        // "access" 等。静的文字列を指す
    std::string      description;  // "time zone=1441" / "year=0 month=13 ..."（記録の detail に入る）
};

// CommonIcbFields のメンバ (抜粋)
std::vector<TimestampIssue> timestamp_issues;  // 範囲外の TimeZone・範囲外の欄を持つ日時
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `read_icb_descriptor` | `physical_lba`: 読み出す物理ブロック位置。`expected_lbn`: Tag Location と照合する partition 相対の Logical Block Number(呼び出し元が `PartitionMapper` へ渡した `LogicalBlockAddress::logical_block_number`)。`prefetcher`: 読み出し経路 | 解析した`Descriptor` | 未記録の位置なら`kCorruptExtentList` |
| `to_time_point` | `stamp`: ディスク由来の`Timestamp` | UTC を基準にした`FileTime`（下記「日時の変換規則」）。欄の値によらず溢れない | 全域関数であり失敗しない |
| `has_out_of_range_timezone` | `stamp`: ディスク由来の`Timestamp` | Type 1 で TimeZone が −1440〜1440 の外にあり、−2047 でもなければ`true` | 全域関数であり失敗しない |
| `has_out_of_range_fields` | `stamp`: ディスク由来の`Timestamp` | 年 1〜9999・月 1〜12・日 1〜31・時 0〜23・分 0〜59・秒 0〜59（Type 2 のみ 0〜60）のいずれかを外れれば`true`。秒未満の欄は判定しない | 全域関数であり失敗しない |
| `collect_timestamp_issues` | `found`: 積む先。`field`: 日時の種類（静的文字列）。`stamp`: 調べる`Timestamp` | なし。範囲外の TimeZone と範囲外の欄をそれぞれ 1 件として`found`へ積む | 失敗しない |
| `icb_fields_of` | `descriptor`: 解釈したい`Descriptor` | File Entry/Extended File Entryとして解釈した`CommonIcbFields` | どちらでもなければ`std::nullopt` |
| `common_fields_of<Entry>`（ヘッダのテンプレート） | `entry`: File Entry か Extended File Entry | 両方に共通する欄（ICB Tag・長さ・所有者・リンク数・許可・Extended Attribute・Allocation Descriptor・アクセス／更新／属性変更日時と、その無効の印と問題）を写した`CommonIcbFields` | 失敗しない |
| `type_of`（匿名名前空間） | `stamp`: 日時 | Type and Time Zone の上位 4 ビットの Type | 失敗しない |
| `timezone_minutes_of`（匿名名前空間） | `stamp`: 日時 | 下位 12 ビットを 2 の補数として読んだ TimeZone（分） | 失敗しない |
| `is_within_timezone_range`（匿名名前空間） | `minutes`: TimeZone | −1440〜1440 なら`true` | 失敗しない |
| `utc_offset_of`（匿名名前空間） | `stamp`: 日時 | 「日時の変換規則」の UTC との差。Type 1 で範囲内の TimeZone ならその分、それ以外は 0 | 失敗しない |
| `subsecond_of`（匿名名前空間） | `stamp`: 日時 | 秒未満の 3 欄から求めたマイクロ秒。いずれかが 100 以上なら 0 | 失敗しない |
| `floor_div`（匿名名前空間） | `value`: 被除数。`divisor`: 正の除数 | 負の無限大の向きへ丸めた商 | 失敗しない |
| `days_from_civil`（匿名名前空間） | `year`/`month`/`day`: 先発グレゴリオ暦の年月日（月は 1〜12） | 1970-01-01 からの日数 | 失敗しない |
| `max_second_of`（匿名名前空間） | `stamp`: 日時 | 秒の上限。Type 2 は閏秒を認めて 60、それ以外は 59 | 失敗しない |
| `fields_of`（匿名名前空間） | `stamp`: 日時 | 年・月・日・時・分・秒を`year=… month=…`の形で並べた文字列（`TimestampIssue::description`） | 失敗しない |

**日時の変換規則**:

| 記録されている値 | 変換 |
|---|---|
| Type 1、TimeZone が −1440〜1440 | 記録された時刻から TimeZone の分を引いて UTC にする |
| Type 1、TimeZone がそれ以外（−2047「指定なし」を含む） | 差を 0 とし、記録された時刻を UTC として扱う |
| Type 1 以外 | TimeZone を使わず、記録された時刻を UTC として扱う |
| 秒未満の 3 欄（centiseconds / hundreds of microseconds / microseconds）がすべて 100 未満 | マイクロ秒まで反映する |
| 秒未満の欄のいずれかが 100 以上 | 秒未満を 0 にする |
| 年・月・日・時・分・秒が範囲外（`has_out_of_range_fields()`） | エラーにせず、はみ出した分を上の単位へ繰り上げる。月 0 は前年 12 月、月 13 は翌年 1 月、1 月 32 日は 2 月 1 日、24:00 は翌日 0:00 |

`common_fields_of()` はアクセス・更新・属性変更日時を、`icb_fields_of()` は Extended File Entry の
生成日時を調べ、範囲外の欄を持つ日時に `Timestamps` の無効の印を付け、問題を `timestamp_issues` へ積む。
記録するかどうかは呼び出し元が決める（`DirectoryTreeBuilder` の「日時の問題の記録」）。

**設計上の要点**:
- **範囲外の TimeZone は UTC として扱う**。規格の範囲外の値をそのまま引くと、日時が最大で約 34 時間
  （12 ビット符号付きの最大 2047 分）ずれるためである
- **範囲外の欄はエラーにせず繰り上げる**。エラーにするとそのファイルの属性が得られず、読み出しが止まるためである。
  計算した値を返し、無効であることは無効の印と記録（`DirectoryTreeBuilder` の「日時の問題の記録」）で示す
- `days_from_civil()`（匿名名前空間）は、年月日から 1970-01-01 からの日数を 64 ビット整数で求める。
  `std::chrono::year` の範囲は −32767〜32767 であり、年 −32768 や月の繰り上げで超えた年を `sys_days` へ渡すと
  結果が未規定になるため、標準の変換を使わない。月の繰り上げは `(年 × 12 + 月 − 1)` の床除算で行う
- `timezone_minutes_of()`（匿名名前空間）は、TimeZone を 12 ビットの 2 の補数として符号付きの分へ戻す
- `utc_offset_of()`（匿名名前空間）は「指定なし」を別の分岐で扱わない。−2047 は −1440〜1440 の外にあるため、
  範囲の判定だけで差 0 になる
- `subsecond_of()`（匿名名前空間）は、秒未満の欄のどれかが 100 以上なら欄の値を信用できないため、秒未満を 0 にする
- 2 つの descriptor 型による分岐を `icb_fields_of()` の 1 か所に閉じ込める。
  `DirectoryTreeBuilder` と `ExtendedAttributeReader` が同じ分岐を別々に書かないためである
- クラスにしないのは状態を持たないためである。呼び出しごとに渡された
  `MetadataPrefetcher` だけを使う
