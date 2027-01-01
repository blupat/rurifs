# 機能設計書: UDF レイヤー（ファイル構造とツリー構築）

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
UDF レイヤーのうち、ファイル構造（File Set Descriptor から下）を読み、メタデータツリーを
組み立てる部品と、`DirectoryTreeBuilder` が部品として持つ、空き領域を読む部品と、空き領域を管理する部品（BD-RE のビットマップと BD-R のトラック）と、メタデータの変更を記録する部品のクラス詳細を定める。UDF レイヤーのクラス図は [functional-design-udf.md](functional-design-udf.md) にある。

---

## DirectoryTreeBuilder

**説明**: File Set Descriptor (FSD)から辿り、ディレクトリツリー全体
（`MetadataTree`）を構築する。`MetadataPrefetcher`によるチャンク単位の一括
読み出しを使い、ICBごとのランダムアクセスを避ける。inode 番号を決める
`InodeAllocator`は、`build()`の 1 回の呼び出しごとに作る。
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

  [[nodiscard]] std::span<const DirectoryName> second_names() const noexcept;

  // File Set Descriptor だけを読む。build() も走査の起点を得るためにこれを呼ぶ。
  // ツリーを組み立てずに File Set の情報だけを表示する経路
  // (rurifs-dump --section=fileset) があるため、独立して呼べる形にしてある
  [[nodiscard]] Result<FileSetInfo> read_file_set(const VolumeLayout& layout);

  [[nodiscard]] Result<FileSetInfo> read_tree_start(const VolumeLayout& layout);

  [[nodiscard]] std::optional<FreeSpace> read_free_space(ParseFailureLog& failures);

  [[nodiscard]] bool has_unique_id_mapping(const VolumeLayout& layout, ParseFailureLog& failures);

 private:
  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  AllocationDescriptorReader& reader_;
  Logger& logger_;

  ExtendedAttributeReader xattr_reader_;
  ExtendedAttributeParser xattr_parser_;
  FreeSpaceReader free_space_reader_;
  std::vector<DirectoryName> second_names_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `DirectoryTreeBuilder`(コンストラクタ) | `public` | `prefetcher`/`partitions`/`reader`/`log`: 走査を通じて使い回す協力者 | - | - |
| `build` | `public` | `layout`: `VolumeProbe::probe()`の結果（`file_set_location`からFSDを読み、その`root_directory_icb`から走査を始める）。`failures`: 打ち切り・警告・除外の記録先 | 構築した`MetadataTree`。最初に`prefetcher_.cache(partitions_.metadata_extents())`を呼び、Metadata File をキャッシュする範囲として渡す | FSD自体、またはルートディレクトリのFile Entryが読めないか、その File Type がマッピングの表に無い場合のみ`Error`（それ以外の子孫の破損はツリーからの除去ではなく`ParseFailureLog`への記録と打ち切りで表現する） |
| `second_names` | `public` | なし | 最後の`build()`で、ほかの名前から参照済みのディレクトリを指すために飛ばした名前（`DirectoryName`）。1 つにつき`kIcbCycleDetected`の記録が 1 件ある | 失敗しない |
| `read_file_set` | `public` | `layout`: `VolumeProbe::probe()`の結果（`file_set_location`を読む） | FSDの要点（`FileSetInfo`）。Domain Identifier（`domain_id`）を含む | 位置を物理LBAへ写せない・読み出しに失敗した・その位置にあるのがFSDでない、のいずれかで`Error` |
| `read_tree_start` | `public` | `layout`: `read_file_set`と同じ | FSDの要点（`FileSetInfo`）。FSDに加えて、その`root_directory_icb`が File Entry / Extended File Entry として読めることを確かめる。ツリーは作らず、Metadata File のキャッシュも行わない | `read_file_set`の失敗、ルートの ICB を物理LBAへ写せない・読み出しに失敗した（その`Error`）、File Entry / Extended File Entry でない（`kUnknownDescriptor`）、File Type がマッピングの表に無い（`kUnsupportedFileType`）のいずれかで`Error` |
| `read_free_space` | `public` | `failures`: 読めなかったときの記録先 | `free_space_reader_.read(failures)`の結果（「FreeSpaceReader」） | `FreeSpaceReader::read`と同じ |
| `has_unique_id_mapping` | `public` | `layout`: `read_file_set`と同じ。`failures`: 読めなかったときの記録先 | System Stream Directory に、名前が`*UDF Unique ID Mapping Data`の File Identifier Descriptor があれば`true`。FSD の System Stream Directory ICB が (0, 0) なら`false` | FSD・System Stream Directory の File Entry・その内容のどれかを読めない、File Entry / Extended File Entry でない、FID を解析できないときは、`SystemStreamDirectory`・`kContinued`で記録して`false`（記録があるので、記録できないと判定される） |
| `stream_directory_bytes` | `-`（匿名名前空間） | `walk`: 同上。`icb_addr`: System Stream Directory の ICB の位置 | System Stream Directory の内容（FID の列）。埋め込みなら ICB の中、それ以外は`AllocationDescriptorReader::resolve`で解決して`read_directory_bytes`で読む | ICB を物理 LBA へ写せない・読めない・File Entry / Extended File Entry でない・内容を読み切れないとき、`SystemStreamDirectory`・`kContinued`で記録して`std::nullopt` |
| `assign_inode` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`unique_id`: File Entry の UniqueID | inode 番号。`icb_addr`がルート（`Walk::root_icb`）なら`kRootIno`、それ以外は`InodeAllocator::assign()`の番号 | `assign()`が理由を返したら、理由を`detail`に入れて`kInvalidUniqueId`・`kContinued`で記録する（番号は返す） |
| `report_next_unique_id` | `-`（匿名名前空間） | `walk`: 同上。`layout`: ボリューム | なし（`void`）。LVID があり、Next UniqueID が`InodeAllocator::max_unique_id()`以下なら、`LogicalVolumeIntegrityDescriptor`・`kInvalidUniqueId`・`kContinued`で記録する。LVID が Open で Implementation Identifier が `*rurifs` なら記録しない | 失敗しない |
| `describe` | `-`（匿名名前空間） | `issue`: `InodeAllocator::assign()`が返した理由 | 記録の`detail`に入れる英語の説明 | 失敗しない |
| `names_unique_id_mapping` | `-`（匿名名前空間） | `walk`: 同上。`bytes`: System Stream Directory の内容。`icb_addr`: その ICB の位置 | 名前が`*UDF Unique ID Mapping Data`の File Identifier Descriptor があるか。`has_unique_id_mapping`が使う | File Identifier Descriptor を解析できなければ`kContinued`で記録して`false` |
| `build_node` | `-`（匿名名前空間） | `walk`: 走査で使う協力者と状態（`Walk`）。`icb_addr`: ICB の位置。`depth`: ルートからの深さ。`path`: 記録に載せるパス。`is_hidden`: 指す名前のExistence ビット（ルートは偽） | ICB を読んで組み立てた`Node`と inode 番号。構築済みかどうかは ICB の位置で引き（`WalkContext::built`）、構築済みのファイルなら読み直さずに再利用する。inode 番号は File Entry を読んだ後に`assign_inode`で決める。`Node`には ICB の位置を持たせ、`is_hidden`を`InodeAttr`に入れる。ディレクトリなら`resolve_content`を通じて`enumerate_directory`を呼び、子を先に組み立てる（相互再帰） | 深さが 1024 を超える（`kIcbCycleDetected`）、ICB を物理 LBA へ写せない・読めない、File Entry / Extended File Entry でない（`kUnknownDescriptor`）、`admits_kind`が拒んだ、のいずれかで記録して`std::nullopt` |
| `admits_kind` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`file_type`: File Type。`kind`: 写した種別 | 木に入れてよければ`true`。ディレクトリなら`WalkContext::seen_directories`に加える | マッピングの表に無い（`kUnsupportedFileType`）なら`kExcluded`で記録して`false` |
| `file_kind_of` | `-`（匿名名前空間） | `file_type`: File Type | PRD F-02「ファイル種別のマッピング」の`FileKind`（249 は`kRegular`）。表に無い値は`kUnsupported` | 失敗しない |
| `resolve_content` | `-`（匿名名前空間） | `walk`/`icb_addr`: 同上。`place`: ディレクトリの inode 番号と、深さと、パス（`DirectoryPlace`）。`fields`: ICB の共通フィールド。`kind`: 種別 | 内容（エクステントの列・埋め込みデータ・リンク先）、ディレクトリなら子の列、読み出せる長さ、ブロック数（`ResolvedContent`）。Embedded Data（ICB Flags の下位 3 ビットが 3）は ICB の中を内容とし、そのブロック数は、ディレクトリとシンボリックリンクでは 0、それ以外では Information Length と実体の長さの小さいほうを 512 バイト単位に切り上げた数（`sectors_of()`）にする。ディレクトリ以外で、ICB Flags の下位 3 ビットが 0（`short_ad`）、ICB の partition が Metadata Partition（`is_metadata_partition`）なら、解決せずに`reject_content`の結果を返す。それ以外は`AllocationDescriptorReader::resolve`で解決する。解決した後、ディレクトリ以外で ICB の partition が Metadata Partition であり、Metadata Partition が参照する partition（`PartitionMapper::metadata_base_partition()`）と、中身を置いてよい read-only の partition（`PartitionMapper::metadata_read_only_partition()`）のどちらでもない partition を指すエクステント（未記録・未割当を含む）があれば（`has_extent_outside`）、`reject_content`の結果を返す | 失敗しない。`short_ad` を Metadata Partition で使ったファイルと、中身のエクステントが参照先と read-only の partition のどちらでもない partition を指すファイルは`reject_content`が記録する（ほかの失敗は呼び先が記録する）。ディレクトリの中身を読み切れなければ（`stopped`）、`FileEntry`・`kTruncated`で記録し、読めた分を列挙する |
| `is_metadata_partition` | `-`（匿名名前空間） | `partitions`: partition mapping（`PartitionMapper`）。`reference`: Partition Reference Number | その番号の partition が Metadata Partition なら`true` | 失敗しない（番号が無ければ`false`） |
| `has_extent_outside` | `-`（匿名名前空間） | `extents`: 解決したエクステント。`base`: Metadata Partition が参照する partition の Partition Reference Number。`read_only`: 中身を置いてよい read-only の partition の Partition Reference Number | `base`とも`read_only`とも違う partition を指すエクステントが 1 つでもあれば`true`。どちらも無ければ、エクステントがあれば`true` | 失敗しない |
| `reject_content` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`kind`: 種別。`detail`: 記録に載せる理由 | 読み出せる長さ 0・ブロック数 0 で、エクステントの無い内容（シンボリックリンクなら空の埋め込みデータ）を持つ`ResolvedContent` | 失敗しない。`kCorruptExtentList`・`kTruncated`で記録する |
| `extent_blocks` | `-`（匿名名前空間） | `extents`: 解決したエクステント | 記録済みと未記録のエクステントの長さの合計を 512 バイト単位に切り上げた数（`st_blocks`） | 失敗しない |
| `sectors_of` | `-`（匿名名前空間） | `bytes`: バイト数 | 512 バイト単位に切り上げた数 | 失敗しない |
| `read_directory_bytes` | `-`（匿名名前空間） | `walk`: 同上。`extents`: 解決したエクステント | 記録済みのエクステントを順に読んでつないだバイト列と、各範囲の先頭の partition 相対の Logical Block Number（`DirectoryBytes`）。未記録・未割当は読み飛ばす | 物理 LBA へ写せない・読めない・記録済みでない範囲に当たったら、そこまでの分と、打ち切った原因（`DirectoryBytes::stopped`。記録済みでないときは`kCorruptExtentList`）を返す。記録はしない（呼び出し元が経路ごとに記録する） |
| `enumerate_directory` | `-`（匿名名前空間） | `walk`/`place`: 同上。`dir_bytes`: ディレクトリの内容。`dir_icb_addr`: ディレクトリの ICB の位置。`out_children`: 積み先 | なし（`void`）。FID を`parse_one_fid`で順に読み、`append_child`で子を積み、最後に名前の昇順に並べる | FID を解析できなければ記録する。記録長が分かりディレクトリに収まれば`kExcluded`として次へ進み、分からなければ`kTruncated`として残りを打ち切る |
| `parse_one_fid` | `-`（匿名名前空間） | `dir_bytes`: ディレクトリの内容。`offset`: FID の位置 | FID と、4 バイト境界へ切り上げた記録長（`FidRecord`） | 解析できない・FID でない・記録長がディレクトリを超えるなら、FID を持たず、失敗の種別と理由を持つ記録。タグを検証できれば記録長も持つ（`recover_record_length`） |
| `partition_relative_lbn_for_offset` | `-`（匿名名前空間） | `ranges`: `DirectoryBytes`の範囲。`raw_offset`: ディレクトリの内容の中の位置 | その位置を含む論理ブロックの partition 相対の Logical Block Number（タグの Tag Location と照合する） | 失敗しない |
| `append_child` | `-`（匿名名前空間） | `walk`: 同上。`fid`: FID。`parent`: 親のディレクトリ（`DirectoryPlace`）。`out_children`: 積み先 | なし（`void`）。削除済みと親を指す FID は飛ばす。それ以外は、隠しか（Existence ビット）を渡して`build_node`で子を組み立て、名前・inode 番号・種別・隠し属性（Existence ビット）・FID の UDF Unique ID を積む | 名前が`unrepresentable_name_reason`に当たれば`kUnsupportedFormat`・`kExcluded`で記録して積まない。FID の指す ICB が`seen_directories`にあれば、`kIcbCycleDetected`・`kExcluded`で記録し、`second_names`に入れて積まない |
| `unrepresentable_name_reason` | `-`（匿名名前空間） | `name`: 名前 | FUSE で表現できない理由（空・`/`を含む・NUL を含む）。表現できれば`nullptr` | 失敗しない |
| `read_symlink_content` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`extents`: 解決したエクステント。`covered_length`: 読み出せる長さ | `read_directory_bytes`で読んだ`covered_length`分を`decode_symlink_content`で復元したリンク先 | 全体を読めなければ`kTruncatedDescriptor`・`kTruncated`で記録して空の埋め込みデータ |
| `decode_symlink_content` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`raw`: Path Component の列 | `decode_pathname`で復元したリンク先（`SymlinkTarget`） | 復元できなければ`kTruncated`で記録して空の埋め込みデータ |
| `parse_xattr_spaces` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`spaces`: 読んだ Extended Attribute の領域 | ICB に埋め込まれた領域、続いて EA 用 ICB の領域を`ExtendedAttributeParser::parse`で解析した属性の列 | 失敗しない（失敗は呼び先が記録する） |
| `device_id_of` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`kind`: 種別。`attributes`: 属性の列 | デバイスファイルなら Device Specification 属性の番号を`makedev`で組み立てた値。デバイスファイル以外は 0（属性があっても無視する） | デバイスファイルに使える属性が無ければ`kUnsupportedFormat`・`kContinued`で記録して 0 |
| `creation_time_from` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`attributes`: 属性の列 | File Times 属性のうち最初に生成日時を持つものの値 | 無ければ`std::nullopt`。生成日時の手前で終わる属性は`kSkipped`で記録して次を見る |
| `report_timestamp_issues` | `-`（匿名名前空間） | `walk`/`icb_addr`/`path`: 同上。`found`: 日時の問題 | なし（`void`）。問題があれば種類ごとに並べた`detail`で 1 件だけ`kInvalidTimestamp`・`kContinued`の記録を積む（「設計上の要点」の日時の問題の記録） | 失敗しない |
| `report_failure` | `-`（匿名名前空間） | `walk`: 同上。`location`/`descriptor_label`/`code`/`action`/`detail`: 記録する内容。`path`: パス（空なら記録の`path`を持たない） | なし（`void`）。記録を積み、WARNING の水準が有効なら`detail`とパスを出す | 失敗しない |

**依存関係**: `MetadataPrefetcher` / `PartitionMapper` / `AllocationDescriptorReader` /
`DescriptorFactory` / `Logger`。`InodeAllocator` は協力者として受け取らず、`build()` の中で
構築する。使った UniqueID を 1 回の構築の間だけ持つためである

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `prefetcher_` | `private` | コンストラクタで受け取る。ICB の一括読み込みに使う |
| `partitions_` | `private` | コンストラクタで受け取る。論理→物理アドレス変換に使う |
| `reader_` | `private` | コンストラクタで受け取る。Allocation Descriptor の解決に使う |
| `logger_` | `private` | コンストラクタで受け取る。解析失敗を記録する |
| `xattr_reader_` | `private` | 外部から受け取らず、`prefetcher_`/`partitions_`/`reader_`/`logger_`の4つを渡してここで組み立てる。この4つ以外に依存を持たず、差し替えの余地が無いためである |
| `xattr_parser_` | `private` | `logger_`だけを渡して組み立てる。差し替えの余地が無い点は`xattr_reader_`と同じ |
| `free_space_reader_` | `private` | `prefetcher_`/`partitions_`/`reader_`を渡してここで組み立てる。差し替えの余地が無い点は`xattr_reader_`と同じ |
| `second_names_` | `private` | 最後の`build()`で飛ばした、ディレクトリを指す 2 つ目以降の名前 |

**設計上の要点**:
- **Metadata File をキャッシュする範囲として渡すのは`build()`の中である** (F-19)。Metadata Partition の論理アドレスはすべて
  Metadata File の範囲へ写るため、その範囲を持てば Metadata Partition 経由で指す ICB はすべて含まれる。
  `build()`で渡すのは、`rurifs-dump --section=summary` / `fileset`（`read_file_set()`だけを呼ぶ）の読み出し量を増やさないためである
- **読み始めたディレクトリの ICB 位置の集合**（`WalkContext::seen_directories`）を `build()` の 1 回の呼び出しに閉じて保持し、
  名前がそこにある ICB を指していたら、その名前を飛ばす（`append_child()`）。読み終えたディレクトリを指す 2 つ目の名前と、
  自分の祖先を指す名前（循環）の両方が当たる。階層の深さ上限は 1024。
  この集合は `AllocationDescriptorReader` の AED 巡回検出用の集合とは別物であり、
  スコープも重ならない (こちらはディレクトリの親子関係、あちらは 1 ファイルの
  Allocation Descriptor 連鎖の循環を見る)
- **隠しかを、名前（`DirEntry::hidden`）とノードの属性（`InodeAttr::is_hidden`）の両方に入れる**。`getxattr(2)`には inode 番号しか渡されず、
  番号から名前を探すと、ノードの数に比例する時間が問い合わせごとにかかる。Samba が一覧で多数のファイルの`user.DOSATTRIB`を問い合わせることを**前提**とする（崩れても、返す値は変わらない）。
  ハードリンクは構築済みのノードを再利用するので、最初に見つけた名前の値になる
- **飛ばした名前を`second_names()`で返す**。ディレクトリを移した記録の途中で止まり、メタデータの上書きのレコードに両方の中身がそろっていないと、移動元と移動先の両方に名前がある。
  ホスト側ジャーナルの変更を当てれば解消するので、記録できるかを、当てた後に判定するためである（functional-design-fuse.md「MountLifecycle」）
- **同一 ICB を指す複数の FID (ハードリンク) では、構築済みノードを再利用する**。
  構築済みのノードと inode 番号を ICB の位置で引く表（`WalkContext::built`）を持ち、File Entry を読む前に引く。
  inode 番号は UniqueID から決まり、File Entry を読むまで分からないためである
- **rurifs が Open のまま残した LVID の Next UniqueID は確かめない**。LVID はマウントの最初の記録の時点の値を持つためである。新しい値は`TreeWriter`が木の最大値より大きい値から振る（functional-design-fs.md「TreeWriter」）
- **Next UniqueID は木を組み立てた後に確かめる**（`report_next_unique_id()`）。規則に合わない UniqueID と同じく
  `kInvalidUniqueId` で記録する。算出と記録の規則は functional-design-algorithms.md「1. inode 番号の算出 (F-09)」が定める
- **Unique ID Mapping Data Stream の有無だけを調べる**（`has_unique_id_mapping()`）。System Stream Directory のほかのストリームは読まない。
  持つディスクを記録できないとする理由は functional-design-fuse.md「MountLifecycle」の「読み書きできるマウント」が持つ
- **再利用するのはファイルだけである**。読み始めたディレクトリを 2 つ目以降の FID が指した場合は、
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
  rurifs はデータの読み出しに READ(10) だけを使う（`architecture.md` A-10）ため、規格に従うと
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
  当該ノードに印を付けて `rurifs-dump` から `has_named_streams` として出力する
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

## FreeSpaceMap / FreeSpace（`free_space.hpp`）

**説明**: 1 つの partition の空き領域を RAM に持ち、ECC ブロック単位で割り当てる。I/O をしない。
ディスクへの記録は呼び出し側が行う。

**責務**:
- ブロックごとの空きを持つ
- ECC ブロック単位で割り当てる。1 つの ECC ブロック（物理 LBA が 32 の倍数から始まる 32 ブロック）は、32 ブロックがすべて同じ区間にあり、すべて空きのときだけ空きとする
- 使っている（1 ブロックでも使用中の）ECC ブロックの中の、空いているブロック（**隙間**）の量と、半分以上空いた ECC ブロックを返す。隙間は Metadata Partition でだけ使う（「MetadataCommitter」）。ファイルデータは、全体が空いた ECC ブロックにだけ割り当てる
- 書き込みに失敗した場所などの、後に回すブロックの印を持つ。空きの数と Space Bitmap は変えない
- 割り当てと解放を、ロックなしで複数のスレッドから呼べるようにする

**インターフェース**:
```cpp
// partition の中のブロックと物理 LBA の対応の 1 区間
struct FreeSpaceSpan {
  std::uint32_t first_block = 0;
  std::uint32_t block_count = 0;
  Lba first_lba = 0;
};

enum class AllocationDirection : std::uint8_t { kForward, kBackward };

// 割り当てを探す範囲（partition の中のブロック番号。end_block は含まない）と向き
struct AllocationWindow {
  std::uint32_t first_block = 0;
  std::uint32_t end_block = 0;
  AllocationDirection direction = AllocationDirection::kForward;
  bool includes_avoided = false;  // 後に回すと決めたブロックも割り当てるか
};

// Physical Partition の中の、連続して割り当てた ECC ブロック
struct DataRun {
  std::uint32_t first_block = 0;
  std::uint32_t ecc_blocks = 0;
};

// 使っている ECC ブロックの数と、その中の空いているブロックの数
struct GapUsage {
  std::uint64_t used_ecc_blocks = 0;
  std::uint64_t free_blocks = 0;
};

// 一部だけが空いた ECC ブロック。free_mask は最下位のビットが first_block で、1 が空き
struct PartialEccBlock {
  std::uint32_t first_block = 0;
  std::uint32_t free_mask = 0;
};

inline constexpr std::uint32_t kAllBlocksFree = 0xFFFFFFFF;

// 写せる、32 ブロック分の空きのビット（1 が空き）
class BlockBits {
 public:
  BlockBits() noexcept = default;
  BlockBits(const BlockBits& other) noexcept;
  BlockBits& operator=(const BlockBits& other) = delete;
  BlockBits(BlockBits&& other) noexcept;
  BlockBits& operator=(BlockBits&& other) = delete;
  ~BlockBits() = default;

  [[nodiscard]] std::uint32_t load() const noexcept;
  void set(std::uint32_t mask) noexcept;
  [[nodiscard]] std::uint32_t take(std::uint32_t mask) noexcept;

 private:
  std::atomic<std::uint32_t> bits_{0};
};

[[nodiscard]] std::optional<std::uint64_t> take_blocks(std::span<BlockBits> words,
                                                      std::uint64_t first_block,
                                                      std::uint64_t block_count) noexcept;

class FreeSpaceMap {
 public:
  FreeSpaceMap(std::span<const std::byte> bitmap, std::uint32_t block_count,
               std::vector<FreeSpaceSpan> spans);

  [[nodiscard]] std::uint64_t free_ecc_blocks() const noexcept;
  [[nodiscard]] std::uint32_t free_mask(std::uint32_t first_block) const noexcept;
  [[nodiscard]] std::uint64_t free_blocks() const noexcept;
  [[nodiscard]] std::uint32_t block_count() const noexcept;
  [[nodiscard]] GapUsage gap_usage() const;
  [[nodiscard]] bool has_many_gaps() const;
  // 区間に全体が入る ECC ブロックのすべて
  [[nodiscard]] std::vector<PartialEccBlock> ecc_blocks() const;
  [[nodiscard]] std::vector<PartialEccBlock> half_free_ecc_blocks() const;
  [[nodiscard]] std::optional<std::uint32_t> allocate(std::uint32_t ecc_blocks,
                                                      std::uint32_t alignment_blocks,
                                                      const AllocationWindow& window);
  [[nodiscard]] std::uint32_t allocate_scattered(std::uint32_t ecc_blocks,
                                                 const AllocationWindow& window,
                                                 std::vector<DataRun>& runs);
  void release(std::uint32_t first_block, std::uint32_t block_count);
  void mark_used(std::uint32_t first_block, std::uint32_t block_count) noexcept;
  void avoid(std::uint32_t first_block, std::uint32_t block_count) noexcept;
  [[nodiscard]] bool is_avoided(std::uint32_t first_block, std::uint32_t block_count) const noexcept;
  void append_span(const FreeSpaceSpan& span);
  [[nodiscard]] std::optional<Lba> lba_of(std::uint32_t block) const noexcept;
  [[nodiscard]] std::vector<std::byte> to_bitmap() const;
  [[nodiscard]] std::span<const FreeSpaceSpan> spans() const noexcept;

 private:
  [[nodiscard]] static std::uint64_t first_ecc_block_in(const FreeSpaceSpan& span) noexcept;
  [[nodiscard]] std::optional<std::uint64_t> first_used_block(
      std::uint64_t first_block, std::uint64_t block_count) const noexcept;
  [[nodiscard]] static bool is_placeable(std::uint64_t start, std::uint64_t wanted,
                                         std::uint64_t alignment,
                                         const AllocationWindow& window) noexcept;
  [[nodiscard]] std::uint64_t positions_in(const FreeSpaceSpan& span,
                                           std::uint64_t wanted) const noexcept;
  [[nodiscard]] std::optional<std::uint64_t> take_if_free(std::uint64_t start,
                                                          std::uint64_t wanted,
                                                          bool includes_avoided) noexcept;
  [[nodiscard]] std::optional<std::uint64_t> take_in_span(const FreeSpaceSpan& span,
                                                          std::uint64_t wanted,
                                                          std::uint64_t alignment,
                                                          const AllocationWindow& window) noexcept;
  [[nodiscard]] std::uint32_t take_scattered_in_span(const FreeSpaceSpan& span,
                                                     std::uint32_t ecc_blocks,
                                                     const AllocationWindow& window,
                                                     std::vector<DataRun>& runs);

  std::vector<BlockBits> words_;
  std::vector<BlockBits> avoided_;
  std::uint32_t block_count_ = 0;
  std::vector<FreeSpaceSpan> spans_;
};

// Metadata File の区間の列から、割付け済みの区間を FreeSpaceSpan の列にする
[[nodiscard]] std::vector<FreeSpaceSpan> spans_of(
    std::span<const MetadataPartition::PhysicalRun> runs);

// Metadata File と Metadata Mirror File の Extended File Entry のどちらか
enum class MetadataEntry : std::uint8_t { kMetadataFile, kMirror };

struct FreeSpace {
  FreeSpaceMap physical;
  FreeSpaceMap metadata;
  std::uint32_t metadata_alignment_blocks = 0;
  Lba metadata_bitmap_lba = 0;
  std::uint32_t metadata_bitmap_blocks = 0;
  MetadataEntry metadata_source = MetadataEntry::kMetadataFile;
  bool should_rebuild_metadata_copy = false;
  Lba metadata_last_lba = 0;
};

// Metadata File のエクステントと Physical Partition の位置から、追記型（BD-R）の FreeSpace を作る。
// どのブロックも使用中で、位置の対応だけを持つ
[[nodiscard]] FreeSpace write_once_free_space_of(
    std::span<const MetadataPartition::PhysicalRun> metadata_runs, Lba partition_start,
    std::uint32_t partition_blocks);

// 割り付け済みの最後のエクステントの、最後のブロックの物理 LBA
[[nodiscard]] std::optional<Lba> metadata_last_lba_of(
    std::span<const MetadataPartition::PhysicalRun> metadata_runs) noexcept;

// 続けて空いた `blocks` ブロックの、最初の位置（0〜31）
[[nodiscard]] std::optional<std::uint32_t> first_free_run(std::uint32_t free_mask,
                                                          std::uint32_t blocks) noexcept;

// ECC ブロックの番号の集合を書くときの、書き込みの塊の数
[[nodiscard]] std::size_t rewrite_runs(const std::set<std::uint64_t>& ecc_blocks,
                                       std::uint32_t run_ecc_blocks) noexcept;
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FreeSpaceMap`（コンストラクタ） | `public` | `bitmap`: Space Bitmap のビット列（ブロック s のビットはバイト s/8 のビット s mod 8 で、1 が空き）。`block_count`: partition のブロック数。`spans`: ブロックと物理 LBA の対応 | - | ビット列が足りないブロックは空きでないとする |
| `free_ecc_blocks` | `public` | なし | 空きの ECC ブロックの数 | 失敗しない |
| `free_mask` | `public` | `first_block`: ブロック番号 | `first_block`から 32 ブロックの空きのビット（最下位のビットが`first_block`。1 が空き）。範囲の外のブロックは 0 | 失敗しない |
| `free_blocks` | `public` | なし | 空きのブロックの数。LVID の Free Space Table に書く値 | 失敗しない |
| `block_count` | `public` | なし | 持っているブロックの数（partition のブロック数。`append_span()`で増える） | 失敗しない |
| `gap_usage` | `public` | なし | 使っている ECC ブロックの数と、その中の空いているブロックの数（`GapUsage`）。区間に一部しか入らない ECC ブロックは数えない | 失敗しない |
| `has_many_gaps` | `public` | なし | 隙間の合計が`kManyGapBlocks`を超え、隙間の割合（隙間の合計 ÷ （使っている ECC ブロックの数 × 32））が 50% 以上か | 失敗しない |
| `half_free_ecc_blocks` | `public` | なし | 使っている ECC ブロックのうち、`kHalfFreeBlocks`以上が空いたもの。空きの多い順で、同じなら番号の小さい順 | 失敗しない |
| `ecc_blocks` | `public` | なし | 区間に全体が入る ECC ブロックごとの、先頭のブロック番号と空き（`free_mask()`） | 失敗しない |
| `allocate` | `public` | `ecc_blocks`: 連続して割り当てる ECC ブロックの数。`alignment_blocks`: 割り当ての先頭の partition の中のブロック番号をこの倍数にする（0 は 1 とみなす）。`window`: 探す範囲と向き | 候補のうち最初に見つかったものの先頭のブロック番号。候補は、先頭が`window.first_block`以上で終わりが`window.end_block`以下、1 つの区間の中、ECC ブロック境界、`alignment_blocks`の倍数、すべて空き、のものである。`window.includes_avoided`が偽なら、後に回すブロックを含むものは候補にしない。`kForward`は区間を前から・区間の中を小さい方から、`kBackward`は区間を後ろから・区間の中を大きい方から調べる。割り当てたブロックは空きでなくなる | 見つからなければ`std::nullopt` |
| `allocate_scattered` | `public` | `ecc_blocks`: 割り当てる ECC ブロックの数。`window`: 探す範囲と向き。`runs`: 割り当てた run の積み先 | 割り当てた ECC ブロックの数（`ecc_blocks`以下）。区間と区間の中の ECC ブロックを`allocate`と同じ向きと順に調べ、空いていて範囲の中にある ECC ブロック（`window.includes_avoided`が偽なら、後に回すブロックを含まないもの）を 1 つずつ割り当てて、`ecc_blocks`個で止める。同じ区間の中で、直前に積んだ run と続く ECC ブロックはその run を伸ばす（`kForward`は後ろへ、`kBackward`は前へ）。区間をまたいではまとめない | 足りなければ、割り当てられた分だけを積み、その数を返す |
| `append_span` | `public` | `span`: 足す区間 | なし（`void`）。区間を足し、`block_count()`を区間の終わりまで増やして、区間のブロックを空きにする。Metadata File に領域を足すときに呼ぶ（BD-RE は Metadata File の記録の前、追記型は後） | 失敗しない |
| `lba_of` | `public` | `block`: partition の中のブロック番号 | そのブロックの物理 LBA | どの区間にも無ければ`std::nullopt` |
| `to_bitmap` | `public` | なし | Space Bitmap のビット列（`block_count()`ビットを 8 で切り上げたバイト数。並びはコンストラクタの`bitmap`と同じ）。空きのブロックだけを 1 にする | 失敗しない |
| `spans` | `public` | なし | 区間の列 | 失敗しない |
| `is_placeable` | `private static` | `start`/`wanted`: 範囲。`alignment`: 整列。`window`: 探す範囲 | 範囲が`window`の中にあり、`start`が`alignment`の倍数なら`true`（空きと partition の終わりは見ない） | 失敗しない |
| `positions_in` | `private` | `span`: 区間。`wanted`: 範囲のブロック数 | 区間の中で、物理 LBA が 32 の倍数から始まる`wanted`ブロックの範囲を置ける位置の数。区間の終わりが partition の外なら、partition の終わりまでで数える | 失敗しない |
| `take_if_free` | `private` | `start`/`wanted`: partition の中の範囲（呼び出し側が`positions_in()`の位置で保つ）。`includes_avoided`: 後に回すブロックも割り当てるか | 範囲がすべて空きなら割り当てて値なし。`first_used_block()`で使用中のブロックが見つかれば、割り当てずにそのブロック。`includes_avoided`が偽で、後に回すブロックがあれば、同じくそのブロック。確かめた後に同時に割り当てられたときは`take_blocks()`が返すブロック | 失敗しない |
| `take_in_span` | `private` | `span`: 区間。ほかは`is_placeable`と同じ | 区間の中の位置を`window.direction`の向きに調べ、`is_placeable()`で`take_if_free()`できた最初の範囲の先頭のブロック番号。`take_if_free()`が使用中か後に回すブロックを返したら、そのブロックを含む位置を`positions_past()`の数だけ飛ばす | 無ければ`std::nullopt` |
| `take_scattered_in_span` | `private` | `span`: 区間。`ecc_blocks`: まだ要る数。ほかは`allocate_scattered`と同じ | 区間 1 つ分の`allocate_scattered`。割り当てた数 | 失敗しない |
| `first_missing_block` | `-`（匿名名前空間） | `part`: 語の部分。`bits`: その語の空き | 部分のうち、`bits`で空きでない最初のブロック | 失敗しない |
| `add_ecc_block` | `-`（匿名名前空間） | `runs`: 積み先。`span_begin`: その区間を調べ始めたときの`runs`の要素の数。`start`: 割り当てた ECC ブロックの先頭。`direction`: 向き | なし（`void`）。同じ区間で直前に積んだ run と続けばその run を伸ばし、続かなければ 1 ECC ブロックの run を積む | 失敗しない |
| `positions_past` | `-`（匿名名前空間） | `start`/`wanted`: 調べた範囲。`used`: 範囲の中の使用中のブロック。`direction`: 向き | `used`を含む位置を飛ばすのに進める位置の数。`kForward`は`(used − start) ÷ 32 + 1`（切り捨て）、`kBackward`は`(start + wanted − used) ÷ 32`（切り上げ） | 失敗しない |
| `release` | `public` | `first_block`/`block_count`: 解放する範囲 | なし（`void`）。範囲のうち partition の中のブロックを空きにする | 失敗しない |
| `mark_used` | `public` | `first_block`/`block_count`: 使用中にする範囲（partition の中） | なし（`void`）。範囲のブロックを使用中にする | 失敗しない |
| `avoid` | `public` | `first_block`/`block_count`: 後に回す範囲（partition の中） | なし（`void`）。範囲に印を付ける。空きかどうかは変えない。印は消えない（解放しても残る） | 失敗しない |
| `is_avoided` | `public` | `first_block`/`block_count`: 範囲（partition の中） | 印のあるブロックを含むか | 失敗しない |
| `first_marked` | `-`（匿名名前空間） | `words`: ビットの語。`first_block`/`block_count`: 範囲 | 範囲の中で、ビットが 1 の最初のブロック。無ければ値なし | 失敗しない |
| `first_free_run` | `public`（非メンバ） | `free_mask`: 32 ブロックの空き。`blocks`: 続けて要る数 | 続けて空いた`blocks`ブロックの、最初の位置 | 無いか、`blocks`が 32 より多ければ`std::nullopt` |
| `rewrite_runs` | `public`（非メンバ） | `ecc_blocks`: ECC ブロックの番号（物理 LBA ÷ 32）の集合。`run_ecc_blocks`: 1 回の書き込みになる ECC ブロックの数 | 番号が続く並びを`run_ecc_blocks`で区切った数 | 失敗しない |
| `kManyGapBlocks` / `kHalfFreeBlocks` | `-`（匿名名前空間） | - | 隙間を使い始める合計（512。1 MiB）と、隙間に入れる ECC ブロックの空きの下限（16） | - |
| `take_blocks` | `public`（非メンバ） | `words`: 空きの語。`first_block`/`block_count`: 範囲 | 範囲がすべて空きなら、空きでなくして値なし。語ごとに`BlockBits::take()`し、空きでないブロックがあれば、取ったビットを戻して、その語で空きでなかった最初のブロック | 失敗しない |
| `set_blocks` | `-`（匿名名前空間） | 同上 | なし（`void`）。範囲を空きにする | 失敗しない |
| `words_for` | `-`（匿名名前空間） | `blocks`: ブロックの数 | 要る語の数 | 失敗しない |
| `WordPart` / `part_at` | `-`（匿名名前空間） | `block`/`end`: 範囲 | `block`から始まり`end`を越えない、1 語に入る部分（語の番号・ビット・終わり） | 失敗しない |
| `BlockBits`（写しとムーブの構築） | `public` | `other`: 元 | 元の値を読んで持つ。`std::vector`に入れるために要る。ほかのスレッドが使う間は呼ばない | 失敗しない |
| `load` / `set` / `take` | `public`（`BlockBits`） | `mask`: ビット | `load`は今の値。`set`は`mask`のビットを 1 にする。`take`は`mask`のビットを 0 にし、その前に 1 だったビットを返す | 失敗しない |
| `write_once_free_space_of` | `public`（非メンバ） | `metadata_runs`: Metadata File のエクステントを物理 LBA へ写した列。`partition_start`/`partition_blocks`: Physical Partition の開始 LBA とブロック数 | 追記型の`FreeSpace`。`physical`は全体 1 区間で空きが無く、`metadata`は`spans_of(metadata_runs)`の区間を持ち、`block_count`は最後の区間の終わりで、空きが無い。`metadata_last_lba`は`metadata_last_lba_of(metadata_runs)`の値（無ければ 0）。ほかの項目は既定 | 失敗しない |
| `metadata_last_lba_of` | `public`（非メンバ） | `metadata_runs`: 同上 | 割り付けなしを除いた最後のエクステントの、最後のブロックの物理 LBA（`TrackSpace::load()`の`metadata_lba`）。無ければ`std::nullopt` | 失敗しない |
| `spans_of` | `public`（非メンバ） | `runs`: Metadata File のエクステントを物理 LBA へ写した列（`PartitionMapper::resolve_file_runs()`の結果） | 記録済みと、割付け済みで未記録の区間を、ファイル内の位置をブロック番号にした`FreeSpaceSpan`の列にしたもの。ブロック数は長さを論理ブロック単位へ切り上げる。未割付けの区間は物理 LBA を持たないため入れない（空きにならない） | 失敗しない |
| `first_ecc_block_in` | `private static` | `span`: 区間 | 区間の中で、物理 LBA が 32 の倍数になる最初のブロック番号 | 失敗しない |
| `first_used_block` | `private` | `first_block`/`block_count`: partition の中の範囲（呼び出し側が`positions_in()`の位置で保つ） | 範囲の中で最初の使用中のブロック。すべて空きなら値なし | 失敗しない |
| `is_bit_set` | `-`（匿名名前空間） | `bitmap`: ビット列。`block`: ブロック | そのブロックのビットが 1 なら`true`。ビット列の外は`false` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `FreeSpaceSpan::first_block` / `block_count` / `first_lba` | `public` | 区間の先頭の partition の中のブロック番号・ブロック数・先頭の物理 LBA |
| `DataRun::first_block` / `ecc_blocks` | `public` | 先頭の partition の中のブロック番号と、連続する ECC ブロックの数。1 つの区間の中にあるので、物理 LBA も連続する |
| `GapUsage::used_ecc_blocks` / `free_blocks` | `public` | 使っている ECC ブロックの数と、その中の空いているブロックの数 |
| `PartialEccBlock::first_block` / `free_mask` | `public` | ECC ブロックの先頭の partition の中のブロック番号と、32 ブロックの空き |
| `BlockBits::bits_` | `private` | 32 ブロック分の空きのビット |
| `words_` | `private` | ブロック番号の順に 32 ブロックずつの空き |
| `avoided_` | `private` | ブロック番号の順に 32 ブロックずつの、後に回す印（1 が後に回す） |
| `block_count_` | `private` | 持っているブロックの数 |
| `spans_` | `private` | ブロックと物理 LBA の対応 |
| `FreeSpace::physical` / `metadata` | `public` | Physical Partition と Metadata Partition の空き |
| `FreeSpace::metadata_bitmap_lba` / `metadata_bitmap_blocks` | `public` | Metadata Bitmap の Space Bitmap Descriptor を置いた、Metadata Bitmap File の最初の記録済みのエクステントの物理 LBA とブロック数。`MetadataCommitter`が Metadata Bitmap を書く位置と、移さずに書ける大きさの上限。Metadata File を伸ばして Metadata Bitmap を移したら、`MetadataCommitter`が新しい領域に変える |
| `FreeSpace::metadata_source` | `public` | Metadata File と Mirror の Extended File Entry のうち、正とする側。マウントが Metadata Partition の対応を作った側（`PartitionMapper::is_using_mirror()`） |
| `FreeSpace::should_rebuild_metadata_copy` | `public` | 正とする側でないほうを、最初の記録で正とする側から作り直すか（読めない、または Allocation Descriptor から求めた区間の列が違う） |
| `FreeSpace::metadata_last_lba` | `public` | 追記型の Metadata File の最後の位置（`metadata_last_lba_of()`の値。無ければ 0）。`TrackSpace::load()`に渡す。BD-RE では 0 のまま |
| `FreeSpace::metadata_alignment_blocks` | `public` | Metadata Partition Map の Alignment Unit Size。Metadata File を伸ばす領域を`physical.allocate()`で割り当てるときの`alignment_blocks`に使う。32 を超えるなら、空いている ECC ブロックを集めて伸ばさない（`gather_extension`） |

**依存関係**: `MetadataPartition::PhysicalRun`（`spans_of`・`write_once_free_space_of`・`metadata_last_lba_of`の引数）

**設計上の要点**:
- **空きは 32 ブロックごとの語を`std::atomic`で持ち、割り当ては、すべて空きと確かめてから語ごとに取り、取れない語があれば取った分を戻す**。`FileEditor`の割り当てと、記録の中の解放が同時に起きるためである。確かめた後に同時に取られたときだけ戻すので、戻すまでの間に空きでないと見えるのは、割り当てが重なったときに限る。使用中のブロックを二重に割り当てることは無い
- **書けなかった場所は、使用中にせず印を付ける**（`avoid()`）。使用中にすると空きの数が減り、受け付けたデータが入らなくなるためである。ほかに空きが無ければ、`includes_avoided`を真にして割り当てる。印は書き出しのスレッドが付け、`FileEditor`の予約も読むので、空きと同じ`std::atomic`の語で持つ
- **候補の範囲が空きでなかったら、見つけた使用中のブロックを含む位置を飛ばす**（`take_in_span`）。`kForward`では、使用中のブロックより前のブロックを 2 度調べないので、区間のブロックの数に比例する時間で終わる
- **続けて割り当てられないときの割り当て（`allocate_scattered`）は、ECC ブロックの位置を 1 回たどる**。1 つ割り当てるたびに先頭から探し直さないので、区間の ECC ブロックの数に比例する時間で終わる。続く ECC ブロックを 1 つの run にまとめるのは、同じ区間の中に限る。区間が違えば、ブロック番号が続いても物理 LBA が続くとは限らないためである
- ECC ブロックの境界は物理 LBA で決める。Metadata Partition は Metadata File のエクステントごとに区間を持ち、エクステントが ECC ブロックの境界に揃っていなくても、揃っていない部分を空きとしないだけで正しく扱える
- 新しく割り当てて書くファイルデータは、まったく使われていない ECC ブロックにだけ書く。書き込みに失敗しても、今の内容が入った ECC ブロックを壊さないためである（PRD F-27）。メタデータは、隙間が多いときだけ、同じ記録で書き換える File Entry がある ECC ブロックと、半分以上空いた ECC ブロックの隙間にも書く（「MetadataCommitter」の「使っている ECC ブロックの空いたブロックに入れる」）。File Entry は同じ位置で上書きして切り替える（「MetadataCommitter」）
- どの範囲からどの向きに割り当てるかは、呼び出し側が [functional-design-disc-layout.md](functional-design-disc-layout.md)「記録が進んだときの扱い」に従って決め、`AllocationWindow`で渡す。
  範囲の境界は`compute_disc_layout()`の`DiscLayout`が持つ。向きを渡せるようにしているのは、「メタデータの範囲の後ろ側から割り当てる」を表すためである
- **隙間を使い始めるのは、割合が 50% 以上で、合計が 1 MiB を超えてからにする**（`has_many_gaps()`）。半分以上空いた ECC ブロックに入れると、続けて 1 か所に書けるものが離れた場所に分かれるので、割合が低いうちは使わない。
  割合が 50% のとき、メタデータが占める量は、使っている量の 2 倍である。1 回の記録の`WRITE(12)`の数には上限があるので、2 倍を超えることもある。合計の条件は、数個のファイルを書いただけの新しいディスクで、減る量が少ないのに書く場所を増やさないためである。
  割合が 50% 以上なら空きの平均が 16 ブロック以上なので、`half_free_ecc_blocks()`は 1 つ以上を返す

## BlockPlacer（`block_placer.hpp`）

**説明**: 新しいメタデータを、使っている ECC ブロックの空いたブロックのどこに置くかを、RAM の上だけで選ぶ。I/O をしない。記録するとき（`MetadataCommitter`）と、1 回の記録に入れる変更を選ぶとき（functional-design-fs.md「CommitLoad」）の両方が使う。

**責務**:
- 書き換える File Entry がある ECC ブロックを、書く順番に並べる（`write_order()`）
- 新しいメタデータを、それを指す File Entry と同じ ECC ブロックか、それより先に書く ECC ブロックにだけ置く
- 半分以上空いた ECC ブロックへの`WRITE(12)`の数を、上限までにする
- 全体が空いた ECC ブロックをどこから使うかと、書く範囲の数を求める（`FreshRanges`）

**インターフェース**:
```cpp
// ECC ブロックは、番号（物理 LBA ÷ 32）で表す。

// 1 つの WRITE(12) で書く、番号が続く ECC ブロック
using EccBatch = std::vector<std::uint64_t>;

// 書き換える ECC ブロックを、書く順番に並べる。`first` にあるものをすべて先にする
[[nodiscard]] std::vector<EccBatch> write_order(const std::set<std::uint64_t>& rewritten,
                                                const std::set<std::uint64_t>& first,
                                                std::uint32_t run_ecc_blocks);

// 新しいメタデータの置き場所を選ぶのに使う空きのコピー
struct PlacementSpace {
  // 1 ブロックでも空いた ECC ブロック
  std::map<std::uint64_t, PartialEccBlock> rewritable;
  // 半分以上空いた ECC ブロック（空きの多い順）
  std::vector<std::pair<std::uint64_t, PartialEccBlock>> gaps;
  std::map<std::uint64_t, std::size_t> gap_positions;  // 番号から、gaps の中の位置
  // 全体が空いた ECC ブロックの、続く範囲の長さ（番号の昇順）
  std::vector<std::uint64_t> whole_ranges;
  std::vector<std::uint32_t> whole_starts;  // その範囲ごとの、先頭のブロック番号
  // 空きを残したまま Metadata File を伸ばしてよい ECC ブロックの数
  std::uint64_t extendable_ecc_blocks = 0;

  void add_gap(std::uint64_t ecc, const PartialEccBlock& block);
};

// 全体が空いた ECC ブロックのうち、前から使ってよい範囲の数
inline constexpr std::size_t kMaxFreshRanges = 8;

// 全体が空いた ECC ブロックの使い方
enum class FreshSource : std::uint8_t {
  kFront,      // 番号の小さいほうから
  kLongest,    // 長い範囲から
  kExtension,  // Metadata File を伸ばした、続いた場所
};

// 全体が空いた ECC ブロックの続く範囲から、使い方と、書く範囲の数を求める
class FreshRanges {
 public:
  FreshRanges() = default;
  FreshRanges(std::span<const std::uint64_t> lengths, std::uint64_t extendable_ecc_blocks);

  [[nodiscard]] FreshSource source_for(std::uint64_t ecc_blocks) const;
  [[nodiscard]] std::size_t count_for(std::uint64_t ecc_blocks) const;
  // 長い順の、`lengths` の中の位置
  [[nodiscard]] std::vector<std::size_t> longest_first() const;

 private:
  [[nodiscard]] static std::size_t ranges_in(std::span<const std::uint64_t> totals,
                                             std::uint64_t ecc_blocks);

  std::vector<std::uint64_t> lengths_;
  std::vector<std::uint64_t> front_totals_;    // 前からの長さの累計
  std::vector<std::uint64_t> longest_totals_;  // 長い順の長さの累計
  std::uint64_t extendable_ecc_blocks_ = 0;
};

// 置き場所 1 つ。first_block は Metadata Partition の中のブロック番号
struct PlacedSpot {
  std::uint64_t ecc = 0;
  std::uint32_t ecc_first_block = 0;
  std::uint32_t first_block = 0;
  std::uint32_t free_mask = 0;  // 置く前の空き
};

// 新しいメタデータを、使っている ECC ブロックの空いたブロックに置く場所を選ぶ。それを指す
// File Entry より後に書く ECC ブロックは選ばない。
class BlockPlacer {
 public:
  BlockPlacer() = default;
  BlockPlacer(std::span<const EccBatch> order, std::shared_ptr<const PlacementSpace> space,
              std::uint32_t run_ecc_blocks, std::uint32_t max_gap_writes);

  // `owners` は、置くものを指す File Entry がある ECC ブロック（無ければ空）。置ける場所が無ければ
  // 値を返さない
  [[nodiscard]] std::optional<PlacedSpot> take(std::uint32_t blocks,
                                               std::span<const std::uint64_t> owners);
  // 読めなかった ECC ブロックを使わない
  void reject(std::uint64_t ecc);
  [[nodiscard]] std::size_t gap_writes() const noexcept;
  [[nodiscard]] bool is_rewritten(std::uint64_t ecc) const;

 private:
  struct Candidate {
    std::uint64_t ecc = 0;
    std::size_t batch = 0;
    PartialEccBlock block;
  };

  // 使ってよい、書き換える ECC ブロック。`before` より前のまとまりのすべてと、`same`
  struct Reach {
    std::size_t before = 0;
    std::optional<std::uint64_t> same;
  };

  [[nodiscard]] Reach reach_of(std::span<const std::uint64_t> owners) const;
  [[nodiscard]] std::optional<PlacedSpot> take_same(std::uint32_t blocks, const Reach& reach);
  [[nodiscard]] std::optional<PlacedSpot> take_before(std::uint32_t blocks, const Reach& reach);
  [[nodiscard]] std::optional<PlacedSpot> take_gap(std::uint32_t blocks);
  [[nodiscard]] std::optional<PlacedSpot> take_used_gap(std::uint32_t blocks);
  [[nodiscard]] std::optional<PlacedSpot> take_new_gap(std::uint32_t blocks);
  [[nodiscard]] std::optional<PlacedSpot> open_gap(std::size_t position, std::uint32_t blocks);
  [[nodiscard]] std::set<std::size_t> joining_gaps() const;
  [[nodiscard]] static std::optional<PlacedSpot> take_from(Candidate& candidate,
                                                           std::uint32_t blocks);

  std::shared_ptr<const PlacementSpace> space_ = std::make_shared<const PlacementSpace>();
  std::map<std::uint64_t, std::size_t> batches_;
  std::size_t batch_count_ = 0;
  std::vector<Candidate> rewritten_;                // 書く順番
  std::map<std::uint64_t, std::size_t> positions_;  // rewritten_ の中の位置
  std::size_t first_open_ = 0;                      // rewritten_ の、これより前はすべて埋まっている
  std::vector<Candidate> open_gaps_;                // 置いた、半分以上空いた ECC ブロック
  std::set<std::uint64_t> used_gaps_;               // その番号
  std::set<std::uint64_t> rejected_;
  bool has_open_gap_ = true;  // 1 ブロックも置けないと分かるまで真
  std::uint32_t run_ecc_blocks_ = 1;
  std::uint32_t max_gap_writes_ = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `write_order` | `public`（非メンバ） | `rewritten`: 書き換える ECC ブロック。`first`: 先に書くもの（`switches_first`）。`run_ecc_blocks`: 1 つの`WRITE(12)`で書く数の上限 | 1 つの`WRITE(12)`で書くまとまり（`EccBatch`）の列。`first`のまとまりをすべて先に、それぞれ番号の昇順に並べる。`first`とほかを 1 つのまとまりに混ぜない | 失敗しない |
| `append_batches` | `-`（匿名名前空間） | `order`: 積み先。`ecc_blocks`/`run_ecc_blocks`: 同上 | なし（`void`）。番号が続くものを`run_ecc_blocks`までまとめて足す | 失敗しない |
| `BlockPlacer()`（コンストラクタ） | `public` | `order`: 書く順番。`space`: 空き。`run_ecc_blocks`: 同上。`max_gap_writes`: 半分以上空いた ECC ブロックへの`WRITE(12)`の数の上限 | -（`order`にある ECC ブロックは、半分以上空いた ECC ブロックとしては使わない） | 失敗しない |
| `take` | `public` | `blocks`: 続けて要るブロック数。`owners`: 置くものを指す File Entry がある ECC ブロック（`order`にあるもの。無ければ空にし、どの ECC ブロックにも置ける） | 置き場所（`PlacedSpot`）。`take_same`、`take_before`、`take_gap`の順に探し、選んだブロックを空きから除く | 無ければ`std::nullopt` |
| `reject` | `public` | `ecc`: 読めなかった ECC ブロック | なし（`void`）。候補から外す | 失敗しない |
| `gap_writes` | `public` | なし | 使った、半分以上空いた ECC ブロックへの`WRITE(12)`の数 | 失敗しない |
| `is_rewritten` | `public` | `ecc`: ECC ブロック | `order`にあるか | 失敗しない |
| `reach_of` | `private` | `owners`: 同上 | 使ってよい範囲（`Reach`）。`before`: 最も先に書く`owners`のまとまりの番号。それより前のまとまりは、どれも使ってよい。`same`: その`owners`の ECC ブロック。同じまとまりの別の ECC ブロックにも`owners`があれば値が無い | 失敗しない |
| `take_same` / `take_before` | `private` | `blocks`: 同上。`reach`: 使ってよい範囲 | `Reach::same`の ECC ブロックの空き／`Reach::before`より前のまとまりの、最初に入る ECC ブロックの空き | 入らなければ`std::nullopt` |
| `take_gap` / `take_used_gap` / `take_new_gap` | `private` | `blocks`: 同上 | 半分以上空いた ECC ブロックの空き。すでに使ったものを先に、次にまだ使っていないもの（空きの多い順）を探す | 同上 |
| `open_gap` | `private` | `position`: `PlacementSpace::gaps`の中の位置。`blocks`: 同上 | まだ使っていない ECC ブロックの空き。書き換えるもの・使ったもの・読めなかったものは選ばない | 同上 |
| `joining_gaps` | `private` | なし | 上限まで使った後に使える、使ったものと番号が続く ECC ブロックの、`gaps`の中の位置。足しても`gap_writes()`が上限を超えないもの | 失敗しない |
| `FreshRanges()`（コンストラクタ） | `public` | `lengths`: 全体が空いた ECC ブロックの、続く範囲の長さ（番号の昇順）。`extendable_ecc_blocks`: 空きを残したまま Metadata File を伸ばしてよい数 | -。2 つの累計を作る | 失敗しない（確保の失敗を除く） |
| `FreshRanges::source_for` | `public` | `ecc_blocks`: 要る ECC ブロックの数 | 使い方（`FreshSource`）。「設計上の要点」の「書く範囲の数を抑える」 | 失敗しない |
| `FreshRanges::count_for` | `public` | 同上 | 書く範囲の数の見込み。0 なら 0、`extendable_ecc_blocks`に入れば 1、ほかは長い範囲から使う数（入りきらなければ、伸ばす分の 1 を足す） | 失敗しない |
| `FreshRanges::longest_first` | `public` | なし | 長い順の、`lengths`の中の位置。同じ長さなら前から | 失敗しない（同上） |
| `FreshRanges::ranges_in` | `private static` | `totals`: 長さの累計。`ecc_blocks`: 同上 | 使う範囲の数。入りきらなければ、範囲の数 + 1 | 失敗しない |
| `PlacementSpace::add_gap` | `public` | `ecc`: ECC ブロック。`block`: その空き | なし（`void`）。`gaps`と`gap_positions`に足す | 失敗しない |
| `take_from` | `private static` | `candidate`: ECC ブロック。`blocks`: 同上 | その中の、続けて空いた最初の位置（`first_free_run()`） | 入らなければ`std::nullopt` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `PlacementSpace::rewritable` / `gaps` / `gap_positions` / `whole_ranges` | `public` | 1 ブロックでも空いた ECC ブロック、半分以上空いた ECC ブロック（空きの多い順）、番号からその位置への表、全体が空いた ECC ブロックの続く範囲の長さ |
| `PlacementSpace::whole_starts` / `extendable_ecc_blocks` | `public` | `whole_ranges`の範囲ごとの先頭の Metadata Partition のブロック番号、空きを残したまま Metadata File を伸ばしてよい ECC ブロックの数 |
| `FreshRanges::lengths_` / `front_totals_` / `longest_totals_` / `extendable_ecc_blocks_` | `private` | 続く範囲の長さと、前から・長い順の累計（変更 1 つごとに数えるので、二分探索で求める）、伸ばしてよい数 |
| `PlacedSpot::ecc` / `ecc_first_block` / `first_block` / `free_mask` | `public` | ECC ブロックの番号、その先頭のブロック番号、置く先頭のブロック番号、置く前の空き |
| `batches_` / `batch_count_` | `private` | 書き換える ECC ブロックの番号から、まとまりの番号への表と、まとまりの数 |
| `rewritten_` / `positions_` / `first_open_` | `private` | 空きのある書き換える ECC ブロック（書く順番）、番号からその位置への表、これより前はすべて埋まっている位置（多くの変更を置くときに、初めから探し直さない） |
| `space_` | `private` | 空き。コピーした`BlockPlacer`どうしで共有し、変えない |
| `open_gaps_` / `used_gaps_` / `rejected_` / `has_open_gap_` | `private` | 使った、半分以上空いた ECC ブロックの残りの空き、その番号、読めなかったものの番号、1 ブロックでも置ける見込みがあるか |
| `run_ecc_blocks_` / `max_gap_writes_` | `private` | コンストラクタの引数 |

**依存関係**: `PartialEccBlock`・`first_free_run()`・`rewrite_runs()`（「FreeSpaceMap / FreeSpace」）

**設計上の要点**:
- **書く順番を先に決め、指す側より前にだけ置く**。どの ECC ブロックがどれを指すかは、置いた後に決まる。後から順番を求めると、互いに指し合って順番が決まらない場合があり、同じ ECC ブロックを 2 回書くことになる。順番を先に決めれば、指し合いが起きず、`WRITE(12)`の数が増えない
- 同じまとまりの別の ECC ブロックに置かないのは、1 つの`WRITE(12)`のうち一部の ECC ブロックだけが記録されて止まると、指す側だけが新しくなりうるためである
- 半分以上空いた ECC ブロックは、書き換える ECC ブロックのどれよりも先に書くので、どの`owners`のものも置ける
- **書く範囲の数を抑える**（`FreshRanges`）。全体が空いた ECC ブロックが離れていると、範囲ごとに光ピックアップが移動し、記録が長くなるためである。実機の BD-RE では 109 か所に 27 秒かかった（1 か所約 0.25 秒）。要る数を、次の順に決める
  1. 前から使って 8 範囲（`kMaxFreshRanges`）までに収まれば、前から使う（`kFront`）。少しずつの記録が、続いた空きを細かく分けないようにするためである
  2. 長い範囲から使って 8 範囲までに収まれば、長い範囲から使う（`kLongest`）
  3. 要る数が`extendable_ecc_blocks`に入れば、空きを残したまま Metadata File を伸ばし、続いた場所に置く（`kExtension`）。伸ばすと約 6 秒かかるので、8 範囲までには使わない
  4. どれでもなければ、長い範囲から使う（`kLongest`）
- `count_for()`は、伸ばしてよい量に入れば 1、ほかは長い範囲から使う数を返す。8 範囲までに収まって空きを使うとき（`kFront`と、伸ばせるときの`kLongest`）は、実際がそれより 7 つまで多いことがあるが、確かめるのは最後に 1 回なので、増えるのは約 2 秒までである。前からの数を返すと、離れた空きが多いディスクで記録が細かく分かれる
- 半分以上空いた ECC ブロックの一覧（`space_`）は変えずに共有し、使ったものだけを持つ。変更を選ぶとき（functional-design-fs.md「CommitLoad」）は、変更 1 つごとに`BlockPlacer`をコピーして置いてみるので、一覧をコピーすると、ECC ブロックの数だけ時間がかかるためである

## TrackSpace（`track_space.hpp`）

**説明**: BD-R のトラックごとの書き込み位置（NWA）と空き（Free Blocks）を RAM に持ち、メタデータ用とファイルデータ用のトラックの追記の書き先を返す。トラックを使い切ったときは `RESERVE TRACK` で分割する。BD-RE の `FreeSpaceMap` に当たるが、ビットマップを持たず、トラックの NWA を進めて割り当てる。

**責務**:
- ドライブの全トラック（開始・終わり・NWA・Free Blocks）を読み、メタデータ用・ファイルデータ用のトラックを決める
- 役割のトラックの NWA から、追記の書き先（LBA と ECC ブロック数）を返し、NWA と空きを進める。書き込みそのものは行わない
- 役割のトラックを使い切ったとき、「記録が進んだときの扱い」→「BD-R」（[functional-design-disc-layout.md](functional-design-disc-layout.md)）に従ってトラックを分割する。開いたトラックが 4 本以上のときは分割しない
- 上書き（POW）や書き込みの失敗の後に、ドライブから全トラックを読み直す
- メタデータ用とファイルデータ用の空きの合計を返す

**インターフェース**:
```cpp
enum class TrackRole : std::uint8_t { kMetadata, kData };

// 返した書き先。lba から ecc_blocks 個の ECC ブロックが続けて書ける
struct TrackRun {
  Lba lba = 0;
  std::uint32_t ecc_blocks = 0;
};

class TrackSpace {
 public:
  [[nodiscard]] static Result<TrackSpace> load(DeviceSession& session, Lba metadata_lba);
  [[nodiscard]] Result<TrackRun> allocate(DeviceSession& session, TrackRole role,
                                          std::uint32_t ecc_blocks);
  [[nodiscard]] Result<void> refresh(DeviceSession& session);
  [[nodiscard]] std::uint64_t free_blocks() const noexcept;
  [[nodiscard]] std::uint64_t recorded_blocks() const noexcept;
  [[nodiscard]] bool has_role(TrackRole role) const noexcept;
  [[nodiscard]] Result<bool> confirm(DeviceSession& session, TrackRole role);

 private:
  struct Track {
    Lba start = 0;
    Lba end = 0;
    Lba next_writable = 0;
    std::uint64_t free_blocks = 0;
  };

  struct Roles {
    std::optional<std::size_t> metadata;
    std::optional<std::size_t> data;
  };

  TrackSpace(std::vector<Track> tracks, std::size_t anchor_index, Lba metadata_lba);

  [[nodiscard]] Result<std::size_t> split_for_data(DeviceSession& session);
  [[nodiscard]] Result<std::size_t> split_for_metadata(DeviceSession& session);
  [[nodiscard]] Result<std::size_t> reserve_front(DeviceSession& session, std::size_t index,
                                                  std::uint64_t front_ecc_blocks);
  [[nodiscard]] TrackRun take(std::size_t index, std::uint32_t ecc_blocks);
  [[nodiscard]] std::optional<std::size_t> role_index(TrackRole role) const noexcept;
  void assign_roles() noexcept;

  std::vector<Track> tracks_;
  std::size_t anchor_index_;
  Lba metadata_lba_;
  Roles roles_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `load` | `public static` | `session`: コマンド列。`metadata_lba`: Metadata File の最後の位置の LBA。このトラックを役割を決める目印にする | トラックを読んで役割を決めた`TrackSpace` | `READ DISC INFORMATION`・`READ TRACK INFORMATION`の失敗はそのまま。`metadata_lba`を含むトラックが無ければ`kCorruptExtentList` |
| `allocate` | `public` | `session`: コマンド列。`role`: 書き先の役割。`ecc_blocks`: 要る ECC ブロックの数 | 役割のトラックの NWA から`min(ecc_blocks, 空きの ECC ブロック数)`個の書き先。NWA と空きを進める。役割のトラックが無いか使い切っていれば、先に分割してから返す | 分割の失敗（下記）はそのまま。分割できなければ`kNoSpace` |
| `refresh` | `public` | `session`: コマンド列 | ドライブから全トラックを読み直し、役割を決め直す。分割や割り当てで進めた値は、ドライブの値に置き換わる | `load`と同じ（目印を含むトラックが無い場合を含む） |
| `free_blocks` | `public` | なし | メタデータ用とファイルデータ用のトラックの Free Blocks の和。役割が無ければその分は 0 | 失敗しない |
| `recorded_blocks` | `public` | なし | 全トラックの記録済みのブロックの数の和（トラックの長さから Free Blocks を引いたもの）。ホスト側ジャーナルの照合に使う | 失敗しない |
| `has_role` | `public` | `role`: 役割 | その役割のトラックがあるか（`role_index()`が値を持つか）。無ければ次の`allocate()`はトラックを分割する（`RESERVE TRACK`） | 失敗しない |
| `confirm` | `public` | `session`: 問い合わせるコマンド列。`role`: 追記する役割 | NWA を合わせ直したか。その役割のトラックが無ければ`false`（次の`allocate()`は分割する）。あれば、そのトラック（番号は配列の位置 + 1）の READ TRACK INFORMATION を出し、NWA が有効で計算の値より先にあれば NWA と Free Blocks を問い合わせた値にし、NWA が無効なら Free Blocks を 0 にして（`read_tracks`と同じ扱い）、役割を決め直して`true`。同じか後ろなら`false`（割り当てたがまだ書いていない範囲の分だけ、計算の NWA はドライブより先にある。ドライブの交替は NWA を進めるだけである） | READ TRACK INFORMATION の`Error` |
| `split_for_data` | `private` | `session`: コマンド列 | メタデータ用の空きの後ろ側を新しいファイルデータ用のトラックにし、そのトラックの番号 | メタデータ用が無い・空きが 2 ECC ブロック未満・開いたトラックが 4 本以上なら`kNoSpace`。`RESERVE TRACK`の失敗はそのまま（一覧は変えない） |
| `split_for_metadata` | `private` | `session`: コマンド列 | ファイルデータ用のトラックを NWA で分け（記録済みの部分があるときだけ）、未記録の部分を前半（メタデータ用）と後半（ファイルデータ用）に分け、前半を新しい目印のトラックにして（分割の後も、マウントの中と再マウントの後で役割が同じになる）、その番号 | ファイルデータ用が無い・空きが 2 ECC ブロック未満・開いたトラックが 4 本以上なら`kNoSpace`。`RESERVE TRACK`の失敗はそのまま（失敗した`RESERVE TRACK`の分は一覧を変えない。記録済みの部分を NWA で分けた後に失敗したときは、その分割は一覧に残る） |
| `reserve_front` | `private` | `session`: コマンド列。`index`: 分けるトラック。`front_ecc_blocks`: 前半に残す ECC ブロックの数 | `NWA + front_ecc_blocks × 32`で`RESERVE TRACK`を発行し、一覧のトラックを前半と後半に分けて、後半のトラックの番号 | `RESERVE TRACK`の失敗はそのまま（一覧は変えない） |
| `take` | `private` | `index`: 取るトラック。`ecc_blocks`: 要る数 | NWA から`min(ecc_blocks, 空きの ECC ブロック数)`個の書き先。NWA と空きを進め、役割を決め直す | 失敗しない |
| `role_index` | `private` | `role`: 役割 | 役割のトラックの番号。空きが 1 ECC ブロックに満たないか無ければ値なし | 失敗しない |
| `assign_roles` | `private` | なし | 一覧から`roles_`を決める（決め方は disc-layout「BD-R」） | 失敗しない |
| `TrackSpace`（コンストラクタ） | `private` | `tracks`: トラックの一覧。`anchor_index`: 目印のトラックの番号。`metadata_lba`: 目印の LBA | - | - |
| `no_space` | `-`（匿名名前空間） | `detail`: 理由 | `kNoSpace`の`Error` | 失敗しない |
| `ecc_blocks_of` | `-`（匿名名前空間） | `blocks`: ブロック数 | 含む ECC ブロックの数（切り捨て） | 失敗しない |
| `read_tracks` | `-`（匿名名前空間） | `session`: コマンド列 | 全トラックの`Track`。NWA_V が偽のトラックの Free Blocks は 0 | `READ DISC INFORMATION`・`READ TRACK INFORMATION`の失敗はそのまま |
| `find_anchor` | `-`（匿名名前空間） | `tracks`: トラックの一覧。`lba`: 目印の LBA | `lba`を含むトラックの番号 | 含むトラックが無ければ`kCorruptExtentList` |
| `count_open` | `-`（匿名名前空間） | `tracks`: トラックの一覧 | 空きが 1 ECC ブロック以上あるトラックの数 | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `TrackRun::lba` / `ecc_blocks` | `public` | 書き先の先頭 LBA と、続けて書ける ECC ブロックの数 |
| `Track::start` / `end` / `next_writable` / `free_blocks` | `private` | トラックの開始・終わり（含まない）・NWA・Free Blocks |
| `Roles::metadata` / `data` | `private` | メタデータ用・ファイルデータ用のトラックの番号 |
| `tracks_` | `private` | 開始の順のトラックの一覧 |
| `anchor_index_` | `private` | 役割を決める目印のトラックの番号。`split_for_metadata`が新しいメタデータ用のトラックへ移す |
| `metadata_lba_` | `private` | 目印の LBA。`refresh()`が目印のトラックを探し直すために持つ。`split_for_metadata`が新しいメタデータ用のトラックの開始 LBA にする |
| `roles_` | `private` | 今の役割 |
| `kMaxOpenTracks` | `-`（匿名名前空間） | 分割を許す開いたトラックの数の上限（4） |
| `kMinBlocksToSplit` | `-`（匿名名前空間） | 分割できる空きの ECC ブロックの最小の数（2） |

**依存関係**: `DeviceSession`（`read_disc_information()`・`read_track_information()`・`reserve_track()`）

**設計上の要点**:
- **割り当ての前に、呼び出し側が`confirm()`で追記するトラックの NWA を問い合わせる。割り当ては、役割のトラックを分割するとき（`RESERVE TRACK`）のほかはドライブに何も出さない**。書くのは呼び出し側で、返した位置へ順に書く。書き込みが失敗したり上書き（POW）が起きたりして呼び出し側の想定とドライブの NWA がずれうるときは（`MetadataCommitter`は`commit()`の追記の前と終わりに必ず）、`refresh()`でドライブの値に合わせる
- **トラックは使い切ってから分割する**。1 回に返す量を「要求と空きの小さいほう」にして、足りない分を呼び出し側が続けて要求する。端数を残したまま次のトラックへ移ると、開いたトラックが減らず、ファイルデータ用を「目印の後ろの最後の開いたトラック」で決められなくなる
- **分割の位置と役割の決め方は [functional-design-disc-layout.md](functional-design-disc-layout.md)「記録が進んだときの扱い」→「BD-R」に従う**。分割で範囲が動くため、固定の LBA の範囲では再マウントで決められない
- **ボリューム構造用のトラック（Track 1）の空きは数えない**。LVID の上書きにしか使えず、ファイルにもメタデータの追記にも使えないため
- **スレッド**: `TrackSpace`は`DeviceSession`が生きている間（コマンド列の中）にだけ呼ぶ。`SpaceAccount`と`FileEditor`が読む空きは`MetadataCommitter::free_blocks()`で、`MetadataCommitter`が`allocate_data()`と`commit()`のたびに`TrackSpace::free_blocks()`を`std::atomic`へ写す

## BlockSet（`block_set.hpp`）

**説明**: 1 つの partition の中のブロックの集合。重ならず、隣り合わない範囲で持つ。I/O をしない。

**責務**: 範囲を足す・除く。持っている範囲を列にして返す。

**インターフェース**:
```cpp
// partition の中のブロックの範囲
struct BlockRange {
  std::uint32_t first_block = 0;
  std::uint32_t block_count = 0;

  friend bool operator==(const BlockRange&, const BlockRange&) = default;
};

class BlockSet {
 public:
  void add(const BlockRange& range);
  void remove(const BlockRange& range);
  [[nodiscard]] std::vector<BlockRange> ranges() const;

 private:
  std::map<std::uint32_t, std::uint32_t> ends_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `add` | `public` | `range`: 足す範囲 | なし（`void`）。重なるか隣り合う範囲と 1 つにまとめる。0 ブロックの範囲は足さない | 失敗しない |
| `remove` | `public` | `range`: 除く範囲 | なし（`void`）。範囲の一部だけが重なれば、残りを残す（前後に残れば 2 つに分ける） | 失敗しない |
| `ranges` | `public` | なし | 範囲の列（ブロック番号の昇順） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `BlockRange::first_block` / `block_count` | `public` | 先頭の partition の中のブロック番号と、ブロック数 |
| `ends_` | `private` | 範囲の先頭のブロックから、終わりのブロック（含まない）への対応 |

**依存関係**: なし

**設計上の要点**:
- ブロックごとに持たない。大きなファイルを消すと、1 回の記録で空きに戻すブロックが 1,000 万を超えうるためである

## 空きに戻す候補（`reclaim_candidates.hpp`）

**説明**: 空きに戻す候補（functional-design-journal.md「空きに戻す候補」）を、足す・除く・調べるための部品。I/O をしない。1 つのクラスは小さく、互いに組み合わせて使うので、1 つのファイルに置く。

**責務**:
- `CandidateSet`: Physical Partition と Metadata Partition の候補を持つ
- `RecordedBitmap`: ディスクにある Space Bitmap のビット列を覚え、これから書くビット列との差を求める
- `ReferenceFilter`: 候補から、指されていると知らされたブロックを除く

**インターフェース**:
```cpp
// Physical Partition と Metadata Partition のブロックの範囲
struct BlockCandidates {
  std::vector<BlockRange> physical;
  std::vector<BlockRange> metadata;

  [[nodiscard]] bool empty() const noexcept;

  friend bool operator==(const BlockCandidates&, const BlockCandidates&) = default;
};

class CandidateSet {
 public:
  void add(const BlockCandidates& blocks);
  void remove(const BlockCandidates& blocks);
  [[nodiscard]] BlockCandidates blocks() const;

 private:
  BlockSet physical_;
  BlockSet metadata_;
};

// 書くビット列で変わるブロック
struct BitmapChange {
  std::vector<BlockRange> used;   // 空きから使用中になる
  std::vector<BlockRange> freed;  // 使用中から空きになる
};

class RecordedBitmap {
 public:
  explicit RecordedBitmap(const FreeSpaceMap& map);

  [[nodiscard]] BitmapChange compare(std::span<const std::byte> bitmap,
                                     const BlockRange& range) const;
  void assign(std::span<const std::byte> bitmap, const BlockRange& range);

 private:
  [[nodiscard]] bool is_free(std::uint32_t block) const noexcept;

  std::vector<std::byte> bitmap_;
  std::uint32_t block_count_;
};

class ReferenceFilter {
 public:
  ReferenceFilter(const BlockCandidates& candidates, PartitionRef physical, PartitionRef metadata);

  void mark(const LogicalBlockAddress& first, std::uint32_t block_count);
  [[nodiscard]] BlockCandidates unreferenced() const;

 private:
  CandidateSet candidates_;
  PartitionRef physical_;
  PartitionRef metadata_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `BlockCandidates::empty` | `public` | なし | どちらの列も空なら`true` | 失敗しない |
| `CandidateSet::add` / `remove` | `public` | `blocks`: 足す・除く範囲 | なし（`void`）。partition ごとに`BlockSet`へ渡す | 失敗しない |
| `CandidateSet::blocks` | `public` | なし | 持っている候補 | 失敗しない |
| `RecordedBitmap`（コンストラクタ） | `public` | `map`: マウントで読んだ空き領域 | - | - |
| `RecordedBitmap::compare` | `public` | `bitmap`: 書く Space Bitmap のビット列（1 が空き）。`range`: 書くブロックの範囲 | 範囲の中で、新しく使用中になる範囲と、空きになる範囲。覚えているブロックの数より後ろのブロック（Metadata File を伸ばした分）は、空きだったとみなす | 失敗しない |
| `RecordedBitmap::assign` | `public` | 同上 | なし（`void`）。範囲のビットを`bitmap`のものにする。範囲の終わりまでブロックの数を増やす。ディスクに書けた後に呼ぶ | 失敗しない |
| `RecordedBitmap::is_free` | `private` | `block`: ブロック番号 | 覚えているビットが 1 か、覚えているブロックの数より後ろなら`true` | 失敗しない |
| `ReferenceFilter`（コンストラクタ） | `public` | `candidates`: 調べる候補。`physical`/`metadata`: 2 つの partition の Partition Reference Number | - | - |
| `ReferenceFilter::mark` | `public` | `first`: 指されている範囲の先頭。`block_count`: ブロック数 | なし（`void`）。候補から除く。2 つの partition のどちらでもない位置は無視する | 失敗しない |
| `ReferenceFilter::unreferenced` | `public` | なし | 残っている候補 | 失敗しない |
| `is_bit_set` | `-`（匿名名前空間） | `bitmap`: ビット列。`block`: ブロック | そのブロックのビットが 1 なら`true` | 失敗しない |
| `append_block` | `-`（匿名名前空間） | `ranges`: 積み先。`block`: ブロック | なし（`void`）。最後の範囲に続けば伸ばし、続かなければ 1 ブロックの範囲を積む | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `BlockCandidates::physical` / `metadata` | `public` | Physical Partition と Metadata Partition のブロックの範囲 |
| `CandidateSet::physical_` / `metadata_` | `private` | 同上 |
| `BitmapChange::used` / `freed` | `public` | 上のコメントのとおり |
| `RecordedBitmap::bitmap_` / `block_count_` | `private` | ディスクにある Space Bitmap のビット列と、ブロックの数 |
| `ReferenceFilter::candidates_` / `physical_` / `metadata_` | `private` | 残っている候補と、2 つの partition の Partition Reference Number |

**依存関係**: `BlockSet` / `FreeSpaceMap`

**設計上の要点**:
- `RecordedBitmap`がディスクの Space Bitmap のコピーを RAM に持つのは、書く前にディスクから読むと、記録のたびに読み出しが増えるためである。大きさは 25 GB の BD-RE で約 1.5 MB である
- `ReferenceFilter`は、指されているブロックの全体ではなく、残っている候補だけを持つ。候補のほかのブロックを調べる必要が無いためである

## MetadataReads（`metadata_reads.hpp`）

**説明**: 記録の前に読むブロックを、位置の順に ECC ブロック単位でまとめて読み、使うまで RAM に持つ。1 つの`DeviceSession`の中だけで使う。

**責務**:
- 渡された位置を並べ、番号が続く ECC ブロックを、最大転送量まで 1 つの`READ(10)`で読む
- 渡されたブロックだけを持ち、使うときに渡して手放す
- 持っていないブロックは、ディスクから 1 ブロックだけ読む

**インターフェース**:
```cpp
class MetadataReads {
 public:
  explicit MetadataReads(DeviceSession& session) noexcept;

  // `lbas` を並べ、ECC ブロック単位でまとめて読んでおく。失敗を返さない
  void prepare(std::vector<Lba> lbas);
  // 1 ブロックを渡して手放す。持っていなければディスクから読む
  [[nodiscard]] Result<std::vector<std::byte>> take(Lba lba);

 private:
  void read_batch(std::span<const Lba> lbas);

  DeviceSession& session_;
  std::unordered_map<Lba, std::vector<std::byte>> held_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `MetadataReads()`（コンストラクタ） | `public` | `session`: 読むコマンド列 | - | - |
| `prepare` | `public` | `lbas`: 読むブロック（並び順の決まりは無い。空でもよい） | なし（`void`）。並べて重なりを除き、番号が続く ECC ブロックを最大転送量ごとに分けて`read_batch`に渡す | 失敗しない（読めなかった分は、`take()`が読む） |
| `take` | `public` | `lba`: 物理 LBA | そのブロックの中身。持っていればそれを渡して手放し、持っていなければ`read10()`で 1 ブロック読む | `read10()`の`Error` |
| `read_batch` | `private` | `lbas`: 1 つの`READ(10)`で読む範囲のブロック（昇順。空でない） | なし（`void`）。最初と最後のブロックを含む ECC ブロックまでを`read10()`で読み、`lbas`のブロックだけを`held_`に入れる。読めなければ何も入れない | 失敗しない |
| `ecc_block_of`（MetadataReads） | `-`（匿名名前空間） | `lba`: 物理 LBA | ECC ブロックの番号（物理 LBA ÷ 32） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `session_` | `private` | 読むコマンド列 |
| `held_` | `private` | 読んで、まだ渡していないブロック |

**依存関係**: `DeviceSession`

**設計上の要点**:
- **1 ブロックずつ、要る順に読まない**。メタデータの File Entry は、変えるファイルの順には並んでいない。1 つずつ読むと、そのたびに光ピックアップの移動か、ディスクの回転を待つ。
  実機の BD-RE では、120 個の ECC ブロックに散らばる 359 ブロックを、要る順に 1 つずつ読むと 14.3 秒、位置の順に ECC ブロックごとに読むと 2.0 秒だった。ドライブは ECC ブロック単位で読むので、全体を読んでも時間は変わらない
- **まとめて読めなくても、失敗にしない**。同じ ECC ブロックか続く ECC ブロックの、関係の無いブロックが読めないだけで、記録を失敗させないためである。要るブロックを読めないことは、`take()`が 1 ブロック読んで確かめる
- **書き込みをまたいで持たない**。持っている間にディスクが変わると、古い中身を渡すためである

## MetadataCommitter（`metadata_committer.hpp`）

**説明**: メタデータの変更とファイルデータを BD-R / BD-RE へ記録する。`TrackSpace` を渡して作ると追記型（BD-R）になり、BD-RE と違う部分は「設計上の要点」の「追記型」が定める。ファイルデータを空いている ECC ブロックへ書き（`write_data`）、
変わったディレクトリの新しい内容と作る File Entry を、空いている ECC ブロックか、使っている ECC ブロックの隙間へ書き、ディレクトリとファイルの File Entry を同じ位置で上書きして新しい内容へ切り替える（`commit`）。Metadata Partition と Physical Partition の
空き（`FreeSpace`）を持ち、マウントの後に Metadata Partition の位置を物理 LBA へ写すのは本クラスだけである。
記録の順序は [functional-design-disc-layout.md](functional-design-disc-layout.md)「記録が進んだときの扱い」→「BD-RE」「BD-R」が定める。

**責務**:
- ファイルデータのために Physical Partition の ECC ブロックを割り当てて書き、記録できたことを確かめる。記録しなかった割り当てを空きに戻す
- 書き直すディレクトリの File Entry / Extended File Entry を読み、内容（File Identifier Descriptor の列）を、変わったブロックだけを新しい位置へ書いて置き換える（一部の置き換え）。できないときは内容を作り直し、File Entry に収まらない内容は新しい位置を割り当てて書く
- 書き直すファイルの File Entry / Extended File Entry の Allocation Descriptor・情報長・Logical Blocks Recorded を書き直す。Allocation Descriptor が入らなければ Allocation Extent Descriptor に続ける
- Metadata Partition の空きが足りないか、離れていて多く置くときに、Metadata File を伸ばす（追記型は、割り当てた領域を足す）
- 追記型は、Bitmap を書かず、書き込み済みのブロックを空きに戻さない
- ディレクトリとファイルの File Entry を同じ位置で上書きして切り替え、Metadata Bitmap・Unallocated Space Bitmap を書き直し、各段階で記録できたことを確かめる
- LVID をマウントの最初の記録で Open にし、アンマウントで Close にする
- 書き込みに失敗したら、同じ位置に記録し直す。記録し直しも失敗したら、読み直して書けたかを確かめる。切り替えた後に、置き換えた古い内容のブロックを空きに戻す（PRD F-27・F-31）

**インターフェース**:
```cpp
// Extended Attributes Space の変更。値の無い側は今のまま
struct AttributeChange {
  std::optional<std::vector<std::byte>> embedded;  // File Entry の Extended Attributes 欄
  std::optional<std::vector<std::byte>> icb;       // Extended Attribute ICB の内容。空なら ICB を無くす
};

// ディレクトリの 1 エントリ
struct DirectoryRecord {
  std::string name;
  LogicalBlockAddress icb;
  std::uint32_t unique_id = 0;
  bool is_directory = false;
  bool is_hidden = false;
  std::optional<std::size_t> created;  // あれば icb の代わりに CommitRequest::created の添字の File Entry を指す
};

// File Entry に書く許可・所有者・グループ
struct OwnerAttributes {
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
};

// LVID に入れる値。Open では next_unique_id だけを使う
struct IntegrityValues {
  std::optional<std::uint64_t> next_unique_id;
  std::uint32_t file_count = 0;
  std::uint32_t directory_count = 0;
  std::uint32_t physical_free_blocks = 0;
  std::uint32_t metadata_free_blocks = 0;
  std::uint32_t metadata_blocks = 0;
};

// まとめ書きで書けなかった ECC ブロック
struct EccWriteFailure {
  Lba ecc_lba = 0;
  Error error;
};

struct DirectoryRewrite {
  LogicalBlockAddress icb;
  LogicalBlockAddress parent;
  std::uint32_t parent_unique_id = 0;
  std::vector<DirectoryRecord> entries;
  std::optional<OwnerAttributes> owner;
  std::optional<Timestamps> times;
  std::optional<std::size_t> created;         // あれば作るディレクトリ（icb を見ない）
  std::optional<std::size_t> parent_created;  // あれば parent の代わりに作る File Entry を指す
  std::optional<std::uint16_t> link_count;    // あれば File Link Count に書く
  bool switches_first = false;                // ほかより先に切り替える
  AttributeChange attributes{};               // Extended Attributes Space の変更
};

// 書き直すファイル 1 つ
struct FileRewrite {
  LogicalBlockAddress icb;
  std::vector<FileExtent> extents;      // 書いた後のエクステントの列
  std::uint64_t information_length = 0;
  std::vector<BlockRange> released;     // 切り替えた後に空きに戻すデータのブロック
  Timestamps times;                     // File Entry に書く日時（ノードの日時）
  std::optional<OwnerAttributes> owner; // File Entry に書く許可・所有者・グループ
  std::optional<std::size_t> created;   // あれば作るファイル（icb を見ない）
  std::optional<std::uint16_t> link_count;  // あれば File Link Count に書く
  AttributeChange attributes{};             // Extended Attributes Space の変更
};

// 作る File Entry 1 つ
struct CreatedEntry {
  FileKind kind = FileKind::kRegular;  // kRegular・kDirectory・kSymlink
  std::uint64_t unique_id = 0;
  OwnerAttributes owner;
  Timestamps times;                    // 生成日時を含む
  std::uint16_t link_count = 1;
  std::string symlink_target;          // kSymlink のリンク先
  AttributeChange attributes{};        // 作る File Entry の Extended Attributes Space
};

// エクステントの列を書き直さない File Entry 1 つ（embedded data のファイル・シンボリックリンク）
struct EntryRewrite {
  LogicalBlockAddress icb;
  OwnerAttributes owner;
  Timestamps times;
  std::uint16_t link_count = 1;
  AttributeChange attributes{};
};

// 木から除いたノード 1 つ
struct RemovedEntry {
  std::optional<LogicalBlockAddress> icb;  // File Entry の位置。無ければ File Entry を持たない
  bool is_directory = false;
  std::vector<BlockRange> released;        // 空きに戻すデータのブロック
};

struct CommitRequest {
  std::vector<DirectoryRewrite> directories;
  std::vector<FileRewrite> files;
  std::optional<std::uint64_t> next_unique_id;  // 無ければ LVID の今の値のまま
  std::uint32_t file_count = 0;
  std::uint32_t directory_count = 0;
  std::vector<BlockRange> unused_data;  // データに割り当てた ECC ブロックのうち、どのエクステントも占めないブロック
  std::vector<BlockRange> allocated_data;  // 前の記録の後に割り当てたデータのブロック
  std::vector<CreatedEntry> created;      // 作る File Entry
  std::vector<EntryRewrite> entries;      // エクステントの列を書き直さない File Entry
  std::vector<RemovedEntry> removed;      // 木から除いたノード
  std::vector<RemovedEntry> orphaned;     // どの名前も無く、File Entry をまだ残すノード
  bool fills_gaps = false;                // 使っている ECC ブロックの空いたブロックに入れてよいか
  std::uint32_t max_gap_writes = 0;       // 半分以上空いた ECC ブロックへの書き込みの数の上限
  std::uint64_t fresh_blocks = 0;         // 全体が空いた ECC ブロックに置くブロックの数の見込み
  std::uint64_t spare_ecc_blocks = 0;     // 空きを残したまま Metadata File を伸ばすのに使ってよい ECC ブロックの数
};

// Physical Partition の番号・ECC ブロックの先頭になる最小のブロック番号・ブロック数
struct DataArea {
  PartitionRef physical = 0;
  std::uint32_t first_ecc_block = 0;
  std::uint32_t block_count = 0;
};

// マウントのときに決まる、記録で書き直す構造の位置
struct CommitTargets {
  Lba integrity_lba = 0;
  Lba partition_start = 0;
  PartitionRef physical_reference = 0;
  PartitionRef metadata_reference = 0;
  std::uint32_t unallocated_space_bitmap_block = 0;
  std::uint32_t metadata_file_block = 0;
  std::uint32_t metadata_mirror_block = 0;
  std::uint32_t metadata_bitmap_file_block = 0;
  std::uint32_t data_start_block = 0;
  std::optional<std::uint32_t> file_set_block;  // Metadata Partition の中の File Set Descriptor の位置
};

[[nodiscard]] std::optional<CommitTargets> commit_targets_of(const VolumeLayout& layout,
                                                             std::uint32_t data_start_block);

// commit_targets_of() と同じだが、Metadata Bitmap File を持たない Metadata Partition（BD-R）も受け入れる。
// Metadata Bitmap File の位置は 0 になる
[[nodiscard]] std::optional<CommitTargets> write_once_targets_of(const VolumeLayout& layout,
                                                                 std::uint32_t data_start_block);

// BD-RE の 2 つの Space Bitmap を置いた位置の、先頭の LBA とブロック数
[[nodiscard]] std::vector<std::pair<Lba, std::uint32_t>> bitmap_areas_of(
    const CommitTargets& targets, const FreeSpace& free_space);

// ファイルデータの書き方
enum class DataWriteMode : std::uint8_t {
  kVerified,   // Streaming 0・VNR (Verify Not Required) 0。ドライブが書き込み後ベリファイと交替処理をする
  kStreaming,  // Streaming 1。ドライブが書き込み後ベリファイを省く (PRD F-36)
  kVnr,        // VNR 1。BD-R で、ドライブが書き込み後ベリファイを省く (PRD F-36)
};

class MetadataCommitter {
 public:
  MetadataCommitter(const CommitTargets& targets, FreeSpace free_space, Logger& logger,
                    DataWriteMode data_write_mode, std::int16_t utc_offset_minutes);
  // 追記型（BD-R）。tracks がメタデータの置き場所を割り当てる
  MetadataCommitter(const CommitTargets& targets, FreeSpace free_space, TrackSpace tracks,
                    Logger& logger, DataWriteMode data_write_mode, std::int16_t utc_offset_minutes);

  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(DeviceSession& session,
                                                               const CommitRequest& request);
  [[nodiscard]] Result<void> close_integrity(DeviceSession& session);

  [[nodiscard]] bool is_write_once() const noexcept;
  [[nodiscard]] std::optional<std::uint64_t> ecc_block_of(std::uint32_t metadata_block) const noexcept;
  [[nodiscard]] Result<std::vector<DataRun>> allocate_data(std::uint32_t ecc_blocks);
  [[nodiscard]] Result<std::vector<DataRun>> allocate_data(DeviceSession& session,
                                                           std::uint32_t ecc_blocks);
  [[nodiscard]] Result<void> write_data(DeviceSession& session, std::span<const DataRun> runs,
                                        std::span<const std::byte> image);
  [[nodiscard]] bool synchronize_data(DeviceSession& session);
  [[nodiscard]] Result<void> rewrite_data(DeviceSession& session, const DataRun& run,
                                          std::span<const std::byte> image);
  void abandon_data(DeviceSession& session);
  void avoid_data(std::span<const DataRun> runs) noexcept;
  [[nodiscard]] bool is_avoided(const DataRun& run) const noexcept;
  void discard_data(std::span<const DataRun> runs);
  [[nodiscard]] bool has_stopped() const noexcept;
  [[nodiscard]] bool failed_to_load() const noexcept;
  [[nodiscard]] DataArea data_area() const noexcept;

  [[nodiscard]] const FreeSpace& free_space() const noexcept;
  [[nodiscard]] std::uint64_t free_blocks() const noexcept;
  [[nodiscard]] PartitionRef physical_reference() const noexcept;
  void set_observer(OverwriteObserver* observer) noexcept;
  [[nodiscard]] Result<void> record_journal_key(DeviceSession& session, const JournalKey& key,
                                                const IntegrityValues& closing);
  void expect_close(const IntegrityValues& values) noexcept;
  void reclaim(const BlockCandidates& unreferenced);
  [[nodiscard]] Result<void> write_recovery(DeviceSession& session);
  [[nodiscard]] std::optional<std::uint64_t> recorded_blocks() const;
  [[nodiscard]] IntegrityValues closing_values(const CommitRequest& request) const;
  [[nodiscard]] Lba integrity_lba() const noexcept;
  [[nodiscard]] std::vector<std::pair<Lba, std::uint32_t>> bitmap_areas() const;
  // ディレクトリの内容を、変わったブロックだけでなく全体で書き直すか（空きが少ない BD-RE）
  [[nodiscard]] bool rewrites_whole_lists() const noexcept;
  // 新しいメタデータの置き場所を選ぶのに使う空き。`fills_gaps`が偽なら、全体が空いたものだけ
  [[nodiscard]] PlacementSpace placement_space(bool fills_gaps,
                                               std::uint64_t spare_ecc_blocks) const;
  // Metadata File を伸ばすとき、伸ばす分のほかに要る ECC ブロックの数。伸ばせなければ値が無い
  [[nodiscard]] std::optional<std::uint64_t> extension_overhead() const;
  [[nodiscard]] bool fills_gaps() const;
  [[nodiscard]] std::uint64_t filled_ecc_blocks() const noexcept;

 private:
  // File Entry の外に置いた今の内容
  struct OldContent {
    std::vector<std::byte> bytes;       // 情報長までの内容
    std::vector<std::uint32_t> blocks;  // 内容のブロックごとの Metadata Partition のブロック番号
  };

  // 一部の置き換えで書く内容
  struct PartialContent {
    std::vector<std::byte> bytes;                    // 新しい内容
    std::vector<std::optional<std::uint32_t>> kept;  // ブロックごと。値があれば今の位置のまま指す
    std::vector<std::size_t> resealed;               // 置き換えるブロックで始まる FID の位置
    std::vector<std::uint32_t> replaced;             // 置き換える今のブロックの位置（空きに戻す）
  };

  // 置き換えるブロックの連続 1 つの置き場所
  struct MovedPiece {
    std::uint32_t first_content_block = 0;
    std::uint32_t blocks = 0;
    std::size_t run = 0;
    std::uint32_t first_block = 0;
  };

  // 書き直すディレクトリ 1 つ
  struct Source {
    LogicalBlockAddress from;
    Lba lba = 0;
    std::vector<std::byte> block;
    std::vector<std::vector<std::byte>> identifiers;
    std::uint32_t content_bytes = 0;
    std::optional<OwnerAttributes> owner;
    std::optional<Timestamps> times;
    std::optional<std::uint16_t> link_count;
    std::optional<std::size_t> created;
    bool switches_first = false;
    std::vector<std::uint32_t> extension_blocks;
    std::vector<PhysicalExtent> chained_extents;
    std::vector<PhysicalExtent> attribute_blocks;
    std::optional<OldContent> old_content;
    std::optional<PartialContent> partial;
  };

  // エクステントの列を書き直さない File Entry 1 つ
  struct EntrySource {
    Lba lba = 0;
    std::vector<std::byte> block;
    std::vector<PhysicalExtent> attribute_blocks;
  };

  // 木から除いたノード 1 つの、空きに戻す Metadata Partition のブロック
  struct RemovedSource {
    std::vector<PhysicalExtent> blocks;
  };

  // 連続して割り当てた ECC ブロックと、そこへ書く内容。is_shared なら、使っている ECC ブロック 1 つ
  struct Run {
    std::uint32_t first_block = 0;
    Lba first_lba = 0;
    std::vector<std::byte> data;
    bool is_shared = false;
    std::uint32_t taken_mask = 0;  // 取ったブロック（is_shared だけ）
  };

  // allocate_in_track() の割り当て先の使い道
  enum class AreaUse { kMetadataFile, kDescriptor };

  // 割り当てた ECC ブロックの連続
  struct Allocated {
    std::uint32_t first_block = 0;
    Lba first_lba = 0;
    std::uint32_t ecc_blocks = 0;
  };

  // 割り当てを 1 段試した結果。割り当てた連続か、Metadata File に足す範囲
  struct AllocationStep {
    std::optional<Allocated> allocated;
    std::vector<BlockRange> added;
  };

  // Extended Attribute ICB の内容の断片 1 つの置き場所
  struct PlacedPiece {
    std::uint32_t first_block = 0;
    std::size_t run = 0;
    std::size_t bytes = 0;
  };

  // take() が置いた先頭のブロックとブロック数と run の番号
  struct Taken {
    std::uint32_t first_block = 0;
    std::uint32_t blocks = 0;
    std::size_t run = 0;
  };

  // File Entry に収まらないディレクトリの内容 1 つの置き場所
  struct ContentPlacement {
    std::vector<FileExtent> extents;
    std::vector<std::size_t> runs;
    std::size_t in_entry = 0;
    std::optional<std::uint32_t> first_aed;
    std::vector<MovedPiece> moved;
  };

  // Allocation Extent Descriptor の連鎖
  struct ExtensionChain {
    std::vector<std::uint32_t> blocks;
    std::vector<std::byte> descriptors;
    std::vector<std::size_t> item_counts;
  };

  // 辿っている Allocation Extent Descriptor の連鎖。next は次に読む位置
  struct ChainWalk {
    std::size_t entry_size = 0;
    std::optional<LogicalBlockAddress> next;
    ExtensionChain chain;
  };

  // load() が読む File Entry の、要求の中での種類
  enum class NodeKind : std::uint8_t { kDirectory, kFile, kEntry, kRemoved, kOrphaned };

  // load() が読んでいる File Entry 1 つ
  struct NodeRead {
    NodeKind kind = NodeKind::kDirectory;
    std::size_t index = 0;           // 要求の中の番号
    LogicalBlockAddress icb;
    Lba lba = 0;
    bool frees_attributes = false;   // 今の Extended Attribute ICB を空きに戻すか
    std::vector<std::byte> block;
    std::vector<PhysicalExtent> attribute_blocks;
    ChainWalk walk;
    std::optional<OldContent> old_content;
  };

  // Metadata File の Allocation Extent Descriptor 1 つの書き込み
  struct AedWrite {
    std::uint32_t block = 0;
    bool is_new = false;
    std::vector<std::byte> data;
  };

  // Metadata File を伸ばすときに書く内容
  struct ExtensionPlan {
    std::vector<BlockRange> added;
    std::vector<std::byte> metadata_entry;
    std::vector<AedWrite> aeds;
    std::vector<BlockRange> allocated;
    std::optional<BlockRange> bitmap_region;
  };

  struct Placement {
    std::vector<Run> runs;
    std::vector<ContentPlacement> contents;
    std::vector<std::vector<std::byte>> entries;
    std::vector<std::vector<std::byte>> file_entries;
    std::vector<PhysicalExtent> unused;
    std::uint32_t cursor = 0;
    std::uint32_t run_end = 0;
    std::size_t current_run = 0;
    BlockPlacer placer;
    std::vector<EccBatch> order;                  // 書き換える ECC ブロックを書く順番
    std::set<std::uint64_t> first;                // そのうち先に書くもの
    std::map<std::uint64_t, std::size_t> shared;  // 使っている ECC ブロックの番号と run の番号
    std::vector<std::uint64_t> owners;  // 次に置くものを指す File Entry がある ECC ブロック
    std::vector<std::vector<std::uint64_t>> created_owners;
    std::vector<std::size_t> created_runs;
    std::vector<std::vector<std::byte>> created_entries;
    std::vector<PhysicalExtent> released_attributes;
    std::vector<BlockRange> added;            // Metadata File に足した、まだ記録していない範囲
    std::optional<FreeSpaceMap> unextended;   // 足す前の Metadata Partition の空き
    std::vector<BlockRange> preferred;        // 先に使う、Metadata Partition のブロックの範囲
  };

  // その場で上書きする 1 ブロック
  struct BlockPatch {
    Lba lba = 0;
    std::span<const std::byte> data;
  };

  // 切り替える File Entry 1 つの、書き換えた後の 1 ブロック
  struct SwitchedEntry {
    Lba lba = 0;
    std::vector<std::byte> block;
  };

  // 同じ ECC ブロックにある、切り替える File Entry と、そのブロック番号
  struct SwitchGroup {
    std::vector<SwitchedEntry> entries;
    std::vector<std::uint32_t> entry_blocks;
  };
  using SwitchGroups = std::map<Lba, SwitchGroup>;
  // ECC ブロックごとの、切り替えた後の中身
  using SwitchImages = std::map<Lba, std::vector<std::byte>>;

  // 全体が空いた ECC ブロックの、LBA が続く範囲に書く中身
  struct FreshExtent {
    Lba lba = 0;
    std::vector<std::byte> bytes;
  };

  // Space Bitmap 1 つの、書く内容。blocks は、Space Bitmap Descriptor のうち書くブロック
  struct BitmapUpdate {
    Lba lba = 0;
    std::vector<std::byte> descriptor;
    std::set<std::size_t> blocks;
    std::uint32_t block_count = 0;
  };
  // Space Bitmap がある ECC ブロックの中身
  using BitmapImages = std::map<Lba, std::vector<std::byte>>;

  // 書き直すファイル 1 つ
  struct FileSource {
    LogicalBlockAddress from;
    Lba lba = 0;
    std::vector<std::byte> block;
    std::vector<std::uint32_t> extension_blocks;
    std::vector<PhysicalExtent> attribute_blocks;
    std::optional<std::size_t> created;
  };

  // 読み込んだもの（手順 1）
  struct Loaded {
    std::vector<Source> directories;
    std::vector<FileSource> files;
    std::vector<EntrySource> entries;
    std::vector<RemovedSource> removed;
    std::vector<RemovedSource> orphaned;
  };

  [[nodiscard]] Result<Loaded> load(DeviceSession& session, const CommitRequest& request) const;
  [[nodiscard]] std::vector<NodeRead> nodes_to_read(const CommitRequest& request) const;
  static void add_removed(std::vector<NodeRead>& nodes, NodeKind kind,
                          std::span<const RemovedEntry> removed);
  [[nodiscard]] static NodeRead node_at(NodeKind kind, std::size_t index,
                                        const LogicalBlockAddress& icb, bool frees_attributes);
  [[nodiscard]] Result<void> load_window(DeviceSession& session, std::span<NodeRead> nodes,
                                         const CommitRequest& request, Loaded& loaded) const;
  [[nodiscard]] static Result<void> read_entries(MetadataReads& reads, std::span<NodeRead> nodes);
  [[nodiscard]] Result<void> read_attribute_icbs(MetadataReads& reads,
                                                 std::span<NodeRead> nodes) const;
  [[nodiscard]] Result<void> read_chains(MetadataReads& reads, std::span<NodeRead> nodes) const;
  void read_contents(MetadataReads& reads, std::span<NodeRead> nodes) const;
  [[nodiscard]] Result<void> store_node(NodeRead& node, const CommitRequest& request,
                                        Loaded& loaded) const;
  [[nodiscard]] RemovedSource removed_source_of(const NodeRead& node, bool is_directory) const;
  [[nodiscard]] static ChainWalk begin_chain(std::span<const std::byte> block,
                                             PartitionRef partition);
  [[nodiscard]] Result<void> advance_chain(MetadataReads& reads, ChainWalk& walk,
                                           PartitionRef partition) const;
  [[nodiscard]] Result<ExtensionChain> extension_chain(MetadataReads& reads,
                                                       std::span<const std::byte> block,
                                                       PartitionRef partition) const;
  [[nodiscard]] std::vector<PhysicalExtent> content_extents(std::span<const std::byte> descriptors,
                                                            std::size_t entry_size,
                                                            PartitionRef default_reference) const;
  [[nodiscard]] Result<Lba> extension_lba(const LogicalBlockAddress& address,
                                          PartitionRef partition) const;
  [[nodiscard]] Result<std::vector<std::byte>> read_extension(
      MetadataReads& reads, const LogicalBlockAddress& address, PartitionRef partition,
      std::span<const std::uint32_t> walked) const;
  [[nodiscard]] Result<std::vector<std::byte>> make_file_entry(DeviceSession& session,
                                                               std::vector<std::byte> block,
                                                               const FileRewrite& file,
                                                               Placement& placement);
  [[nodiscard]] Result<std::uint32_t> write_extensions(DeviceSession& session, Placement& placement,
                                                       std::span<const FileExtent> extents);
  [[nodiscard]] std::optional<std::vector<LogicalBlockAddress>> content_locations(
      const NodeRead& node) const;
  [[nodiscard]] std::optional<OldContent> read_old_content(
      MetadataReads& reads, std::span<const LogicalBlockAddress> locations,
      std::uint64_t information_length) const;
  [[nodiscard]] static std::optional<PartialContent> plan_partial(
      const OldContent& old, std::span<const std::vector<std::byte>> identifiers);
  void plan_source(Source& source) const;

  [[nodiscard]] static Result<std::vector<std::byte>> read_verified(MetadataReads& reads, Lba lba,
                                                                    std::uint32_t tag_location);
  [[nodiscard]] static Result<std::vector<std::byte>> read_entry(MetadataReads& reads, Lba lba,
                                                                 std::uint32_t tag_location);
  [[nodiscard]] Result<Lba> lba_of(const LogicalBlockAddress& address) const;

  [[nodiscard]] Result<Allocated> allocate_ecc_blocks(DeviceSession& session, Placement& placement,
                                                      std::uint32_t ecc_blocks);
  void grow_metadata(Placement& placement, std::span<const BlockRange> added);
  void withdraw(Placement& placement);
  [[nodiscard]] std::optional<Allocated> allocate_whole(std::uint32_t ecc_blocks,
                                                        bool includes_avoided);
  [[nodiscard]] std::optional<Allocated> allocate_up_to(std::uint32_t ecc_blocks,
                                                        bool includes_avoided);
  [[nodiscard]] AllocationStep allocate_step(std::uint32_t ecc_blocks, bool includes_avoided);
  [[nodiscard]] std::optional<Allocated> allocate_in(const AllocationWindow& window,
                                                     std::uint32_t ecc_blocks);
  [[nodiscard]] std::optional<Allocated> allocate_preferred(const Placement& placement,
                                                            std::uint32_t ecc_blocks);
  [[nodiscard]] std::uint64_t extendable_ecc_blocks(std::uint64_t spare_ecc_blocks) const;
  [[nodiscard]] std::optional<std::uint32_t> allocate_adjacent(FreeSpaceMap& physical,
                                                               std::uint32_t ecc_blocks,
                                                               bool includes_avoided) const;
  void add_whole_ranges(PlacementSpace& space, std::span<const PartialEccBlock> blocks) const;
  void prefer_ranges(Placement& placement, const CommitRequest& request,
                     const PlacementSpace& space);
  void avoid_fresh(const Placement& placement) noexcept;
  [[nodiscard]] Result<Allocated> allocate_in_track(DeviceSession& session, TrackSpace& tracks,
                                                    std::uint32_t ecc_blocks, AreaUse use);
  [[nodiscard]] Result<void> place(DeviceSession& session, Placement& placement,
                                   std::span<const Source> sources);
  [[nodiscard]] Result<Taken> take(DeviceSession& session, Placement& placement,
                                   std::uint32_t blocks);
  [[nodiscard]] bool holds_file_set(const PartialEccBlock& block) const noexcept;
  void prepare_placer(DeviceSession& session, Placement& placement, const Loaded& loaded,
                      const CommitRequest& request);
  static void add_owners(Placement& placement, const Loaded& loaded, const CommitRequest& request);
  static void add_created_owners(Placement& placement, const CommitRequest& request,
                                 std::span<const std::optional<std::size_t>> created_directories,
                                 std::size_t created, std::uint64_t owner);
  [[nodiscard]] std::optional<Taken> take_shared(DeviceSession& session, Placement& placement,
                                                 std::uint32_t blocks);
  [[nodiscard]] std::optional<std::size_t> open_shared(DeviceSession& session, Placement& placement,
                                                       const PlacedSpot& spot);
  [[nodiscard]] Result<ContentPlacement> place_content(DeviceSession& session, Placement& placement,
                                                       std::uint32_t content_bytes);
  [[nodiscard]] Result<ContentPlacement> place_partial(DeviceSession& session, Placement& placement,
                                                       const PartialContent& partial);
  [[nodiscard]] std::vector<FileExtent> extents_of(std::span<const std::uint32_t> locations,
                                                   std::uint32_t content_bytes) const;
  [[nodiscard]] FileExtent content_extent(std::uint32_t file_offset, std::uint32_t length,
                                          std::uint32_t block) const noexcept;
  [[nodiscard]] static std::span<std::byte> slot(Placement& placement, std::size_t run_index,
                                                 std::uint32_t block, std::size_t bytes) noexcept;
  void fill(Placement& placement, std::span<const Source> sources) const;
  static void fill_partial(Placement& placement, const PartialContent& partial,
                           const ContentPlacement& content);
  [[nodiscard]] std::vector<std::byte> make_entry(const Source& source, std::uint32_t entry_block,
                                                  const ContentPlacement& content) const;
  static void write_identifiers(const Source& source, std::uint32_t entry_block,
                                const ContentPlacement& content, std::span<std::byte> out);
  [[nodiscard]] static std::uint32_t block_of(const ContentPlacement& content,
                                              std::size_t offset) noexcept;
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> place_created(
      DeviceSession& session, Placement& placement, const CommitRequest& request);
  [[nodiscard]] Result<std::vector<PhysicalExtent>> load_attribute_icb(
      MetadataReads& reads, const LogicalBlockAddress& address) const;
  [[nodiscard]] Result<void> place_attribute_icb(DeviceSession& session, Placement& placement,
                                                 std::vector<std::byte>& block,
                                                 std::span<const PhysicalExtent> previous,
                                                 std::span<const std::byte> content);
  [[nodiscard]] Result<void> prepare_templates(const CommitRequest& request,
                                               std::span<const LogicalBlockAddress> locations,
                                               Placement& placement) const;
  [[nodiscard]] static Result<void> prepare_files(const CommitRequest& request,
                                                  std::span<const LogicalBlockAddress> locations,
                                                  const Placement& placement, Loaded& loaded);
  [[nodiscard]] Result<void> place_created_icbs(DeviceSession& session, Placement& placement,
                                                const CommitRequest& request);
  [[nodiscard]] Result<std::vector<PlacedPiece>> take_pieces(DeviceSession& session,
                                                          Placement& placement, std::size_t bytes);
  [[nodiscard]] Result<void> place_changed_icb(DeviceSession& session, Placement& placement,
                                               std::vector<std::byte>& block,
                                               std::span<const PhysicalExtent> previous,
                                               const AttributeChange& change,
                                               std::vector<std::uint64_t> owners);
  [[nodiscard]] static std::vector<std::uint64_t> owners_of(
      const Placement& placement, const std::optional<std::size_t>& created, Lba lba);
  [[nodiscard]] Result<void> place_attribute_icbs(DeviceSession& session, Placement& placement,
                                                  Loaded& loaded, const CommitRequest& request);
  [[nodiscard]] Result<void> prepare_created(const CommitRequest& request,
                                             std::span<const LogicalBlockAddress> locations,
                                             Placement& placement, Loaded& loaded) const;
  [[nodiscard]] Result<Placement> place_all(DeviceSession& session, Loaded& loaded,
                                            const CommitRequest& request,
                                            std::vector<LogicalBlockAddress>& locations);
  [[nodiscard]] Result<void> place_in(DeviceSession& session, Placement& placement, Loaded& loaded,
                                      const CommitRequest& request,
                                      std::vector<LogicalBlockAddress>& locations);
  [[nodiscard]] Result<void> place_files(DeviceSession& session, Placement& placement,
                                         Loaded& loaded, const CommitRequest& request);
  [[nodiscard]] Result<void> write_runs(DeviceSession& session, const Placement& placement);
  [[nodiscard]] static std::vector<FreshExtent> fresh_extents(const Placement& placement);
  [[nodiscard]] static Result<void> write_fresh(DeviceSession& session, const Placement& placement);
  [[nodiscard]] static Result<void> stream_extent(DeviceSession& session,
                                                  const FreshExtent& extent);
  [[nodiscard]] static std::vector<std::uint32_t> taken_blocks(const Run& run);
  void discard(const Placement& placement);

  [[nodiscard]] SwitchGroups switch_groups_of(Loaded& loaded, Placement& placement,
                                              std::span<const EntryRewrite> rewrites) const;
  [[nodiscard]] Result<SwitchImages> load_overwrites(DeviceSession& session, Placement& placement,
                                                     SwitchGroups& groups);
  [[nodiscard]] static std::vector<std::uint32_t> blocks_in(const Placement& placement,
                                                            const SwitchGroups& groups,
                                                            Lba ecc_lba);
  [[nodiscard]] Result<void> write_overwrites(DeviceSession& session, const Placement& placement,
                                              const SwitchGroups& groups,
                                              const SwitchImages& images);
  [[nodiscard]] static Result<void> read_patched(DeviceSession& session, Lba ecc_lba,
                                                 std::span<const BlockPatch> patches,
                                                 std::span<std::byte> image);
  [[nodiscard]] Result<SwitchImages> patch_groups(DeviceSession& session, SwitchGroups& groups);
  [[nodiscard]] Result<void> open_integrity(DeviceSession& session, const CommitRequest& request);
  [[nodiscard]] Result<void> write_in_place(DeviceSession& session, Lba lba,
                                            std::span<const std::byte> data) const;
  [[nodiscard]] Result<void> write_ecc_block(DeviceSession& session, Lba ecc_lba,
                                             std::span<const BlockPatch> patches) const;
  [[nodiscard]] static Result<void> record_ecc_block(DeviceSession& session, Lba ecc_lba,
                                                     std::span<const std::byte> image);
  [[nodiscard]] static Result<void> write_recovered_blocks(DeviceSession& session);
  [[nodiscard]] static std::optional<EccWriteFailure> record_ecc_blocks(
      DeviceSession& session, Lba first_lba, std::span<const std::byte> image);
  void stop(Lba ecc_lba, std::span<const std::uint32_t> entry_blocks, const Error& error);
  void notify_overwrite(std::span<const EccImage> images) const;
  void notify_switch(const SwitchImages& images) const;
  void notify_commit();

  [[nodiscard]] Result<void> record_key_in(DeviceSession& session, std::uint32_t entry_block,
                                           const JournalKey& key);
  [[nodiscard]] Result<void> extend_metadata_file(DeviceSession& session, Placement& placement);
  [[nodiscard]] std::vector<BlockRange> allocate_extension(std::uint32_t ecc_blocks,
                                                           bool includes_avoided);
  [[nodiscard]] std::vector<BlockRange> gather_extension(bool includes_avoided);
  [[nodiscard]] AllocationWindow data_window() const noexcept;
  [[nodiscard]] AllocationWindow front_window() const noexcept;
  [[nodiscard]] Result<ExtensionPlan> plan_extension(DeviceSession& session,
                                                     std::span<const BlockRange> added,
                                                     const FreeSpaceMap& grown);
  [[nodiscard]] Result<void> plan_descriptors(DeviceSession& session, ExtensionPlan& plan,
                                              std::vector<std::byte> entry,
                                              std::vector<std::vector<std::byte>> descriptors,
                                              std::span<const std::uint32_t> chain,
                                              std::vector<std::size_t> counts,
                                              std::uint32_t added_blocks);
  [[nodiscard]] Result<Allocated> allocate_aed(DeviceSession& session, ExtensionPlan& plan);
  [[nodiscard]] std::optional<std::uint32_t> allocate_descriptor_area(ExtensionPlan& plan,
                                                                      std::uint32_t ecc_blocks);
  void release_plan(const ExtensionPlan& plan);
  [[nodiscard]] Result<void> record_extension(DeviceSession& session, const ExtensionPlan& plan,
                                              const FreeSpaceMap& grown);
  [[nodiscard]] Result<void> record_bitmap(DeviceSession& session, const ExtensionPlan& plan,
                                           const FreeSpaceMap& grown);
  [[nodiscard]] Result<void> record_moved_bitmap(DeviceSession& session, const BlockRange& region,
                                                 const FreeSpaceMap& grown);
  [[nodiscard]] Result<void> record_aeds(DeviceSession& session, const ExtensionPlan& plan) const;
  [[nodiscard]] Result<void> write_entry_copy(DeviceSession& session,
                                              std::span<const std::byte> source,
                                              MetadataEntry target) const;
  [[nodiscard]] Result<void> rebuild_metadata_copy(DeviceSession& session);
  [[nodiscard]] Result<void> write_unallocated_bits(DeviceSession& session,
                                                    std::span<const BlockRange> ranges);
  [[nodiscard]] Result<TrackRun> allocate_data_run(DeviceSession& session, TrackSpace& tracks,
                                                   std::uint32_t ecc_blocks);
  [[nodiscard]] Result<void> refresh_stale_tracks(DeviceSession& session, TrackSpace& tracks);
  [[nodiscard]] Result<void> refresh_before_data(DeviceSession& session, TrackSpace& tracks);
  [[nodiscard]] Result<void> confirm_data(DeviceSession& session);
  [[nodiscard]] Result<void> confirm_nwa(DeviceSession& session, TrackSpace& tracks, TrackRole role);
  [[nodiscard]] Result<void> record_data_run(DeviceSession& session, const DataRun& run,
                                             std::span<const std::byte> image);
  [[nodiscard]] Result<void> write_data_chunk(DeviceSession& session, Lba lba,
                                              std::span<const std::byte> chunk) const;
  [[nodiscard]] Result<void> write_metadata_bitmap(DeviceSession& session,
                                                   const FreeSpaceMap& map);
  [[nodiscard]] BitmapUpdate metadata_bitmap_update(const FreeSpaceMap& map) const;
  [[nodiscard]] BitmapUpdate physical_bitmap_update(std::span<const BlockRange> ranges) const;
  [[nodiscard]] Result<void> load_bitmap(DeviceSession& session, BitmapImages& images,
                                         const BitmapUpdate& update) const;
  [[nodiscard]] Result<void> load_bitmaps(DeviceSession& session, BitmapImages& images,
                                          std::span<const BlockRange> physical) const;
  [[nodiscard]] Result<void> write_bitmaps(DeviceSession& session, BitmapImages& images,
                                           std::span<const BlockRange> physical);
  [[nodiscard]] Result<void> write_updates(DeviceSession& session, BitmapImages& images,
                                           const BitmapUpdate& metadata,
                                           const BitmapUpdate& unallocated);
  [[nodiscard]] static BitmapChange change_of(const RecordedBitmap& recorded,
                                              const BitmapUpdate& update);
  static void assign_bitmap(RecordedBitmap& recorded, const BitmapUpdate& update);
  [[nodiscard]] static std::set<Lba> patch_bitmap(BitmapImages& images, const BitmapUpdate& update);
  [[nodiscard]] Result<void> write_placed(DeviceSession& session, const Placement& placement,
                                          BitmapImages& bitmaps, const CommitRequest& request,
                                          const BlockCandidates& released);
  [[nodiscard]] Result<void> patch_bitmap_file_entry(
      DeviceSession& session, std::uint64_t descriptor_bytes,
      std::optional<std::uint32_t> first_block) const;
  [[nodiscard]] Result<void> write_integrity(DeviceSession& session, std::uint32_t integrity_type,
                                             const IntegrityValues& values) const;
  [[nodiscard]] BlockCandidates released_by(const Loaded& loaded, const Placement& placement,
                                            const CommitRequest& request) const;
  void add_released_content(BlockCandidates& released, const Source& source) const;
  void release(const BlockCandidates& released);
  [[nodiscard]] static BlockCandidates orphaned_blocks(const Loaded& loaded,
                                                       const CommitRequest& request);
  void add_candidates(const BlockCandidates& added);
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit_write_once(
      DeviceSession& session, TrackSpace& tracks, const CommitRequest& request);
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> record_write_once(
      DeviceSession& session, TrackSpace& tracks, const CommitRequest& request);
  [[nodiscard]] Result<void> overwrite_before_appending(DeviceSession& session, TrackSpace& tracks,
                                                        const CommitRequest& request);
  [[nodiscard]] Result<void> extend_with_pending(DeviceSession& session);

  CommitTargets targets_;
  FreeSpace free_space_;
  Logger& logger_;
  std::optional<TrackSpace> tracks_;
  std::vector<FreeSpaceSpan> pending_;
  bool is_track_stale_ = false;
  bool has_unconfirmed_data_ = false;
  bool has_lost_data_ = false;
  std::atomic<std::uint64_t> free_blocks_{0};
  std::atomic<bool> is_stopped_{false};
  bool failed_to_load_ = false;
  bool is_integrity_open_ = false;
  std::optional<IntegrityValues> closing_;
  OverwriteObserver* observer_ = nullptr;
  CandidateSet candidates_;
  BlockCandidates unwritten_release_;
  RecordedBitmap recorded_physical_;
  RecordedBitmap recorded_metadata_;
  std::set<std::uint32_t> unreadable_gaps_;
  std::uint64_t filled_ecc_blocks_ = 0;
  DataWriteMode data_write_mode_;
  std::int16_t utc_offset_minutes_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `commit_targets_of` | `public`（非メンバ） | `layout`: 受け入れたボリューム。`data_start_block`: データの範囲の先頭（`data_start_block_of()`） | LVID の位置、Metadata Bitmap File を持つ Metadata Partition と、その Metadata File の ICB が指す Physical Partition から求めた`CommitTargets` | LVID・Metadata Bitmap File を持つ Metadata Partition・その Physical Partition のどれかが無ければ`std::nullopt` |
| `write_once_targets_of` | `public`（非メンバ） | `commit_targets_of`と同じ | `commit_targets_of`と同じ。ただし Metadata Bitmap File の ICB が無い Metadata Partition も選び、`metadata_bitmap_file_block`は 0 | LVID・Metadata Partition（`metadata_payload`を持つもの）・その Physical Partition のどれかが無ければ`std::nullopt` |
| `bitmap_areas_of` | `public`（非メンバ） | `targets`: 書き直す構造の位置。`free_space`: 空き領域 | BD-RE の Unallocated Space Bitmap（Space Bitmap Descriptor の大きさのブロック数）と Metadata Bitmap を置いた位置の、先頭の LBA とブロック数。残っていたジャーナルに続けずにジャーナルを始めるときに、見張る ECC ブロックを決めるのにも使う | 失敗しない |
| `MetadataCommitter()`（コンストラクタ） | `public` | `targets`: 書き直す構造の位置。`free_space`: マウントで読んだ空き領域。`logger`: WARNING・ERROR の出し先。`data_write_mode`: ファイルデータの書き方。`utc_offset_minutes`: 記録する日時の TimeZone（マウントのときの標準時の差） | - | - |
| `MetadataCommitter()`（コンストラクタ。追記型） | `public` | `targets`・`logger`・`data_write_mode`・`utc_offset_minutes`: BD-RE と同じ。`free_space`: `write_once_free_space_of()`で作った空き領域。`tracks`: `TrackSpace`（メタデータの位置を含むトラックを基準に読み込んだもの） | -（`tracks_`を持ち、`free_blocks_`を`tracks.free_blocks()`にする） | - |
| `commit` | `public` | `session`: 記録 1 回のコマンド列。`request`: 書き直すディレクトリとファイル、作る・除く File Entry（並び順の決まりは無い。空でもよい） | 作った File Entry の位置（`request.created`の順）。最初に`write_recovery()`を呼ぶ。手順は「設計上の要点」の記録の手順 | 記録を止めた後（`is_stopped_`。`kReadOnly`。ディスクに触れない）。各手順の`Error`。切り替えた後（手順 10）の失敗は、WARNING を出して成功を返す |
| `close_integrity` | `public` | `session`: LVID を書くコマンド列 | なし（`Result<void>`）。`closing_`に値があれば、その値で LVID を Close で書き、`is_integrity_open_`と`closing_`を下ろす。無ければ何も書かない | `write_integrity`の`Error` |
| `ecc_block_of` | `public` | `metadata_block`: Metadata Partition の論理ブロック番号 | そのブロックがある ECC ブロックの番号（物理 LBA ÷ 32）。写せなければ`std::nullopt` | 失敗しない |
| `ecc_start_of` | `-`（匿名名前空間） | `lba`: 物理 LBA | `lba`を含む ECC ブロックの先頭の LBA | 失敗しない |
| `allocate_data` | `public` | `ecc_blocks`: 要る ECC ブロックの数 | 割り当てた`DataRun`の列（合わせて`ecc_blocks`個）。Physical Partition の`FreeSpaceMap::allocate()`で、データの範囲（`data_start_block`から partition の終わりまで、`kForward`）に連続して取る。取れなければ`FreeSpaceMap::allocate_scattered()`で、データの範囲から取り、足りなければメタデータの範囲の後ろ側から（`kBackward`）取る。どちらも、印のある場所（`avoid_data()`）を除く。まだ足りなければ、足りない分だけを、印のある場所も含めて同じ順に取る。続く ECC ブロックは 1 つの run になる。I/O をしない | 記録を止めた後（`kReadOnly`）。足りない（`kNoSpace`。それまでの割り当ては空きに戻す）。追記型に`DeviceSession`なしで呼んだ（`kNotSupported`） |
| `allocate_data`（`DeviceSession`あり） | `public` | `session`: 割り当て用のコマンド列。`ecc_blocks`: 要る ECC ブロックの数 | 追記型は`TrackSpace::allocate(kData)`で取った`DataRun`の列（手順は「設計上の要点」の追記型）。BD-RE は`allocate_data(ecc_blocks)`と同じ | 追記型は、記録を止めた後（`kReadOnly`）、足りない（`kNoSpace`）、`refresh_before_data()`・`allocate_data_run()`の`Error` |
| `is_write_once` | `public` | なし | 追記型（`TrackSpace`を持つ）か | 失敗しない |
| `write_data` | `public` | `session`: データを書くコマンド列。`runs`: `allocate_data()`の割り当て。`image`: 書く内容（ECC ブロックの倍数。`runs`の順に詰める） | なし（`Result<void>`）。書く範囲を復旧した中身の表から除いてから（`RecoveredBlocks::forget()`）、run ごとに`record_data_run`で書く。`has_lost_data_`が真なら、表から除くだけで書かない（`Flusher`が後ですべて書き直す）。`SYNCHRONIZE CACHE`は出さない（データをすべて書いた後に`Flusher`が出す。functional-design-fs.md「Flusher」） | 記録を止めた後（`kReadOnly`。ディスクに触れない）。`record_ecc_block`の`Error` |
| `write_data_chunk` | `private` | `session`: 同上。`lba`/`chunk`: 書く位置と内容 | なし（`Result<void>`）。`data_write_mode_`が`kStreaming`なら`write12_streaming()`、`kVnr`なら`write12_vnr()`、`kVerified`なら`write12()`で書く | `write12*`の`Error` |
| `allocate_data_run` | `private` | `session`: 割り当てのコマンド列。`tracks`: 追記型の`TrackSpace`。`ecc_blocks`: 要る ECC ブロックの数 | `tracks.allocate(session, kData, ecc_blocks)`の結果。`has_role(kData)`が真なら先に`confirm_nwa(kData)`を呼び、その後に`has_role(kData)`が偽（分割が要る。問い合わせでトラックが埋まっていたと分かった場合を含む）なら`confirm_data()`を呼ぶ | `confirm_nwa`・`confirm_data()`・`allocate()`の`Error` |
| `refresh_stale_tracks` | `private` | `session`/`tracks`: 同上 | なし（`Result<void>`）。`is_track_stale_`が偽なら何もしない。真なら`synchronize_cache()`し、成功したら`tracks.refresh()`し、成功したら`is_track_stale_`を下ろす。ファイルデータの書き込みは、呼ぶ前に確かめ終えている（`confirm_data()`・`synchronize_data()`）。読み直しは失敗の後など出す機会が少ないので、念のため先に`synchronize_cache()`を出す | `synchronize_cache()`・`refresh()`の`Error`（`is_track_stale_`は立てたまま） |
| `refresh_before_data` | `private` | `session`/`tracks`: 同上 | なし（`Result<void>`）。`is_track_stale_`が偽なら何もしない。真なら`confirm_data()`を呼び、`has_lost_data_`が真なら読み直さずに終え、偽なら`refresh_stale_tracks()`を呼ぶ | `confirm_data()`・`refresh_stale_tracks()`の`Error` |
| `confirm_data` | `private` | `session`: データを書くコマンド列 | なし（`Result<void>`）。`synchronize_cache()`を呼ぶ。失敗しても、`has_unconfirmed_data_`が真なら`has_lost_data_`を立てて成功を返す。`has_unconfirmed_data_`は、どの場合も下ろす | 前に確かめた後にデータを書いていなければ、`synchronize_cache()`の`Error` |
| `synchronize_data` | `public` | `session`: 同上 | 書いたデータがすべて記録されたか。`confirm_data()`を呼び、`has_lost_data_`を下ろす。`confirm_data()`の`Error`も偽にする | 失敗しない |
| `rewrite_data` | `public` | `session`: 同上。`run`: 書き直す割り当て。`image`: その run に書く内容 | なし（`Result<void>`）。`record_ecc_blocks`で書く。追記型は`is_track_stale_`を立てる | `record_ecc_blocks`の失敗の`Error` |
| `abandon_data` | `public` | `session`: 同上 | なし（`void`）。書いたデータを使わずに捨てるときに呼ぶ。`synchronize_cache()`を呼び（結果は見ない）、`has_unconfirmed_data_`と`has_lost_data_`を下ろす。捨てたデータのエラーを、次に書くもののエラーとして受け取らないためである | 失敗しない |
| `confirm_nwa` | `private` | `session`/`tracks`: 同上。`role`: 追記する役割 | なし（`Result<void>`）。`tracks.confirm(session, role)`が`true`なら WARNING（ドライブが NWA を進めていたので、問い合わせた値から追記する）を出す | `confirm()`の`Error` |
| `record_data_run` | `private` | `session`: 同上。`run`: 割り当て 1 つ。`image`: その run に書く内容 | なし（`Result<void>`）。`has_unconfirmed_data_`を立て、`max_transfer_blocks()`に収まる長さずつ、`write_data_chunk()`で書く。`WRITE(12)`が失敗したら、追記型は`is_track_stale_`を立て（失敗した書き込みと記録し直しの上書きが、トラックの NWA を進めうるため）、`confirm_data()`を呼ぶ。`has_lost_data_`が立てば記録し直さずに成功を返す。立たなければ、その run の ECC ブロックを 1 つずつ書き込みの共通の手順（`record_ecc_block`）で記録し直す | `record_ecc_block`の`Error` |
| `data_area` | `public` | なし | 予約へ書いてよい位置の範囲（`DataArea`） | 失敗しない |
| `discard_data` | `public` | `runs`: 記録しなかった割り当て | なし（`void`）。ブロックを空きに戻す。記録を止めた後は何もしない（ディスクがどの割り当てを指しているか決まらないため）。追記型は空きに戻さず、`runs`が空でなければ`is_track_stale_`を立てる（書かなかった割り当てで`TrackSpace`の NWA だけが進んでいるため） | 失敗しない |
| `avoid_data` | `public` | `runs`: 書けなかったラウンドの範囲 | なし（`void`）。BD-RE は、範囲に印を付ける（`FreeSpaceMap::avoid()`）。追記型は何もしない（問い合わせた NWA から書くので、次は別の場所になる） | 失敗しない |
| `is_avoided` | `public` | `run`: 範囲 | 印のあるブロックを含むか。追記型では偽 | 失敗しない |
| `has_stopped` | `public` | なし | そのマウントで記録を止めたか（`is_stopped_`）。真なら、書き直しても成功しない | 失敗しない |
| `failed_to_load` | `public` | なし | 最後の`commit()`が、書く前の読み出し（`load()`・`load_bitmaps()`・`plan_extension()`）で失敗したか。書き込みの失敗と区別するために`Flusher`が見る。書き出しのスレッドだけが呼ぶ | 失敗しない |
| `free_space` | `public` | なし | 持っている空き領域 | 失敗しない |
| `free_blocks` | `public` | なし | 空きのブロック数。追記型は`free_blocks_`、BD-RE は`free_space_.physical.free_blocks()` | 失敗しない |
| `physical_reference` | `public` | なし | Physical Partition の Partition Reference Number（`CommitTargets::physical_reference`）。書き出しが新しいエクステントに入れ、`TreeWriter`が空きに戻すブロックを選ぶのに使う | 失敗しない |
| `set_observer` | `public` | `observer`: ホスト側ジャーナル（無ければ`nullptr`） | なし（`void`）。`observer_`に入れる | 失敗しない |
| `record_journal_key` | `public` | `session`: 記録するコマンド列。`key`: 識別鍵。`closing`: アンマウントで Close に書く値（`TreeWriter::integrity_values()`） | なし（`Result<void>`）。`open_integrity()`で LVID を Open にし、Metadata File、Mirror の順に`record_key_in()`を呼び、`SYNCHRONIZE CACHE`。追記型なら`TrackSpace`を問い合わせ直す。成功したら`closing_`に`closing`を入れ、`observer_`の`after_commit()` | 読み・書きの`Error`。Extended Attributes 欄が File Entry に収まらなければ`kTooBig` |
| `record_key_in` | `private` | `session`/`key`: 同上。`entry_block`: Metadata File か Mirror の Extended File Entry の位置 | なし（`Result<void>`）。Extended File Entry を読み、Extended Attributes 欄を`with_journal_key()`の空間に差し替えて、同じ位置に書く。`record_journal_key`が 2 つの File Entry に対して呼ぶ | 読めない・差し替えられない・書けないときの`Error` |
| `expect_close` | `public` | `values`: Close に書く値 | なし（`void`）。`closing_`に`values`を入れ、`is_integrity_open_`を立てる。ディスクの LVID が Open で、ジャーナルが残っていたマウントで、記録が無くてもアンマウントで Close にするため（functional-design-journal.md「LVID を閉じる」） | 失敗しない |
| `reclaim` | `public` | `unreferenced`: 候補のうち、どこからも指されていないブロック | なし（`void`）。空き領域で使用中のものだけを、候補に足して RAM の空き領域で空きに戻し、`unwritten_release_`に入れる。ディスクには書かない。マウントの組み立てで、最初の割り当ての前に呼ぶ | 失敗しない |
| `write_recovery` | `public` | `session`: 記録するコマンド列 | なし（`Result<void>`）。復旧した中身の表（`DeviceSession::recovered()`）を入れた順に`record_ecc_block`で書き、書けたものを表から除く。続けて、`unwritten_release_`に範囲があれば、変わった Metadata Bitmap と Unallocated Space Bitmap を書いて空にし、`observer_`の`after_recovery()`を呼ぶ。どちらも無ければ何もしない。追記型では、書く前に`is_track_stale_`を立てる | 各書き込みの`Error`。書けなかったものは表と`unwritten_release_`に残り、もう一度呼べば続きから書く |
| `recorded_blocks` | `public` | なし | 追記型なら`TrackSpace::recorded_blocks()`（全トラックの記録済みの長さの和）。BD-RE は値なし | 失敗しない |
| `integrity_lba` | `public` | なし | LVID の LBA（ジャーナルの照合で見張る） | 失敗しない |
| `bitmap_areas` | `public` | なし | `bitmap_areas_of()`の結果。追記型は空 | 失敗しない |
| `extension_overhead` | `public` | なし | BD-RE で Metadata File を伸ばすとき、伸ばす分のほかに要る ECC ブロックの数の見積もり。1 回の記録で足せる量は決まっていないので、Physical Partition の空いた ECC ブロックのすべてを足した大きさで求める。Metadata Bitmap がその大きさで今の場所に入らなければ、移す先の ECC ブロックの数。それに、Metadata File の区間の数と空いた ECC ブロックの数の和を 100（Extended File Entry と Allocation Extent Descriptor に入る数の下限）で割った数（切り捨て）を、Allocation Extent Descriptor の数として足す。空きが多いときは大きめの値になるが、そのときは空きに余裕がある。離れた ECC ブロックを集められず（`FreeSpace::metadata_alignment_blocks`が 32 を超える）、連続した 512 ブロックの空き（印のある場所を含む）も無ければ、値が無い。`SpaceAccount`が、ラウンドの終わりに書き出しのスレッドから呼ぶ | 失敗しない |
| `rewrites_whole_lists` | `public` | なし | ディレクトリの内容を、変わったブロックだけでなく全体で書き直すか（BD-RE で Physical Partition の空いた ECC ブロックが 2,048 未満）。`plan_source`と、書き出しのスレッドが見積もり（functional-design-fs.md「CommitLoad」）に使う | 失敗しない |
| `placement_space` | `public` | `fills_gaps`: 使っている ECC ブロックの空いたブロックを使うか。`spare_ecc_blocks`: Metadata File を伸ばすのに使ってよい数 | 置き場所を選ぶのに使う空き（`PlacementSpace`）。偽なら`whole_ranges`・`whole_starts`・`extendable_ecc_blocks`だけを入れる。`whole_ranges`と`whole_starts`は`add_whole_ranges`で入れる。File Set Descriptor がある ECC ブロック（`holds_file_set`）を`rewritable`と`gaps`から、`unreadable_gaps_`にあるものを`gaps`から除く | 失敗しない |
| `fills_gaps` | `public` | なし | 隙間に入れてよいか。`observer_`があり`is_recording_overwrites()`が真（上書きの中身をジャーナルに書ける）で、`FreeSpaceMap::has_many_gaps()`が真か。追記型は空きのビットを持たないので常に偽。書き出しのスレッドが、`CommitRequest::fills_gaps`を決めるときと、選ぶ変更の`WRITE(12)`の数を数えるときに呼ぶ | 失敗しない |
| `filled_ecc_blocks` | `public` | なし | マウントの後に、使っている ECC ブロックの空いたブロックに新しいメタデータを入れて書いた、ECC ブロックの数。書き出しのスレッドが、DEBUG のログに出す | 失敗しない |
| `begin_chain` | `private static` | `block`: File Entry か Extended File Entry。`partition`: 連鎖があるはずの partition（ファイルとディレクトリは Metadata Partition、Metadata File は Physical Partition）。`short_ad`の継続はこの partition を指す | 辿り始める状態（`ChainWalk`）。種別 3 の Allocation Descriptor（継続）があれば、その位置を`next`に入れる | 失敗しない |
| `advance_chain` | `private` | `reads`: 読んでおいたもの。`walk`: 辿っている状態（`next`があること）。`partition`: 同上 | なし（`Result<void>`）。`next`の AED を`read_extension`で読み、そのブロックと、AED の中の Allocation Descriptor のバイト列と、AED ごとの継続を除く Allocation Descriptor の数（`descriptors_in`）を`ChainWalk::chain`に足し、次の継続を`next`に入れる（1024 個まで） | `read_extension`の`Error` |
| `extension_chain` | `private` | `reads`/`block`/`partition`: 同上 | 今の Allocation Extent Descriptor の連鎖の全体（`ExtensionChain`）。`advance_chain`を、`next`が無くなるまで繰り返す。Metadata File の連鎖に使う | `advance_chain`の`Error` |
| `load` | `private` | `session`/`request`: 同上 | 読み込んだもの（`Loaded`）。`nodes_to_read`の列に`lba_of`で物理 LBA を入れ、その順に並べ、`kNodesPerWindow`個ずつ`load_window`に渡す。`Loaded`の各列は要求と同じ並びで、作るディレクトリ・ファイルは添字だけ、File Entry を持たない除いたノードは空にする | 各読み出しの`Error`、`apply_embedded`の`Error`、位置を写せない（`lba_of`） |
| `nodes_to_read` | `private` | `request`: 同上 | 読む File Entry の列（`NodeRead`）。作らないディレクトリとファイル、`entries`、File Entry を持つ`removed`と`orphaned`（追記型は空きに戻さないので`orphaned`を除く） | 失敗しない |
| `add_removed` | `private static` | `nodes`: 積み先。`kind`: 種類。`removed`: 除いたノード | なし（`void`）。File Entry を持つものだけを積む | 失敗しない |
| `node_at` | `private static` | `kind`/`index`: 種類と要求の中の番号。`icb`: File Entry の位置。`frees_attributes`: 今の Extended Attribute ICB を空きに戻すか | 物理 LBA をまだ入れていない`NodeRead` | 失敗しない |
| `load_window` | `private` | `session`: 同上。`nodes`: 1 度に読む File Entry。`request`/`loaded`: 同上 | なし（`Result<void>`）。`MetadataReads`を 1 つ作り、`read_entries`、`read_attribute_icbs`、`read_chains`、`read_contents`の順に読み、`store_node`で`loaded`に入れるたびに、その`NodeRead`を空にする（除いたノードの File Entry を、次の区切りまで持たないため） | 各段階の`Error` |
| `read_entries` | `private static` | `reads`: 読んでおくもの。`nodes`: 同上 | なし（`Result<void>`）。すべての File Entry を`prepare()`してから、`read_entry`で確かめて`NodeRead::block`に入れる | `read_entry`の`Error` |
| `read_attribute_icbs` | `private` | 同上 | なし（`Result<void>`）。`frees_attributes`のものの Extended Attribute ICB を`prepare()`してから、`load_attribute_icb`の結果を`NodeRead::attribute_blocks`に入れる | `load_attribute_icb`の`Error` |
| `read_chains` | `private` | 同上 | なし（`Result<void>`）。`kEntry`のほかの連鎖を辿る。`next`があるものの AED を`prepare()`してから`advance_chain`で 1 つずつ進めることを、どれにも`next`が無くなるまで繰り返す | `advance_chain`の`Error` |
| `read_contents` | `private` | 同上 | なし（`void`）。`kDirectory`の内容の位置（`content_locations`）をすべて`prepare()`してから、`read_old_content`の結果を`NodeRead::old_content`に入れる | 失敗しない（読めなければ値なしのままにする） |
| `store_node` | `private` | `node`: 読み終えた File Entry。`request`/`loaded`: 同上 | なし（`Result<void>`）。種類ごとの列の`NodeRead::index`の所に移す。`kEntry`は`apply_embedded`してから入れる | `apply_embedded`の`Error` |
| `removed_source_of` | `private` | `node`: 除いたノード。`is_directory`: ディレクトリか | 空きに戻す Metadata Partition のブロック（`RemovedSource`）。File Entry のブロックと、Extended Attribute ICB のブロックと、連鎖の AED のブロックと、ディレクトリなら File Entry と AED の`short_ad`・`long_ad`が指す Metadata Partition の中の内容のエクステント（`content_extents`） | 失敗しない |
| `kNodesPerWindow` | `-`（匿名名前空間） | - | 1 度に読む File Entry の数（8,192） | - |
| `kExtensionBlocks` / `kExtensionEccBlocks` | `-`（匿名名前空間） | - | Metadata File を伸ばす単位の論理ブロック数（512）と、その ECC ブロック数（16） | - |
| `kPartialSpaceEccBlocks` / `kMaxPreferredEccBlocks` | `-`（匿名名前空間） | - | Physical Partition の空いた ECC ブロックがこれより少なければディレクトリの内容を全体で書き直す数（2048。`rewrites_whole_lists`）と、空きを残したまま Metadata File を 1 回に伸ばす数の上限（4096） | - |
| `kInlineDescriptors` | `-`（匿名名前空間） | - | Metadata File の Extended File Entry に入る Allocation Descriptor の数の下限（100） | - |
| `kMaxChain` / `kExtentsPerAed` | `-`（匿名名前空間） | - | AED の連鎖の長さの上限（`AllocationDescriptorReader::Limits`の既定値）と、AED 1 つに入る`long_ad`の数 | - |
| `k…Offset`・`k…Size`と、File Type・割り付けの形式・圧縮 ID の定数、`EntryLayout`の 2 つの値 | `-`（匿名名前空間） | - | descriptor の中の欄の位置と大きさ、欄に入れる値。File Entry と Extended File Entry の欄の位置の違いは`EntryLayout`が持つ | - |
| `load_attribute_icb` | `private` | `reads`: 読んでおいたもの。`address`: Extended Attribute ICB の位置 | 空きに戻す Metadata Partition のブロック。Extended File Entry のブロックと、その`short_ad`・`long_ad`が指す内容（`content_extents`）。位置が Metadata Partition でなければ空（ほかの実装が置いたもので、空きの管理の外にある） | `lba_of`・`read_entry`の`Error` |
| `place_attribute_icb` | `private` | `session`/`placement`: 同上。`block`: File Entry（書き換える）。`previous`: 今の ICB のブロック（`load()`が読んだもの。無ければ空）。`content`: Extended Attribute ICB の内容（空なら ICB を無くす） | なし（`Result<void>`）。`previous`を`Placement::released_attributes`に積み、File Entry の ICB の欄を 0 にする。`content`が空でなければ、`take`で Extended File Entry の 1 ブロックを取り、`take_pieces`で内容のブロックを取り、最初の断片の位置で`stamp_attribute_header`した内容を断片へ写し、`attribute_icb_entry`の結果を書き、欄をその位置（長さ 2048、Metadata Partition）にする | `take`・`take_pieces`の`Error` |
| `take_pieces` | `private` | `session`/`placement`: 同上。`bytes`: 内容の長さ | 内容の断片の置き場所（`PlacedPiece`の列）。`take`で残りのブロック数を求め、返された数ずつ断片にする（求めたより少なく返すことがある） | `take`の`Error` |
| `place_attribute_icbs` | `private` | `session`/`placement`/`loaded`/`request`: 同上 | なし（`Result<void>`）。`icb`に値があるディレクトリ・ファイル・`entries`の読み込んだブロックごとに`place_changed_icb`を呼ぶ | `place_attribute_icb`の`Error` |
| `place_created_icbs` | `private` | `session`/`placement`/`request`: 同上 | なし（`Result<void>`）。`icb`に値がある作るものごとに、`Placement::created_entries`に`place_attribute_icb`して`reseal`する。`prepare_created`がディレクトリ・ファイルの読み込んだブロックを`created_entries`から作る前に呼ぶ | `place_attribute_icb`の`Error` |
| `make_file_entry` | `private` | `block`: 今の File Entry（作るファイルは`template_entry`の結果）。受け取って書き換える（渡す側は移す）。`file`: 書いた後の内容。`placement`: Allocation Extent Descriptor の置き場所を取る配置 | `block`に、`put_times`で`file.times`を書き、`file.owner`があれば`put_owner`で、`file.link_count`があれば`put_link_count`で書き、ICB Tag の Allocation Descriptor の種類を`long_ad`にし、エクステントを`on_disc_extents`で Information Length に合わせてから`long_ad`の列にして Allocation Descriptor の領域に入れ、Information Length（Extended File Entry は Object Size も）と Logical Blocks Recorded（種別 0 のエクステントのブロック数の和）を入れた File Entry。入らない分は、`take`で 1 ブロックずつ取った Allocation Extent Descriptor に続け、その内容を run に書く | File Entry に Allocation Descriptor が 1 つも入らない（`kNoSpace`。ディスクの Extended Attribute の長さが大きいとき）、Allocation Extent Descriptor を置けない（`take`の`Error`） |
| `extension_lba` | `private` | `address`: 継続が指す位置。`partition`: 連鎖があるはずの partition | 物理 LBA。Physical Partition なら Partition の開始位置を足し、Metadata Partition なら`lba_of`で写す | `lba_of`の`Error` |
| `read_extension` | `private` | `reads`: 同上。`address`/`partition`: 同上。`walked`: それまでに集めた連鎖のブロック | 読んだ AED のブロック（`read_verified`で検証済み）。位置は`extension_lba`で求める | 位置が`partition`の外、連鎖が 1024 個に達した、Tag Identifier が 258 でない（`kUnsupportedFormat`）。`extension_lba`・`read_verified`の`Error` |
| `write_extensions` | `private` | `placement`: 配置。`extents`: File Entry に入らなかったエクステント | 最初の AED のブロック。AED 1 つに入る数（126 個。続きがあれば 125 個と継続）ずつ、`take`で 1 ブロックずつ取り、AED（Tag Identifier 258、Previous Allocation Extent Location は 0、Length of Allocation Descriptors）を run に書く | `take`の`Error` |
| `content_locations` | `private` | `node`: 連鎖を辿り終えたディレクトリ | File Entry と連鎖の Allocation Descriptor を並べて`content_addresses`で求めた、内容のブロックごとの位置 | 内容を外に置いていない、`content_addresses`が値なしのときは値なし |
| `read_old_content` | `private` | `reads`: 同上。`locations`: `content_locations`の結果。`information_length`: 情報長 | 1 ブロックずつ受け取ってつないだ内容（`OldContent`） | 位置を写せない（`lba_of`）、読めないときは値なし（全体の書き直しにする。今の記録に無い失敗を足さない） |
| `content_addresses` | `-`（匿名名前空間） | `descriptors`: Allocation Descriptor の列。`entry_size`: 1 項目の長さ。`metadata_reference`: `short_ad`の partition。`information_length`: 情報長 | 継続を飛ばして、断片が指す内容のブロックの位置を順に並べた列 | 記録済み（種別 0）でない断片がある、最後のほかの断片の長さがブロックの倍数でない、断片の長さの和が情報長と違うときは値なし |
| `place_created` | `private` | `session`/`placement`: 同上。`request`: 同上 | 作る File Entry の位置（`request.created`の順）。それぞれに`take`で 1 ブロックを割り当てる（ディレクトリの内容と AED より先） | `take`の`Error` |
| `prepare_templates` | `private` | `request`/`locations`/`placement`: `prepare_created`と同じ | なし（`Result<void>`）。作るものごとに`template_entry`の結果に`CreatedEntry::attributes`を`apply_embedded`して`Placement::created_entries`に入れる | `template_entry`・`apply_embedded`の`Error` |
| `prepare_files` | `private static` | 同上。`loaded`: 読み込んだもの | なし（`Result<void>`）。作るファイルの`block`を`created_entries`から作り、ファイルの読み込んだブロックに`FileRewrite::attributes`を`apply_embedded`する | `apply_embedded`の`Error` |
| `prepare_created` | `private` | `request`: 同上。`locations`: `place_created`の位置。`placement`: 配置（`prepare_templates`が入れた`created_entries`を読む）。`loaded`: 読み込んだもの | なし（`Result<void>`）。ディレクトリごとに、作るディレクトリなら`block`を`created_entries`から作って物理 LBA を位置から求め、FID を`encode_identifiers`で作って内容の長さを入れ（作る File Entry を指すエントリと親は位置で書く）、`DirectoryRewrite::attributes`を`apply_embedded`し（`plan_source`の前）、`plan_source`する。最後に`prepare_files`を呼ぶ | `encode_identifiers`の`Error`、`apply_embedded`（`kNoSpace`）・`prepare_files`の`Error` |
| `plan_partial` | `private static` | `old`: 今の内容。`identifiers`: `encode_identifiers`の FID の列 | 一部の置き換えで書く内容（`PartialContent`）。`fid_slots`で今の FID を解き、`replace_parent`で親の FID を合わせ、`merge_identifiers`で残りの FID を対応させる。置き換えるブロックは`moved_blocks`で決め、置き換える今のブロックの位置を`replaced`に、置き換えるブロックで始まる FID の位置（`resealed_of`）を`resealed`に入れる | 今の FID を解けない、後ろに 16 バイトに満たない隙間を残す今の FID がある（`has_short_gap_after`）、親の FID の長さが違う、Deleted ビットが立つ FID の合計 × 2 が新しい内容の長さ以上、すべてのブロックを置き換えることになるときは値なし |
| `replace_parent` | `-`（匿名名前空間） | `parent`: 今の親の FID。`identifier`: 新しい親の FID（同じ長さ） | なし（`void`）。Tag の後ろが違えば書き換えて`reseal`する。同じなら変えない（Tag Serial Number などを保ち、ブロックを置き換えないため） | 失敗しない |
| `merge_identifiers` | `-`（匿名名前空間） | `bytes`: 今の内容（書き換える）。`slots`: 今の FID。`identifiers`: 親のほかの新しい FID | 新しい内容の FID の位置と、Deleted ビットが立つ FID の合計（`MergedIdentifiers`）。新しい FID を、Deleted ビットが立たない今の FID のうち`identity_of`が同じものに 1 つずつ対応させて今のまま残し、対応しない今の FID は`mark_deleted`し（範囲と合計には今の FID の`FidSlot::size`を使う）、対応しない新しい FID は、足す位置での終わりが`has_short_gap_after`なら`pad_identifier`で伸ばしてから末尾に足す | 失敗しない |
| `resealed_of` | `-`（匿名名前空間） | `moved`: ブロックごとに置き換えるか。`slots`: 新しい内容の FID | 置き換えるブロックで始まる FID の位置 | 失敗しない |
| `plan_source` | `private` | `source`: FID を作ったディレクトリ | なし（`void`）。内容が File Entry に収まれば何もしない。`Source::old_content`があり、BD-RE で Physical Partition の空いた ECC ブロックが 2,048（`kPartialSpaceEccBlocks`）未満でなければ、`plan_partial`を呼び、値があれば`Source::partial`に入れて内容の長さを新しい内容の長さにする。値が無ければ（作るディレクトリ・全体の書き直し）、`pad_identifiers`で FID を伸ばして内容の長さを足し直す | 失敗しない |
| `body_of` | `-`（匿名名前空間） | `fid`: FID のバイト列 | Tag の後ろのバイト列。親の FID が同じかを、Tag Location と Tag Serial Number によらずに比べるため（`replace_parent`） | 失敗しない |
| `identity_of` | `-`（匿名名前空間） | `fid`: FID のバイト列 | File Version Number・File Characteristics・Length of File Identifier・ICB と名前を並べたもの。FID が同じエントリを表すかを、Tag と Implementation Use によらずに比べるため（伸ばした今の FID と、伸ばしていない新しい FID を対応させる） | 失敗しない |
| `has_short_gap_after` | `-`（匿名名前空間） | `end`: FID の終わりの、内容の中の位置 | 後ろにブロックの終わりまで 0 より多く 16 バイトより少ない隙間が残るとき（`end`を 2,048 で割った余りが 2,032 より大きいとき）`true` | 失敗しない |
| `pad_identifier` | `-`（匿名名前空間） | `fid`: FID（書き換える） | なし（`void`）。Implementation Use の先頭に 32 バイトを挿し込んで Length of Implementation Use を 32 増やし、挿し込んだ先頭に Implementation Identifier（`rurifs_implementation()`）を入れ、長さを 32 増やして`seal`し直す（Implementation Use の先頭 32 バイトは、書いた実装の Entity Identifier になる） | 失敗しない |
| `pad_identifiers` | `-`（匿名名前空間） | `identifiers`: FID の列（書き換える）。`first_offset`: 最初の FID を置く位置 | なし（`void`）。前から並べたときの終わりが`has_short_gap_after`の FID を`pad_identifier`で伸ばす | 失敗しない |
| `fid_slots` | `-`（匿名名前空間） | `content`: 内容。`blocks`: 内容のブロックごとの位置（Tag Location と照らす） | `DescriptorFactory::parse`で解いた FID ごとの位置・長さ・Deleted ビット（`FidSlot`）の列 | 解けない、FID でない、親の FID が先頭に 1 つだけでない、親でないのに名前が無い、名前が Descriptor CRC Length の範囲を超える、4 バイトに切り上げた長さが内容からはみ出す、FID が無いときは値なし（どれも全体の書き直しにする） |
| `mark_deleted` | `-`（匿名名前空間） | `fid`: FID のバイト列 | なし（`void`）。File Characteristics の Deleted ビットを立て、ICB の 16 バイトを 0 にし、名前の圧縮 ID を 8 は 254、16 は 255 にして`reseal`する（`fid_slots`が名前の無い親でない FID を受け入れないので、Deleted ビットを立てる FID には名前がある）。残りのバイトは変えない（UDF の規定） | 失敗しない |
| `moved_blocks` | `-`（匿名名前空間） | `old`: 今の内容。`bytes`: 新しい内容 | ブロックごとに置き換えるか。今の内容と違うブロックと、今の内容より後ろのブロックを置き換えにする | 失敗しない |
| `read_verified` | `private static` | `reads`: 読んでおいたもの（無ければ 1 ブロック読む）。`lba`: 物理 LBA。`tag_location`: Descriptor Tag の Tag Location に期待する値 | 読んで、`DescriptorFactory::parse()`が受け入れたブロック。Tag と、長さの欄がブロックに収まることを、書き換える前にここで確かめる | `MetadataReads::take()`の`Error`、`parse()`の`Error` |
| `read_entry` | `private static` | 同上 | `read_verified`のブロックで、File Entry か Extended File Entry のもの | `read_verified`の`Error`、どちらでもない（`kUnknownDescriptor`） |
| `lba_of` | `private` | `address`: 位置 | Metadata Partition の中の位置の物理 LBA（`FreeSpaceMap::lba_of()`） | Partition Reference Number が Metadata Partition でない、Metadata File の外（`kCorruptExtentList`） |
| `allocate_ecc_blocks` | `private` | `placement`: 配置（足した範囲を入れる）。`ecc_blocks`: 連続して要る ECC ブロックの数（呼び出し側の`take`は 512 ブロック以下しか求めない） | 割り当てた連続（`Allocated`: 先頭のブロック番号・物理 LBA・ECC ブロックの数。`ecc_blocks`より少ないことがある）。BD-RE は、先に`allocate_preferred`を試す。取れなければ「設計上の要点」の「Metadata Partition のブロックは、次の順で割り当てる」の順に、`allocate_step()`で、印のある場所を除いて試し、取れなければ含めて試す。範囲が取れたら、ディスクに書かずに`grow_metadata`で足し、もう一度この関数で割り当てる（足した範囲が空いているので取れる）。追記型は`allocate_in_track`を呼ぶ | 伸ばす範囲が無い（`kNoSpace`）、`allocate_in_track`の`Error` |
| `grow_metadata` | `private` | `placement`: 配置。`added`: Metadata File に足す範囲（割り当て済みのもの） | なし（`void`）。初めて足すときに、足す前の空きを`Placement::unextended`にコピーする。RAM の Metadata Partition の空きへ足し、`Placement::added`に積む | 失敗しない |
| `withdraw` | `private` | `placement`: 記録をやめる配置 | なし（`void`）。`Placement::unextended`があれば、Metadata Partition の空きをそれに戻し、`Placement::added`を Physical Partition の空きに戻す。続けて`discard`する | 失敗しない |
| `extendable_ecc_blocks` | `private` | `spare_ecc_blocks`: 同上 | 空きを残したまま Metadata File を伸ばしてよい ECC ブロックの数。追記型か、Metadata Partition の空きのブロックが半分を超えれば 0。ほかは、4,096（`kMaxPreferredEccBlocks`）から半分ずつ減らした数のうち、`spare_ecc_blocks`以下で、Physical Partition から続けて取れる最初のもの。16 でも取れなければ 0。空きのコピーで試すので、元は変わらない | 失敗しない |
| `allocate_adjacent` | `private` | `physical`: Physical Partition の空き。`ecc_blocks`: 続けて要る数。`includes_avoided`: 印のある場所も使うか | Metadata File に足す、続いた範囲の先頭のブロック番号。`FreeSpace::metadata_alignment_blocks`にそろえて、最後の領域のすぐ後ろ、`data_window`、`front_window`の順に探す | 取れなければ`std::nullopt` |
| `add_whole_ranges` | `private` | `space`: 足す先。`blocks`: Metadata Partition の ECC ブロック | なし（`void`）。全体が空いた ECC ブロックの続く範囲を`whole_ranges`と`whole_starts`に入れる。物理 LBA とブロック番号の両方が続くところだけをつなぐ（書く範囲は物理 LBA で決まり、割り当ては番号で探すため）。印のある ECC ブロックは、割り当てで除くので入れず、範囲をそこで切る | 失敗しない |
| `prefer_ranges` | `private` | `placement`: 置く前の配置。`request`: 要求。`space`: `placement_space()`の結果 | なし（`void`）。追記型なら何もしない。`CommitRequest::fresh_blocks`から求めた ECC ブロックの数で`FreshRanges::source_for()`を呼ぶ。`kFront`なら何もしない。`kExtension`なら、16 の倍数に切り上げた数を`allocate_extension`で 1 つの範囲として取り、`grow_metadata`して、足したブロックを`Placement::preferred`に入れる。その後に、`kLongest`でも`kExtension`でも、長い順の範囲を`preferred`に入れる（見込みより多く置くときに使う） | 失敗しない |
| `allocate_preferred` | `private` | `placement`: 配置。`ecc_blocks`: 続けて要る数 | `Placement::preferred`の範囲を順に探して割り当てた連続。印のある場所を除く | 取れなければ`std::nullopt` |
| `allocate_in` | `private` | `window`: Metadata Partition の探す範囲。`ecc_blocks`: 同上 | その範囲から割り当てた連続（`Allocated`） | 取れなければ`std::nullopt` |
| `allocate_whole` | `private` | `ecc_blocks`: 連続して要る ECC ブロックの数。`includes_avoided`: 印のある場所も使うか | Metadata Partition の空きから割り当てた連続（`Allocated`） | 連続した空きが無ければ`std::nullopt` |
| `allocate_step` | `private` | 同上 | `allocate_whole`、`allocate_extension`、`allocate_up_to`、`gather_extension`の順に試した結果（`AllocationStep`。割り当てた連続か、Metadata File に足す範囲。どちらも無いこともある） | 失敗しない |
| `allocate_up_to` | `private` | `ecc_blocks`: 要る ECC ブロックの数。`includes_avoided`: 同上 | `ecc_blocks`個から 1 個ずつ減らして`allocate_whole`を呼び、最初に取れた連続 | 空いている ECC ブロックが無ければ`std::nullopt` |
| `place` | `private` | `placement`: 配置（作る File Entry を割り当てた後）。`sources`: 書き直すディレクトリ | なし（`Result<void>`）。File Entry に収まらない内容を、`Source::partial`があれば`place_partial`で、無ければ`place_content`で`placement`に置き、断片の`long_ad`が File Entry に入らなければ、入る数 − 1 を残して`write_extensions`で AED に続ける（`Placement::contents`） | File Entry に`long_ad`も入らない（`kNoSpace`）、`place_content`・`place_partial`・`write_extensions`の`Error`。割り当ての`discard`は呼び出し側（`place_all`）が行う |
| `place_partial` | `private` | `placement`: 同上。`partial`: 一部の置き換えで書く内容 | 内容の断片の列と、置き換えるブロックの置き場所（`ContentPlacement::moved`）。置き換えるブロックの連続（`moved_run_end`）ごとに、512 ブロック以下ずつ`take`でブロックを取り（`take`には 512 ブロック以下しか求めない。足りなければ続けて取る）、断片の列は`extents_of`で作る。`ContentPlacement::runs`は使わない | `take`の`Error` |
| `moved_run_end` | `-`（匿名名前空間） | `kept`: ブロックごとの今の位置。`block`: 置き換えるブロック | `block`から続く置き換えるブロックの終わり | 失敗しない |
| `extents_of` | `private` | `locations`: 内容のブロックごとの位置。`content_bytes`: 内容の長さ | Logical Block Number が続くブロックを 1 つの断片にまとめた断片の列（`content_extent`） | 失敗しない |
| `place_content` | `private` | `placement`: 配置。`content_bytes`: 内容の長さ | 内容の断片の列と、断片ごとの run の番号（`ContentPlacement`）。残りのブロック数と 512 の小さいほうを`take`で求め、`take`が返したブロック数ずつ断片にする（求めたより少なく返すことがある） | `take`の`Error` |
| `content_extent` | `private` | `file_offset`/`length`: 断片の内容の中の位置と長さ。`block`: 置いたブロック | Metadata Partition の中の記録済みのエクステント（`FileExtent`） | 失敗しない |
| `block_of` | `private static` | `content`: 断片。`offset`: 内容の中の位置 | その位置を含むブロックの番号。断片の長さを順に足して、位置を含む断片を探す | 失敗しない |
| `take` | `private` | `session`: 同上。`placement`: 配置。`blocks`: 連続して要るブロック数 | 置いた先頭のブロック番号とブロック数と run の番号（`Taken`）。`take_shared`で、使っている ECC ブロックの空きから取る。取れなければ、今の run の残りに入ればそこから、入らなければ ECC ブロックを`allocate_ecc_blocks`で割り当てて新しい run の先頭から取る（使わない残りは`Placement::unused`に足す）。割り当てが求めた長さより短ければ、そのブロック数だけを返す | `allocate_ecc_blocks`の`Error` |
| `prepare_placer` | `private` | `session`: 最大転送量を得るコマンド列。`placement`: 配置。`loaded`: 読み込んだもの。`request`: 要求 | なし（`void`）。書き換える File Entry がある ECC ブロックを`write_order()`で並べて`Placement::order`に入れ、`BlockPlacer`を作り、`prefer_ranges`を呼ぶ。その前に、作るものを指す File Entry の ECC ブロックと、先に書く ECC ブロックを`add_owners`で求める | 失敗しない |
| `add_owners` | `private static` | `placement`/`loaded`/`request`: 同上 | なし（`void`）。`created_owners`と`first`を求める。書き直すディレクトリごとに、エントリのうち作るものを`add_created_owners`に渡す。`first`は、`switches_first`のディレクトリの File Entry がある ECC ブロックで、それが作るディレクトリなら、木に入れる File Entry がある ECC ブロックである。最後に、作るディレクトリへ移したディレクトリ（`parent_created`）の ECC ブロックを、移した先とその中に作るものの`created_owners`に足す。移したディレクトリの内容も、親として移した先を指すためである | 失敗しない |
| `created_directories_of` / `created_in` | `-`（匿名名前空間） | `request`: 要求。`directory`: 書き直すディレクトリ | `created`の番号から、作るディレクトリの`request.directories`の番号への表／エントリのうち作るものの番号 | 失敗しない |
| `add_created_owners` | `private static` | `placement`/`request`: 同上。`created_directories`: `created`の番号から、作るディレクトリの`request.directories`の番号への表。`created`: 作るものの番号。`owner`: それを指す File Entry がある ECC ブロックの番号 | なし（`void`）。`created`と、それがディレクトリなら中に作るもののすべての`created_owners`に、`owner`を足す | 失敗しない |
| `owners_of` | `private static` | `placement`: 同上。`created`: 作るものなら`created`の番号。`lba`: 作らないものの File Entry の位置 | 置くものを指す File Entry がある ECC ブロックの番号の列 | 失敗しない |
| `holds_file_set` | `private` | `block`: ECC ブロック | `CommitTargets::file_set_block`がその ECC ブロックの中にあるか | 失敗しない |
| `take_shared` | `private` | `session`/`placement`/`blocks`: `take`と同じ | 使っている ECC ブロックに置いた位置（`Taken`）。`BlockPlacer::take()`に`Placement::owners`を渡して場所を選び、`open_shared`で run を得て、取ったブロックを`FreeSpaceMap::mark_used()`で使用中にし、中身をゼロにする。`open_shared`が値を返さなければ選び直す | 置ける場所が無ければ`std::nullopt` |
| `open_shared` | `private` | `session`/`placement`: 同上。`spot`: 選んだ場所 | その ECC ブロックの run の番号。初めて使う ECC ブロックなら run を作る。書き換える File Entry が無い ECC ブロックは、ここで`read_patched`（差し替えるブロックは無し）で読んで中身にする。書き換えるものは`load_overwrites`が後で読む | 読めなければ、`unreadable_gaps_`に入れ、`BlockPlacer::reject()`で候補から外し、WARNING を出して`std::nullopt` |
| `slot` | `private static` | `run_index`: run の番号。`block`/`bytes`: 範囲 | その run の中の、書き込み先 | 失敗しない |
| `fill` | `private` | `placement`/`sources`: 同上 | なし（`void`）。外に置く内容は、`Source::partial`があれば`fill_partial`で、無ければ`write_identifiers`で作ってから断片ごとに run へ写し、各ディレクトリの新しい File Entry を`make_entry`で作る。作るディレクトリなら`Placement::created_entries`に入れて`Placement::entries`には空の列を入れ、ほかは`Placement::entries`に入れる | 失敗しない |
| `fill_partial` | `private static` | `placement`: 同上。`partial`: 一部の置き換えで書く内容。`content`: その置き場所 | なし（`void`）。`PartialContent::resealed`の FID に、始まるブロックの新しい位置（`block_of`）を Tag Location に入れて`reseal`し、`MovedPiece`ごとにそのブロックを run へ写す | 失敗しない |
| `make_entry` | `private` | `source`: ディレクトリ（`owner`・`times`・`link_count`があれば`put_owner`・`put_times`・`put_link_count`で先に書く）。`entry_block`: File Entry を置く位置。`content`: 外に置いた内容の断片（埋め込みなら空） | 今の File Entry を写し、Tag Location を`entry_block`にして、Allocation Descriptor の領域を、埋め込みの内容か、`ContentPlacement::in_entry`個の断片の`long_ad`（AED に続けるなら継続を足す）にした File Entry | 失敗しない（`long_ad`が入ることは`place`が確かめる） |
| `put_owner` | `-`（匿名名前空間） | `block`: File Entry か Extended File Entry。`owner`: 書く値 | なし（`void`）。uid（36 バイト目）・gid（40 バイト目）を書き、Permissions 欄（44 バイト目）を`udf_permissions_of(owner.mode)`にする | 失敗しない |
| `write_identifiers` | `private static` | `source`: ディレクトリ。`entry_block`: File Entry の位置。`content`: 外に置いた内容の断片（埋め込みなら空）。`out`: 書き込み先 | なし（`void`）。FID を順に写し、Tag Location を FID が始まるブロック（埋め込みなら`entry_block`、外なら`block_of`）にして、Tag を入れ直す。ICB は要求の位置のまま | 失敗しない |
| `attribute_icb_offset` / `attribute_icb_of` | `-`（匿名名前空間） | `block`: File Entry か Extended File Entry | Extended Attribute ICB の欄の位置（File Entry は 112、Extended File Entry は 136）/ 欄が指す位置（長さが 0 なら値なし） | 失敗しない |
| `replace_embedded` | `-`（匿名名前空間） | `block`: File Entry（書き換える）。`space`: 新しい Extended Attributes 欄。`entry_block`: File Entry の位置。`area`: 今の Allocation Descriptor の領域を捨てるか（`RebuiltArea`。後の手順が作り直す領域は大きさに数えない。ファイルは`kAll`、ディレクトリは埋め込みのときだけ捨てる`kEmbeddedOnly`、`entries`と作るものは`kNone`） | なし（`Result<void>`）。Extended Attributes 欄を`space`にし、残す Allocation Descriptor の領域を後ろへずらし、Length of Allocation Descriptors も書き、Length of Extended Attributes を書き、`stamp_attribute_header`で Tag Location を`entry_block`にして`seal`する | 大きさが 2048 を超える（`kNoSpace`） |
| `drops_area` | `-`（匿名名前空間） | `block`: File Entry。`area`: 同上 | 今の Allocation Descriptor の領域を捨てるか。`kAll`なら真、`kEmbeddedOnly`なら ICB Tag の Allocation Descriptor の種類が embedded のときだけ真 | 失敗しない |
| `apply_embedded` | `-`（匿名名前空間） | `block`/`entry_block`/`area`: 同上。`change`: 変更 | なし（`Result<void>`）。`change.embedded`に値があれば`replace_embedded`する | `replace_embedded`の`Error` |
| `place_all` | `private` | `session`: 同上。`loaded`: 読み込んだもの。`request`: 同上。`locations`: 作る File Entry の位置の積み先 | 置き終えて中身を作った配置（`Placement`）。`prepare_placer`、`place_in`の順。ディスクには書かない | `place_in`の`Error`。`withdraw`してから返す |
| `place_in` | `private` | `placement`: 配置。ほかは同上 | なし（`Result<void>`）。`place_created`・`prepare_templates`・`place_created_icbs`・`prepare_created`・`place_attribute_icbs`・`place`・`place_files`・`fill`の順に置いて中身を作り、作る File Entry を置いた位置に写す | 各段階の`Error` |
| `place_files` | `private` | 同上 | なし（`Result<void>`）。ファイルごとに`make_file_entry`で File Entry を作り、`Placement::file_entries`か`created_entries`に入れる | `make_file_entry`の`Error` |
| `place_changed_icb` | `private` | `block`: File Entry。`change`: Extended Attributes 欄の差し替え。`owners`: 置くものを指す File Entry がある ECC ブロック | なし（`Result<void>`）。`change.icb`があれば、`place_attribute_icb`で置いて`reseal`する | `place_attribute_icb`の`Error` |
| `write_runs` | `private` | `session`: 同上。`placement`: 配置 | なし（`Result<void>`）。BD-R で、`fresh_extents`がまとめた範囲ごとに`record_ecc_blocks`で書く | `record_ecc_blocks`の失敗の`Error`。`discard`してから返す |
| `fresh_extents` | `private static` | `placement`: 配置 | 全体が空いた ECC ブロックに置いたものを、LBA が続くものごとに 1 つにまとめた列（`FreshExtent`） | 失敗しない |
| `write_fresh` | `private static` | `session`/`placement`: 同上 | なし（`Result<void>`）。`fresh_extents`を`stream_extent`で続けて書き、最後に`SYNCHRONIZE CACHE`を 1 回出す。どれかが失敗したら、すべてを`record_ecc_block`で書き直す | 書き直しの`Error` |
| `stream_extent` | `private static` | `extent`: 書く範囲 | なし（`Result<void>`）。`max_transfer_blocks()`ごとに`write12()`を出す。`SYNCHRONIZE CACHE`は出さない | `write12()`の`Error`。残りは書かない |
| `write_placed` | `private` | `session`/`placement`: 同上。`bitmaps`: Space Bitmap の中身。`request`: 同上。`released`: 空きに戻す予定のブロック | なし（`Result<void>`）。`load_bitmaps`、`write_fresh`、`write_bitmaps`（使用中にする）の順。`write_fresh`が失敗したら`avoid_fresh()`する | 各段階の`Error`。使っている ECC ブロックは変わっていない |
| `avoid_fresh` | `private` | `placement`: 配置 | なし（`void`）。全体が空いた ECC ブロックに置いた分に、Metadata Partition の印を付ける。次の記録で別の ECC ブロックに書くためである | 失敗しない |
| `taken_blocks` | `private static` | `run`: 隙間に入れる run | 取ったブロックの、Metadata Partition のブロック番号 | 失敗しない |
| `discard` | `private` | `placement`: 配置 | なし（`void`）。run のブロックを空きに戻す。隙間に入れる run は、取ったブロック（`taken_blocks`）だけを戻す。追記型は何もしない | 失敗しない |
| `switch_groups_of` | `private` | `loaded`: 読み込んだもの。`placement`: 配置。`rewrites`: `request.entries` | ECC ブロックごとの、書き直す File Entry（`SwitchGroups`）。作るものは入れない。File Entry は`loaded`と`placement`から移す | 失敗しない |
| `load_overwrites` | `private` | `session`/`placement`: 同上。`groups`: `switch_groups_of`の結果 | 使っている ECC ブロックの、書いた後の中身（`SwitchImages`）。`patch_groups`で読んで File Entry を差し替え、空いたブロックに置いた新しいメタデータを入れる。書き換える File Entry が無いものは、`open_shared`で読んだ中身を使う | `patch_groups`の`Error` |
| `write_overwrites` | `private` | `session`/`placement`/`groups`: 同上。`images`: `load_overwrites`の結果 | なし（`Result<void>`）。`notify_switch`で全部を知らせてから、書き換える File Entry が無い ECC ブロック、`Placement::order`の順に、まとまりごとに`record_ecc_blocks`で書く。`filled_ecc_blocks_`に数を足す | その`Error`。`stop`してから返す |
| `blocks_in` | `private static` | `placement`/`groups`: 同上。`ecc_lba`: ECC ブロックの先頭 | その ECC ブロックに書こうとした、File Entry と新しいメタデータのブロック番号（ログに出す） | 失敗しない |
| `read_patched` | `private static` | `ecc_lba`: ECC ブロックの先頭の物理 LBA。`patches`: 差し替えるブロック。`image`: 読み先（32 ブロック） | なし（`Result<void>`）。`read10()`で 2 回まで読み、`patches`で差し替える | 最後の`read10()`の`Error` |
| `patch_groups` | `private` | `session`: 記録のコマンド列。`groups`: ECC ブロックごとの、切り替える File Entry（`SwitchGroups`） | ECC ブロックごとの、書いた後の中身（`SwitchImages`）。`read_patched`で読んで差し替え、入れ終わった`SwitchGroup::entries`を ECC ブロックごとに手放す。`entry_blocks`は残す（`stop`が使う） | 読めなければ、何も切り替えずに`stop`してから、その`Error` |
| `open_integrity` | `private` | `session`/`request`: `commit()`のもの | なし（`Result<void>`）。`closing_`を空にし、`is_integrity_open_`でなければ LVID を Open で書いて立てる | `write_integrity`の`Error` |
| `closing_values` | `public` | `request`: 記録した要求（`TreeWriter::integrity_values()`は数と Next UniqueID だけを入れて渡す） | Close に書く`IntegrityValues`（要求の Next UniqueID と数、`free_space_`の空きと大きさ） | 失敗しない |
| `write_in_place` | `private const` | `lba`: 書く先頭の物理 LBA。`data`: 書くブロックの列 | なし（`Result<void>`）。`data`のブロックを ECC ブロックごとにまとめ、物理 LBA の昇順に`write_ecc_block`で書く | `write_ecc_block`の`Error`。その ECC ブロックで止める |
| `write_ecc_block` | `private const` | `ecc_lba`: ECC ブロックの先頭の物理 LBA。`patches`: 差し替えるブロック | なし（`Result<void>`）。ECC ブロックを`read10()`で 2 回まで読み、`patches`で差し替え、`observer_`の`before_overwrite()`に中身を渡してから`record_ecc_block`で書く | 2 回とも読めない（最後の`read10()`の`Error`）、`record_ecc_block`の`Error` |
| `record_ecc_blocks` | `private static` | `first_lba`: 先頭の ECC ブロックの物理 LBA。`image`: 連続する ECC ブロック全体 | 書けたら無し。`max_transfer_blocks()`ごとに`write12()`と`SYNCHRONIZE CACHE`で 1 回書き、失敗したら ECC ブロックごとに`record_ecc_block`で記録し直す | 書けなかった ECC ブロックの LBA と`record_ecc_block`の`Error`（`EccWriteFailure`） |
| `record_ecc_block` | `private static` | `ecc_lba`: 同上。`image`: ECC ブロック全体（32 ブロック） | なし（`Result<void>`）。`write12()`と`synchronize_cache()`を 2 回まで試す。2 回とも失敗したら`synchronize_cache()`（結果は見ない）の後に`read10_from_medium()`で媒体から読み直し、`image`と同じなら成功 | 読み直した内容が`image`と違うか読めない（最後の`write12()`か`synchronize_cache()`の`Error`） |
| `write_recovered_blocks` | `private static` | `session`: 記録するコマンド列 | なし（`Result<void>`）。復旧した中身の表の先頭の ECC ブロックを 1 つ写して`record_ecc_block`で書き、書けたら表から除くことを、表が空になるまで繰り返す | 最初に失敗した書き込みの`Error`。残りは表に残る |
| `stop` | `private` | `ecc_lba`: 書けなかった ECC ブロック。`entry_blocks`: 書こうとした File Entry の位置。`error`: 理由 | なし（`void`）。使っている ECC ブロックを書けなかったときか、切り替える ECC ブロックを読めなかったときに呼ぶ。`is_stopped_`を立て、ERROR のログに`ecc_lba`・`error`の種類・`entry_blocks`を出す | 失敗しない |
| `notify_overwrite` | `private` | `images`: 上書きする ECC ブロックの位置と中身 | なし（`void`）。`observer_`があれば`before_overwrite()`を呼ぶ | 失敗しない |
| `notify_switch` | `private` | `images`: `patch_groups`の結果 | なし（`void`）。切り替えるすべての ECC ブロックを、`notify_overwrite`に 1 回で渡す | 失敗しない |
| `notify_commit` | `private` | なし | なし（`void`）。`observer_`があれば、記録済みのブロックの数と残った候補を渡して`after_commit()`を呼ぶ | 失敗しない |
| `extend_metadata_file` | `private` | `session`: 同上。`placement`: 置き終えた配置 | なし（`Result<void>`）。`Placement::added`が空なら何もしない。`plan_extension`で書き直す内容を決め、ディスクへの記録を`record_extension`に 1 回だけ任せる。Metadata Bitmap を移したら`FreeSpace::metadata_bitmap_lba`・`metadata_bitmap_blocks`を新しい表の位置とブロック数にし、古い表のブロックを Physical Partition の空きに戻して`write_unallocated_bits`で書く。移すときは、`record_extension`の前に古い表のブロックを候補に足す。書く内容を決められなければ`withdraw`する。`record_extension`か古い表のビットの書き込みが失敗したら`is_stopped_`を立てる | `plan_extension`・`record_extension`・`write_unallocated_bits`の`Error` |
| `allocate_extension` | `private` | `ecc_blocks`: 続けて足す数。`includes_avoided`: 印のある場所も使うか | `allocate_adjacent`で Physical Partition から割り当てた 1 つの範囲 | 取れなければ空 |
| `gather_extension` | `private` | `includes_avoided`: 同上 | 割り当てた範囲の列（合わせて 16 ECC ブロックまで）。`FreeSpaceMap::allocate_scattered()`で`data_window`、`front_window`の順に集める | `FreeSpace::metadata_alignment_blocks`が 32 を超えるか、空いている ECC ブロックが無ければ空 |
| `data_window` / `front_window` | `private` | なし | データの範囲（`data_start_block`から partition の終わり）と、その前（partition の先頭から`data_start_block`）。どちらも`kForward` | 失敗しない |
| `allocate_in_track` | `private` | `session`: 同上。`tracks`: `TrackSpace`。`ecc_blocks`: 要る ECC ブロックの数。`use`: 割り当て先の使い道 | 割り当てた連続（`Allocated`）。`confirm_nwa(kMetadata)`の後の`tracks.allocate(kMetadata)`の`TrackRun`について、`kMetadataFile`なら、`pending_`の最後の区間の次（無ければ`free_space_.metadata`の最後の次）のブロック番号に置き、`pending_`に足す。`kDescriptor`なら、`pending_`に足さず、`TrackRun`の LBA から`partition_start`を引いた Physical Partition のブロック番号を`first_block`にする | `confirm_nwa`・`TrackSpace::allocate`の`Error` |
| `extend_with_pending` | `private` | `session`: 同上 | なし（`Result<void>`）。`pending_`の区間で Metadata File を伸ばす。`plan_extension`・`record_extension`の後、`pending_`を`free_space_.metadata`へ足して使用中にする | `plan_extension`・`record_extension`の`Error`。`record_extension`の失敗は`is_stopped_`を立てる |
| `record_write_once` | `private` | `session`/`tracks`/`request`: 同上 | 作った File Entry の位置。`load`、`overwrite_before_appending`、`place_all`、`write_runs`、`extend_with_pending`、`load_overwrites`、`write_overwrites`の順 | 各段階の`Error` |
| `overwrite_before_appending` | `private` | `session`/`tracks`/`request`: 同上 | なし（`Result<void>`）。`open_integrity`を呼び、`FreeSpace::should_rebuild_metadata_copy`が真なら`rebuild_metadata_copy`を呼び、最後に`tracks`を`refresh()`する。上書きのコピーがどのトラックの NWA を進めたかを決めず、追記の位置を割り当てる前に読み直すためである | `open_integrity`・`rebuild_metadata_copy`・`refresh()`の`Error` |
| `commit_write_once` | `private` | `session`/`tracks`/`request`: 同上 | 作った File Entry の位置。`refresh_stale_tracks()`を呼び、`record_write_once`を呼び、成功も失敗も`pending_`を空にして`refresh()`し、`free_blocks_`を更新する（`refresh()`の失敗は`is_track_stale_`を立てる） | `refresh_stale_tracks()`の`Error`（記録の前）、`record_write_once`の`Error` |
| `targets_of` | `-`（匿名名前空間） | `layout`/`data_start_block`: `commit_targets_of`と同じ。`is_bitmap_required`: Metadata Bitmap File の ICB を必須とするか | `CommitTargets`。`commit_targets_of`・`write_once_targets_of`の共通の処理 | 必要なものが無ければ`std::nullopt` |
| `plan_extension` | `private` | `added`: 足した範囲の列（先頭のブロック番号・ブロック数）。`grown`: 伸ばした後の Metadata Partition の空き | 書く内容（`ExtensionPlan`）。Metadata File の Extended File Entry を`read_entry`で読み、Physical Partition の中の連鎖を`extension_chain`で読み、Allocation Descriptor の列（`descriptors_in`）に足した領域を入れ（`add_extension`）、Extended File Entry と各 AED の Allocation Descriptor の数とともに`plan_descriptors`（`session`を渡す）へ渡して書き戻す形を決める。伸ばした Metadata Bitmap（追記型は無いので確かめない）が`FreeSpace::metadata_bitmap_blocks`に入らなければ、収まる ECC ブロックを割り当て（`allocate_descriptor_area`）、表のブロックより後ろを Physical Partition の空きに戻し、`ExtensionPlan::allocated`の最後の範囲と`bitmap_region`を表のブロック数にする。ディスクには書かない | `read_entry`・`extension_chain`の`Error`、Allocation Descriptor が`short_ad`でも`long_ad`でもない（`kUnsupportedFormat`）、長さ 0 の項目の後ろの AED にも Allocation Descriptor がある（入れ物ごとの数の和が列の数と合わない。`kUnsupportedFormat`）、`plan_descriptors`の`Error`、移す先を割り当てられない（`kNoSpace`）。それまでの割り当ては`release_plan`で空きに戻す |
| `plan_descriptors` | `private` | `session`: 同上。`plan`: 書く内容（`ExtensionPlan::aeds`に AED を積む）。`entry`: 今の Extended File Entry。`descriptors`: 書く Allocation Descriptor の列。`chain`: 今の連鎖のブロック。`counts`: 今の Extended File Entry と各 AED の Allocation Descriptor の数。`added_blocks`: 足したブロックの数 | なし（`Result<void>`）。`items_for_new_aed`で`counts`を直し、新しい AED に入れる数を、AED 1 つに入る数 − 1 個ずつに分け、AED ごとに`allocate_aed`で ECC ブロックを 1 つ取ってその先頭に置く。Extended File Entry と各 AED に`counts`の数だけ前から Allocation Descriptor を入れ、続く AED があれば最後に継続を入れる（AED は`metadata_aed`）。Extended File Entry は`finish_entry`で Information Length と Logical Blocks Recorded を `added_blocks`ブロック分増やす | Extended File Entry に Allocation Descriptor が 1 つも入らない（`kNoSpace`）、`allocate_aed`の`Error` |
| `allocate_aed` | `private` | `session`: 同上。`plan`: 書く内容（BD-RE の割り当てを`ExtensionPlan::allocated`に積む） | AED の 1 ECC ブロック（`Allocated`。`first_block`は Physical Partition のブロック番号）。追記型は`allocate_in_track(kDescriptor)`で取る。BD-RE は`allocate_descriptor_area`で取り、`first_lba`は`partition_start`に`first_block`を足した値 | 追記型は`allocate_in_track`の`Error`。BD-RE は取れない（`kNoSpace`） |
| `allocate_descriptor_area` | `private` | `plan`: 書く内容（割り当てを`ExtensionPlan::allocated`に積む）。`ecc_blocks`: 連続して要る ECC ブロックの数 | `data_window`、取れなければ`front_window`から割り当てた先頭のブロック。印のある場所を除いて探し、取れなければ含めて探す | 取れなければ`std::nullopt` |
| `release_plan` | `private` | `plan`: 書く内容 | なし（`void`）。`ExtensionPlan::allocated`を Physical Partition の空きに戻す | 失敗しない |
| `record_bitmap` | `private` | `plan`/`grown`: 同上 | なし（`Result<void>`）。移さないなら`write_metadata_bitmap`で書く。移すなら`record_moved_bitmap`で書く。どちらの後も`patch_bitmap_file_entry`を呼ぶ | 各書き込みの`Error` |
| `record_moved_bitmap` | `private` | `region`: 移す先の表のブロック。`grown`: 同上 | なし（`Result<void>`）。Tag Location を新しい領域の先頭にした Space Bitmap Descriptor を、表のブロックを含む ECC ブロックごとに`record_ecc_block`で書く。書く前に、`recorded_metadata_`と比べて新しく使用中になるブロックを`add_candidates`し、書けたら`recorded_metadata_`を差し替える | `record_ecc_block`の`Error` |
| `record_aeds` | `private` | `plan`: 書く内容 | なし（`Result<void>`）。新しい AED（ECC ブロックの全体を`record_ecc_block`で）をすべて書いてから、今の AED を`write_in_place`で書く | 各書き込みの`Error` |
| `record_extension` | `private` | `plan`: 書く内容。`grown`: 伸ばした後の Metadata Partition の空き | なし（`Result<void>`）。「設計上の要点」の Metadata File を伸ばす手順のうち、ディスクへの記録。Unallocated Space Bitmap（`ExtensionPlan::added`と`allocated`）、`record_bitmap`（この 2 つは追記型は行わない）、`record_aeds`、Metadata File の Extended File Entry（`write_in_place`）、Mirror（`write_entry_copy`）の順 | 各書き込みの`Error` |
| `write_entry_copy` | `private` | `source`: 正とする側の Extended File Entry のブロック。`target`: 書く側 | なし（`Result<void>`）。`source`を写し、Tag Location を`target`の位置（`metadata_file_block`か`metadata_mirror_block`）に、File Type を`target`のもの（Metadata File 250、Mirror 251）にして Tag を入れ直し、`target`の位置へ`write_in_place`で書く | `write_in_place`の`Error` |
| `rebuild_metadata_copy` | `private` | `session`: 同上 | なし（`Result<void>`）。`FreeSpace::should_rebuild_metadata_copy`が偽なら何もしない。真なら正とする側（`FreeSpace::metadata_source`）の Extended File Entry を`read_entry`で読み、そのブロックに`restamp`をかけてもう一方へ`write_entry_copy`で書く。`restamp`でバイト列が変わったら正とする側へも同じブロックを書き（両者の違いを Tag Location と File Type だけに保つため）、成功したら欄を下ろす | `read_entry`・`write_entry_copy`の`Error`。欄は下ろさない（次の記録で作り直す） |
| `write_unallocated_bits` | `private` | `ranges`: ビットが変わったブロックの範囲 | なし（`Result<void>`）。Unallocated Space Bitmap のうち`ranges`のビットを持つブロックを、今の空きから作り（`physical_bitmap_update`）、`load_bitmap`で読んでから`write_updates`で書く | `load_bitmap`・`write_updates`の`Error` |
| `bits_in` | `-`（匿名名前空間） | `first`/`last`: 同上。`block_count`: partition のブロック数 | descriptor のそのブロックが持つビットに当たる、partition の中のブロックの範囲 | 失敗しない |
| `write_metadata_bitmap` | `private` | `map`: 書く空き | なし（`Result<void>`）。Metadata Bitmap の全体を`map`から作り（`metadata_bitmap_update`）、`load_bitmap`で読んでから`write_updates`で書く | 同上 |
| `metadata_bitmap_update` | `private` | `map`: 書く空き | Metadata Bitmap の全体の書く内容（`BitmapUpdate`） | 失敗しない |
| `physical_bitmap_update` | `private` | `ranges`: ビットを書くブロック | Unallocated Space Bitmap のうち、`ranges`のビットを持つブロックの書く内容 | 失敗しない |
| `load_bitmap` / `load_bitmaps` | `private` | `images`: 読んだ中身の積み先。`update`: 書く内容。`physical`: 1 回の記録で書く、Physical Partition のブロックのすべて | なし（`Result<void>`）。書くブロックを含む ECC ブロックのうち、まだ読んでいないものを`read_patched`で読む | Metadata Bitmap が今の領域（`FreeSpace::metadata_bitmap_blocks`）に入らなければ`kNoSpace`。読めないときの`Error` |
| `write_bitmaps` | `private` | `images`: `load_bitmaps`で読んだ中身。`physical`: ビットを書くブロック | なし（`Result<void>`）。Metadata Bitmap の全体と、Unallocated Space Bitmap のうち`physical`のビットを持つブロックを、今の空きから作って`write_updates`で書く | `write_updates`の`Error` |
| `write_updates` | `private` | `images`: 読んだ中身。書く中身に替える。`metadata`/`unallocated`: 2 つの Space Bitmap の書く内容（書かなければ空） | なし（`Result<void>`）。`RecordedBitmap`との差を候補に足し、書く ECC ブロックを 1 回で`notify_overwrite`に渡してから`record_ecc_block`で書く。成功したら`RecordedBitmap`に入れ、空きになった分を候補から除く | `record_ecc_block`の`Error`。`RecordedBitmap`は変えない |
| `change_of` / `assign_bitmap` | `private static` | `recorded`: ディスクにある Space Bitmap。`update`: 書く内容 | 書くブロックについての差（`BitmapChange`）／なし（`void`。`recorded`に入れる） | 失敗しない |
| `patch_bitmap` | `private static` | `images`/`update`: 同上 | 中身を変えた ECC ブロックの先頭の LBA | 失敗しない |
| `patch_bitmap_file_entry` | `private` | `descriptor_bytes`: Space Bitmap Descriptor の大きさ。`first_block`: 移した先の領域の先頭（移さなければ無し） | なし（`Result<void>`）。`read_entry`で読み、Metadata Bitmap File の Information Length・Object Size・最初の Allocation Descriptor の長さを書き直して`write_in_place`で書く。移したら、最初の Allocation Descriptor の位置も書き直し、Length of Allocation Descriptors を Allocation Descriptor 1 つにしてその後ろをゼロにする（ほかのソフトが記録した複数の Allocation Descriptor を 1 つにする） | `read_entry`・`write_in_place`の`Error`、Allocation Descriptor が無い（`kCorruptExtentList`） |
| `write_integrity` | `private` | `integrity_type`: Open か Close。`values`: 入れる値 | なし（`Result<void>`）。LVID を`read_verified`で読み、Recording Date and Time を`to_timestamp(今の時刻, utc_offset_minutes_)`にし、Integrity Type・Next UniqueID（`values`にあるときだけ）・Implementation Identifier（rurifs のもの）を入れ、Close なら（追記型は Free Space Table を書かず）Free Space Table・Metadata Partition の Size Table・ファイル数・ディレクトリ数も入れて、同じ位置へ`write_in_place`で書く | `read_verified`・`write_in_place`の`Error`、LVID でない（`kUnknownDescriptor`）、partition の数が足りない・Implementation Use が 46 バイトより短い（`kUnsupportedFormat`） |
| `released_by` | `private` | `loaded`: 読み込んだもの。`placement`: 今回の配置。`request`: その要求 | 切り替えた後に空きに戻すブロック。Metadata Partition は、今回割り当てた ECC ブロックのうち何も置かなかったブロック（`Placement::unused`と、最後の run の残り）と、置き換えた Extended Attribute ICB のブロック（`Placement::released_attributes`）と、書き直したディレクトリの今の内容（`add_released_content`。一部の置き換えでは置き換えたブロックの古い位置だけ）と、ファイルの今の Allocation Extent Descriptor（`FileSource::extension_blocks`）と、除いたノードのブロック（`RemovedSource::blocks`）。Physical Partition は、`FileRewrite::released`・`CommitRequest::unused_data`・`RemovedEntry::released` | 失敗しない |
| `add_released_content` | `private` | `released`: 積み先。`source`: ディレクトリ | なし（`void`）。`Source::partial`があれば、置き換えた今のブロック（`PartialContent::replaced`）と`Source::extension_blocks`を積む。無ければ、今の File Entry の`short_ad`・`long_ad`が指す内容のエクステント（`content_extents`）と、`Source::chained_extents`と、`Source::extension_blocks`を積む | 失敗しない |
| `release` | `private` | `released`: 空きに戻すブロック | なし（`void`）。RAM の 2 つの空き領域へ戻す | 失敗しない |
| `orphaned_blocks` | `private static` | `loaded`/`request`: 同上 | `CommitRequest::orphaned`のノードの、Metadata Partition のブロック（`Loaded::orphaned`）とデータのブロック（`RemovedEntry::released`）。切り替えの前に候補に足す | 失敗しない |
| `add_candidates` | `private` | `added`: 足す候補 | なし（`void`）。長さ 0 の範囲を除き、残らなければ何もしない。`candidates_`に足し、`observer_`の`before_reclaimable()`を呼ぶ | 失敗しない |
| `bitmap_in` | `-`（匿名名前空間） | `descriptor`: Space Bitmap Descriptor | ビット列の部分 | 失敗しない |
| `descriptor_block_of` | `-`（匿名名前空間） | `block`: partition の中のブロック番号 | そのビットを持つブロックの、Space Bitmap Descriptor の中の番号 | 失敗しない |
| `append_extents` | `-`（匿名名前空間） | `ranges`: 積み先。`extents`: Metadata Partition の中の範囲 | なし（`void`）。`BlockRange`にして積む | 失敗しない |
| `used_in` | `-`（匿名名前空間） | `map`: 空き領域。`ranges`: ブロックの範囲 | `ranges`のうち、`map`の中にあって使用中のブロックの範囲 | 失敗しない |
| `seal` / `reseal` | `-`（匿名名前空間） | `descriptor`: descriptor の先頭。`size`: 大きさ | なし（`void`）。Tag Serial Number を 0 にし、Descriptor CRC Length・Descriptor CRC・Tag Checksum を入れ直す。`reseal`は大きさを変えない | 失敗しない |
| `layout_of` / `allocation_offset` / `allocation_length` | `-`（匿名名前空間） | `block`: File Entry か Extended File Entry | 2 つで位置が違う欄の位置（`EntryLayout`）、Allocation Descriptor の領域の位置と長さ | 失敗しない |
| `continuation_in` | `-`（匿名名前空間） | `descriptors`: Allocation Descriptor の列。`entry_size`: 1 項目の長さ。`default_reference`: `short_ad`の継続が指す partition | 列の中の継続（種別 3）が指す位置。無ければ`std::nullopt` | 失敗しない |
| `descriptor_size_of` / `entry_descriptors` | `-`（匿名名前空間） | `block`: File Entry か Extended File Entry | Allocation Descriptor 1 項目の長さ（`short_ad`・`long_ad`でなければ 0）/ Allocation Descriptor の領域 | 失敗しない |
| `descriptors_in` | `-`（匿名名前空間） | `descriptors`: Allocation Descriptor の列のバイト列。`entry_size`: 1 項目の長さ | 1 項目ずつのバイト列。継続は除き、長さ 0 の項目で終える | 失敗しない |
| `add_extension` | `-`（匿名名前空間） | `descriptors`: Metadata File の Allocation Descriptor の列。`first_block`/`block_count`: 足した領域の先頭とブロック数。`entry_size`/`physical_reference`: 足す項目の種類と`long_ad`の partition | なし（`void`）。最後の項目が足した領域の直前で終わり、長さが 2^30 − 1 バイトを超えなければ長さを増やし、そうでなければ同じ種類の項目を足す | 失敗しない |
| `put_continuation` | `-`（匿名名前空間） | `out`: 1 項目の書き込み先（長さで`short_ad`か`long_ad`か決める）。`block`/`reference`: 指す位置 | なし（`void`）。継続（種別 3、長さ 2048）を書く | 失敗しない |
| `metadata_aed` | `-`（匿名名前空間） | `items`: 入れる項目（0 個でもよい）。`entry_size`: 1 項目の長さ（継続の長さ）。`block`: 置く位置。`following`: 次の AED（無ければ最後）。`reference`: `long_ad`の継続の partition | Metadata File の Allocation Extent Descriptor 1 ブロック（Tag Identifier 258、Tag Location は`block`、Previous Allocation Extent Location は 0）。`following`があれば最後に継続を入れる | 失敗しない |
| `items_for_new_aed` | `-`（匿名名前空間） | `counts`: Extended File Entry と各 AED の Allocation Descriptor の数（直す）。`added`: 足した Allocation Descriptor の数。`entry_capacity`: Extended File Entry に入る数。`per_aed`: AED 1 つに入る数 | 新しい AED に入れる数の合計。`added`が 0 か、最後の入れ物の数に`added`を足しても入る数 − 1 以下なら、そこへ`added`を足して 0 を返す。そうでなければ最後の入れ物を入る数 − 1 個にし、あふれた数と`added`の和を返す | 失敗しない |
| `put_long_ad` | `-`（匿名名前空間） | `out`/`entry`: 書き込み先と位置。`length_and_kind`/`block`/`reference`: 入れる値 | なし（`void`）。`long_ad`を 1 つ書く | 失敗しない |
| `length_and_kind` | `-`（匿名名前空間） | `extent`: エクステント | 長さの欄の値（上位 2 ビットが種別） | 失敗しない |
| `on_disc_extents` | `-`（匿名名前空間） | `extents`: ファイルのエクステント。`information_length`: Information Length | Allocation Descriptor にするエクステントの列。Information Length をまたぐエクステントの長さを Information Length までに切り、またぐものが種別 1 で Information Length を切り上げたブロックより後ろにも続けば、その残りを種別 1 として後ろに置く。ほかはそのまま | 失敗しない |
| `finish_entry` | `-`（匿名名前空間） | `block`/`layout`: 同上。`information_length`/`blocks_recorded`/`length_of_allocation`: 入れる値。`utc_offset_minutes`: 日時の TimeZone | なし（`void`）。`restamp`で日時を書き直し、Information Length（Extended File Entry は Object Size も）・Logical Blocks Recorded・Length of Allocation Descriptors を入れ、`seal`する | 失敗しない |
| `restamp` | `-`（匿名名前空間） | `block`: File Entry か Extended File Entry。`utc_offset_minutes`: 日時の TimeZone | なし（`void`）。`time_offsets_of`の日時の欄（生成日時は Extended File Entry だけ）ごとに`restamp_at`を呼ぶ | 失敗しない |
| `restamp_at` | `-`（匿名名前空間） | `block`: 同上。`offset`: 日時の欄の位置。`utc_offset_minutes`: 同上 | なし（`void`）。`has_out_of_range_fields`と`has_out_of_range_timezone`がどちらも偽なら、欄を`to_timestamp(to_time_point(欄), utc_offset_minutes)`で書き直す | 失敗しない |
| `time_offsets_of` | `-`（匿名名前空間） | `block`: File Entry か Extended File Entry | 日時の欄の位置（`TimeOffsets`）。File Entry はアクセス 72・更新 84・属性変更 96、Extended File Entry はアクセス 80・更新 92・生成 104・属性変更 116 | 失敗しない |
| `put_times` | `-`（匿名名前空間） | `block`: 同上。`times`: 書く日時。`utc_offset_minutes`: 同上 | なし（`void`）。アクセス・更新・属性変更日時ごとに`put_time`を呼ぶ | 失敗しない |
| `put_time` | `-`（匿名名前空間） | `block`/`offset`: 欄。`time`: 書く時点。`is_invalid`: `*_invalid`。`utc_offset_minutes`: 同上 | なし（`void`）。`is_invalid`が偽で、今の欄が表す時点（`to_time_point(timestamp_at(…))`）と`time`が違うときだけ`to_timestamp`で書く。変わらない日時は`restamp`に任せ、範囲外ならバイト列を保つ | 失敗しない |
| `timestamp_at` / `put_timestamp` | `-`（匿名名前空間） | `block`: descriptor。`offset`: 日時の欄の位置。`stamp`: 書く値 | 欄の 12 バイトを`Timestamp`として読む / 書く | 失敗しない |
| `encode_identifiers` / `encode_identifier` | `-`（匿名名前空間） | `directory`: ディレクトリの内容。`locations`: 作る File Entry の位置 | 親を指す FID を先頭にした FID の列（`DescriptorWriter::write()`）。位置は今の値で書き、`created`・`parent_created`があれば`locations`の位置で書く | 名前を書き出せない、ICB が (0, 0) のとき`DescriptorWriter`の`Error` |
| `content_extents` | `private` | `descriptors`: Allocation Descriptor の列のバイト列。`entry_size`: 1 項目の長さ（0 なら空を返す）。`default_reference`: `short_ad`が指す partition | 列の`short_ad`・`long_ad`が指す、Metadata Partition の中の記録済み・割付け済みのエクステント（`add_released_content`と`store_node`と`removed_source_of`と`load_attribute_icb`が使う）。継続は、連鎖を読む側が辿る | 失敗しない |
| `resolved` | `-`（匿名名前空間） | `icb`: 要求の位置。`created`: 添字。`locations`: 作る File Entry の位置 | 添字があればその位置、無ければ`icb` | 失敗しない |
| `template_entry` | `-`（匿名名前空間） | `entry`: 作るもの。`block`: 置くブロック。`utc_offset_minutes`: 日時の TimeZone | 作るものの Extended File Entry（`DescriptorWriter::write()`）。Tag Location は`block`、ICB Tag は Strategy Type 4・Maximum Number of Entries 1・File Type（`file_type_of`）・Allocation Descriptor の種類（`long_ad`。シンボリックリンクは embedded）、uid・gid・Permissions（`udf_permissions_of(mode)`）、File Link Count、アクセス・更新・生成・属性変更日時（`to_timestamp`）、Checkpoint 1、rurifs の Implementation Identifier、UniqueID。シンボリックリンクは`encode_pathname(symlink_target)`を embedded data にし、Information Length と Object Size をその長さにする | `encode_pathname()`の`Error`、`DescriptorWriter::write()`の`Error` |
| `file_type_of` | `-`（匿名名前空間） | `kind`: 種類 | File Type（ファイル 5、ディレクトリ 4、シンボリックリンク 12） | 失敗しない |
| `put_link_count` | `-`（匿名名前空間） | `block`: File Entry か Extended File Entry。`link_count`: 書く値 | なし（`void`）。File Link Count（48 バイト目）を書く | 失敗しない |
| `characteristics_of` | `-`（匿名名前空間） | `record`: エントリ | File Characteristics（ディレクトリ・隠し） | 失敗しない |
| `space_bitmap_descriptor` | `-`（匿名名前空間） | `tag_location`: 位置。`map`: 空き | Space Bitmap Descriptor（Descriptor CRC Length は 8）を論理ブロックの倍数へ埋めたバイト列 | 失敗しない |
| `is_embeddable` | `-`（匿名名前空間） | `block`: File Entry。`content_bytes`: 内容の長さ | Extended Attributes の後ろに内容が収まれば`true` | 失敗しない |
| `le16_at` / `le32_at` / `le64_at` / `put_le` / `put_entity` / `blocks_of` / `tag_at` / `failure` / `rurifs_implementation` | `-`（匿名名前空間） | - | リトルエンディアンの読み書き、Entity Identifier の書き込み、ブロック数への切り上げ、Tag Location だけを持つ Tag、`Error`の組み立て、rurifs の Implementation Identifier | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `DirectoryRecord::name` / `icb` / `unique_id` / `is_directory` / `is_hidden` | `public` | 名前、指す ICB の今の位置、FID に書く UDF Unique ID、File Characteristics のディレクトリと隠し |
| `DirectoryRewrite::icb` / `parent` / `parent_unique_id` / `entries` | `public` | ディレクトリの ICB の今の位置、親の ICB の今の位置（ルートは自分）、親を指す FID に書く UDF Unique ID、エントリ |
| `DirectoryRecord::created` | `public` | あれば`icb`の代わりに、`CommitRequest::created`のその添字の File Entry を指す |
| `DirectoryRewrite::created` / `parent_created` | `public` | あれば作るディレクトリ（`icb`を見ない）と、作る File Entry を親として指すときの添字 |
| `DirectoryRewrite::link_count` / `switches_first` | `public` | あれば書く File Link Count と、ほかより先に切り替えるか（異なるディレクトリ間の`rename`の移動先） |
| `FileRewrite::created` / `link_count` | `public` | あれば作るファイル（`icb`を見ない）と、書く File Link Count |
| `CreatedEntry::kind` / `unique_id` / `owner` / `times` / `link_count` / `symlink_target` | `public` | 作るものの種類、UniqueID、許可と所有者、4 つの日時、File Link Count、シンボリックリンクのリンク先 |
| `EntryRewrite::icb` / `owner` / `times` / `link_count` | `public` | エクステントの列を書き直さない File Entry の位置と、書く許可と所有者・日時・File Link Count |
| `RemovedEntry::icb` / `is_directory` / `released` | `public` | 木から除いたノードの File Entry の位置（持たなければ無し）、ディレクトリか、空きに戻すデータのブロック |
| `CommitRequest::created` / `entries` / `removed` | `public` | 作る File Entry、エクステントの列を書き直さない File Entry、木から除いたノード |
| `CommitRequest::orphaned` | `public` | 記録するバージョンでリンク数が 0 で、File Entry を残すノード（開いたまま名前を除いたもの）。`released`にはデータのブロックを入れる。空きには戻さず、候補に足す |
| `Source::link_count` / `created` / `switches_first` | `private` | `DirectoryRewrite`から写した値 |
| `EntrySource::lba` / `block` | `private` | エクステントの列を書き直さない File Entry の物理 LBA と、読んだブロック |
| `Source::attribute_blocks` / `FileSource::attribute_blocks` / `EntrySource::attribute_blocks` | `private` | 置き換える今の Extended Attribute ICB のブロック（置き換えなければ空） |
| `NodeRead::kind` / `index` / `icb` / `lba` / `frees_attributes` | `private` | 読む File Entry の種類、要求の中の番号、位置と物理 LBA、今の Extended Attribute ICB を空きに戻すか |
| `NodeRead::block` / `attribute_blocks` / `walk` / `old_content` | `private` | 読んだブロック、今の Extended Attribute ICB のブロック、連鎖、ディレクトリの今の内容 |
| `ChainWalk::entry_size` / `next` / `chain` | `private` | Allocation Descriptor 1 項目の長さ、次に読む AED の位置、それまでに集めた連鎖 |
| `Placement::added` / `unextended` | `private` | Metadata File に足した、まだ記録していない Physical Partition の範囲と、足す前の Metadata Partition の空き（足していなければ値が無い） |
| `RemovedSource::blocks` | `private` | 除いたノードの、空きに戻す Metadata Partition のブロック |
| `FileSource::created` | `private` | 作るファイルなら添字 |
| `Loaded::directories` / `files` / `entries` / `removed` / `orphaned` | `private` | 手順 1 で読んだもの（作るものは添字だけを持つ） |
| `AttributeChange::embedded` / `icb` | `public` | File Entry の Extended Attributes 欄と Extended Attribute ICB の内容の、新しいバイト列。値が無ければ今のまま。`icb`が空なら ICB を無くす |
| `DirectoryRewrite::attributes` / `FileRewrite::attributes` / `EntryRewrite::attributes` / `CreatedEntry::attributes` | `public` | Extended Attributes Space の変更（`TreeWriter`が、記録済みのノードは違う側だけを、作るものは空でない側を入れる） |
| `PlacedPiece::first_block` / `run` / `bytes` | `private` | Extended Attribute ICB の内容の断片の、Metadata Partition の先頭のブロック番号・置いた run の番号・バイト数 |
| `Placement::released_attributes` | `private` | 置き換えた Extended Attribute ICB の Extended File Entry と内容のブロック。切り替えた後に空きに戻す |
| `Placement::created_runs` / `created_entries` | `private` | 作る File Entry を置く run の番号と、書く内容（`template_entry`の結果を、ディレクトリとファイルは`make_entry`・`make_file_entry`の結果で置き換える） |
| `DirectoryRewrite::owner` / `times` | `public` | ディレクトリの File Entry に書く許可・所有者・グループと日時。無ければ今の値のまま（`times`が無くても`restamp`は日時を記録し直す） |
| `OwnerAttributes::mode` / `uid` / `gid` | `public` | `st_mode`（rwx だけを使う）・所有者・グループ。`TreeWriter`はノードの値を入れる |
| `FileRewrite::owner` | `public` | ファイルの File Entry に書く許可・所有者・グループ。無ければ今の値のまま |
| `Source::owner` / `times` | `private` | `DirectoryRewrite`から写した、書く許可・所有者・グループと日時 |
| `CommitRequest::directories` | `public` | 書き直すディレクトリ（`TreeWriter`は、最後に記録したバージョンとノードが違うディレクトリだけを入れる） |
| `CommitRequest::files` | `public` | 書き直すファイル（`TreeWriter`は、最後に記録したバージョンとノードが違う、エクステントの列を持つ通常のファイルだけを入れる） |
| `CommitRequest::next_unique_id` / `file_count` / `directory_count` | `public` | LVID に書く値。`next_unique_id`が無ければ LVID の今の値のまま |
| `CommitRequest::unused_data` | `public` | 今回データに割り当てた ECC ブロック（`allocate_data`）のうち、記録するどのエクステントも占めないブロック（`TreeWriter`が集める）。どのバージョンからも指されないので、この記録で空きに戻す |
| `CommitRequest::fills_gaps` / `max_gap_writes` | `public` | この記録で、使っている ECC ブロックの空いたブロックに新しいメタデータを入れるかと、半分以上空いた ECC ブロックへの`WRITE(12)`の数の上限。`Flusher`が決める（functional-design-fs.md「1 回の記録の上限」） |
| `CommitRequest::fresh_blocks` / `spare_ecc_blocks` | `public` | 全体が空いた ECC ブロックに置くブロックの数の見込みと、空きを残したまま Metadata File を伸ばすのに使ってよい ECC ブロックの数。`Flusher`が決める |
| `DataArea::physical` / `first_ecc_block` / `block_count` | `public` | Physical Partition の Partition Reference Number、物理 LBA が ECC ブロックの先頭になる最小のブロック番号、ブロック数 |
| `FileRewrite::icb` / `extents` / `information_length` / `released` | `public` | File Entry の位置、書いた後のエクステントの列とサイズ、切り替えた後に空きに戻すデータのブロック |
| `FileRewrite::times` | `public` | File Entry に書くアクセス・更新・属性変更日時（ノードの日時）。`*_invalid`が真の日時と、今の欄と時点が同じ日時は書かない（後者は`restamp`が扱う） |
| `FileSource::from` / `lba` / `block` / `extension_blocks` | `private` | File Entry の位置と物理 LBA、読んだブロック（`make_file_entry()`へ移すまで）、今の Allocation Extent Descriptor のブロック |
| `CommitRequest::allocated_data` | `public` | 手順 7 で Unallocated Space Bitmap のビットを書くデータのブロック（前の記録の後に割り当てた範囲。空きに戻したものを含む） |
| `is_integrity_open_` | `private` | このマウントで LVID を Open で書けたか。立っていれば`commit()`は LVID を書かない。`close_integrity()`が Close を書けたら下ろす |
| `IntegrityValues::next_unique_id` / `file_count` / `directory_count` / `physical_free_blocks` / `metadata_free_blocks` / `metadata_blocks` | `public` | LVID に入れる Next UniqueID・ファイル数・ディレクトリ数・partition ごとの空きと大きさ。Open では`next_unique_id`だけを使う |
| `SwitchedEntry::lba` / `block` | `private` | 切り替える File Entry の物理 LBA と、書き換えた後の 1 ブロック |
| `SwitchGroup::entries` / `entry_blocks` | `private` | 同じ ECC ブロックにある、切り替える File Entry（`patch_groups()`が手放す）と、その Metadata Partition のブロック番号 |
| `EccWriteFailure::ecc_lba` / `error` | `public` | まとめ書きで書けなかった ECC ブロックの物理 LBA と、その`Error` |
| `closing_` | `private` | Close に書く値（Next UniqueID、ファイル数、ディレクトリ数、partition ごとの空きと大きさ）。記録がすべての手順を終えたら入れ、次の記録がディスクに書き始める前に空にする |
| `candidates_` | `private` | 空きに戻す候補（BD-RE）。`DeviceSession`を持つスレッドだけが触る |
| `unwritten_release_` | `private` | `reclaim()`で空きに戻し、Space Bitmap に書いていない範囲 |
| `recorded_physical_` / `recorded_metadata_` | `private` | ディスクにある Unallocated Space Bitmap と Metadata Bitmap のビット列 |
| `observer_` | `private` | 上書きと追記を知らせる先（`OverwriteObserver`。ホスト側ジャーナル）。無ければ知らせない |
| `CommitTargets::integrity_lba` | `public` | LVID の物理 LBA |
| `CommitTargets::partition_start` / `physical_reference` / `metadata_reference` | `public` | Physical Partition の開始位置と、2 つの partition の Partition Reference Number |
| `CommitTargets::unallocated_space_bitmap_block` / `metadata_file_block` / `metadata_mirror_block` / `metadata_bitmap_file_block` | `public` | Physical Partition の中の、Unallocated Space Bitmap と 3 つの Extended File Entry の位置 |
| `CommitTargets::data_start_block` | `public` | データの範囲の先頭 |
| `CommitTargets::file_set_block` | `public` | File Set Descriptor がある Metadata Partition のブロック番号。Metadata Partition に無ければ値が無い |
| `targets_` / `free_space_` / `logger_` | `private` | 書き直す構造の位置、空き領域、WARNING・ERROR の出し先 |
| `utc_offset_minutes_` | `private` | 記録する日時の TimeZone（分）。`restamp`と`write_integrity`が使う |
| `data_write_mode_` | `private` | ファイルデータの書き方。`MountLifecycle`が、`data_write_mode_of()`の規則で決める（BD-R は VNR に対応すれば`kVnr`、BD-RE は Streaming に対応すれば`kStreaming`。`-o verify_data`なら`kVerified`） |
| `is_stopped_` | `private` | そのマウントで記録を止めたか。Metadata File を伸ばすディスクへの記録（`record_extension`）か、使っている ECC ブロックへの上書き（`write_overwrites`）が失敗したら立てる |
| `failed_to_load_` | `private` | `failed_to_load()`の値。`commit()`の始めに偽にし、書く前の読み出しが失敗したら真にする |
| `AllocationStep::allocated` / `added` | `private` | `allocate_step()`が割り当てた連続（無ければ値が無い）、Metadata File に足す範囲 |
| `tracks_` | `private` | 追記型のときの`TrackSpace`。持っていれば追記型 |
| `pending_` | `private` | 追記型で、`commit()`の中で割り当てて、まだ`free_space_.metadata`に足していない区間（先頭のブロック番号・ブロック数・物理 LBA） |
| `has_unconfirmed_data_` | `private` | 前に`SYNCHRONIZE CACHE`で確かめた後に、データを書いたか。書き出しのスレッドだけが触る |
| `has_lost_data_` | `private` | `synchronize_data()`を呼ぶまでに書いたデータのどれかが、失われたと分かったか。書き出しのスレッドだけが触る |
| `is_track_stale_` | `private` | 追記型で、`TrackSpace`の NWA がドライブとずれうるか（終わりの`refresh()`の失敗、ファイルデータの割り当てか書き込みの失敗、書き込みの記録し直し、書かなかった割り当ての破棄、復旧した中身の書き込み）。立っていれば、次の割り当て（`has_lost_data_`が真の間を除く）か記録の前に`refresh()`する |
| `free_blocks_` | `private` | 追記型で、`allocate_data()`のたびと`commit()`の最後の`refresh()`の後に`TrackSpace::free_blocks()`を写した値（`TrackSpace`は`DeviceSession`の外から呼ばないため） |
| `Allocated::first_block` / `first_lba` / `ecc_blocks` | `private` | 割り当てた連続の先頭のブロック番号・物理 LBA・ECC ブロックの数。`first_block`は、`allocate_ecc_blocks`が返すものは Metadata Partition のブロック番号、`allocate_aed`が返すものは Physical Partition のブロック番号 |
| `AreaUse` | `private` | `allocate_in_track`の割り当て先の使い道。`kMetadataFile`は Metadata File の領域、`kDescriptor`は Metadata File の領域に含めない Allocation Extent Descriptor |
| `Taken::first_block` / `blocks` / `run` | `private` | `take`が置いた先頭のブロック番号、ブロック数、run の番号 |
| `Run::is_shared` / `taken_mask` | `private` | 使っている ECC ブロック 1 つか、その中の取ったブロック（最下位のビットが`Run::first_block`） |
| `Placement::placer` / `order` / `shared` | `private` | 使っている ECC ブロックの空きから場所を選ぶもの、書き換える ECC ブロックを書く順番、使っている ECC ブロックの番号から run の番号への表 |
| `Placement::owners` / `created_owners` / `first` | `private` | 次に置くものを指す File Entry がある ECC ブロックの番号と、作るものごとのそれ、先に書く ECC ブロックの番号 |
| `FreshExtent::lba` / `bytes` | `private` | 全体が空いた ECC ブロックの、LBA が続く範囲の先頭と中身 |
| `BitmapUpdate::lba` / `descriptor` / `blocks` / `block_count` | `private` | Space Bitmap 1 つの先頭の LBA、Space Bitmap Descriptor の全体、そのうち書くブロックの番号、partition のブロック数 |
| `Placement::current_run` | `private` | 今の run（全体が空いた ECC ブロックに割り当てた最後のもの）の番号 |
| `unreadable_gaps_` | `private` | 読めなかったので、そのマウントでは候補にしない ECC ブロックの先頭のブロック番号。悪い場所を記録のたびに読んで待たないため |
| `filled_ecc_blocks_` | `private` | 使っている ECC ブロックの空いたブロックに入れて書いた ECC ブロックの数。書き出しのスレッドだけが触る |
| `Run::first_lba` | `private` | 割り当てた`Run`の先頭の物理 LBA。LBA が続く範囲だけを持つ |
| `Source::from` / `lba` / `block` / `identifiers` / `content_bytes` | `private` | File Entry の位置と物理 LBA、読んだブロック、書き出した FID、内容の長さ |
| `Source::old_content` / `partial` | `private` | 外に置いた今の内容（`read_old_content`）と、一部の置き換えで書く内容（`plan_partial`。無ければ全体の書き直し） |
| `OldContent::bytes` / `blocks` | `private` | 情報長までの今の内容と、内容のブロックごとの Metadata Partition のブロック番号 |
| `PartialContent::bytes` / `kept` / `resealed` / `replaced` | `private` | 新しい内容、ブロックごとの今の位置（値があれば置き換えない）、置き換えるブロックで始まる FID の位置、置き換える今のブロックの位置 |
| `MovedPiece::first_content_block` / `blocks` / `run` / `first_block` | `private` | 置き換えるブロックの連続の、内容の中の最初のブロックの番号とブロック数、置いた run の番号、Metadata Partition のブロック番号 |
| `FidSlot::offset` / `size` / `is_deleted` | `-`（匿名名前空間） | FID の内容の中の位置と長さ、Deleted ビットが立つか |
| `MergedIdentifiers::placed` / `deleted_bytes` | `-`（匿名名前空間） | 新しい内容の FID の位置と長さ、Deleted ビットが立つ FID の長さの合計 |
| `Run::first_block` / `data` | `private` | 連続して割り当てた ECC ブロックの先頭と、書く内容 |
| `Placement::runs` / `contents` / `entries` | `private` | run の列、ディレクトリごとの外に置く内容の置き場所（埋め込みなら断片が空）、ディレクトリごとの新しい File Entry（作るディレクトリは空。`created_entries`に入れる） |
| `ContentPlacement::extents` / `runs` / `in_entry` / `first_aed` / `moved` | `private` | 内容の断片（Metadata Partition の中。全体の書き直しではどれも 512 ブロックまで、一部の置き換えではLogical Block Number が続くブロックをまとめたもの）、断片ごとの run の番号（全体の書き直しだけ）、File Entry に入れる断片の数、入らない分を続ける最初の AED のブロック、置き換えるブロックの置き場所（一部の置き換えだけ） |
| `ExtensionChain::blocks` / `descriptors` / `item_counts` | `private` | Allocation Extent Descriptor の連鎖のブロック、各 AED の Allocation Descriptor をつなげたバイト列、AED ごとの継続を除く Allocation Descriptor の数 |
| `Source::extension_blocks` / `chained_extents` | `private` | 今の Allocation Extent Descriptor の連鎖のブロックと、連鎖が指す内容のエクステント |
| `AedWrite::block` / `is_new` / `data` | `private` | Metadata File の AED を書く Physical Partition の中の位置、新しく割り当てた ECC ブロックの先頭か、書く 1 ブロック |
| `ExtensionPlan::added` / `metadata_entry` / `aeds` / `allocated` / `bitmap_region` | `private` | 足した範囲の列、書く Metadata File の Extended File Entry、書く AED、書く内容を決めるときに割り当てた Physical Partition のブロック（Metadata Bitmap の領域は表のブロックだけ）、移す先の Metadata Bitmap の領域（表のブロック。移さなければ無し） |
| `Placement::file_entries` | `private` | `make_file_entry`が作った、ファイルごとの新しい File Entry（要求の順。作るファイルは空。`created_entries`に入れる） |
| `Placement::preferred` | `private` | 先に使う、Metadata Partition のブロックの範囲（使う順）。空なら、番号の小さい空きから使う |
| `Placement::unused` / `cursor` / `run_end` | `private` | 割り当てたが何も置かなかったブロックの範囲、今の run の次に使うブロックと終わり |
| `BlockPatch::lba` / `data` | `private` | その場で上書きするブロックの物理 LBA と内容 |

**依存関係**: `DeviceSession` / `MetadataReads` / `FreeSpace` / `OverwriteObserver` / `CandidateSet`・`RecordedBitmap` / `journal_key`（`with_journal_key()`） / `TrackSpace`（追記型のメタデータとファイルデータの割り当て） / `DescriptorFactory`（読んだ File Entry の検証） / `DescriptorWriter`（FID の書き出し） / `AllocationDescriptorReader::Limits`（AED の連鎖の上限。書き直すときに辿る数にも使う） / `crc_ccitt` / `Logger` / `FileExtent`（`FileRewrite`） / `xattr_space`（`stamp_attribute_header`・`attribute_icb_entry`。functional-design-udf-descriptor.md）

**設計上の要点**:
- **記録するファイルの AED の連鎖は、読み出し側の上限（`AllocationDescriptorReader::Limits::max_chain_length`）に収まる**。
  続きがある AED は 1 つに 125 個のエクステントを入れるので、エクステントの数が`kMaxExtentsPerFile`以下なら、連鎖は上限より短い。
  この関係を`src/udf/metadata_committer.cpp`の`static_assert`が表明する。超える連鎖を記録すると、読み出し側がその範囲を`EIO`にするためである
- **追記型（BD-R）で BD-RE と違う動き**（記録の順序と失敗の行き先は disc-layout「BD-R」が定める）:
  - `allocate_ecc_blocks`: `TrackSpace::allocate(kMetadata)`を呼び、返された範囲を`pending_`に足す。`TrackSpace`が求めたより少なく返したら、返された範囲だけを 1 つの`Run`にする。`Run::first_lba`は割り当てた時点の物理 LBA（BD-RE は`free_space_.metadata.lba_of()`）
  - `commit`: 読み込みの前に、`refresh_stale_tracks()`を呼ぶ（`is_track_stale_`なら`synchronize_cache()`の後に`refresh()`。失敗したらその`Error`を返す）。LVID の Open と File Entry の作り直しの後、追記の位置を割り当てる前に`refresh()`する（`overwrite_before_appending`）。Bitmap の書き込みと、空きに戻す処理（候補を含む）は行わない。最後に`pending_`を空にして`refresh()`し、`free_blocks_`を更新する（失敗で戻るときも同じ）
  - `record_extension`: Unallocated Space Bitmap と Metadata Bitmap を書かず、Metadata File の Allocation Extent Descriptor（`record_aeds`）と、Metadata File と Mirror の File Entry を書く。`plan_extension`は`pending_`の区間ごとに`add_extension`を呼び、Metadata Bitmap の大きさを確かめない。書けたら`pending_`を`free_space_.metadata`へ足して使用中にする。Allocation Extent Descriptor が要れば、`allocate_aed`が`TrackSpace::allocate(kMetadata)`で 1 ECC ブロックを取り、`pending_`に足さない
  - `write_integrity`: Close のとき、Free Space Table を書き換えず、Size Table には足した後の Metadata Partition のブロック数を書く
  - `allocate_data(session, ecc_blocks)`: `refresh_before_data()`を呼び、要る ECC ブロックの数 × 32 が`TrackSpace::free_blocks()`を超えれば`kNoSpace`。超えなければ`TrackSpace::allocate(kData)`を、要る数に届くまで繰り返し、戻りごとに 1 つの`DataRun`にする（`first_block`は LBA から Partition の開始位置を引いた値。`physical`は全体 1 区間なので`FreeSpaceMap::lba_of()`で LBA に戻せる）。分割で届かなければその`Error`で、NWA が進んだ分は書かれないので`is_track_stale_`を立てる。終わりに`free_blocks_`を更新する。書いたデータが失われたと分かっている間は、トラックを読み直さない。失われた書き込みの分だけドライブの NWA が戻っていると、書き直す場所をもう一度割り当ててしまうためである。分割が要るとき（`allocate_data_run`）は、先に`confirm_data()`を呼ぶ（失敗はその`Error`。分割の前の失敗は、ほかの割り当ての失敗と同じく`is_track_stale_`を立てる）。前の束がドライブのバッファに残りうるためで、`RESERVE TRACK`がバッファの書き込みをどう扱うかは確かめていない。`allocate_data(ecc_blocks)`（`DeviceSession`なし）は`kNotSupported`
  - 追記の前（`allocate_data_run`・`allocate_in_track`）に、追記するトラックの NWA を READ TRACK INFORMATION で問い合わせる（`confirm_nwa`）。ドライブがベリファイの失敗を NWA へ交替すると、計算した NWA とずれ、ずれたまま書くと記録済みの位置への上書き（POW）になって交替をさらに生みうるためである。問い合わせの前に`SYNCHRONIZE CACHE`は出さない。ドライブは受け付けた書き込みの分だけ NWA を進め、バッファの書き込みを記録せずに READ TRACK INFORMATION に答えるためである
  - `write_data`: まとめた書き込みが失敗して ECC ブロックごとの記録し直しに移ったとき（上書きがファイルデータ用トラックの NWA を進めうる）と、書き込みが失敗したときに`is_track_stale_`を立てる
  - `write_recovery`: 書くものがあれば、書く前に`is_track_stale_`を立てる。復旧した中身の上書きもトラックの NWA を進めうるので、途中で失敗しても次の割り当ての前に問い合わせ直すためである
  - `discard_data`: 空きに戻さず、`runs`が空でなければ`is_track_stale_`を立てる。書けなかった範囲は、次の割り当ての前の`refresh()`で NWA が戻る
- **記録の手順**（1 回の`commit()`。すべて同じ`DeviceSession`の中）: 順序とその理由は functional-design-disc-layout.md「記録が進んだときの扱い」→「BD-RE」が定める。
  各段階を受け持つのは次のとおりである。
  0. （`commit()`の前）ファイルデータは`Flusher`が`allocate_data()`・`write_data()`で書き終えている
  1. 復旧した中身と、空きに戻した Space Bitmap があれば書く（`write_recovery`）。書き直すディレクトリとファイルと`entries`の File Entry と、除いたノードの File Entry・AED・内容・Extended Attribute ICB の位置を読む（`load`）。作るものは読まない。外に置いたディレクトリの内容をブロック単位で読む（`read_contents`）
  2. このマウントでまだ Open を書けていなければ、LVID を Open で書く（`write_integrity`）。Next UniqueID があればここで入れる
  3. `FreeSpace`が、正とする側でないほうを作り直すとしていれば、正とする側を写し、日時を`restamp`で記録し直して書き（変わったら正とする側も同じ内容で書き直し）、`SYNCHRONIZE CACHE`（`rebuild_metadata_copy`）。成功したら以後の記録では作り直さない
  4. 作る File Entry に 1 ブロックずつ位置を割り当て（`place_created`）、FID を作り、Extended Attributes 欄を差し替え（`prepare_created`）、Extended Attribute ICB を書き直すものは新しい ICB を書いて欄を向け（`place_attribute_icbs`）、File Entry に収まらないディレクトリの内容のうち置き換えるブロック（全体の書き直しでは内容の全体）と、ディレクトリとファイルの Allocation Extent Descriptor に新しい位置を割り当てる（`place_all`・`make_file_entry`）。ファイルの新しい File Entry もここで作る。作る File Entry は、切り替えるまでどの FID からも指されない。`CommitRequest::fills_gaps`が真なら、使っている ECC ブロックの空いたブロックにも置く（下の「使っている ECC ブロックの空いたブロックに入れる」）。空きが足りなければ、RAM の空きの上だけで Metadata File を広げる
     ここまでで決めるのは置き場所と中身だけで、BD-RE ではディスクに書かない。広げたなら、置き終えた後に 1 回で記録する（`extend_metadata_file`）
  5. 書き換える ECC ブロックと、手順 7・10 で書く Space Bitmap の ECC ブロックを読む（`load_overwrites`・`load_bitmaps`）。書き換えた後の File Entry と、空いたブロックに入れる新しいメタデータを、ECC ブロックの中身に入れる
  6. 全体が空いた ECC ブロックに置いた分を書く（`write_fresh`）
  7. 使用中にするブロックを候補に足し、Metadata Bitmap を書き、Unallocated Space Bitmap のうち`CommitRequest::allocated_data`のビットを書く（`write_bitmaps`）。空きに戻す予定のブロックと、`orphaned`のブロックを集めて候補に足す（`released_by`・`orphaned_blocks`・`add_candidates`）
  8. 上書きする ECC ブロックをすべて知らせてから書く（`write_overwrites`）。書き換える File Entry を含まない ECC ブロックを先に、含むものを`write_order()`の順に書く。File Entry は、ここで切り替わる
  9. 置き換えた古い内容のブロック・古い Allocation Extent Descriptor・置き換えた Extended Attribute ICB のブロック・`FileRewrite::released`・除いたノードの File Entry と AED と内容と`RemovedEntry::released`と、今回割り当てた ECC ブロックのうち何も置かなかったブロック（Metadata Partition の`Placement::unused`とデータの`CommitRequest::unused_data`）を空きに戻す（`release`）。
     何も置かなかったブロックを戻すのは、その ECC ブロックの内容が後の記録ですべて書き直されたときに、ECC ブロックを再び使えるようにするためである
  10. Metadata Bitmap と、空きに戻したデータのブロックのビットをもう一度書く（`write_bitmaps`）。ここまで成功したら、Close に書く値を`closing_`に入れる
- **記録の前の読み込みは、段ごとにまとめて読む**（`load_window`）。File Entry、空きに戻す Extended Attribute ICB、Allocation Extent Descriptor、ディレクトリの内容の順に、段の中で読む位置をすべて集め、`MetadataReads`で位置の順に読む。
  後の段の位置は、前の段を読むまで分からない。1 つのファイルごとに最後まで辿ると、離れた位置を行き来するので、読む時間が書く時間より長くなる。記録の間、ほかの読み出しは待つ。
  変える Extended Attribute ICB の今のブロックもここで読み、置き場所を決める間は読まない。
  1 度に読む File Entry を 8,192 個までにするのは、除いたノードの File Entry を持つ RAM を 16 MiB までにするためである。ほかの File Entry は、どのみち記録の間は持つ
- **上書きの前に`observer_`へ知らせる**（functional-design-journal.md「メタデータの上書きのレコード」「ディスクのログ」）。`write_overwrites()`は、上書きするすべての ECC ブロックの、最後の中身を、最初の 1 つを書く前に 1 回で渡す。`write_bitmaps()`は、1 回に書く Space Bitmap の ECC ブロックをまとめて渡す。Metadata File を伸ばすときと復旧でも、Space Bitmap は同じ単位で渡す（`write_updates()`）。`write_in_place()`は、読み直して書き換えた後の ECC ブロックの中身を、ECC ブロックごとに、書く前に`before_overwrite()`に渡す。記録（`commit()`）・識別鍵の記録が成功したら、追記型では`TrackSpace`を問い合わせ直した後に`after_commit(recorded_blocks(), 残った候補)`を呼ぶ。`write_recovery()`が書き終えたら`after_recovery(残った候補)`を呼ぶ。どれも`DeviceSession`を持ったまま呼ぶので、受ける側はほかのロックを取らない
- **要らなくなった File Entry を、次の段階へ移すときに手放す**。多くの File Entry を書き換えると、読んだもの・書き換えた後のもの・ECC ブロックの中身のそれぞれが、書き換えるメタデータの全体と同じ大きさになるためである。
  `make_file_entry()`は値で受け取り、`switch_groups_of()`は移し、渡す側に残さない。空きに戻すブロックは File Entry から求めるので（`released_by()`・`orphaned_blocks()`）、移す前に求める。`patch_groups()`の後は、書き換えた後の File Entry を、書いた後の ECC ブロックの中身（`SwitchImages`）だけが持つ。ジャーナルにはその場所を渡し、ディスクにはそれを書く。読んだディレクトリの File Entry は、`load_overwrites()`の前に手放す。新しく置いたメタデータ（`Placement::runs`）は、BD-RE では記録の終わりまで持ち、BD-R では書き終えたので`load_overwrites()`の前に手放す
- **復旧した中身は、最初の記録の前に書く**（`write_recovery()`）。後に書くと、新しい記録を古い中身で上書きするためである。`write_data()`は`commit()`より前に呼ばれるが、空きの ECC ブロックにだけ書くので、その位置を表から除けばよい（functional-design-journal.md「メタデータの上書きのレコード」）
- **途中で止まると使用中のまま残るブロックを、ディスクを変える前に候補として知らせる**（`add_candidates`。functional-design-journal.md「空きに戻す候補」）。使用中にするブロックは、書く Space Bitmap とディスクの Space Bitmap の差（`RecordedBitmap::compare()`）から求める。書く Space Bitmap の内容は RAM の空き領域のその時点のコピーであり、ほかのスレッドが割り当てた分も入るので、割り当ての処理ごとに集めると漏れる。
  書けなかった Space Bitmap は`RecordedBitmap`に入れない。次に書くときに同じ差がもう一度出て、もう一度候補に足すだけである
- **候補から除くのは、Space Bitmap を書けて空きになったブロックだけである**（`write_updates`）。記録で書いたブロックを除かない理由は functional-design-journal.md「空きに戻す候補」が持つ
- **LVID の Close は記録と別に書く**（`close_integrity`）。`Flusher`がアンマウントの最後に呼ぶ（functional-design-disc-layout.md「LVID を書く時点」）。`closing_`が空なら何も書かずに成功を返す。
  `closing_`を記録の初めではなくディスクに書き始める前に空にするのは、読み込みだけで失敗した記録はディスクを変えず、前の記録の値がそのまま正しいためである
- **作る File Entry は、それを指す File Entry の切り替えより前か、同じ ECC ブロックの同じ書き込みで書く**（手順 6・8。BD-R は切り替えの前）。親ディレクトリの File Entry を切り替えるまでどの FID からも指されないので、途中で止まっても使用中だが参照されない 1 ブロックが残るだけである。
  作る File Entry は Extended File Entry にし（`template_entry`）、ディレクトリとファイルは、その後は今の File Entry と同じ手順（`make_entry`・`make_file_entry`）で内容と Allocation Descriptor を入れる。シンボリックリンクはリンク先の Path Component の列を embedded data にする（`kMaxEmbeddedPathBytes`までのリンク先しか受け付けない。functional-design-fs.md「NamespaceEditor」）
- **除いたノードのブロックは、切り替えた後に空きに戻す**（手順 9）。親ディレクトリの FID が除かれた後なので、途中で止まると使用中だが参照されないブロックが残るだけである（PRD F-31 の旧領域の規定）
- **`switches_first`のディレクトリを先に切り替える**。異なるディレクトリ間の`rename`で移動先を先に切り替えると、途中で止まったときに移動元と移動先の両方に名前があり、どちらにも無い状態にならない（PRD F-32）。移動先が作るディレクトリなら、それを木に入れる File Entry を先に切り替える（`add_owners`）。両方に名前がある状態は、ジャーナルがあれば次のマウントで解消する。移動元と移動先が同じ ECC ブロックにあれば 1 回の書き込みで切り替わる。
  作成・削除・属性の変更は、新しい File Entry を、それを指す File Entry の切り替えより前か、同じ ECC ブロックの書き込みで書き、空きに戻すのを切り替えの後にするので、どの順で切り替えても、止まったときには使用中だが参照されないブロックが残る向きにだけずれる
- **File Entry を書き直すときは、範囲内の日時をすべて Type 1・`utc_offset_minutes_`で書き直す**（共通の仕上げ`finish_entry`が封をする前に呼ぶ`restamp`）。表す時点は変えない（PRD F-31）。
  `has_out_of_range_fields`か`has_out_of_range_timezone`が真の日時は、表す時点が決まらないので、バイト列を保つ。
  ファイルの File Entry では`make_file_entry`が`FileRewrite::times`を、ディレクトリの File Entry では`make_entry`が`DirectoryRewrite::times`（あれば）を、先にアクセス・更新・属性変更日時へ書く
- **LVID を書くたびに、Recording Date and Time を記録した時刻にする**（`write_integrity`。`to_timestamp(今の時刻, utc_offset_minutes_)`）
- **Extended Attributes Space は、要求の`AttributeChange`があるときだけ書き換える**。Extended Attributes 欄は File Entry の中で Allocation Descriptor の前にあるので、差し替えると Allocation Descriptor の位置が変わる。そのため、ほかの手順がブロックを読む前（`prepare_created`・`load`）に差し替える。Extended Attribute ICB は書き直すたびに新しい位置へ書き、古い ICB は切り替えた後に空きに戻す。途中で止まっても、使用中だが参照されないブロックが残るだけである
- **今の File Entry のバイト列をもとに、変わる欄だけを書き換える**。解析した値から書き直すと、解析の型が持たない欄が失われるためである。
  ディレクトリは Allocation Descriptor の領域と、それに伴う長さの欄が変わる。`DirectoryRewrite::owner`・`times`があれば、許可・所有者・グループと日時も書く（`put_owner`・`put_times`）
- **ファイルの File Entry は Allocation Descriptor の領域と、それに伴う長さの欄・Information Length・Logical Blocks Recorded を書き換える**（`make_file_entry`）。`FileRewrite::owner`があれば、許可・所有者・グループも書く（`put_owner`）。
  Allocation Descriptor は`long_ad`で書く。データは Physical Partition にあり、`short_ad`は File Entry と同じ Metadata Partition しか指せないためである。
  種別 1・2 のエクステントは長さの欄の上位 2 ビットで表す。File Entry に入らなければ、最後の Allocation Descriptor を継続（種別 3、長さ 2048、Metadata Partition の位置）にして AED に続ける。AED の Previous Allocation Extent Location は 0 にする（UDF は、この欄を使わず 0 にすると定める）。Allocation Extent Descriptor は Metadata Partition に 1 ブロックずつ置き（PRD F-25「AED を格納するエクステントの長さは 1 Logical Block Size を超えてはならない」）、
  今の連鎖のブロックは切り替えた後に空きに戻す
- **ファイルデータは、まったく使われていない ECC ブロックか、書くファイルが ECC ブロックの全体を予約した ECC ブロックにだけ書く**（`allocate_data`。予約へ書く条件は functional-design-fs.md「Flusher」の設計上の要点）。書き込みに失敗しても、今のデータが入った ECC ブロックを壊さないためである（PRD F-27）。
  `write_data()`は`SYNCHRONIZE CACHE`を出さない。run ごとにまとめて書き、`WRITE(12)`が失敗したときだけ ECC ブロックごとに記録し直す。`SYNCHRONIZE CACHE`は、`Flusher`がラウンドのデータをすべて書いた後に 1 回出す（`synchronize_data()`。functional-design-fs.md「Flusher」）。
  記録し直しの前には、先に書いた run がすべて記録されたかを確かめる（`confirm_data()`）。記録し直しは ECC ブロックごとに`SYNCHRONIZE CACHE`を出すので、確かめずに始めると、先に書いた run のエラーを、今の ECC ブロックのエラーとして受け取り、先の run が失われたことに気づかない。
  失われていたら、記録し直さず、続くデータも書かない。`Flusher`が、ラウンドで書いた範囲をすべて書き直すためである（`rewrite_data()`）
  書いた位置を、その内容を読むものとして指す世代は無いので、途中で止まっても前のバージョンは壊れない
- **`kStreaming` のときは、run をまとめて書く`WRITE(12)`の Streaming を 1 に、`kVnr` のときは VNR を 1 にする**。ドライブが書き込み後ベリファイを省く（PRD F-36）。
  記録し直しは書き込みの共通の手順で Streaming と VNR を 0 にして書く。Streaming の書き込みではドライブが交替処理をせず、VNR の書き込みでは書き込み後ベリファイをしないため、書けなかった範囲を交替処理と読み直しのある書き方で記録する。
  run は ECC ブロック単位なので、Streaming の条件（functional-design-device.md「DeviceSession」の設計上の要点）を満たす
- **割り当てたデータのブロックは、`commit()`の手順 7 で Unallocated Space Bitmap に使用中と書く**。それまでのディスクでは空きのままである。途中で止まったときは、どこからも指されないブロックが空きのまま残るだけである
- **`allocate_data()`・`discard_data()`・`free_space().physical`の空きの数・`free_blocks()`は、`commit()`の最中にほかのスレッドから呼んでよい**（`FileEditor`。BD-RE の場合。追記型の`allocate_data(session, …)`と、空でない`runs`を渡す`discard_data()`は書き出しのスレッドだけが呼ぶ（`is_track_stale_`は`std::atomic`でない）。追記型で`FileEditor`は割り当てを持たないので、`discard_data()`には空の`runs`だけを渡し、`free_blocks()`を読む）。空きのビット・`free_blocks_`・`is_stopped_`は`std::atomic`で、ロックを取らない。`DeviceSession`の中で空きを変えるので、ロックで守るとデバイス I/O ロックの保持中にほかのロックを取ることになる（PRD F-20）。`commit()`と`write_data()`は書き出しのスレッドだけが呼ぶ
- **`commit()`の間に割り当てたブロックは、Space Bitmap のブロックを一緒に書くときに使用中として載ることがある**。異常終了の後に参照されない使用中が残るが、候補に入るので、次のマウントで空きに戻す。使用中のブロックが空きになることは無い。割り当てをやめたブロックも`allocated_data`に入れ、次の記録で空きと書く
- **ディレクトリの内容は、変わったブロックだけを置き換える**（一部の置き換え。`plan_partial`・`place_partial`・`fill_partial`）。変わらない FID は今のバイト列のまま残し（他の実装が書いた Implementation Use も残る）、消えたエントリの FID は Deleted ビットを立て、足したエントリの FID は末尾に足す。
  今の内容とブロックごとに比べて違うブロックと足したブロックを、空いているブロックへ書き、置き換えないブロックは今の位置のまま指す。置き換えはブロック単位で行う（`take`がブロック単位で詰めるため、ECC ブロックにそろえても置き換える量は減らない）。FID の Descriptor Tag はブロックの境目にまたがらない（下の「全体を作り直すときは」）ので、置き換えるブロックで始まる FID の Tag Location を入れ直しても、変わるのはそのブロックだけである。
  次のときは一部の置き換えをやめ、全体を作り直す（詰め直し）。作るディレクトリ、今の内容が File Entry に埋め込まれている、新しい内容（Deleted ビットが立つ FID を除く）が File Entry に収まる、今の内容を読めないか FID の列として解けないかブロック単位で表せない、今の内容に後ろに 16 バイトに満たない隙間を残す FID がある（Tag がまたがる今の内容を一度だけ詰め直す）、親の FID の長さが新しい親の FID と違う、Deleted ビットが立つ FID の合計が新しい内容の長さの半分以上になる、すべてのブロックを置き換えることになる、BD-RE で Physical Partition の空いた ECC ブロックが 2,048 未満である（変わったブロックだけを置き換えると、変わらない 2 KiB が残る ECC ブロックが空かず、削除を記録しても場所が戻らない）。半分で詰め直すので、ディレクトリの大きさは Deleted ビットが立たない FID の合計の 2 倍ほどに収まる
- **全体を作り直すときは`DirectoryRecord`から作る**。Deleted ビットが立つ FID は書かない。FID の後ろにブロックの終わりまで 16 バイトに満たない隙間が残るときは、その FID に、先頭に Implementation Identifier（`*rurifs`）を入れた 32 バイトの Implementation Use を足し、次の FID の Descriptor Tag がブロックの境目にまたがらないようにする（一部の置き換えで末尾に足す FID も同じ）。UDF が Write-Once の媒体（BD-R）に求める形で、BD-RE も同じにする。
  内容が File Entry に収まれば埋め込む。収まらなければ、残りのブロック数と 512 の小さいほうずつ連続するブロックに置き（断片。`place_content`）、断片ごとに`long_ad`で指す。
  512 は、Metadata File に足す範囲を 1 度に割り当てる大きさである。`take`が求めたより少なく返したら（空きが細切れのとき）、返された数ずつの断片になる。
  断片の`long_ad`が File Entry に入らなければ、ファイルと同じく Allocation Extent Descriptor に続ける（`write_extensions`）。FID の Tag Location は、FID が始まるバイトを含む断片のブロックにする。
  全体を作り直したディレクトリと除いたディレクトリの今の内容は、File Entry の Allocation Descriptor が指すエクステントに加えて、Allocation Extent Descriptor の連鎖のブロックと、連鎖が指すエクステントも空きに戻す。一部の置き換えでは、置き換えたブロックの古い位置と Allocation Extent Descriptor の連鎖のブロックだけを空きに戻す
- **配置**: File Entry に収まらないディレクトリの内容（一部の置き換えでは置き換えるブロック）を、置き場所へ順に詰め、32 ブロック単位で書く。全体が空いた ECC ブロックの残りはゼロにする。使っている ECC ブロックの残りは、読んだ内容のままにする
- **使っている ECC ブロックの空いたブロックに入れる**（`BlockPlacer`。BD-RE）: `CommitRequest::fills_gaps`が真のとき、新しく置くメタデータ（作る File Entry、ディレクトリの内容、Allocation Extent Descriptor、Extended Attribute ICB）を、書き換える File Entry がある ECC ブロック、半分以上空いた ECC ブロック、今の run の残り、全体が空いた ECC ブロックの順に置く。
  少しずつ書いたり、一部のファイルだけを置き換えたりすると、全体が空かない ECC ブロックが増え、Metadata File が伸び続けるためである。残っているメタデータは動かさないので、それを指すディレクトリの内容は書き直さない。書き換える ECC ブロックを先に選ぶのは、どのみち全体を書くので、書き込みの回数が増えないためである

  ```
  書く前     ECC 1 [ー b ー d ー ー ー ー]
  書いた後   ECC 1 [e b f d ー ー ー ー]     b と d は動かない
  ```

  - ECC ブロックの全体を読み、空いているブロックだけを差し替えて、32 ブロックをまとめて同じ位置に書く。書き換える File Entry があれば、同じ書き込みで書く。書いている途中の電源断で ECC ブロックが読めなくなったときは、メタデータの上書きのレコードで直す
  - **新しいメタデータは、それを指す File Entry と同じ ECC ブロックか、それより先に書く ECC ブロックにだけ入れる**（`BlockPlacer`）。File Entry が、まだ書いていない位置を指すことが無いようにするためである。続く ECC ブロックは 1 つの`WRITE(12)`で書き、その中のどれから記録されるかは決まらないので、同じ`WRITE(12)`の別の ECC ブロックにも入れない
  - 求めたブロック数が、1 つの ECC ブロックの空きに続けて入るときだけ入れる。ディレクトリの内容を細かく分けて置くと、エクステントが増えるためである
  - File Set Descriptor がある ECC ブロックには入れない。壊れるとディスク全体が読めなくなるためである
  - 上書きの中身をジャーナルに書けないときは入れない（`fills_gaps()`）。電源断で壊れた ECC ブロックを直せず、記録と関係のないファイルの File Entry まで失うことがあるためである。知らせた後にジャーナルへ書けなくなったときは、そのまま書く
  - 読めない ECC ブロックは使わず、別の場所に置く。空きの一覧は記録の初めに 1 回作る。Metadata Partition の空きを変えるのは`commit()`だけなので、記録の間に古くならない
- **書く中身をすべて作ってから書く**（BD-RE）: 新しいメタデータを書き始めた後は、`READ(10)`を出さない。読み書きの切り替えを減らし、書き始めた後に読めない ECC ブロックが見つかることを無くすためである。Space Bitmap の ECC ブロックは、Metadata File を伸ばすと中身が変わるので、伸ばす記録の後に読む
- **全体が空いた ECC ブロックは、続けて書き、`SYNCHRONIZE CACHE`を最後に 1 回だけ出す**（`write_fresh`。BD-RE）。`WRITE(12)`ごとに出すと、そのたびに記録し終えるのを待つためである。途中で止まっても、どこからも指されていない。
  どれかが失敗したら、どの`WRITE(12)`の分が記録されていないか分からないので、この分をすべて、ECC ブロックごとの書き込みの共通の手順で書き直す
- **使用中にした後に、使っている ECC ブロックへ書く**: 全体が空いた ECC ブロックは Space Bitmap より先に書き、ほかの上書きは後に書く。先に書くのは、書けなかったときに、割り当てを空きに戻して記録を続けられるためである。Metadata File を伸ばした記録では、置いたブロックがディスクの Metadata Bitmap で先に使用中になる。書けなければ RAM の空きに戻し、次の記録で空きと書く。上書きの失敗は記録を止めるので、空きに戻して続けることが無い
- **その場で書き直す構造**（LVID・Metadata Bitmap・Unallocated Space Bitmap・Metadata File と Mirror と Metadata Bitmap File の Extended File Entry）は、書くブロックを含む ECC ブロックごと書く（`write_in_place`）。File Set Descriptor は書かない（ルートの File Entry が動かないため）
- **書き込みの共通の手順**: メタデータの書き込みは、どれも次の図の手順で行い、書く位置を変えない。`WRITE(12)`の Streaming と VNR を 0 にして（`write12()`）書くので、BD-RE ではドライブの交替処理が働き、
  書けなかったブロックはドライブが同じ論理ブロック番号のまま記録し直すためである（PRD F-27）。
  決まった場所を上書きするものは ECC ブロックを読んで差し替え（`write_ecc_block`）、全体が空いた ECC ブロックに書くもの（ディレクトリの内容など）は ECC ブロック全体を作って書く（`record_ecc_block`）。
  1 ブロックだけ書くものも ECC ブロックごと書くのは、ドライブが ECC ブロック単位で読み書きするので、ホストが先に読んでもディスクを読む量が変わらず、
  ドライブがその ECC ブロックを書き直すときに、同じ ECC ブロックのほかのブロックを RAM の内容で元に戻せるためである。
  読み直しは FUA を立てて媒体から読む。記録できたかは媒体の内容で確かめるためである。
  読み出せた ECC ブロックは ECC で訂正できた内容なので、書く前か書いた後のどちらかの内容を持つ。
  書けていなければ、呼び出し側が手順ごとの扱いに回す（functional-design-disc-layout.md「記録が進んだときの扱い」→「BD-RE」の図）

  ```mermaid
  flowchart TD
    start(["書く内容と、書く ECC ブロックの位置"]) --> kind{"決まった場所を上書きする?"}
    kind -- "はい（write_ecc_block）" --> r1["① ECC ブロック 32 ブロックを読む。2 回まで試す"]
    r1 -- 2 回とも読めない --> ng(["書けていない"])
    r1 -- 読めた --> patch["② 読んだ内容のうち、書くブロックだけを差し替える"]
    kind -- "いいえ。全体が空いた ECC ブロックに書く" --> w
    patch --> w["③ 32 ブロックを同じ位置に書き、SYNCHRONIZE CACHE。2 回まで試す（record_ecc_block）"]
    w -- 書けた --> ok(["書けた"])
    w -- 2 回とも失敗 --> s["④ SYNCHRONIZE CACHE"]
    s --> r2["⑤ 同じ ECC ブロックを媒体から読み直し（FUA）、③で書いた内容と比べる"]
    r2 -- 同じ --> ok
    r2 -- 違う・読めない --> ng
  ```

- **隣り合う ECC ブロックは 1 回の`WRITE(12)`で書く**（`record_ecc_blocks`）。記録の時間は書き込みの回数で決まるためである（functional-design-fs.md「Flusher」）。
  失敗したら ECC ブロックごとの書き込みの共通の手順に移るので、書けたかの確かめ方は 1 つずつ書くときと同じである
- **File Entry の切り替え**（`write_overwrites`）: 書き直すディレクトリとファイルの File Entry を ECC ブロックごとにまとめて同じ位置に書く。先にすべてを読んで中身を作り、読めない ECC ブロックがあれば 1 つも書かない。書けなかった ECC ブロックがあれば、そこで止める
- **一貫性を保てない例外**: 切り替えの段階で、使っている ECC ブロックを記録し直して読み直しても書けていないときは、ディスク上のメタデータの一貫性を保てないことがある。
  このときと、切り替える ECC ブロックを読めないとき（1 つも切り替えない）は、ERROR のログに ECC ブロックの位置と書こうとした File Entry の位置を残し（`stop`）、LVID を Open のまま残して`Error`を返し、そのマウントでは記録しない（`is_stopped_`）。
  切り替えの段階のどの失敗でも記録を止めるのは、直す手を尽くしても読み書きできなかった ECC ブロックがあるディスクへ記録を続けて、一貫性を保てない範囲を広げないためである。
  一部のディレクトリだけが切り替わったときは、ディスクは、最後に記録したバージョンとも、記録しようとしたバージョンとも食い違う
- **Metadata Partition のブロックは、次の順で割り当てる**（BD-RE の`allocate_ecc_blocks`）。空きの合計が足りれば、細切れでも記録できるようにするためである
  1. Metadata Partition の空きから、求めた長さの連続
  2. Metadata File に足す、Physical Partition の連続した 512 ブロック。最後の領域のすぐ後ろ、データの範囲、データの範囲より前の順に探す（`allocate_extension`）
  3. Metadata Partition の空きから、取れる最も長い連続。求めた長さより短い
  4. Physical Partition の空いている ECC ブロックを、データの範囲、その前の順に合わせて 16 個まで集めて、Metadata File に足す（`gather_extension`）。`FreeSpace::metadata_alignment_blocks`が 32 を超えるなら、1 ECC ブロックずつの領域は Alignment Unit Size にそろわないので集めない

  どの段階も、まず書き込みに失敗した場所（印のある場所）を除いて探す。4 つともだめなら、含めて同じ順に探す。受け付けた変更を、印のために記録できなくしないためである

  2 か 4 で足したら（`grow_metadata`。RAM の空きの上だけ）、1 からもう一度試す。3 を 4 より先にするのは、領域を細かく分けると Allocation Descriptor が増えるためである
- **離れた空きが多いときは、使う場所を先に決める**（`prefer_ranges`）。決め方と理由は「BlockPlacer」の「書く範囲の数を抑える」にある。決めるのは記録 1 回につき 1 度で、置くものすべての量で決める。決めた範囲を使い切ったら、上の順で割り当てる。
  空きを残して伸ばすと、`SpaceAccount`の見積もりより Physical Partition を使うので、`Flusher`が渡す余裕の中だけで行う（functional-design-fs.md「SpaceAccount」）。残した空きは、少しだけ置く記録が前から使う。Metadata Partition の半分より多くが空いていれば伸ばさない。空きを残して伸び続けないようにするためである。
  足す範囲は 1 つの続いた場所だけにする。分かれていると、伸ばしても書く範囲の数が減らないためである
- **Metadata File を伸ばすのは、1 回の記録で 1 回だけにする**（`extend_metadata_file`）。新しいメタデータをすべて置き終えた後に、`prefer_ranges`と、割り当ての順の 2 と 4 で足したすべての範囲（`Placement::added`）を、Metadata File の最後に足して記録する。
  足すたびに記録すると、Space Bitmap、Metadata File、Mirror のそれぞれを書いて記録し終えるのを、そのたびに待つためである。実機の BD-RE で 1 回に約 6 秒かかった。まだ指されていない範囲なので、置き場所を決める間は RAM の空きだけを広げてよい。
  空きが足りなければ、Metadata File の記録を始めていないので、足す前の空きに戻す（`withdraw`）。
  まず、ディスクへ何も書かずに、書き直す内容を決める（`plan_extension`）。
  - Metadata File の Allocation Descriptor の列（Extended File Entry と、Physical Partition の中の Allocation Extent Descriptor の連鎖）を読み、最後の Allocation Descriptor が足した領域の直前で終わり、長さが 2^30 − 1 バイトを超えなければ長さを増やし、そうでなければ同じ種類（`short_ad`か`long_ad`）の Allocation Descriptor を足す
  - 今の Allocation Descriptor は、Extended File Entry と AED の今の位置のまま残す。Extended File Entry と AED には入る数 − 1 個まで Allocation Descriptor を入れ、最後の 1 枠は継続のために空けておく。足した Allocation Descriptor は最後の入れ物に入れ、入らなければ新しい AED（1 つに入りきらなければ複数）に入れて、空けておいた枠に継続を書く。Allocation Descriptor を足すときに、ほかのソフトが記録して最後の入れ物が満杯なら、その最後の Allocation Descriptor も新しい AED へ移す。新しい AED は、データの範囲、取れなければその前から ECC ブロックを 1 つ割り当ててその先頭に置く
  - 伸ばした後の Metadata Bitmap が`FreeSpace::metadata_bitmap_blocks`に入らなければ、データの範囲、取れなければその前から、収まる ECC ブロックを連続して割り当て、表のブロックだけを使用中にし、残りはその場で空きに戻す
  - 決める途中で割り当てられなければ、それまでの割り当てを空きに戻して`kNoSpace`を返す

  ディスクへは次の 1〜4 段を`record_extension`で記録し、各段で記録できたことを確かめる。4 段を終えた後に、Metadata Bitmap を移したときは`FreeSpace::metadata_bitmap_lba`・`metadata_bitmap_blocks`を新しい表の位置とブロック数にして、5 段目を記録する。
  1. Unallocated Space Bitmap（足した領域・新しい AED の ECC ブロック・新しい Metadata Bitmap の表のブロック）、伸ばした後のブロック数を持つ Metadata Bitmap（移すときは新しい場所へ、Tag Location を新しい場所の先頭にして）と Metadata Bitmap File の Extended File Entry
  2. Metadata File の Allocation Extent Descriptor（新しいものを、割り当てた ECC ブロックの全体として先に書き、その後に今の連鎖のもの）
  3. Metadata File の Extended File Entry
  4. Mirror の Extended File Entry（継続は Metadata File と同じ AED を指す）
  5. Metadata Bitmap を移したときだけ、古い表のブロックを Physical Partition の空きに戻し、Unallocated Space Bitmap のそのビット

  Metadata Bitmap を先に大きくするのは、途中で止まったときに、Metadata Partition のブロック数よりビットが少ない状態を作らないためである。
  Metadata Bitmap File を新しい場所へ向けるのは新しい場所を書いた後なので、どこで止まっても書き終えた Space Bitmap Descriptor を指す。古い表のブロックは、切り替えた後に空きに戻す。止まっても、使用中だが参照されないブロックが残るだけである。`metadata_bitmap_blocks`は表のブロック数になり、次のマウントで Allocation Descriptor の長さから求める値と同じになる。表がブロックの境目を越えるたびに写し変える。
  新しい AED は、それを指す今の AED と Extended File Entry より先に書くので、止まっても参照されないブロックが残るだけである。今の Allocation Descriptor は位置を変えないので、どこで止まっても、メタデータを置いた領域を指す Allocation Descriptor は失わない。今の AED を書き換えて 2 と 3 の間で止まると、AED だけが足した領域を指し、Extended File Entry の Information Length が古いまま残る。Metadata Bitmap は 1 で足した領域のビットを持つので、Metadata Partition の対応とビットは食い違わない。
  段ごとに`SYNCHRONIZE CACHE`するのは、`SYNCHRONIZE CACHE`を挟まない書き込みは記録される順序が保証されず、Metadata File の Extended File Entry だけが記録されて止まると、
  Unallocated Space Bitmap の上で空きのブロックが Metadata File に入るためである
- **Metadata File と Mirror の Extended File Entry は、どちらも正とする側の写しとして書く**（`write_entry_copy`）。違うのは Tag Location と File Type だけにする。
  Mirror の今の値から作ると、伸ばす途中で止まって Mirror だけが古いまま残ったディスクで、同じ論理ブロックが 2 つで別の物理位置を指しうるためである。
  正とする側でないほうが読めないか違うかは、マウントで 1 回だけ調べる（「FreeSpaceReader」）。記録のたびに調べないのは、Mirror が Partition の末尾にあり、メタデータの範囲との間を往復するシークが記録ごとに増えるためである。
  Metadata File を伸ばすのは手順 3 の後なので、そのとき 2 つは揃っており、伸ばす処理は Metadata File を読んで直し、それを写して Mirror を書く
- **伸ばす途中の失敗**: ディスクへの記録（`record_extension`）を始めた後に失敗したら、そのマウントでは記録しない（`is_stopped_`）。
  ディスクの Extended File Entry が伸びたかどうかを RAM が決められず、続けて伸ばすと、RAM と Metadata File とで論理ブロック番号と物理位置の対応が食い違うためである。
  割り当てだけに失敗したときは、Metadata File の記録を始めていないので、記録を続けられる
- **ディレクトリの内容の記録の失敗**（手順 6）: 全体が空いた ECC ブロックに書けなかったら、割り当てたブロックを空きに戻して`Error`を返す（`discard`）。まだ何も切り替えておらず、ディスクは前の内容を指しているためである
- **その場で書き直すブロックは、書き換える前に`DescriptorFactory::parse()`で確かめる**（`read_verified`）。ディスクから読んだ長さの欄でブロックの中の位置を決めるためである
- **切り替えた後の失敗**（手順 10）は`Error`にしない。ディスクは新しい内容を指しており、呼び出し側が最後に記録したバージョンを進めないと、次の記録の基にするバージョンとディスクが食い違うためである。
  `closing_`は空のままになるので、後の記録が成功しなければ LVID は Close にならない。
  `after_commit()`の代わりに`after_incomplete_commit()`を呼ぶ。書けなかった Space Bitmap の中身を記録の後のディスクの状態に入れると、次のマウントの照合が、書き換えられたディスクとして拒むためである。メタデータの上書きのレコードと候補が残るので、次のマウントでやり直せる
- **ほかのロックを取らない**。`DeviceSession`の中で動くためである（PRD F-20）

## OverwriteObserver（`overwrite_observer.hpp`）

**説明**: `MetadataCommitter`が、同じ位置への上書きの前と、空きに戻す候補を足す前と、記録の成功の後と、復旧した中身を書き終えた後に、ホスト側ジャーナルへ知らせるためのインターフェース（functional-design-journal.md「ディスクのログ」）。UDF レイヤーに置き、ファイルシステムレイヤーの`Journal`が実装する。

**インターフェース**:
```cpp
struct EccImage {
  Lba lba = 0;                          // ECC ブロックの先頭の LBA
  std::span<const std::byte> bytes;     // 64 KiB の中身
};

class OverwriteObserver {
 public:
  OverwriteObserver() = default;
  OverwriteObserver(const OverwriteObserver&) = delete;
  OverwriteObserver& operator=(const OverwriteObserver&) = delete;
  virtual ~OverwriteObserver() = default;
  virtual void before_overwrite(std::span<const EccImage> images) = 0;
  virtual void before_reclaimable(const BlockCandidates& added) = 0;
  virtual void after_commit(std::optional<std::uint64_t> recorded_blocks,
                            const BlockCandidates& remaining) = 0;
  virtual void after_incomplete_commit() = 0;
  virtual void after_recovery(const BlockCandidates& remaining) = 0;
  [[nodiscard]] virtual bool is_recording_overwrites() const noexcept = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `before_overwrite` | `public pure virtual` | `images`: これから同じ位置に上書きする ECC ブロック。列も中身も、呼び出しの間だけ使える | なし。書く前に呼ぶ | 戻り値で失敗を返さない（ジャーナルに書けなくても記録は続ける） |
| `before_reclaimable` | `public pure virtual` | `added`: 空きに戻す候補に足すブロック（空でない） | なし。ディスクで使用中にする前と、File Entry を切り替える前と、Metadata Bitmap を移す前に呼ぶ | 同上 |
| `after_commit` | `public pure virtual` | `recorded_blocks`: 追記型なら記録済みのブロックの数（`MetadataCommitter::recorded_blocks()`）。`remaining`: 残っている空きに戻す候補（追記型は空） | なし。記録・識別鍵の記録が成功した後に呼ぶ | 同上 |
| `after_incomplete_commit` | `public pure virtual` | なし | なし。File Entry を切り替えた後の Space Bitmap を書けないまま、`commit()`が成功を返す前に呼ぶ | 同上 |
| `after_recovery` | `public pure virtual` | `remaining`: 残っている空きに戻す候補 | なし。復旧した中身と、空きに戻した Space Bitmap を書き終えた後に呼ぶ | 同上 |
| `is_recording_overwrites` | `public pure virtual` | なし | `before_overwrite()`に渡した中身を、ホストのストレージに書ける状態か。デバイス I/O ロックを持たずに呼んでよい | 失敗しない |

**フィールド一覧**: `EccImage::lba` / `bytes`（上のコメントのとおり）

**依存関係**: `BlockCandidates`

**設計上の要点**:
- **`before_overwrite()`の実装は、渡された場所を覚えておかない**。中身はコピーせずに渡し、書き終えると手放すためである。呼ぶ側は、戻るまで中身を変えない
- `is_recording_overwrites()`のほかのメソッドは、`DeviceSession`（デバイス I/O ロック）を持ったまま呼ばれる。実装はほかのロックを取らない（PRD F-20）

## FreeSpaceReader（`free_space_reader.hpp`）

**説明**: Physical Partition の Unallocated Space Bitmap と、Metadata Partition の Metadata Bitmap File を読み、`FreeSpace`を作る。
Physical Partition の Access Type が 0（pseudo-overwritable。BD-R の POW）なら、ビットマップを読まずに、Metadata File の区間から追記型の`FreeSpace`を作る。
`DirectoryTreeBuilder`が部品として持つ。

**責務**:
- 2 つの Space Bitmap Descriptor を読み、`FreeSpaceMap`を作る。追記型は Metadata File の区間だけを解決する
- 読もうとして読めなかったら、`ParseFailureLog`に記録する。構造そのものが無いとき（Unallocated Space Bitmap が無い・Metadata Bitmap File が無い）は記録しない（記録できるかの判定が理由を出す）

**インターフェース**:
```cpp
class FreeSpaceReader {
 public:
  FreeSpaceReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                  AllocationDescriptorReader& reader) noexcept;

  [[nodiscard]] std::optional<FreeSpace> read(ParseFailureLog& failures);

 private:
  [[nodiscard]] std::optional<FreeSpace> read_write_once(const PartitionEntry& physical,
                                                         const MetadataPartitionMapPayload& payload,
                                                         ParseFailureLog& failures);
  [[nodiscard]] std::optional<FreeSpaceMap> read_physical(const PartitionEntry& entry,
                                                          ParseFailureLog& failures);
  struct MetadataSpace {
    FreeSpaceMap map;
    PhysicalExtent bitmap;
    MetadataEntry source = MetadataEntry::kMetadataFile;
    bool is_copy_stale = false;
  };

  [[nodiscard]] std::optional<MetadataSpace> read_metadata(const PartitionEntry& physical,
                                                           const MetadataPartitionMapPayload& payload,
                                                           const LogicalBlockAddress& bitmap_icb,
                                                           ParseFailureLog& failures);
  [[nodiscard]] bool is_copy_stale(const LogicalBlockAddress& copy_icb,
                                   std::span<const MetadataPartition::PhysicalRun> source);
  [[nodiscard]] Result<std::vector<std::byte>> read_bitmap(std::span<const PhysicalExtent> extents,
                                                           std::uint32_t tag_location,
                                                           std::uint32_t block_count);

  MetadataPrefetcher& prefetcher_;
  PartitionMapper& partitions_;
  AllocationDescriptorReader& reader_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FreeSpaceReader`（コンストラクタ） | `public` | 読むための部品 | - | - |
| `read` | `public` | `failures`: 記録先 | Metadata Partition と、それが参照する Physical Partition（Metadata File の ICB の Partition Reference Number が指す partition）を探し、Physical Partition の Access Type が 0 なら`read_write_once`の結果、そうでなければ Unallocated Space Bitmap と Metadata Partition の Metadata Bitmap File の両方を読めたときの`FreeSpace` | Metadata Partition（`metadata_payload`を持つもの）が無い・Physical Partition が無いときと、追記型でなく Unallocated Space Bitmap か Metadata Bitmap File が無いときは記録せずに`std::nullopt`。追記型の失敗は`read_write_once`と同じ。読めなければ記録して`std::nullopt`（Physical Partition を読めなければ Metadata Partition は読まない） |
| `read_write_once` | `private` | `physical`: Metadata Partition が参照する Physical Partition。`payload`: Metadata Partition Map | 正とする側（`read_metadata`と同じく`partitions_.is_using_mirror()`で決める）の File Entry を`resolve_file_runs()`で区間の列にし、`write_once_free_space_of()`へ partition の開始位置・長さと一緒に渡した`FreeSpace`。`metadata_source`は正とする側にし、`should_rebuild_metadata_copy`は`read_metadata`と同じく`is_copy_stale`で決める | 解決できなければ`MetadataFile`・`kContinued`で記録して`std::nullopt` |
| `read_physical` | `private` | `entry`: Physical Partition | Unallocated Space Bitmap の位置から読んだ`FreeSpaceMap`（区間は partition 全体の 1 つ） | 位置を物理 LBA へ写せない・`read_bitmap`の失敗を、`SpaceBitmap`・`kContinued`で記録して`std::nullopt` |
| `read_metadata` | `private` | `physical`: Metadata Partition が参照する Physical Partition。`payload`: Metadata Partition Map。`bitmap_icb`: Metadata Bitmap File の ICB の位置 | Metadata Bitmap File の記録済みのエクステントから読んだ`FreeSpaceMap`（区間は正とする側のエクステントを`spans_of()`にしたもの。ブロック数は正とする側の区間の終わりの最大）と、最初の記録済みのエクステントと、正とする側ともう一方を作り直すか（`MetadataSpace`）。正とする側は`partitions_.is_using_mirror()`が真なら Mirror、偽なら Metadata File。もう一方は`is_copy_stale`で調べる | 正とする側か Metadata Bitmap File のエクステントを解決できない・Metadata Bitmap File に記録済みのエクステントが無い（`kCorruptExtentList`）・`read_bitmap`の失敗を、`MetadataBitmap`・`kContinued`で記録して`std::nullopt` |
| `is_copy_stale` | `private` | `copy_icb`: 正とする側でないほうの ICB の位置。`source`: 正とする側の区間の列 | `copy_icb`を解決できない、または区間の列が`source`と違えば`true`。解決の記録は捨てる（記録先に別の`ParseFailureLog`を渡す） | 失敗しない |
| `read_bitmap` | `private` | `extents`: Space Bitmap Descriptor を置いた物理範囲（Unallocated Space Bitmap はビットの数から求めたブロック数）。`tag_location`: Descriptor Tag の Tag Location（Physical Partition の中の位置）。`block_count`: ビットが要るブロック数 | Space Bitmap Descriptor のビット列 | 読めない・記録済みでない（`kCorruptExtentList`）・解析できない・Space Bitmap Descriptor でない（`kUnknownDescriptor`）・ビット数が`block_count`より少ない（`kTruncatedDescriptor`）なら`Error` |
| `record` | `-`（匿名名前空間） | `failures`/`location`/`descriptor`/`error`: 記録の中身 | なし（`void`）。`kContinued`で記録する | 失敗しない |
| `descriptor_blocks` | `-`（匿名名前空間） | `block_count`: ビットが要るブロック数 | そのビットを持つ Space Bitmap Descriptor のブロック数 | 失敗しない |
| `file_blocks` | `-`（匿名名前空間） | `runs`: ファイルの区間の列 | 区間の終わりの最大を論理ブロック単位へ切り上げたブロック数 | 失敗しない |
| `blocks_of` | `-`（匿名名前空間） | `bytes`: バイト数 | 論理ブロック単位へ切り上げたブロック数 | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `prefetcher_` / `partitions_` / `reader_` | `private` | 読むための部品。`DirectoryTreeBuilder`と同じものを使う |

**依存関係**: `MetadataPrefetcher` / `PartitionMapper` / `MetadataPartition` / `AllocationDescriptorReader` / `DescriptorFactory` / `FreeSpaceMap`

**設計上の要点**:
- 追記型は、作ったソフトを分けず、Access Type だけで決める。ビットマップが無いことは記録しない（空きはドライブから得る）
- 読み込みは`-o ro`でないマウントのときだけ行う（functional-design-fuse.md「MountLifecycle」の`build_tree`）
- Unallocated Space Bitmap の位置は Partition Header の short_ad（`PartitionEntry::unallocated_space_bitmap_block`）、Metadata Bitmap File の位置は Metadata Partition Map から得る
- **正とする側は、マウントが Metadata Partition の対応を作った側にそろえる**。ここで読み直した結果で決めると、一時的な読み出しの失敗の有無で、ツリーを組み立てた対応と正とする側が食い違いうるためである
- **正とする側でないほうを読めなかったことは記録しない**。最初の記録で正とする側から作り直す（「MetadataCommitter」）ので、記録できないマウントにする理由にならないためである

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
        std::uint32_t max_extents_per_file = kMaxExtentsPerFile;   // F-02 / F-25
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
    AllocationDescriptorReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                               Logger& logger, Limits limits) noexcept;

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
| `AllocationDescriptorReader`(コンストラクタ) | `public` | `prefetcher`/`partitions`/`logger`: 走査を通じて使い回す協力者。`limits`: 上限（省くと`Limits`の既定値） | - | - |
| `resolve` | `public` | `icb`: 対象ICBのAllocation Descriptor の情報（`icb.icb_flags`がEmbedded Dataを示す場合は呼んではならない）。`failures`: 記録先。`path`: `ParseFailureLog`へ記録するパス（不明なら空） | 解決した`Resolved`（`extents`/`truncated`/`covered_length`） | 失敗しても`Resolved`を返す（打ち切りは`Result`のエラーにしない） |
| `entry_size_of` | `-`（匿名名前空間） | `icb_flags`: ICB Tag の Flags | 下位 3 ビットが 0 なら short_ad の 8、1 なら long_ad の 16 | それ以外（Extended Allocation Descriptor・Embedded Data 等）は`std::nullopt`。`resolve`は打ち切りとして記録する |
| `walk_descriptors` | `-`（匿名名前空間） | `walk`: 走査の状態。`entry_size`: 1 項目の長さ。`implicit_partition`: short_ad が暗に指す partition。`icb_location`: 記録に載せる位置。`result`: 書き込み先 | なし（`void`）。項目を順に読み、継続（種別 3）なら`follow_continuation`で次の列へ移り、それ以外はファイル内の位置を積み上げて`result.extents`へ積み、未割当（種別 2）でなければその範囲を`PartitionMapper::mark_referenced()`で知らせる。最後に`covered_length`を書く | 列の末尾に項目の長さに満たない端数がある・エクステント数が`max_extents_per_file`に達する・継続を辿れないのいずれかで、記録して`result.truncated`を立てて止める |
| `follow_continuation` | `-`（匿名名前空間） | `walk`: 走査の状態。`decoded`: 継続を表す項目。`resolved_extent_count`: 記録に載せる、ここまでに解決した数 | 継続先の AED を読み、その Allocation Descriptor の列を`walk`の現在の列にできれば`true`。読んだ AED は`walk.storage`が持ち、列はその一部を指す | 継続先が 1 論理ブロックより長い・連鎖が`max_chain_length`を超える・物理 LBA へ写せない・既に辿った位置（循環）・読めない・記録済みでない・タグを検証できない・AED でないのいずれかで、`report_truncation`で記録して`false` |
| `decode_ad` | `-`（匿名名前空間） | `data`: 列。`offset`: 項目の位置。`entry_size`: 8 か 16。`implicit_partition`: short_ad が暗に指す partition | `entry_size`が 8 なら`decode_short_ad`、それ以外は`decode_long_ad`の結果 | 失敗しない |
| `decode_short_ad` | `-`（匿名名前空間） | `data`/`offset`: 同上。`implicit_partition`: short_ad が暗に指す partition | 種別（長さ欄の上位 2 ビット）・長さ（下位 30 ビット）・位置（Logical Block Number と`implicit_partition`） | 失敗しない（範囲は`walk_descriptors`が確かめる） |
| `decode_long_ad` | `-`（匿名名前空間） | `data`/`offset`: 同上 | 種別（長さ欄の上位 2 ビット）・長さ（下位 30 ビット）・位置（Logical Block Number と、項目が持つ Partition Reference Number） | 同上 |
| `read_le32` | `-`（匿名名前空間） | `data`/`offset`: 同上 | `offset`から 4 バイトをリトルエンディアンで読んだ値 | 失敗しない（同上） |
| `kind_of` | `-`（匿名名前空間） | `type`: 項目の種別 | 0 なら`kRecorded`、1 なら`kNotRecorded`、それ以外は`kNotAllocated`（継続の 3 は`walk_descriptors`が先に分ける） | 失敗しない |
| `blocks_of` | `-`（匿名名前空間） | `bytes`: バイト数 | 論理ブロック単位へ切り上げたブロック数 | 失敗しない |
| `report_truncation` | `-`（匿名名前空間） | `context`: 記録先・ログ・パス。`location`: 位置。`code`: 種別。`resolved_extent_count`: ここまでに解決した数。`detail`: 理由 | なし（`void`）。`kTruncated`の記録を積み、WARNING の水準が有効ならパス・理由・解決した数を出す | 失敗しない |
| `report_warning` | `-`（匿名名前空間） | `context`/`location`/`detail`: 同上 | なし（`void`）。`kCorruptExtentList`・`kContinued`の記録を積み、WARNING の水準が有効ならパスと理由を出す | 失敗しない |
| `report_non_final_extent_lengths` | `-`（匿名名前空間） | `context`: 同上。`extents`: ファイル本体のエクステント | なし（`void`）。最後以外で長さが論理ブロックの倍数でないエクステントごとに`report_warning`する | 失敗しない |
| `align_file_tail` | `-`（匿名名前空間） | `result`: 解決した結果。`body`: ファイル本体のエクステントの数 | なし（`void`）。ファイル後部が続き、本体の最後の長さが論理ブロックの倍数でなければ、それを切り上げ、ファイル後部の`file_offset`と`covered_length`を同じだけ後ろへずらす | 失敗しない |
| `body_extent_count` | `-`（匿名名前空間） | `extents`: 解決したエクステント。`information_length`: File Entry の Information Length | ファイル本体のエクステントの数。前から長さを足し、和が`information_length`に等しくなった位置より後ろがすべて`kNotRecorded`か長さ 0 なら、その位置までの数 | 和が等しくなる位置が無いか、後ろに長さのある`kNotRecorded`以外があれば`std::nullopt` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `prefetcher_` | `private` | コンストラクタで受け取る。AEDの読み出しに使う |
| `partitions_` | `private` | コンストラクタで受け取る。AED継続位置の論理→物理変換に使う |
| `logger_` | `private` | コンストラクタで受け取る |
| `limits_` | `private` | `max_extents_per_file`/`max_chain_length`の上限値。コンストラクタで受け取る |

**`Limits`のフィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `max_extents_per_file` | `public` | 1ファイルあたりのエクステント数の上限（既定は`kMaxExtentsPerFile`、F-02/F-25） |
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
- **長さの和が Information Length に等しくなった後ろに続く種別 1（割り当て済み・未記録）の Allocation Descriptor は、ファイル後部とする**。
  Information Length との照合と、最後以外の長さが論理ブロックの倍数かの照合は、ファイル本体（ファイル後部を除いた Allocation Descriptor）だけで行う（`body_extent_count`）。
  `fallocate(2)` の `KEEP_SIZE` で大きさの後ろを確保したファイルを、壊れた構造と判断しないためである。
- **ファイル後部が続くとき、ファイル本体の最後のエクステントの長さをブロックの倍数に切り上げ、ファイル後部の位置をその分後ろへずらす**（`align_file_tail`）。`covered_length` はずらした後の終わりである。
  書き込みの途中のエクステント（`FileEditor` が大きさの後ろを確保するとき、本体の最後をブロックいっぱいに広げる）と同じ形にし、エクステントの間に隙間を作らないため。
  ディスクへ書くときは、`MetadataCommitter` が Information Length までに切って書く（`on_disc_extents`）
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
- ファイル本体の、最後以外のエクステント長が 2048 の整数倍でない場合、
  **読み出しは継続**しつつ `ParseFailureLog` へ記録する
- ファイル本体の長さの総和が情報長と一致しない場合は**情報長を正**とし、WARNING を記録する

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
| `TreeBuildPipeline()`（コンストラクタ） | `public` | `lock`/`range`/`statistics`/`logger`: 部品へ渡す協力者。`config`: 組み立ての構成（チャンクの大きさと、呼び出し元ごとに異なるキャッシュの上限）。いずれも本クラスより長く生きること | 部品を持たない状態で構築する | - |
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

`TreeBuildConfig`のフィールドはいずれも`public`で、`chunk`は計画の単位（既定 1 MiB）、
`metadata_cache_bytes`は`MetadataPrefetcher`のキャッシュの上限（既定 0）である。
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
- 読み出しの再試行と Allocation Descriptor の上限は、`RetryingBlockReader::Config`と`AllocationDescriptorReader::Limits`の既定値を使う
- mount と dump は`TreeBuildConfig::chunk`の既定値（1 MiB）を使う。チャンクの大きさを
  1 か所で決め、mount と dump で食い違わないようにするためである
- 2 つのフロントエンドが同じ組み立てを使うため、`rurifs_core`（`src/udf/`）に置く
  （[architecture.md](../architecture.md)「共有したいコードが生じた場合は `rurifs_core` または `rurifs_common` へ降ろす」）

---

## TreeStartAcceptance

**説明**: `VolumeAcceptance`の実装（`tree_build_pipeline.hpp`）。候補のボリュームのファイルツリーの起点
（Metadata Partition・File Set Descriptor・ルートディレクトリの File Entry）を読めるかで、`VolumeProbe::probe()`が
前の候補へ移るかを決める。マウント（`MountLifecycle::startup()`）と、`--session`を指定しない`rurifs-dump`が使う。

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
- 1 ファイルが持つ Extended Attributes Space の合計は `kMaxExtendedAttributeBytes` (256 KiB。F-28 の 1 ファイルあたりの合計をこの大きさで数える) で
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
走査が終わるようにするための上限。書き込み側の`with_xattr()`も、この数を超える空間を作らない。`DeviceNumbers`(`major`/`minor`の2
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
`*rurifs Linux XATTR`とUDF 2.60が定める識別子に対応する`user.udf.*`の2系統だけ。
値は解釈しない）。Extended Attribute 処理3段の第3段(`ExtendedAttributeReader`「説明」の
表を参照)。

**責務**: `RawExtendedAttribute`の列を`XattrEntry`の列へ写す。

**インターフェース**:
```cpp
inline constexpr std::string_view kRurifsXattrIdentifier = "*rurifs Linux XATTR";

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
| `map` | `public` | `attributes`: 解析済みの Extended Attribute（記録順）。`location`/`failures`/`path`: 記録用 | 写せた属性（`XattrEntry`の列、記録順・名前重複なし） | 写せなかった属性は`failures`へ記録し、戻り値からは除く |
| `map_attribute` | `-`（匿名名前空間） | `attribute`: 属性 1 件。`max_value_bytes`: 値の上限。`context`: 記録先・ログ・位置・パス | 写した`XattrEntry`。`*rurifs Linux XATTR`は`decode_rurifs_xattr`で、既知の UDF の識別子は`known_udf_name`の名前で読み取り専用として写す | Implementation Use でない・識別子を持たない・未知の識別子なら記録せずに`std::nullopt`。値が上限を超えれば`kUnsupportedFormat`で記録して`std::nullopt` |
| `decode_rurifs_xattr` | `-`（匿名名前空間） | `attribute`/`max_value_bytes`/`context`: 同上 | 可変部の名前長・値長に続く名前と値から作った`XattrEntry` | 名前長・値長が読めない・名前と値が属性を超える（`kTruncatedDescriptor`）、値が上限を超える（`kUnsupportedFormat`）なら記録して`std::nullopt`。名前が`is_exposable_name`に当たらなければ記録せずに`std::nullopt` |
| `is_exposable_name` | `-`（匿名名前空間） | `name`: xattr 名 | 空でなく 255 バイト以下で、`kAclNames`のどちらかか、`user.`/`security.`/`trusted.`のいずれかで始まれば`true`。ほかの`system.`は扱わない | 失敗しない |
| `kAclNames` | `-`（匿名名前空間） | - | 公開する`system.`の名前（`system.posix_acl_access`・`system.posix_acl_default`。F-29）。ファイルシステムレイヤーの`posix_acl.hpp`を include しないため、ここに持つ | - |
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
  `*rurifs Linux XATTR` (Implementation Use、識別子は `kRurifsXattrIdentifier`) と、
  UDF 2.60 が定める既知の識別子に対応する `user.udf.*` である。後者は `read_only`
  を立てる。名前を決められない属性は公開しない (媒体上には存在するため、
  `rurifs-dump --section=xattr` の raw 側には現れる)。`*UDF FreeEASpace` /
  `*UDF FreeAppEASpace` は空き領域であり中身を持たないため、既知の識別子の対応表には
  含めない
- **`kRurifsXattrIdentifier` を専用の識別子とする**。UDF は Linux の xattr を運ぶ形式を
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

// 時点を Type 1・TimeZone utc_offset_minutes の timestamp へ変換する（記録する日時。PRD F-31）
[[nodiscard]] Timestamp to_timestamp(FileTime time, std::int16_t utc_offset_minutes) noexcept;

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

// File Entry と Extended File Entry に共通する欄。icb_tag と 2 つの span は、渡した descriptor の中を指す
struct CommonIcbFields {
    const IcbTag*               icb_tag = nullptr;
    std::uint64_t               information_length = 0;
    std::uint32_t               uid = 0;
    std::uint32_t               gid = 0;
    std::uint16_t               link_count = 0;
    std::uint32_t               permissions = 0;
    std::uint64_t               unique_id = 0;
    Timestamps                  times;
    std::span<const std::byte>  allocation_descriptors;   // embedded data ならファイルの中身
    std::span<const std::byte>  extended_attributes;
    LogicalBlockAddress         extended_attribute_icb;
    bool                        has_named_streams = false;
    std::vector<TimestampIssue> timestamp_issues;         // 範囲外の TimeZone・範囲外の欄を持つ日時
};
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `read_icb_descriptor` | `physical_lba`: 読み出す物理ブロック位置。`expected_lbn`: Tag Location と照合する partition 相対の Logical Block Number(呼び出し元が `PartitionMapper` へ渡した `LogicalBlockAddress::logical_block_number`)。`prefetcher`: 読み出し経路 | 解析した`Descriptor` | 未記録の位置なら`kCorruptExtentList` |
| `to_time_point` | `stamp`: ディスク由来の`Timestamp` | UTC を基準にした`FileTime`（下記「日時の変換規則」）。欄の値によらず溢れない | 全域関数であり失敗しない |
| `to_timestamp` | `time`: 記録する時点。`utc_offset_minutes`: UTC からの差（分。−1440〜1440） | Type 1、TimeZone に`utc_offset_minutes`（12 ビットの 2 の補数）、日付と時刻に`time + utc_offset_minutes`の暦の値、秒未満をセンチ秒・100 マイクロ秒・マイクロ秒に分けた`Timestamp`。`to_time_point()`で元の時点に戻る | 全域関数であり失敗しない |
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
