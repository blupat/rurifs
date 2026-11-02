# テスト仕様書: ファイルシステムレイヤー

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
ファイルシステムレイヤーに属する対象クラスのユニットテストの観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## MetadataTree / Node

`Node` は構築済みの値をそのまま保持するだけで、整列や Deleted ビットによる除外は
行わない（呼び出し側 `DirectoryTreeBuilder` の責務。該当するテストは TU-36 を参照）。
ここでは構築した値がアクセサからそのまま取り出せることのみを確認する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-32-01 | `InodeAttr` / 子一覧 / `FileContent` / `covered_length` / `has_named_streams` を指定し、Extended Attributes Space に `nullptr` を渡して構築した `Node` | 各アクセサを呼ぶ | 構築時に渡した値がそのまま取り出せ、`xattr_spaces()` が `nullptr` を返す |
| TU-32-02 | `FileContent` に `EmbeddedData` を持つ `Node` | `content()` を呼ぶ | `std::holds_alternative<EmbeddedData>` が真になる |
| TU-32-03 | `FileContent` に `std::vector<FileExtent>` を持つ `Node` | `content()` を呼ぶ | `std::holds_alternative<std::vector<FileExtent>>` が真になる |
| TU-32-04 | `FileContent` に `SymlinkTarget` を持つ `Node` | `content()` を呼ぶ | `std::holds_alternative<SymlinkTarget>` が真になる |
| TU-32-05 | `covered_length` に `attr.size` より小さい値を指定して構築した `Node` | `covered_length()` を呼ぶ | 指定した値がそのまま返る（`size` と独立） |
| TU-32-06 | ノード 2 個（うち 1 個がルート）を持つ `MetadataTree` | 両方の ino で `node()` を呼ぶ | それぞれ対応する `Node*` が返る |
| TU-32-07 | 同上 | 存在しない ino で `node()` を呼ぶ | `nullptr` が返る |
| TU-32-08 | 同上 | `root()` を呼ぶ | ルートとして渡した `Node*` が返る |
| TU-32-09 | embedded 側と ICB 側の双方にバイト列を持つ `ExtendedAttributeSpaces` を渡して構築した `Node` | `xattr_spaces()` を呼ぶ | 渡したバイト列が両方ともそのまま取り出せる（マウント時に読んだ内容を保持する） |
| TU-32-10 | 同上の `Node` を `shared_ptr` で 2 つのツリーへ入れる | 双方から `xattr_spaces()` を呼ぶ | 同一のアドレスが返る（版をまたいで実体を共有する） |
| TU-32-11 | 3 ノードの `MetadataTree` | `inodes()` を呼ぶ | 3 ノードの inode 番号を 1 回ずつ返す |

## InodeAllocator

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-33-01 | ルート ICB 位置を指定して構築した `InodeAllocator` | ルート ICB 位置で `from_icb()` を呼ぶ | `kRootIno` (=1) が返る |
| TU-33-02 | 同上 | 同じ非ルート ICB 位置で `from_icb()` を 2 回呼ぶ | 同じ値が返る（決定的） |
| TU-33-03 | 同上 | Logical Block Number が異なる 2 つの ICB 位置で `from_icb()` を呼ぶ | 異なる値が返る |
| TU-33-04 | 同上 | Partition Reference Number だけが異なる 2 つの ICB 位置で `from_icb()` を呼ぶ | 異なる値が返る |
| TU-33-05 | 同上 | 非ルート ICB 位置で `from_icb()` を呼ぶ | `kRootIno` 以外の値が返る |
| TU-33-06 | 同じルート ICB 位置で別々に構築した 2 つの `InodeAllocator`（再マウントに当たる）。片方では、別の非ルート ICB 位置で先に `from_icb()` を呼んでおく | 同じ非ルート ICB 位置で、それぞれの `from_icb()` を呼ぶ | 同じ値が返る |

## AttrPolicy

TU-43。`InodeAttr` へマウントオプション由来のマッピングを掛ける。ここを通さずに属性を返す
経路を作らないため、`getattr` / `lookup` / `readdir` の各テストからも適用の有無を確認する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-43-01 | 既定の `AttrPolicy`（force なし、マスク 0、fallback 0）と uid=1000 / gid=1000 / mode=0644 の通常ファイル | `apply()` を呼ぶ | uid・gid・mode がいずれも入力のまま返る |
| TU-43-02 | uid が `kUnsetId`、`fallback_uid=1000` | 同上 | uid が 1000 になる |
| TU-43-03 | gid が `kUnsetId`、`fallback_gid=1000` | 同上 | gid が 1000 になる |
| TU-43-04 | uid=1000、`force_uid=42` | 同上 | uid が 42 になる |
| TU-43-05 | uid が `kUnsetId`、`force_uid=42`、`fallback_uid=1000` | 同上 | uid が 42 になる（`force_uid` があるとき `fallback_uid` は参照されない） |
| TU-43-06 | gid=1000、`force_gid=42` | 同上 | gid が 42 になる |
| TU-43-07 | gid が `kUnsetId`、`force_gid=42`、`fallback_gid=1000` | 同上 | gid が 42 になる |
| TU-43-08 | mode=0666 の通常ファイル、`file_mask=0022` | 同上 | mode の許可部が 0644 になる |
| TU-43-09 | mode=0777 のディレクトリ、`dir_mask=0022` | 同上 | mode の許可部が 0755 になる |
| TU-43-10 | mode=0666 の通常ファイル、`dir_mask=0777` / `file_mask=0` | 同上 | mode が変わらない（種別ごとに使うマスクが分かれている） |
| TU-43-11 | mode=0755 のディレクトリ、`file_mask=0777` / `dir_mask=0` | 同上 | mode が変わらない |
| TU-43-12 | mode=0644 の通常ファイル、`file_mask=0111` | 同上 | mode が 0644 のまま（マスクは許可を増やさない） |
| TU-43-13 | mode に setuid・setgid・sticky を含む通常ファイル、マスク 0 | 同上 | 3 ビットとも落ちる（読み出し専用の媒体で特権ビットを見せない） |
| TU-43-14 | 種別ビットを持つ mode、`file_mask=0777` | 同上 | 種別ビットが落ちない |
| TU-43-15 | size・時刻・ino・link_count を持つ属性 | 同上 | 許可・所有者以外の欄が入力のまま返る |

## SnapshotSource・Snapshot

TU-44。読み手が版を固定して参照するための入口。`Snapshot` を持っている間は
`SnapshotSource` の寿命に依存しないことを確かめる（F-20）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-44-01 | 根と子 1 件を持つ `MetadataTree` を与えた `SnapshotSource` | `acquire()` して `root()` を呼ぶ | 根の節点が返る |
| TU-44-02 | 同上 | `acquire()` して `node()` に子の ino を渡す | 子の節点が返る |
| TU-44-03 | 同上 | `acquire()` を 2 回呼び、両者の `root()` を比べる | 同一の節点を指す |
| TU-44-04 | 同上 | `Snapshot` を保持したまま `SnapshotSource` を破棄し、`node()` を呼ぶ | 節点が引ける |
| TU-44-05 | 同上 | `Snapshot` をコピーし、コピー元と双方から `node()` を呼ぶ | どちらからも同一の節点が引ける |
| TU-44-06 | 同上 | 木に無い ino を `node()` に渡す | `nullptr` を返す |
| TU-44-07 | 木を持たない（`nullptr` を与えた）`SnapshotSource` | `acquire()` して `root()` / `node()` を呼ぶ | いずれも `nullptr` を返す |
| TU-44-08 | 版を持たない `Snapshot` と、版を持つ `Snapshot` | `inodes()` を呼ぶ | 前者は空、後者は版の `MetadataTree::inodes()` と同じ番号 |

## FileSystem

TU-47。`SnapshotSource`・`BlockCache`・`PartitionMapper`・`AttrPolicy` を組み合わせ、
FUSE を通さずに読み出し・属性・列挙を確かめる。読み出しは常に `split()` を経由するため、
embedded data・実体・ゼロ埋めの 3 種類が 1 回の要求内で混ざる場合も対象にする。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-47-01 | immediate allocation のファイル | 先頭から全体を `read_file()` する | 内容が一致する |
| TU-47-02 | 同上 | 途中の位置から一部を読む | その範囲の内容が一致する |
| TU-47-03 | 単一エクステントのファイル | 全体を読む | 内容が一致する |
| TU-47-04 | 連続する 2 エクステントのファイル | 境界をまたぐ範囲を 1 回で読む | 両方のエクステントから連結した内容が返る |
| TU-47-05 | 1 エクステントが複数の ECC ブロックにまたがるファイル | ECC ブロック境界をまたぐ範囲を読む | 内容が一致する |
| TU-47-06 | `kNotRecorded` のエクステントを含むファイル | その範囲を読む | ゼロで埋まる |
| TU-47-07 | `kNotAllocated` のエクステントを含むファイル | その範囲を読む | ゼロで埋まる |
| TU-47-08 | 種別 0（記録済み）のエクステントに Blank Check を注入 | 先頭から読む | 0 バイトも読めないためエラーを返す |
| TU-47-09 | 同上で 1 エクステント目は健全、2 エクステント目に注入 | 両方にまたがる範囲を読む | 1 エクステント目までの長さを返す（`read_file` の仕様） |
| TU-47-10 | 大きさ 100 バイトのファイル | offset=90、size=64 で読む | 10 バイトを返す |
| TU-47-11 | 同上 | offset=100 で読む | 0 バイトを返す |
| TU-47-12 | 同上 | offset=200 で読む | 0 バイトを返す |
| TU-47-13 | `covered_length` が `size` より小さいファイル | `covered_length` の直前から読む | `covered_length` までの長さを返す |
| TU-47-14 | 同上 | `covered_length` 以降から読む | エラーを返す |
| TU-47-15 | エクステント列に隙間があるファイル | 隙間に掛かる範囲を読む | `kCorruptExtentList` を返す |
| TU-47-16 | ディレクトリ | `read_file()` する | `kIsDirectory` を返す |
| TU-47-17 | 木に無い ino | `read_file()` する | `kNotFound` を返す |
| TU-47-18 | 通常ファイル | size=0 で読む | 0 バイトを返し、装置を読まない |
| TU-47-19 | `force_uid=42` を設定した `AttrPolicy` | 通常ファイルを `getattr()` する | uid が 42 になる |
| TU-47-20 | 同上 | 根から名前で `lookup()` する | 返る属性の uid が 42 になる |
| TU-47-21 | 木に無い ino | `getattr()` する | `kNotFound` を返す |
| TU-47-22 | 子を 3 件持つディレクトリ | 存在する名前で `lookup()` する | その子の ino と属性が返る |
| TU-47-23 | 同上 | 存在しない名前で `lookup()` する | `kNotFound` を返す |
| TU-47-24 | 通常ファイル | `lookup()` する | `kNotDirectory` を返す |
| TU-47-25 | 名前昇順に並ぶ子を 8 件持つディレクトリ | 先頭・中間・末尾の名前をそれぞれ `lookup()` する | いずれも正しい子が返る |
| TU-47-26 | 子を 3 件持つディレクトリ | `readdir(cookie=0)` する | 3 件が名前昇順で返り、`first_cookie` が 0 になる |
| TU-47-27 | 同上 | `readdir(cookie=2)` する | 3 件目のみが返り、`first_cookie` が 2 になる |
| TU-47-28 | 同上 | `readdir(cookie=3)` する | 空を返し、エラーにならない |
| TU-47-29 | 同上 | `readdir(cookie=100)` する | 空を返し、エラーにならない |
| TU-47-30 | 通常ファイル | `readdir()` する | `kNotDirectory` を返す |
| TU-47-31 | 木に無い ino | `readdir()` する | `kNotFound` を返す |
| TU-47-32 | 総ブロック数と空きブロック数が既知の partition | `statfs()` を呼ぶ | `block_size` が 2048、`name_max` が 255、`free_files` が 0 で、総数・空きが partition の値と一致する |
| TU-47-69 | Physical Partition と、同じ長さ・空きを持つ Metadata Partition | `statfs()` を呼ぶ | 総数・空きが Physical Partition の値になる |
| TU-47-70 | Free Space Table の値が FFFFFFFFh の Physical Partition と、ドライブから得た空き | `statfs()` を呼ぶ | 空きがドライブから得た値になる |
| TU-47-71 | 空きが総数を超える Physical Partition | `statfs()` を呼ぶ | 空きが総数になる |
| TU-47-72 | 空きが既知の Physical Partition と、0 でないドライブから得た空き | `statfs()` を呼ぶ | 空きが Physical Partition の値のまま（ドライブから得た値を足さない） |
| TU-47-33 | 先頭が `kNotRecorded`、続いて記録済みのファイル | offset=0 で `lseek(kData)` する | 記録済みの先頭位置を返す |
| TU-47-34 | 同上 | 記録済みの途中で `lseek(kData)` する | 与えた位置をそのまま返す |
| TU-47-35 | 先頭が記録済み、続いて `kNotRecorded` のファイル | offset=0 で `lseek(kHole)` する | 未記録の先頭位置を返す |
| TU-47-36 | 同上 | 未記録の途中で `lseek(kHole)` する | 与えた位置をそのまま返す |
| TU-47-37 | 全体が記録済みのファイル | `lseek(kHole)` する | ファイルの大きさを返す |
| TU-47-38 | 全体が `kNotRecorded` のファイル | `lseek(kData)` する | `kNoDataAtOffset` を返す |
| TU-47-39 | 大きさ 100 バイトのファイル | offset=100 で `lseek()` する | `kNoDataAtOffset` を返す |
| TU-47-40 | immediate allocation のファイル | `lseek(kData)` する | 与えた位置を返す |
| TU-47-66 | immediate allocation のファイル | `lseek(kHole)` する | ファイルの大きさを返す |
| TU-47-41 | `covered_length` が `size` より小さいファイル | `covered_length` 以降で `lseek(kData)` する | 与えた位置を返す（安全側に倒す） |
| TU-47-67 | `covered_length` が `size` より小さいファイル | `covered_length` 以降で `lseek(kHole)` する | `kNoDataAtOffset` を返す |
| TU-47-42 | シンボリックリンク | `lseek()` する | `kNoDataAtOffset` を返す |
| TU-47-43 | エクステントを持つファイル | `lseek()` する | 発行コマンド数が変わらない（メタデータだけで決まる） |
| TU-47-44 | 復元済みのシンボリックリンク | `readlink()` する | 復元した文字列を返す |
| TU-47-45 | 通常ファイル | `readlink()` する | `kUnsupportedFileType` を返す |
| TU-47-46 | 復元に失敗したシンボリックリンク | `readlink()` する | `kBrokenSymlink` を返す |
| TU-47-47 | 木に無い ino | `readlink()` する | `kNotFound` を返す |
| TU-47-48 | シンボリックリンク | `read_file()` する | 0 バイトを返す（read(2) の対象ではない） |
| TU-47-49 | 存在しない Partition Reference Number を指すエクステント | `read_file()` する | `kCorruptExtentList` を返す |
| TU-47-50 | すべての子より後ろに並ぶ名前 | `lookup()` する | `kNotFound` を返す |
| TU-47-51 | 版を持たない `SnapshotSource` | `statfs()` を呼ぶ | `total_files` が 0 になる |
| TU-47-52 | 木に無い ino | `lookup()` する | `kNotFound` を返す |
| TU-47-53 | partition の長さの内側だが媒体の外を指すエクステント | `read_file()` する | `kDeviceIo` を返す |
| TU-47-54 | 木に無い ino | `lseek()` する | `kNotFound` を返す |
| TU-47-55 | ドライブから読む必要のある 2 つの読み出し要求を、先の要求がドライブを読んでいる途中で後の要求が受け付けられる順で同時に処理する | `read_file()` を 2 つのスレッドから呼ぶ | ドライブへの READ が、先の要求のブロックをすべて読んでから後の要求のブロックを読む順になる |
| TU-47-56 | 装置の読み出しが失敗するエクステントを持つファイル | `read_file()` を呼ぶ | エラーを返した後、終えていない `Turn` が残っていない（後の要求へ `Turn` を渡す） |
| TU-47-57 | 1 つのエクステントのファイルを先頭から順に 2 回読む | 2 回目の `read_file()` の後に `read_ahead()` を呼ぶ | 2 回目の読み出し範囲の直後から、同じエクステントの中の ECC ブロックがキャッシュに入る（以後の読み出しで装置を読まない） |
| TU-47-58 | 先読みの範囲がエクステントの終わりを越える | `read_ahead()` を呼ぶ | 次のエクステントのブロックを読まない |
| TU-47-59 | 先読みの範囲の先頭がゼロで埋める区間（未割り付け） | 同上 | 装置を読まない |
| TU-47-60 | 先読みの途中で読めないブロックがある | 同上 | そこで先読みをやめ、エラーを返さない。それより後のブロックを読まない |
| TU-47-61 | 存在しない inode | `read_ahead()` を呼ぶ | 何もしない |
| TU-47-62 | 先読みの範囲が Allocation Descriptor で解決できた範囲の外 / ファイルの末尾より後 | 同上 | 装置を読まない |
| TU-47-63 | 先読みの範囲のエクステントが存在しない partition を指す | 同上 | 装置を読まない |
| TU-47-64 | 先読みの範囲の途中にキャッシュ済みのブロックがあり、その手前で 1 つ以上読んだ | 同上 | キャッシュ済みのブロックで止め、それより後を読まない |
| TU-47-65 | 先読みの範囲の先頭がキャッシュ済みのブロック（直前に読んだ ECC ブロックの残り） | 同上 | 先頭のキャッシュ済みのブロックを飛ばし、続くブロックを読む |
| TU-47-68 | メディア交換を検出した `DeviceIoLock` の上の `FileSystem` と、検出していない `FileSystem` | `FileSystem::medium_changed()` を呼ぶ | 前者は `true`、後者は `false` |

## XattrView

TU-49。`Node` が保持する `RawExtendedAttribute` の列を `listxattr` / `getxattr` の
返し方へ写す。`Node` の中だけで完結し、装置を読まない（F-08 の前提）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-49-01 | `user.foo` を 1 件持つ `Node` | 十分な大きさのバッファで `list()` する | `user.foo` と終端の NUL を書き、9 を返す |
| TU-49-02 | 同上 | 大きさ 0 のスパンで `list()` する | 9 を返し、何も書かない |
| TU-49-03 | 同上 | 大きさ 8 のスパンで `list()` する | `kBufferTooSmall` を返す |
| TU-49-04 | 属性を 1 件も持たない `Node` | `list()` する | 0 を返す |
| TU-49-05 | Extended Attributes Space そのものを持たない `Node` | `list()` する | 0 を返す |
| TU-49-06 | `user.foo` を 1 件持つ `Node` | 十分な大きさのバッファで `get("user.foo")` する | 値を書き、値の長さを返す |
| TU-49-07 | 同上 | 大きさ 0 のスパンで `get("user.foo")` する | 値の長さを返し、何も書かない |
| TU-49-08 | 同上 | 値より 1 バイト小さいスパンで `get("user.foo")` する | `kBufferTooSmall` を返す |
| TU-49-09 | 同上 | `get("user.bar")` する | `kNoXattr` を返す |
| TU-49-10 | `trusted.x` を持つ `Node`、`has_cap_sys_admin=false` | `list()` する | `trusted.x` が現れない |
| TU-49-11 | 同上 | `get("trusted.x")` する | `kNoXattr` を返す |
| TU-49-12 | 同上、`has_cap_sys_admin=true` | `list()` する | `trusted.x` が現れる |
| TU-49-13 | 同上、`has_cap_sys_admin=true` | `get("trusted.x")` する | 値を返す |
| TU-49-14 | File Entry に embedded された Extended Attributes Space と EA ICB の双方に属性を持つ `Node` | `list()` する | 双方の名前が並び、embedded 側が先に現れる |


---

## ReadAhead

開いたファイル 1 つの先読みの状態から、次に先読みする範囲を計算する。I/O を持たない。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-59-01 | 初めての読み出し | `on_read()` を呼ぶ | 空の範囲を返す |
| TU-59-02 | 直前の読み出しの直後から読む | 同上 | 読み出しの終わりから 256 KiB の範囲を返す |
| TU-59-03 | 順番どおりの読み出しを続ける | 繰り返し `on_read()` を呼ぶ | 先読み量が 256 KiB から倍になり、4 MiB で止まる |
| TU-59-04 | 先読み済みの残りが先読み量の半分より多い | `on_read()` を呼ぶ | 空の範囲を返す（先読みを細切れにしない） |
| TU-59-05 | 先読み済みの残りが先読み量の半分以下 | 同上 | 先読み済みの終わりから先読み量の範囲を返す |
| TU-59-06 | 直前の終わりから 4 MiB を超えて離れた位置 / 4 MiB を超えて手前の位置を読む | 同上 | 空の範囲を返し、次の順番どおりの読み出しで 256 KiB から始め直す |
| TU-59-07 | 直前の終わりから 4 MiB 以内だが直後ではない位置（ページキャッシュで飛んだ要求） | 同上 | 順番どおりとして扱う |
| TU-59-08 | 長さ 0 の読み出し（ファイル末尾） | 同上 | 空の範囲を返し、状態を変えない |
| TU-59-09 | 先読み量を増やしていく途中で、先読み済みの残りが今の先読み量の半分を超える | `on_read()` を呼ぶ | 空の範囲を返す |
| TU-59-10 | 先読み済みの残りが今の先読み量の半分を超える状態で、直前の終わりより手前、差が 4 MiB 以内の位置を読む（カーネルの先読み要求が順不同で届いた） | `on_read()` を呼び、続けて順番どおりに読む | 手前の読み出しでは空の範囲を返し、先読み量を 0 に戻さない（続く読み出しで倍にした量を返す） |

## unrecorded_check

ファイルのエクステントが記録済み範囲の外を指すかを判定し、全ファイルを名前順に辿って数える（PRD F-19 のマウント時の一括検証）。I/O を持たない。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-60-01 | 種別 0 のエクステントがすべて記録済み範囲に収まる | `refers_to_unrecorded()` を呼ぶ | `false` |
| TU-60-02 | 種別 0 のエクステントの 1 つが記録済み範囲の外を指す | 同上 | `true` |
| TU-60-03 | 記録済み範囲の外を指すのが種別 1・種別 2 のエクステントだけ | 同上 | `false`（媒体の内容を指していない） |
| TU-60-04 | 物理位置へ写せないエクステント | 同上 | `false`（写せなかったことは別に記録されている） |
| TU-60-05 | 範囲外を指すファイルが 7 件あり、サブディレクトリを持つツリー | `find_files_referencing_unrecorded(..., 5)` を呼ぶ | 総数が 7、パスが名前順に辿った最初の 5 件（`/` 区切りの絶対パス） |
| TU-60-06 | 範囲外を指すファイルが無いツリー | 同上 | 総数が 0、パスが空 |
| TU-60-07 | 祖先を子として持つ（循環した）ツリー | 同上 | 循環を辿らずに終わる |
| TU-60-08 | ルートを持たないツリー | 同上 | 総数が 0 |
| TU-60-09 | 総数 7、パス 5 件の結果 | `report_files_referencing_unrecorded()` を呼ぶ | WARNING が、総数の行・5 件のパスを 1 件 1 行・`... 2 more (truncated; see blurayfs-dump --section=tree)` の行の順に出る |
| TU-60-10 | 総数 5、パス 5 件の結果 | 同上 | 総数の行と 5 件のパスの行が出て、残りの件数の行は出ない |
| TU-60-11 | 総数 0 の結果 | 同上 | 何も出さない |

