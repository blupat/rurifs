# 機能設計書: ファイルシステムレイヤー

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
ファイルシステムレイヤーのクラス図とクラス詳細（責務・インターフェース・依存関係・設計上の要点）を定める。

親文書との境界は次のとおり:

- **本書に書く**: ファイルシステムレイヤーに属する各クラスの設計
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。横断的な話題
  （データモデル定義・アルゴリズム設計・エラーハンドリング）は
  `functional-design-data-model.md`・`functional-design-algorithms.md`・
  `functional-design-error-handling.md`にある

---

## クラス図

```mermaid
classDiagram
    class FileSystem {
        -SnapshotSource& tree_
        -BlockCache& cache_
        -PartitionMapper& mapper_
        -AttrPolicy policy_
        -uint64 drive_free_blocks_
        +acquire_snapshot() Snapshot
        +begin_read() Turn
        +read_file(snap: Snapshot, ino: Ino, off, out: span~byte~, turn: Turn&) Result~size_t~
        +read_ahead(snap, ino, range: ReadAheadRange, turn: Turn&) void
        +lookup(snap: Snapshot, parent: Ino, name) Result~InodeAttr~
        +readdir(snap: Snapshot, ino: Ino, cookie) Result~DirSpan~
        +getattr(snap: Snapshot, ino: Ino) Result~InodeAttr~
        +readlink(snap: Snapshot, ino: Ino) Result~string_view~
        +statfs() FsStat
        +medium_changed() bool
        +lseek(snap: Snapshot, ino: Ino, off, target: SeekTarget) Result~uint64~
        -split(node: Node, off, size) Result~vector~Segment~~
        -resolve_lba(seg: Segment, advance) Result~Lba~
        -apply_policy(attr: InodeAttr) InodeAttr
        -fill_segment(seg: Segment, target: span~byte~, filled: size_t&, turn: Turn&) Result~void~
        -fill_physical(seg: Segment, target: span~byte~, filled: size_t&, turn: Turn&) Result~void~
    }

    class AttrPolicy {
        +optional~uint32~ force_uid
        +optional~uint32~ force_gid
        +uint32 fallback_uid
        +uint32 fallback_gid
        +uint32 file_mask
        +uint32 dir_mask
        +apply(attr: InodeAttr) InodeAttr
    }

    class Segment {
        +uint64 file_offset
        +uint64 length
        +SegmentSource source
        +LogicalBlockAddress location
        +uint32 block_offset
        +span~const byte~ embedded
    }

    class SegmentSource {
        <<enumeration>>
        kEmbedded
        kPhysical
        kZeroFill
    }

    class DirSpan {
        +span~const DirEntry~ entries
        +uint64 first_cookie
    }

    class SnapshotSource {
        -atomic~shared_ptr~MetadataTree~~ current_
        +acquire() Snapshot
    }

    class Snapshot {
        -shared_ptr~MetadataTree~ version_
        +node(ino: Ino) Node*
        +root() Node*
        +node_count() uint64
        +inodes() vector~Ino~
    }

    class MetadataTree {
        -HashMap~Ino~ nodes_
        -shared_ptr~Node~ root_
        +node(ino: Ino) Node*
        +root() Node*
        +node_count() uint64
        +inodes() vector~Ino~
    }

    class Node {
        -InodeAttr attr_
        -vector~DirEntry~ children_
        -FileContent content_
        -shared_ptr~ExtendedAttributeSpaces~ xattr_spaces_
        -uint64 covered_length_
        -bool has_named_streams_
        +attr() InodeAttr&
        +children() span~DirEntry~
        +content() FileContent&
        +xattr_spaces() ExtendedAttributeSpaces*
        +covered_length() uint64
        +has_named_streams() bool
    }

    class InodeAllocator {
        -LogicalBlockAddress root_addr_
        +from_icb(addr: LogicalBlockAddress) Ino
    }

    class XattrView {
        -vector~XattrEntry~ entries_
        +list(buf: span~char~) Result~size_t~
        +get(name, buf: span~byte~) Result~size_t~
        -find_stored(name) XattrEntry*
    }

    FileSystem ..> Segment
    Segment ..> SegmentSource
    FileSystem ..> DirSpan
    FileSystem *-- AttrPolicy
    FileSystem --> SnapshotSource
    SnapshotSource ..> Snapshot
    Snapshot o-- MetadataTree
    MetadataTree *-- Node
    XattrView ..> Node
```

> `MetadataTree` と `Node` は **構築完了後に不変**である (F-20)。
> 可変な操作を持たせないため、公開するのは const アクセサのみとする。

## FileSystem（論理層）

**説明**: inodeとファイル内オフセットの世界を扱う論理層。LBAを知るのはこの層が
最後で、物理層（`BlockCache`）より上にはLBAを漏らさない。読み出しは必ず`split()`
を経由し、要求範囲を取得元ごとの区間へ分けてから合成する。属性を外へ出す経路は
`apply_policy()`の1本に集約する（`Node::attr()`が返すのはディスク上の生の値で
あり、これを上位層へ直接渡さない。F-21）。

**責務**: inode とファイル内オフセットの世界を扱う。LBA を知るのはこの層が最後で、
物理層 (`BlockCache`) より上には LBA を漏らさない。

```cpp
class FileSystem {
public:
    enum class SeekTarget : std::uint8_t { kData, kHole };

    FileSystem(const SnapshotSource& tree, BlockCache& cache, ReadOrder& order,
              PartitionMapper& mapper, AttrPolicy policy,
              std::uint64_t drive_free_blocks) noexcept;

    FileSystem(const FileSystem&) = delete;
    FileSystem& operator=(const FileSystem&) = delete;

    // スナップショットの取得。読み取り経路でロックを取らない (F-20)
    [[nodiscard]] Snapshot acquire_snapshot() const;

    // 読み出し 1 回分の Turn を取る（ReadOrder::begin()）
    [[nodiscard]] ReadOrder::Turn begin_read();

    // F-20 の構造的制約: 要求範囲を区間に分割し、区間ごとの取得結果を合成する。
    // Turn を受け取らない版は、内部で Turn を取って委譲する
    [[nodiscard]] Result<std::size_t> read_file(const Snapshot& snap, Ino ino,
                                                std::uint64_t offset, std::span<std::byte> out);
    [[nodiscard]] Result<std::size_t> read_file(const Snapshot& snap, Ino ino,
                                                std::uint64_t offset, std::span<std::byte> out,
                                                ReadOrder::Turn& turn);

    // 応答の後に同じ Turn の中で呼ぶ。範囲は応答の前に ReadAhead::on_read() で決めておく。失敗を返さない
    void read_ahead(const Snapshot& snap, Ino ino, ReadAheadRange range, ReadOrder::Turn& turn);

    [[nodiscard]] Result<InodeAttr> lookup(const Snapshot& snap, Ino parent,
                                           std::string_view name) const;
    [[nodiscard]] Result<DirSpan>   readdir(const Snapshot& snap, Ino ino,
                                            std::uint64_t cookie) const;
    [[nodiscard]] Result<InodeAttr> getattr(const Snapshot& snap, Ino ino) const;
    [[nodiscard]] Result<std::string_view> readlink(const Snapshot& snap, Ino ino) const;
    [[nodiscard]] FsStat            statfs() const noexcept;  // 失敗しない (M3-b で Result を外した)
    [[nodiscard]] bool              medium_changed() const noexcept;

    // lseek(SEEK_HOLE / SEEK_DATA) (F-02)。
    // FileExtent 列の走査のみで解決し、ディスク I/O を一切発行しない。
    // 既に目的の種別の領域にいる場合は offset をそのまま返す。
    // offset >= size なら ENXIO、offset < 0 なら EINVAL。
    // ファイル末尾は常に穴として扱うため、SEEK_HOLE は最悪でも size を返す。
    [[nodiscard]] Result<std::uint64_t> lseek(const Snapshot& snap, Ino ino,
                                              std::uint64_t offset, SeekTarget target) const;

private:
    // 区間ごとの取得元。P0 は kPhysical と kZeroFill のみ。
    // P1 で先頭に kDirty が加わる (F-26)。
    // P1 の部分書き換え (F-31) はこの区間構造の上に載る:
    // 書き込みは論理ブロック境界へ丸められ、端の部分ブロックだけが
    // kPhysical から読み出されて結合される (read-modify-write)
    enum class SegmentSource : std::uint8_t { kEmbedded, kPhysical, kZeroFill /*, kDirty (P1) */ };
    struct Segment {
        std::uint64_t file_offset = 0;
        std::uint64_t length = 0;
        SegmentSource source = SegmentSource::kZeroFill;
        // kPhysical のみ有効。物理 LBA ではなく論理アドレスを持つのは、
        // Metadata Partition の partition mapping が連続とは限らないためである。区間内を進むたびに
        // resolve_lba() で写す
        LogicalBlockAddress location;
        // kPhysical のみ有効。location の先頭から区間の先頭までのバイト数。
        // Allocation Descriptor の長さは論理ブロックの倍数とは限らない
        std::uint32_t block_offset = 0;
        // kEmbedded のみ有効。ICB 内の実体のうち、この区間に当たる範囲
        std::span<const std::byte> embedded;
    };

    // 属性を外へ出す唯一の経路 (F-21)
    [[nodiscard]] InodeAttr apply_policy(const InodeAttr& attr) const noexcept;

    // 解決できなかった範囲への要求は EIO を返す (F-02)
    [[nodiscard]] Result<std::vector<Segment>> split(const Node& node,
                                                     std::uint64_t offset,
                                                     std::uint64_t size) const;

    [[nodiscard]] Result<Lba> resolve_lba(const Segment& segment, std::uint64_t advance) const;

    // read_file() から区間ごとに呼ばれる。filled へ埋めた分を積み増す
    [[nodiscard]] Result<void> fill_segment(const Segment& segment, std::span<std::byte> target,
                                            std::size_t& filled, ReadOrder::Turn& turn);

    // fill_segment() のうち kPhysical 区間を担当する。BlockCache::read_block() 経由
    [[nodiscard]] Result<void> fill_physical(const Segment& segment, std::span<std::byte> target,
                                             std::size_t& filled, ReadOrder::Turn& turn);

    // 先読みの区間 1 つ（1 つのエクステント）の ECC ブロックを順に BlockCache::prefetch_block() する
    void prefetch_segment(const Segment& segment, ReadOrder::Turn& turn);

    const SnapshotSource& tree_;
    BlockCache&           cache_;
    ReadOrder&            order_;
    PartitionMapper&      mapper_;
    AttrPolicy            policy_;   // F-21
    std::uint64_t         drive_free_blocks_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FileSystem()`（コンストラクタ） | `public` | `tree`: メタデータツリーの版元。`cache`: 物理層のキャッシュ。`order`: 装置からの読み出しの順番（`ReadOrder`）。`mapper`: partition mapping。`policy`: F-21の属性ポリシー。`drive_free_blocks`: マウントのときにドライブから得た空きのブロック数（Free Space Table の値が`kUnknownFreeSpace`の partition の空きとして使う） | - | - |
| `acquire_snapshot` | `public` | なし | 現在の版を固定した持ち手（`Snapshot`）。要求1件のあいだ保持する (F-20) | 失敗しない |
| `begin_read` | `public` | なし | 受付順の`Turn`（`order_.begin()`） | 失敗しない |
| `read_ahead` | `public` | `snap`/`ino`: 読んだ対象。`range`: `ReadAhead::on_read()`が返した先読みの範囲。`turn`: 応答した要求の`Turn` | なし。`range`の先頭区間が`kPhysical`なら、その区間の ECC ブロックを先読みする | 失敗しない（先読みの失敗は無視する） |
| `read_file` | `public` | `snap`: 版を固定した持ち手。`ino`: 読む対象。`offset`: ファイル先頭からのバイトオフセット。`out`: 書き込み先 | 埋めたバイト数。`turn`を受け取らない版は呼び出しの先頭で`order_`から`Turn`を取る。装置から読むときは`Turn`の順に読む。末尾を越える要求は0バイト。途中の区間で失敗したときはそこまでに埋めた長さを返す | 1バイトも埋められなかったときだけ`Error` |
| `lookup` | `public` | `snap`: 版。`parent`: 親ディレクトリのino。`name`: 子の名前 | 子の属性（`InodeAttr`、`AttrPolicy`適用済み） | 見つからなければ`Error` |
| `readdir` | `public` | `snap`: 版。`ino`: 対象。`cookie`: 前回応答の続きを示す位置 | `cookie`以降の子（`DirSpan`）。`cookie`が要素数以上なら空（エラーにしない） | - |
| `getattr` | `public` | `snap`: 版。`ino`: 対象 | 属性（`InodeAttr`、`AttrPolicy`適用済み） | 見つからなければ`Error` |
| `readlink` | `public` | `snap`: 版。`ino`: 対象 | 復元済みのリンク先（`snap`が生きている間だけ有効） | シンボリックリンクでなければ`Error` |
| `statfs` | `public` | なし | ボリュームの容量とノード数（`FsStat`）。総数・空きは Metadata Partition を除いた partition の値で、Free Space Table の値が`kUnknownFreeSpace`の partition があれば、その空きとして`drive_free_blocks_`を 1 回足し、空きは総数で切り詰める。読み取り専用のため`free_files`は0 | 失敗しない |
| `medium_changed` | `public` | なし | `cache_.medium_changed()`。マウント中にメディアが交換された（強制排出を含む）か。`FuseAdapter`が要求ごとに見る (F-10) | 失敗しない |
| `lseek` | `public` | `snap`: 版。`ino`: 対象。`offset`: 探索開始位置。`target`: `kData`/`kHole` | `FileExtent`列の走査だけで解決した位置。既に目的の種別の領域にいれば`offset`をそのまま返す。ファイル末尾は常に穴として扱う | - |
| `apply_policy` | `private` | `attr`: ディスク上の生の属性 | `AttrPolicy::apply()`を通した属性 | 失敗しない |
| `split` | `private` | `node`: 対象ノード。`offset`/`size`: 要求範囲 | 要求範囲を取得元ごとに分けた`Segment`列 | 解決できなかった範囲への要求は`EIO` |
| `resolve_lba` | `private` | `segment`: 対象区間。`advance`: 区間先頭からの進み | 区間内の現在位置に対応する物理LBA | partition mapping に失敗すれば`Error` |
| `fill_segment` | `private` | `segment`: 対象区間。`target`: 書き込み先。`filled`: 埋めた累計（呼び出し側で積み増す）。`turn`: この要求の`Turn` | なし（`Result<void>`）。区間の種別に応じて埋める（`kEmbedded`はICB内実体をコピー、`kZeroFill`はゼロ埋め、`kPhysical`は`fill_physical`へ委譲） | 下位層の失敗をそのまま返す |
| `prefetch_segment` | `private` | `segment`: 先読みする区間。`turn`: 要求の`Turn` | なし。区間の ECC ブロックを順に`prefetch_block()`し、`kStopped`、または 1 つ以上読んだ後の`kCached`で止める | 失敗しない |
| `fill_physical` | `private` | 同上 | なし（`Result<void>`）。`resolve_lba`→`BlockCache::read_block()`（`turn`を渡す）で物理層から埋める | `BlockCache::read_block`の失敗をそのまま返す |
| `readable_length` | `-`（匿名名前空間） | `node`: 対象ノード。`embedded`: 埋め込みデータ（無ければ`nullptr`） | 読める長さ。埋め込みデータなら Information Length と実体の長さの小さい方（破損した媒体では実体が短いことがある）、それ以外は Information Length | 失敗しない |
| `seek_without_extents` | `-`（匿名名前空間） | `node`: エクステントの列を持たないノード。`offset`: 探索開始位置。`size`: ファイルの長さ。`want_hole`: `kHole`を探すか | 埋め込みデータは全体がデータであるため、`kHole`ならファイル末尾、`kData`なら`offset` | シンボリックリンクなら`kNoDataAtOffset` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `tree_` | `private` | メタデータツリーの版元。`acquire_snapshot()`がここから`Snapshot`を取る |
| `cache_` | `private` | 物理層のブロックキャッシュ |
| `order_` | `private` | 装置からの読み出しを受付順に行うための`ReadOrder` |
| `mapper_` | `private` | LBA解決に使う partition mapping |
| `policy_` | `private` | `apply_policy()`が適用する属性ポリシー (F-21) |
| `drive_free_blocks_` | `private` | マウントのときにドライブから得た空きのブロック数。`statfs()`が、Free Space Table の値が`kUnknownFreeSpace`の partition の空きとして使う |

**依存関係**: `SnapshotSource`(メタデータツリー) / `BlockCache` / `ReadOrder` / `ReadAhead` / `PartitionMapper` / `AttrPolicy`

**設計上の要点**:
- **ファイルの読み出しは、受け取った要求の順に、要求の単位で装置から読む**（`ReadOrder`）。複数のスレッドが同時に
  要求を処理しても、装置への READ が位置の順に並ぶようにするためである。キャッシュに当たる範囲は順番を待たない
- **先読みは 1 つのエクステントの中まで**とする（`read_ahead()` は範囲の先頭区間だけを使う）。ゼロで埋める区間は読まない。
  `prefetch_segment()` は先頭の既にキャッシュにあるブロック（直前に読んだ ECC ブロックの残り）を飛ばし、1 つ以上読んだ後に
  キャッシュにあるブロックに当たったら止める
- `read_file` は **必ず `split()` を経由**する。P0 では区間が 1 つになる場合が大半だが、
  「1 回の read を単一の連続エクステントとしてしか扱えない」実装を採らない (F-20)
- `kZeroFill` は **`ExtentKind::kNotRecorded` / `kNotAllocated` のみ**に対応する。
  すなわち「**どの Allocation Descriptor も指していない、あるいは未記録と宣言された範囲**」だけがゼロになる。
  種別 0 の Allocation Descriptor が指す範囲は、たとえ物理的に未記録であっても `kPhysical` として扱い、
  ゼロ埋めしない(下位層が Blank Check を返した場合は `EIO`。F-02 / F-13)。
  この層の分離により、「未記録だからゼロ」と「構造的に破損しているから `EIO`」が混同されない
- ファイル末尾を越える範囲は区間に含めず短い読み出しとして返す
  (F-26 の「末尾を越える読み出しは 0 バイト」)
- `statfs()` の `total_blocks` / `free_blocks` は `PartitionEntry` の値を用い、
  `total_files` はメタデータツリーのノード数を用いる。**読み取り専用マウントでは
  `free_files` を 0 とする** (F-01)
  - **Metadata Partition は数えない。** Metadata Partition は Physical Partition の中の領域であり、
    数えると同じ領域を 2 回数える。ファイルの中身を置くのは Physical Partition である
  - **Free Space Table の値が `kUnknownFreeSpace`（FFFFFFFFh）の partition が 1 つでもあれば（`has_unknown_free_space()`）、それらの空きとして `drive_free_blocks_` を 1 回だけ足す。**
    UDF 2.60 は Pseudo OverWrite の partition の Free Space Table の値を FFFFFFFFh にすると定めており、空きはディスクに記録されない。
    `drive_free_blocks_` はマウントのときにドライブのトラックの Free Blocks から求めた値である
    （functional-design-fuse.md「MountLifecycle」）。`PartitionEntry::free_blocks` は書き換えない
  - **空きが総数を超えるときは、空きを総数にする。** 使用容量（総数 − 空き）が負にならないためである
  - 空きはマウントのしかたと関係しない。読み取り専用であることは `ST_RDONLY` で示し、空きを 0 にして示さない
- **`AttrPolicy::apply()` を通さずに `InodeAttr` を外へ出さない** (F-21)。
  `lookup` / `getattr` / `readdir`(`readdirplus` を含む)の全経路が同じ 1 つの関数を通る。
  `Node::attr()` が返すのはディスク上の生の値であり、これを FUSE レイヤーへ直接渡さない

## AttrPolicy

**説明**: `FileSystem::apply_policy()`が呼ぶ、唯一の属性変換規則 (F-21)。
uid/gidの強制置換とフォールバック、パーミッションマスクの適用をまとめて持つ。

**責務**: ディスク上の生の`InodeAttr`を、公開してよい属性へ変換する規則を1箇所に持つ (F-21)。

```cpp
struct AttrPolicy {
    static constexpr std::uint32_t kUnsetId = kUnsetOwnerId;

    std::optional<std::uint32_t> force_uid;
    std::optional<std::uint32_t> force_gid;
    std::uint32_t                fallback_uid = 0;
    std::uint32_t                fallback_gid = 0;
    std::uint32_t                file_mask = 0;
    std::uint32_t                dir_mask = 0;

    [[nodiscard]] InodeAttr apply(InodeAttr attr) const noexcept;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `apply` | `public` | `attr`: ディスク上の生の属性（値渡しで受け取り、そのまま変換して返す） | `force_uid`/`force_gid`があれば強制置換、`kUnsetId`のままならフォールバック値を使い、`file_mask`/`dir_mask`でモードを絞った`InodeAttr` | 失敗しない |
| `resolve_id` | `-`（匿名名前空間） | `recorded`: ディスク上の uid / gid。`forced`: 強制する値。`fallback`: フォールバック値 | `forced`があればその値、`recorded`が`kUnsetId`なら`fallback`、それ以外は`recorded` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `force_uid` | `public` | 全ファイルのuidをこの値に強制する。`nullopt`なら強制しない |
| `force_gid` | `public` | 同上、gid |
| `fallback_uid` | `public` | ディスク上のuidが`kUnsetId`のときに使う値 |
| `fallback_gid` | `public` | 同上、gid |
| `file_mask` | `public` | 通常ファイルのモードに適用するマスク |
| `dir_mask` | `public` | ディレクトリのモードに適用するマスク |

**依存関係**: `InodeAttr`（`functional-design-data-model.md`）

**設計上の要点**:
- **`FileSystem::apply_policy()`を通さずに`InodeAttr`を外へ出さない** (F-21)。
  本構造体はその変換規則の実体であり、判定を1箇所に集める

## SnapshotSource

**説明**: 現在の版（`MetadataTree`）を保持し、`FileSystem`はここから`Snapshot`を取る。
ルートポインタの保持者であり、P1でここへ差し替え機構（`publish()`）が入る。

**責務**: メタデータツリーの現在の版を保持し、要求ごとに`Snapshot`を発行する (F-20)。

```cpp
class SnapshotSource {
public:
    SnapshotSource() noexcept = default;

    explicit SnapshotSource(std::shared_ptr<const MetadataTree> version) noexcept
        : current_(std::move(version)) {}

    [[nodiscard]] Snapshot acquire() const noexcept;
    // P1: publish(std::shared_ptr<const MetadataTree>) をここへ追加する

private:
    // std::atomic_load(&shared_ptr) は C++20 で非推奨であり、置き換え先はこちら。
    std::atomic<std::shared_ptr<const MetadataTree>> current_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `SnapshotSource()`（既定コンストラクタ） | `public` | なし | 版を持たない`SnapshotSource` | - |
| `SnapshotSource()`（コンストラクタ） | `public explicit` | `version`: 初期の版 | - | - |
| `acquire` | `public` | なし | 現在の版を固定した持ち手（`Snapshot`） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `current_` | `private` | 現在の版を指す`std::atomic<std::shared_ptr<const MetadataTree>>`。**`private`に閉じる**。差し替えの機構（P1の`publish()`）を外へ出さないため、現在の版を指すポインタを公開しない |

**依存関係**: `MetadataTree` / `Snapshot`（`acquire`の戻り値）

**設計上の要点**:
- `std::atomic_load(&shared_ptr)` は C++20 で非推奨だが、`std::atomic<std::shared_ptr<T>>`
  へ置き換え可能な形に閉じ込める(`SnapshotSource` の内部のみ)

## Snapshot

**説明**: リクエストスコープの RAII ハンドル。保持中はバージョンが解放されないことを
保証する。版を持たない`Snapshot`も作れる。

**責務**: 要求1件のあいだメタデータツリーの版を固定し、保持中はノードが解放されないことを保証する (F-20)。

```cpp
class Snapshot {
public:
    Snapshot() noexcept = default;

    explicit Snapshot(std::shared_ptr<const MetadataTree> version) noexcept
        : version_(std::move(version)) {}

    [[nodiscard]] const Node*   node(Ino ino) const noexcept;
    [[nodiscard]] const Node*   root() const noexcept;
    [[nodiscard]] std::uint64_t node_count() const noexcept;
    [[nodiscard]] std::vector<Ino> inodes() const;

private:
    std::shared_ptr<const MetadataTree> version_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `Snapshot()`（既定コンストラクタ） | `public` | なし | 版を持たない`Snapshot`。`node()`/`root()`は`nullptr`、`node_count()`は0を返す | - |
| `Snapshot()`（コンストラクタ） | `public explicit` | `version`: 固定する版 | - | - |
| `node` | `public` | `ino`: 引きたいinode番号 | 対応するノード。版が無いか`ino`が無ければ`nullptr` | 失敗しない（全域関数） |
| `root` | `public` | なし | ルートノード。版が無ければ`nullptr` | 失敗しない |
| `node_count` | `public` | なし | 保持しているノード数（`statfs()`の`f_files`に使う）。版が無ければ0 | 失敗しない |
| `inodes` | `public` | なし | 版の`MetadataTree::inodes()`。版が無ければ空。メディア交換の後にカーネルのキャッシュを捨てさせる対象（functional-design-fuse.md「MountLifecycle」） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `version_` | `private` | 固定したメタデータツリーの版。保持中はこの`shared_ptr`が解放を防ぐ |

**依存関係**: `MetadataTree`

## MetadataTree

**説明**: マウント中に生存する不変のツリー（P0では1バージョンのみ存在する）。
`Node`はバージョン単位で不変（F-20）であり、構築完了後いかなるフィールドも
変更されない。`Node`自体の詳細は`functional-design-data-model.md`「Node」を参照。

**責務**: メタデータツリーをバージョン付きの不変データ構造として提供する (F-20)。

```cpp
class MetadataTree {
public:
    MetadataTree(std::unordered_map<Ino, std::shared_ptr<const Node>> nodes,
                std::shared_ptr<const Node> root) noexcept;

    [[nodiscard]] const Node*   node(Ino ino) const noexcept;  // ハッシュ表引き
    [[nodiscard]] const Node*   root() const noexcept;
    [[nodiscard]] std::uint64_t node_count() const noexcept;   // statfs() の f_files (F-01)
    [[nodiscard]] std::vector<Ino> inodes() const;

private:
    std::unordered_map<Ino, std::shared_ptr<const Node>> nodes_;
    std::shared_ptr<const Node>                           root_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `MetadataTree()`（コンストラクタ） | `public` | `nodes`: 全ノードの表。`root`: ルートノード | - | - |
| `node` | `public` | `ino`: 引きたいinode番号 | 対応するノード。存在しなければ`nullptr` | 失敗しない（全域関数） |
| `root` | `public` | なし | ルートノード。空のツリーを構築できないため常に非`nullptr` | 失敗しない |
| `node_count` | `public` | なし | 保持しているノード数（`statfs()`の`f_files`に使う） | 失敗しない |
| `inodes` | `public` | なし | 全ノードの inode 番号。順序は決めない | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `nodes_` | `private` | inode番号から`Node`への表 |
| `root_` | `private` | ルートノード |

**依存関係**: `Node`（`functional-design-data-model.md`）

**設計上の要点**:
- P0 でも `shared_ptr` によるバージョン保持の形を採る。**バンプアロケータによる
  一括確保を採らない** (F-20 の構造的制約)

## InodeAllocator

**説明**: inode番号の採番を単一の責務に閉じ込める。ICBのディスク上の位置から
決定的にinode番号を算出する純粋な計算であり、内部状態を持たない（ルートICBの
位置を除く）。同一ディスクの再マウントでも同じ値になる。**`reserve_root()`を
持たない**（ADR A-22）。ルートICBの位置はコンストラクタ引数で受け取り、未設定の
`InodeAllocator`が存在しない形にする。

**責務**: inode 番号の採番を**単一の責務に閉じ込める** (F-09 / F-20)。

```cpp
class InodeAllocator {
public:
    // ルート ICB の位置はコンストラクタで受け取る。後から設定する reserve_root() を
    // 置くと「未設定のまま from_icb() を呼ぶ」状態が表現可能になり、その検査は
    // ADR A-22 が禁じる内部不変条件の表明になる。構築時に決めれば検査が要らない
    explicit InodeAllocator(const LogicalBlockAddress& root_addr) noexcept;

    // ICB の位置から決定的に算出する。同一ディスクの再マウントで同じ値になる (F-09)。
    // Partition Reference Number (16 bit) を上位、Logical Block Number (32 bit) を下位に置いた 48 bit 値
    // へ 2 を加える。0 (無効値) と kRootIno (=1) を避けるため。
    // addr がルート ICB と一致すれば kRootIno を返す
    Ino from_icb(const LogicalBlockAddress& addr) const noexcept;

    // P1 で追加する。create(2) は ICB 未割り当てのため暫定番号を払い出す。
    // 上位ビット (Ino{1} << 63) で暫定域を区別し、フラッシュ時に確定番号へ差し替える。
    // 上記 48 bit の値は最上位 16 bit が常に 0 のため、この予約ビットと衝突しない
    // Ino allocate_provisional();

private:
    LogicalBlockAddress root_addr_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `InodeAllocator()`（コンストラクタ） | `public explicit` | `root_addr`: ルートICBの論理ブロック位置 | - | - |
| `from_icb` | `public` | `addr`: ICBの論理ブロック位置 | 決定的に算出した`Ino`。`addr`がルートICBの位置と一致すれば`kRootIno`、それ以外は2以上の値（Partition Reference Number を上位・Logical Block Number を下位に配置した48bit値へ2を加算。0とkRootIno=1を避けるため） | 全域関数であり失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `root_addr_` | `private` | ルートICBの論理ブロック位置。構築時に固定し、以後変わらない |

**依存関係**: なし

**算出方法**(`functional-design-algorithms.md`「1. inode番号の算出 (F-09)」で詳細)。

## ReadAhead

**説明**: 開いたファイル 1 つの先読みの状態と、次に先読みする範囲の計算。I/O を持たない。先読みの範囲を
純粋な計算に閉じ、タイミングに依存しないユニットテストで網羅するために、読み出し（`FileSystem::read_ahead()`）と分ける。

**責務**: 読み出しが順番どおりかを判定し、先読み量を管理し、次に先読みするファイル内の範囲を返す。

```cpp
struct ReadAheadRange {
    std::uint64_t offset = 0;   // ファイル先頭からの位置
    std::uint64_t length = 0;   // 0 なら先読みしない
};

class ReadAhead {
public:
    static constexpr std::uint64_t kInitialWindow = 256 KiB;
    static constexpr std::uint64_t kMaxWindow = 4 MiB;

    [[nodiscard]] ReadAheadRange on_read(std::uint64_t offset, std::uint64_t length);

private:
    [[nodiscard]] bool follows(std::uint64_t offset) const noexcept;

    std::mutex    mutex_;
    bool          seen_ = false;
    std::uint64_t last_end_ = 0;
    std::uint64_t window_ = 0;
    std::uint64_t ahead_until_ = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `on_read` | `public` | `offset`/`length`: 応答した読み出しの範囲 | 次に先読みする範囲。`length` が 0 なら何もしない | 失敗しない |
| `follows` | `private` | `offset`: 読み出しの開始位置 | 前に読んだ範囲の終わりとの差が`kMaxWindow`以内なら`true` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `mutex_` | `private` | 以下を守るロック。同じファイルハンドルへの要求は同時に届く |
| `seen_` | `private` | 1 回以上読んだか |
| `last_end_` | `private` | 読んだ範囲の終わりの最大 |
| `window_` | `private` | 今の先読み量。0 は先読みしていない状態 |
| `ahead_until_` | `private` | 先読みとして返した範囲の終わり。エクステントの終わりなどで実際の先読みが途中で止まっても、返した範囲の終わりを持つ |

**依存関係**: なし

**設計上の要点**:
- **順番どおりの判定は、前に読んだ範囲の終わりから`kMaxWindow`以内**とする。「ちょうど直後」にしないのは、一度読んだ範囲は
  カーネルのページキャッシュ（`keep_cache`）から返って要求の位置が飛ぶこと、カーネルの先読み要求が順不同で届くことによる
- **先読み量は、先読みを出すたびに倍にする**（初回`kInitialWindow`、上限`kMaxWindow`）。順番どおりでなければ 0 に戻す。
  `kMaxWindow`以内に収まる不規則な読み出し（小さいファイルの中のランダムな読み出しなど）でも先読みする。
- 先読みが途中で止まっても`ahead_until_`は返した範囲の終わりまで進める。止まった後は、読み出しが`ahead_until_`に近づくまで
  先読みしない。読めた長さを`FileSystem`から戻すと状態を 2 か所で更新することになるため、その方式は採らない
- **先読み済みの残りが今の先読み量（`window_`）の半分を超える間は先読みしない**。1 回の先読みを大きな単位にまとめるためである。
  2 つのファイルを同時に読むとドライブは 2 つの位置を行き来し、そのたびにシークの時間がかかる。
  細切れに先読みすると行き来が増える
- 上限 4 MiB は、2 ファイル同時の速度、片方を待たせる時間、キャッシュの使用量の釣り合いで決めた。
  片方を待たせる時間は、先読みした分を読む時間（4 MiB で約 0.2 秒。媒体から約 21 MiB/s で読める場合）に、
  2 つの位置の間のシーク時間を足したものである。シーク時間は位置の距離で決まり、先読み量によらない

## XattrView

**説明**: 1つの`Node`の Extended Attribute を要求元へ見せる。要求のスコープで作る軽量
オブジェクトとし、状態を持ち越さない。実体は`Node::xattr_spaces()`が返す
生バイト列を構築時に解析して得るため、`list()`も`get()`も装置を読まない
（F-08の前提）。

**責務**:
- 1 つの `Node` に対する xattr のビューを提供する (F-15)
- ディスク上の実体と、UDF ネイティブ欄からの合成値 (F-16) を統合して見せる
- `trusted.*` へのアクセス可否を、リクエストの資格情報から判定する

**インターフェース**:
```cpp
class XattrView {
public:
    XattrView(const Node& node, const RequestContext& context);

    [[nodiscard]] Result<std::size_t> list(std::span<char> out) const;
    [[nodiscard]] Result<std::size_t> get(std::string_view name, std::span<std::byte> out) const;

private:
    [[nodiscard]] const XattrEntry* find_stored(std::string_view name) const noexcept;

    std::vector<XattrEntry> entries_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `XattrView()`（コンストラクタ） | `public` | `node`: 対象ノード。`context`: 要求元の資格情報（`trusted.*`可否の判定に使う） | 構築時に`node.xattr_spaces()`を解析し`entries_`を得る | - |
| `list` | `public` | `out`: 書き込み先。空のスパンは必要バイト数の問い合わせとして扱う | 見せてよい属性の名前をNUL終端で連ねた必要バイト数 | `out`が足りなければ`kBufferTooSmall` |
| `get` | `public` | `name`: 名前空間を含む完全名。`out`: 書き込み先。空のスパンは必要バイト数の問い合わせとして扱う | 値のバイト数 | 名前が無ければ`kNoXattr`、`out`が足りなければ`kBufferTooSmall` |
| `find_stored` | `private` | `name`: 探す完全名 | 一致する`XattrEntry`。無ければ`nullptr` | 失敗しない |
| `collect` | `-`（匿名名前空間） | `node`/`context`: コンストラクタと同じ | ノードの 2 つの Extended Attribute の領域を`ExtendedAttributeParser`で解析し、まとめて`XattrMapper`で写した属性から、`CAP_SYS_ADMIN`を持たない要求元に対して`trusted.`で始まるものを除いた列。Extended Attribute を持たなければ空 | 失敗しない（解析の失敗はマウント時に記録済みのため、件数だけを数える記録先へ渡して捨てる） |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `entries_` | `private` | 構築時に`Node::xattr_spaces()`を解析して得た Extended Attribute の一覧 |

**依存関係**: `Node`(参照のみ)/ `RequestContext`

**設計上の要点**:
- リクエストのスコープで生成する軽量オブジェクトとし、状態を持ち越さない
- 実体は `Node::xattr_spaces()` が返す生バイト列を `XattrMapper` で解析して得る。
  ディスクリードは発生しない (F-15)
- 解決順序(実体 → 合成 → `ENODATA`)は`functional-design-algorithms.md`
  「7. `user.DOSATTRIB` の合成 (F-16)」を参照
- `buf.size() == 0` は必要バイト数の問い合わせであり、不足時は `ERANGE` (F-15)

---

## unrecorded_check

**説明**: 記録済み範囲の外を指すファイルの判定と、マウント時の一括検証を置く (F-19)。
マウント（`MountLifecycle`）と `blurayfs-dump` の表示用ツリー（`build_tree_view()`）が同じ判定を使う。

**責務**: ファイルのエクステントが記録済み範囲の外を指すかを判定し、ツリー全体から該当するファイルを集めて WARNING に出す。

```cpp
struct UnrecordedFiles {
    std::uint64_t            count = 0;
    std::vector<std::string> first_paths;
};

inline constexpr std::size_t kReportedUnrecordedPaths = 5;

bool refers_to_unrecorded(std::span<const FileExtent> extents, const PartitionMapper& partitions,
                          const RecordedRangeMap& range);

UnrecordedFiles find_files_referencing_unrecorded(const MetadataTree& tree,
                                                  const PartitionMapper& partitions,
                                                  const RecordedRangeMap& range,
                                                  std::size_t max_paths);

void report_files_referencing_unrecorded(Logger& logger, const UnrecordedFiles& found);
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `refers_to_unrecorded` | `extents`: 1 ファイルのエクステント列。`partitions`: 論理位置を物理位置へ写す。`range`: 記録済み範囲 | 種別 0（`kRecorded`）のエクステントのうち、物理位置へ写した範囲が`RecordedRangeMap::is_recorded()`で偽のものが 1 つでもあれば`true`。種別 1・2 と、物理位置へ写せないエクステントは数えない（写せなかったことは`ParseFailureLog`に残っている） | 失敗しない |
| `find_files_referencing_unrecorded` | `tree`: 構築済みのツリー。`max_paths`: 返すパスの上限 | ルートから、各ディレクトリの子を`Node::children()`の並び（名前のバイト列昇順）で深さ優先で辿り、`refers_to_unrecorded()`が真のファイルの総数（`count`）と、辿った順で最初の`max_paths`件の絶対パス（`first_paths`）。祖先に戻る子と、ツリーに無い ino の子は辿らない。ルートが無ければ 0 件 | 失敗しない |
| `report_files_referencing_unrecorded` | `logger`: 出力先。`found`: 集めた結果 | なし（`void`）。`count`が 0 なら何も出さない。1 以上なら WARNING で`<count> files reference unrecorded areas`、`first_paths`を 1 件 1 行（先頭に 2 文字の空白）、`count`がパスの件数を超えれば`  ... <残りの数> more (truncated; see blurayfs-dump --section=tree)`を出す | 失敗しない |
| `visit`（匿名名前空間） | `walk`: 走査の状態（ツリー・変換・記録済み範囲・上限・結果・祖先の ino）。`node`: 辿るノード。`path`: その絶対パス | なし（`void`）。`refers_to_unrecorded()`が真なら数えてパスを積み、子を`find_files_referencing_unrecorded`の順で辿る | 失敗しない |
| `extent_refers_to_unrecorded`（匿名名前空間） | `extent`: エクステント 1 つ。`partitions`/`range`: `refers_to_unrecorded`と同じ | `refers_to_unrecorded`の判定をエクステント 1 つについて行った結果 | 失敗しない |
| `child_path`（匿名名前空間） | `parent`: 親の絶対パス。`name`: 子の名前 | 親がルートなら`/`の直後に、それ以外は`/`を挟んで名前をつないだパス | 失敗しない |

非メンバ関数群と値型のため、アクセス列・フィールド一覧の対象外とする。

**依存関係**: `MetadataTree` / `Node` / `FileExtent` / `PartitionMapper`（UDF レイヤー） / `RecordedRangeMap`（ブロック / キャッシュレイヤー） / `Logger`

**設計上の要点**:
- **ディスクを読まない**。判定と走査は装置を受け取らず、RAM 上のツリーと記録済み範囲だけで行う。マウント時間を悪化させないためである (F-19)
- WARNING を組み立てる処理をマウント（`MountLifecycle`）ではなくここに置くのは、マウントのテストが全域を記録済みの仮想ディスクイメージでしか起動できず、
  範囲外のファイルを作れないためである。出す内容はここで検証する
- 出すパスを 5 件に限るのは、未記録を指すファイルが多いディスクでログを埋めないためである。全件は `blurayfs-dump --section=tree` の ` [unrecorded]` の印で確かめられる
