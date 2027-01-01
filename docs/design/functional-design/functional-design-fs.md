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
        -ReadOrder& order_
        -PartitionMapper& mapper_
        -AttrPolicy policy_
        -uint64 drive_free_blocks_
        -SpaceAccount* space_
        -uint32 max_extents_
        -DirtyLayer& dirty_
        +acquire_snapshot() Snapshot
        +begin_read() Turn
        +read_file(ino: Ino, off, out: span~byte~, turn: Turn&) Result~size_t~
        +read_ahead(ino, range: ReadAheadRange, turn: Turn&) void
        +lookup(snap: Snapshot, parent: Ino, name) Result~InodeAttr~
        +readdir(snap: Snapshot, ino: Ino, cookie) Result~DirSpan~
        +getattr(snap: Snapshot, ino: Ino) Result~InodeAttr~
        +readlink(snap: Snapshot, ino: Ino) Result~string_view~
        +statfs() FsStat
        +set_space(space: SpaceAccount*) void
        +medium_changed() bool
        +lseek(snap: Snapshot, ino: Ino, off, target: SeekTarget) Result~uint64~
        +write_file(ino: Ino, off, data: span~const byte~) Result~WriteOutcome~
        -apply_modified(ino: Ino, attr: InodeAttr&) void
        -split(node: Node, off, size, view: View) Result~vector~Segment~~
        -split_disk(node: Node, begin, end, segments: vector~Segment~&) Result~bool~
        -split_extents(extents: span~const FileExtent~, begin, end, segments: vector~Segment~&) Result~void~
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
        +span~const byte~ bytes
    }

    class SegmentSource {
        <<enumeration>>
        kEmbedded
        kPhysical
        kZeroFill
        kDirty
    }

    class DirtyLayer {
        -mutex files_lock_
        -unordered_map~Ino, unique_ptr~File~~ files_
        -atomic~uint64~ total_bytes_
        +set_journal(journal: JournalSink*) void
        +write(ino: Ino, off, data: span~const byte~) WriteEffect
        +collect(ino: Ino, off, size, source: SnapshotSource) View
        +end_of(ino: Ino, source: SnapshotSource) End
        +since_of(ino: Ino) optional~time_point~
        +ranges_of(ino: Ino, source: SnapshotSource) Ranges
        +next_range(ino: Ino, off, source: SnapshotSource) Next
        +forget(ino: Ino, off, flushed: span~const byte~, flushed_since: time_point, layout) void
        +mark_modified(ino: Ino, time: FileTime) void
        +modified_of(ino: Ino) optional~FileTime~
        +edit(ino: Ino, steps: span~DirtyStep~, source: SnapshotSource, next: shared_ptr~MetadataTree~, taken: optional~FileTime~, record: ChangeRecord*) void
        +layout_of(ino: Ino) uint64
        +total_bytes() uint64
        +touched_ecc_blocks() uint64
        +apply_steps(ranges: Ranges, steps: span~DirtyStep~) Ranges
        +dirty_files() vector~DirtyFile~
        -find(ino: Ino) File*
        -find_or_add(ino: Ino) File&
        -overlay(file: File&, off, data: span~const byte~) uint64
        -drop_equal(file: File&, off, flushed: span~const byte~) uint64
    }

    class Flusher {
        -FileSystem& fs_
        -DirtyLayer& dirty_
        -SnapshotSource& source_
        -BlockCache& cache_
        -ReadOrder& order_
        -DeviceIoLock& lock_
        -TreeWriter& writer_
        -MetadataCommitter& committer_
        -SpaceAccount& space_
        -deque~unique_ptr~ThrottledReply~~ throttled_
        -set~Ino~ dropped_
        -vector~HeldEdit~ held_edits_
        -set~FlushTrigger~ stalled_
        -FlushFailures failures_
        -jthread worker_
        +set_journal(journal: Journal*) void
        +record_journal_key(key: JournalKey) Result~void~
        +start() void
        +on_written(effect: WriteEffect) void
        +on_edited(ino: Ino) void
        +on_refused() void
        +reply_to_edit(ino: Ino, reply: unique_ptr~PendingReply~) void
        +reply_when_admitted(reply: unique_ptr~ThrottledReply~) void
        +has_failed() bool
        +refuses_changes() bool
        +finish() Result~void~
        -run(token: stop_token) void
        -run_round(trigger: FlushTrigger, targets: span~FlushTarget~, has_short: bool, deferred: vector~Ino~&, left: vector~Ino~&, started: time_point) RoundOutcome
        -write_data(targets: span~FlushTarget~, written: vector~WrittenRange~&) Result~void~
        -synchronize_data(written: span~WrittenRange~) Result~void~
        -rewrite_data(written: span~WrittenRange~) Result~void~
        -abandon_data() void
        -publish_written(edits: EditGuard, trigger: FlushTrigger, written: vector~WrittenRange~&, allocated: vector~DataRun~&) bool
        -hold_published(change: Change, before: Snapshot, changed: span~Ino~, written: span~WrittenRange~) void
        -select_edits(edits: EditGuard, trigger: FlushTrigger, written: span~WrittenRange~, has_short: bool, limits: WriteLimits) Selection
        -files_limit(trigger: FlushTrigger) uint32_t
        -spare_ecc_blocks() uint64_t
        -fresh_blocks_of(edits: EditGuard, trigger: FlushTrigger, writes: CommitWrites) uint64_t
        -write_limits(trigger: FlushTrigger, spare_ecc_blocks: uint64_t) WriteLimits
        -gap_writes_limit(trigger: FlushTrigger, writes: CommitWrites) uint32_t
        -record(trigger: FlushTrigger, recording: Recording, outcome: RoundOutcome&) bool
    }

    class CommitLoad {
        -WriteLimits limits_
        -map~Ino, NodeLoad~ loads_
        +add(nodes: span~Ino~, change: NamespaceChange*) bool
        +force(nodes: span~Ino~, change: NamespaceChange*) void
        +writes() CommitWrites
    }

    class SpaceAccount {
        -DirtyLayer& dirty_
        -SnapshotSource& source_
        -MetadataCommitter& committer_
        -mutex mutex_
        -int64 base_
        -vector~uint32~ returning_
        +begin_change() Change
        +admits_write(change: Change, ino: Ino, off, length) bool
        +admits_node(change: Change, ino: Ino, edited: Node, steps: span~DirtyStep~, placed: uint64) bool
        +admits_load(change: Change, added: UnrecordedLoad) bool
        +admits_edit(change: Change, load: UnrecordedLoad) bool
        +flush_need() SpaceNeed
        +note_flush(change: Change, tried: SpaceNeed, was_freed: bool) void
        +free_blocks() uint64
        +round_limit() uint64
        +set_restoring(is_restoring: bool) void
        +is_tight() bool
        +touch(change: Change, ino: Ino) void
        +replace(change: Change, before: Snapshot, next: MetadataTree, changed: span~Ino~, load: UnrecordedLoad) void
        +add_unused(change: Change, unused: span~BlockRange~) void
        +hold_node(change: Change, ino: Ino, node: shared_ptr~Node~) void
        +take(change: Change, ecc_blocks: uint64) void
        +take_moved(change: Change, extents: span~FileExtent~, range: FlushRange) uint64
        +refresh(change: Change, released: span~BlockRange~, load: UnrecordedLoad, unrecorded: span~Ino~) void
        +place(change: Change, ranges: span~ByteRange~) Result~PlacedReservation~
        +give_back(change: Change, runs: span~DataRun~) void
    }

    class PendingReply {
        <<interface>>
        +complete() void
    }

    class ThrottledReply {
        <<interface>>
        +refuse() void
    }

    class FlushFailures {
        +has_failed() bool
        +refuses_changes() bool
        +refuses_waiting() bool
        +on_write_failure(trigger: FlushTrigger) void
        +give_up() void
        +on_no_space(now: time_point) void
        +on_unreadable_metadata(now: time_point) void
        +on_recorded() void
        +add_failed(inos: span~Ino~, now: time_point) void
        +postpone(ino: Ino, now: time_point) void
        +settle(unrecorded: map~Ino, time_point~) void
        +expire_postponed(now: time_point) bool
        +retry() optional~FlushTrigger~
    }

    class DirSpan {
        +span~const DirEntry~ entries
        +uint64 first_cookie
    }

    class SnapshotSource {
        -atomic~shared_ptr~MetadataTree~~ current_
        +acquire() Snapshot
        +publish(version: shared_ptr~MetadataTree~) void
    }

    class TreeWriter {
        -SnapshotSource& source_
        -MetadataCommitter& committer_
        -DeviceIoLock& lock_
        -mutex edits_
        -Snapshot recorded_
        -Snapshot recording_
        -vector~BlockRange~ unused_
        -vector~BlockRange~ allocated_
        -deque~NamespaceChange~ changes_
        -set~pair~Ino, string~~ names_
        -uint64 next_unique_id_
        -unordered_map~Ino, LogicalBlockAddress~ placed_
        +hold_edits() EditGuard
        +add_abandoned(edits: EditGuard, next: MetadataTree, changed: span~Ino~, entries: span~EntryEdit~) void
        +add_unused(edits: EditGuard, unused: span~BlockRange~) void
        +add_allocated(edits: EditGuard, runs: span~DataRun~) void
        +add_change(edits: EditGuard, change: NamespaceChange) void
        +entry_ecc_block(edits: EditGuard, ino: Ino) optional~uint64~
        +node_load(edits: EditGuard, ino: Ino) NodeLoad
        +pending_changes(edits: EditGuard) vector~NamespaceChange~
        +take_unique_id(edits: EditGuard) Result~uint64~
        +is_unrecorded(edits: EditGuard, ino: Ino) bool
        +unrecorded_inos(edits: EditGuard) vector~Ino~
        +begin_record(edits: EditGuard, selected: span~Ino~, changes: span~uint64~) Recording
        +record(recording: Recording, turn: Turn&) Result~RecordOutcome~
        +end_record(edits: EditGuard, recording: Recording, outcome: RecordOutcome*) void
        +settle_recorded(edits: EditGuard) void
        +date_back(edits: EditGuard, ino: Ino, since: time_point) void
        +unrecorded_load(edits: EditGuard) UnrecordedLoad
        +load_after(edits: EditGuard, nodes: span~shared_ptr~Node~~, removed: span~Ino~, entries: span~EntryEdit~) UnrecordedLoad
        +has_embedded_record(edits: EditGuard, ino: Ino) bool
        +edit_times(edits: EditGuard) map~Ino,time_point~
        +reserve_unique_id(edits: EditGuard, unique_id: uint64) void
        +integrity_values(edits: EditGuard) IntegrityValues
        +record_journal_key(key: JournalKey, turn: Turn) Result~void~
    }

    class EditGuard {
        -unique_lock~mutex~ held_
    }

    class FileEditor {
        -SnapshotSource& source_
        -DirtyLayer& dirty_
        -TreeWriter& writer_
        -MetadataCommitter& committer_
        -FileSystem& fs_
        -SpaceAccount& space_
        +set_attributes(ino: Ino, change: AttrChange) Result~InodeAttr~
        +allocate(ino: Ino, mode: FallocateMode, off, length) Result~void~
    }

    class NamespaceEditor {
        -SnapshotSource& source_
        -DirtyLayer& dirty_
        -TreeWriter& writer_
        -FileSystem& fs_
        -unordered_map~Ino, uint32~ open_counts_
        -SpaceAccount& space_
        +create(parent: Ino, name, owner: NewOwner) Result~InodeAttr~
        +make_file(parent: Ino, name, owner: NewOwner) Result~InodeAttr~
        +make_directory(parent: Ino, name, owner: NewOwner) Result~InodeAttr~
        +make_symlink(parent: Ino, name, target, owner: NewOwner) Result~InodeAttr~
        +link(ino: Ino, parent: Ino, name) Result~InodeAttr~
        +unlink(parent: Ino, name) Result~void~
        +remove_directory(parent: Ino, name) Result~void~
        +rename(parent: Ino, name, new_parent: Ino, new_name, mode: RenameMode) Result~void~
        +open(ino: Ino) Result~void~
        +release(ino: Ino) bool
        +set_journal(journal: JournalSink*) void
        +replay(record: NamespaceRecord) Result~void~
        -admit_names(added: UnrecordedLoad) Result~void~
        -admit_draft(edits: EditGuard, draft: Draft) Result~void~
    }

    class Snapshot {
        -shared_ptr~MetadataTree~ version_
        +node(ino: Ino) Node*
        +root() Node*
        +node_count() uint64
        +inodes() vector~Ino~
        +version() shared_ptr~MetadataTree~
    }

    class MetadataTree {
        -vector~shared_ptr~NodeMap~~ buckets_
        -shared_ptr~Node~ root_
        -uint64 node_count_
        +node(ino: Ino) Node*
        +root() Node*
        +node_count() uint64
        +inodes() vector~Ino~
        +buckets() span~shared_ptr~NodeMap~~
        +with_nodes(replaced: span~shared_ptr~Node~~, removed: span~Ino~) MetadataTree
    }

    class Node {
        -InodeAttr attr_
        -vector~DirEntry~ children_
        -FileContent content_
        -shared_ptr~ExtendedAttributeSpaces~ xattr_spaces_
        -uint64 covered_length_
        -bool has_named_streams_
        -LogicalBlockAddress icb_
        +attr() InodeAttr&
        +children() span~DirEntry~
        +content() FileContent&
        +xattr_spaces() ExtendedAttributeSpaces*
        +covered_length() uint64
        +has_named_streams() bool
        +icb() LogicalBlockAddress&
    }

    class InodeAllocator {
        -unordered_set~uint64~ used_
        -uint64 max_unique_id_
        -uint64 substitute_count_
        +assign(unique_id: uint64) InodeAssignment
        +max_unique_id() uint64
        +unique_id_of(ino: Ino) uint64$
        +ino_of(unique_id: uint64) Ino$
    }

    class XattrView {
        -vector~XattrEntry~ entries_
        -InodeAttr attr_
        +list(buf: span~char~) Result~size_t~
        +get(name, buf: span~byte~) Result~size_t~
        -find_stored(name) XattrEntry*
    }

    class XattrEditor {
        -SnapshotSource& source_
        -TreeWriter& writer_
        -Logger& logger_
        -SpaceAccount& space_
        +set(ino: Ino, name, value: span~const byte~, mode: XattrSetMode) Result~void~
        +remove(ino: Ino, name) Result~void~
        +set_journal(journal: JournalSink*) void
        +replay(record: NodeRecord) Result~void~
        -apply(ino: Ino, name, value: optional~span~, mode: XattrSetMode) Result~void~
    }

    FileSystem ..> Segment
    Segment ..> SegmentSource
    FileSystem ..> DirSpan
    FileSystem *-- AttrPolicy
    FileSystem --> DirtyLayer
    FileSystem --> SnapshotSource
    FileSystem --> SpaceAccount
    SpaceAccount --> DirtyLayer
    SpaceAccount --> SnapshotSource
    Flusher --> SpaceAccount
    Flusher ..> CommitLoad
    FileEditor --> SpaceAccount
    NamespaceEditor --> SpaceAccount
    XattrEditor --> SpaceAccount
    DirtyLayer ..> SnapshotSource
    Flusher --> FileSystem
    Flusher --> DirtyLayer
    Flusher --> SnapshotSource
    Flusher --> TreeWriter
    Flusher o-- PendingReply : 応答を保留した編集
    Flusher o-- ThrottledReply : 応答待ちの列
    PendingReply <|-- ThrottledReply
    Flusher *-- FlushFailures
    TreeWriter --> SnapshotSource
    TreeWriter ..> EditGuard : 作る
    FileEditor --> SnapshotSource
    FileEditor --> DirtyLayer
    FileEditor --> TreeWriter
    FileEditor --> FileSystem
    NamespaceEditor --> SnapshotSource
    NamespaceEditor --> DirtyLayer
    NamespaceEditor --> TreeWriter
    NamespaceEditor --> FileSystem
    TreeWriter ..> MetadataTree
    TreeWriter ..> Snapshot
    SnapshotSource ..> Snapshot
    Snapshot o-- MetadataTree
    MetadataTree *-- Node
    XattrView ..> Node
    XattrEditor --> SnapshotSource
    XattrEditor --> TreeWriter
    XattrEditor ..> Node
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

    // 書き込み 1 回の結果
    struct WriteOutcome {
        std::size_t              written = 0;  // 書いたバイト数
        DirtyLayer::WriteEffect  effect;       // dirty 層に載せた結果
    };

    FileSystem(const SnapshotSource& tree, BlockCache& cache, ReadOrder& order,
              PartitionMapper& mapper, DirtyLayer& dirty, AttrPolicy policy,
              std::uint64_t drive_free_blocks, std::uint32_t max_extents) noexcept;

    FileSystem(const FileSystem&) = delete;
    FileSystem& operator=(const FileSystem&) = delete;

    // スナップショットの取得。読み取り経路でロックを取らない (F-20)
    [[nodiscard]] Snapshot acquire_snapshot() const;

    // 読み出し 1 回分の Turn を取る（ReadOrder::begin()）
    [[nodiscard]] ReadOrder::Turn begin_read();

    // F-20 の構造的制約: 要求範囲を区間に分割し、区間ごとの取得結果を合成する。
    // スナップショットは dirty 層を写し取るロックの中で取る。
    // Turn を受け取らない版は、内部で Turn を取って委譲する
    [[nodiscard]] Result<std::size_t> read_file(Ino ino, std::uint64_t offset,
                                                std::span<std::byte> out);
    [[nodiscard]] Result<std::size_t> read_file(Ino ino, std::uint64_t offset,
                                                std::span<std::byte> out, ReadOrder::Turn& turn);

    // 応答の後に同じ Turn の中で呼ぶ。範囲は応答の前に ReadAhead::on_read() で決めておく。失敗を返さない
    void read_ahead(Ino ino, ReadAheadRange range, ReadOrder::Turn& turn);

    [[nodiscard]] Result<InodeAttr> lookup(const Snapshot& snap, Ino parent,
                                           std::string_view name) const;
    [[nodiscard]] Result<DirSpan>   readdir(const Snapshot& snap, Ino ino,
                                            std::uint64_t cookie) const;
    [[nodiscard]] Result<InodeAttr> getattr(const Snapshot& snap, Ino ino) const;
    [[nodiscard]] Result<std::string_view> readlink(const Snapshot& snap, Ino ino) const;
    [[nodiscard]] FsStat            statfs() const noexcept;  // 失敗しない (M3-b で Result を外した)
    void                            set_space(SpaceAccount* space) noexcept;
    [[nodiscard]] bool              medium_changed() const noexcept;

    // lseek(SEEK_HOLE / SEEK_DATA) (F-02)。
    // dirty の区間とノードの FileExtent 列だけを見て解決し、ディスク I/O を発行しない。
    // 既に目的の種別の領域にいる場合は offset をそのまま返す。
    // offset >= size なら kNoDataAtOffset。
    // ファイル末尾は常に穴として扱うため、SEEK_HOLE は最悪でも size を返す。
    [[nodiscard]] Result<std::uint64_t> lseek(const Snapshot& snap, Ino ino,
                                              std::uint64_t offset, SeekTarget target) const;

    // 既存のファイルへ書き込む。内容は dirty 層に載せるだけで、ディスクへは書かない (F-26)
    [[nodiscard]] Result<WriteOutcome> write_file(Ino ino, std::uint64_t offset,
                                                  std::span<const std::byte> data);

private:
    // 区間ごとの取得元。kDirty は dirty 層から写し取った内容 (F-26)。
    // P1 の部分書き換え (F-31) はこの区間構造の上に載る:
    // 書き込みは論理ブロック境界へ丸められ、端の部分ブロックだけが
    // kPhysical から読み出されて結合される (read-modify-write)
    enum class SegmentSource : std::uint8_t { kEmbedded, kPhysical, kZeroFill, kDirty };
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
        // kEmbedded・kDirty のみ有効。ICB 内の実体、または dirty 層から写し取った内容のうち、
        // この区間に当たる範囲
        std::span<const std::byte> bytes;
    };

    // 使える空きに入るかを確かめて、dirty 層に載せる
    [[nodiscard]] Result<DirtyLayer::WriteEffect> put_data(Ino ino, std::uint64_t offset,
                                                           std::span<const std::byte> data);

    // 属性を外へ出す唯一の経路 (F-21)
    [[nodiscard]] InodeAttr apply_policy(const InodeAttr& attr) const noexcept;

    // まだ書き出していない書き込みの時刻を日時に入れる
    void apply_modified(Ino ino, InodeAttr& attr) const;

    // 解決できなかった範囲への要求は EIO を返す (F-02)
    [[nodiscard]] Result<std::vector<Segment>> split(const Node& node,
                                                     std::uint64_t offset,
                                                     std::uint64_t size,
                                                     const DirtyLayer::View& view) const;

    // split() のうち、dirty 層に無い範囲をディスクの区間にする。解決できた範囲が途中で終われば false
    [[nodiscard]] Result<bool> split_disk(const Node& node, std::uint64_t begin, std::uint64_t end,
                                          std::vector<Segment>& segments) const;

    // split_disk() のうち、エクステントの列から [begin, end) の区間を積む
    [[nodiscard]] static Result<void> split_extents(std::span<const FileExtent> extents,
                                                    std::uint64_t begin, std::uint64_t end,
                                                    std::vector<Segment>& segments);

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
    std::uint32_t         max_extents_;  // 1 ファイルのエクステント数の上限（main() は kMaxExtentsPerFile を渡す）
    DirtyLayer&           dirty_;    // F-26
    SpaceAccount*         space_ = nullptr;  // 使える空き。無ければ判定しない
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FileSystem()`（コンストラクタ） | `public` | `tree`: メタデータツリーのバージョンの保持者。`cache`: 物理層のキャッシュ。`order`: ディスク I/O の順番（`ReadOrder`）。`mapper`: partition mapping。`dirty`: dirty 層（`main()`が持つ）。`policy`: F-21の属性ポリシー。`drive_free_blocks`: マウントのときにドライブから得た空きのブロック数（Free Space Table の値が`kUnknownFreeSpace`の partition の空きとして使う）。`max_extents`: 1 ファイルのエクステント数の上限 | - | - |
| `acquire_snapshot` | `public` | なし | 現在のバージョンを固定した持ち手（`Snapshot`）。要求1件のあいだ保持する (F-20)。ファイルの内容とサイズは、これではなく dirty 層のロックの中で取ったスナップショットから求める | 失敗しない |
| `begin_read` | `public` | なし | 受付順の`Turn`（`order_.begin()`） | 失敗しない |
| `read_ahead` | `public` | `ino`: 読んだ対象。`range`: `ReadAhead::on_read()`が返した先読みの範囲。`turn`: 応答した要求の`Turn` | なし。`dirty_.collect()`で写し取った区間と、同じロックの中で取ったスナップショットのノードを`split()`に渡し、先頭区間が`kPhysical`なら、その区間の ECC ブロックを先読みする（dirty 範囲は先読みしない） | 失敗しない（先読みの失敗は無視する） |
| `read_file` | `public` | `ino`: 読む対象。`offset`: ファイル先頭からのバイトオフセット。`out`: 書き込み先 | 埋めたバイト数。`turn`を受け取らない版は呼び出しの先頭で`order_`から`Turn`を取る。`dirty_.collect()`で、dirty 層から要求範囲を写し取り、同じロックの中でスナップショットを取る。そのスナップショットでノードを確かめ、`split()`の区間を順に埋める。装置から読むときは`Turn`の順に読む。論理的なサイズ（ノードのサイズと dirty 範囲の末尾の大きいほう）を越える要求は0バイト。途中の区間で失敗したときはそこまでに埋めた長さを返す | 1バイトも埋められなかったときだけ`Error` |
| `lookup` | `public` | `snap`: バージョン。`parent`: 対象のino。`name`: 子の名前か、`"."`・`".."` | 属性（`InodeAttr`、`AttrPolicy`適用済み）。`"."`は種類によらず`parent`自身、`".."`は`parent_of()`のディレクトリ、ほかはその名前の子 | `parent`が木に無い・名前の子が無い・`".."`の親が無い（`kNotFound`）。`"."`のほかで`parent`がディレクトリでない（`kNotDirectory`） |
| `readdir` | `public` | `snap`: バージョン。`ino`: 対象。`cookie`: 前回応答の続きを示す位置 | `cookie`以降の子（`DirSpan`）。`cookie`が要素数以上なら空（エラーにしない） | - |
| `getattr` | `public` | `snap`: バージョン。`ino`: 対象 | 属性（`InodeAttr`、`AttrPolicy`適用済み）。`dirty_.ranges_of(ino, tree_)`の区間と、同じロックの中で取ったスナップショットのノード（そこに無ければ`snap`のノード。`newest_node()`）から、サイズと`blocks`を補う。サイズはノードのサイズと dirty 範囲の末尾の大きいほうで、リンク先を復元できたシンボリックリンクではリンク先の文字列のバイト数。`blocks`はノードの値に、dirty の区間のうちまだ領域を持たないバイト数（`unplaced_in()`）を 512 バイト単位に切り上げて足す。日時は`apply_modified()`で補う | 見つからなければ`Error` |
| `readlink` | `public` | `snap`: バージョン。`ino`: 対象 | 復元済みのリンク先（`snap`が生きている間だけ有効） | シンボリックリンクでなければ`Error` |
| `statfs` | `public` | なし | ボリュームの容量とノード数（`FsStat`）。総数・空きは Metadata Partition を除いた partition の値で、Free Space Table の値が`kUnknownFreeSpace`の partition があれば、その空きとして`drive_free_blocks_`を 1 回足し、空きは総数で切り詰める。読み取り専用のため`free_files`は0。`space_`があれば、partition の空きとドライブから得た空きの代わりに`SpaceAccount::free_blocks()`を使う | 失敗しない |
| `set_space` | `public` | `space`: 使える空き | なし（`void`）。`space_`に入れる。読み書きできるマウントで、`SpaceAccount`を作った直後に`main()`が呼ぶ（ジャーナルから戻す書き込みも判定する） | 失敗しない |
| `medium_changed` | `public` | なし | `cache_.medium_changed()`。マウント中にメディアが交換された（強制排出を含む）か。`FuseAdapter`が要求ごとに見る (F-10) | 失敗しない |
| `lseek` | `public` | `snap`: バージョン。`ino`: 対象。`offset`: 探索開始位置。`target`: `kData`/`kHole` | dirty の区間とノードの`FileExtent`列から解決した位置（functional-design-algorithms.md「疎ファイルの位置検出」）。既に目的の種別の領域にいれば`offset`をそのまま返す。ファイル末尾は常に穴として扱う | `snap`に無ければ`kNotFound`。シンボリックリンク、`offset`がサイズ以上、`kData`で後ろにデータが無ければ`kNoDataAtOffset` |
| `write_file` | `public` | `ino`: 書く対象。`offset`: ファイル先頭からのバイトオフセット。`data`: 書く内容 | 書いたバイト数（`data`の長さ）と、`dirty_.write()`が返した結果（`WriteOutcome`）。今のバージョンでノードを確かめ、`put_data()`で dirty 層に載せる。ディスクへは書かない | 今のバージョンに無い（`kNotFound`）、ディレクトリ（`kIsDirectory`）、通常のファイルでない（`kInvalidOption`）、`offset`と長さの和が 64 ビットを越える（`kInvalidOption`）、エクステントの数が`max_extents_`に達している（`kNoSpace`。PRD F-25）、使える空きに入らない（`kNoSpace`。dirty 層は変えない） |
| `put_data` | `private` | `ino`/`offset`/`data`: 同上 | `dirty_.write()`が返した結果。先に`dirty_.mark_modified(ino, now_file_time())`で書いた時刻を残してから`dirty_.write()`で載せる（書き出しがデータを集めた時点で、その時刻が入っているようにするため）。`space_`があれば、`SpaceAccount::Change`を持って`admits_write()`で確かめ、載せて`touch()`するまで放さない | 使える空きに入らない（`kNoSpace`。何も変えない） |
| `apply_modified` | `private` | `ino`: 対象。`attr`: 書き換える属性 | なし（`void`）。`dirty_.modified_of(ino)`に値があれば、比べずにアクセス・更新・属性変更日時をその値にし、3 つの`*_invalid`を偽にする（PRD F-31。`write`はアクセス日時も同じ時刻にする） | 失敗しない |
| `now_file_time` | `-`（匿名名前空間） | なし | `system_clock::now()`をマイクロ秒に切り捨てた`FileTime` | 失敗しない |
| `apply_policy` | `private` | `attr`: ディスク上の生の属性 | `AttrPolicy::apply()`を通した属性 | 失敗しない |
| `split` | `private` | `node`: 対象ノード。`offset`/`size`: 要求範囲。`view`: dirty 層から写し取った区間 | 要求範囲を取得元ごとに分けた`Segment`列。論理的なサイズで末尾をクリップし、`view`の区間を`kDirty`にして、間の範囲を`split_disk()`へ回す。`split_disk()`が途中で止まったら（`false`）、区間を積むのをやめてそれまでの区間を返す（後ろの dirty 範囲も返さない） | `split_disk()`の`Error`。止まったときに区間が 1 つも無ければ`kCorruptExtentList`（F-02） |
| `split_disk` | `private` | `node`: 対象ノード。`begin`/`end`: dirty 層に無い範囲。`segments`: 積み先 | 範囲の最後まで区間にできたら`true`。ノードの読める長さまでは embedded data の区間とエクステントの区間（`split_extents()`）、それを越える範囲（ノードの末尾と dirty 範囲の末尾の間）は`kZeroFill`を積む。Allocation Descriptor を解決できた範囲（`covered_length()`）が範囲の途中で終われば、そこまでの区間を積んで`false` | `split_extents()`の`Error` |
| `split_extents` | `private static` | `extents`: エクステントの列。`begin`/`end`: 区間にする範囲。`segments`: 積み先 | なし（`Result<void>`）。範囲に重なるエクステントを、`ExtentKind`に応じて`kPhysical`か`kZeroFill`の区間にして積む | エクステント列の隙間は`kCorruptExtentList` |
| `resolve_lba` | `private` | `segment`: 対象区間。`advance`: 区間先頭からの進み | 区間内の現在位置に対応する物理LBA | partition mapping に失敗すれば`Error` |
| `fill_segment` | `private` | `segment`: 対象区間。`target`: 書き込み先。`filled`: 埋めた累計（呼び出し側で積み増す）。`turn`: この要求の`Turn` | なし（`Result<void>`）。区間の種別に応じて埋める（`kEmbedded`・`kDirty`は`bytes`をコピー、`kZeroFill`はゼロ埋め、`kPhysical`は`fill_physical`へ委譲） | 下位層の失敗をそのまま返す |
| `prefetch_segment` | `private` | `segment`: 先読みする区間。`turn`: 要求の`Turn` | なし。区間の ECC ブロックを順に`prefetch_block()`し、`kStopped`、または 1 つ以上読んだ後の`kCached`で止める | 失敗しない |
| `fill_physical` | `private` | 同上 | なし（`Result<void>`）。`resolve_lba`→`BlockCache::read_block()`（`turn`を渡す）で物理層から埋める | `BlockCache::read_block`の失敗をそのまま返す |
| `readable_length` | `-`（匿名名前空間） | `node`: 対象ノード。`embedded`: 埋め込みデータ（無ければ`nullptr`） | 読める長さ。埋め込みデータなら Information Length と実体の長さの小さい方（破損した媒体では実体が短いことがある）、それ以外は Information Length | 失敗しない |
| `newest_node` | `-`（匿名名前空間） | `snapshot`: dirty 層のロックの中で取ったスナップショット。`ino`: 対象。`node`: 呼び出し側のスナップショットのノード | `snapshot`のノード。無ければ`node` | 失敗しない |
| `disk_region` | `-`（匿名名前空間） | `node`: 対象ノード。`position`: 位置 | `position`がデータか穴かと、その終わり（`Region`）。dirty 層は見ない | 失敗しない |
| `parent_of` | `-`（匿名名前空間） | `snap`: バージョン。`directory`: ディレクトリのノード | 親ディレクトリのノード。ルートならルート自身。`MetadataTree::buckets()`の全ノードから、`has_child()`が真のものを探す。無ければ`nullptr` | 失敗しない |
| `has_child`（FileSystem） | `-`（匿名名前空間） | `node`: ノード。`ino`: 探す番号 | `node`の子に`ino`があるか | 失敗しない |
| `Region::is_data` / `end` | `-`（匿名名前空間） | - | データか。同じ種別が続く範囲の終わり | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `tree_` | `private` | メタデータツリーのバージョンの保持者。`acquire_snapshot()`と dirty 層がここから`Snapshot`を取る |
| `cache_` | `private` | 物理層のブロックキャッシュ |
| `order_` | `private` | ディスク I/O を受付順に行うための`ReadOrder` |
| `mapper_` | `private` | LBA解決に使う partition mapping |
| `policy_` | `private` | `apply_policy()`が適用する属性ポリシー (F-21) |
| `drive_free_blocks_` | `private` | マウントのときにドライブから得た空きのブロック数。`statfs()`が、Free Space Table の値が`kUnknownFreeSpace`の partition の空きとして使う |
| `space_` | `private` | 使える空き（「SpaceAccount」）。`write_file()`と`statfs()`が使う。無ければ、書き込みを判定せず、`statfs()`は partition の値を使う |
| `max_extents_` | `private` | 1 ファイルのエクステント数の上限。`write_file()`が見る |
| `dirty_` | `private` | 書き込んだ内容を、ディスクへ書き出すまで持つ dirty 層（「DirtyLayer」）。`main()`が持ち、`Flusher`も参照する |

**依存関係**: `SnapshotSource`(メタデータツリー) / `BlockCache` / `ReadOrder` / `ReadAhead` / `PartitionMapper` / `AttrPolicy` / `DirtyLayer` / `SpaceAccount` / `extent_edit`（`unplaced_in`）

**設計上の要点**:
- **ファイルの読み出しは、受け取った要求の順に、要求の単位で装置から読む**（`ReadOrder`）。複数のスレッドが同時に
  要求を処理しても、装置への READ が位置の順に並ぶようにするためである。キャッシュに当たる範囲は順番を待たない
- **先読みは 1 つのエクステントの中まで**とする（`read_ahead()` は範囲の先頭区間だけを使う）。ゼロで埋める区間は読まない。
  `prefetch_segment()` は先頭の既にキャッシュにあるブロック（直前に読んだ ECC ブロックの残り）を飛ばし、1 つ以上読んだ後に
  キャッシュにあるブロックに当たったら止める
- **読み出しは、dirty 層を写し取ってからディスクの区間を読む**。`read_file()` は`dirty_.collect()`の中だけで inode 単位のデータロックを持ち、
  写し取ったらロックを放してから、`Turn`の順番を待ってディスクの区間を読む（`fill_physical()`の`read_block()`）。
  `Turn`を待つときはほかのロックを持たないためである（functional-design-block.md「ReadOrder」）
- **ディスクを読むスナップショットは、dirty 層を写し取るロックの中で取る**（`DirtyLayer::collect()`）。書き出し（「Flusher」）は、新しいバージョンを`publish()`した後に、
  書き出した内容と同じ部分を同じロックの中で dirty 層から外す。ロックの中でスナップショットを取れば、外す前なら dirty 層の内容を、外した後なら新しいバージョンを読む。
  ロックの外で取ったスナップショットでは、古いバージョンを持ったまま外した後の dirty 層を見て、書き出す前の内容を返しうる。属性のサイズと`blocks`（`DirtyLayer::ranges_of()`）、`lseek()`の答え（`DirtyLayer::next_range()`）も、同じ理由で同じロックの中で取ったスナップショットから求める
- **`lseek()`と`blocks`は、まだ書き出していないデータも数える**（PRD F-02・F-31）。疎ファイルを扱うコマンドは、`blocks`がサイズに比べて小さいファイルで`SEEK_DATA`を呼び、データは無いと答えた範囲を、読まずに穴として写す。
  `blocks`が 0 なら、`SEEK_DATA`を呼ばずに全体が穴だと判断するコマンドもある（GNU tar の`-S`で確かめた）。どちらか一方でも dirty のデータを落とすと、コピーが成功と表示されて中身がゼロになりうる
- **`lseek()`は、位置を進めるたびに`next_range()`で次の区間だけを引く**。区間の全体を写すと、穴ごとに`lseek(2)`を呼ぶコピーで、区間の数の 2 乗の時間がかかるためである
- **ディスクを読むスナップショットは、`Turn`を取った後に取る**。書き出しは古い領域を空きに戻したコマンド列の後のコマンド列でしかその領域に書かず（「Flusher」）、
  後のコマンド列は先に`Turn`を取った読み出しが終わるまで始まらない。`Turn`の後に取ったスナップショットは、その読み出しより後に始まるコマンド列が書く領域を、内容を読むものとしては指さない（予約した領域は種別 1 で指すが、ディスクを読まない）
- `read_file` は **必ず `split()` を経由**する。P0 では区間が 1 つになる場合が大半だが、
  「1 回の read を単一の連続エクステントとしてしか扱えない」実装を採らない (F-20)
- `kZeroFill` は、ディスクの範囲では **`ExtentKind::kNotRecorded` / `kNotAllocated` のみ**に対応する。
  すなわちディスクの範囲では「**どの Allocation Descriptor も指していない、あるいは未記録と宣言された範囲**」だけがゼロになる。
  種別 0 の Allocation Descriptor が指す範囲は、たとえ物理的に未記録であっても `kPhysical` として扱い、
  ゼロ埋めしない(下位層が Blank Check を返した場合は `EIO`。F-02 / F-13)。
  この層の分離により、「未記録だからゼロ」と「構造的に破損しているから `EIO`」が混同されない。
  ほかに、ノードの末尾と dirty 範囲の末尾の間（末尾を越えて書いたときの穴）も`kZeroFill`になる
- 論理的なサイズ（ノードのサイズと dirty 範囲の末尾の大きいほう）を越える範囲は区間に含めず短い読み出しとして返す
- `statfs()` の `total_blocks` / `free_blocks` は `PartitionEntry` の値を用い、
  `total_files` はメタデータツリーのノード数を用いる。**読み取り専用マウントでは
  `free_files` を 0 とする** (F-01)
  - **Metadata Partition は数えない。** Metadata Partition は Physical Partition の中の領域であり、
    数えると同じ領域を 2 回数える。ファイルの中身を置くのは Physical Partition である
  - **Free Space Table の値が `kUnknownFreeSpace`（FFFFFFFFh）の partition が 1 つでもあれば（`has_unknown_free_space()`）、それらの空きとして `drive_free_blocks_` を 1 回だけ足す。**
    UDF 2.60 は Pseudo OverWrite の partition の Free Space Table の値を FFFFFFFFh にすると定めており、空きはディスクに記録されない。
    `drive_free_blocks_` はマウントのときにドライブのトラックの Free Blocks から求めた値である（読み書きできる BD-R は `MetadataCommitter::free_blocks()` の初期値と同じ `TrackSpace::free_blocks()`）
    （functional-design-fuse.md「MountLifecycle」）。`PartitionEntry::free_blocks` は書き換えない
  - **空きが総数を超えるときは、空きを総数にする。** 使用容量（総数 − 空き）が負にならないためである
  - 空きはマウントのしかたと関係しない。読み取り専用であることは `ST_RDONLY` で示し、空きを 0 にして示さない
  - **読み書きできるマウントでは、`SpaceAccount`の使える空きを返す**。書いた分は、書き出しを待たずに減る。消した分は、記録し終えた後に増える。
    `PartitionEntry::free_blocks` はマウントで読んだ LVID の値のままで、その後の変化を反映しないためである
- **`AttrPolicy::apply()` を通さずに `InodeAttr` を外へ出さない** (F-21)。
  `lookup` / `getattr` / `readdir`(`readdirplus` を含む)の全経路が同じ 1 つの関数を通る。
  `Node::attr()` が返すのはディスク上の生の値であり、これを FUSE レイヤーへ直接渡さない
- **`".."`の親は、問い合わせのたびに同じスナップショットの木から探し、ノードには持たせない**（`parent_of()`）。持たせると、作成・名前の変更・ジャーナルから戻す処理など、ノードを作り直すすべての箇所で更新が要り、漏れると古い親を返すためである。
  1 回の時間はノードの数に比例するが、`".."`が来るのは、カーネルが忘れたディレクトリの位置を調べるときで、普段の読み書きでは来ない（前提）。ルート以外のディレクトリは 1 つのディレクトリだけの子なので、親は 1 つに決まる
- **シンボリックリンクのサイズは、`getattr()`がリンク先の文字列のバイト数に置き換える**。ノードのサイズは Path Component の列のバイト数で、`readlink(2)`が返す長さと違うためである。`lstat(2)`のサイズを`readlink(2)`の領域の大きさに使うプログラムがある

## DirtyLayer

**説明**: 書き込んだ内容を、ディスクへ書き出すまで RAM に持つ dirty 層。inode ごとに、ファイル内オフセットで重ならない区間として持つ（PRD F-26「dirty 層をファイル内オフセットで引き」）。
メタデータツリーのバージョンとは別に持つ。`main()`が持ち、`FileSystem`と`Flusher`が参照する。

**責務**:
- 書き込みを、inode 単位のデータロックを持って区間へ載せる
- 読み出しのために、要求範囲に重なる区間を写し取り、同じロックの中でスナップショットを取る。ファイルの dirty 範囲の末尾を返す
- `getattr`と`lseek`のために、内容を写さずに区間の位置を返す。同じロックの中でスナップショットを取る
- 書き出した内容と同じ部分を区間から外す（`Flusher`が呼ぶ）
- 編集（`FileEditor`）に合わせた区間の変更と、編集した次のバージョンの公開を、1 回のロックで行う
- ファイルごとに配置の版を持つ。編集が区間を変えたら進め、書き出しは選んだ後に変わったかをこれで調べる
- dirty の総量と、ECC ブロックごとの最初に dirty になった時刻を持つ（書き出しの契機とライトバックスロットリングに使う）

**インターフェース**:
```cpp
class DirtyLayer {
 public:
  using Clock = std::chrono::steady_clock;

  // 写し取った 1 区間
  struct Piece {
    std::uint64_t offset = 0;
    std::vector<std::byte> bytes;
  };

  // 要求範囲に重なる区間（昇順・重ならない）と、そのファイルの dirty 範囲の末尾（無ければ 0）と、
  // 区間を写し取ったのと同じロックの中で取ったスナップショット
  struct View {
    std::vector<Piece> pieces;
    std::uint64_t end = 0;
    std::uint64_t layout = 0;  // 配置の版
    Snapshot snapshot;
  };

  // edit() が区間に行う手順 1 つ。kDiscard は [first, first + second) を捨て、kZero は [first, second) に
  // ゼロを載せ、kFill は first から content を、区間の無い部分にだけ載せる
  struct DirtyStep {
    enum class Kind : std::uint8_t { kDiscard, kZero, kFill };
    Kind kind = Kind::kDiscard;
    std::uint64_t first = 0;
    std::uint64_t second = 0;
    std::vector<std::byte> content;
  };

  // dirty 範囲の末尾と、同じロックの中で取ったスナップショット
  struct End {
    std::uint64_t end = 0;
    Snapshot snapshot;
  };

  // 全区間の位置と長さ（昇順・重ならない）と dirty 範囲の末尾と、同じロックの中で取ったスナップショット
  struct Ranges {
    std::vector<ByteRange> ranges;
    std::vector<std::uint64_t> covering;  // 編集の手順が載せた内容がある 64 KiB の区切りの番号（昇順）
    std::uint64_t end = 0;
    std::uint64_t layout = 0;  // 配置の版
    Snapshot snapshot;
  };

  // ある位置を含むか、それより後ろの最初の区間 [begin, stop)（無ければどちらも最大値）と、dirty 範囲の末尾と、
  // 同じロックの中で取ったスナップショット
  struct Next {
    std::uint64_t begin = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t stop = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t end = 0;
    Snapshot snapshot;
  };

  // 書き込み 1 回の結果
  struct WriteEffect {
    bool starts_dirty = false;         // 区間が無かったファイルに初めて載せた
  };

  // dirty を持つファイル 1 つ
  struct DirtyFile {
    Ino ino = 0;
    std::uint64_t bytes = 0;                           // dirty のバイト数
    Clock::time_point since;                           // 最も古い dirty データを載せた時刻
  };

  void set_journal(JournalSink* journal) noexcept;
  [[nodiscard]] WriteEffect write(Ino ino, std::uint64_t offset, std::span<const std::byte> data);
  [[nodiscard]] View collect(Ino ino, std::uint64_t offset, std::uint64_t size,
                             const SnapshotSource& source) const;
  [[nodiscard]] End end_of(Ino ino, const SnapshotSource& source) const;
  [[nodiscard]] Ranges ranges_of(Ino ino, const SnapshotSource& source) const;
  [[nodiscard]] Next next_range(Ino ino, std::uint64_t offset, const SnapshotSource& source) const;
  void forget(Ino ino, std::uint64_t offset, std::span<const std::byte> flushed,
              Clock::time_point flushed_since, std::uint64_t layout);
  void mark_modified(Ino ino, FileTime time);
  [[nodiscard]] std::optional<FileTime> modified_of(Ino ino) const;
  void edit(Ino ino, std::span<const DirtyStep> steps, SnapshotSource& source,
            std::shared_ptr<const MetadataTree> next, std::optional<FileTime> taken,
            const ChangeRecord* record = nullptr);
  [[nodiscard]] std::uint64_t layout_of(Ino ino) const;
  [[nodiscard]] std::uint64_t total_bytes() const noexcept;
  [[nodiscard]] std::uint64_t touched_ecc_blocks() const noexcept;
  [[nodiscard]] std::vector<DirtyFile> dirty_files() const;
  [[nodiscard]] std::optional<Clock::time_point> since_of(Ino ino) const;
  // 写した区間に手順を当てた結果。内容は変えない
  [[nodiscard]] static Ranges apply_steps(Ranges ranges, std::span<const DirtyStep> steps);

 private:
  // 1 ファイルの dirty 範囲。lock が inode 単位のデータロック（PRD F-20 の順位 2）
  struct File {
    mutable std::mutex lock;
    std::map<std::uint64_t, std::vector<std::byte>> ranges;
    std::uint64_t bytes = 0;
    std::map<std::uint64_t, Clock::time_point> dirtied_at;  // ECC ブロックの番号から、dirty になった時刻
    std::optional<FileTime> modified;  // 最後に書いた時刻（write を処理した時刻）
    std::uint64_t layout = 0;          // 配置の版
    std::set<std::uint64_t> covering;  // 編集の手順が載せた内容がある 64 KiB の区切りの番号
  };

  [[nodiscard]] File* find(Ino ino) const;
  [[nodiscard]] File& find_or_add(Ino ino);
  [[nodiscard]] static std::uint64_t overlay(File& file, std::uint64_t offset,
                                             std::span<const std::byte> data);
  [[nodiscard]] static std::uint64_t drop_equal(File& file, std::uint64_t offset,
                                                std::span<const std::byte> flushed);
  [[nodiscard]] static std::uint64_t keep_differing(File& file, std::uint64_t start,
                                                    const std::vector<std::byte>& bytes,
                                                    std::uint64_t offset,
                                                    std::span<const std::byte> flushed);
  [[nodiscard]] static bool overlaps(const File& file, std::uint64_t block);
  static void cover(File& file, std::uint64_t begin, std::uint64_t end);
  [[nodiscard]] static std::uint64_t end_of(const File& file);
  void put(File& file, std::uint64_t offset, std::span<const std::byte> data);
  void apply(File& file, const DirtyStep& step);
  void discard(File& file, std::uint64_t offset, std::uint64_t length);
  void fill(File& file, std::uint64_t offset, std::span<const std::byte> content);
  static void split_at(File& file, std::uint64_t offset);
  void redate(File& file);

  mutable std::mutex files_lock_;  // dirty ブロックマップのロック（PRD F-20 の順位 3）
  std::unordered_map<Ino, std::unique_ptr<File>> files_;
  std::atomic<std::uint64_t> total_bytes_{0};
  std::atomic<std::uint64_t> touched_ecc_blocks_{0};
  JournalSink* journal_ = nullptr;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `set_journal` | `public` | `journal`: 変更のログ（無ければ`nullptr`） | なし。要求を受ける前に入れる | 失敗しない |
| `write` | `public` | `ino`: 書く対象。`offset`: ファイル内オフセット。`data`: 書く内容 | `WriteEffect`。`starts_dirty`は、区間が無かった`File`に載せたか。`find_or_add()`で`File`を得て、`File::lock`を持って`put()`し、変更のログがあれば同じロックの中で`JournalSink::on_write()`を呼ぶ。`data`が空なら何もせず偽 | 失敗しない |
| `collect` | `public` | `ino`: 読む対象。`offset`/`size`: 要求範囲。`source`: バージョンの保持者 | `View`。`File::lock`を持って、要求範囲に重なる部分を写し取り、`source.acquire()`でスナップショットを取る。`end`はファイルの dirty 範囲の末尾（要求範囲によらない）、`layout`は配置の版。`File`が無ければ、区間は空で、スナップショットは`files_lock_`を放した後に取る | 失敗しない |
| `end_of` | `public` | `ino`: 対象。`source`: バージョンの保持者 | `End`。`File::lock`を持って、ファイルの dirty 範囲の末尾を読み、スナップショットを取る。dirty 範囲が無ければ末尾は 0 | 失敗しない |
| `ranges_of` | `public` | 同上 | `Ranges`。`File::lock`を持って、全区間の位置と長さ（内容は写さない）と`covering`と末尾と配置の版を読み、スナップショットを取る。`File`が無ければ区間は空で末尾は 0 | 失敗しない |
| `next_range` | `public` | `ino`・`source`: 同上。`offset`: 位置 | `Next`。`File::lock`を持って、終わりが`offset`より後ろの最初の区間を`File::ranges`から二分探索で引き、末尾を読み、スナップショットを取る。`File`が無ければ区間は無く末尾は 0 | 失敗しない |
| `forget` | `public` | `ino`: 書き出したファイル。`offset`: 書き出した範囲の先頭のファイル内オフセット。`flushed`: 書き出した内容。`flushed_since`: 書き出したラウンドの開始時刻。`layout`: 書き出す範囲を選んだときの配置の版 | なし（`void`）。`File::lock`を持って、配置の版が`layout`と違えば何もしない。同じなら`drop_equal()`し、減ったバイト数を`File::bytes`と`total_bytes_`から引く。範囲に重なる ECC ブロックのうち、外した後にどれかの区間が重なるもの（`overlaps()`が真）は`File::dirtied_at`を`flushed_since`にし、重ならないものは`File::dirtied_at`と`File::covering`から消す | 失敗しない |
| `mark_modified` | `public` | `ino`: 書いたファイル。`time`: 書いた時刻 | なし（`void`）。`File::lock`を持って、`modified`が無いか`time`より古ければ`time`にする | 失敗しない |
| `modified_of` | `public` | `ino`: 対象 | `File::lock`を持って読んだ`modified`。ファイルの記録が無ければ値が無い。書き出しの後も消さない（ノードと同じ値になる） | 失敗しない |
| `edit` | `public` | `ino`: 編集したファイル。`steps`: 区間に行う手順。`source`: バージョンの保持者。`next`: 編集した次のバージョン。`taken`: ノードへ移した書いた時刻。`record`: 変更のログのレコード（無ければ`nullptr`） | なし（`void`）。`File::lock`を 1 回持ったまま、手順を順に`apply()`し、手順があれば配置の版を 1 進め、`modified`が`taken`と同じなら消し、変更のログと`record`があれば`JournalSink::on_change()`を呼び、`source.publish(next)`する。ファイルの記録が無く、手順も書くレコードも無ければ、記録を足さずに公開だけする | 失敗しない |
| `layout_of` | `public` | `ino`: 対象 | `File::lock`を持って読んだ配置の版。ファイルの記録が無ければ 0 | 失敗しない |
| `total_bytes` | `public` | なし | 全ファイルの dirty のバイト数（`total_bytes_`）。ロックを取らない | 失敗しない |
| `touched_ecc_blocks` | `public` | なし | 全ファイルの、dirty の区間が重なる ECC ブロックの数の和（`File::dirtied_at`の数の和）。ロックを取らない | 失敗しない |
| `since_of` | `public` | `ino`: ファイル | 最も古い dirty データの時刻。dirty が無ければ`std::nullopt` | 失敗しない |
| `dirty_files` | `public` | なし | dirty を持つファイルの`DirtyFile`の列（`since`の昇順）。`files_lock_`の中で`File`の列を写し、放した後に`File::lock`を 1 つずつ持って読む。`since`は`File::dirtied_at`の最小 | 失敗しない |
| `apply_steps` | `public static` | `ranges`: 写した区間。`steps`: 手順 | 手順を当てた後の`ranges`・`covering`・`end`。`kDiscard`は範囲を区間から除き、区間が無くなった区切りを`covering`から除く。`kZero`・`kFill`は範囲を区間に足し、載る区切りを`covering`に足す。重なる区間と接する区間はつなぐ。配置の版とスナップショットは変えない | 失敗しない |
| `find` | `private` | `ino`: 対象 | `files_lock_`を持って引いた`File`へのポインタ。無ければ`nullptr` | 失敗しない |
| `find_or_add` | `private` | 同上 | `files_lock_`を持って引いた`File`。無ければ足す | 失敗しない |
| `overlay` | `private static` | `file`: 対象（呼び出し側が`File::lock`を持つ）。`offset`/`data`: 書く範囲と内容 | 新しく dirty になったバイト数。書く範囲に重なる区間はその場で書き換え、どの区間にも無い部分だけを新しい区間にする。既存の区間を確保し直さないので、費用は書いた長さと触れた区間の数で決まる | 失敗しない |
| `drop_equal` | `private static` | `file`: 対象（呼び出し側が`File::lock`を持つ）。`offset`/`flushed`: 書き出した範囲と内容 | 外したバイト数。範囲に重なる区間のうち、`flushed`と同じバイトが続く部分を外す。区間の途中を外したら区間を 2 つに分ける | 失敗しない |
| `keep_differing` | `private static` | `file`: 対象（呼び出し側が`File::lock`を持つ）。`start`/`bytes`: 表から外した区間。`offset`/`flushed`: 書き出した範囲と内容 | 戻さなかったバイト数。区間のうち、書き出した内容と違うバイトと書き出した範囲の外のバイトを、続く部分ごとに区間として表へ戻す（`drop_equal()`が区間ごとに呼ぶ） | 失敗しない |
| `overlaps` | `private static` | 同上 | その ECC ブロックにどれかの区間が重なれば`true` | 失敗しない |
| `end_of`（`File`） | `private static` | `file`: 対象（呼び出し側が`File::lock`を持つ） | 最後の区間の末尾。区間が無ければ 0 | 失敗しない |
| `put` | `private` | `file`: 対象（呼び出し側が`File::lock`を持つ）。`offset`/`data`: 載せる範囲と内容 | なし（`void`）。`overlay()`し、増えたバイト数を`File::bytes`と`total_bytes_`に足し、重なる ECC ブロックのうち`File::dirtied_at`に無いものを今の時刻で入れる（あるものは変えない） | 失敗しない |
| `apply` | `private` | `file`: 同上。`step`: 手順 | なし（`void`）。`DirtyStep::kind`に応じて`discard()`・`put()`・`fill()`を呼び、`put()`・`fill()`した範囲を`cover()`する | 失敗しない |
| `cover` | `private static` | `file`: 同上。`begin`/`end`: 載せた範囲 | なし（`void`）。範囲が載る 64 KiB の区切りの番号を`File::covering`に足す。範囲が空なら何もしない | 失敗しない |
| `end_after` | `-`（匿名名前空間） | `offset`/`length`: 範囲 | 範囲の終わり。64 ビットを超えれば最大値 | 失敗しない |
| `end_of_step` | `-`（匿名名前空間） | `step`: 手順 | 手順が触れる範囲の終わり | 失敗しない |
| `add_blocks` | `-`（匿名名前空間） | `blocks`: 積み先。`begin`/`end`: 範囲 | なし（`void`）。範囲（空でない）が載る 64 KiB の区切りの番号を足す | 失敗しない |
| `append_range` | `-`（匿名名前空間） | `ranges`: 積み先。`begin`/`end`: 範囲 | なし（`void`）。空でない範囲を積む。最後の区間に接していればつなぐ | 失敗しない |
| `replace_range` | `-`（匿名名前空間） | `ranges`: 区間。`begin`/`end`: 範囲。`is_loaded`: 範囲に内容を載せるか | 範囲を除いた区間。`is_loaded`ならその範囲を 1 つの区間として足す | 失敗しない |
| `overlaps_block` | `-`（匿名名前空間） | `ranges`: 区間。`block`: 64 KiB の区切りの番号 | 区切りに重なる区間があるか | 失敗しない |
| `discard` | `private` | `file`: 同上。`offset`/`length`: 捨てる範囲（終わりが 64 ビットを超えれば、`offset`から後ろすべて） | なし（`void`）。範囲の端で区間を`split_at()`で分け、範囲の中の区間を消し、減ったバイト数を`File::bytes`と`total_bytes_`から引いて`redate()`し、区間が無くなった区切りを`File::covering`から消す | 失敗しない |
| `fill` | `private` | `file`: 同上。`offset`/`content`: 載せる範囲と内容 | なし（`void`）。範囲のうち区間の無い部分にだけ`content`を`put()`する | 失敗しない |
| `split_at` | `private static` | `file`: 対象（呼び出し側が`File::lock`を持つ）。`offset`: 分ける位置 | なし（`void`）。`offset`を途中に含む区間を、`offset`で 2 つに分ける | 失敗しない |
| `redate` | `private` | `file`: 同上 | なし（`void`）。`File::dirtied_at`を、今の区間が重なる ECC ブロックごとに、元の`dirtied_at`の最も古い時刻で入れ直す（区間を捨て、ずらした後の ECC ブロックの番号に合わせる。最も古い dirty データの時刻を遅らせない） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `Piece::offset` / `bytes` | `public` | 区間の先頭のファイル内オフセットと、写し取った内容 |
| `View::pieces` / `end` / `layout` / `snapshot` | `public` | 要求範囲に重なる区間、ファイルの dirty 範囲の末尾、配置の版、同じロックの中で取ったスナップショット |
| `DirtyStep::kind` / `first` / `second` / `content` | `public` | `edit()`が区間に行う手順（`kDiscard`は`[first, first + second)`を捨てる、`kZero`は`[first, second)`にゼロを載せる、`kFill`は`first`から`content`を区間の無い部分にだけ載せる） |
| `End::end` / `snapshot` | `public` | ファイルの dirty 範囲の末尾と、同じロックの中で取ったスナップショット |
| `Ranges::ranges` / `covering` / `end` / `layout` / `snapshot` | `public` | 全区間の位置と長さ（`ByteRange`）、`File::covering`の写し、ファイルの dirty 範囲の末尾、配置の版、同じロックの中で取ったスナップショット |
| `Next::begin` / `stop` / `end` / `snapshot` | `public` | 区間の先頭と終わり（区間が無ければどちらも最大値）、ファイルの dirty 範囲の末尾、同じロックの中で取ったスナップショット |
| `WriteEffect::starts_dirty` | `public` | 区間が無かったファイルに初めて載せたか。`Flusher::on_written()`が書き出しのスレッドを起こすかの判定に使う |
| `DirtyFile::ino` / `bytes` / `since` | `public` | ファイル、dirty のバイト数、最も古い dirty データを載せた時刻 |
| `File::lock` | `private` | inode 単位のデータロック（PRD F-20 の順位 2）。`File`のほかの欄を守る |
| `File::ranges` | `private` | 区間の先頭のファイル内オフセットから内容への表。区間は重ならない（接することはある） |
| `File::bytes` | `private` | 区間の長さの和 |
| `File::dirtied_at` | `private` | ファイル内の ECC ブロックの番号から、その ECC ブロックが dirty になった時刻への表。区間が無い状態から最初に載せた時刻を入れ、書き込みでは変えない。書き出しが外した後に区間が残れば、そのラウンドの開始時刻にする |
| `File::modified` | `private` | 最後に書いた時刻。`edit()`がノードへ移した後に消す |
| `File::layout` | `private` | 配置の版。`edit()`の手順が区間を変えるたびに 1 進める。書き込みと`forget()`では進めない |
| `File::covering` | `private` | `edit()`の手順`kZero`・`kFill`が内容を載せた 64 KiB の区切りの番号。その区切りの dirty が無くなるまで持つ |
| `files_lock_` | `private` | dirty ブロックマップのロック（PRD F-20 の順位 3）。`files_`を守る |
| `files_` | `private` | inode 番号から`File`への表 |
| `total_bytes_` | `private` | 全ファイルの`File::bytes`の和。ライトバックスロットリングがロックを取らずに読む |
| `touched_ecc_blocks_` | `private` | 全ファイルの`File::dirtied_at`の数の和。`SpaceAccount`が、計画を作らずに受け付けてよいかを調べるのに使う |
| `journal_` | `private` | 変更のログ。無ければレコードを書かない |

**依存関係**: `SnapshotSource`（`collect`・`end_of`・`ranges_of`・`next_range`・`edit`） / `Snapshot`（同じく`edit`を除く 4 つ） / `extent_edit`（`ByteRange`） / `MetadataTree`（`edit`） / `JournalSink`（`write`・`edit`）

**設計上の要点**:
- **変更のログのレコードを、区間を変えるのと同じ`File::lock`の中で書く**（`set_journal()`）。`write()`は載せた後に`JournalSink::on_write()`、`edit()`は引数のレコードがあれば手順を当てた後に`on_change()`を呼ぶ。同じファイルへの変更の順を、RAM と変更のログでそろえるためである（functional-design-journal.md「書く時点と同期」）。dirty になった時刻（`File::dirtied_at`）は、レコードを書く前に同じロックの中で入れる
- **`files_lock_`と`File::lock`を同時に持たない**。`File`は表から外さず、`unordered_map`は要素を足しても要素の位置を動かさないので、`files_lock_`を放した後も`File`を使える。どちらのロックもディスク I/O をまたがない（PRD F-20）
- **1 回の書き込みは`File::lock`を持ったまま区間に載せ、読み手は同じロックを持って写し取る**。1 回の書き込みの一部だけが見える状態を作らない（PRD F-26）
- **写し取った内容を返し、区間への参照を返さない**。読み手がロックを放した後に書き込みが区間を書き換えても、読み手の内容は変わらない
- **スナップショットは`File::lock`の中で取る**（`collect`・`end_of`・`ranges_of`・`next_range`）。`forget`も同じロックの中で外すので、読み手は「外す前の dirty 層」か「外した後の dirty 層と、外す前に`publish()`された新しいバージョン」のどちらかを見る（functional-design-fs.md「FileSystem」の設計上の要点）。
  `SnapshotSource::acquire()`は`std::atomic`の読み出しで、ほかのロックを取らない。`std::atomic<std::shared_ptr>`は内部にロックを持つが（libstdc++ はポインタの最下位ビット）、
  持つのは参照カウントを増やす間だけで、その間にほかのロックを取らず、手放したバージョンの破棄もロックを放した後に行う。`File::lock`の中で呼んでもロックの順序は食い違わない
- **編集の区間の変更と公開は`File::lock`を 1 回持つ間に行う**（`edit`）。分けると、間に入った読み出しが、新しい区間と古いバージョンを組み合わせ、上書きされたはずの内容を返すためである（PRD F-26「読み手が中途半端な状態を観測しない」）
- **ゼロと embedded data は、区間の無い部分にだけ載せる**（`kFill`）。下書きを作ってから公開するまでの間に入った書き込みを消さないためである
- **配置の版は、区間を変える手順のすべてで進める**。書き出しは、選んでから公開するまでの間に版が変わったファイルの書いた範囲を使わない。ゼロを載せる手順でも進めるのは、
  選んだ後に載せたゼロを書かないまま、伸びたサイズだけを記録しないためである
- **編集の手順が載せた内容のある区切りを覚える**（`covering`）。縮めて消した内容を覆うゼロは、手順（`kZero`・`kFill`）だけが載せる。そのゼロを書かずに伸びたサイズを記録すると、異常終了の後に消した内容が読めるので、
  書き出しがファイルを分けて書くときも、この区切りは最初に書く（「Flusher」の`cut_to_fit()`）。`write(2)`のデータは、記録が遅れても前の内容が読めるだけなので覚えない。区切りの一部を書き出して dirty が残れば、覚えたままにする
- **外すのは、書き出した内容と同じバイトだけである**（`drop_equal`）。書き出している間に同じ範囲へ書き込みが来たら、その部分は内容が違うので dirty のまま残り、次の書き出しで書かれる。
  同じ値を書き直した部分は外れるが、ディスクの内容と同じなので読み出しは変わらない。配置の版が変わっていれば何も外さない。書いた位置を今のバージョンが指すとは限らないためである
- **dirty になった時刻は ECC ブロック（64 KiB）ごとに持つ**。書き出しは ECC ブロックの単位か dirty の全体で行うので、一部を書き出すとその ECC ブロックの時刻が消え、残った dirty の最も古い時刻が分かる（PRD F-25「経過時間の判定は最も古い dirty データの滞留時間を基準とする」）。
  書き出した ECC ブロックに区間が残ったら（書き出しの最中に書き足されたなど）、時刻をそのラウンドの開始時刻にする。ラウンドは 64 KiB の区切りにある dirty の全体を書き、`forget()`に渡さないのは書く範囲を決めたときに dirty でなかった部分だけなので、残ったバイトはラウンドの開始後に書かれたものだけである。
  書き込みでは時刻を進めないので、書き込みが続く ECC ブロックも`flush_interval`で書き出される（PRD F-25「最終アクセス時刻を基準とする方式を採らない」）。区間ごとには持たない。書き込みのたびに区間が分かれたりつながったりするためである

## Flusher

**説明**: dirty 層の内容をディスクへ書き出す（遅延フラッシュ。PRD F-25）。書き出しのスレッドを 1 本持ち、契機を待って書き出す。
ライトバックスロットリング、マウント単位のエラー状態、アンマウントでの書き出しも持つ。
読み書きできるマウントのときだけ`main()`が作る。

**責務**:
- 書き出しの契機（`flush_interval`・`dirty_limit`・空きが少ない・アンマウント）を待ち、契機ごとに書き出す範囲を決めて書き出す
- 1 回の書き出し（ラウンド）を、データを書くコマンド列と、メタデータを記録するコマンド列に分け、どのコマンド列も`Turn`を取ってから行う（PRD F-20・F-25）
- 記録が成功したら、書き出した内容と同じ部分を dirty 層から外す。失敗したら dirty のまま残し、エラー状態を立てる（PRD F-25・F-26・F-27）
- 書き込みに失敗したら、待たずに場所を変えて 1 回書き直す。それも失敗したら、変更する操作を断り、アンマウントでもう一度書く（「書き込みに失敗したとき」の項）
- dirty の総量が`dirty_limit`を超える間、`write(2)`の応答を保留し、総量が戻ったら受けた順に応答する。書き出せなければ断る（ライトバックスロットリング。「応答待ちの列」）
- 書き出しと重なった編集の応答を保留し、そのファイルを書き直した後に返す（「応答待ちの列」の E-2）
- 書き出しの統計とパディング浪費率の WARNING

**インターフェース**:
```cpp
// 応答を保留した要求の受け口。応答の返し方は FUSE レイヤーが実装する（fs レイヤーは libfuse を知らない）
class PendingReply {
 public:
  PendingReply() = default;
  PendingReply(const PendingReply&) = delete;
  PendingReply& operator=(const PendingReply&) = delete;
  PendingReply(PendingReply&&) = delete;
  PendingReply& operator=(PendingReply&&) = delete;
  virtual ~PendingReply() = default;  // 応答せずに捨てるときは、デストラクタだけが呼ばれる
  virtual void complete() = 0;
};

// 応答を保留した write(2) の受け口
class ThrottledReply : public PendingReply {
 public:
  virtual void refuse() = 0;  // 書き出せないので断る
};

class Flusher final : public KeyRecorder {
 public:
  using Clock = std::chrono::steady_clock;

  struct Config {
    std::uint64_t dirty_limit = std::uint64_t{256} * 1024 * 1024;
    std::chrono::seconds flush_interval{300};
    std::chrono::milliseconds hold_limit{10000};  // 1 コマンド列のデバイス占有時間の上限
    std::uint32_t max_extents = kMaxExtentsPerFile;  // 1 ファイルのエクステント数の上限
    std::uint32_t max_files_per_round = 4096;    // 1 ラウンドで書くファイルと、記録する書いていないファイルの、それぞれの数の上限。4 未満は 4。kUnmount と、空きが reserve より少ない間は区切らない
    std::uint32_t max_writes = kMaxCommitWrites;  // 1 回の記録で、メタデータを書く WRITE(12) の数の上限。kUnmount では区切らない
    bool packs_tails = true;                     // 端数を相乗りさせるか。BD-RE でも行う
    std::uint64_t warning_interval_bytes = std::uint64_t{100} * 1024 * 1024;  // 浪費率を判定する実データの間隔
  };

  Flusher(FileSystem& file_system, DirtyLayer& dirty, SnapshotSource& source, BlockCache& cache,
          ReadOrder& order, DeviceIoLock& lock, TreeWriter& writer, MetadataCommitter& committer,
          SpaceAccount& space, Statistics& statistics, Logger& logger, Config config);

  Flusher(const Flusher&) = delete;
  Flusher& operator=(const Flusher&) = delete;
  Flusher(Flusher&&) = delete;
  Flusher& operator=(Flusher&&) = delete;
  ~Flusher() override;   // finish() を呼ばずに壊すときはスレッドを止めるだけで、書き出さない

  void set_journal(Journal* journal) noexcept;
  [[nodiscard]] Result<void> record_journal_key(const JournalKey& key) override;

  void start();
  void on_written(DirtyLayer::WriteEffect effect);
  void on_edited(Ino ino);
  void on_refused();
  void reply_to_edit(Ino ino, std::unique_ptr<PendingReply> reply);
  void reply_when_admitted(std::unique_ptr<ThrottledReply> reply);
  void close_replies();
  [[nodiscard]] bool has_failed() const noexcept;
  [[nodiscard]] bool refuses_changes() const noexcept;
  [[nodiscard]] Result<void> finish();

 private:
  // 書き出す 1 ファイルと、書き出す範囲（「FlushPlan」）
  struct FlushTarget {
    Ino ino = 0;
    std::uint64_t layout = 0;         // 写したときの配置の版
    FilePlan plan;                    // 書く範囲と、相乗りさせる端数
    std::optional<std::vector<std::uint64_t>> required;  // 分けて書くときも必ず書く 64 KiB の区切りの番号（昇順）。値が無ければ分けない
  };

  // 続けて書く範囲 1 つ
  struct Bundle {
    Ino ino = 0;
    std::uint64_t layout = 0;
    PlannedRange planned;
  };

  // 相乗りさせる端数 1 つ
  struct Tail {
    Ino ino = 0;
    std::uint64_t layout = 0;
    FlushRange range;
  };

  // 応答を保留した編集 1 つ
  struct HeldEdit {
    Ino ino = 0;
    std::unique_ptr<PendingReply> reply;
  };

  // ラウンドが成功したか、進んだか（データを書いたか、写したときから配置の版が変わったファイルを捨てたか、記録したか）
  struct RoundOutcome {
    bool succeeded = false;
    bool progressed = false;
    bool committed = false;  // メタデータの記録が成功した
    std::vector<BlockRange> released;  // 記録が空きに戻したブロック
  };

  // 失敗の後にどうするかを分ける種類
  enum class FailureKind : std::uint8_t { kWrite, kNoSpace, kUnreadableMetadata };

  // 応答待ちの列から取り出した受け口
  struct ReadyReplies {
    std::vector<std::unique_ptr<PendingReply>> completed;
    std::vector<std::unique_ptr<ThrottledReply>> refused;
    [[nodiscard]] bool empty() const noexcept;
  };

  // 記録するものと、中身を待たずに記録するものを選んだか
  struct Selection {
    EditChoice choice;
    bool precedes_content = false;  // 中身を待たずに記録するものを選んだ
  };

  // ディスクに書いた 1 範囲。メタデータを切り替えた後に dirty 層から外す
  struct WrittenRange {
    Ino ino = 0;
    std::uint64_t layout = 0;             // 写したときの配置の版
    std::uint64_t offset = 0;             // ファイル内オフセット
    std::vector<std::byte> content;       // 書いた内容のうち、ファイルの論理的なサイズまで
    std::vector<DataPlacement> placement; // 書いた位置（Physical Partition の中のブロック）
    std::vector<DataRun> runs;            // この範囲だけのために割り当てた run
    std::vector<DataRun> reserved;        // この範囲を書いた、予約の run
    std::optional<std::uint32_t> packed_run;  // 相乗りした端数なら、共有する ECC ブロックの先頭のブロック
    std::uint64_t moved = 0;              // runs のうち、公開のときに使える空きから引いた ECC ブロックの数
  };

  // 書き直す run 1 つと、そこに内容がある範囲
  struct RewriteUnit {
    std::uint32_t ecc_blocks = 0;
    std::vector<const WrittenRange*> ranges;
  };

  static void work(const std::stop_token& token, Flusher* self);
  void close_integrity();
  void wake();
  void run(const std::stop_token& token);
  [[nodiscard]] std::vector<Ino> take_requests() const;
  void settle_requests(FlushTrigger trigger, std::span<const Ino> chosen,
                       std::span<const Ino> deferred, bool succeeded);
  void settle_dropped(std::span<const Ino> deferred);
  void note_round(FlushTrigger trigger, const RoundOutcome& outcome, Clock::time_point started);
  [[nodiscard]] std::optional<FlushTrigger> next_trigger(std::unique_lock<std::mutex>& guard,
                                                         const std::stop_token& token);
  [[nodiscard]] std::optional<Clock::time_point> oldest_edit() const;
  [[nodiscard]] std::optional<Clock::time_point> oldest_of(std::span<const Clock::time_point> times) const;
  void wait_for_news(std::unique_lock<std::mutex>& guard, const std::stop_token& token,
                     std::optional<Clock::time_point> deadline);
  [[nodiscard]] ReadyReplies take_replies();
  [[nodiscard]] std::optional<FlushTrigger> ready_trigger(std::optional<Clock::time_point> oldest,
                                                          SpaceNeed space_need) const;
  [[nodiscard]] std::optional<Clock::time_point> next_deadline(std::optional<Clock::time_point> oldest,
                                                               std::vector<Clock::time_point> times) const;
  [[nodiscard]] std::optional<Clock::time_point> oldest_since() const;
  [[nodiscard]] std::vector<Clock::time_point> survey_dirty();
  [[nodiscard]] Journal::Unrecorded unrecorded();
  [[nodiscard]] std::map<Ino, Clock::time_point> oldest_unrecorded();
  [[nodiscard]] std::map<Ino, Clock::time_point> edit_times() const;
  [[nodiscard]] FileChoice files_for(FlushTrigger trigger, std::span<const Ino> requested,
                                     std::span<const Ino> dropped);
  [[nodiscard]] bool is_over_limit() const noexcept;
  [[nodiscard]] bool is_half_full() const noexcept;
  [[nodiscard]] bool is_edited(Ino ino, std::uint64_t layout) const;
  [[nodiscard]] std::vector<FlushTarget> targets_of(std::span<const Ino> inos);
  [[nodiscard]] std::vector<Ino> fit_targets(std::vector<FlushTarget>& targets) const;
  [[nodiscard]] static bool cut_to_fit(FlushTarget& target, std::uint64_t ecc_blocks);
  [[nodiscard]] RoundOutcome run_round(FlushTrigger trigger, std::span<const FlushTarget> targets,
                                       bool has_short, std::vector<Ino>& deferred,
                                       std::vector<Ino>& left, Clock::time_point started);
  void settle_space(FlushTrigger trigger, const RoundOutcome& outcome);
  void forget_written(std::span<const WrittenRange> written, Clock::time_point started);
  [[nodiscard]] bool publish_written(const EditGuard& edits, FlushTrigger trigger,
                                     std::vector<WrittenRange>& written,
                                     std::vector<DataRun>& allocated);
  void hold_published(const SpaceAccount::Change& change, const Snapshot& before,
                      std::span<const Ino> changed, std::span<WrittenRange> written);
  void drop_edited(std::span<const FlushTarget> targets, std::vector<WrittenRange>& written,
                   std::vector<DataRun>& allocated, std::vector<Ino>& deferred);
  void drop_file(Ino ino, std::vector<WrittenRange>& written, std::vector<DataRun>& allocated);
  [[nodiscard]] Selection select_edits(const EditGuard& edits, FlushTrigger trigger,
                                       std::span<const WrittenRange> written, bool has_short,
                                       WriteLimits limits);
  [[nodiscard]] bool can_precede_content(const EditGuard& edits, const Node& node,
                                         std::span<const ByteRange> dirty) const;
  [[nodiscard]] std::uint32_t files_limit(FlushTrigger trigger) const;
  [[nodiscard]] std::uint64_t spare_ecc_blocks() const;
  [[nodiscard]] std::uint64_t fresh_blocks_of(const EditGuard& edits, FlushTrigger trigger,
                                              const CommitWrites& writes) const;
  [[nodiscard]] WriteLimits write_limits(FlushTrigger trigger, std::uint64_t spare_ecc_blocks) const;
  [[nodiscard]] std::uint32_t gap_writes_limit(FlushTrigger trigger, const CommitWrites& writes) const;
  [[nodiscard]] bool record(FlushTrigger trigger, const Recording& recording,
                            std::span<const Ino> failed, RoundOutcome& outcome);
  void settle_edits();
  [[nodiscard]] Result<void> write_data(std::span<const FlushTarget> targets,
                                        std::vector<WrittenRange>& written,
                                        std::vector<DataRun>& allocated);
  [[nodiscard]] Result<void> write_bundles(std::span<const Bundle> bundles,
                                           std::vector<WrittenRange>& written,
                                           std::vector<DataRun>& allocated);
  [[nodiscard]] Result<void> synchronize_data(std::span<const WrittenRange> written);
  [[nodiscard]] Result<void> rewrite_data(std::span<const WrittenRange> written);
  [[nodiscard]] static std::map<std::uint32_t, RewriteUnit> rewrite_units_of(
      std::span<const WrittenRange> written);
  [[nodiscard]] static std::vector<std::byte> image_of(std::uint32_t first_block,
                                                       const RewriteUnit& unit);
  void abandon_data();
  [[nodiscard]] Result<std::vector<DataRun>> allocate(std::uint32_t ecc_blocks);
  void forget_cached(const DataRun& run);
  [[nodiscard]] Result<void> write_tails(std::span<const FlushTarget> targets,
                                         std::vector<WrittenRange>& written,
                                         std::vector<DataRun>& allocated);
  [[nodiscard]] Result<void> write_packed(std::span<const Tail> tails,
                                          std::span<const TailSlot> slots, std::size_t ecc_block,
                                          ReadOrder::Turn& turn, std::vector<WrittenRange>& written,
                                          std::vector<DataRun>& allocated);
  [[nodiscard]] std::vector<std::byte> compose_tails(std::span<const Tail> tails,
                                                     std::span<const TailSlot> slots,
                                                     std::size_t ecc_block, ReadOrder::Turn& turn);
  [[nodiscard]] Result<void> write_range(const Bundle& bundle, ReadOrder::Turn& turn,
                                         std::vector<WrittenRange>& written,
                                         std::vector<DataRun>& allocated);
  [[nodiscard]] Result<std::vector<std::byte>> compose(Ino ino, const FlushRange& range,
                                                       ReadOrder::Turn& turn);
  void discard(std::span<const DataRun> runs);
  void abandon_round(FlushTrigger trigger, std::span<const FlushTarget> targets,
                     std::span<const WrittenRange> written, std::span<const DataRun> allocated,
                     const Error& error);
  void drop_unreadable(FlushTrigger trigger, std::vector<WrittenRange>& written,
                       std::vector<DataRun>& allocated, std::vector<Ino>& deferred);
  void set_aside(FlushTrigger trigger, Ino ino, const Error& error);
  [[nodiscard]] std::optional<FilePlan> moved_plan(const FilePlan& plan) const;
  [[nodiscard]] static std::vector<BlockRange> unused_blocks_of(
      std::span<const DataRun> allocated, std::span<const WrittenRange> written);
  void release_dropped(std::span<const WrittenRange> dropped, std::span<const WrittenRange> kept,
                       std::vector<DataRun>& allocated);
  void fail(FlushTrigger trigger, const Error& error, FailureKind kind, std::span<const Ino> inos);
  void log_failure(const Error& error, std::string_view what) const;
  void count_padding(FlushTrigger trigger, std::span<const WrittenRange> written);
  void log_statistics() const;

  FileSystem& fs_;
  DirtyLayer& dirty_;
  SnapshotSource& source_;
  BlockCache& cache_;
  ReadOrder& order_;
  DeviceIoLock& lock_;
  TreeWriter& writer_;
  MetadataCommitter& committer_;
  SpaceAccount& space_;
  Statistics& statistics_;
  Logger& logger_;
  Config config_;

  mutable std::mutex mutex_;              // 以下の要求の状態を守る
  std::condition_variable_any changed_;
  std::set<Ino> draining_;                // kDirtyLimit か kFreeAll で書けずに持ち越したファイル
  std::deque<std::unique_ptr<ThrottledReply>> throttled_;  // 応答待ちの列（受けた順）
  std::set<Ino> dropped_;                 // 編集で書いた範囲を捨て、まだ書き直していないファイル
  std::vector<HeldEdit> held_edits_;      // 応答を保留した編集
  bool is_finishing_ = false;
  bool replies_closed_ = false;           // close_replies() の後。応答待ちの列から応答しない
  bool is_replying_ = false;              // 書き出しのスレッドが、取り出した受け口に応答している
  bool has_news_ = false;                 // 契機を判定した後に、要求の状態が変わった（書き込み・応答の保留・finish）
  std::set<FlushTrigger> stalled_;        // 成功したのに何も書かず何も記録しなかったラウンドの契機。状態が変わるまで選ばない
  std::map<Ino, Clock::time_point> edited_since_;  // ファイルごとの、記録していない編集が始まった時刻
  std::vector<Ino> taken_;                // このラウンドで記録に選んだ inode 番号（記録に失敗したら空）
  Clock::time_point taken_at_;            // それを選んだ時刻
  std::set<Ino> unwritable_;              // アンマウントで書き出せないと分かったファイル
  Clock::time_point interval_started_;    // 最後の kInterval のラウンドの開始時刻
  std::uint32_t run_ecc_blocks_ = 1;      // 1 回の書き込みになる ECC ブロックの数
  FlushFailures failures_;                // 失敗の後にどうするか。変えるのは書き出しのスレッドだけ
  std::map<Ino, Error> unreadable_;       // このラウンドで中身を読めなかったファイル
  std::atomic<std::uint64_t> postponed_bytes_{0};  // 後に回したファイルの dirty の量
  std::optional<Error> finish_error_;
  std::uint64_t data_since_warning_ = 0;  // パディング浪費率を判定してから書いた実データのバイト数
  std::jthread worker_;
  Journal* journal_ = nullptr;            // ジャーナル（無ければ古い部分を消さない）
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `Flusher()`（コンストラクタ） | `public` | 書き出しに使う部品と`config` | スレッドは起こさない。`config.max_files_per_round`が`kMinFilesPerRound`より小さければ`kMinFilesPerRound`にする | - |
| `set_journal` | `public` | `journal`: ジャーナル | なし。`start()`の前に入れる | 失敗しない |
| `record_journal_key` | `public override` | `key`: 識別鍵 | なし（`Result<void>`）。`ReadOrder::begin()`で`Turn`を取り、`TreeWriter::record_journal_key()`を呼ぶ（`KeyRecorder`の実装） | `TreeWriter::record_journal_key()`の`Error` |
| `unrecorded` | `private` | なし | まだ記録していない変更（`Journal::Unrecorded`。下の「設計上の要点」）。時刻と通し番号を取ってから`oldest_unrecorded()`を呼ぶ。`mutex_`を持たずに呼ぶ | 失敗しない |
| `oldest_unrecorded` | `private` | なし | inode ごとの、最も古い記録していない変更の時刻。`mutex_`を持たずに呼ぶ | 失敗しない |
| `start` | `public` | なし | なし（`void`）。`worker_`を起こす。`main()`が`fuse_daemonize()`の後に呼ぶ | 失敗しない |
| `~Flusher()` | `public` | - | `worker_`に停止を求めて終わるのを待つ。書き出さない（`finish()`を呼んだ後は既に止まっている） | - |
| `reply_when_admitted` | `public` | `reply`: 書き込みの応答の受け口 | なし（`void`）。`FuseAdapter::do_write()`が`write_file()`・`on_written()`の後に呼ぶ。`mutex_`の中で、`throttled_`が空で`is_over_limit()`が偽なら、`mutex_`を放してから`reply->complete()`で成功を返す（呼んだスレッドで応答する）。そうでなければ`throttled_`の末尾に入れ、`flush_throttles`を加算し、`has_news_`を立てて`worker_`を起こす。待たない | 失敗しない |
| `on_written` | `public` | `effect`: `FileSystem::WriteOutcome::effect` | なし（`void`）。`starts_dirty`と`is_half_full()`がどちらも偽で、`SpaceAccount::flush_need()`が`kNone`なら何もせずに返る（ほかの書き込みは契機の判定を変えない。最も古い時刻は書き込みでは変わらない）。そうでなければ`wake()`する | 失敗しない |
| `on_edited` | `public` | `ino`: 編集したファイル | なし（`void`）。`FileEditor`で属性か領域を編集した後と、`NamespaceEditor`で名前空間を操作した後（変えた親ディレクトリ、最後の`release`で除いたファイル）に`FuseAdapter`が呼ぶ。`mutex_`の中で、`edited_since_`に`ino`が無ければ今の時刻を入れる。空だったか、`SpaceAccount::flush_need()`（`mutex_`を取る前に調べる）が`kNone`でなければ、`has_news_`を立てて`worker_`を起こす（後から始まった編集は最も古い時刻を変えないため） | 失敗しない |
| `on_refused` | `public` | なし | なし（`void`）。`FuseAdapter`が`ENOSPC`を返すときに呼ぶ。`SpaceAccount::flush_need()`が`kNone`でなければ`wake()`する | 失敗しない |
| `wake` | `private` | なし | なし（`void`）。`mutex_`の中で`has_news_`を立てて`worker_`を起こす | 失敗しない |
| `reply_to_edit` | `public` | `ino`: 編集したファイル。`reply`: 編集の応答の受け口 | なし（`void`）。`FuseAdapter`が、サイズか領域の編集と`on_edited()`の後に呼ぶ。`mutex_`の中で、`dropped_`にあれば`held_edits_`に積む。無ければ`mutex_`を放してから`reply->complete()`で成功を返す（呼んだスレッドで応答する）。待たない | 失敗しない |
| `close_replies` | `public` | なし | なし（`void`）。`mutex_`の中で`replies_closed_`を立て、書き出しのスレッドが取り出した受け口に応答し終える（`is_replying_`が下りる）まで条件変数で待つ。以後、応答待ちの列からは応答しない。`main()`がセッションループを抜けた後、`fuse_session_unmount()`の前に呼ぶ（「応答待ちの列」） | 失敗しない |
| `has_failed` | `public` | なし | エラー状態が立っているか（`FlushFailures::has_failed()`）。`fsync`・`flush`のハンドラが見る | 失敗しない |
| `refuses_changes` | `public` | なし | 変更する操作を断るか（`FlushFailures::refuses_changes()`）。変更する操作のハンドラが、内容をメモリに載せる前に見る | 失敗しない |
| `ReadyReplies::empty` | `private` | なし | 応答するものが無いか | 失敗しない |
| `finish` | `public` | なし | なし（`Result<void>`）。`is_finishing_`を立てて`worker_`を起こし、終わるのを待つ。`worker_`は全ファイルの dirty を`kUnmount`で書き出してから終わる。`start()`していなければ、呼び出したスレッドで`run()`を行って書き出す。書き出しのスレッドが終わった後に`close_integrity()`を行う（復旧した中身を書けなかったときだけ失敗とする）。`MountLifecycle::shutdown()`が ALLOW の前に呼ぶ。`throttled_`・`held_edits_`の受け口は応答せずに捨てる（「応答待ちの列」の U-1） | 最後の書き出しが失敗した（`finish_error_`。ERROR は`fail()`か`set_aside()`が出している） |
| `work` | `private`（`static`） | `token`: `worker_`の停止トークン。`self`: 書き出すインスタンス | なし（`void`）。`self->run(token)`を呼ぶ。`start()`が`worker_`に渡す | 失敗しない |
| `close_integrity` | `private` | なし | なし（`void`）。`Turn`と`DeviceSession`を取り、`MetadataCommitter::write_recovery()`の後に`close_integrity()`を呼ぶ。`write_recovery()`が失敗したら、ERROR を出し、`finish_error_`に入れて、LVID を閉じない（ジャーナルを残して次のマウントでやり直すため）。`close_integrity()`の失敗は WARNING を出す（`finish()`が使う） | 失敗しない |
| `run` | `private` | `token`: `worker_`の停止トークン | なし（`void`）。始めに、`DeviceSession::max_transfer_blocks()`から`run_ecc_blocks_`を求める。`next_trigger()`が返した契機ごとに、`FlushFailures::begin_round()`を呼び、`flush_rounds_started`を加算し、`mutex_`の中で持ち越したファイルを`take_requests()`で写し、`dropped_`も写して、放してからラウンドの開始時刻を取り、`files_for()`でファイルを選び、`chosen`について`targets_of()`で範囲を決め、`fit_targets()`で空きに入る分だけにし、書き残すファイルを`deferred`に足し、`run_round()`（開始時刻と、入らないファイルがあるかと、データの先送りの`deferred`と、記録の先送りの`left`を渡す）と`settle_space()`を行い、`settle_edits()`し、`oldest_unrecorded()`を`FlushFailures::settle()`に渡し、`deferred`と`left`から`unwritable_`のファイルを除く。ラウンドの後に、`mutex_`の中で`settle_requests()`で持ち越すファイルを決め（契機、選んだファイル、`files_for()`が上限で残した`deferred`の写し（`fit_targets()`・`run_round()`の分を足す前のもの）、成否を渡す）、`settle_dropped()`する（`deferred`と`left`を合わせて渡す）。`note_round()`でラウンドの結果を`stalled_`に反映する。失敗したラウンドでは`settle_dropped()`に空の`deferred`を渡す。保留した応答は次の`next_trigger()`が返す。ジャーナルがあれば、`mutex_`を取る前に`Journal::prune(unrecorded(), 記録が成功したか)`を呼ぶ。`kUnmount`は、書き込みに失敗して書き直す間と、ラウンドが成功して進み、`deferred`か`left`が残る間だけ繰り返してから、応答を返さずに終わる。`std::nullopt`なら終わる | 失敗しない |
| `settle_edits` | `private` | なし | なし（`void`）。編集のロックと`mutex_`を持ち（ロックの順は編集のロック、`mutex_`の順）、`taken_`のノードの`edited_since_`を、進める先と今の値の遅いほうにし、記録していない編集の無いファイルを`edited_since_`から除く。編集のロックを持ったまま変えるのは、放した後に公開された編集の時刻を消さないためである。`taken_`は取り出して空にする。進める先は、記録していない`NamespaceChange`が残るノードでは`oldest_changes()`の時刻（`taken_at_`より後なら`taken_at_`）、ほかは`taken_at_`である（残る編集は、選んだ時刻より後に公開されたため） | 失敗しない |
| `take_requests` | `private` | なし | `mutex_`の中で写した`draining_`。`draining_`は空にしない（ラウンドの後に`settle_requests()`が決め直す） | 失敗しない |
| `settle_requests` | `private` | `trigger`: 契機。`chosen`: このラウンドで選んだファイル。`deferred`: `files_for()`が上限で残したファイル。`succeeded`: ラウンドの成否 | なし（`void`）。失敗したら`draining_`を空にする。ただし、書き直すなら（`FlushFailures::retry()`）残し、`kDirtyLimit`では`chosen`も足す（総量が半分を下回っても、同じファイルを書き直すため）。`kDirtyLimit`と`kFreeAll`は`draining_`を`deferred`に置き換える。ほかの契機は`chosen`を`draining_`から外す。`mutex_`の中で呼ぶ | 失敗しない |
| `settle_dropped` | `private` | `deferred`: 次のラウンドに回したファイル | なし（`void`）。`dropped_`から、`deferred`に無いファイルと、後に回したファイル（`FlushFailures::postponed()`）を外す。後に回したファイルを残すと、期限の前にも先に選び続け、保留した編集にも応答できないためである。`mutex_`の中で呼ぶ | 失敗しない |
| `note_round` | `private` | `trigger`: 契機。`outcome`: `run_round()`の結果。`started`: ラウンドの開始時刻 | なし（`void`）。`kInterval`なら`interval_started_`に`started`を入れる。進んだなら`stalled_`を空にし、成功して進まなかったなら`trigger`を`stalled_`に入れる。失敗したラウンドでは変えない（失敗の後は`FlushFailures`が決める）。`mutex_`の中で呼ぶ | 失敗しない |
| `next_trigger` | `private` | `guard`: `mutex_`を持ったロック。`token`: 同上 | 次に行う契機。次を繰り返す: `has_news_`が立っていれば`stalled_`を空にして（ラウンドの間に来た知らせも状態の変化である）下ろし、`guard`を放して`FlushFailures::expire_postponed()`で期限の過ぎた後回しを除き、`survey_dirty()`で dirty データの時刻と後に回したファイルの量を求め、`SpaceAccount::flush_need()`で空きのための書き出しが要るかを調べ、`guard`を取り直し、除いたものがあれば`stalled_`を空にして（後に回したファイルを書けるようになった）、`take_replies()`で応答してよい受け口を取り出す。取り出したものがあれば、`guard`を放して`answer()`で応答し、取り直して`is_replying_`を下ろし`close_replies()`を起こす（`mutex_`を持ったまま応答せず、ほかのロックを取らないため）。`oldest_of()`で最も古い時刻を決め、`ready_trigger()`が契機を返せば返す。停止を求められていて`is_finishing_`でなければ`std::nullopt`。`dropped_`が空でなければ、空にして応答からやり直す（次のラウンドがすぐには来ないので、保留した編集に応答する）。そうでなければ`next_deadline()`の期限で`wait_for_news()`で待ち、戻ったら`stalled_`を空にする（知らせか期限で状態が変わったため） | 失敗しない |
| `answer` | `-`（匿名名前空間） | `completed`: 成功を返す受け口。`refused`: 断る受け口 | なし（`void`）。`completed`は`complete()`、`refused`は`refuse()`で応答する | 失敗しない |
| `wait_for_news` | `private` | `guard`/`token`: 同上。`deadline`: 期限（`next_deadline()`） | なし（`void`）。`deadline`まで（無ければ期限なしで）、`has_news_`が立つまで条件変数で待つ | 失敗しない |
| `take_replies` | `private` | なし | 応答する受け口（`ReadyReplies`）。`replies_closed_`か`is_finishing_`が立っていれば空（U-1）。取り出したら`is_replying_`を立てる（`next_trigger()`が応答し終えて下ろす）。`throttled_`は`is_over_limit()`が偽の間、先頭から`completed`に取り出す。残りは、`FlushFailures::refuses_waiting()`が真なら、すべて`refused`に取り出す。`held_edits_`は`dropped_`に無いファイルのものを取り出す。`mutex_`の中で呼ぶ | 失敗しない |
| `ready_trigger` | `private` | `oldest`: 最も古い dirty データか記録していない編集の時刻（どちらも無ければ`std::nullopt`）。`space_need`: `SpaceAccount::flush_need()`の結果 | いま行える契機。`is_finishing_`・`FlushFailures`の`retry()`と`may_flush()`・`is_half_full()`・`space_need`・`oldest`・今の時刻・`draining_`の有無・`stalled_`を`TriggerState`に写して`choose_trigger()`を呼ぶ。`mutex_`の中で呼ぶ | 失敗しない |
| `next_deadline` | `private` | `oldest`: 同上。`times`: dirty データの時刻（`survey_dirty()`） | 待つ期限。`FlushFailures`の`may_flush()`・`retry_after()`・`next_postponed()`・`oldest`・`times`に`edited_since_`の時刻を足したもの・`interval_started_`・`stalled_`を`WakeState`に写して`wake_deadline()`を呼ぶ。`mutex_`の中で呼ぶ | 失敗しない |
| `oldest_since` | `private` | なし | `dirty_.dirty_files()`の`since`の最小。dirty が無ければ`std::nullopt`。`mutex_`を持たずに呼ぶ | 失敗しない |
| `survey_dirty` | `private` | なし | `dirty_.dirty_files()`の`since`の列。後に回したファイル（`FlushFailures::postponed()`）の dirty の量を`postponed_bytes_`に入れ、`dirty_limit`を超えるかを`FlushFailures::set_postponed_over_limit()`に渡す。`mutex_`を持たずに呼ぶ | 失敗しない |
| `oldest_edit` | `private` | なし | `edited_since_`の最も古い時刻。無ければ`std::nullopt`。`mutex_`を持って呼ぶ | 失敗しない |
| `oldest_of` | `private` | `times`: dirty データの時刻（`survey_dirty()`） | `times`と`oldest_edit()`のうち最も古い時刻（記録していない編集も経過時間の契機にする）。どちらも無ければ`std::nullopt`。`mutex_`の中で呼ぶ | 失敗しない |
| `files_for` | `private` | `trigger`: 契機。`requested`: `take_requests()`の写し。`dropped`: `dropped_`の写し | 書き出すファイル（`FileChoice`）。編集のロックの中で、記録していない編集を持つ inode 番号と、dirty を持つファイルの`TreeWriter::node_load()`と`pending_changes()`を写し、`dirty_.dirty_files()`・`is_half_full()`・`unwritable_`（`kUnmount`のほかは、後に回したファイルも足す）・今の時刻・`flush_interval`・`files_limit(trigger)`・`write_limits(trigger)`と合わせて`FileChoiceState`にし、`choose_files()`を呼ぶ。`mutex_`を持たずに呼ぶ | 失敗しない |
| `edit_times` | `private` | なし | `mutex_`を取って写した`edited_since_`。`mutex_`を持たずに呼ぶ | 失敗しない |
| `is_over_limit` | `private` | なし | dirty の総量が`dirty_limit`を超えているか。dirty 層に載せた後に見る（「応答待ちの列」） | 失敗しない |
| `is_half_full` | `private` | なし | 書き出しを始める条件（`kDirtyLimit`）。dirty の総量から後に回したファイルの分（`postponed_bytes_`）を引いた量の 2 倍が`dirty_limit`以上か、総量が`dirty_limit`を超えているか。後に回した分だけで、小さいラウンドを繰り返さないためである | 失敗しない |
| `is_edited` | `private` | `ino`: 対象。`layout`: 写したときの配置の版 | 配置の版が変わったか | 失敗しない |
| `targets_of` | `private` | `inos`: `run()`が選んだファイル | 書き出すファイルと範囲。ファイルごとに`dirty_.ranges_of()`で dirty の区間と配置の版を写し、同じロックの中で取ったスナップショットのノードと合わせて`plan_file()`で決める。そのスナップショットにノードが無いファイルは飛ばす。BD-RE で、`FilePlan::moving`が空でないファイルは、区間を写した後に編集のロックを持って`TreeWriter::is_unrecorded()`を見て、記録していない編集があれば`Ranges::covering`、無ければ空の列を`required`に入れる | 失敗しない |
| `fit_targets` | `private` | `targets`: 書き出すファイルと範囲（古い順） | このラウンドで全体を書けないファイル。先頭から順に、`EccDemand`に足した量が`SpaceAccount::round_limit()`を超えないものを`targets`に残す。書けなかった予約に書くファイルは、`moved_plan()`の計画が空きに入れば、それに替える。何も割り当てないファイルは必ず残る。超えるファイルは、`cut_to_fit()`が真ならその一部だけを`targets`に残し、偽なら外す | 失敗しない |
| `moved_plan` | `private` | `plan`: 書き出しの計画 | 予約へ書く範囲のうち、`MetadataCommitter::is_avoided()`が真のものを、新しく割り当てる範囲に替えた計画（`move_reserved()`）。替えるものが無ければ値が無い | 失敗しない |
| `cut_to_fit` | `private static` | `target`: 書き出すファイルと範囲。`ecc_blocks`: 残りの空き | 一部だけを書けるか。`required`があり、`leading_part()`が空でなければ、`target`の計画をそれに置き換えて真 | 失敗しない |
| `settle_space` | `private` | `trigger`: 契機。`outcome`: ラウンドの結果 | なし（`void`）。編集のロックと`SpaceAccount::Change`を持って、記録していない編集を持つファイルを渡して`SpaceAccount::refresh()`を呼ぶ。どのラウンドの後にも呼ぶ（失敗したラウンドも、BD-R では空きを使うため）。成功したラウンドなら、同じロックの中で`note_flush()`に、契機が求めた書き出し（`kFreeEdits`は`kEdits`、`kFreeAll`は`kAll`、ほかは`kNone`）と、記録が空きに戻したブロックがあるかを渡す。`kFreeAll`のラウンドが進み、空かなければ渡さない（書いている間に編集されて捨てたファイルなどを、次のラウンドで続けて書くため。書くものが残らなければ、次のラウンドは進まず、そこで渡す） | 失敗しない |
| `forget_written` | `private` | `written`: 書いた範囲。`started`: ラウンドの開始時刻 | なし（`void`）。範囲ごとに`SpaceAccount::Change`を取り、書いた位置（`placement`）のうち種別 0 の部分を`dirty_.forget()`し、その範囲のために割り当てた ECC ブロックの数から`moved`を引いた数を`take()`し（相乗りした ECC ブロックは 1 度だけ）、`touch()`して放す | 失敗しない |
| `can_precede_content` | `private` | `edits`: 持っている編集のロック。`node`: dirty を持つファイルの今のノード。`dirty`: その区間 | 中身を待たずに記録してよいか。dirty の全体が今のノードの領域に重ならず（`unplaced_in()`）、最後に記録したノードが embedded data を持たない（`TreeWriter::has_embedded_record()`） | 失敗しない |
| `run_round` | `private` | `trigger`: 契機。`targets`: 書き出す範囲。`has_short`: 空きに入らないファイルがあるか。`deferred`: データを次のラウンドに回すファイルの積み先。`left`: 記録を次のラウンドに回すノードの積み先。`started`: ラウンドの開始時刻 | 成功したかと進んだか（`RoundOutcome`。失敗は`fail()`が記録する）。進んだとは、`write_data()`の後に書いた範囲があるか、`drop_edited()`が写したときから配置の版が変わったファイルを捨てたか（1 範囲も書かずに捨てたものも含む。捨てたファイルは次のラウンドで先に書き直す状態に変わるため）、`record()`が成功したことである。`write_data()`の後に、`drop_unreadable()`し、`write_limits()`を求めてから、編集のロックを持って`drop_edited()`（`deferred`を渡す）・`publish_written()`・`select_edits()`（返した`left`を`left`に足す）・`TreeWriter::begin_record()`を行い、放す。記録するものを選んだなら、編集のロックの中で`taken_`に選んだ inode 番号、`taken_at_`に今の時刻を入れ、`Recording::fills_gaps`に`MetadataCommitter::fills_gaps()`、`max_gap_writes`に`gap_writes_limit()`の結果、`spare_ecc_blocks`に`write_limits()`へ渡したのと同じ値、`fresh_blocks`に`begin_record()`の前に求めた`fresh_blocks_of()`の結果を入れ、記録に失敗したら`taken_`を空にする。中身を待たずに記録するものを選び、ジャーナルがあれば、ロックを放した後、記録の前に`Journal::sync()`を呼ぶ。記録するものがあれば`record()`し、成功したら`forget_written()`で書いた範囲を外す。書いたものも捨てたものも記録するものも無く、空きに入らないファイルがあれば、`kNoSpace`で`fail()`する。記録に成功したら`FlushFailures::on_recorded()`を呼ぶ。`publish_written()`が偽なら、`succeeded`を偽にして返す（`flush_rounds`も加算しない）。書いた範囲が残らなければ、`flush_rounds`を加算しない。残れば`count_padding()`で書いた範囲を数え、`flush_rounds`を加算して`log_statistics()`を呼ぶ | `write_data()`の`Error`は`abandon_round()`する。`record()`の失敗では空きに戻さない（公開済みのバージョンが指すため） |
| `abandon_round` | `private` | `trigger`: 契機。`targets`: 書き出す範囲。`written`/`allocated`: 同上。`error`: 理由 | なし（`void`）。データを書く段の失敗を片付ける。`abandon_data()`を呼び、空き不足でなければ、割り当てた run と書いた予約の run を`MetadataCommitter::avoid_data()`に渡し、`discard()`で割り当てを空きに戻し、`targets`のファイルを`fail()`に渡す | 失敗しない |
| `drop_unreadable` | `private` | `trigger`/`written`/`allocated`/`deferred`: 同上 | なし（`void`）。`unreadable_`のファイルごとに、書いた範囲を`drop_file()`し、`deferred`に入れ、`set_aside()`する。終わりに`unreadable_`を空にする | 失敗しない |
| `set_aside` | `private` | `trigger`: 契機。`ino`: ファイル。`error`: 理由 | なし（`void`）。そのファイルだけを書き出せない失敗を扱う。`FlushFailures`の`add_failed()`と`postpone()`を呼び、ERROR を出す。`kUnmount`なら、`unwritable_`と`finish_error_`に入れる | 失敗しない |
| `publish_written` | `private` | `edits`: 持っている編集のロック。`trigger`: 契機（失敗の記録に使う）。`written`: 書いた範囲（捨てた範囲を外す）。`allocated`: 割り当てた run（外した分を除く） | 差し替えを拒んだファイルが無いか（`bool`）。`kUnmount`では、残りを続けて書くために真を返す（失敗は`set_aside()`が`finish_error_`に残す）。今のバージョンの、書いたファイルのノードだけを差し替えた次のバージョンを作り（日時は`dirty_.modified_of()`の書いた時刻を`with_extents()`へ渡す）、`TreeWriter::add_abandoned()`・`add_unused()`（`unused_blocks_of()`で求める）・`add_allocated()`して、記録せずに公開する。同じ`SpaceAccount::Change`を持つ間に、`replace()`・`add_unused()`し、`hold_published()`する。ノードは、エクステントを`replace_extents()`（Physical Partition は`committer_.physical_reference()`）で置き換え、サイズを今のサイズと書いた範囲の末尾の大きいほうに、`blocks`を新しいエクステントから求め直したもの。置き換えた後のエクステントの数が`max_extents`を超えるファイルは差し替えず、`drop_file()`し、`kNoSpace`で`set_aside()`する（dirty のまま残り、後に回す）。上限を超える File Entry を記録すると、読み出し側がその範囲を`EIO`にするためである | 失敗しない |
| `hold_published` | `private` | `change`: `replace()`と同じ`SpaceAccount::Change`。`before`: 公開する前のスナップショット。`changed`: 差し替えるファイル。`written`: 書いた範囲 | なし（`void`）。書いたファイルを`before`のノードで数えるよう`hold_node()`し、新しく割り当てて書いた範囲ごとに`take_moved()`の結果を`moved`に入れる | 失敗しない |
| `drop_edited` | `private` | `targets`: 書き出す範囲。`written`/`allocated`/`deferred`: 同上 | なし（`void`）。写したときから配置の版が変わったファイル（縮小で読めず、1 つも書かなかったファイルを含む）を`drop_file()`し、`deferred`と`dropped_`に入れる | 失敗しない |
| `drop_file` | `private` | `ino`: 捨てるファイル。`written`/`allocated`: 同上 | なし（`void`）。そのファイルの範囲を`written`から外し、`release_dropped()`する。予約へ書いた範囲は空きに戻さない | 失敗しない |
| `select_edits` | `private` | `edits`: 同上。`trigger`: 契機。`written`: 残った範囲。`has_short`: 空きに入らないファイルがあるか。`limits`: `write_limits()`の結果 | 記録するノードと`NamespaceChange`と、記録を次のラウンドに回すノード（`Selection::choice`）と、中身を待たずに記録するものを選んだか。`written`のファイル、`TreeWriter::pending_changes()`、記録していない編集を持つ inode 番号、`edit_times()`、記録していない編集を持つノードと`NamespaceChange`の`members`のうち今のバージョンにあるもの（`present`）と dirty を持つもの（`dirty_.ranges_of()`で調べた`dirty`。書いたファイルと、`has_short`なら`can_precede_content()`が真のものを除く）、それらのノードと`written`のファイルの`TreeWriter::node_load()`（`loads`）、`files_limit(trigger)`・`limits`を`EditChoiceState`にし、`choose_edits()`を呼ぶ。編集のロックを持って呼ぶ | 失敗しない |
| `files_limit` | `private` | `trigger`: 契機 | そのラウンドで書くファイルと、記録する書いていないノードの、それぞれの数の上限。`kUnmount`のときと、`SpaceAccount::is_tight()`なら`std::uint32_t`の最大値、ほかは`config.max_files_per_round` | 失敗しない |
| `spare_ecc_blocks` | `private` | なし | 空きを残したまま Metadata File を伸ばすのに使ってよい ECC ブロックの数。`SpaceAccount::free_blocks()`を ECC ブロックの数にし、`kSpareEccBlocks`を引いた数（負なら 0） | 失敗しない |
| `fresh_blocks_of` | `private` | `edits`: 編集のロック。`trigger`: 契機。`writes`: 選んだ変更の数 | 全体が空いた ECC ブロックに置くブロックの数の見込み。`writes.fresh_blocks`。`kUnmount`では選ぶときに数えないので、記録していない編集を持つノードごとに、`NodeLoad::pieces`の和と、`changed_list_blocks()`（`rewrites_lists`は`MetadataCommitter::rewrites_whole_lists()`）で求めたディレクトリの内容のブロックの数を足したもの | 失敗しない |
| `kSpareEccBlocks` | `-`（匿名名前空間） | - | 伸ばした後も残す、使える空き（4,096。256 MiB） | - |
| `write_limits` | `private` | `trigger`: 契機。`spare_ecc_blocks`: `spare_ecc_blocks()`の結果 | 1 回の記録の上限と、数えるのに使う空き（`WriteLimits`）。`kUnmount`は上限なし。ほかは、上限が`config.max_writes`、`space`が`MetadataCommitter::placement_space()`、`counts_new`が BD-RE なら真、`rewrites_lists`が`rewrites_whole_lists()`である | 失敗しない（確保の失敗を除く） |
| `gap_writes_limit` | `private` | `trigger`: 契機。`writes`: 選んだものの`WRITE(12)`の数（`EditChoice::writes`） | その記録で、半分以上空いた ECC ブロックへの書き込みに使ってよい`WRITE(12)`の数。`kUnmount`なら`config.max_writes`、ほかは`config.max_writes`から`rewrites`と`fresh_ranges`を引いた残り（負なら 0） | 失敗しない |
| `record` | `private` | `trigger`: 契機（失敗の記録に使う）。`recording`: 記録の内容。`failed`: 失敗したときに記録できなかったとするファイル。`outcome`: 空きに戻したブロックの入れ先 | 成功したか（`bool`）。`Turn`を取って`TreeWriter::record()`（`Turn`は`record()`が待つ）を呼び、編集のロックを持って、その結果（失敗なら`nullptr`）を`TreeWriter::end_record()`に渡す | `TreeWriter::record()`の`Error`。`failed`を`fail()`に渡して`false`。種類は、空き不足なら`kNoSpace`、`MetadataCommitter::failed_to_load()`が真なら`kUnreadableMetadata`、ほかは`kWrite` |
| `selected_inos` | `-`（匿名名前空間） | `choice`: 選んだもの。`changes`: 記録していない`NamespaceChange` | 選んだノードと、選んだ`NamespaceChange`の`edits`のディレクトリ・`members`・`removed`。記録に失敗したら、これらを記録できなかったとする | 失敗しない（確保の失敗を除く） |
| `write_data` | `private` | `targets`: 書き出す範囲。`written`: 書いた範囲の積み先。`allocated`: 割り当てた run の積み先 | なし（`Result<void>`）。範囲を`bundles_of()`で束に分け（束の ECC ブロックの数は、最初に`DeviceSession`を取って読んだ`max_transfer_blocks()`から決め、1 以上。`Turn`を待つ前に放す）、`write_bundles()`で束を書く。束を書き終えたら`write_tails()`で相乗りさせる端数を書き、端数を書き終えたら`synchronize_data(written)`する | `MetadataCommitter::allocate_data()`・`write_data()`・`synchronize_data()`の`Error` |
| `write_bundles` | `private` | `bundles`: 束の列。`written`/`allocated`: 同上 | なし（`Result<void>`）。束ごとに「設計上の要点」のデータを書くコマンド列を行う（`write_range()`）。コマンド列ごとに`Turn`を取り、`Turn`を待ち終えた時刻から`hold_limit`に達したら、次の束の前で`Turn`を終えて取り直す。`unreadable_`のファイルの束は飛ばす（公開する前に捨てるため） | `write_range()`の`Error` |
| `synchronize_data` | `private` | `written`: 書いた範囲 | なし（`Result<void>`）。`Turn`を取って待ち、`DeviceSession`（"flush-sync"）を取って`MetadataCommitter::synchronize_data()`を呼ぶ。偽なら WARNING を出し、`Turn`と`DeviceSession`を放して`rewrite_data()`を呼ぶ | `rewrite_data()`の`Error` |
| `rewrite_data` | `private` | `written`: 書いた範囲 | なし（`Result<void>`）。`rewrite_units_of()`の単位ごとに、`image_of()`の内容を`MetadataCommitter::rewrite_data()`で書く。`Turn`と`hold_limit`の扱いは`write_bundles()`の束と同じ | `rewrite_data()`の`Error` |
| `rewrite_units_of` | `private static` | `written`: 同上 | 書いた run の先頭のブロックから、ECC ブロックの数と、その run に内容がある範囲を引く表。`runs`・`reserved`・`packed_run`の run を集める。相乗りした ECC ブロックは 1 つにまとめる | 失敗しない |
| `image_of` | `private static` | `first_block`: run の先頭のブロック。`unit`: 表の値 | run に書く内容。範囲の`placement`のうち run に入るものを写し、残りはゼロ | 失敗しない |
| `abandon_data` | `private` | なし | なし（`void`）。`Turn`と`DeviceSession`を取り、`MetadataCommitter::abandon_data()`を呼ぶ | 失敗しない |
| `write_range` | `private` | `bundle`: 束 1 つ（ファイル・配置の版・範囲）。`turn`: このコマンド列の`Turn`。`written`: 書いた範囲の積み先。`allocated`: 割り当てた run の積み先 | なし（`Result<void>`）。`compose()`で内容を作り、予約の部分なら予約の run へ、そうでなければ`allocate_data()`で割り当てた run へ書く。書く ECC ブロックを`BlockCache::forget()`で捨て、`DeviceSession`を取って`MetadataCommitter::write_data()`で書く。書いた位置を`place_range()`で求めて、書いた範囲を`written`に、割り当てた run を`allocated`に積む（予約の run は`allocated`に入れない） | `allocate_data()`・`write_data()`の`Error`。`compose()`の失敗は失敗にせず、書かずに終わる。写した後に編集されたファイル（`is_edited()`）でなければ`unreadable_`に入れる |
| `compose` | `private` | `ino`/`range`: 書き出す範囲。`turn`: このコマンド列の`Turn` | 範囲の今の内容（`FileSystem::read_file()`。dirty 層とディスクの合成）を、ECC ブロックの倍数へゼロで埋めたもの | `read_file()`の`Error`。埋めた長さが範囲に足りない（途中の区間で読み出しが失敗した。`kDeviceIo`）。足りないまま書くと、読めなかった部分をゼロで上書きするため |
| `discard` | `private` | `runs`: 割り当てた run | なし（`void`）。`MetadataCommitter::discard_data()`に渡す（BD-RE は空きに戻し、BD-R は空きに戻さず、次の割り当ての前に NWA を読み直す） | 失敗しない |
| `unused_blocks_of` | `private`（`static`） | `allocated`: 割り当てた run（差し替えを拒んだファイルの分を除く）。`written`: 残した範囲 | `allocated`の各 run のブロックから、`written`の`placement`（移した予約を含む）が占めるブロック（`first_block`から長さを論理ブロック単位に切り上げた数）を引いた範囲 | 失敗しない |
| `release_dropped` | `private` | `dropped`: 捨てるファイルの範囲。`kept`: 残す範囲。`allocated`: 割り当てた run | なし（`void`）。`dropped`の`runs`と、相乗りした ECC ブロックのうち`kept`に同じ`packed_run`が無いものを`discard()`に渡し（同じ ECC ブロックは 1 度だけ）、`allocated`から外す | 失敗しない |
| `write_tails` | `private` | `targets`: 書き出す範囲。`written`/`allocated`: 同上 | なし（`Result<void>`）。`FlushTarget::plan`の端数を集めて長さを`pack_tails()`に渡し、置き場所の ECC ブロックごとに`write_packed()`を行う。`Turn`と`hold_limit`の扱いは`write_bundles()`の束と同じ | `write_packed()`の`Error` |
| `write_packed` | `private` | `tails`: 相乗りさせる端数（ファイル・配置の版・範囲）。`slots`: `pack_tails()`の結果。`ecc_block`: 書く ECC ブロック。`turn`: このコマンド列の`Turn`。`written`/`allocated`: 同上 | なし（`Result<void>`）。`compose_tails()`で内容を作り、ECC ブロックを 1 つ割り当て、`forget_cached()`し、`MetadataCommitter::write_data()`で書く。その ECC ブロックの端数ごとに、置き場所の論理ブロックから始まる`WrittenRange`（`packed_run`に ECC ブロックの先頭）を積む | `allocate_data()`・`write_data()`の`Error` |
| `allocate` | `private` | `ecc_blocks`: 要る ECC ブロックの数 | BD-RE は、編集のロックを持って呼んだ`MetadataCommitter::allocate_data()`の結果。予約の割り当てと重ねないため。追記型（BD-R）は、編集のロックを取らず、`DeviceSession`（"flush-allocate"）の中で`allocate_data(session, …)`を呼んだ結果（予約が場所を取らないので重ならない。`TrackSpace`を変えるのは書き出しのスレッドだけで、`RESERVE TRACK`を編集のロックの中で待たないため）。`forget_cached()`は`DeviceSession`を閉じた後に呼ぶ | `allocate_data()`の`Error` |
| `forget_cached` | `private` | `run`: 割り当てた run | なし（`void`）。その ECC ブロックを`BlockCache::forget()`で捨てる | 失敗しない |
| `compose_tails` | `private` | `tails`/`slots`/`ecc_block`/`turn`: `write_packed()`と同じ | その ECC ブロックに置く端数の今の内容（`compose()`）を、置き場所の論理ブロックから並べ、残りをゼロで埋めた 64 KiB。読めない端数はゼロのままにする（公開する前に捨てる）。写した後に編集されたファイル（`is_edited()`）でなければ`unreadable_`に入れる | 失敗しない |
| `fail` | `private` | `trigger`: 契機。`error`: 理由。`kind`: 失敗の種類。`inos`: 記録できなかったファイル | なし（`void`）。ラウンド全体の失敗を扱う。`inos`を`FlushFailures::add_failed()`に渡し、`MetadataCommitter::has_stopped()`が真なら`give_up()`、そうでなければ`kind`ごとに`on_write_failure()`・`on_no_space()`・`on_unreadable_metadata()`を呼び、ERROR（`error`の種類と、次にどうするか）を出す。`kUnmount`で、書き直さないなら`finish_error_`に残す | 失敗しない |
| `log_failure` | `private` | `error`: 理由。`what`: 次にどうするか | なし（`void`）。ERROR を 1 行出す | 失敗しない |
| `count_padding` | `private` | `trigger`: 契機。`written`: 書いた範囲 | なし（`void`）。書いた範囲の長さの和を実データ、書いた ECC ブロックの大きさとの差をパディングとして（相乗りした ECC ブロックは、端数の長さの和を実データ、残りをパディングとする）、`flushed_ecc_blocks`・`flushed_data_bytes`・契機の`padding_*`に加算する。実データが`Config::warning_interval_bytes`（既定 100 MiB）増えるごとに、パディング浪費率（浪費バイト数 ÷ 実データバイト数）が 25% を超えていれば WARNING（現在値・閾値・契機別の内訳）を出す | 失敗しない |
| `log_statistics` | `private` | なし | なし（`void`）。DEBUG の水準が有効なら、dirty の総量・書き出し回数・始めたラウンドの数・ライトバックスロットリングの回数・最も古い dirty データの滞留時間・パディングと契機別の内訳・書き出した ECC ブロック数・実データバイト数・1 ファイルあたりの平均エクステント数・断片化により再利用できない空き（`FreeSpaceMap::free_blocks()`から空きの ECC ブロックのブロック数を引いた値。追記型は`physical`が空きのビットを持たないので 0）・Metadata Partition の隙間の割合（`FreeSpaceMap::gap_usage()`から求めた百分率。使っている ECC ブロックが無ければ 0）・隙間に入れて書いた ECC ブロックの数（`MetadataCommitter::filled_ecc_blocks()`）を出す。ラウンドの後に呼ぶ | 失敗しない |
| `oldest_changes` | `-`（匿名名前空間） | `changes`: 記録していない`NamespaceChange` | ノードごとの、そのノードを`edits`のディレクトリか`members`に持つ`NamespaceChange`の`made`のうち最も古いもの | 失敗しない（確保の失敗を除く） |
| `touched_inos` | `-`（匿名名前空間） | `state`: 記録するものを選ぶ状態（`written`・`changes`・`unrecorded`を入れたもの） | 選ぶかを調べるノード。`unrecorded`、`changes`の`members`と`edits`のディレクトリ、`written`の集合 | 失敗しない |
| `kPaddingWarningPercent` | `-`（匿名名前空間） | - | パディング浪費率の閾値（25%） | - |
| `gap_percent` | `-`（匿名名前空間） | `usage`: `FreeSpaceMap::gap_usage()`の結果 | 隙間の割合（百分率、切り捨て）。使っている ECC ブロックが無ければ 0 | 失敗しない |
| `kMinFilesPerRound` | `-`（匿名名前空間） | - | `max_files_per_round`の下限（4）。名前空間の操作 1 つが書く File Entry の最大の数（「NamespaceEditor」の`rename`）で、`NamespaceChange`を分けずに、必ず 1 つの`NamespaceChange`を記録できるようにする | - |
| `padding_counter` | `-`（匿名名前空間） | `statistics`: 統計。`trigger`: 契機 | その契機の`padding_*`のカウンタ | 失敗しない |
| `total_padding` | `-`（匿名名前空間） | `view`: 統計の写し | 契機別のパディングの和 | 失敗しない |
| `padding_breakdown` | `-`（匿名名前空間） | `view`: 同上 | 契機別のパディングを並べた文字列（WARNING と DEBUG の行に入れる） | 失敗しない |
| `need_of` | `-`（匿名名前空間） | `trigger`: 契機 | 契機が空きのために行う書き出し（`SpaceNeed`）。`kFreeEdits`は`kEdits`、`kFreeAll`は`kAll`、ほかは`kNone` | 失敗しない |
| `average_extents` | `-`（匿名名前空間） | `snapshot`: 今のバージョン | 通常のファイル 1 つあたりのエクステントの数（小数 1 桁の文字列） | 失敗しない |
| `bundles_of` | `-`（匿名名前空間） | `planned`: 書き出す範囲。`bundle_ecc_blocks`: 束の ECC ブロックの数 | 範囲を、先頭から`bundle_ecc_blocks`個の ECC ブロックごとに分けた範囲の列（最後の束だけが端数を持ちうる）。予約の部分は、位置も分けた分だけ進める。`kept`は、束に載る部分だけを写す | 失敗しない |
| `add_time` | `-`（匿名名前空間） | `left`: inode ごとの時刻。`ino`/`since`: 足す inode と時刻 | なし（`void`）。すでにあれば古いほうを残す | 失敗しない（確保の失敗を除く） |
| `ecc_blocks_of` | `-`（匿名名前空間） | `bytes`: バイト数 | ECC ブロックの数（切り上げ） | 失敗しない |
| `with_extents` | `-`（匿名名前空間） | `node`: 今のノード。`extents`/`size`: 書いた後のエクステントの列とサイズ。`modified`: 書いた時刻 | エクステントの列とサイズと`blocks`（`st_blocks_of()`）を差し替え、`modified`が値を持てば、アクセス・更新・属性変更日時を`modified`にして 3 つの`*_invalid`を偽にしたノード（拡張属性・ICB の位置などは今のまま） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `Config::dirty_limit` / `flush_interval` | `public` | `-o dirty_limit`・`-o flush_interval`の値 |
| `Config::hold_limit` | `public` | データを書くコマンド列 1 つがデバイス I/O ロックを持つ時間の上限（PRD F-25）。マウントオプションにしない。既定値は 10 秒で、記録の途中の遅れ（OPC・記録後のベリファイ・交替のシーク・ドライブのバッファの記録）では達しない長さにする。ディスクを入れて最初の記録の OPC は 1 つのコマンドの中で待つので 10 秒を超えるが、次の束の前で 1 回譲るだけである。上限で区切るたびに、読み出しとその後の書き込みの再開で 1 秒余り止まるため、短くすると記録が遅くなる |
| `Config::max_extents` | `public` | 1 ファイルのエクステント数の上限（既定は`kMaxExtentsPerFile`）。この 50% 以上のエクステントを持つファイルの端数は相乗りさせない。書き出した後にこれを超えるファイルは書き出さない |
| `Config::max_files_per_round` | `public` | `kUnmount`のほかの契機で、1 ラウンドで書き出すファイルの数と、記録する書いていないファイル（ディレクトリを含む）の数の、それぞれの上限。1 回の記録で書き直す File Entry は、合わせてこの 2 倍までになる。変更を選ぶ間に編集を待たせる時間と、記録に使う RAM を抑える。BD-R では、1 回に置く新しい File Entry の量（1 個 1 ブロック）も抑える。小さくすると、多くのファイルを作ったときに記録の回数が増える。記録は 1 回ごとに確定を待つので、合わせた時間が延びる。4 未満を渡しても 4 にする（`kMinFilesPerRound`） |
| `Config::max_writes` | `public` | `kUnmount`のほかの契機で、1 回の記録でメタデータを書く`WRITE(12)`の数の上限（「1 回の記録の上限」） |
| `Config::packs_tails` | `public` | 端数を相乗りさせるか |
| `Config::warning_interval_bytes` | `public` | パディング浪費率を判定する実データの間隔。マウントオプションにしない（テストが小さくするため） |
| `FlushTarget::ino` / `layout` / `plan` / `required` | `private` | 書き出すファイル、写したときの配置の版、`plan_file()`の結果（範囲と、相乗りさせる端数）、分けて書くときも必ず書く 64 KiB の区切り（値が無ければ分けない） |
| `Bundle::ino` / `layout` / `planned` | `private` | 束のファイル・配置の版・範囲 |
| `Tail::ino` / `layout` / `range` | `private` | 端数のファイル・配置の版・範囲 |
| `RoundOutcome::succeeded` / `progressed` / `committed` / `released` | `private` | ラウンドが成功したか、進んだか（データを書いたか、写したときから配置の版が変わったファイルを捨てたか、記録したか）、記録が成功したか、記録が空きに戻したブロック |
| `Selection::choice` / `precedes_content` | `private` | 記録するもの、中身を待たずに記録するものを選んだか |
| `WrittenRange::ino` / `layout` / `offset` / `content` / `placement` / `runs` / `reserved` / `packed_run` / `moved` | `private` | 書いた範囲のファイル・写したときの配置の版・先頭、dirty 層と比べる内容、書いた位置、この範囲だけのために割り当てた run、書いた予約の run、相乗りした端数なら共有する ECC ブロックの先頭のブロック、`runs`のうち公開のときに使える空きから引いた数 |
| `RewriteUnit::ecc_blocks` / `ranges` | `private` | 書き直す run の ECC ブロックの数と、その run に内容がある範囲 |
| `fs_` / `dirty_` / `source_` / `cache_` / `order_` / `lock_` / `writer_` / `committer_` | `private` | 書き出しに使う部品。`lock_`はデータを書くコマンド列の`DeviceSession`を取る |
| `statistics_` / `logger_` / `config_` | `private` | 統計・ログの出し先・設定 |
| `HeldEdit::ino` / `reply` | `private` | 応答を保留した編集のファイルと受け口 |
| `mutex_` / `changed_` | `private` | 要求の状態を守るロックと、`worker_`・`close_replies()`を起こす条件変数。`mutex_`を持ったまま`Turn`を待たず、応答せず、ほかのロックを取らない |
| `draining_` / `is_finishing_` / `has_news_` | `private` | 次の契機を決める状態 |
| `replies_closed_` / `is_replying_` | `private` | `close_replies()`の後か、書き出しのスレッドが受け口に応答している間か |
| `stalled_` | `private` | 成功したのに何も書かず何も記録しなかったラウンドの契機（`note_round()`が入れる）。`choose_trigger()`はこの契機を選ばない。進んだラウンドの後、`has_news_`が立っていたとき、後回しの期限が過ぎたとき、`wait_for_news()`から戻ったときに空にする。書き出しのスレッドだけが`mutex_`の中で読み書きする |
| `throttled_` | `private` | 応答待ちの列。総量が`dirty_limit`を超えたときに応答を保留した`write(2)`の受け口を、受けた順に持つ |
| `edited_since_` | `private` | ファイルごとの、記録していない編集が始まった時刻。`on_edited()`が入れ、`settle_edits()`が進めるか消す。残った`NamespaceChange`があるノードは、その最も古い時刻までしか進めない。経過時間の契機の最も古い時刻に含める |
| `taken_` / `taken_at_` | `private` | このラウンドで記録に選んだ inode 番号（記録に失敗したら空）と、それを選んだ時刻。書き出しのスレッドだけが触る |
| `unwritable_` | `private` | アンマウントで書き出せないと分かったファイル（中身を読めない、差し替えを拒んだ）。続くラウンドで選ばない。書き出しのスレッドだけが触る |
| `space_` | `private` | 使える空き（「SpaceAccount」） |
| `interval_started_` | `private` | 最後の`kInterval`のラウンドの開始時刻。眠る期限を決めるのに使う（`wake_deadline()`） |
| `run_ecc_blocks_` | `private` | 1 回の書き込みになる ECC ブロックの数。`run()`の始めに`max_transfer_blocks()`から求める。書き出しのスレッドだけが触る |
| `dropped_` / `held_edits_` | `private` | 編集で書いた範囲を捨て、まだ書き直していないファイルと、そのファイルへの応答を保留した編集 |
| `failures_` | `private` | 失敗の後にどうするか（「FlushFailures」）。変えるのは書き出しのスレッドだけで、ほかのスレッドは`has_failed()`と`refuses_changes()`だけを読む |
| `unreadable_` | `private` | このラウンドで、書く中身を読めなかったファイルと理由。`drop_unreadable()`が空にする。書き出しのスレッドだけが触る |
| `postponed_bytes_` | `private` | 後に回したファイルの dirty の量。`survey_dirty()`が入れる。`on_written()`を呼ぶスレッドも`is_half_full()`で読むので`std::atomic` |
| `ReadyReplies::completed` / `refused` | `private` | 成功を返す受け口と、断る受け口 |
| `finish_error_` | `private` | アンマウントでの書き出しの失敗 |
| `data_since_warning_` | `private` | パディング浪費率を判定してから書いた実データのバイト数 |
| `worker_` | `private` | 書き出しのスレッド。`start()`が起こし、`finish()`かデストラクタが止める |
| `journal_` | `private` | ジャーナル。無ければ古い部分を消さない |

**依存関係**: `FileSystem` / `DirtyLayer` / `SnapshotSource` / `Snapshot` / `MetadataTree` / `Node` / `BlockCache`（`forget()`） / `ReadOrder` / `DeviceIoLock` / `TreeWriter` /
`MetadataCommitter`（functional-design-udf-tree.md） / `SpaceAccount` / `Statistics` / `Logger` / 「FlushPlan」の関数 / `extent_edit`（`unplaced_in`） / 「FlushSelection」の関数 / `WriteLimits`・`CommitWrites`・`changed_list_blocks()`（「CommitLoad」） / `Journal`・`KeyRecorder` / `FlushFailures`

**設計上の要点**:
- **ラウンドの後に、`DeviceSession`を放してから`Journal::prune(unrecorded(), 記録が成功したか)`を呼ぶ**（`set_journal()`）。`unrecorded()`は、今の時刻と`Journal::position()`をこの順に取ってから、inode ごとに、`dirty_.dirty_files()`の`since`、`TreeWriter::edit_times()`、記録していない`NamespaceChange`の`made`（`members`・`removed`・`edits`のディレクトリの分）のうち最も古い時刻を集める（`add_time()`）。先に時刻と通し番号を取るのは、集めている間とその後に来た変更を、記録済みとしないためである（functional-design-journal.md「記録した印」）
- **ラウンドの手順**: 1 つの契機につき次を行う。

  ```mermaid
  sequenceDiagram
    participant W as 書き出しのスレッド
    participant O as ReadOrder
    participant FS as FileSystem
    participant C as BlockCache
    participant M as MetadataCommitter
    participant T as TreeWriter
    participant D as DirtyLayer

    W->>T: hold_edits() → unrecorded_inos()・node_load()・pending_changes() → 放す
    W->>D: ranges_of()（書く区間の位置と配置の版を写す）
    W->>W: fit_targets()（空きに入る分だけにする）
    loop データを書くコマンド列（hold_limit で区切る）
      W->>O: begin() → Turn を待つ（ロックを持たない）
      loop ECC ブロックの束ごと（hold_limit に達するまで）
        W->>FS: read_file(ino, off, buf, turn)（dirty 層とディスクの合成）
        W->>M: allocate_data(n)（予約へ書く束は割り当てない。BD-RE は I/O なし。BD-R は編集のロックを持たず DeviceSession の中で呼び、追記の前の NWA の問い合わせと、トラックの分割と読み直しのときにコマンドを出す）
        W->>C: forget(書く ECC ブロック)
        W->>M: write_data(session, 書く位置, 内容)（WRITE(12)）
      end
      W->>O: Turn を終える（後に並んだ読み出しが入る）
    end
    W->>O: begin() → Turn を待つ
    W->>M: synchronize_data(session)（SYNCHRONIZE CACHE）
    W->>O: Turn を終える
    opt 書いたデータのどれかが失われた
      loop 書き直すコマンド列（hold_limit で区切る）
        W->>O: begin() → Turn を待つ
        loop 書いた範囲の run ごと（ブロックの昇順。hold_limit に達するまで）
          W->>M: rewrite_data(session, run, 内容)（WRITE(12) と SYNCHRONIZE CACHE）
        end
        W->>O: Turn を終える
      end
    end
    W->>T: hold_edits()
    W->>D: layout_of()（写したときから変わったファイルの範囲を捨てる）
    W->>T: add_abandoned() → 公開 → begin_record(select_edits())
    W->>T: 編集のロックを放す
    W->>W: 中身を待たずに記録するものがあれば Journal::sync()
    W->>O: begin() → Turn を待つ
    W->>T: record(recording, turn)（File Entry を同じ位置で書き直し、作る File Entry を書く）
    W->>O: Turn を終える
    W->>T: hold_edits() → end_record(recording, outcome) → 放す
    W->>D: forget(ino, off, 記録済みにした内容, ラウンドの開始時刻, 配置の版)（同じ内容の部分だけ外す）
    W->>W: settle_space()（settle_recorded() し、実際の空きを読み直し、空いたかを伝える）
  ```

- **データを書く手順は、メタデータを記録する前であれば、複数のコマンド列に分けてよい**。記録する前のディスクは前の世代のままで、書いた ECC ブロックはどの世代からも、その内容を読むものとして指されないので、
  読み手は古い内容と dirty 層を一貫して見る。メタデータの記録は 1 つのコマンド列（`TreeWriter::record()` 1 回）の中で行う（PRD F-25「分割の単位は F-27 の CoW 書き込み順序を壊さない位置とする」）。
  1 ラウンドで書いたファイルはまとめて 1 回で切り替える。メタデータの記録の回数を契機の回数までに抑えるためである。
  記録の時間は`WRITE(12)`の数と続けて書く量で、変更を選ぶ間に編集を待たせる時間と記録に使う RAM はファイルの数で増えるので、1 ラウンドで書くファイルの数と、記録する書いていないファイルの数を、それぞれ`files_limit()`までに、`WRITE(12)`の数を`max_writes`までにする（`files_for()`・`select_edits()`。「1 回の記録の上限」）。`kUnmount`では数で区切らない。待たされる読み出しが無く、メタデータの記録をまとめて容量の消費を抑えるためである（PRD F-25「充填の効果に関する受け入れ条件」）。空きが`reserve`より少ない間も、ファイルの数では区切らない（「1 回の記録の上限」）。超える分は、契機の条件が残る間は次のラウンドで書く。編集の時刻はファイルごとに持ち、記録したファイルの分だけを進める（`edited_since_`）。1 つのディレクトリへの変更が 1 回の記録に入りきらなければ、残った変更のうち最も古いものの時刻までしか進めない（`settle_edits()`）。選んだ時刻まで進めると、残りが間隔ごとに 1 回ずつしか記録されず、残っただけで進めないと、記録の途中で来た新しい変更のために間隔を待たずに記録を繰り返すためである。間隔を過ぎた編集が残れば経過時間の契機も残る（上限で残したものと、書いた範囲を捨てたファイルのもの）。残ったのが間隔を過ぎていない編集だけなら、編集による経過時間の契機は、その間隔がたつまで来ない。新しい編集のために先送りされ続けないように、書いていないファイルは編集の古い順に記録する。名前空間の変更は`NamespaceChange`ごとに、同じノードに関わるものは積んだ順を保って、1 つの`NamespaceChange`の途中で分けずに記録する（`select_edits()`。`NamespaceChange`の`members`は最大 4 なので、上限を 4 以上にすれば先頭の`NamespaceChange`は必ず入る）。`kInterval`は条件が残り、`kDirtyLimit`と`kFreeAll`は書けなかったファイルを持ち越す（`draining_`）。
- **書くファイルと記録するファイルを選ぶ原則**: 先に要求があったファイルほど先に書き、記録する。順番はファイルごとで、同じファイルへの要求はまとめて記録する。
  応答を待っている要求（書いた範囲を捨てたファイルの書き直し）と、書き込みの効率のためのもの（書いたデータの場所を同じラウンドで記録すること）は先にしてよい。
  書いたファイルと書いていないファイルは別の列にし、それぞれを古い順に、どのラウンドでも両方を進める。1 つの列にすると、たまった編集の後に書き込みと保留した応答が並び、待たされるためである。
  `NamespaceChange`は、積んだ時刻で書いていないものの列に混ぜる。作ったファイルを書いたラウンドでは、そのファイルは書いたファイルとして選び、作成の`NamespaceChange`が枠に入らなければ File Entry だけを記録する（どの File Identifier Descriptor も指さない。後のラウンドで`NamespaceChange`を選ぶと親から指される）
- **書き出しのスレッドが守る条件**: どの規則も、次の 3 つを守る。
  1. どの要求（ライトバックスロットリングで待つ`write(2)`、書き出しと重なった編集）も、新しい編集と書き込みの失敗が続かなければ、有限のラウンドで応答する
  2. dirty と記録していない編集は、新しい編集と書き込みの失敗が続かなければ、有限のラウンドで記録される
  3. 新しい編集・要求・失敗が無ければ、ラウンドを繰り返さない（書き出しのスレッドは待つ）

  先送りする条件を足す・変えるときは、その状態を次にどの契機が解くかを契機ごとに確かめ、下の表に載せる。解く契機が無いと、その状態の dirty や編集が記録されないまま残る。

  | 先送りの条件 | `kInterval` | `kDirtyLimit` | `kFreeEdits` | `kFreeAll` | `kUnmount` |
  |---|---|---|---|---|---|
  | 書くファイルが`files_limit()`を超えた（`choose_files()`） | 間隔を過ぎた時刻が残り、次のラウンドで書く | `draining_`に入れ、総量が半分を下回っても次のラウンドで書く | 書いた範囲を捨てたファイルだけを書くので、残りは`dropped_`に残り、次のラウンドで先に書く | `kDirtyLimit`と同じ | 次のラウンドで書く |
  | `WRITE(12)`の数の上限を超えた（`choose_files()`） | 同上 | 同上 | 同上 | 同上 | -（区切らない） |
  | 写したときから配置の版が変わった（`drop_edited()`） | 次のラウンドで先に書く（`dropped_`）。書き直すまで編集の応答を保留する | 同左 | 同左 | 同左 | 同左 |
  | 記録するノードが`files_limit()`か`WRITE(12)`の数の上限を超えた（`pick_single()`・`pick_change()`） | 時刻が残り、次のラウンドで記録する | `kInterval`が記録する | `SpaceAccount::flush_need()`が続けて求める間は次のラウンドで記録し、求めなければ`kInterval`が記録する | 同左 | 次のラウンドで記録する（`WRITE(12)`の数では区切らない） |
  | 単独のノードが dirty を持ち、このラウンドで書いていない（`pick_single()`） | 記録していない編集を持つので書く | `kInterval`が記録する | 空きが戻らなければ`kFreeAll`が書く。戻れば`kInterval`が書く | `kInterval`が記録する | すべて書く |
  | `NamespaceChange`の`members`のうち記録していないノードが dirty を持ち、このラウンドで書いていない（`pick_change()`） | `members`のうち記録していないノードを書く | `kInterval`が記録する | 同上 | `kInterval`が記録する | すべて書く |
  | 先に積まれて選ばなかった`NamespaceChange`と同じノードに関わる（`pick_or_leave()`） | 「記録するノードが上限を超えた」行と「`NamespaceChange`の`members`のうち記録していないノードが dirty を持ち」行と同じ | 同左 | 同左 | 同左 | 同左 |
  | 全体が空きに入らない（`fit_targets()`。一部だけを書いたものを含む） | dirty の時刻が残り、次のラウンドで数え直す。このラウンドは削除などの記録を先に進める | dirty の総量が半分以上なら次のラウンドで数え直す。下回っていれば`kInterval`が書く | `kInterval`が書く | `flush_need()`が続けて求める間は次のラウンドで数え直し、求めなければ`kInterval`が書く | 次のラウンドで数え直す |
  | そのファイルだけを書き出せず、後に回した（`FlushFailures::postpone()`。中身を読めない、差し替えを拒んだ） | `flush_interval`の後に書く | `kInterval`が書く | `kInterval`が書く | `kInterval`が書く | もう一度試す |
  | アンマウントで書き出せないと分かった（`unwritable_`） | - | - | - | - | 先送りから外す。そのファイルが記録していない`members`の`NamespaceChange`と、同じノードに関わる後のものは記録できないので、進まなかったラウンドで終える |
  | 書き込みの 1 回目の失敗（`FlushFailures::on_write_failure()`） | 待たずに同じ契機で書き直す | 同左（選んだファイルを`draining_`に残す） | 同左 | 同左 | 同左 |
  | 書き込みの 2 回目の失敗、記録を止めた（`FlushFailures::give_up()`） | 行わない。アンマウントで書く | 同左 | 同左 | 同左 | そこで終える |
  | 空き不足と、書き直すメタデータを読めない（`on_no_space()`・`on_unreadable_metadata()`） | `flush_interval`の後に書き直す | 持ち越しを捨てる。dirty は`flush_interval`の後にほかの契機か半分以上の条件が書き直す | `flush_interval`の後に、`flush_need()`かほかの契機が書き直す | 同左 | そこで終える |

  `kInterval`・`kDirtyLimit`と、上限で先送りした分の繰り返しは、ラウンドごとに、書き残した dirty か記録していないノードが減るので、新しい編集が来なければ終わる。
- **何も進まなかったラウンドの後は、状態が変わるまでその契機を選ばない**（`stalled_`）。条件 3 を、規則ごとの確認ではなくこの 1 か所で守る。
  進んだとは、データを書いたか、写したときから配置の版が変わったファイルを捨てたか（次のラウンドで先に書き直す状態に変わる）、記録したことである（`run_round()`の`RoundOutcome`）。成功したのに進まなかったラウンドの契機を`stalled_`に入れ（`note_round()`）、`choose_trigger()`はその契機を選ばず、優先順の次の契機を選ぶ。
  状態が変わったことは、知らせ（`has_news_`）が立っていたことと、`wait_for_news()`から戻った（知らせか期限が来た）ことで知り、`stalled_`を空にする。`stalled_`に`kInterval`があるときの期限は、dirty と編集の時刻が古くなる時刻のうち、最後の`kInterval`のラウンドの開始より後で最も早いものである（`wake_deadline()`。開始までに古くなっていたものは、そのラウンドが選んだ後なので待たない。今の時刻と比べると、ラウンドの間に古くなったものを落とす）。
  `on_edited()`は編集のたびには知らせない。知らせるのは、`edited_since_`が空だったときと、空きのための書き出しが要るときである。
  空きのための書き出しは、`SpaceAccount::note_flush()`も、空かなかったラウンドの後に繰り返さないようにする
  `kUnmount`は、進まなかったラウンドの後に終える。アンマウントの間は新しい編集が来ないので、次のラウンドも同じ状態から始まり、進まないためである
- **データを書くコマンド列は`hold_limit`で区切る**。`Turn`を待ち終えた時刻から測り、ECC ブロックの束を 1 つ書くたびに比べ、上限に達したら次の束の前で`Turn`を終えて並び直す。
  束は、ドライブの最大転送量（`DeviceSession::max_transfer_blocks()`）に収まる ECC ブロックの数とする。キャッシュミスの読み出しが待つのは、前に並んだコマンド列 1 つ分までになる（PRD F-26）
- **データの`SYNCHRONIZE CACHE`は、束ごとに出さず、ラウンドのデータ（束と端数）をすべて書いた後、公開と記録の前に出す**（`synchronize_data()`）。`SYNCHRONIZE CACHE`はドライブがバッファを記録し終えてから完了するので、束ごとに出すと書き込みが連続しない。PRD F-25 が求めるのは、データとそれを指すメタデータをそれぞれ`SYNCHRONIZE CACHE`で確かめることである。区切りの間の読み出しは書いたばかりの範囲を読まない（公開は`synchronize_data()`の後で、書く ECC ブロックは`BlockCache::forget()`で捨ててある）
- **データの`SYNCHRONIZE CACHE`が失敗したら、ラウンドで書いた範囲をすべて書き直す**（`rewrite_data()`）。失敗は、`SYNCHRONIZE CACHE`自身のエラーのほか、その前のコマンドが Deferred Error を返していたときにも返る（functional-design-device.md「DeviceSession」）。どの書き込みが失われたかは分からないので、決めつけない。
  - 書き直すのは同じ場所で、内容は`WrittenRange`が持つものを使う。割り当て直すと、BD-R で空きの計算が変わるためである
  - `MetadataCommitter::rewrite_data()`は、`WRITE(12)`と`SYNCHRONIZE CACHE`を組にして書き、Streaming と VNR を使わない。ドライブが交替処理をして書ける
  - ブロックの昇順に書く。BD-R で失われた書き込みから NWA が進んでいなければ、その書き込みから順に書かないと、NWA より先への書き込みとして拒まれるためである
  - 契機で分けない。アンマウントでは次のラウンドが無いので、ラウンドの中で書き直さないと失われる
  - 書き直しも失敗したら（書き込みの共通の手順の上限。functional-design-udf-tree.md「MetadataCommitter」）、データを書く段の失敗にする
- **ECC ブロックの内容は、`DeviceSession`を持たないうちに作る**（`compose()`）。`read_file()`の中の`BlockCache::read_block()`がデバイス I/O ロックを取るためである。
  `compose()`は自分の`Turn`を渡すので、順番は待たない
- **公開する前に、写したときから配置の版が変わったファイルの書いた範囲を捨てる**（`drop_edited()`）。データを書く間は編集のロックを持たないので、書いた内容と今のエクステントが食い違いうるためである。
  dirty は残るので、次のラウンドで書き直す。書き直すたびに編集で捨てることが続くと、そのファイルはいつまでも記録されない。
  そこで、書き直すまでそのファイルへの編集の応答を保留する（「応答待ちの列」の E-2）。カーネルは 1 つのファイルの編集を、前の編集に応答するまで送らない（前提。崩れると、書き直しが続きうる）
- **データを書いたバージョンは、記録する前に公開する**。公開した後の編集はそれを基に次のバージョンを作り、次の記録で記録される。記録が終わるまで dirty は残し、読み手は dirty の内容を読む
- **記録していない編集を持つファイルは、dirty の全体か、予約を埋めるファイルの一部（後の「1 つのファイルの書き出しを分けるのは」の項）を書いたラウンドでだけ記録する**（`targets_of()`・`select_edits()`）。サイズを伸ばした編集は、縮小で消した内容を覆うゼロを dirty 層に持つ。
  サイズだけを先に記録すると、異常終了の後に消した内容が読めるためである。空きに入らないファイルがあるラウンドだけは、次の項の例外がある
- **空きに入らないファイルがあるラウンドでは、dirty が今の領域に重ならないファイルを、中身を待たずに記録する**（`can_precede_content()`）。受け付けた後に空きが減ると、このようなファイルができる。BD-R は、ラウンドの途中で書き込みに失敗すると、それまでに書いた場所が使えなくなるためである。中身を待つと、そのファイルの作成と同じディレクトリへの変更を、1 つも記録できない。
  重ならなければ、消した内容を覆うゼロは無いので、上の項の問題は起きない。ディスクの上では、作ったファイルは空に、上書きしたファイルは切り詰めた長さになる。
  最後に記録したノードが embedded data を持つファイルは除く。編集がその中身を dirty 層へ移していることがあり、その中身は変更のログに無いためである
- **中身を待たずに記録する前に、ホスト側ジャーナルの変更のログを同期する**。上書きの切り詰めや`rename`を記録すると、古い中身はディスクから無くなる。新しい中身は変更のログにあるが、同期する前はホストのメモリの上だけにあることがあり、電源が落ちると両方を失う。
  待つのは書き出しのスレッドだけである。ジャーナルを使っていないとき（停止を含む）も記録は進める。止めると場所が空かず、書き出しが進まないためである
- **空きに入る分だけを書く**（`fit_targets()`）。書けるところまで書いてから足りないと分かると、BD-R では書いた分の場所を失い、小さいファイルを多く書いたときは 1 つ足りないだけで全部が記録されない。
  検査の後に予約が場所を取り、割り当てが足りなくなったときは、ほかの失敗と同じくラウンド全体を失敗にする
- **1 つのファイルの書き出しを分けるのは、BD-RE で、割り当て済みの ECC ブロックが載る区切りを新しく割り当てて書くファイルだけである**（`cut_to_fit()`）。予約が載る区切りは空きの判定で数えないので（「SpaceAccount」）、合計がラウンドで使える量を超えることがある。
  全体が入るまで待つと、いつまでも書けない。予約へ書く範囲と、割り当て済みの ECC ブロックが載る区切り（`FilePlan::moving`）だけを先に書く。記録した後に元の ECC ブロックが空くので、次のラウンドで続きを書ける。穴だけの区切りは、書いても空かないので、分けたときは書かない。
  記録していない編集があるときは、編集の手順が内容を載せた区切り（`DirtyLayer::Ranges::covering`）を必ず含める。縮小で消した内容を覆うゼロを残したまま、伸びたサイズを記録しないためである。残した`write(2)`のデータは、異常終了の後は前の内容か、ゼロが読める。
  BD-R は消した場所が戻らないので分けない
- **予約した（種別 1 の）ECC ブロックへ書くデータは、割り当てずに予約へ書く**（PRD F-31「実領域を予約する」）。前の世代はそのブロックを種別 1（ゼロとして読む）で指すだけで内容を参照しないので、書いても前の世代は壊れない（PRD F-27）。
  対象は、64 KiB の区切り全体が ECC ブロックの先頭から始まる種別 1 のエクステントに載る部分だけである（`split_reserved()`）。一部だけが予約の ECC ブロックは、予約でない部分の今の内容と同じ ECC ブロックに触れるため、新しく割り当てる。
  書いていない予約は種別 1 のまま残す。予約へ書くときは元の位置に、新しく割り当てるときは同じ ECC ブロックの続きの位置に残す（`place_range()`）。元の ECC ブロックは記録の後に全体が空くので、使う量は増えない。
  予約へ書いたブロックは空きに戻さない。失敗しても種別 1 のままである
- **`BlockCache::forget()`は、書く ECC ブロックを書く前に、`DeviceSession`を取る前に呼ぶ**。空きに戻した領域の古い内容がキャッシュに残っていると、
  その領域に新しいファイルのデータを書いた後に、キャッシュから古い内容を返すためである。デバイス I/O ロックの保持中にキャッシュのロックを取らない（PRD F-20）
- **空きに戻したブロックには、戻したコマンド列より後のコマンド列でしか書かない**。空きに戻すのはメタデータを記録するコマンド列の終わり（`MetadataCommitter::commit()`）で、
  データを書くのは後のデータを書くコマンド列で行う（予約は、割り当てた時点では書かない）。後のコマンド列は、古いバージョンを持って先に並んだ読み出しが終わるまで始まらない（functional-design-fs.md「FileSystem」の設計上の要点）
- **記録が成功した後に、種別 0 にした部分の、書いた内容と同じ部分だけを dirty 層から外す**（`DirtyLayer::forget()`）。種別 1 のまま残した部分には、書く範囲を決めた後に書き込みが来ることがある。その内容はディスクからはゼロとして読めるので、外さずに次のラウンドで書く。外すのは公開と記録の後なので、「dirty から外れたが、まだディスクからも読めない」窓は無い（PRD F-26）。
  BD-RE では、`SYNCHRONIZE CACHE`が成功した範囲はディスクから読めるので、記録済み範囲（F-19）を問い合わせ直さない
- **書き出しの間、`File::lock`を持たない**。書き込みと読み出しは書き出しを待たない（PRD F-26）。`compose()`の`read_file()`が`File::lock`を持つのは写し取る間だけである
- **失敗したら dirty のまま残し、エラー状態を立てる**。データを書いた後の書き直しの失敗も、データを書く段の失敗である。データを書く段の失敗では、`MetadataCommitter::abandon_data()`を呼んでから、書いた範囲の割り当てを`discard_data()`に渡す（BD-RE は空きに戻し、BD-R は空きに戻さず、次の割り当ての前に NWA を読み直す。どのバージョンからも指されていない）。記録の失敗では、公開済みのバージョンが指すので戻さない。
  エラー状態は、失敗したファイルの、失敗した時までの変更がすべて記録されたら解く（`FlushFailures::settle()`）。一部だけが記録できた段階では解かない
- **書き込みに失敗したときは、待たずに 1 回だけ、場所を変えて書き直す**（PRD F-27「書き込みに失敗したデータは記録し直す」）。1 回は、ラウンド全体を数える。その中で ECC ブロックごとに行う記録し直しと読み直し（functional-design-udf-tree.md「MetadataCommitter」）は含めない。

  ```mermaid
  stateDiagram-v2
    [*] --> 普段
    普段 --> 書き直す: 書き込みに失敗した
    書き直す --> 普段: 記録に成功した
    書き直す --> 断る: また失敗した
    普段 --> 断る: 記録を止めた（MetadataCommitter::has_stopped()）
    書き直す --> 断る: 記録を止めた
    断る --> [*]: アンマウントで、もう一度書く
  ```

  - BD-RE では、失敗したラウンドで割り当てた範囲と、書いた予約に印を付ける（`MetadataCommitter::avoid_data()`）。印のある場所は、そのマウントの間、ほかに空きがある限り割り当てない。悪い場所が続いていると隣へ書いても失敗しうるので、失敗した ECC ブロックだけでなく、ラウンドの範囲をまとめて避ける。
    空きからは引かない。引くと使える空きが減り、受け付けたデータが入らなくなるためである。ほかに空きが無ければ、同じ場所に書き直す
  - 印のある予約に書くファイルは、新しく割り当てた場所に書く（`moved_plan()`）。空きに入らなければ、予約に書く
  - BD-R では印を付けない。NWA はドライブが進めるので、問い合わせた NWA から書けば別の場所になる
  - 断る間は、アンマウントまで書き出さない。変更する操作は、内容をメモリに載せる前に`EIO`で断る（`FuseAdapter`が`refuses_changes()`を見る）。書けない見込みのデータを受け付けないためである。読み出しは変えない
  - アンマウントで初めて失敗したときも、1 回書き直す。断る間のアンマウントは、1 回だけ書く
- **空き不足は、書き込みの失敗に数えない**。ドライブへ書く前に分かり、ファイルを消して空きができれば書けるためである。`flush_interval`の後に書き直す
- **書く前の読み出しの失敗も、書き込みの失敗に数えない**。1 つのファイルが読めないだけで、マウント全体の書き込みを断らないためである
  - ファイルの今の中身を読めないとき（`compose()`）は、そのファイルだけを`flush_interval`後に回し、ラウンドは続ける（`unreadable_`・`set_aside()`）。エクステントの上限で差し替えを拒んだファイルも同じに扱う
  - 書き直すメタデータを読めないとき（`MetadataCommitter::failed_to_load()`）は、どのファイルのためかを区別できないので、ラウンド全体を`flush_interval`の後に書き直す
  - 後に回した dirty だけで`dirty_limit`を超える間と、メタデータを読めずに待つ間は、応答待ちの列の`write(2)`を断る（「応答待ちの列」の W-4）。待っても総量が減らないためである
- **アンマウントで書き出せないファイルがあっても、記録できるものを記録するまで続ける**（`unwritable_`）。進まなかったラウンドで終える（`finish()`はそのファイルの`Error`を返す）。ラウンド全体の失敗では、書き直さないなら、そこで終える
- **アンマウントの書き出しが失敗したら`finish()`が`Error`を返し、`main()`は終了ステータスを非ゼロにする**（PRD F-25）。dirty はプロセスとともに失われる
- **契機と書き出す範囲**:

  | 契機 | 書き出すファイル | 範囲 | 端数 |
  |---|---|---|---|
  | `kInterval` | `since`から`flush_interval`以上たったファイルと、記録していない編集を持つファイル | dirty の全体 | ゼロで埋めて書く。相乗りさせる |
  | `kDirtyLimit` | dirty の総量が`dirty_limit`の半分以上なら dirty を持つ全ファイル。半分を下回っていれば持ち越したファイル | dirty の全体 | 同上 |
  | `kFreeEdits` | 無し（書いた範囲を捨てたファイルだけ）。記録するのは、書いたファイルと、dirty を持たないノードの編集 | dirty の全体 | 同上 |
  | `kFreeAll` | dirty を持つ全ファイル | dirty の全体 | 同上 |
  | `kUnmount` | dirty を持つ全ファイル | dirty の全体 | 同上 |

  dirty の全体が空きに入らないファイルは、書かないか、一部だけを書く（`fit_targets()`）。

  編集で書いた範囲を捨てたファイルは、どの契機のラウンドでも先に書く。

  後に回したファイル（`FlushFailures::postponed()`）は、`kUnmount`のほかでは選ばない。`kDirtyLimit`の条件の総量にも数えない（`is_half_full()`）。

  64 KiB が埋まったことは契機にしない。書き込みが書き出しより遅いと 64 KiB ごとに記録が起き、BD-RE の書き換えと光ピックアップの往復、BD-R のトラックの消費が増えるためである。
  `kDirtyLimit`が上限の半分で書き始めるのは、ドライブより遅い書き込みを待たせないためである（`write(2)`を待たせるのは、総量が`dirty_limit`を超える間だけ）。
  半分ではなく全部を書くのは、記録の回数と光ピックアップの往復を減らすためである。書き足している途中の端数と、書いた直後に消されるデータも書くことになる。
- **空きのための書き出し**（`kFreeEdits`・`kFreeAll`。BD-RE）: 消した場所は、記録し終えるまで使える空きに数えない（「SpaceAccount」）。空きが少なく、記録すると空く場所があるときに、`ENOSPC`で断る前に書き出しを始める。断ったときも、間隔を待たずに始める。
  始めるかは`SpaceAccount::flush_need()`が決める。先に`kFreeEdits`で削除などの記録だけを行う。データを書くより早く終わり、場所が早く空くためである。それで空かないか、断った後で、空く場所がまだ残っていれば（消した場所の記録が、dirty を持つファイルの記録を待っているとき、書き直しで空く場所のとき）、続けて書き出し、最後は`kFreeAll`でデータも書く。
  一部が空いただけでやめると、関係のない小さい場所が空いたときに、消した大きいファイルの場所が空かないまま残るためである。急がなくてよいデータも 1 回早く書くことがある。

  ```mermaid
  sequenceDiagram
    participant A as FuseAdapter
    participant S as SpaceAccount
    participant W as 書き出しのスレッド
    A->>S: admits_write() など
    S-->>A: 入らない（断ったことを覚える）
    A->>W: on_refused()（起こす）
    A-->>A: ENOSPC を返す（待たない）
    W->>S: flush_need()
    S-->>W: kEdits
    W->>W: kFreeEdits のラウンド
    W->>S: refresh()、note_flush(kEdits, 空いたか)
    alt 空かなかったか、一部だけが空いて空く場所が残っている
      W->>S: flush_need()
      Note over S,W: 一部が空いた後は、もう一度 kEdits から始める
      S-->>W: kAll
      W->>W: kFreeAll のラウンド
      W->>S: refresh()、note_flush(kAll, 空いたか)
    end
  ```
- **空きが`reserve`より少ない間は、1 回の記録に入れるファイルの数を区切らない**（`files_limit()`。`SpaceAccount::is_tight()`）: ディレクトリの内容は、記録するたびに全体を新しい場所へ書き直す。前の場所の ECC ブロックにほかのメタデータがあれば、その場所は空いた ECC ブロックにならない。
  同じディレクトリへの変更を何回もの記録に分けると、そのたびに場所が減り、受け付けた変更（「SpaceAccount」の`recorded_need()`）を記録しきれないためである。`WRITE(12)`の数は区切る。区切って増える分は`recorded_need()`が数える。読み出しの待ちは、BD-RE では`WRITE(12)`の数と 16 MiB の上限で抑えるので、待ちの上限は変わらない。ただし、大きなディレクトリに多くのファイルを作ったときは、全体が空いた ECC ブロックの範囲を 1 までと数えるので（「1 回の記録の上限」）、新しい File Entry の量を区切るのは 16 MiB の上限だけになる。BD-R は新しく置くものを数えないので、この間に 1 回の記録で続けて書く量は、残りの空き（`reserve`より少ない）までになる
- **1 回の記録の上限**: `kUnmount`のほかの 1 回の記録は、ファイル数を`max_files_per_round`（4,096。空きが`reserve`より少ない間は区切らない）、メタデータを書く`WRITE(12)`の数を`max_writes`（8）までにする。
  Space Bitmap と LVID の`WRITE(12)`は、変更の数によらないので数えない。

  数えるのは次の 3 つの和である（`CommitWrites::total()`）。BD-R は 1 つ目だけを数える。
  - 書き換える File Entry がある ECC ブロックの`WRITE(12)`。番号（物理 LBA ÷ 32）が続く ECC ブロックは、ドライブの最大転送量まで 1 つで書く（`write_order()`）
  - 新しいメタデータを入れる、半分以上空いた ECC ブロックの`WRITE(12)`
  - 全体が空いた ECC ブロックの、番号が続く範囲の数（`FreshRanges::count_for()`。離れた空きが多いときは、続いた場所を先に使うか、Metadata File を伸ばして作る。functional-design-udf-tree.md「BlockPlacer」）。続けて書くので、範囲の中の`WRITE(12)`の数は数えず、量を 16 MiB（`kMaxFreshBlocks`）までにする。大きなディレクトリを変えるときは、範囲がいくつに離れていても 1 と数える（「CommitLoad」）

  変更を選ぶときに、記録と同じ`BlockPlacer`（functional-design-udf-tree.md「BlockPlacer」）で新しいメタデータを置いてみて数える（「CommitLoad」）。置き場所によって`WRITE(12)`の数が変わるためである。
  1 つで上限を超える変更も記録できるように、書くファイルの最初の 1 つと、書いていないものの 1 つは、上限を超えても選ぶ（`choose_files()`・`choose_edits()`）。
  数えるのは見込みである。読めない ECC ブロックがあったときと、ディレクトリの内容の全体を書き直すことになったときと、大きなディレクトリの離れた多くのエントリを変えたときと、離れた空きを、前から、または長い範囲から使ったとき（多くて 7 つ）と、離れた空きが多いのに Metadata File を伸ばせず、大きなディレクトリに多くのファイルを作ったときは、実際の数が見込みを超えることがある。

  `kUnmount`では、書き換える File Entry と全体が空いた ECC ブロックは区切らず、半分以上空いた ECC ブロックの`WRITE(12)`だけを 8 までにする（`gap_writes_limit()`）。待たせる読み出しは無いが、区切らないと、作ったファイルが多いほどアンマウントの時間が延びるためである。

  読み出しが待つのはメタデータの記録で、その時間は`WRITE(12)`の数と、全体が空いた ECC ブロックに続けて書く量で決まる。ファイルデータは`hold_limit`で区切って書くので、量が増えても待ちは延びない。
  1 回の記録の時間は、およそ 4 秒 + 0.75 秒 × 離れた場所への`WRITE(12)`の数 + 全体が空いた ECC ブロックへ続けて書く時間である。続けて書く時間は、53 MiB で 15.4 秒だったので、16 MiB で約 5 秒とする。どちらも上限まで使うと約 15 秒になる。Metadata File を伸ばす記録は、これより約 6 秒長くなる（functional-design-udf-tree.md「MetadataCommitter」）。確定を待つ時間はドライブの状態で変わり、これより数秒長くなることがある。

  測定は BD-RE SL の実機 1 台で、空のファイルを操作し、アンマウントの記録にかかる時間を測った（時間は記録以外のアンマウントの処理を含む。離れた場所は数 MiB の範囲）。

  | 操作 | 書き込みの回数 | 時間 |
  |---|---|---|
  | 既存の File Entry、隣り合う 32 ECC ブロックを 1 つずつ書く | 32 | 25.4〜26.4 秒 |
  | 既存の File Entry、隣り合う 8 ECC ブロックをまとめて書く | 2 | 4.9 秒 |
  | 既存の File Entry、隣り合う 32 ECC ブロックをまとめて書く | 8 | 10.0〜13.6 秒 |
  | 既存の File Entry、1 つおきの 32 ECC ブロック | 32 | 28.7〜31.5 秒 |

  ドライブかまとめ方を変えたときは、同じ条件で測り直して上限の値を見直す。
- **端数の相乗り**: 同じラウンドで書くファイルの端数（`FilePlan::tail`）を、ECC ブロックの束を書いた後に`write_tails()`でまとめて書く。
  `pack_tails()`が決めた ECC ブロックごとに 1 つ割り当て、端数の今の内容を置き場所に並べて 1 回で書く。コマンド列（`Turn`）と`hold_limit`の扱いは束と同じである。
  ECC ブロックのうちどのエクステントも占めないブロック（端数の後ろ）は、記録の後に空きに戻す（`CommitRequest::unused_data`）。ファイルの端数を書き換えて移すと、その端数のブロックも空きに戻るので、中の端数がすべて移れば ECC ブロックは再び割り当てられる（`FreeSpaceMap`は 32 ブロックすべて空いた ECC ブロックだけを割り当てる）。
  相乗りした ECC ブロックの書き込みが失敗したら、ほかの失敗と同じくラウンド全体を失敗にし、範囲を dirty のまま残す。
- **遅延耐久性**: `fsync(2)`・`fsyncdir(2)`・`close(2)`は書き出しを待たず、ディスク I/O を発行しない（`FuseAdapter`。PRD F-25）
- **応答待ちの列**: ライトバックスロットリングと、書き出しと重なった編集は、FUSE の要求を処理するワーカーの上で待たない。
  ワーカーは要求の受け口（`PendingReply`）を`Flusher`に渡して処理関数を抜け、書き出しのスレッドが後で応答する。
  ワーカーが待つと、別々のファイルへの`write(2)`がワーカーの数（libfuse の既定で 10）だけ待ったときに、読み出しの要求を受け取るワーカーが無くなるためである（PRD F-25「読み出し側はこの待機の影響を受けない」）。
  libfuse の Low Level API は、処理関数を抜けた後に別のスレッドから応答してよい。書く内容は処理関数の中で dirty 層に載せるので、写して持たない。

  | 項目 | 内容 |
  |---|---|
  | 持つもの | 応答を保留した要求の受け口。`write(2)`は`throttled_`に受けた順に、編集は`held_edits_`にファイルと組にして持つ。データは持たない（データは dirty 層にある） |
  | 入れるもの | ワーカー（`reply_when_admitted()`・`reply_to_edit()`） |
  | 取り出して応答するもの | 書き出しのスレッド（`next_trigger()`の`take_replies()`）。断るかも、このスレッドだけが決める |
  | `dirty_limit`の意味 | `write(2)`にすぐ応答するかを分ける値。載せた後の総量が`dirty_limit`以下で`throttled_`が空ならすぐ応答し、そうでなければ、総量が戻るか、断ると決まる（W-4）まで応答しない。待たせる間に上限を超えて載るのは、同時に`write(2)`の中にいるスレッド 1 本につき 1 回の要求の分（`max_write`の 64 KiB）までである。応答が返るまで、アプリは次の`write(2)`を呼べず、同じファイルへの次の要求もカーネルが送らないためである。W-4 で断る間は、アプリが`EIO`の後も書き続けると、書き出せない分だけ総量が増える。`refuses_changes()`が真の間は、載せる前に断るので増えない |

  `throttled_`が空でないときは、上限以下の`write(2)`も列の末尾に入れる。先に受けた要求より後に受けた要求が先に応答を受けないようにするためである。

  ```mermaid
  flowchart TB
      subgraph W["ワーカー（WRITE の要求ごと）"]
          W1([WRITE の要求を受け取る]) --> W2["write_file()<br/>dirty 層に載せる"]
          W2 --> W3{"総量が dirty_limit を超えている<br/>または 応答待ちの列に要求がある"}
          W3 -- いいえ --> W4["その場で応答する<br/>fuse_reply_write"]
          W3 -- はい --> W5["受け口を応答待ちの列の末尾に入れ<br/>書き出しのスレッドを起こす"]
          W4 --> W6([処理関数を抜ける])
          W5 --> W6
      end

      subgraph F["書き出しのスレッド"]
          F0(["start()"]) --> F1{"総量が dirty_limit 以下で<br/>応答待ちの列に要求がある"}
          F1 -- はい --> F2["列の先頭を取り出して応答する<br/>fuse_reply_write"]
          F2 --> F1
          F1 -- いいえ --> F9{"列に要求があり<br/>書き出しても総量が減らない"}
          F9 -- はい --> F10["列の要求をすべて断る<br/>fuse_reply_err(EIO)"]
          F10 --> F3
          F9 -- いいえ --> F3["契機を待つ<br/>（起こされるか、期限まで眠る）"]
          F3 --> F4{"どの契機か"}
          F4 -- "総量が dirty_limit の半分以上か、持ち越し<br/>（kDirtyLimit）" --> F5["dirty の全体を書き出す"]
          F4 -- "そのほかの契機" --> F6["その契機のラウンド"]
          F4 -- "アンマウント（kUnmount）" --> F7["すべての dirty を書き出す<br/>列の要求には応答しない"]
          F5 --> F1
          F6 --> F1
          F7 --> F8(["スレッドを終える"])
      end

      D[("dirty 層<br/>書き込みのデータ")]
      Q[("応答待ちの列<br/>応答を保留した要求")]

      W2 -. 載せる .-> D
      D -. 読む .-> F5
      D -. 読む .-> F6
      D -. 読む .-> F7
      W5 -. 入れる .-> Q
      Q -. 取り出す .-> F2
  ```

  | ケース | 条件 | 応答するスレッド | 応答の時点 | 応答 |
  |---|---|---|---|---|
  | W-1 | `write(2)`。載せた後の総量が上限以下で、列が空 | ワーカー | 載せた直後 | 書いたバイト数 |
  | W-2 | `write(2)`。載せた後の総量が上限を超えた、または列に要求がある | 書き出しのスレッド | ラウンドの後に総量が上限以下になったとき | 書いたバイト数 |
  | W-3 | W-2 で列に入った後、ラウンドが失敗した | 書き出しのスレッド | 書き直しが成功して総量が上限以下になったとき | 書いたバイト数 |
  | W-4 | 列に要求があり、総量が上限を超えていて、書き出しても減らない（`FlushFailures::refuses_waiting()`） | 書き出しのスレッド | そう分かったとき | `EIO`。データは dirty 層に残るので、後の書き出しで記録されることがある |
  | E-1 | サイズ・領域の編集。そのファイルが`dropped_`に無い | ワーカー | 公開した直後 | 成功 |
  | E-2 | サイズ・領域の編集。そのファイルが`dropped_`にある（書いた範囲を編集で捨て、まだ書き直していない。dirty が残れば次のラウンドで先に書き直す。残らなければ、ほかの編集と一緒に編集の古い順に記録する） | 書き出しのスレッド | そのファイルを書き直したか、ラウンドが失敗したか、すぐに行う契機が無くなったとき | 成功 |
  | U-1 | アンマウント。列に要求が残っている | 応答しない | - | アプリの要求は、FUSE の接続が切れたことによるエラーで失敗する |

  `write(2)`の成功は「dirty 層に載せた」という意味で、W-2・W-3 の応答もそのアプリのデータを書いたかどうかによらない（PRD F-25 の遅延耐久性）。
  E-2 の編集は、保留する前に公開している。保留するのは、同じファイルの次の編集を止めるためである。許可・所有者・日時だけの変更は配置の版を変えないので保留しない。
  U-1 で応答しないのは、`finish()`が`fuse_session_unmount()`の後に呼ばれ（functional-design-fuse.md「非メンバ関数: main.cpp の `on_` で始まる関数と main」の「シグナルの扱い」）、接続を切った後の応答はアプリに届かないためである。
  `main()`は接続を切る前に`close_replies()`を呼び、書き出しのスレッドからの応答を止める。止めないと、接続を切る処理と同時に応答を送り、閉じた（または別のファイルに使い回された）接続の記述子へ書きうる。
  普通のアンマウントはファイルが開かれている間は失敗するので、U-1 は応答を保留している間にシグナルで止めたときに起きる。

  W-2（上限を超えた`write(2)`）。帯はワーカーが処理関数を実行している間と、アプリがシステムコールの中で待っている間を表す:

  ```mermaid
  sequenceDiagram
      participant A as アプリ
      participant K as カーネル
      participant L as ワーカー
      participant Q as 応答待ちの列
      participant D as dirty 層
      participant F as 書き出しのスレッド
      participant S as ディスク

      A->>K: write(2)
      activate A
      K->>L: WRITE の要求
      activate L
      L->>D: write_file()（載せる）
      L->>L: 総量が上限を超えた
      L->>Q: 受け口を入れる
      L-->>F: 起こす
      deactivate L
      Note over L: 応答せずに抜ける。<br/>ほかの要求（READ など）を受け取れる
      activate F
      F->>D: dirty の全体を読む（kDirtyLimit）
      F->>S: 書き出す
      F->>D: 書いた分を外す（総量が減る）
      F->>Q: 総量が上限以下 → 先頭を取り出す
      F->>K: WRITE の応答
      deactivate F
      K-->>A: write(2) が完了する
      deactivate A
  ```

- **作るスレッド**: 目的は書き出し。`Flusher`は`FuseAdapter`より前に`main()`が作る（`FuseAdapter`が参照するため）。スレッドを作るのは`start()`で、`main()`が`fuse_daemonize()`の後に呼ぶ。止めるのは`finish()`（`MountLifecycle::shutdown()`）か、マウントに失敗したときのデストラクタ（development-guidelines.md「並行性」）

## SpaceAccount

**説明**: 使える空きを、メモリの上の値だけで数える。ファイルを変更する操作を受け付けるか、`statvfs(2)` の空き、書き出しのラウンドで書く量は、どれもここが決める。
受け付けた変更は記録できるように、今の空きだけで受け付ける。消した場所は、記録し終えるまで空きに数えない。受け付けたデータは、書き出す前から使ったものとして数える。読み書きできるマウントのときだけ`main()`が作る。

**責務**:
- 実際の空き・dirty が要る場所・メタデータが使う見積もりを持ち、使える空きを答える
- dirty が要る場所を、書き出しと同じ計画（`plan_file()`）で数える
- 予約（`fallocate(2)`）に、ECC ブロックを割り当てる
- 記録すると空く場所を数え、空きのための書き出しが要るかを答える（BD-RE）

使える空きは ECC ブロックの数で、次の式で求める。負なら 0 とする。

```
使える空き = base − reserve − metadata − demand
```

| 項 | 内容 |
|---|---|
| `base` | 実際の空き。BD-RE は`FreeSpaceMap::free_ecc_blocks()`、BD-R は`MetadataCommitter::free_blocks()`を 32 で割った数。ラウンドの終わりに読み直す |
| `reserve` | 書き込みに使わせない量。Physical Partition の ECC ブロックの数の 1/256 で、1,024（64 MiB）まで |
| `metadata` | 記録していないメタデータが使う見積もり |
| `demand` | dirty が要る量 |

**インターフェース**:
```cpp
// 予約に割り当てた結果
struct PlacedReservation {
  std::vector<FileExtent> extents;
  std::vector<DataRun> runs;
  std::vector<BlockRange> unused;
};

class SpaceAccount {
 public:
  // mutex_ を持つ。begin_change() だけが作る
  class Change {
   public:
    Change(const Change&) = delete;
    Change(Change&&) = delete;
    Change& operator=(const Change&) = delete;
    Change& operator=(Change&&) = delete;
    ~Change() = default;

   private:
    friend class SpaceAccount;
    explicit Change(std::mutex& mutex);
    std::unique_lock<std::mutex> held_;
  };

  SpaceAccount(const DirtyLayer& dirty, const SnapshotSource& source, MetadataCommitter& committer,
               std::uint32_t max_extents, bool packs_tails);

  SpaceAccount(const SpaceAccount&) = delete;
  SpaceAccount& operator=(const SpaceAccount&) = delete;
  SpaceAccount(SpaceAccount&&) = delete;
  SpaceAccount& operator=(SpaceAccount&&) = delete;
  ~SpaceAccount() = default;

  [[nodiscard]] Change begin_change();
  [[nodiscard]] bool admits_write(const Change& change, Ino ino, std::uint64_t offset,
                                  std::uint64_t length);
  // `steps` は公開するときに dirty 層へ行う手順、`placed` は place() で割り当てた ECC ブロックの数
  [[nodiscard]] bool admits_node(const Change& change, Ino ino, const Node& edited,
                                 std::span<const DirtyLayer::DirtyStep> steps, std::uint64_t placed);
  [[nodiscard]] bool admits_load(const Change& change, const UnrecordedLoad& added);
  // 編集の後の、記録していない編集の量 `load` を、余裕分も使って記録できるか
  [[nodiscard]] bool admits_edit(const Change& change, const UnrecordedLoad& load);
  // 空きのために要る書き出し
  [[nodiscard]] SpaceNeed flush_need();
  void note_flush(const Change& change, SpaceNeed tried, bool was_freed);
  [[nodiscard]] std::uint64_t free_blocks();
  [[nodiscard]] std::uint64_t round_limit() const;
  void set_restoring(bool is_restoring);
  [[nodiscard]] bool is_tight() const;
  void touch(const Change& change, Ino ino);
  void replace(const Change& change, const Snapshot& before, const MetadataTree& next,
               std::span<const Ino> changed, const UnrecordedLoad& load);
  void add_unused(const Change& change, std::span<const BlockRange> unused);
  void hold_node(const Change& change, Ino ino, std::shared_ptr<const Node> node);
  void take(const Change& change, std::uint64_t ecc_blocks);
  [[nodiscard]] std::uint64_t take_moved(const Change& change, std::span<const FileExtent> extents,
                                         const FlushRange& range);
  void refresh(const Change& change, std::span<const BlockRange> released,
               const UnrecordedLoad& load, std::span<const Ino> unrecorded);
  [[nodiscard]] Result<PlacedReservation> place(const Change& change,
                                                std::span<const ByteRange> ranges);
  void give_back(const Change& change, std::span<const DataRun> runs);

 private:
  // ファイル 1 つが要る量
  struct FileDemand {
    EccDemand data;
    std::uint64_t descriptors = 0;  // エクステントの一覧の論理ブロックの数
    std::uint64_t overwritten = 0;  // 書き直すと空く ECC ブロックの数
    std::optional<std::uint32_t> entry_block;
    bool is_dirty = false;
  };
  // flush_need() が数え直して kNone を返したときの値
  struct QuietPoint {
    std::uint64_t returning = 0;  // 全体が空く ECC ブロックと、dirty が触れた ECC ブロックの数の和
    std::int64_t base = 0;
    [[nodiscard]] bool operator==(const QuietPoint&) const = default;
  };

  [[nodiscard]] FileDemand demand_of(Ino ino, const Node* edited, std::optional<ByteRange> extra,
                                     std::span<const DirtyLayer::DirtyStep> steps) const;
  static void count_data(FileDemand& demand, const FilePlan& plan,
                         std::span<const FileExtent> extents,
                         std::span<const std::uint64_t> covering, const DataArea& area);
  void put(Ino ino, const FileDemand& demand);
  void count_entry(const FileDemand& demand, bool is_added);
  void settle();
  [[nodiscard]] bool admits(Ino ino, const FileDemand& wanted, std::uint64_t placed);
  // 今の dirty が要る量
  struct Usage {
    std::uint64_t data = 0;         // dirty が要る ECC ブロックの数
    std::uint64_t descriptors = 0;  // エクステントの一覧の論理ブロックの数
    std::uint64_t entry_blocks = 0; // dirty を持つファイルの File Entry がある ECC ブロックの数
  };
  // 編集の前の量
  struct Before {
    std::uint64_t logical = 0;
    std::uint64_t recorded = 0;
  };

  [[nodiscard]] Before measure() const;
  [[nodiscard]] bool accepts(const UnrecordedLoad& load, std::uint64_t placed, const Before& before);
  [[nodiscard]] bool is_recordable(const UnrecordedLoad& load, std::uint64_t placed,
                                   const Before& before) const;
  [[nodiscard]] Usage usage() const;
  [[nodiscard]] std::uint64_t recorded_blocks(const UnrecordedLoad& load, const Usage& usage) const noexcept;
  [[nodiscard]] std::uint64_t extra_commits(const UnrecordedLoad& load,
                                            std::uint64_t new_blocks) const noexcept;
  [[nodiscard]] std::optional<std::uint64_t> recorded_need(const UnrecordedLoad& load,
                                                           const Usage& usage) const noexcept;
  [[nodiscard]] std::int64_t room() const noexcept;
  [[nodiscard]] std::uint64_t kept() const noexcept;
  [[nodiscard]] std::uint64_t round_reserve() const noexcept;
  [[nodiscard]] std::int64_t needed(const UnrecordedLoad& load) const;
  [[nodiscard]] std::int64_t most_needed(std::uint64_t extra_touched) const noexcept;
  [[nodiscard]] std::uint64_t logical_blocks(const UnrecordedLoad& load) const;
  [[nodiscard]] std::uint64_t metadata_blocks(const UnrecordedLoad& load, std::uint64_t files,
                                              std::uint64_t entry_blocks,
                                              std::uint64_t descriptors) const noexcept;
  [[nodiscard]] std::uint64_t metadata_ecc_blocks(const UnrecordedLoad& load, std::uint64_t files,
                                                  std::uint64_t entry_blocks,
                                                  std::uint64_t descriptors) const noexcept;
  [[nodiscard]] std::uint64_t returning_total() const noexcept;
  [[nodiscard]] bool is_repeated(std::uint64_t returning) const;
  [[nodiscard]] std::uint64_t real_free() const noexcept;
  void read_metadata_space();
  void add_returning(std::span<const BlockRange> blocks);
  [[nodiscard]] bool will_be_free(std::size_t index) const noexcept;

  const DirtyLayer& dirty_;
  const SnapshotSource& source_;
  MetadataCommitter& committer_;
  std::uint32_t max_extents_;
  bool packs_tails_;
  std::uint64_t reserve_;

  std::mutex mutex_;
  std::int64_t base_ = 0;
  std::vector<std::uint32_t> returning_;
  std::uint64_t returning_count_ = 0;
  std::uint64_t metadata_free_ = 0;
  std::uint64_t metadata_spans_ = 0;
  bool has_many_gaps_ = false;
  bool is_restoring_ = false;
  std::optional<std::uint64_t> extension_overhead_;
  UnrecordedLoad load_;
  std::unordered_map<Ino, FileDemand> files_;
  std::unordered_set<Ino> stale_;
  std::unordered_map<Ino, std::shared_ptr<const Node>> held_;
  std::unordered_set<Ino> edited_;
  bool has_uncounted_ = false;
  EccDemand data_;
  std::uint64_t descriptors_ = 0;
  std::uint64_t overwritten_ = 0;
  std::uint64_t dirty_files_ = 0;
  std::map<std::uint32_t, std::uint32_t> entry_blocks_;
  bool is_refused_ = false;
  bool has_refused_edit_ = false;
  bool has_tried_edits_ = false;
  std::uint64_t retry_returning_ = 0;
  std::chrono::steady_clock::time_point retry_at_;
  std::optional<QuietPoint> quiet_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `SpaceAccount()`（コンストラクタ） | `public` | `dirty`/`source`/`committer`: 数える元。`max_extents`/`packs_tails`: 書き出しの計画の設定（`Flusher::Config`と同じ値） | `reserve_`を決め、空きを読む | - |
| `Change()`（コンストラクタ） | `private` | `mutex`: `mutex_` | ロックを取った`Change`。写しも移動もできないので、持つ間はロックを持っている | - |
| `begin_change` | `public` | なし | `mutex_`を取った`Change` | 失敗しない |
| `admits_write` | `public` | `change`: 持っているロック。`ino`/`offset`/`length`: 書く範囲 | 書き込みを受け付けてよいか。`ino`を数えたことがあり、`has_uncounted_`が偽で、書く範囲を足した`most_needed()`が`room()`に収まれば、計画を作らずに真（`recorded_need()`の上限も`base_`に収まるとき）。そうでなければ`settle()`し、書いた後の`demand_of()`を`admits()`に渡す | 失敗しない |
| `admits_node` | `public` | `change`/`ino`: 同上。`edited`: 編集した後のノード。`steps`: 公開するときに dirty 層へ行う手順。`placed`: `place()`で割り当てた ECC ブロックの数 | 編集を受け付けてよいか。`settle()`し、`edited`と、`steps`を当てた後の dirty の区間で数えた`demand_of()`を`admits()`に渡す | 失敗しない |
| `admits_load` | `public` | `change`: 同上。`added`: 操作が足す編集の量 | 新しい名前か、大きくなる Extended Attribute ICB を受け付けてよいか。`settle()`し、`load_`に`added`を足した量で`accepts()`を見る。呼ぶ側は、判定の間だけ`change`を持ち、公開の前に放す | 失敗しない |
| `admits_edit` | `public` | `change`: 同上。`load`: 編集を公開した後の、記録していない編集の量（`TreeWriter::load_after()`） | その編集を記録できるか。`settle()`し、`is_recordable()`を見る。偽なら`is_refused_`と`has_refused_edit_`を立てる | 失敗しない |
| `flush_need` | `public` | なし | 空きのために要る書き出し（`SpaceNeed`）。自分で`mutex_`を取る。決め方は「設計上の要点」の「空きのための書き出し」 | 失敗しない |
| `note_flush` | `public` | `change`: 同上。`tried`: 成功したラウンドが、空きのために行ったこと（ほかの契機なら`kNone`）。`was_freed`: 記録が空きに戻したブロックがあるか | なし（`void`）。`was_freed`なら`has_tried_edits_`・`retry_returning_`を初めの値に戻し、`is_refused_`は、`tried`が`kAll`でなく、記録すると全体が空く ECC ブロックが残っていればそのままにし、ほかは下ろす。`has_refused_edit_`は`is_refused_`と一緒に下ろす。そうでなく、`tried`が`kEdits`なら`has_tried_edits_`を立て、`kAll`なら`has_tried_edits_`と`is_refused_`を下ろし、`settle()`して、`retry_returning_`を記録すると空く場所の今の数より`kEarlyReturning`だけ多い数に、`retry_at_`を今から 1 秒（`kRetryInterval`）後にする。`refresh()`の後に、同じ`change`で呼ぶ | 失敗しない |
| `free_blocks` | `public` | なし | 使える空き（論理ブロックの数）。自分で`mutex_`を取り、`settle()`してから求める | 失敗しない |
| `round_limit` | `public` | なし | ラウンドで新しく割り当ててよい ECC ブロックの数。実際の空きから`round_reserve()`を引いた数（負なら 0） | 失敗しない |
| `set_restoring` | `public` | `is_restoring`: ジャーナルから戻す間か | なし。`JournalReplayer::replay()`が、戻す間だけ真にする | 失敗しない |
| `is_tight` | `public` | なし | 実際の空きが`reserve_`より少ないか | 失敗しない |
| `touch` | `public` | `change`: 同上。`ino`: dirty かノードが変わったファイル | なし（`void`）。`stale_`に入れる。`files_`に無ければ`has_uncounted_`を立てる | 失敗しない |
| `replace` | `public` | `change`: 同上。`before`: 今のバージョン。`next`: これから公開するバージョン。`changed`: 差し替えるノード。`load`: `TreeWriter::unrecorded_load()` | なし（`void`）。`changed`ごとに、`before`のエクステントが占め`next`のエクステントが占めないブロック（`released_blocks()`）を`returning_`に足し、`held_`から除き、`edited_`に入れて`touch()`する。`load_`を置き換える。同じ`Change`を持つ間に公開する | 失敗しない |
| `add_unused` | `public` | `change`: 同上。`unused`: 割り当てた ECC ブロックのうち、どのエクステントも占めないブロック | なし（`void`）。`returning_`に足す | 失敗しない |
| `hold_node` | `public` | `change`/`ino`: 同上。`node`: 公開する前のノード | なし（`void`）。`refresh()`まで、そのファイルを`node`で数える | 失敗しない |
| `take` | `public` | `change`: 同上。`ecc_blocks`: 割り当てて、もう dirty として数えない数 | なし（`void`）。`base_`から引く | 失敗しない |
| `take_moved` | `public` | `change`: 同上。`extents`: 公開する前のエクステントの列。`range`: 新しく割り当てて書いた範囲 | 範囲の 64 KiB の区切りのうち、予約が載る（`has_promise()`）数。`base_`から引く | 失敗しない |
| `refresh` | `public` | `change`: 同上。`released`: 記録が空きに戻したブロック。`load`: 同上。`unrecorded`: 記録していない編集を持つファイル | なし（`void`）。`base_`と Metadata Partition の空きを読み直し、`released`を`returning_`から消して数え直し、`held_`を空にしてそのファイルを`touch()`する。`edited_`を`unrecorded`に置き換え、前と後のどちらのファイルも`touch()`する。書き出しのスレッドが、編集のロックを持って、ラウンドの終わりに呼ぶ | 失敗しない |
| `place` | `public` | `change`: 同上。`ranges`: 予約するファイル内の範囲（論理ブロックの倍数。重ならない） | 範囲ごとに`MetadataCommitter::allocate_data()`で割り当てた、Physical Partition の種別 1 のエクステント（`PlacedReservation`）。範囲の先頭が 64 KiB の区切りの途中なら、最初の ECC ブロックの中で同じだけずらした位置から置き、前の余りを`unused`に入れる。`base_`から引く | 要る ECC ブロックの数が、実際の空きから`kept()`を引いた数を超える（`kNoSpace`。`is_refused_`を立て、何も割り当てない）。`allocate_data()`の`Error`（何も変わらない） |
| `give_back` | `public` | `change`: 同上。`runs`: `place()`が割り当てた run | なし（`void`）。使わずに空きへ戻し、`base_`に足す | 失敗しない |
| `demand_of` | `private` | `ino`: ファイル。`edited`: 今のノードの代わりに使うノード（無ければ`nullptr`）。`extra`: dirty に足す範囲。`steps`: dirty の区間に当てる手順（`DirtyLayer::apply_steps()`） | そのファイルが要る量。ノードは`edited`、`held_`、dirty の区間と同じロックで取ったスナップショットの順に選ぶ。`plan_file()`の範囲と`covering`を`count_data()`で数える。`descriptors`は`descriptor_blocks()`で、dirty を持つか、`edited`があるか、`edited_`にあるファイルだけを数える | 通常のファイルでなければ 0 |
| `count_data` | `private`（`static`） | `demand`: 積み先。`plan`: 書き出しの計画。`extents`: ノードのエクステントの列。`covering`: ゼロか embedded data を載せた区切り。`area`: データの範囲 | なし（`void`）。計画の範囲のうち、予約へ書かない範囲の`unpromised_blocks()`と、端数と、`covering`の区切りのうち予約が載るもの（1 つにつき 1）を`data`に、`overwritten_blocks()`の和を`overwritten`に数える | 失敗しない |
| `put` | `private` | `ino`/`demand`: ファイルと量 | なし（`void`）。前の量を合計から引いて新しい量を足す。何も要らなければ表から除く | 失敗しない |
| `count_entry` | `private` | `demand`: 量。`is_added`: 足すか引くか | なし（`void`）。dirty を持つファイルの数と、File Entry がある ECC ブロックごとの数を増減する | 失敗しない |
| `settle` | `private` | なし | なし（`void`）。`stale_`のファイルを数え直して空にし、`has_uncounted_`を下ろす | 失敗しない |
| `admits` | `private` | `ino`: ファイル。`wanted`: 操作の後の量。`placed`: 同上 | `wanted`を足した量で`accepts()`を見る。受け付けなければ、数えた量を元に戻す | 失敗しない |
| `measure` | `private` | なし | 今の`logical_blocks()`と`recorded_blocks()`（`Before`） | 失敗しない |
| `accepts` | `private` | `load`: 数える編集の量。`placed`: 同上。`before`: 操作の前の量 | 次の両方を満たすか。`needed()`が`room()`に収まるか、`logical_blocks()`に`placed`を足した量が`before`から増えない。`is_recordable()`が真。偽なら`is_refused_`を立てる | 失敗しない |
| `is_recordable` | `private` | 同上 | `recorded_need()`が`base_`に収まるか、`recorded_blocks()`に`placed`を足した量が`before`から増えないか | 失敗しない |
| `usage` | `private` | なし | 今の dirty が要る量（`Usage`） | 失敗しない |
| `recorded_blocks` | `private` | `load`/`usage`: 数える量 | 記録すると新しく書く論理ブロックの数。操作の前と後で増えたかを比べるのに使う。Metadata Partition の空きは引かない（引くと、ECC ブロックに切り上げて入らなくなる編集が、増えないと見えるため） | 失敗しない |
| `extra_commits` | `private` | `load`: 編集の量。`new_blocks`: 新しく置くブロックの数 | `WRITE(12)`の数の上限で分かれて増える記録の数の見込み（「設計上の要点」の「記録できるか」の`x`） | 失敗しない |
| `recorded_need` | `private` | 同上 | 記録すると新しく使う ECC ブロックの数（「設計上の要点」の「記録できるか」）。Metadata File を伸ばさなければ入らず、伸ばせなければ値が無い | 失敗しない |
| `room` | `private` | なし | `base_ − kept()` | 失敗しない |
| `kept` | `private` | なし | 新しい内容を受け付けるときに残す ECC ブロックの数。普段は`reserve_`、ジャーナルから戻す間は`round_reserve()` | 失敗しない |
| `round_reserve` | `private` | なし | ラウンドがデータに使わずに残す ECC ブロックの数。`reserve_`の半分に`kDescriptorEccBlocks`を足した数（`reserve_`まで） | 失敗しない |
| `needed` | `private` | `load`: 数える編集の量（`load_`か、それに足したもの） | `demand`と`metadata`の和（ECC ブロックの数） | 失敗しない |
| `most_needed` | `private` | `extra_touched`: 足す書き込みが触れる ECC ブロックの数 | 計画を作らずに求める、`needed()`を下回らない数（「設計上の要点」の「空きに余裕がある間は計画を作らない」） | 失敗しない |
| `logical_blocks` | `private` | `load`: 同上 | 要る量を、Metadata File を伸ばす単位に丸めずに数えた論理ブロックの数 | 失敗しない |
| `metadata_blocks` | `private` | `load`: 同上。`files`: dirty を持つファイルの数。`entry_blocks`: その File Entry がある異なる ECC ブロックの数。`descriptors`: エクステントの一覧の論理ブロックの数 | 新しく書くメタデータの論理ブロックの数（「設計上の要点」の「メタデータの見積もり」）。BD-RE は、Metadata Partition の空いた ECC ブロックに入る分を除く | 失敗しない |
| `metadata_ecc_blocks` | `private` | `metadata_blocks()`と同じ | メタデータの見積もり（ECC ブロックの数。「設計上の要点」） | 失敗しない |
| `real_free` | `private` | なし | 実際の空きの ECC ブロックの数 | 失敗しない |
| `add_returning` | `private` | `blocks`: 外れたブロック | なし（`void`）。BD-RE だけ、`returning_`に足して`returning_count_`を更新する | 失敗しない |
| `read_metadata_space` | `private` | なし | なし（`void`）。Metadata Partition の空いた ECC ブロックの数と、Metadata File の区間の数と、BD-RE では`MetadataCommitter::extension_overhead()`を読み、`FreeSpaceMap::has_many_gaps()`を`has_many_gaps_`に入れる。コンストラクタと`refresh()`だけが呼ぶ | 失敗しない |
| `will_be_free` | `private` | `index`: ECC ブロックの番号 | 外れたブロックがあり、今の空き（`FreeSpaceMap::free_mask()`）と合わせて 32 ブロックがそろうか | 失敗しない |
| `reserve_for` | `-`（匿名名前空間） | `ecc_blocks`: Physical Partition の ECC ブロックの数 | `reserve`の値 | 失敗しない |
| `divide_up` | `-`（匿名名前空間） | `value`/`divisor`: 割られる数と割る数 | 切り上げた商 | 失敗しない |
| `parts_of` / `EccPart` | `-`（匿名名前空間） | `ranges`: ブロックの範囲。`first`: 最初の ECC ブロックの先頭。`count`: ECC ブロックの数 | 範囲を ECC ブロックごとに分けた列（`EccPart`。番号と、その中のブロックのビット） | 失敗しない |
| `unpromised_blocks` | `-`（匿名名前空間） | `range`: 新しく割り当てて書く範囲。`extents`: エクステントの列。`area`: `MetadataCommitter::data_area()` | 範囲の 64 KiB の区切りのうち、`has_promise()`が偽の数 | 失敗しない |
| `ecc_blocks_of`（SpaceAccount） | `-`（匿名名前空間） | `ranges`: 範囲 | 範囲ごとの、載る 64 KiB の区切りの数の和 | 失敗しない |
| `extents_after` | `-`（匿名名前空間） | `extents`: エクステントの列。`offset`: ファイルの中の位置 | `offset`より後ろで終わる最初のエクステントから後ろ | 失敗しない |
| `has_promise` | `-`（匿名名前空間） | `extents`: エクステントの列。`offset`: 64 KiB の区切りの先頭。`area`: 同上 | 区切りに、その区切りのための ECC ブロックを持つ予約（Physical Partition の種別 1 で、区切りの中の位置と ECC ブロックの中の位置がそろうもの。`is_aligned()`）が載るか | 失敗しない |
| `overwritten_blocks` | `-`（匿名名前空間） | `range`: 新しく割り当てて書く範囲。`extents`・`area`: 同上 | 範囲の 64 KiB の区切りのうち、位置のそろう記録済みのエクステント 1 つが全体を占める数 | 失敗しない |
| `descriptor_blocks` | `-`（匿名名前空間） | `plan`: 書き出しの計画。`extents`: 同上 | 記録した後のエクステントの一覧が、File Entry の外に使う論理ブロックの数の見積もり（「設計上の要点」） | 失敗しない |
| `returning_total` | `private` | なし | 記録すると空く場所（`returning_count_`と`overwritten_`の和） | 失敗しない |
| `is_repeated` | `private` | `returning`: 記録すると空く場所の数 | 空かなかった書き出しを、同じ理由で繰り返すことになるか。`returning`が`retry_returning_`より少なく、`retry_at_`より前なら真 | 失敗しない |
| `is_aligned` | `-`（匿名名前空間） | `extent`: Physical Partition のエクステント。`area`: 同上 | ファイルの 64 KiB の区切りの中の位置と、ECC ブロックの中の位置がそろうか | 失敗しない |
| `kReserveDivisor` / `kMaxReserve` / `kTailsPerSpareBlock` / `kMetadataBlocksPerFile` / `kExtensionOverwrites` / `kIntegrityOverwrites` / `kSpansPerDescriptor` / `kMetadataExtensionEccBlocks` / `kDescriptorEccBlocks` / `kInlineExtents` / `kDescriptorBytes` / `kDescriptorBlockBytes` / `kDescriptorBlocksPerTouched` / `kBlocksPerGap` / `kEarlyReturning` / `kEarlyRoom` / `kRetryInterval` | `-`（匿名名前空間） | - | `reserve`・要る量の見積もり・空きのための書き出しの判定に使う値（この節の式の表と「設計上の要点」） | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `PlacedReservation::extents` / `runs` / `unused` | `public` | 予約の種別 1 のエクステント（ファイル内の位置の昇順）、割り当てた run、run のうち使わないブロック |
| `Change::held_` | `private` | `mutex_`を持つロック |
| `Usage::data` / `descriptors` / `entry_blocks` | `private` | dirty が要る ECC ブロックの数、エクステントの一覧の論理ブロックの数、dirty を持つファイルの File Entry がある ECC ブロックの数 |
| `Before::logical` / `recorded` | `private` | 編集の前の`logical_blocks()`と`recorded_blocks()` |
| `FileDemand::data` / `descriptors` / `overwritten` / `entry_block` / `is_dirty` | `private` | 新しく割り当てる量、エクステントの一覧の論理ブロックの数、書き直すと空く ECC ブロックの数、マウントで読んだ File Entry がある Metadata Partition の ECC ブロックの番号（無ければ値が無い）、dirty を持つか |
| `dirty_` / `source_` / `committer_` / `max_extents_` / `packs_tails_` | `private` | コンストラクタで受けたもの |
| `reserve_` | `private` | 書き込みに使わせない ECC ブロックの数 |
| `mutex_` | `private` | 以下の欄を守る。編集のロックの内側、inode 単位のデータロックの外側 |
| `base_` | `private` | 実際の空き。ラウンドの間に減らすのは、dirty 層から外した分（`take()`）、公開のときに新しい ECC ブロックへ移した予約の分（`take_moved()`）、割り当てた予約の分（`place()`）である |
| `returning_` / `returning_count_` | `private` | ECC ブロックごとの、今のバージョンから外れてまだ空きに戻していないブロック（32 ビット）と、記録すると全体が空く ECC ブロックの数。BD-R では空と 0 |
| `is_restoring_` | `private` | ジャーナルから戻す間か |
| `metadata_free_` / `metadata_spans_` / `extension_overhead_` | `private` | Metadata Partition の空いた ECC ブロックの数、Metadata File の区間の数、Metadata File を伸ばすときに別に要る ECC ブロックの数。ラウンドの終わりに読む（記録が差し替える表なので、ほかのスレッドが直接読まない） |
| `has_many_gaps_` | `private` | Metadata Partition の隙間が多いか（`FreeSpaceMap::has_many_gaps()`）。ラウンドの終わりに読む |
| `load_` | `private` | 記録していない編集の量 |
| `files_` / `stale_` / `held_` | `private` | ファイルごとの量、数え直すファイル、公開から記録の終わりまで使うノード |
| `edited_` | `private` | 記録していない編集を持つファイル。エクステントの一覧を数えるかを決める |
| `has_uncounted_` | `private` | 数えたことの無いファイルが`stale_`にあるか。あれば、エクステントの一覧の長さが分からないので、計画を作らずに受け付けない |
| `is_refused_` / `has_refused_edit_` / `has_tried_edits_` / `retry_returning_` / `retry_at_` | `private` | 空きのための書き出しの判定で覚えること。断ったか、`admits_edit()`が断ったか、`kEdits`のラウンドで空かなかったか、記録すると空く場所がこの数になるか、この時刻になるまで書き出さない（数が 0 なら無し） |
| `quiet_` | `private` | `flush_need()`が数え直して`kNone`を返したときの、`returning_count_`と`touched_ecc_blocks()`の和（`returning`）と、`base_`（`base`）。`refresh()`で消す |
| `data_` / `descriptors_` / `overwritten_` / `dirty_files_` / `entry_blocks_` | `private` | `files_`の合計。`entry_blocks_`は、File Entry がある ECC ブロックの番号から、そこに File Entry がある dirty のファイルの数への表 |

**依存関係**: `DirtyLayer` / `SnapshotSource` / `MetadataTree` / `TreeWriter`（`UnrecordedLoad`） / `MetadataCommitter`・`FreeSpaceMap`（functional-design-udf-tree.md） / `FlushPlan`（`plan_file`・`EccDemand`） / `extent_edit`

**設計上の要点**:
- **受け付けるときは、受け付けた量の合計が今の空きに入ることを確かめる**。受け付けた後に、消した場所が空くことを当てにしない。受け付けた後に空きが減ること（BD-R の書き込みの失敗）だけは防げないので、「Flusher」の`can_precede_content()`が扱う。
  消した直後は空きが増えないので、入らない書き込みは`ENOSPC`で断る。その回数を減らすために、空きのための書き出しを始める（後の「空きのための書き出し」）。判定は書き出しを待たず、`write(2)`を待たせない
- **判定は 2 段ある**。新しい内容（書き込み・予約・サイズの変更・新しい名前・大きくなる Extended Attribute ICB）は、`reserve`を残した空きに入り、かつ記録できるときだけ受け付ける（`accepts()`）。
  メタデータを変えるほかの編集（削除・名前の変更・属性と拡張属性の変更）は、記録できるかだけを見る（`admits_edit()`）。`reserve`だけが残るディスクでも、消せるようにするためである。
  どちらも、要る量が増えない編集は、空きが無くても受け付ける
- **記録できるか**（`recorded_need()`）: まだ記録していない変更のすべてを書く場所が、`reserve`を含む今の空き（`base_`）に入るかを見る。書き直すディレクトリの内容を含む。空きが少ないと、ディレクトリの内容は、名前を 1 つ消すだけでも全体を新しい場所へ書き直すためである（functional-design-udf-tree.md「MetadataCommitter」）。
  受け付けた後の記録で足りないと分かると、アンマウントがエラーになり、消したファイルが残る。次の和とする
  - 記録の途中のものが使う ECC ブロックの数（`UnrecordedLoad::recording_ecc_blocks`）。記録の間も、記録の後に空きを読み直すまでの間も、空きにはまだ表れないためである
  - dirty が要る ECC ブロックの数（`needed()`と同じ）
  - メタデータ: 1 ブロックずつ置くもの（新しい File Entry、Extended Attribute ICB の File Entry、エクステントの一覧）の数を`u`、続けて置くもの（ディレクトリの内容と Extended Attribute ICB の内容）のブロック数の和を`p`、それぞれを ECC ブロックに切り上げた数の和を`e`とし、`u + p`が 32 以下なら 1（0 なら 0）、超えれば`⌈u / 32⌉ + e`と`⌈(2(u + p) + 31) / 32⌉`の小さいほう。
    後の値は、続けて置くものが前の ECC ブロックの残りに入らないときに、残りを捨てる分の上限である（`placed_ecc_blocks()`）。
    `WRITE(12)`の数の上限で複数の記録に分かれると、まとめて詰められないことがある。分かれて増える記録の数の見込み`x`（`extra_commits()`）が 0 でなければ、`⌈u / 32⌉ + e + x`とする。
    `x`は、書き直す File Entry がある異なる ECC ブロックの数を`r`として、次のように多めに求める。BD-R は、`r`が 8 を超えれば`⌊r / 8⌋`、超えなければ 0。
    BD-RE は、`r`が 7 を超えれば`⌊r / 7⌋`、超えなければ 0 とし、`⌊(u + p) / 8192⌋`（16 MiB の上限）を足す。7 は、全体が空いた ECC ブロックに書く 1 つを除いた数である。隙間が多いときは、`r`に`⌊(u + p) / 16⌋`（半分以上空いた ECC ブロックへの書き込み）を足し、7 の代わりに 6 を使う。
    隙間に入れる分は、要る場所から引かない。ジャーナルに書けないときは隙間に入れないので、多めに数えておく
  - BD-RE は、メタデータと記録の途中のものの和から、Metadata Partition の空いた ECC ブロックの数を引く。残りがあれば Metadata File を伸ばす。dirty があるか、`extension_overhead()`が 0 でなければ、伸ばす単位の 16 に切り上げる（16 個を先に取られて、ほかが入らなくなるため）。`extension_overhead()`を足す
  - BD-R は、上書きする File Entry がある異なる ECC ブロックの数と、Metadata File を伸ばす分の 3 と、連鎖の Allocation Extent Descriptor の数の見積もりと、LVID の上書きの 2 を足す。上書きする File Entry の数のほかは、記録するものが無ければ足さない
- **書き出しと同じ数え方をする**。別の数え方をすると、受け付けたデータが書き出しで入らないか、入るデータを断る。端数は長さごとの数を長いものから詰めて数え、端数`kTailsPerSpareBlock`（128）個ごとに 1 ECC ブロックを足す。端数を詰めるのは同じラウンドの中だけだからである
- **予約が載る 64 KiB の区切りへの書き込みは数えない**。`fallocate(2)`の後に初めて書くデータを断らないためである。予約は、載る区切りごとに ECC ブロックを 1 つ持つ（`place()`）。
  新しい ECC ブロックへ書くときも、予約の残りを一緒に移すので（「Flusher」）、記録の後に元の ECC ブロックの全体が空く。その間の分は、ラウンドが`reserve`のうち使ってよい量（`round_limit()`）を使い、入らなければ何回かのラウンドに分ける。
  位置がそろわない予約は、1 つの ECC ブロックが 2 つの区切りにまたがり、移しても全体が空かないので、数える。
  編集の手順が内容を載せた区切り（`DirtyLayer::Ranges::covering`）は、予約が載っていても 1 つにつき 1 ECC ブロックを数える。分けて記録できず、元の ECC ブロックが空くのを待てないためである（「Flusher」の`cut_to_fit()`）
- **サイズと領域の編集も、書き込みと同じに数える**（`admits_node()`）。伸ばす操作・ゼロ化・穴あけは、論理ブロックの途中の端にゼロを載せるので、記録済みの内容の書き直しに ECC ブロックが要る。断らずに受け付けると、記録できない dirty ができる
- **エクステントの一覧が File Entry に入らなくなる分を数える**（`descriptor_blocks()`）。記録した後のエクステントの数を、今の数と、書く範囲ごとの「新しく割り当てる ECC ブロックの数 + 2 + 残す予約の数 × 2」と、相乗りさせる端数の 1 の和とする。
  100 個（`kInlineExtents`）までは File Entry に入るので 0 とする。超えれば、1 個 16 バイト（`kDescriptorBytes`）、1 ブロック 2,000 バイト（`kDescriptorBlockBytes`。2,048 バイトから、タグと続きを指す記述の分を引いた切りのよい値）として数え、1 を足す
- **記録すると空く場所は、全体が空く ECC ブロックだけを数える**（`returning_`）。使える空きには足さず、空きのための書き出しを始めるかを決めるのに使う。32 ブロックすべてが空いた ECC ブロックだけが割り当てられるためである。開いたまま消したファイルはノードが木に残るので、閉じるまで数えない。BD-R は消しても場所が戻らないので数えない
- **ラウンドの間は、書いた分を dirty のまま数える**。`base_`は動かさず、dirty 層から外すのと同じロックの中で、外した範囲の分だけ減らす。割り当てたときに減らすと、記録が終わるまで同じデータを 2 回数えるためである。
  dirty として数えない区切りのうち、置いた予約が載るものを新しい ECC ブロックへ移した分は、公開と同じロックの中で減らす（`take_moved()`）。要る量に数えていないので、減らさないと、記録の終わりまで使える空きが多く見えるためである
- **公開から記録の終わりまでは、書いたファイルを公開する前のノードで数える**（`hold_node()`）。公開したノードでは予約だった場所が記録済みになり、予約へ書いた dirty を、場所が要るものとして数えてしまうためである。その間に編集したファイルは、編集した後のノードで数える
- **断るのは、入らず、かつ要る量が増えるときだけである**（`accepts()`）。dirty の上への書き直しと、縮める操作は、空きが無くても受け付ける。増えるかは、Metadata File を伸ばす単位に丸める前の量（`logical_blocks()`）で比べる。丸めた後の量で比べると、1 つずつは増えないと見える操作を重ねて、入らない量を受け付ける
- **空きに余裕がある間は計画を作らない**。1 つのファイルが新しく割り当てる ECC ブロックは、dirty が触れた ECC ブロックと、伸ばすときに書き直す今の末尾の 1 つまでなので、触れた数の 2 倍を超えない。
  エクステントの一覧は、数え済みの量に、触れた ECC ブロック 1 つにつき 3 ブロック（`kDescriptorBlocksPerTouched`）を足した数を超えない。1 つの区切りで増えるエクステントは、2 KiB ごとに予約と書いた部分が入れ替わるときが最も多く、32 個ほどである。一覧の長さが分からない、数えたことの無いファイルがあるときは、計画を作って数える（`has_uncounted_`）
- **メタデータの見積もり**: 記録していない編集を持つノードの数（BD-R では、dirty を持つファイルの数を足す）を`n`、記録していない Extended Attribute ICB の内容が占める ECC ブロックの数を`x`とし、記録していない編集が足す名前の File Identifier Descriptor の長さの和を`b`バイト、エクステントの一覧のブロックの数を`d`とし、新しく書くメタデータを`a = ⌈(2n + ⌊b / 2048⌋ + d) / 32⌉ + x`とする（1 ノードにつき、File Entry と、ディレクトリなら書き直す内容の端数のブロック）。`n`と`d`がどちらも 0 なら 0 とする。
  - BD-RE は、Metadata Partition の空いた ECC ブロックに`a`が入らない分だけを、Metadata File を伸ばす単位の 16 ECC ブロックに切り上げる。dirty を持つだけのファイルは、File Entry を同じ位置に書き直すので`n`に入れない。書き直す Allocation Extent Descriptor は、記録の後に元の場所が空くので、`reserve`で吸収する
  - BD-R は、`a`に、上書きする File Entry がある異なる ECC ブロックの数（上書きのコピーの数。functional-design-disc-layout.md「BD-R」）と、Metadata File を伸ばす分の 3 と、連鎖の Allocation Extent Descriptor の数の見積もり（Metadata File の区間の数 ÷ 100）を足す
- **メタデータだけが増える操作も、使える空きに入らなければ断る**（`admits_load()`）。作る操作・`link`と、Extended Attribute ICB を大きくする`setxattr`である。断らずに受け付けると、メタデータが入らず、先に受け付けたデータまで記録できなくなるためである。要る量が増えなければ（Metadata Partition の空きに収まるときなど）、使える空きが無くても受け付ける
  - 名前の変更で足した名前は見積もりに入る
  - `needed()`は、ディレクトリの内容の全体を書き直す量を数えない。数えると、`statvfs(2)`の空きが名前を変えるたびに動く。`recorded_need()`が、`reserve`を含めた空きと比べる
- **編集を断ったときの書き出し**: `admits_edit()`が断った後（`has_refused_edit_`）は、記録していないものがあれば、下の`g`と`returning_count_`に 1 を足して比べる。記録すれば、書き直したディレクトリの前の場所が空き、数えていた量も減るので、空く場所が無くても、やり直しが通ることがあるためである
- **空きのための書き出し**（`flush_need()`。BD-RE だけ）: 記録すると空く場所を`g`（全体が空く ECC ブロックの数`returning_count_`と、書き直しで空く数`overwritten_`の和）、残りを`room() − needed()`とし、次の表の上から順に決める。

  | 条件 | 結果 |
  |---|---|
  | `g`が 0 | 断ったことを忘れ、`kNone`。書き出しても空かないため |
  | `g`が`retry_returning_`より少なく、`retry_at_`より前 | `kNone`。前に`kAll`で空かなかったので、同じ理由で繰り返さないため |
  | 断っておらず、「`g`が 256（16 MiB。`kEarlyReturning`）以上で、残りが 4,096（256 MiB。`kEarlyRoom`）未満」でもない | `kNone` |
  | `has_tried_edits_`が偽で、`returning_count_`が 256 以上か、断っていて 1 以上 | `kEdits`。削除などの記録だけで空く |
  | ほか | `kAll` |

  256 MiB は、書き出しが場所を空けるまでに書き込みが進む分である。小さくすると断る回数が増える。16 MiB は、少しの場所のために記録を繰り返さない下限である。どちらも`dirty_limit`によらない。
  断っていないときは、先に計画を作らずに調べる。`returning_count_`と`touched_ecc_blocks()`の和が 256 未満か、`has_uncounted_`が偽で`room()`から`most_needed()`を引いた残りが 4,096 以上なら、数え直さずに`kNone`を返す。
  `kAll`で空かなかった後も、1 秒たてば、次の書き込み・編集か、空きが足りずに断ったときに、もう一度書き出す。空かなかった理由が、書き出しの途中に割り込んだ操作のこともあるためである。例えば、書くファイルを選んだ後にファイルが切り詰められて書き直されると、そのファイルを作った編集も、同じディレクトリのほかのファイルの削除も、そのラウンドでは記録できない。次のラウンドでは記録できる。
  数え直して`kNone`を返した後も、その和と`base_`が変わらない間は、数え直さずに`kNone`を返す（`quiet_`）。数え直しは dirty の量に比例する時間がかかるので、小さい書き込みのたびに行わないためである
- **ジャーナルから戻す間は、`reserve`のうちラウンドが使ってよい分も使う**（`kept()`）。前に受け付けたときより空きが少ないことがある（止まる前の記録で Metadata File を伸ばした分や、空きに戻せずに使用中のまま残ったブロックの分）。ラウンドが使える量までなら記録できるので、断る理由が無い
- **Metadata Partition の空きが足りていても、記録が Metadata File を伸ばすことがある**（functional-design-udf-tree.md「BlockPlacer」）。空きを使う前提の見積もりより、伸ばした分だけ Physical Partition を使う。伸ばすのは、使える空きから 256 MiB を引いた残りの中だけである（「Flusher」の`spare_ecc_blocks()`）。
  記録の間に受け付ける書き込みと`fallocate(2)`は、伸ばした分を知らない空きで判定する。それでも入るのは、アンマウントのほかで 1 回に伸ばすのが約 256 ECC ブロックまでで、受け付けるときに残す`reserve`（1,024）と、ラウンドが残す量（514）の差に収まるためである。アンマウントの間は、書き込みが来ない
- **見積もりの誤差はためない**。ラウンドのたびに実際の空きを読み直す。残る誤差は`reserve`で吸収する。受け付けるときは`reserve`の全体を残し、ラウンドは半分から 2 ECC ブロック（`kDescriptorEccBlocks`）を引いた量まで使ってよい（`round_limit()`）。残りは記録に使う。
  ディレクトリの内容の書き直し、上書きのコピー（BD-R）、予約の区切りの移動は、`reserve`を使う
- **ロックの順は、編集のロック、`mutex_`、`File::lock`・`files_lock_`、ジャーナルのロックである**。判定と dirty 層に載せることを 1 回のロックで行うので、同時の`write(2)`が同じ空きを当てにしない。`admits_load()`は判定と公開の間にロックを放すので、その間の`write(2)`が同じ空きを当てにすることがある。編集は編集のロックで 1 つずつになるので、その量は操作 1 つ分までで、`reserve`で吸収する。ディスク I/O と`Turn`の待ちをまたいで持たない（PRD F-20）。
  書き出しのスレッドは、dirty 層から外すときに 1 範囲ずつ取り直す
- **ジャーナルから戻す操作も、普段の操作と同じく判定する**。入らないものを戻すと、アンマウントでの記録が失敗するためである。戻しきれないときの扱いは functional-design-journal.md「当て方」

## FlushPlan（`flush_plan.hpp`）

**説明**: 書き出す範囲と、書き出した後のエクステントの列を決める非メンバ関数。I/O をせず、ロックを持たない。
契機の組み合わせとエクステントの境界の場合分けを、タイミングに依存しない単体テストで網羅するために`Flusher`から分ける。

**インターフェース**:
```cpp
inline constexpr std::uint32_t kMaxCommitWrites = 8;  // 1 回の記録で、メタデータを書く WRITE(12) の数の上限の既定値

enum class FlushTrigger : std::uint8_t {
  kInterval, kDirtyLimit,
  kFreeEdits,  // 空きのため。dirty を持たないノードの編集だけを記録する
  kFreeAll,    // 空きのため。dirty も書く
  kUnmount,
};

// 空きのために要る書き出し（「SpaceAccount」の flush_need()）
enum class SpaceNeed : std::uint8_t {
  kNone,
  kEdits,
  kAll,
};

// 書き出す 1 範囲。offset は 64 KiB の倍数。length は 64 KiB の倍数か、論理的なサイズで切った端数
struct FlushRange {
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

// ディスクに書いた 1 区間（Physical Partition の中のブロック）
struct DataPlacement {
  std::uint64_t file_offset = 0;   // この区間が始まるファイル内オフセット
  std::uint64_t length = 0;        // バイト数
  std::uint32_t first_block = 0;   // Physical Partition の中のブロック番号
  ExtentKind kind = ExtentKind::kRecorded;  // kNotRecorded は、同じ ECC ブロックへ移した、まだ書いていない予約
};

// 相乗りさせる端数 1 つの置き場所
struct TailSlot {
  std::size_t tail = 0;            // 入力の端数の番号
  std::size_t ecc_block = 0;       // 何個目の ECC ブロックか
  std::uint32_t block_offset = 0;  // ECC ブロックの中の論理ブロックの番号
};

// 書き出す範囲のうち、新しく割り当てて書く部分か、予約へ書く部分（first_block があるもの）
struct PlannedRange {
  FlushRange range;
  std::optional<std::uint32_t> first_block;  // Physical Partition の中のブロック番号
  std::vector<ByteRange> kept;               // 範囲の 64 KiB の区切りの中の、まだ書いていない予約（昇順）
};

// 1 ファイルの書き出しの計画。書く範囲と、相乗りさせる端数
struct FilePlan {
  std::vector<PlannedRange> ranges;
  std::optional<FlushRange> tail;
  std::vector<std::uint64_t> moving;  // 新しく割り当てて書く 64 KiB の区切りのうち、割り当て済みの領域が載るものの番号（昇順）
};

// 新しく割り当てる ECC ブロックの数を数える
class EccDemand {
 public:
  void add_blocks(std::uint64_t ecc_blocks) noexcept;
  void add_tail(std::uint64_t length) noexcept;
  void add(const FilePlan& plan) noexcept;
  void add(const EccDemand& other) noexcept;
  void remove(const EccDemand& other) noexcept;
  [[nodiscard]] std::uint64_t ecc_blocks() const noexcept;
  [[nodiscard]] std::uint64_t tails() const noexcept;

 private:
  std::uint64_t blocks_ = 0;
  std::array<std::uint32_t, kLogicalBlocksPerEccBlock + 1> tails_{};
};

[[nodiscard]] FilePlan plan_file(const Node& node, std::span<const ByteRange> dirty,
                                 std::uint64_t dirty_end, const DataArea& area, bool packs_tails,
                                 std::uint32_t max_extents);
[[nodiscard]] std::vector<PlannedRange> split_reserved(std::span<const FlushRange> ranges,
                                                       std::span<const FileExtent> extents,
                                                       const DataArea& area);
[[nodiscard]] FilePlan leading_part(const FilePlan& plan, std::uint64_t ecc_blocks,
                                    std::span<const std::uint64_t> required);
[[nodiscard]] FilePlan move_reserved(const FilePlan& plan, const std::set<std::size_t>& moved);
[[nodiscard]] std::vector<DataPlacement> place_range(const PlannedRange& planned,
                                                     std::span<const DataRun> runs);
[[nodiscard]] std::vector<ByteRange> kept_within(std::span<const ByteRange> kept,
                                                 std::uint64_t begin, std::uint64_t end);
[[nodiscard]] bool has_reservation(std::span<const FileExtent> extents, std::uint64_t begin,
                                   std::uint64_t end) noexcept;
[[nodiscard]] std::vector<FlushRange> flush_ranges(std::span<const ByteRange> dirty,
                                                   std::uint64_t node_size,
                                                   std::uint64_t logical_size,
                                                   bool is_embedded);
[[nodiscard]] std::vector<TailSlot> pack_tails(std::span<const std::uint64_t> tail_lengths);
[[nodiscard]] std::vector<FileExtent> replace_extents(std::span<const FileExtent> extents,
                                                      std::span<const DataPlacement> placement,
                                                      PartitionRef physical,
                                                      std::uint64_t file_size);
[[nodiscard]] bool is_tail(const FlushRange& range) noexcept;
[[nodiscard]] std::optional<FlushRange> take_tail(std::vector<FlushRange>& ranges);
inline constexpr std::uint64_t kMaxExtentLength = 0x3FFFF800;
void append_split(const FileExtent& extent, std::vector<FileExtent>& extents);
[[nodiscard]] std::uint64_t st_blocks_of(std::span<const FileExtent> extents) noexcept;
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `plan_file` | `public` | `node`: 今のノード。`dirty`/`dirty_end`: ファイル全体の dirty の区間と、その末尾。`area`: 予約へ書いてよい位置の範囲。`packs_tails`/`max_extents`: `Flusher::Config`の値 | 書き出しの計画（`FilePlan`）。`flush_ranges()`の範囲を`split_reserved()`で分ける。`packs_tails`が真で、ノードのエクステントの数が`max_extents`の 50% 未満で、最後の端数の 64 KiB の区切りに予約が載らなければ、`tail`に移す。範囲ごとの`kept`と、`moving`を入れる。今のエクステントの数に`kept`の数の 2 倍を足した数が`max_extents`の 50% 以上なら、`kept`を空にする。`Flusher`と`SpaceAccount`が使う | 失敗しない |
| `EccDemand::add_blocks` / `add_tail` | `public` | `ecc_blocks`: 数。`length`: 相乗りさせる端数の長さ | なし（`void`）。数か、端数の論理ブロックの数ごとの個数を足す | 失敗しない |
| `EccDemand::add` / `remove` | `public` | `plan`: 計画。`other`: ほかの`EccDemand` | なし（`void`）。計画のうち予約へ書かない範囲の ECC ブロックの数と端数、または`other`の分を足す・引く | 失敗しない |
| `EccDemand::ecc_blocks` | `public` | なし | 新しく割り当てる ECC ブロックの数。端数は、長いものから、空きが足りるもののうち最も詰まった ECC ブロックへ詰めた数とする | 失敗しない |
| `EccDemand::tails` | `public` | なし | 相乗りさせる端数の個数。`SpaceAccount::needed()`が使う | 失敗しない |
| `flush_ranges` | `public` | `dirty`: ファイル全体の dirty の区間。`node_size`: 今のバージョンのノードのサイズ。`logical_size`: 論理的なサイズ。`is_embedded`: ノードが embedded data か | 書き出す範囲（昇順・重ならない）。`is_embedded`でノードのサイズが 0 でなければ、`[0, node_size)`を含む 64 KiB も範囲に入れる（今の内容をエクステントへ移すため）。区間を 64 KiB 境界へ広げてつなぎ、`logical_size`で切る。`logical_size`が`node_size`より大きく、`node_size`が論理ブロックの倍数でなく、範囲のどれかが`node_size`より後ろにあれば、`node_size`を含む 64 KiB も範囲に入れる。最後の範囲が 64 KiB の倍数でなく 64 KiB を超えるときは、64 KiB の倍数の部分と端数の 2 つに分ける（端数は常に 64 KiB 未満） | 失敗しない |
| `is_tail` | `public` | `range`: 範囲 | 長さが 64 KiB の倍数でない（ファイルの末尾の端数） | 失敗しない |
| `take_tail` | `public` | `ranges`: `flush_ranges()`が返した範囲 | 最後の範囲が端数なら、それを`ranges`から外して返す。そうでなければ`std::nullopt`（`ranges`は変えない） | 失敗しない |
| `pack_tails` | `public` | `tail_lengths`: 相乗りさせる端数の長さ（どれも 64 KiB 未満） | 端数ごとの置き場所。長いものから順に、論理ブロック単位へ切り上げた長さで、入る最初の ECC ブロックへ詰める（入らなければ ECC ブロックを足す） | 失敗しない |
| `replace_extents` | `public` | `extents`: 今のエクステントの列。`placement`: 書いた区間。`physical`: Physical Partition の Partition Reference Number。`file_size`: 書いた後のサイズ | 書いた後のエクステントの列。embedded data のファイルは`extents`を空にして渡す。書いた区間を論理ブロックの倍数へ切り上げた長さで、重なる今のエクステントを切り、書いた区間を`DataPlacement::kind`の種別のエクステントとして入れる。`file_size`より後ろの今のエクステント（`KEEP_SIZE`で予約した種別 1）も残す。今のエクステントの終わりと書いた範囲の間の穴は`kNotAllocated`にする。位置が続く同じ種別のエクステントはつなぎ、最大エクステント長（`0x3FFF_F800`）を超えるものは分ける。最後のエクステントは、`file_size`、残した今のエクステントの終わり、種別 1 の書いた区間の終わりのうち最も大きいもので終わる | 失敗しない |
| `split_reserved` | `public` | `ranges`: 書き出す範囲の列（`offset`は 64 KiB の倍数）。`extents`: 今のエクステントの列。`area`: 予約へ書いてよい位置の範囲（`MetadataCommitter::data_area()`） | 範囲ごとに、64 KiB の区切りを`reserved_block()`で分け、隣り合う区切りで、どちらも予約でないか、予約の位置が続くものをつないだ列（昇順）。範囲をまたいではつながない | 失敗しない |
| `leading_part` | `public` | `plan`: 計画。`ecc_blocks`: 新しく割り当ててよい ECC ブロックの数。`required`: 必ず入れる 64 KiB の区切りの番号（昇順） | 計画の一部。`required`の区切り（端数を含む）を先に取り、残りで、予約へ書く範囲と`moving`の区切りを先頭から取る。予約へ書く範囲は数えない。割り当てが尽きたら、後ろの区切りは`required`だけを入れる。どちらでもない区切りは入れない。`required`が`ecc_blocks`に入らなければ空の計画 | 失敗しない |
| `move_reserved` | `public` | `plan`: 計画。`moved`: 新しい場所に書く範囲（`FilePlan::ranges`の番号） | 指した範囲を、予約へ書く範囲から新しく割り当てる範囲に替えた計画。その 64 KiB の区切りの番号を`moving`に足す（昇順） | 失敗しない（確保の失敗を除く） |
| `has_region` | `-`（匿名名前空間） | `extents`: エクステントの列。`begin`/`end`: 範囲 | 範囲に、種別 0・1 のエクステントが載るか | 失敗しない |
| `add_moving` | `-`（匿名名前空間） | `range`: 新しく割り当てて書く範囲。`extents`: 同上。`moving`: 積み先 | なし（`void`）。範囲の 64 KiB の区切りのうち、`has_region()`が真のものの番号を積む | 失敗しない |
| `is_listed` | `-`（匿名名前空間） | `parts`: 区切りの番号（昇順）。`offset`: ファイル内の位置 | 位置の区切りが`parts`にあるか | 失敗しない |
| `required_ecc_blocks` | `-`（匿名名前空間） | `plan`・`required`: `leading_part()`と同じ | 計画の新しく割り当てる区切りと端数のうち、`required`にあるものの数 | 失敗しない |
| `admits_piece` / `PieceBudget` | `-`（匿名名前空間） | `planned`: 範囲。`budget`: 残りの ECC ブロックの数と、まだ尽きていないか | 区切り 1 つを入れてよいか。新しく割り当てる区切りなら残りを 1 減らす。1 度尽きたら、後はどの区切りも偽 | 失敗しない |
| `append_piece` | `-`（匿名名前空間） | `planned`: 範囲。`offset`: 区切りの先頭。`part`: 積み先の計画 | なし（`void`）。区切り 1 つを積む。同じ範囲の前の区切りに続くならつなぐ | 失敗しない |
| `place_range` | `public` | `planned`: 範囲。`runs`: 書く run（合わせて範囲の ECC ブロックの数） | 書いた後の位置（昇順）。`kept`でない部分を種別 0 とする。`kept`の部分は、予約へ直接書くときは入れず（今のエクステントが残る）、新しい run へ書くときは、同じ run の続きの位置の種別 1 とする | 失敗しない |
| `kept_within` | `public` | `kept`: まだ書いていない予約（昇順）。`begin`/`end`: 範囲 | 範囲に重なる部分（昇順） | 失敗しない |
| `has_reservation` | `public` | `extents`: エクステントの列。`begin`/`end`: 範囲 | 範囲に種別 1 のエクステントが載るか | 失敗しない |
| `kept_reservations` | `-`（匿名名前空間） | `range`: 書き出す範囲。`extents`: エクステントの列。`written`: dirty をつないだ区間の列 | 範囲を 64 KiB 境界へ広げた中の種別 1 の部分から、論理ブロックへ広げた dirty を除いたもの | 失敗しない |
| `split_range` | `-`（匿名名前空間） | `range`: 書き出す範囲。`joined`/`area`: `reserved_block()`と同じ | 1 つの範囲を分けた列（`split_reserved()`が範囲ごとに使う） | 失敗しない |
| `add_unwritten` | `-`（匿名名前空間） | `reserved`: 予約の範囲。`written`: 同上。`kept`: 積み先 | なし（`void`）。予約の範囲から、論理ブロックへ広げた dirty を除いた部分を積む | 失敗しない |
| `place_run` | `-`（匿名名前空間） | `planned`: 範囲。`run`: 書く run。`begin`: run の先頭に置くファイルの中の位置。`placed`: 積み先 | なし（`void`）。run に置く部分を積む（`place_range()`が使う） | 失敗しない |
| `add_placement` | `-`（匿名名前空間） | `origin`: run の先頭の位置。`part`: 区間。`kind`: 種別。`placed`: 積み先 | なし（`void`）。区間が空でなければ、run の先頭からの距離だけ進めたブロックに置いて積む | 失敗しない |
| `extents_from` | `-`（匿名名前空間） | `extents`: エクステントの列。`offset`: 位置 | `offset`より後ろで終わる最初のエクステントから後ろの列 | 失敗しない |
| `block_end` | `-`（匿名名前空間） | `offset`: 位置 | 64 KiB の境界へ切り上げた位置 | 失敗しない |
| `tail_blocks` | `-`（匿名名前空間） | `length`: 端数の長さ | 論理ブロックの数（切り上げ） | 失敗しない |
| `pack_into` | `-`（匿名名前空間） | `room`: 空いている論理ブロックの数ごとの、端数を置いた ECC ブロックの個数。`free`: 詰める先の空き。`size`/`left`: 端数の論理ブロックの数と、残りの個数 | 詰めた個数。`room`を詰めた後の個数にする | 失敗しない |
| `is_next` | `-`（匿名名前空間） | `planned`: 最後の部分。`block`: 次の区切りの予約の位置 | どちらも予約でないか、予約の位置が続くか | 失敗しない |
| `reserved_block` | `-`（匿名名前空間） | `offset`: 64 KiB の区切りの先頭。`joined`: 位置の続くエクステントをつないだ列（`push_joined()`）。`area`: 同上 | 区切り全体（サイズから 64 KiB の境界までを含む）が 1 つの種別 1 のエクステントに載り、そのエクステントが Physical Partition にあり、区切りの先頭が ECC ブロックの先頭で、ブロックが Physical Partition の中にあれば、先頭のブロック番号 | 当てはまらなければ`std::nullopt` |
| `kMaxExtentLength` | `public` | - | 最大エクステント長（`0x3FFF_F800`。論理ブロックの倍数で 30 ビットに入る最大の長さ） | - |
| `blocks_` / `tails_`（`EccDemand`） | `private` | - | 64 KiB 単位で割り当てる数、端数の論理ブロックの数（1〜32）ごとの個数 | - |
| `Interval` | `-`（匿名名前空間） | - | ファイルの中の区間（`begin`・`end`。`end`は含まない） | - |
| `merged_intervals` | `-`（匿名名前空間） | `dirty`: dirty の区間（昇順） | 接するものと重なるものをつないだ区間の列 | 失敗しない |
| `add_blocks`（FlushPlan） | `-`（匿名名前空間） | `interval`: 区間。`blocks`: 積み先 | なし（`void`）。区間に重なる 64 KiB の番号を積む | 失敗しない |
| `part_of` | `-`（匿名名前空間） | `extent`: 今のエクステント。`begin`/`end`: ファイルの中の位置 | その部分のエクステント。位置を切った分だけ進める。`kNotAllocated`は位置を持たないので進めない | 失敗しない |
| `keep_unwritten` | `-`（匿名名前空間） | `extent`: 今のエクステント。`placement`: 書いた区間（昇順）。`kept`: 積み先 | なし（`void`）。書いた範囲の外の部分を`part_of()`で切り出して積む | 失敗しない |
| `continues` | `-`（匿名名前空間） | `previous`/`next`: 並ぶ 2 つのエクステント | 種類が同じで、前の長さが論理ブロックの倍数で、種別 0・1 なら位置も続くとき`true` | 失敗しない |
| `push_joined` | `-`（匿名名前空間） | `joined`: 積み先。`extent`: 足すエクステント | なし（`void`）。前に続けられればつなぎ、続けられなければ足す | 失敗しない |
| `append_split` | `public` | `extent`: エクステント。`extents`: 積み先 | なし（`void`）。最大エクステント長で分けて積む（`extent_edit`も使う） | 失敗しない |
| `st_blocks_of` | `public` | `extents`: エクステントの列 | `InodeAttr::blocks`（512 バイト単位）。種別 0 と種別 1 の長さの和を 512 で切り上げる（マウントで求める値と同じ。`Flusher`と`FileEditor`が使う） | 失敗しない |

**設計上の要点**:
- **書き出しは、ファイル内オフセットの 64 KiB 境界に揃えた範囲を単位にする**。新しい位置は ECC ブロック境界から割り当てるので、ファイル内の 64 KiB が ECC ブロック 1 つに対応し、
  ファイルの途中を書き換えても、書き換える ECC ブロックの外を読み直して書く必要が無い（PRD F-25「ECC ブロック(64 KiB)境界に整列した単位」、F-27 の CoW）
- **ファイルを伸ばすときに今の末尾を含む 64 KiB を書き直す**のは、今の最後のエクステントの長さが論理ブロックの倍数でないと、そのエクステントが最後でなくなったときに
  「最後の Allocation Descriptor だけが端数を持ちうる」（PRD F-25）に反するためである。書き直す範囲の、今の末尾より後ろは`read_file()`がゼロで埋める
- **相乗りさせるのはファイルの末尾の端数だけで、同じラウンドの中だけである**（PRD F-25）。`Flusher`は、エクステント数が`max_extents`の 50% 未満のファイルの端数を`pack_tails()`に渡す。
  相乗りさせた端数は、置き場所の論理ブロックから始まる種別 0 のエクステントになる
- **予約へ書いてよい位置かを、エクステントの値だけで信用しない**（`DataArea`）。種別 1 のエクステントはディスクの内容から来ることがあり、Physical Partition の外を指しうるためである
- **予約の一部だけに書いたとき、残りは種別 1 のまま残す**（`kept`）。種別 0 にすると、後でその部分に書くときに予約として扱えず、空きが無ければ断ることになるためである。
  残すとエクステントが増えるので、上限の 50% に近づくファイルでは残さず、書いていない部分も種別 0 にする
- **予約が載る区切りの端数は相乗りさせない**。予約の残りを同じ ECC ブロックへ移し、元の ECC ブロックの全体を空けるためである
- **書いた区間は種別 0（記録済み）にする**。穴（`kNotAllocated`）は媒体を消費しない。`LogicalBlocksRecorded`と`st_blocks`は書いた後のエクステントの列から求める

## FlushSelection（`flush_selection.hpp`）

**説明**: 書き出しのスレッドが、写した状態から、次の契機・眠る期限・書くファイル・記録するノードと`NamespaceChange`を決める非メンバ関数。I/O をせず、ロックを持たない。
状態の組み合わせを、タイミングとディスクに依存しない単体テストで網羅するために`Flusher`から分ける。状態を写すのは`Flusher`で（「Flusher」の`ready_trigger`・`next_deadline`・`files_for`・`select_edits`）、写す場所とロックは「Flusher」が決める。

**インターフェース**:

```cpp
using FlushClock = std::chrono::steady_clock;

// 次の契機を決めるための状態の写し
struct TriggerState {
  bool is_finishing = false;
  std::optional<FlushTrigger> retry;
  bool may_retry = true;
  bool is_half_full = false;
  SpaceNeed space_need = SpaceNeed::kNone;
  std::optional<FlushClock::time_point> oldest;
  FlushClock::time_point now;
  std::chrono::seconds flush_interval{0};
  bool has_draining = false;
  std::set<FlushTrigger> stalled;
};

// 眠る期限を決めるための状態の写し
struct WakeState {
  bool may_retry = true;
  std::optional<FlushClock::time_point> retry_after;
  std::optional<FlushClock::time_point> postponed_until;
  std::optional<FlushClock::time_point> oldest;
  std::vector<FlushClock::time_point> times;
  FlushClock::time_point interval_started;
  std::chrono::seconds flush_interval{0};
  std::set<FlushTrigger> stalled;
};

// 書くファイルを選ぶための状態の写し
struct FileChoiceState {
  FlushTrigger trigger = FlushTrigger::kInterval;
  std::vector<Ino> requested;
  std::vector<Ino> dropped;
  std::vector<Ino> unrecorded;
  std::vector<DirtyLayer::DirtyFile> files;
  bool is_half_full = false;
  std::set<Ino> unwritable;
  FlushClock::time_point now;
  std::chrono::seconds flush_interval{0};
  std::uint32_t max_files_per_round = 0;
  std::vector<NamespaceChange> changes;
  std::map<Ino, NodeLoad> loads;
  WriteLimits limits;
};

// このラウンドで書くファイル（選んだ順）と、データを次のラウンドに回すファイル
struct FileChoice {
  std::vector<Ino> chosen;
  std::vector<Ino> deferred;
};

// 記録するノードと NamespaceChange を選ぶための状態の写し
struct EditChoiceState {
  std::set<Ino> written;
  std::vector<Ino> unrecorded;
  std::vector<NamespaceChange> changes;
  std::map<Ino, FlushClock::time_point> edited_since;
  std::set<Ino> present;
  std::set<Ino> dirty;
  std::uint32_t max_files_per_round = 0;
  std::map<Ino, NodeLoad> loads;
  WriteLimits limits;
};

// 記録するノードと NamespaceChange の通し番号と、記録を次のラウンドに回すノード
struct EditChoice {
  std::vector<Ino> inos;
  std::vector<std::uint64_t> changes;
  std::vector<Ino> left;
  CommitWrites writes;
};

[[nodiscard]] std::optional<FlushTrigger> choose_trigger(const TriggerState& state);
[[nodiscard]] std::optional<FlushClock::time_point> wake_deadline(const WakeState& state);
[[nodiscard]] FileChoice choose_files(const FileChoiceState& state);
[[nodiscard]] EditChoice choose_edits(const EditChoiceState& state);
```

**型一覧**:

| 型・メンバ変数 | 意味 |
|---|---|
| `TriggerState` | 次の契機を決める状態。`is_finishing`: `finish()`を呼んだ。`retry`: 失敗したので待たずに書き直す契機。`may_retry`: 失敗の後の待ちが終わった（断る間は偽）。`is_half_full`: `Flusher::is_half_full()`の結果。`space_need`: 空きのために要る書き出し。`oldest`: 最も古い dirty データか記録していない編集の時刻。`now`: 今の時刻。`flush_interval`: 設定。`has_draining`: `kDirtyLimit`か`kFreeAll`で持ち越したファイルがある。`stalled`: 状態が変わるまで選ばない契機 |
| `WakeState` | 眠る期限を決める状態。`may_retry`/`oldest`/`flush_interval`/`stalled`: 同上。`retry_after`: 失敗の後に書き直す時刻（断る間は無い）。`postponed_until`: 後に回したファイルを書き直す時刻のうち最も早いもの。`interval_started`: 最後の`kInterval`のラウンドの開始時刻。`times`: dirty データと記録していない編集の時刻 |
| `FileChoiceState` | 書くファイルを選ぶ状態。`trigger`: 契機。`requested`: 持ち越したファイル。`dropped`: 書いた範囲を捨てたファイル。`unrecorded`: 記録していない編集を持つ inode 番号。`files`: dirty を持つファイル。`is_half_full`: `Flusher::is_half_full()`の結果。`unwritable`: 選ばないファイル（アンマウントで書き出せないと分かったもの。`kUnmount`のほかでは、後に回したものも）。`now`/`flush_interval`: 今の時刻と設定。`max_files_per_round`: そのラウンドの上限（`files_limit()`）。`changes`: 記録していない`NamespaceChange`。`loads`: ファイルごとの、記録に要るもの（`TreeWriter::node_load()`）。`limits`: `WRITE(12)`の数の上限と、数えるのに使う空き（`write_limits()`） |
| `FileChoice` | このラウンドで書くファイル（`chosen`。選んだ順）と、データを次のラウンドに回すファイル（`deferred`。上限を超えたもの） |
| `EditChoiceState` | 記録するノードと`NamespaceChange`を選ぶ状態。`written`: このラウンドで書いたファイル。`unrecorded`: 同上。`changes`: 記録していない`NamespaceChange`（積んだ順）。`edited_since`: ファイルごとの最も古い記録していない編集の時刻。`present`: 今のバージョンにあるノード。`dirty`: dirty を持ち、中身を書くまで記録しないノード（このラウンドで書いたファイルと、中身を待たずに記録してよいノードを除く。「Flusher」の`select_edits`）。`max_files_per_round`・`loads`・`limits`: `FileChoiceState`と同じ |
| `EditChoice` | 記録するノード（`inos`）、記録する`NamespaceChange`の通し番号（`changes`）、記録を次のラウンドに回すノード（`left`）、選んだものの`WRITE(12)`の数（`writes`） |
| `EditPick`（匿名名前空間） | `choose_edits()`が選んでいる途中の状態。`choice`: 選んだもの。`chosen`: 選んだノードの集合（書いたファイルを含む）。`unwritten`: 選んだ書いていないノードの数。`load`: 選んだものの`WRITE(12)`の数（「CommitLoad」）。`has_unwritten_writes`: 書いていないものが、`WRITE(12)`の数を増やしたか、上限を超えて足されたか。`blocked`: 選ばなかった`NamespaceChange`が関わるノード（`add_touched()`）。`unchosen`: 選ばなかった`NamespaceChange` |

**関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `choose_trigger` | `-`（非メンバ） | `state`: 次の契機を決める状態 | いま行える契機。優先順は`kUnmount`（`is_finishing`。`stalled`によらない）・`retry`（同じく`stalled`によらない）・`kFreeEdits`（`space_need`が`kEdits`）と`kFreeAll`（同じく`kAll`）・`kDirtyLimit`（`is_half_full`）・`kInterval`（`oldest`から`flush_interval`たった）・`kDirtyLimit`（`has_draining`）。`may_retry`が偽なら`kUnmount`と`retry`のほかは返さない。`stalled`にある契機は飛ばし、優先順の次の契機を選ぶ。どれも無ければ`std::nullopt` | 失敗しない |
| `wake_deadline` | `-`（非メンバ） | `state`: 眠る期限を決める状態 | 眠る期限。`may_retry`が偽なら`retry_after`（無ければ知らせだけを待つ）。`stalled`に`kInterval`があれば、`times`に`flush_interval`を足した時刻のうち`interval_started`より後で最も早いもの（無ければ`std::nullopt`。知らせだけを待つ）。そうでなければ`oldest`に`flush_interval`を足した時刻（`oldest`が無ければ`std::nullopt`）。`may_retry`が真なら、これと`postponed_until`の早いほう | 失敗しない |
| `interval_deadline` | `-`（匿名名前空間） | `state`: 同上 | `wake_deadline()`のうち、dirty と編集の時刻から決まる期限 | 失敗しない |
| `choose_files` | `-`（非メンバ） | `state`: 書くファイルを選ぶ状態 | 書くファイル（`FileChoice`）。`files`を`since`の古い順に並べ、`dropped`のファイルを契機によらず先に、続けて`matching_files()`で契機に合うファイルを選ぶ。`dropped`を先に選ぶのは、ほかのファイルの契機が続く間も、保留した編集に応答できるようにするためである。選ぶ順に、`max_files_per_round`個までで、`WRITE(12)`の数の上限に入るもの（`CommitLoad::add()`）を`chosen`にし、残りを`deferred`にする。最初の 1 ファイルは上限を超えても選ぶ | 失敗しない |
| `choose_edits` | `-`（非メンバ） | `state`: 記録するノードと`NamespaceChange`を選ぶ状態 | 記録するもの（`EditChoice`）。`written`のファイルはすべて選ぶ（`choose_files()`が`max_files_per_round`個までにしている）。書いていないものは、単独の列と`NamespaceChange`の列を古い順に混ぜて、書いたファイルの数によらず`max_files_per_round`個まで、かつ書いたファイルを含めた`WRITE(12)`の数が上限に入る間だけ選ぶ（`take_writes()`）。上限に入らない書いていないものは、それまでに`WRITE(12)`の数を増やしたものが無ければ、1 つだけ超えても選ぶ（書いたファイルが上限まで続いても、ほかの編集の記録を止めないため）。単独の列は、`unrecorded`のうちどの`NamespaceChange`の`edits`のディレクトリ・`members`・`removed`にも無いノードで、`edited_since`の古い順（無いものは最後）に並べる。`NamespaceChange`の列は積んだ順で、時刻は`NamespaceChange::made`。`NamespaceChange`は`pick_or_leave()`で選ぶ。選ばなかったものがあっても、同じノードに関わらない後のものは選ぶ（「設計上の要点」）。`dirty`にあり、`written`に無いノードは単独でも選ばない（ゼロを書かないまま伸びたサイズを記録しないため）。選ばなかったノードと、選ばなかった`NamespaceChange`の`members`と`edits`のディレクトリを`left`に入れる。最後に、選んだものの`WRITE(12)`の数を`writes`に入れる | 失敗しない |
| `matches` | `-`（匿名名前空間） | `state`: 書くファイルを選ぶ状態。`file`: dirty を持つファイル | `file`が契機に合うか。`kInterval`は`since`から`flush_interval`たったか、`unrecorded`にある、`kDirtyLimit`は`is_half_full`か`requested`にある、`kFreeEdits`は常に偽、`kFreeAll`と`kUnmount`は常に真 | 失敗しない |
| `matching_files` | `-`（匿名名前空間） | `state`: 同上。`files`: dirty を持つファイル（`since`の古い順） | `unwritable`に無く`matches()`が真のファイルの inode 番号（`files`の順） | 失敗しない |
| `dropped_files` | `-`（匿名名前空間） | `files`: dirty を持つファイル（`since`の古い順）。`dropped`: 書いた範囲を捨てたファイル | `files`のうち`dropped`にあるものの inode 番号（`files`の順） | 失敗しない |
| `pick_change` | `-`（匿名名前空間） | `state`: 記録するノードと`NamespaceChange`を選ぶ状態。`change`: `NamespaceChange`。`unrecorded`: `state.unrecorded`の集合。`pick`: 選んでいる途中の状態 | `NamespaceChange`を選んだか。`members`のうち`present`にあり、まだ選んでおらず、`unrecorded`にあるもの（作ったファイルの File Entry だけを先に記録した後の`NamespaceChange`では、そのファイルは数えない）に`dirty`のものがあるか、その数が残りの枠に入らないか、`take_writes()`が偽なら選ばない。選んだら`members`と通し番号を積む | 失敗しない |
| `pick_single` | `-`（匿名名前空間） | `state`: 同上。`ino`: 単独の列のノード。`pick`: 同上 | なし（`void`）。枠が残り、`dirty`に無く、`take_writes()`が真なら選ぶ。そうでなければ`left`に入れる | 失敗しない |
| `take_writes` | `-`（匿名名前空間） | `inos`: 足そうとするノード。`change`: 足そうとする`NamespaceChange`（単独の列のノードなら`nullptr`）。`pick`: 選んでいる途中の状態 | 足してよいか。`CommitLoad::add()`で足す。足せなくても、書いていないものがまだ`WRITE(12)`の数を増やしておらず、上限を超えて足したことも無ければ、`force()`で足す | 失敗しない（確保の失敗を除く） |
| `add_touched` | `-`（匿名名前空間） | `change`: `NamespaceChange`。`touched`: 積み先 | なし（`void`）。`edits`のディレクトリ・`members`・`removed`を足す | 失敗しない（確保の失敗を除く） |
| `pick_or_leave` | `-`（匿名名前空間） | `state`/`change`/`unrecorded`/`pick`: `pick_change`と同じ | なし（`void`）。`add_touched()`のノードが`pick.blocked`にあるか、`pick_change()`で選べなければ、そのノードを`pick.blocked`に、`change`を`pick.unchosen`に入れる | 失敗しない（確保の失敗を除く） |
| `pick_in_order` | `-`（匿名名前空間） | `state`: 同上。`singles`: 単独の列。`edited_since`: `state.edited_since`に、編集の時刻を知らない`unrecorded`のノードを最も新しい時刻として足したもの。`unrecorded`/`pick`: 同上 | なし（`void`）。単独の列と`NamespaceChange`の列を、編集の時刻と`NamespaceChange`の時刻の古い順に混ぜて、`pick_single()`・`pick_or_leave()`で選ぶ | 失敗しない |
| `grouped_inos` | `-`（匿名名前空間） | `changes`: 記録していない`NamespaceChange` | `NamespaceChange`の`edits`のディレクトリ・`members`・`removed`の集合（単独の列から除く） | 失敗しない |
| `left_inos` | `-`（匿名名前空間） | `changes`: 選ばなかった`NamespaceChange` | `NamespaceChange`の`edits`のディレクトリと`members`の集合。このラウンドで選んだノードでも、後の`NamespaceChange`が残る間は記録していない編集を持つので`left`に入れる | 失敗しない |
| `contains` | `-`（匿名名前空間） | `inos`: inode 番号の列。`ino`: 探すもの | `inos`に`ino`があるか | 失敗しない |

**依存関係**: `FlushTrigger`（「FlushPlan」） / `DirtyLayer`（`DirtyFile`） / `NamespaceChange`・`EntryEdit`・`NodeLoad`（「TreeWriter」） / `CommitLoad`・`WriteLimits`・`CommitWrites`（「CommitLoad」）

**設計上の要点**:
- **選ばなかった`NamespaceChange`より後のものも、同じノードに関わらなければ選ぶ**。ノードごとに行った順は変わらない。先のものを選べないと後のすべてを残す形にすると、1 つのディレクトリへの変更が何回もの記録に分かれ、そのたびに内容の全体を新しい場所へ書き直す。空きが少ないと、受け付けた変更を記録しきれない

## FlushFailures（`flush_failures.hpp`）

**説明**: 書き出しに失敗した後に、すぐ書き直すか・待つか・変更する操作を断るかを決める状態と、まだ記録できていないファイルを持つ。`Flusher`が持つ。I/O をせず、ロックを持たない。
失敗の組み合わせを、タイミングとディスクに依存しない単体テストで網羅するために`Flusher`から分ける。

**責務**:
- 書き込みの失敗を、ラウンドを単位に数える
- 空き不足などの後に、次に書き出してよい時刻を持つ
- 後に回したファイルと、その期限を持つ
- 失敗したファイルが、すべて記録できたかを判定する（エラー状態）

**インターフェース**:
```cpp
class FlushFailures {
 public:
  using Clock = std::chrono::steady_clock;

  explicit FlushFailures(std::chrono::seconds interval) noexcept;

  // どのスレッドからも読んでよい
  [[nodiscard]] bool has_failed() const noexcept;
  [[nodiscard]] bool refuses_changes() const noexcept;

  // 以下は書き出しのスレッドだけが呼ぶ
  [[nodiscard]] bool refuses_waiting() const noexcept;
  void begin_round() noexcept;
  void on_write_failure(FlushTrigger trigger) noexcept;
  void give_up() noexcept;
  void on_no_space(Clock::time_point now) noexcept;
  void on_unreadable_metadata(Clock::time_point now) noexcept;
  void on_recorded() noexcept;
  void add_failed(std::span<const Ino> inos, Clock::time_point now);
  void postpone(Ino ino, Clock::time_point now);
  void settle(const std::map<Ino, Clock::time_point>& unrecorded);
  void set_postponed_over_limit(bool is_over) noexcept;
  [[nodiscard]] std::optional<FlushTrigger> retry() const noexcept;
  [[nodiscard]] bool may_flush(Clock::time_point now) const noexcept;
  [[nodiscard]] std::optional<Clock::time_point> retry_after() const noexcept;
  [[nodiscard]] bool expire_postponed(Clock::time_point now);
  [[nodiscard]] std::set<Ino> postponed() const;
  [[nodiscard]] std::optional<Clock::time_point> next_postponed() const;

 private:
  std::chrono::seconds interval_;
  std::atomic<bool> has_failed_{false};
  std::atomic<bool> refuses_changes_{false};
  bool has_write_failure_ = false;
  bool is_metadata_unreadable_ = false;
  bool is_postponed_over_limit_ = false;
  std::optional<FlushTrigger> retry_;
  std::optional<Clock::time_point> retry_after_;
  std::map<Ino, Clock::time_point> failed_;
  std::map<Ino, Clock::time_point> postponed_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FlushFailures()`（コンストラクタ） | `public explicit` | `interval`: 待つ長さ（`flush_interval`） | - | - |
| `has_failed` | `public` | なし | エラー状態か。失敗した内容がまだ記録できていないか、変更する操作を断っている | 失敗しない |
| `refuses_changes` | `public` | なし | 変更する操作を断るか。一度真になれば、そのマウントの間は変わらない | 失敗しない |
| `refuses_waiting` | `public` | なし | 応答を待つ`write(2)`を断るか。変更する操作を断っているか、メタデータを読めずに待っているか、後に回した dirty だけで上限を超える | 失敗しない |
| `begin_round` | `public` | なし | なし（`void`）。`retry()`を無くす。ラウンドの始めに呼ぶ | 失敗しない |
| `on_write_failure` | `public` | `trigger`: 失敗したラウンドの契機 | なし（`void`）。1 回目なら`retry()`を`trigger`にする。記録に成功しないまま 2 回目なら`give_up()`する | 失敗しない |
| `give_up` | `public` | なし | なし（`void`）。変更する操作を断る状態にし、`retry()`と`retry_after()`を無くす | 失敗しない |
| `on_no_space` | `public` | `now`: 今の時刻 | なし（`void`）。`now`から`interval`後まで待つ。断る状態なら何もしない | 失敗しない |
| `on_unreadable_metadata` | `public` | `now`: 今の時刻 | なし（`void`）。`on_no_space()`と同じに待ち、待つ間は応答を待つ`write(2)`を断る | 失敗しない |
| `on_recorded` | `public` | なし | なし（`void`）。書き込みの失敗の数と待ちを消す。変更する操作を断る状態は変えない | 失敗しない |
| `add_failed` | `public` | `inos`: 記録できなかったファイル。`now`: 今の時刻 | なし（`void`）。失敗したファイルと時刻を足す（あれば新しい時刻にする）。`has_failed()`は真になる | 失敗しない（確保の失敗を除く） |
| `postpone` | `public` | `ino`: ファイル。`now`: 今の時刻 | なし（`void`）。`now`から`interval`後まで、そのファイルを後に回す | 失敗しない（同上） |
| `settle` | `public` | `unrecorded`: inode ごとの、最も古い記録していない変更の時刻 | なし（`void`）。失敗したファイルのうち、記録していない変更が無いか、最も古いものが失敗より後のものを除く。無くなれば、断る状態でない限り`has_failed()`を偽にする。記録していない変更の無いファイルの後回しも除く | 失敗しない |
| `set_postponed_over_limit` | `public` | `is_over`: 後に回した dirty だけで上限を超えるか | なし（`void`） | 失敗しない |
| `retry` | `public` | なし | 待たずに書き直す契機。無ければ`std::nullopt` | 失敗しない |
| `may_flush` | `public` | `now`: 今の時刻 | アンマウントのほかの契機で書き出してよいか。断る状態なら偽、待つ時刻が来ていなければ偽 | 失敗しない |
| `retry_after` | `public` | なし | 次に書き出してよい時刻。待っていないか、断る状態なら`std::nullopt` | 失敗しない |
| `expire_postponed` | `public` | `now`: 今の時刻 | 期限の過ぎた後回しを除き、除いたものがあったか。`next_trigger()`が、契機を選ぶ前に毎回呼ぶ | 失敗しない |
| `postponed` | `public` | なし | 後に回しているファイル | 失敗しない（確保の失敗を除く） |
| `next_postponed` | `public` | なし | 後に回した期限のうち最も早いもの。無ければ`std::nullopt` | 失敗しない |
| `is_recorded` | `-`（匿名名前空間） | `unrecorded`: `settle()`と同じ。`ino`/`failed_at`: 失敗したファイルと時刻 | 失敗した時までの変更が、すべて記録済みか | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `interval_` | `private` | 待つ長さ |
| `has_failed_` / `refuses_changes_` | `private` | `has_failed()`・`refuses_changes()`の値。要求を処理するスレッドも読むので`std::atomic` |
| `has_write_failure_` | `private` | 書き込みに失敗し、その後まだ記録に成功していないか |
| `is_metadata_unreadable_` / `is_postponed_over_limit_` | `private` | 応答を待つ`write(2)`を断る理由 |
| `retry_` / `retry_after_` | `private` | 書き直す契機と、次に書き出してよい時刻 |
| `failed_` / `postponed_` | `private` | 失敗したファイルと失敗した時刻、後に回したファイルと期限 |

**依存関係**: `FlushTrigger`（「FlushPlan」）

**設計上の要点**:
- **失敗したファイルは時刻と組にして持つ**。書き続けられるファイルは、いつも新しい dirty を持つ。dirty が無くなるまで待つと、失敗した内容が記録できてもエラー状態が解けない
- **期限の過ぎた後回しは`expire_postponed()`だけが除く**。書くファイルを選んでから眠る期限を決めるまでの間に期限が過ぎても、残っていれば`next_postponed()`が返すので、書き出しのスレッドはすぐに起きる。起きたら除いて契機を選び直すので、除かれないまま待たずに回り続けることも、気づかずに眠り続けることも無い

## CommitLoad（`commit_load.hpp`）

**説明**: 選んだ変更を 1 回で記録するときの、メタデータを書く`WRITE(12)`の数を数える（「Flusher」の「1 回の記録の上限」）。`choose_files()`・`choose_edits()`が、変更を 1 つずつ足して上限に入るかを確かめるのに使う。数えないアンマウントでは、`Flusher`が`changed_list_blocks()`で新しく置く量を見込む。I/O をせず、ロックを持たない。

**インターフェース**:

```cpp
[[nodiscard]] std::uint32_t changed_list_blocks(std::uint32_t all, std::uint32_t edits,
                                                bool rewrites_lists) noexcept;

// 1 回の記録で、全体が空いた ECC ブロックに置いてよいブロックの数（16 MiB）
inline constexpr std::uint64_t kMaxFreshBlocks = 8192;

// 1 回の記録の上限と、数えるのに使う空き
struct WriteLimits {
  std::uint32_t max_writes = std::numeric_limits<std::uint32_t>::max();
  std::uint32_t run_ecc_blocks = 1;  // 1 つの WRITE(12) で書く ECC ブロックの数の上限
  PlacementSpace space;
  bool counts_new = false;      // 新しく置くものも数えるか（BD-RE）
  bool rewrites_lists = false;  // ディレクトリの内容の全体を書き直すか
};

// 1 回の記録の WRITE(12) の数。Space Bitmap と LVID は数えない
struct CommitWrites {
  std::size_t rewrites = 0;        // 書き換える File Entry がある ECC ブロック
  std::size_t gap_writes = 0;      // 半分以上空いた ECC ブロック
  std::uint64_t fresh_blocks = 0;  // 全体が空いた ECC ブロックに置くブロックの数
  std::size_t fresh_ranges = 0;    // それを書く範囲の数の見込み。大きなディレクトリを変えるなら 1 まで

  [[nodiscard]] std::size_t total() const noexcept;
};

// 選んだ変更を 1 回で記録するときの、WRITE(12) の数を数える。`limits` と `loads` は、この
// オブジェクトより長く生きる必要がある。
class CommitLoad {
 public:
  CommitLoad(const WriteLimits& limits, const std::map<Ino, NodeLoad>& loads,
             std::span<const NamespaceChange> changes);

  // ノードと NamespaceChange を足す。上限を超えるなら足さずに偽を返す
  [[nodiscard]] bool add(std::span<const Ino> nodes, const NamespaceChange* change);
  // 上限を超えても足す
  void force(std::span<const Ino> nodes, const NamespaceChange* change);
  [[nodiscard]] const CommitWrites& writes() const noexcept;

 private:
  // 続けて置く `blocks` ブロック。`node` の File Entry か、それが指すもの
  struct Item {
    std::uint32_t blocks = 0;
    Ino node = 0;
  };

  struct Placed {
    BlockPlacer placer;
    std::uint64_t fresh_blocks = 0;
  };

  // 足した後の状態
  struct Growth {
    std::set<std::uint64_t> rewritten;
    std::set<std::uint64_t> first;
    std::vector<Item> items;
    std::vector<Ino> nodes;
    std::map<Ino, std::uint32_t> list_edits;
    bool has_large_list = false;
    Placed placed;
    CommitWrites writes;
  };

  [[nodiscard]] bool is_unlimited() const noexcept;
  [[nodiscard]] bool is_full_for(const Growth& growth) const;
  [[nodiscard]] Growth grown_by(std::span<const Ino> nodes, const NamespaceChange* change) const;
  void add_node(Growth& growth, Ino node) const;
  void add_list(Growth& growth, Ino directory) const;
  [[nodiscard]] bool is_large_list(Ino directory) const;
  void add_first(Growth& growth, Ino directory) const;
  void place(Growth& growth) const;
  void place_items(Growth& growth, std::span<const Item> items) const;
  void accept(Growth growth);
  [[nodiscard]] std::uint32_t list_blocks_after(Ino directory, std::uint32_t edits) const;
  [[nodiscard]] std::vector<std::uint64_t> owners_of(
      Ino node, const std::set<std::uint64_t>& rewritten) const;
  [[nodiscard]] BlockPlacer placer_for(std::span<const EccBatch> order, bool has_large_list) const;
  [[nodiscard]] bool fits(const CommitWrites& after) const noexcept;

  const WriteLimits& limits_;
  const std::map<Ino, NodeLoad>& loads_;
  std::shared_ptr<const PlacementSpace> space_;
  FreshRanges fresh_;
  std::map<Ino, std::set<Ino>> parents_;  // エントリを持つディレクトリ
  std::set<Ino> nodes_;
  std::map<Ino, std::uint32_t> list_edits_;  // ディレクトリごとの、変えるエントリの数
  bool has_large_list_ = false;              // 内容が隙間に収まらないディレクトリを変えるか
  std::set<std::uint64_t> rewritten_;
  std::set<std::uint64_t> first_;
  std::vector<Item> items_;
  Placed placed_;
  CommitWrites writes_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `changed_list_blocks` | `public`（非メンバ関数） | `all`: ディレクトリの内容の全体のブロックの数。`edits`: 変えるエントリの数。`rewrites_lists`: 内容の全体を書き直すか | 書くディレクトリの内容のブロックの数。`edits`が 0 なら 0、全体を書き直すなら`all`、そうでなければ`2 × edits + 1`（`all`を超えない）。変わるブロックは、エントリ 1 つにつき、消す所と足す所の 2 つまでと見込む | 失敗しない |
| `CommitWrites::total` | `public` | なし | `rewrites`・`gap_writes`・`fresh_ranges`の和 | 失敗しない |
| コンストラクタ | `public` | `limits`: 上限と空き。`loads`: ノードごとの、記録に要るもの。`changes`: 記録していない`NamespaceChange` | -。`changes`から、エントリを持つディレクトリ（`parents_`）を作る | 失敗しない（確保の失敗を除く） |
| `add` | `public` | `nodes`: 足すノード。`change`: 足す`NamespaceChange`（無ければ`nullptr`） | 足したか。上限を超えるなら足さずに偽。上限が無ければ（`kUnmount`）数えずに真 | 失敗しない（同上） |
| `force` | `public` | 同上 | なし（`void`）。上限を超えても足す。上限が無ければ何もしない | 失敗しない（同上） |
| `writes` | `public` | なし | 今までに足したものの`WRITE(12)`の数 | 失敗しない |
| `is_unlimited` | `private` | なし | `max_writes`が`std::uint32_t`の最大値か | 失敗しない |
| `is_full_for` | `private` | `growth`: 足した後の状態 | 置いてみるまでもなく入らないか。すでに上限に達していて、書き換える File Entry の`WRITE(12)`が増えるなら真。変更が多く残るときに、1 つずつ置いてみる時間を抑える | 失敗しない（同上） |
| `grown_by` | `private` | `nodes`/`change`: 同上 | 足した後の状態（`Growth`）。`change`があれば、`edits`のディレクトリと、変えるエントリの数も足し、`first`があれば`add_first`する | 失敗しない（同上） |
| `add_node` | `private` | `growth`: 足す先。`node`: ノード | なし（`void`）。まだ足していなければ、File Entry がある ECC ブロックと、新しく置くもの（`NodeLoad::pieces`）を足す | 失敗しない（同上） |
| `add_list` | `private` | `growth`: 足す先。`directory`: ディレクトリ | なし（`void`）。変えるエントリを 1 つ増やし、それで増えるディレクトリの内容のブロックを足す。全体を書き直すなら続くブロックとして、そうでなければ 1 ブロックずつ足す | 失敗しない（同上） |
| `add_first` | `private` | `growth`: 足す先。`directory`: 先に書き換えるディレクトリ | なし（`void`）。その File Entry がある ECC ブロックを、先に書くものに入れる。File Entry がまだ無ければ、それを木に入れる File Entry がある ECC ブロックを入れる | 失敗しない（同上） |
| `list_blocks_after` | `private` | `directory`: ディレクトリ。`edits`: 変えるエントリの数 | 書くディレクトリの内容のブロックの数（`changed_list_blocks()`）。`loads`に無ければ 0 | 失敗しない |
| `place` / `place_items` | `private` | `growth`: 足した後の状態。`items`: 置くもの | なし（`void`）。`BlockPlacer`で置いてみて、`WRITE(12)`の数を求める。`fresh_ranges`は`FreshRanges::count_for()`で求める。大きなディレクトリを変えるなら、`fresh_ranges`を 1 までにする。書き換える ECC ブロックが変わらなければ足した分だけを置き、変われば初めから置き直す。`counts_new`が偽なら新しく置くものを数えない | 失敗しない（同上） |
| `owners_of` | `private` | `node`: ノード。`rewritten`: 書き換える ECC ブロック | `node`に置くものを指す、書き換える File Entry がある ECC ブロック。`node`の File Entry がまだ無ければ、エントリを持つディレクトリへたどる。たどったノードは 2 度たどらない（記録していない変更をまとめると、作ったディレクトリの親子が入れ替わって循環することがある） | 失敗しない（同上） |
| `placer_for` | `private` | `order`: 書き換える ECC ブロックを書く順番。`has_large_list`: 大きなディレクトリを変えるか | `BlockPlacer`。半分以上空いた ECC ブロックへの`WRITE(12)`の数の上限は`max_writes`で、大きなディレクトリを変えるなら、`max_writes`から`order`の数と 1 を引いた残り | 失敗しない（同上） |
| `is_large_list` | `private` | `directory`: ディレクトリ | 内容の全体が、`max_writes × 16`ブロック（半分だけ空いた ECC ブロックを上限まで使ったときに入る量）を超えるか | 失敗しない |
| `accept` | `private` | `growth`: 足した後の状態 | なし（`void`）。今の状態にする | 失敗しない（同上） |
| `fits` | `private` | `after`: 足した後の数 | `WRITE(12)`の数と、全体が空いた ECC ブロックに置く量の、どちらも、上限までか足す前から増えないか | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `WriteLimits::max_writes` / `run_ecc_blocks` / `space` | `public` | `WRITE(12)`の数の上限、1 つの`WRITE(12)`で書く ECC ブロックの数の上限、数えるのに使う空き（`MetadataCommitter::placement_space()`） |
| `WriteLimits::counts_new` / `rewrites_lists` | `public` | 新しく置くものも数えるか（BD-RE）、ディレクトリの内容の全体を書き直すか（`MetadataCommitter::rewrites_whole_lists()`） |
| `CommitWrites::rewrites` / `gap_writes` / `fresh_blocks` / `fresh_ranges` | `public` | 書き換える File Entry がある ECC ブロックの`WRITE(12)`の数、半分以上空いた ECC ブロックの`WRITE(12)`の数、全体が空いた ECC ブロックに置くブロックの数、それを書く範囲の数の見込み（`FreshRanges::count_for()`。大きなディレクトリを変えるなら 1 まで） |
| `limits_` / `loads_` | `private` | コンストラクタの引数（参照） |
| `space_` | `private` | `WriteLimits::space`のコピー。`BlockPlacer`が共有する |
| `fresh_` | `private` | 全体が空いた ECC ブロックの続く範囲（`WriteLimits::space`から作る） |
| `parents_` | `private` | ノードから、そのエントリを持つディレクトリ |
| `nodes_` / `list_edits_` | `private` | 足したノード、ディレクトリごとの変えるエントリの数 |
| `has_large_list_` | `private` | 大きなディレクトリを変えるか（`is_large_list()`） |
| `rewritten_` / `first_` | `private` | 書き換える ECC ブロック、そのうち先に書くもの |
| `items_` | `private` | 新しく置くもの（足した順）。`Item::blocks`は続けて置くブロックの数、`node`はそれを指す（またはそれ自身が File Entry である）ノード |
| `placed_` / `writes_` | `private` | 置いてみた後の`BlockPlacer`と全体が空いた ECC ブロックに置く量（`Placed`）、`WRITE(12)`の数 |

**依存関係**: `BlockPlacer`・`write_order()`・`PlacementSpace`・`FreshRanges`（functional-design-udf-tree.md「BlockPlacer」） / `NamespaceChange`・`NodeLoad`（「TreeWriter」）

**設計上の要点**:
- **大きなディレクトリを変えるときは、全体が空いた ECC ブロックに書く 1 つを残して、半分以上空いた ECC ブロックを使う**（`placer_for()`）。残さないと、半分以上空いた ECC ブロックで上限を使い切った後は、新しいメタデータが 1 ブロックでも増える変更が入らず、多くのエントリを変えたときに何回もの記録に分かれ、そのたびに内容を書き直す。ほかの変更では残さない。残すと、少しのメタデータのたびに全体が空いた ECC ブロックを使い、隙間が増える
- **大きなディレクトリを変えるときは、全体が空いた ECC ブロックの範囲がいくつに離れていても 1 と数える**（`place()`）。変えるエントリがディスクの内容のどのブロックにあるかを選ぶときには知らないので、書く量を多く見込む（`list_blocks_after()`）。範囲ごとに数えると、実際には 1 つの範囲に収まる変更でも上限に達し、何回もの記録に分かれる。続けて書いて`SYNCHRONIZE CACHE`を 1 回だけ出すので、範囲が増えても待つのは場所を移る時間だけである
- **上限を超えていても、数を増やさない変更は入れる**。書き換える ECC ブロックが増えず、その空いたブロックに新しいメタデータも入る変更は、記録の時間を延ばさないためである

## extent_edit（`extent_edit.hpp`）

**説明**: エクステントの列を編集し、調べるための非メンバ関数。`FileEditor`が編集に、`FileSystem`と`Flusher`が領域を持たないバイト数を数えるのに、`TreeWriter`と`SpaceAccount`がどのエクステントも占めなくなったブロックを求めるのに使う。I/O をせず、ロックを持たない。
エクステントの境界の場合分けを、ファイルシステムの状態に依存しない単体テストで網羅するために`FileEditor`から分ける。

**インターフェース**:
```cpp
struct ByteRange {
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

[[nodiscard]] std::uint64_t covered_end(std::span<const FileExtent> extents) noexcept;
[[nodiscard]] std::vector<FileExtent> cut_extents(std::span<const FileExtent> extents,
                                                  std::uint64_t size);
[[nodiscard]] std::vector<FileExtent> extend_last_to_block(std::span<const FileExtent> extents);
[[nodiscard]] std::vector<FileExtent> set_hole(std::span<const FileExtent> extents,
                                               std::uint64_t begin, std::uint64_t end);
[[nodiscard]] std::vector<ByteRange> holes_in(std::span<const FileExtent> extents,
                                              std::uint64_t begin, std::uint64_t end);
[[nodiscard]] std::vector<FileExtent> place_extents(std::span<const FileExtent> extents,
                                                    std::span<const FileExtent> placed);
[[nodiscard]] std::uint64_t unplaced_bytes(std::span<const FileExtent> extents,
                                           std::span<const ByteRange> ranges) noexcept;
[[nodiscard]] std::uint64_t unplaced_in(const Node& node, std::span<const ByteRange> ranges);
[[nodiscard]] std::vector<FileExtent> extents_of(const Node* node);
[[nodiscard]] std::vector<BlockRange> released_blocks(std::span<const FileExtent> before,
                                                      std::span<const FileExtent> after,
                                                      PartitionRef physical);
```

**非メンバ関数一覧**:

列を返す関数はどれも、隣り合う種別 2 をつなぎ、最大エクステント長を超えるものを`append_split()`で分ける。
切った位置より後ろの種別 0・1 のエクステントは、切った分の論理ブロックだけ位置を進める。

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `covered_end` | `public` | `extents`: エクステントの列 | 最後のエクステントの終わり。空なら 0 | 失敗しない |
| `cut_extents` | `public` | `extents`: 同上。`size`: 縮めた後のサイズ | `size`より後ろを除いた列。`size`をまたぐエクステントは`size`で切る | 失敗しない |
| `extend_last_to_block` | `public` | `extents`: 同上 | 最後のエクステントを論理ブロックの境界まで伸ばした列。空ならそのまま | 失敗しない |
| `set_hole` | `public` | `extents`: 同上。`begin`/`end`: 穴にする範囲 | 範囲を種別 2 にした列。列が範囲の終わりまで覆わなければ、覆っていない部分も種別 2 で足す | 失敗しない |
| `holes_in` | `public` | `extents`: 同上。`begin`/`end`: 調べる範囲 | 範囲の中の種別 2 の部分と、列が覆っていない部分の列（昇順） | 失敗しない |
| `place_extents` | `public` | `extents`: 同上。`placed`: 置くエクステント（昇順・重ならない） | `placed`が覆う範囲の今のエクステントを置き換え、間のすき間を種別 2 で埋めた列。今の列と`placed`を前から 1 回たどって組み立てる（`keep_before()`・`drop_before()`）ので、エクステントの数に比例する時間で終わる | 失敗しない |
| `unplaced_bytes` | `public` | `extents`: 同上。`ranges`: 調べる範囲（重ならない） | `ranges`のうち、種別 0・1 のエクステントに重ならないバイト数。範囲ごとに、最初に重なるエクステントを二分探索で引く | 失敗しない |
| `unplaced_in` | `public` | `node`: 対象ノード。`ranges`: 調べる範囲 | `ranges`のうち、ノードの中身が領域を持たないバイト数（`unplaced_bytes()`）。embedded data は、先頭から実体の長さまでを領域を持つとみなす | 失敗しない |
| `extents_of` | `public` | `node`: ノード（`nullptr`でもよい） | エクステントの列。ノードが無いか、エクステントの列を持たなければ空 | 失敗しない |
| `occupied_spans` | `-`（匿名名前空間） | `extents`: エクステントの列。`physical`: Physical Partition の Partition Reference Number | 種別 0・1 で Physical Partition にあるエクステントが占めるブロックの区間を、先頭の昇順に並べ、接するものと重なるものをつないだ列 | 失敗しない |
| `BlockSpan` | `-`（匿名名前空間） | - | Physical Partition のブロックの区間（`first`・`end`。`end`は含まない） | - |
| `released_blocks` | `public` | `before`/`after`: 前と後のエクステントの列。`physical`: 同上（`MetadataCommitter::physical_reference()`） | `before`の種別 0 と種別 1 のエクステントが占める Physical Partition のブロックのうち、`after`のどのエクステントも占めないものの範囲の列。`occupied_spans()`で作った 2 つの列の差で求める。費用はエクステントの数で決まり、ファイルの大きさによらない | 失敗しない |
| `end_of` | `-`（匿名名前空間） | `extent`: エクステント | ファイル内の終わり | 失敗しない |
| `hole` | `-`（匿名名前空間） | `begin`/`end`: 範囲 | その範囲の種別 2 のエクステント | 失敗しない |
| `split_at`（extent_edit） | `-`（匿名名前空間） | `extents`: 列。`offset`: 分ける位置 | `offset`を途中に含むエクステントを 2 つに分けた列（`head_of()`・`tail_of()`） | 失敗しない |
| `head_of` / `tail_of` | `-`（匿名名前空間） | `extent`: エクステント。`offset`: 途中の位置 | `offset`より前の部分・`offset`から後ろの部分。後ろの部分は、種別 0・1 なら前の部分の論理ブロックだけ位置を進める | 失敗しない |
| `keep_before` | `-`（匿名名前空間） | `extents`: 今の列の写し。`index`: 次に見る要素。`offset`: 位置。`result`: 積み先 | 次に見る要素。`offset`より前にある要素を`result`へ積む。`offset`をまたぐ要素は前の部分を積み、写しの要素を後ろの部分にする | 失敗しない |
| `drop_before` | `-`（匿名名前空間） | `extents`・`index`・`offset`: `keep_before`と同じ | 次に見る要素。`offset`より前にある要素を飛ばす。`offset`をまたぐ要素は、写しの要素を後ろの部分にする | 失敗しない |
| `normalized` | `-`（匿名名前空間） | `extents`: 列 | 上に書いた整理（種別 2 をつなぐ・分ける）をした列 | 失敗しない |

**依存関係**: `FlushPlan`（`append_split`） / `Node`

## FileEditor

**説明**: ノードの許可・所有者・日時の変更と、通常のファイルのサイズの変更（`setattr`）と、領域の操作（`fallocate(2)`）を、RAM 上のバージョンと dirty 層に反映する (PRD F-31)。
ディスクへは書かない。編集したバージョンは`DirtyLayer::edit()`で、区間の変更と一緒に公開し、書き出しのスレッドの次のラウンドが記録する (PRD F-25)。読み書きできるマウントのときだけ`main()`が作り、`FuseAdapter`が呼ぶ。

**責務**:
- 編集のロックを持って、今のバージョンのノードと dirty 層から編集後のノードを作り、公開する
- `fallocate`の予約が使える空きに入るかを確かめ、割り当てた ECC ブロックのうち使わなかったブロックを次の記録で空きに戻すよう`TreeWriter`へ渡す
- `fallocate`の呼び出し回数と要求バイト数を統計に足す

**インターフェース**:
```cpp
// attr_change.hpp（FileEditor と journal_format が使う）
struct AttrChange {
  std::optional<std::uint64_t> size;
  std::optional<std::uint32_t> mode;
  std::optional<std::uint32_t> uid;
  std::optional<std::uint32_t> gid;
  std::optional<FileTime> access;
  std::optional<FileTime> modify;
};

enum class FallocateMode : std::uint8_t {
  kReserve, kReserveKeepSize, kPunchHole, kZeroRange, kZeroRangeKeepSize,
  kUnsupported,
};

class FileEditor {
 public:
  FileEditor(SnapshotSource& source, DirtyLayer& dirty, TreeWriter& writer,
             MetadataCommitter& committer, SpaceAccount& space, FileSystem& filesystem,
             Statistics& statistics, std::uint32_t max_extents) noexcept;

  [[nodiscard]] Result<InodeAttr> set_attributes(Ino ino, const AttrChange& change);
  [[nodiscard]] Result<void> allocate(Ino ino, FallocateMode mode, std::uint64_t offset,
                                      std::uint64_t length);

 private:
  struct Draft {
    InodeAttr attr;
    std::vector<FileExtent> extents;
    std::uint64_t size = 0;
    std::vector<DirtyLayer::DirtyStep> steps;
    std::vector<ByteRange> reserved;  // 予約する穴
    std::vector<DataRun> runs;
    std::vector<BlockRange> unused;
    std::optional<FileTime> access;
    std::optional<FileTime> modify;
    std::optional<FileTime> attribute;
    std::optional<std::shared_ptr<const ExtendedAttributeSpaces>> spaces;
  };

  [[nodiscard]] Result<Draft> draft_of(Ino ino, const Node& node, bool is_resize);
  static void cover_tail(Draft& draft, std::uint64_t recorded);
  [[nodiscard]] Result<void> check_growth(const Draft& draft, std::uint64_t length) const;
  [[nodiscard]] Result<void> resize(Draft& draft, std::uint64_t size) const;
  [[nodiscard]] Result<void> grow(Draft& draft, std::uint64_t size) const;
  static void prepare_tail(Draft& draft);
  [[nodiscard]] Result<void> reserve(Draft& draft, std::uint64_t begin, std::uint64_t end) const;
  [[nodiscard]] Result<void> reserve_write_once(std::uint64_t begin, std::uint64_t end) const;
  static void zero(Draft& draft, std::uint64_t begin, std::uint64_t end);
  [[nodiscard]] Result<void> apply_mode(Draft& draft, FallocateMode mode, std::uint64_t offset,
                                        std::uint64_t length);
  [[nodiscard]] Result<void> apply_allocate(Draft& draft, FallocateMode mode, std::uint64_t offset,
                                            std::uint64_t length);
  void publish(const EditGuard& edits, const SpaceAccount::Change& change, const Snapshot& snap,
               Ino ino, const Node& node, Draft& draft, bool has_content,
               const ChangeRecord& record);
  [[nodiscard]] Result<void> admit(const SpaceAccount::Change& change, Ino ino, const Node& node,
                                   Draft& draft);
  [[nodiscard]] Result<void> admit_or_recount(const SpaceAccount::Change& change, Ino ino,
                                              const Node& node, Draft& draft);
  [[nodiscard]] Result<void> admit_attributes(const EditGuard& edits,
                                              const SpaceAccount::Change& change, const Node& node,
                                              const Draft& draft);
  [[nodiscard]] static Result<void> sync_acl(const Node& node, std::uint32_t mode, Draft& draft);

  SnapshotSource& source_;
  DirtyLayer& dirty_;
  TreeWriter& writer_;
  MetadataCommitter& committer_;
  SpaceAccount& space_;
  FileSystem& fs_;
  Statistics& statistics_;
  std::uint32_t max_extents_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FileEditor()`（コンストラクタ） | `public` | `source`: バージョンの保持者。`dirty`: dirty 層。`writer`: 公開と記録。`committer`: 媒体の種類と空きの検査。`space`: 使える空きと予約の割り当て。`filesystem`: 属性の読み出し。`statistics`: 統計。`max_extents`: 1 ファイルのエクステント数の上限（`main()`は`kMaxExtentsPerFile`を渡す） | - | - |
| `set_attributes` | `public` | `ino`: 対象。`change`: 変える項目 | 変えた後の属性（`FileSystem::getattr()`）。編集のロックを持って`draft_of()`で下書きを作り、`size`なら`resize()`してアクセス・更新・属性変更日時を今にし、`mode`なら許可（下位 9 ビット）を変え、Access ACL を持てば`sync_acl()`で ACL を合わせ、`uid`/`gid`なら所有者とグループを変えて属性変更日時を今にし、`access`/`modify`ならその日時を変えて属性変更日時を今にして、`change`のアクセス日時・更新日時を下書きで決めた値にした属性の変更のレコードを作り、`SpaceAccount::Change`を持って、`size`を変えるか、embedded data のファイルなら`admit()`し（embedded data のファイルは、属性だけの変更でも内容を dirty 層へ移すので、書く場所が要る）、ほかは`admit_attributes()`してから`publish()`する。属性はロックを放してから読む | 対象が無い（`kNotFound`）。`draft_of()`・`resize()`・`sync_acl()`・`admit()`・`admit_attributes()`の`Error` |
| `allocate` | `public` | `ino`: 対象。`mode`: 操作。`offset`/`length`: 範囲 | なし（`Result<void>`）。最初に統計の`fallocate_calls`に 1、`fallocate_bytes`に`length`を足す。範囲を確かめてから、編集のロックを持って`draft_of()`で下書きを作り、`apply_allocate()`する。追記型（BD-R）の予約（`is_reservation()`）でサイズが変わらなければ、公開せずに成功を返す。ほかは、`SpaceAccount::Change`を持って`admit()`し、アクセス・更新・属性変更日時を今にして、領域の操作のレコード（追記型の予約なら、サイズを変える属性の変更のレコード）とともに`publish()`する。`admit()`が失敗したら、`SpaceAccount::touch()`でそのファイルを今のノードで数え直させ、`admit()`が空きに戻した run を`TreeWriter::add_allocated()`で積む（間の記録が使用中と書いたビットを、次の記録で空きと書くため） | `length`が 0 か、範囲の終わりが 64 ビットを超える（`kInvalidOption`）。対象が無い（`kNotFound`）。`draft_of()`・`apply_allocate()`・`admit()`の`Error` |
| `draft_of` | `private` | `ino`: 対象。`node`: 今のノード。`is_resize`: サイズかエクステントを変えるか | 下書き（`Draft`）。通常のファイルのほかは、種類によらず、属性だけを変える下書き。通常のファイルは、サイズを「ノードのサイズと dirty 範囲の末尾の大きいほう」にする。エクステントの列を持てばそれを下書きにし、`cover_tail()`する。列の終わりが論理ブロックの途中で下書きのサイズより前なら`extend_last_to_block()`する。列がサイズまで覆わなければ、`check_growth()`を通してから`set_hole()`でサイズまで種別 2 を足す。エクステントの列を持たなければ（通常のファイルは embedded data かエクステントの列を持つ）、内容を`kFill`の手順に積んで`[0, サイズ)`の種別 2 を下書きのエクステントにする | `is_resize`で、ディレクトリ（`kIsDirectory`）か、通常のファイルでもディレクトリでもない（`kPermissionDenied`）。`check_growth()`の`Error` |
| `sync_acl` | `private static` | `node`: 今のノード。`mode`: 新しい許可。`draft`: 下書き | なし（`Result<void>`）。ノードの`collect_xattrs()`に`kAccessAclName`があれば、`parse_acl()`した ACL を`with_permission_bits()`で直し、`with_xattr()`（`attribute_room()`を渡す）で入れた空間を`Draft::spaces`に入れる。無ければ何もしない | `parse_acl()`・`with_xattr()`の`Error` |
| `cover_tail` | `private static` | `draft`: 下書き。`recorded`: ノードのサイズ | なし（`void`）。ノードのサイズが論理ブロックの途中で下書きのサイズより前なら、そこから境界（下書きのサイズを超えない）までのゼロを`kFill`の手順に積む | 失敗しない |
| `check_growth` | `private` | `draft`: 下書き。`length`: 足す種別 2 の長さ | なし（`Result<void>`）。今の数と`length`を最大エクステント長で割った数（切り上げ）の和が`max_extents`以下か。エクステントの列を作る前に確かめ、作りきれない数の要素を作らないため | 超える（`kNoSpace`） |
| `grow` | `private` | `draft`: 下書き。`size`: 新しいサイズ | なし（`Result<void>`）。`size`が今のサイズより大きいときだけ`resize()`する | `resize()`の`Error` |
| `resize` | `private` | `draft`: 下書き。`size`: 新しいサイズ | なし（`Result<void>`）。伸ばすなら先に`check_growth()`で、足す種別 2 のエクステントの数を確かめる。縮めるなら、`size`から後ろの dirty を捨てる手順を積み、`cut_extents()`する。伸ばすなら`prepare_tail()`し、列が`size`まで覆わなければ`set_hole()`で種別 2 を足す | `check_growth()`の`Error` |
| `prepare_tail` | `private static` | `draft`: 下書き | なし（`void`）。今のサイズが論理ブロックの倍数でなければ、サイズから論理ブロックの境界まで、区間の無い部分にゼロを載せる手順（`kFill`）を積む。列の終わりが論理ブロックの倍数でなければ`extend_last_to_block()`する（最後でなくなるエクステントの長さを論理ブロックの倍数にするため） | 失敗しない |
| `reserve_write_once` | `private` | `begin`/`end`: 予約する範囲 | なし（`Result<void>`）。範囲を論理ブロックの境界へ広げた長さを ECC ブロック単位へ切り上げたブロック数が`MetadataCommitter::free_blocks()`以下であることを確かめる。何も割り当てず、エクステントも足さない | 足りない（`kNoSpace`） |
| `reserve` | `private` | `draft`: 下書き。`begin`/`end`: 予約する範囲 | なし（`Result<void>`）。`end`を論理ブロックの境界へ切り上げた位置が列の終わりより後ろなら`prepare_tail()`する。追記型（BD-R）は、ここで`reserve_write_once()`で頼まれた範囲の容量の検査だけをし、エクステントを足さない（サイズの内側の穴は元から種別 2 で、サイズの後ろに種別 2 を置くと File Tail の規則に反するため。予約の数は持たない。PRD F-31）。BD-RE は、列の終わりから範囲の終わりまでの長さを`check_growth()`で確かめ、範囲を論理ブロックの境界へ広げ、下書きのサイズより後ろから始まるなら先頭をサイズ（境界へ切り上げた位置）まで広げて、`holes_in()`の穴を`Draft::reserved`に入れる（割り当てるのは`admit()`） | `reserve_write_once()`・`check_growth()`の`Error` |
| `admit` | `private` | `change`: 持っている使える空きのロック。`ino`/`node`: 対象と今のノード。`draft`: 下書き | なし（`Result<void>`）。`Draft::reserved`があれば`SpaceAccount::place()`で割り当て、エクステントを`place_extents()`で下書きに入れ、run と使わないブロックを下書きに入れる。下書きのエクステントとサイズを入れたノードと、`finished_steps()`の手順と、割り当てた ECC ブロックの数で、使える空きに入るか（`SpaceAccount::admits_node()`）を確かめる | `place()`の`Error`。割り当てた後のエクステントの数が`max_extents`を超える、使える空きに入らない（どちらも`kNoSpace`。run を空きに戻す） |
| `admit_or_recount` | `private` | `admit()`と同じ | `admit()`の結果。断ったら`SpaceAccount::touch()`し、そのファイルの量を次の判定で数え直させる | `admit()`の`Error` |
| `admit_attributes` | `private` | `edits`/`change`: 持っているロック。`node`: 今のノード。`draft`: 下書き | なし（`Result<void>`）。下書きの Extended Attributes Space を入れたノードの`TreeWriter::load_after()`を`SpaceAccount::admits_edit()`に問う | 入らない（`kNoSpace`） |
| `zero` | `private static` | `draft`: 下書き。`begin`/`end`: ゼロにする範囲 | なし（`void`）。範囲の中の論理ブロックに揃った部分を`set_hole()`で種別 2 にしてその dirty を捨てる手順を積み、揃わない端はゼロを書く手順を積む。揃った部分が無ければ、範囲全体にゼロを書く手順を積む | 失敗しない |
| `apply_allocate` | `private` | `draft`: 下書き。`mode`/`offset`/`length`: 操作と範囲 | なし（`Result<void>`）。`apply_mode()`の後に、エクステントの数が`max_extents`以下かを確かめる | `apply_mode()`の`Error`。エクステントの数が`max_extents`を超える（`kNoSpace`） |
| `apply_mode` | `private` | `draft`: 下書き。`mode`/`offset`/`length`: 操作と範囲 | なし（`Result<void>`）。`kReserve`は`grow()`してから`reserve()`、`kReserveKeepSize`は`reserve()`だけ、`kPunchHole`と`kZeroRangeKeepSize`はサイズまでの範囲を`zero()`、`kZeroRange`は`grow()`してから`zero()` | 各手順の`Error`。`kUnsupported`（`kNotSupported`） |
| `publish` | `private` | `edits`: 持っている編集のロック。`change`: 持っている使える空きのロック。`snap`: 今のバージョン。`ino`/`node`: 対象と今のノード。`draft`: 下書き。`has_content`: エクステントとサイズを変えるか（通常のファイル）。`record`: 変更のログのレコード | なし（`void`）。`finished_steps()`で手順を仕上げ、`dirty_.modified_of()`の書いた時刻を 3 つの日時へ入れてから、下書きの日時を入れる。`has_content`なら、サイズ・エクステントの列・`st_blocks_of()`を入れる。`Draft::spaces`があれば拡張属性をそれにする。ICB の位置・子などは今のノードのまま差し替えた次のバージョン（`with_nodes()`）を作り、`add_abandoned()`し、そのファイルに dirty があれば`DirtyLayer::since_of()`の時刻で`TreeWriter::date_back()`し、`add_unused()`・`add_allocated()`し、`SpaceAccount`の`replace()`・`add_unused()`をしてから、`DirtyLayer::edit()`に手順・次のバージョン・入れた書いた時刻・`record`を渡して公開する | 失敗しない（エクステントの数は`check_growth()`と`apply_allocate()`が先に確かめる） |
| `finished_steps` | `-`（匿名名前空間） | `steps`: 積んだ手順。`size`: 編集後のサイズ | `content`を持たない`kZero`・`kFill`の範囲をサイズで切り、`kFill`にはゼロの`content`を入れ、空になったものを除いた手順の列 | 失敗しない |
| `kPermissionBits` | `-`（匿名名前空間） | - | `chmod`で変える許可のビット（`0777`） | - |
| `now_file_time` | `-`（匿名名前空間） | なし | 今の時刻（マイクロ秒に切り捨て） | 失敗しない |
| `failure` | `-`（匿名名前空間） | `code`/`detail`: 種類と説明 | `Error` | 失敗しない |
| `is_reservation` | `-`（匿名名前空間） | `mode`: 操作 | `kReserve`か`kReserveKeepSize`か | 失敗しない |
| `needs_space` | `-`（匿名名前空間） | `change`: 変える項目。`node`: 今のノード | `set_attributes()`で`admit()`を通すか。`size`を変えるか、通常のファイルが embedded data を持てば真 | 失敗しない |
| `round_down` / `round_up` | `-`（匿名名前空間） | `offset`: 位置 | 論理ブロックの境界へ切り捨て・切り上げた位置 | 失敗しない |
| `set_time` | `-`（匿名名前空間） | `time`/`is_invalid`: 入れ先。`value`: 日時 | なし（`void`）。値があれば入れ、`is_invalid`を偽にする | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `Draft::attr` / `extents` / `size` | `private` | 編集後の属性・エクステントの列・サイズ |
| `Draft::steps` | `private` | 公開するときに dirty 層へ行う手順 |
| `Draft::reserved` | `private` | 予約する穴（論理ブロックの倍数） |
| `Draft::runs` / `unused` | `private` | 予約で割り当てた run と、そのうち使わないブロック |
| `Draft::access` / `modify` / `attribute` | `private` | 入れる日時（値が無ければ今の日時のまま） |
| `Draft::spaces` | `private` | 入れる Extended Attributes Space（値が無ければ今のノードのまま）。`chmod`で Access ACL を合わせたときに入る |
| `source_` 〜 `max_extents_` | `private` | コンストラクタで受けたもの |

**依存関係**: `SnapshotSource` / `Snapshot` / `MetadataTree` / `DirtyLayer` / `TreeWriter`（`EditGuard`） / `MetadataCommitter`（functional-design-udf-tree.md） / `SpaceAccount` / `FileSystem` / `Statistics` / `extent_edit` / `FlushPlan`（`st_blocks_of`） / `collect_xattrs()`（「XattrView」） / `posix_acl` / `attribute_room()`（「XattrEditor」） / `xattr_space`（UDF レイヤー）

**設計上の要点**:
- **公開するとき、属性の変更（`set_attributes`）か領域の操作（`allocate`）のレコードを作り、`dirty_.edit()`に渡す**。`dirty_.edit()`が`File::lock`の中で変更のログに書く。属性の変更のレコードは、下書きで決めたアクセス日時・更新日時を持つ。追記型（BD-R）の予約が残すのはサイズだけなので、サイズを変える属性の変更のレコードにする。予約として戻すと、範囲の全体が空きに入るかをもう一度確かめ、書き終えた後のディスクで断ってしまうためである。ジャーナルから戻すときは、レコードの値で`set_attributes()`を呼ぶと同じ日時になる（「JournalReplayer」）
- **サイズを変える操作とすべての`fallocate(2)`を、使える空きで判定する**（`admit()`）。伸ばす操作とゼロ化は、端にゼロを載せるので ECC ブロックが要る（「SpaceAccount」の「サイズと領域の編集も、書き込みと同じに数える」）。縮める操作は要る量が増えないので、空きが無くても受け付ける。
  属性だけの変更は、記録できるかだけを判定する（`admit_attributes()`）。ディレクトリでは、属性だけの変更でも内容の全体を書き直すことがあるためである。embedded data のファイルでは、内容を dirty 層へ移して書く場所が要るので`admit()`で判定する。空きが無ければ、許可の変更なども`ENOSPC`になる
  予約は、受け付けるときに ECC ブロックを割り当てる。消した場所が空くのを待たず、足りなければ断る
- **編集はディスク I/O を待たない**。RAM 上のバージョンと dirty 層だけを変え、書き出しのスレッドの次のラウンドが記録する（PRD F-25）。応答だけは、書き出しと重なったファイルでは遅れることがある（「Flusher」の「応答待ちの列」の E-2）
- **最後でないエクステントの長さは論理ブロックの倍数に保つ**。伸ばす・予約するときに、今の最後のエクステントが端数なら論理ブロックの境界まで伸ばす。
  その端数の後ろの内容は保証されないので、サイズから境界までゼロを書く
- **穴あけ・ゼロ埋めは、論理ブロックに揃った部分を種別 2 にし、揃わない端だけゼロを書く**（PRD F-31）
- **編集の前に、エクステントの列をサイズまで覆い、最後でないエクステントを論理ブロックの倍数にする**。embedded data のファイルは内容を dirty 層へ移し、記録済みの端数の後ろに dirty データがあるファイルは端数を境界まで伸ばす。どれも読める内容は変えない
- **ノードのサイズから論理ブロックの境界までを、ゼロの dirty で覆う**。エクステントの列の終わりではなくノードのサイズで決めるのは、列の終わりが境界まで伸びていても（前の拡大・`KEEP_SIZE`の予約）、サイズから後ろのディスクに縮小で消した内容が残りうるためである
- **エクステントの数の上限は、列を作る前に確かめる**（`check_growth()`）。とても大きなサイズへの拡大で、作りきれない数の要素を作らないため
- **dirty 層への手順は、すべての判定が通った後に`publish()`で行う**。エクステントの上限で拒んだときに、dirty 層だけが変わって残らないようにするため
- **日時**: 書き込みが残した時刻を先にノードへ移してから、操作の日時を入れる。書いた後に属性だけを変えたとき、書いた時刻を失わないため。
  追記型（BD-R）の、サイズが変わらない予約は容量の検査だけを行い、日時も変えない（PRD F-31）。日時の記録でディスクの空きを使わないためである
- **サイズより後ろを予約するときは、サイズから予約する位置までの間も予約する**（`reserve()`。BD-RE）。サイズより後ろに置けるのは種別 1 だけで、間を種別 2 で埋めた列を記録すると、次のマウントで誤りとして扱うためである
- **`chmod`は Access ACL も合わせる**（`sync_acl()`。functional-design-fuse.md「`on_init`」）

## NamespaceEditor

**説明**: ファイル・ディレクトリ・シンボリックリンクの作成、ハードリンク、削除、改名（PRD F-32）を、RAM 上のバージョンに反映する。ディスクへは書かない。
操作 1 つで変わったものを`NamespaceChange`として`TreeWriter`に積み、書き出しのスレッドの後のラウンドが記録する（PRD F-25）。
開いているファイルの数をファイルごとに数え、開いたまま最後のリンクを消したファイルを最後の`release`まで残す。読み書きできるマウントのときだけ`main()`が作り、`FuseAdapter`が呼ぶ。

**責務**:
- 編集のロックを持って、今のバージョンから操作の後のバージョンを作り、`NamespaceChange`を積んで公開する
- 新しいファイル・ディレクトリ・シンボリックリンクに UniqueID を振る（`TreeWriter::take_unique_id()`）
- 名前とリンク先を記録できるか、操作が許されるかを確かめる
- 開いている数を持ち、最後の`release`で、どこからも指されないノードを木から除く

**インターフェース**:
```cpp
// 作るものの許可と持ち主。mode は umask を当てる前の値
struct NewOwner {
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint32_t umask = 0;  // 要求元の umask。親が Default ACL を持たないときに mode から落とす
};

enum class RenameMode : std::uint8_t { kReplace, kNoReplace };

class NamespaceEditor {
 public:
  NamespaceEditor(SnapshotSource& source, DirtyLayer& dirty, TreeWriter& writer,
                  SpaceAccount& space, FileSystem& filesystem) noexcept;

  NamespaceEditor(const NamespaceEditor&) = delete;
  NamespaceEditor& operator=(const NamespaceEditor&) = delete;

  [[nodiscard]] Result<InodeAttr> create(Ino parent, std::string_view name, const NewOwner& owner);
  [[nodiscard]] Result<InodeAttr> make_file(Ino parent, std::string_view name,
                                            const NewOwner& owner);
  [[nodiscard]] Result<InodeAttr> make_directory(Ino parent, std::string_view name,
                                                 const NewOwner& owner);
  [[nodiscard]] Result<InodeAttr> make_symlink(Ino parent, std::string_view name,
                                               std::string_view target, const NewOwner& owner);
  [[nodiscard]] Result<InodeAttr> link(Ino ino, Ino parent, std::string_view name);
  [[nodiscard]] Result<void> unlink(Ino parent, std::string_view name);
  [[nodiscard]] Result<void> remove_directory(Ino parent, std::string_view name);
  [[nodiscard]] Result<void> rename(Ino parent, std::string_view name, Ino new_parent,
                                    std::string_view new_name, RenameMode mode);
  [[nodiscard]] Result<void> open(Ino ino);
  [[nodiscard]] bool release(Ino ino);
  void set_journal(JournalSink* journal) noexcept;
  [[nodiscard]] Result<void> replay(const NamespaceRecord& record);

 private:
  // 次のバージョンの下書き
  struct Draft {
    std::map<Ino, std::shared_ptr<const Node>> nodes;  // 差し替えるか足すノード
    std::vector<Ino> removed;                          // 木から除くノード
    NamespaceChange change;                            // 積む NamespaceChange
  };

  // 作るものの種類・内容・サイズと、作る要求がファイルを開くか
  struct NewContent {
    FileKind kind = FileKind::kRegular;
    FileContent content;
    std::uint64_t size = 0;
    bool is_opened = false;
  };

  // rename 1 回の移動元・移動先
  struct RenameRequest {
    Ino parent = 0;
    std::string_view name;
    Ino new_parent = 0;
    std::string_view new_name;
    RenameMode mode = RenameMode::kReplace;
  };

  [[nodiscard]] Result<void> admit_names(const UnrecordedLoad& added);
  [[nodiscard]] Result<void> admit_draft(const EditGuard& edits, const Draft& draft);
  [[nodiscard]] Result<void> admit_replayed(const EditGuard& edits, const Snapshot& snap,
                                            const NamespaceRecord& record, const Draft& draft);
  [[nodiscard]] Result<InodeAttr> add_new(Ino parent, std::string_view name, const NewOwner& owner,
                                          const NewContent& content);
  [[nodiscard]] Result<void> remove(Ino parent, std::string_view name, bool is_directory);
  [[nodiscard]] Result<void> move(const Snapshot& snap, Draft& draft, const RenameRequest& request);
  void apply_move(const Snapshot& snap, Draft& draft, const RenameRequest& request,
                  const DirEntry& entry, const Node* replaced);
  static void put_entry(Draft& draft, const Snapshot& snap, Ino directory, std::string_view name,
                        std::optional<DirEntry> entry, FileTime now);
  static const Node* node_in(const Draft& draft, const Snapshot& snap, Ino ino);
  static void change_links(Draft& draft, const Snapshot& snap, Ino ino, int delta);
  void drop_link(Draft& draft, const Node& node, FileTime now);
  void publish(const EditGuard& edits, const Snapshot& snap, Draft draft);
  [[nodiscard]] static Result<void> replay_entry(Draft& draft, const Snapshot& snap,
                                                 const EntryValue& value, FileTime now);
  [[nodiscard]] Result<InodeAttr> attr_of(Ino ino) const;

  SnapshotSource& source_;
  DirtyLayer& dirty_;
  TreeWriter& writer_;
  SpaceAccount& space_;
  FileSystem& fs_;
  std::unordered_map<Ino, std::uint32_t> open_counts_;
  JournalSink* journal_ = nullptr;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `NamespaceEditor()`（コンストラクタ） | `public` | `source`: バージョンの保持者。`dirty`: dirty 層（木から除くファイルの dirty を捨てる）。`writer`: 編集のロック・`NamespaceChange`・UniqueID。`space`: 使える空き。`filesystem`: 属性の読み出し | - | - |
| `create` | `public` | `parent`: 親ディレクトリ。`name`: 名前。`owner`: 許可と持ち主 | 作った通常のファイルの属性（`attr_of()`）。`add_new()`で、空のエクステントの列とサイズ 0 のファイルを作り、開いている数を 1 にする（`create`の要求はファイルを開く） | `add_new()`の`Error` |
| `make_file` | `public` | 同上 | `create()`と同じ通常のファイルを作り、その属性を返す。開いている数は数えない（`mknod`の要求はファイルを開かない） | `add_new()`の`Error` |
| `make_directory` | `public` | 同上 | 作ったディレクトリの属性。`add_new()`で、子の無い、サイズ 0、`link_count` 1 のディレクトリを作り、親の`link_count`を 1 増やす | 親の`link_count`が 65535（`kTooManyLinks`）。`add_new()`の`Error` |
| `make_symlink` | `public` | `target`: リンク先。ほかは同上 | 作ったシンボリックリンクの属性。`encode_pathname(target)`で記録できるかを確かめ、`add_new()`で、内容がリンク先、サイズが Path Component の列のバイト数、許可が 0777 のノードを作る | `encode_pathname()`の`Error`、列が`kMaxEmbeddedPathBytes`を超える（`kNameTooLong`）、`add_new()`の`Error` |
| `link` | `public` | `ino`: 対象。`parent`/`name`: 足す名前 | 対象の属性。対象の`link_count`を 1 増やして属性変更日時を今にし、親に、UDF Unique ID を`take_unique_id()`の下位 32 ビットにしたエントリを足す | 対象が無いか`link_count`が 0（`kNotFound`）、ディレクトリ（`kPermissionDenied`）、`link_count`が 65535（`kTooManyLinks`）、親が無い（`kNotFound`）・ディレクトリでない（`kNotDirectory`）、`check_name()`の`Error`、名前がある（`kExists`）、`admit_names()`・`take_unique_id()`・`admit_draft()`の`Error` |
| `unlink` | `public` | `parent`/`name`: 消す名前 | なし（`Result<void>`）。`remove()`にディレクトリでないものとして渡す | `remove()`の`Error` |
| `remove_directory` | `public` | 同上 | なし（`Result<void>`）。`remove()`にディレクトリとして渡す | `remove()`の`Error` |
| `rename` | `public` | `parent`/`name`: 移動元。`new_parent`/`new_name`: 移動先。`mode`: 上書きしてよいか | なし（`Result<void>`）。編集のロックを持って`move()`し、変わったものがあれば`admit_draft()`してから`publish()`する | `move()`・`admit_draft()`の`Error` |
| `open` | `public` | `ino`: 開くファイル | なし（`Result<void>`）。編集のロックを持って、今のバージョンにノードがあれば開いている数を 1 増やす | ノードが無い（`kNotFound`） |
| `release` | `public` | `ino`: 閉じるファイル | 木から除いたか。編集のロックを持って開いている数を 1 減らし、0 になれば数を消す。0 になってノードの`link_count`が 0 なら、ノードを木から除く`NamespaceChange`（`removed`だけ）を積んで`publish()`する | 失敗しない |
| `set_journal` | `public` | `journal`: 変更のログ（無ければ`nullptr`） | なし。要求を受ける前に入れる | 失敗しない |
| `replay` | `public` | `record`: 名前空間の変更のレコード | なし（`Result<void>`）。編集のロックを持って、木に無いノードの値からノードを作り（`TreeWriter::reserve_unique_id()`でその UniqueID より後を次に振る）、エントリを`replay_entry()`でレコードの値にし、木にあるノードは内容・子・サイズを今のままにして属性と Extended Attributes Space をレコードの値にし、木にある除くノードを除き、`admit_replayed()`してから`publish()`する | エントリのディレクトリかエントリが指すノードが無ければ`kNotFound`。`admit_replayed()`の`Error`（どれも何も変えない） |
| `admit_names` | `private` | `added`: 足すノードの数と、足す名前の`name_bytes_of()`の和 | なし（`Result<void>`）。`SpaceAccount::admits_load()`に問う | 入らない（`kNoSpace`） |
| `admit_draft` | `private` | `edits`: 持っている編集のロック。`draft`: 公開する前の下書き | なし（`Result<void>`）。下書きの`TreeWriter::load_after()`を`SpaceAccount::admits_edit()`に問う。何も変えない | 入らない（`kNoSpace`） |
| `admit_replayed` | `private` | `edits`/`draft`: 同上。`snap`: 今のバージョン。`record`: 戻すレコード | なし（`Result<void>`）。名前を除くエントリの無いレコード（作成・`link`）なら、木に無い名前の分を`admit_names()`で問う。続けて`admit_draft()`する | `admit_names()`・`admit_draft()`の`Error` |
| `add_new` | `private` | `parent`/`name`/`owner`: 同上。`content`: 作るものの種類・内容・サイズと、作る要求がファイルを開くか | 作ったものの属性。編集のロックを持って、親を確かめ、`check_name()`し、名前が無いことを確かめ、`admit_names()`で使える空きを問い、`take_unique_id()`で UniqueID を振り、`InodeAllocator::ino_of()`で inode 番号を決め、`inherit_acl()`で許可と Extended Attributes Space を決め、4 つの日時（生成日時を含む）を今にしたノードを作る。親に、UDF Unique ID を UniqueID の下位 32 ビットにしたエントリを`put_entry()`で足し、`NamespaceChange`の`members`を親と作ったものにし、`is_opened`なら開いている数を 1 にして`publish()`する | 親が無い（`kNotFound`）・ディレクトリでない（`kNotDirectory`）、`check_name()`の`Error`、名前がある（`kExists`）、`admit_names()`・`take_unique_id()`・`admit_draft()`の`Error`、`inherit_acl()`の`Error` |
| `inherit_acl` | `-`（匿名名前空間） | `parent`: 親のノード。`child`: 作るノード（属性と内容だけを入れた仮のノード。`attribute_room()`に渡す）。`owner`: 許可と umask | 許可と Extended Attributes Space（`Inheritance`。空間が無ければ`nullptr`）。シンボリックリンクは 0777 で空間なし。親の`collect_xattrs()`に`kDefaultAclName`があれば、`inherited_acl()`で Access ACL と許可を決め、`is_mode_equivalent()`でなければ Access ACL を、ディレクトリなら Default ACL も並べ、並べたものがあれば`new_xattr_spaces()`（作るノードの`attribute_room()`）で空間を作る。Default ACL が無ければ、許可から`umask`を落とす | `parse_acl()`の`Error` |
| `attr_of_value` | `-`（匿名名前空間） | `value`: レコードのノードの値。`kept`: 木にあるノード（無ければ`nullptr`） | 属性。種類・サイズ・ブロック数は`kept`のものを使い、無ければ値から作る。ほかは値のもの | 失敗しない |
| `spaces_of` | `-`（匿名名前空間） | `value`: 同上 | 値が持つ Extended Attributes Space。2 つとも空なら`nullptr` | 失敗しない |
| `new_node_of` | `-`（匿名名前空間） | `value`: 同上 | まだ木に無いノード。シンボリックリンクならリンク先を、ほかは空のエクステントの列を持つ。`replay`が使う | 失敗しない |
| `Inheritance` | `-`（匿名名前空間） | - | `inherit_acl()`の結果（`mode`: 許可、`spaces`: Extended Attributes Space） | - |
| `remove` | `private` | `parent`/`name`: 消す名前。`is_directory`: `rmdir`か | なし（`Result<void>`）。編集のロックを持って、名前を`put_entry()`で除く。ディレクトリなら木から除いて親の`link_count`を 1 減らし、そうでなければ`drop_link()`し、`admit_draft()`してから`publish()`する | 親・名前が無い（`kNotFound`）、親がディレクトリでない（`kNotDirectory`）。`rmdir`でディレクトリでない（`kNotDirectory`）・子がある（`kNotEmpty`）。`unlink`でディレクトリ（`kIsDirectory`）。`admit_draft()`の`Error` |
| `move` | `private` | `snap`: 今のバージョン。`draft`: 下書き。`request`: 移動元と移動先と`mode`（編集のロックを持って呼ぶ） | なし（`Result<void>`）。「設計上の要点」の`rename`の手順 1・2 と`link_count`の上限を確かめ（`check_replace()`）、同じ inode なら何もしない。そうでなければ`apply_move()`する | 親が無い（`kNotFound`）・ディレクトリでない（`kNotDirectory`）、移動元の名前が無い（`kNotFound`）、`check_name()`の`Error`、`rename`の検査の`Error` |
| `apply_move` | `private` | `snap`/`draft`/`request`: 同上。`entry`: 移動元のエントリ。`replaced`: 上書きする対象（無ければ`nullptr`） | なし（`void`）。「設計上の要点」の`rename`の手順 3〜6 を下書きに行う | 失敗しない |
| `check_replace` | `-`（匿名名前空間） | `moved`: 移動するノード。`replaced`: 移動先の名前のノード（無ければ`nullptr`）。`mode`: 上書きしてよいか | なし（`Result<void>`）。上書きしないなら成功 | `kNoReplace`（`kExists`）、ディレクトリをディレクトリでないものへ（`kNotDirectory`）、逆（`kIsDirectory`）、子を持つディレクトリへ（`kNotEmpty`） |
| `drop_link` | `private` | `draft`: 下書き。`node`: リンクを 1 つ減らすノード。`now`: 今の時刻 | なし（`void`）。`link_count`を 1 減らして属性変更日時を今にしたノードを下書きに入れる。残れば`NamespaceChange`の`members`に入れる。0 になり開いている数が 0 なら木から除く（`removed`）。0 で開いていれば差し替えるだけにする | 失敗しない |
| `put_entry` | `private static` | `draft`: 下書き。`snap`: 今のバージョン。`directory`: ディレクトリ。`name`: 名前。`entry`: 入れるエントリ（無ければ除く）。`now`: 今の時刻 | なし（`void`）。下書きのディレクトリ（無ければ今のノード）の子の列の、名前の位置にエントリを入れるか置き換えるか除き（名前のバイト列の昇順を保つ）、更新・アクセス・属性変更日時を今にして下書きに入れ、`NamespaceChange`の`edits`に積む | 失敗しない |
| `publish` | `private` | `edits`: 同上。`snap`: 同上。`draft`: 下書き | なし（`void`）。`with_nodes(nodes, removed)`で次のバージョンを作り、`TreeWriter::add_abandoned()`（下書きのノードと除くノード）・`add_change()`してから、`SpaceAccount::Change`を持って`replace()`し、公開する。除くノードがあれば、`DirtyLayer::edit()`に dirty の全体を捨てる手順（`kDiscard`、0 から 2^64 − 1）と一緒に渡して公開する。無ければ`SnapshotSource::publish()`する | 失敗しない |
| `replay_entry` | `private static` | `draft`: 下書き。`snap`: 今のバージョン。`value`: エントリの値。`now`: 今の時刻 | なし。名前を`value`のエントリにするか除く（`put_entry()`）。除く名前が無ければ何もしない | ディレクトリか指すノードが無ければ`kNotFound` |
| `attr_of` | `private` | `ino`: 対象 | `FileSystem::getattr()`で読んだ属性（`AttrPolicy`を通す）。ロックを放してから呼ぶ | 対象が無い（`kNotFound`。公開の後に別の操作で消えたとき） |
| `check_name` | `-`（匿名名前空間） | `name`: 名前 | なし（`Result<void>`）。`encode_cs0()`の長さが 255 バイト以下か | CS0 にできない（`encode_cs0()`の`Error`）、255 を超える（`kNameTooLong`） |
| `find_entry` | `-`（匿名名前空間） | `directory`: ディレクトリのノード。`name`: 名前 | 名前のエントリ（二分探索）。無ければ`nullptr` | 失敗しない |
| `node_in` | `private static` | `draft`: 下書き。`snap`: 今のバージョン。`ino`: 対象 | 下書きにあればそのノード、無ければ今のノード | 失敗しない |
| `change_links` | `private static` | `draft`/`snap`: 同上。`ino`: ディレクトリ。`delta`: 増減 | なし（`void`）。`link_count`を`delta`だけ変えたノードを下書きに入れる | 失敗しない |
| `directory_of` | `-`（匿名名前空間） | `snap`: 今のバージョン。`ino`: 対象 | ディレクトリのノード | 無い（`kNotFound`）、ディレクトリでない（`kNotDirectory`） |
| `rebuilt` / `with_attr` | `-`（匿名名前空間） | `node`: 今のノード。`attr`/`children`: 差し替える値 | 属性と子の列（`with_attr`は属性だけ）を差し替えたノード（内容・拡張属性・ICB の位置は今のまま） | 失敗しない |
| `touch_modified` / `touch_attribute` | `-`（匿名名前空間） | `attr`: 属性。`now`: 今の時刻 | なし（`void`）。更新・アクセス・属性変更日時を今にする / 属性変更日時を今にする | 失敗しない |
| `type_bits_of` | `-`（匿名名前空間） | `kind`: 種類 | `st_mode`の種類のビット（`S_IFREG`・`S_IFDIR`・`S_IFLNK`） | 失敗しない |
| `failure` | `-`（匿名名前空間） | `code`/`detail`: 種類と説明 | `Error` | 失敗しない |
| `kPermissionBits` / `kMaxNameBytes` | `-`（匿名名前空間） | - | 作るものの許可のビット（0777）と、名前の CS0 の最大のバイト数（255） | - |
| `now_file_time` | `-`（匿名名前空間） | なし | 今の時刻（マイクロ秒に切り捨て） | 失敗しない |
| `kMaxLinkCount` | `-`（匿名名前空間） | - | File Link Count の最大（65535。File Entry の欄が 16 ビット） | - |
| `kSymlinkMode` | `-`（匿名名前空間） | - | シンボリックリンクの許可（0777） | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `NewOwner::mode` / `uid` / `gid` / `umask` | `public` | 作るものの許可（下位 9 ビットを使う。umask を当てる前）と持ち主と、要求元の umask |
| `Draft::nodes` / `removed` / `change` | `private` | 差し替えるか足すノード、木から除くノード、積む`NamespaceChange` |
| `NewContent::kind` / `content` / `size` / `is_opened` | `private` | 作るものの種類・内容・サイズと、作る要求がファイルを開くか |
| `RenameRequest::parent` / `name` / `new_parent` / `new_name` / `mode` | `private` | `rename`の移動元・移動先・上書きしてよいか |
| `source_` 〜 `fs_` | `private` | コンストラクタで受けたもの |
| `open_counts_` | `private` | inode 番号から開いている数への表。編集のロックで守る |
| `journal_` | `private` | 変更のログ。無ければレコードを書かない |

**依存関係**: `SnapshotSource` / `Snapshot` / `MetadataTree` / `Node` / `DirtyLayer`（`edit`） / `TreeWriter`（`EditGuard`・`NamespaceChange`・`take_unique_id`・`reserve_unique_id`・`name_bytes_of`） / `SpaceAccount` / `JournalSink` / journal_format（`node_value_of`） / `FileSystem`（`getattr`） / `InodeAllocator`（`ino_of`） / `OstaCompressedUnicode`（`encode_cs0`）・`encode_pathname()`（UDF レイヤー） / `collect_xattrs()` / `posix_acl` / `attribute_room()` / `xattr_space`（`new_xattr_spaces`。UDF レイヤー）

**設計上の要点**:
- **公開するとき、`NamespaceChange`と公開する次のバージョンから名前空間の変更のレコードを作り、編集のロックの中で`JournalSink::on_change()`に渡す**。エントリの変更は`EntryEdit`、ノードの値は`members`の次のバージョンのノード、除いたノードは`removed`と、開いているので木に残すリンク数 0 のノードである（異常終了の後は開いているプロセスが無いので、戻すときに除く）。除いたノードのための`dirty_.edit()`にはレコードを渡さない。`replay()`は、ジャーナルから戻すとき、レコードの値でエントリを置き換え、ノードを作るか値を置き換え、除くノードを除き、`NamespaceChange`を積んで公開する（functional-design-journal.md「当て方」）
- **確かめる・下書きを作る・公開するを、編集のロックを 1 回持つ間に行う**。読み手は操作の前か後のどちらかのバージョンだけを見る（PRD F-32 の`rename`の原子性、F-26）。ディスク I/O を待たない
- **公開する前に、記録できるかを判定する**（`admit_draft()`）。削除も、ディレクトリの内容を書き直す場所が要るので判定する。判定するのは、何も変えないうちである。最後の`release`は断れないので判定しない。ノードを除くだけで、新しく書くものは無い
- **`NamespaceChange`を積むのは公開と同じロックの中である**。書き出しのスレッドは、`NamespaceChange`と`NamespaceChange`が変えたノードを、同じ編集のロックの中で見る
- **開いている数も編集のロックで守る**。`open`と、最後のリンクを消したときに開いているかの判定が食い違わないためである。`nlookup`は持たない（PRD F-01）。名前から辿れないノードを開くのは開いている間だけで、最後の`release`で除けば足りる
- **`mknod`で作ったファイルは、開いている数を数えない**（`make_file()`）。`mknod`の後に`release`は来ないので、数えると、消したファイルのノードがアンマウントまで木に残り、領域が空きに戻らないためである。数えるかを`add_new()`の中で決めるのは、作ってから数を直すまでの間に、別のスレッドがそのファイルを消せないようにするためである
- **開いたまま最後のリンクを消したファイルは、`link_count` 0 のノードとして木に残す**。どのディレクトリの子でもないので、名前の`lookup`と`readdir`には現れないが、開いた記述子からは読み書きでき、`lookup`の`"."`でも返る。書き出しのスレッドはそのデータを書き出し、記録する（「TreeWriter」）。最後の`release`で木から除き、その後の記録で領域を空きに戻す
- **木から除くファイルの dirty は捨てる**。捨てる手順は配置の版を進めるので、書き出しの最中のラウンドは書いた範囲を捨てる（「Flusher」の`drop_edited()`）
- **ディレクトリの`link_count`は、指す File Identifier Descriptor の数にする**（親の FID と、子ディレクトリの親を指す FID）。作ったディレクトリは 1 で、子ディレクトリを作る・消す・移すたびに親を増減する
- **`rename`の手順**:
  1. 両方の親と移動元の名前を確かめ、移動先の名前を`check_name()`する
  2. 移動先に名前があれば、`kNoReplace`なら`kExists`。同じ inode なら何もせず成功する（POSIX）。移動元がディレクトリで移動先がディレクトリでなければ`kNotDirectory`、逆は`kIsDirectory`、移動先が子を持つディレクトリなら`kNotEmpty`
  3. 移動元の名前を除き、移動先に同じ`DirEntry`（UDF Unique ID を変えない）を入れる
  4. 移動したものの属性変更日時を今にする。ディレクトリを別の親へ移すなら、移動元の親の`link_count`を 1 減らし、移動先の親を 1 増やす。上書きせずに増やして 65535 を超えるなら`kTooManyLinks`
  5. 上書きした対象は、ディレクトリなら木から除いて移動先の親の`link_count`を 1 減らし、そうでなければ`drop_link()`する
  6. `NamespaceChange`の`members`は両方の親・移動したもの・残る上書きした対象、`first`は親が違うときの移動先の親
- **ディレクトリを自分の下へ移す`rename`は確かめない**。カーネルの VFS が FUSE に渡さない（前提。崩れると木が循環する）。ノードは親を持たないので、確かめるには木を辿る必要がある
- **日時**: PRD F-31「日時の記録」の表のとおり。作ったものは 4 つ、親は更新・アクセス・属性変更、`link`・`unlink`（リンクが残る）・`rename`の対象は属性変更
- **作るものは親の Default ACL を受け継ぎ、親が Default ACL を持たなければ umask を当てる**（PRD F-29）。カーネルが対応せずに当てても、同じ umask を 2 回当てた結果は変わらない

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

**説明**: 現在のバージョン（`MetadataTree`）を保持し、`FileSystem`はここから`Snapshot`を取る。
ルートポインタの保持者であり、`publish()`でバージョンを差し替える。

**責務**: メタデータツリーの現在のバージョンを保持し、要求ごとに`Snapshot`を発行する (F-20)。

```cpp
class SnapshotSource {
public:
    SnapshotSource() noexcept = default;

    explicit SnapshotSource(std::shared_ptr<const MetadataTree> version) noexcept
        : current_(std::move(version)) {}

    [[nodiscard]] Snapshot acquire() const noexcept;
    void publish(std::shared_ptr<const MetadataTree> version) noexcept;

private:
    // std::atomic_load(&shared_ptr) は C++20 で非推奨であり、置き換え先はこちら。
    std::atomic<std::shared_ptr<const MetadataTree>> current_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `SnapshotSource()`（既定コンストラクタ） | `public` | なし | バージョンを持たない`SnapshotSource` | - |
| `SnapshotSource()`（コンストラクタ） | `public explicit` | `version`: 初期のバージョン | - | - |
| `acquire` | `public` | なし | 現在のバージョンを固定した持ち手（`Snapshot`） | 失敗しない |
| `publish` | `public` | `version`: 新しいバージョン | なし（`void`）。現在のバージョンを差し替える。前のバージョンは、それを持つ`Snapshot`が無くなったときに解放される | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `current_` | `private` | 現在のバージョンを指す`std::atomic<std::shared_ptr<const MetadataTree>>`。**`private`に閉じる**。差し替えを`publish()`の 1 か所にするため、現在のバージョンを指すポインタを公開しない |

**依存関係**: `MetadataTree` / `Snapshot`（`acquire`の戻り値）

**設計上の要点**:
- `std::atomic_load(&shared_ptr)` は C++20 で非推奨だが、`std::atomic<std::shared_ptr<T>>`
  へ置き換え可能な形に閉じ込める(`SnapshotSource` の内部のみ)

## Snapshot

**説明**: リクエストスコープの RAII ハンドル。保持中はバージョンが解放されないことを
保証する。バージョンを持たない`Snapshot`も作れる。

**責務**: 要求1件のあいだメタデータツリーのバージョンを固定し、保持中はノードが解放されないことを保証する (F-20)。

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
    [[nodiscard]] std::shared_ptr<const MetadataTree> version() const noexcept;

private:
    std::shared_ptr<const MetadataTree> version_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `Snapshot()`（既定コンストラクタ） | `public` | なし | バージョンを持たない`Snapshot`。`node()`/`root()`は`nullptr`、`node_count()`は0を返す | - |
| `Snapshot()`（コンストラクタ） | `public explicit` | `version`: 固定するバージョン | - | - |
| `node` | `public` | `ino`: 引きたいinode番号 | 対応するノード。バージョンが無いか`ino`が無ければ`nullptr` | 失敗しない（全域関数） |
| `root` | `public` | なし | ルートノード。バージョンが無ければ`nullptr` | 失敗しない |
| `node_count` | `public` | なし | 保持しているノード数（`statfs()`の`f_files`に使う）。バージョンが無ければ0 | 失敗しない |
| `inodes` | `public` | なし | バージョンの`MetadataTree::inodes()`。バージョンが無ければ空。メディア交換の後にカーネルのキャッシュを捨てさせる対象（functional-design-fuse.md「MountLifecycle」） | 失敗しない |
| `version` | `public` | なし | 固定したバージョン。バージョンが無ければ`nullptr`。`TreeWriter`がバージョンの違いを調べるために使う。参照ではなく値で返すのは、`acquire()`が返した一時オブジェクトから呼んでも壊れないようにするためである | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `version_` | `private` | 固定したメタデータツリーのバージョン。保持中はこの`shared_ptr`が解放を防ぐ |

**依存関係**: `MetadataTree`

## MetadataTree

**説明**: マウント中に生存する不変のツリー。記録のたびに新しいバージョンができる。
`Node`はバージョン単位で不変（F-20）であり、構築完了後いかなるフィールドも
変更されない。`Node`自体の詳細は`functional-design-data-model.md`「Node」を参照。

**責務**: メタデータツリーをバージョン付きの不変データ構造として提供する (F-20)。

```cpp
class MetadataTree {
public:
    using NodeMap = std::unordered_map<Ino, std::shared_ptr<const Node>>;

    MetadataTree(NodeMap nodes, std::shared_ptr<const Node> root);

    [[nodiscard]] const Node*   node(Ino ino) const noexcept;  // ハッシュ表引き
    [[nodiscard]] std::shared_ptr<const Node> shared_node(Ino ino) const;
    [[nodiscard]] const Node*   root() const noexcept;
    [[nodiscard]] std::uint64_t node_count() const noexcept;   // statfs() の f_files (F-01)
    [[nodiscard]] std::vector<Ino> inodes() const;
    [[nodiscard]] std::span<const std::shared_ptr<const NodeMap>> buckets() const noexcept;
    [[nodiscard]] MetadataTree with_nodes(std::span<const std::shared_ptr<const Node>> replaced,
                                          std::span<const Ino> removed = {}) const;

private:
    static constexpr std::size_t kBucketCount = 1024;

    std::vector<std::shared_ptr<const NodeMap>> buckets_;
    std::shared_ptr<const Node>                 root_;
    std::uint64_t                               node_count_ = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `MetadataTree()`（コンストラクタ） | `public` | `nodes`: 全ノードの表。`root`: ルートノード | - | - |
| `node` | `public` | `ino`: 引きたいinode番号 | 対応するノード。存在しなければ`nullptr` | 失敗しない（全域関数） |
| `root` | `public` | なし | ルートノード。空のツリーを構築できないため常に非`nullptr` | 失敗しない |
| `shared_node` | `public` | `ino`: 引きたいinode番号 | 対応するノードの共有ポインタ。別のバージョンへ入れるノードを取り出すために使う。存在しなければ空 | 失敗しない |
| `node_count` | `public` | なし | 保持しているノード数（`statfs()`の`f_files`に使う） | 失敗しない |
| `inodes` | `public` | なし | 全ノードの inode 番号。順序は決めない | 失敗しない |
| `buckets` | `public` | なし | 区画の列（`kBucketCount`個）。`ino`のノードは`ino % kBucketCount`番目の区画にある。区画を写していないバージョンどうしは同じ区画を指す | 失敗しない |
| `with_nodes` | `public` | `replaced`: 差し替えるか足すノード。`removed`: 除く inode 番号（無いものは何もしない。ルートを渡さない） | 次のバージョン。`replaced`のノードが入る区画と`removed`の区画だけを写して差し替えか除き、ほかの区画は共有する。ルートがあれば`root()`も差し替える。ノード数は足した数だけ増え、除いた数だけ減る | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `kBucketCount` | `private` | 区画の数 |
| `buckets_` | `private` | inode 番号から`Node`への表を`kBucketCount`個に分けた区画 |
| `node_count_` | `private` | ノードの数 |
| `root_` | `private` | ルートノード |

**依存関係**: `Node`（`functional-design-data-model.md`）

**設計上の要点**:
- **表を区画に分けるのは、1 つのノードを差し替える費用をファイル数に比例させないためである**（PRD F-20「経路上のノードだけを複製」）。`setattr`・`fallocate`は 1 回の操作ごとに次のバージョンを作る。
  区画のポインタの比較で、変わっていない区画を調べずに済む
- P0 でも `shared_ptr` によるバージョン保持の形を採る。**バンプアロケータによる
  一括確保を採らない** (F-20 の構造的制約)

## InodeAllocator

**説明**: inode 番号の算出を単一の責務に閉じ込める。File Entry の UniqueID を受け取り、inode 番号を返す。
使った UniqueID と、代わりの番号の通し番号を持つ。ツリーの構築 1 回につき 1 つ作る。

**責務**: inode 番号の算出を**単一の責務に閉じ込める** (F-09 / F-20)。

```cpp
enum class UniqueIdIssue : std::uint8_t { kNone, kZero, kDuplicate, kOutOfRange };

struct InodeAssignment {
  Ino ino = 0;
  UniqueIdIssue issue = UniqueIdIssue::kNone;
};

class InodeAllocator {
 public:
  [[nodiscard]] InodeAssignment assign(std::uint64_t unique_id);
  [[nodiscard]] std::uint64_t max_unique_id() const noexcept;
  [[nodiscard]] static std::uint64_t unique_id_of(Ino ino) noexcept;
  [[nodiscard]] static Ino ino_of(std::uint64_t unique_id) noexcept;

 private:
  [[nodiscard]] static UniqueIdIssue issue_of(std::uint64_t unique_id, bool is_used) noexcept;

  std::unordered_set<std::uint64_t> used_;
  std::uint64_t max_unique_id_ = 0;
  std::uint64_t substitute_count_ = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `assign` | `public` | `unique_id`: ルート以外の File Entry の UniqueID | 番号と、UniqueID が規則に合わない理由。規則に合えば`unique_id + 2`と`kNone`。合わなければ`kSubstituteBit`に通し番号を足した値と理由（0 は`kZero`、`kSubstituteBit − 2`以上は`kOutOfRange`、使用済みは`kDuplicate`）。受け取った値は`max_unique_id()`に反映する | 失敗しない |
| `max_unique_id` | `public` | なし | これまでに`assign()`が受け取った UniqueID の最大値。1 度も受け取っていなければ 0 | 失敗しない |
| `unique_id_of` | `public static` | `ino`: 規則に合う UniqueID から決めた inode 番号 | その UniqueID。ルート（`kRootIno`）は 0、ほかは`ino − 2`。`TreeWriter`が、親を指す File Identifier Descriptor に書く UDF Unique ID を求めるために使う | 失敗しない |
| `ino_of` | `public static` | `unique_id`: 規則に合う UniqueID | inode 番号（`unique_id + 2`。`assign()`が規則に合う値に返す番号と同じ）。`NamespaceEditor`が作ったものの番号に使う | 失敗しない |
| `issue_of` | `private static` | `unique_id`: UniqueID。`is_used`: 使用済みか | 上の 3 つの理由のどれか、または`kNone`。0・範囲外・使用済みの順に見る | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `InodeAssignment::ino` / `issue` | `public` | 番号と、代わりの番号にした理由（規則に合えば`kNone`） |
| `used_` | `private` | 規則に合う番号に使った UniqueID |
| `max_unique_id_` | `private` | 受け取った UniqueID の最大値 |
| `substitute_count_` | `private` | 代わりの番号の通し番号 |

`kSubstituteBit`（`Ino{1} << 63`）は`common/types.hpp`に置く。

**依存関係**: なし

**設計上の要点**:
- ルートディレクトリには`assign()`を呼ばない。呼ぶ側（`DirectoryTreeBuilder`）がルートを ICB の位置で見分けて`kRootIno`にする。
  ルートの UniqueID は 0 と決まっており、番号の元にならないためである
- 算出方法と、代わりの番号を UniqueID から決めた番号と重ねない理由は、`functional-design-algorithms.md`「1. inode 番号の算出 (F-09)」が定める

## TreeWriter

**説明**: メタデータツリーの公開済みのバージョンのうち、まだ記録していない変更をディスクへ記録する。
書き出しの`Flusher`と、属性と領域の編集の`FileEditor`と、名前空間の操作の`NamespaceEditor`が使う。読み書きできるマウントのときだけ作る。

**責務**: 最後に記録したバージョンと公開済みのバージョンの差を調べ、選ばれた差から記録の内容（`CommitRequest`）を作り、`Turn`の順番を待ってから`MetadataCommitter`に記録させる (F-20 / F-26 / F-27)。
編集のロック（`EditGuard`）と、次の記録で空きに戻すブロック・使用中と書くブロックを持つ (F-25 / F-31)。

```cpp
class EditGuard {
 public:
  EditGuard(const EditGuard&) = delete;
  EditGuard(EditGuard&&) = delete;
  EditGuard& operator=(const EditGuard&) = delete;
  EditGuard& operator=(EditGuard&&) = delete;
  ~EditGuard() = default;

 private:
  friend class TreeWriter;
  explicit EditGuard(std::mutex& edits);
  std::unique_lock<std::mutex> held_;
};

// ディレクトリのエントリの変更 1 つ。entry が無ければ名前を除く
struct EntryEdit {
  Ino directory = 0;
  std::string name;
  std::optional<DirEntry> entry;
};

// 名前空間の操作 1 つで変わったもの。記録の途中で分けない
struct NamespaceChange {
  std::uint64_t sequence = 0;                      // add_change() が振る通し番号
  std::chrono::steady_clock::time_point made;      // add_change() が入れる、積んだ時刻
  std::vector<EntryEdit> edits;                    // ディレクトリのエントリの変更（行った順）
  std::vector<Ino> members;                        // File Entry を書き直すか作るノード
  std::vector<Ino> removed;                        // 木から除いたノード
  std::optional<Ino> first;                        // 先に切り替えるディレクトリ
};

// 記録 1 回の内容
struct Recording {
  Snapshot base;                       // 最後に記録したバージョン
  Snapshot target;                     // 記録するバージョン
  std::vector<BlockRange> unused;      // 空きに戻すブロック
  std::vector<BlockRange> allocated;   // 使用中と書くブロック
  std::vector<std::uint64_t> changes;  // 記録する NamespaceChange の通し番号
  std::vector<Ino> first;              // 先に切り替えるディレクトリ
  std::uint64_t next_unique_id = 0;    // LVID に記録する Next UniqueID
  bool fills_gaps = false;             // 使っている ECC ブロックの空いたブロックにも入れるか。Flusher が入れる
  std::uint32_t max_gap_writes = 0;    // 半分以上空いた ECC ブロックへの WRITE(12) の数の上限。同上
  std::uint64_t fresh_blocks = 0;      // 全体が空いた ECC ブロックに置くブロックの数の見込み。同上
  std::uint64_t spare_ecc_blocks = 0;  // Metadata File を伸ばすのに使ってよい ECC ブロックの数。同上
};

// ノード 1 つの記録に要るもの
struct NodeLoad {
  std::optional<std::uint64_t> entry_block;  // File Entry がある ECC ブロックの番号（物理 LBA ÷ 32）
  std::vector<std::uint32_t> pieces;  // 新しく置くもの（ディレクトリの内容を除く）の、続くブロック数
  std::uint32_t list_blocks = 0;  // ディレクトリの内容の全体のブロック数。File Entry に収まれば 0
};

// 記録 1 回の結果。作った File Entry の位置
struct RecordOutcome {
  std::vector<std::pair<Ino, LogicalBlockAddress>> placed;
  std::vector<BlockRange> released;  // 空きに戻したブロック
};

// 記録していない編集の量。SpaceAccount がメタデータの見積もりに使う
struct UnrecordedLoad {
  std::uint64_t nodes = 0;                 // ノードの数
  std::uint64_t entry_ecc_blocks = 0;      // その File Entry がある異なる ECC ブロックの数
  std::uint64_t attribute_ecc_blocks = 0;  // Extended Attribute ICB の内容が占める ECC ブロックの数
  std::uint64_t name_bytes = 0;            // 足す名前の File Identifier Descriptor の長さの和
  std::uint64_t single_blocks = 0;         // 1 ブロックずつ新しく置くものの数
  std::uint64_t piece_blocks = 0;          // 続けて新しく置くもの（ディレクトリの内容など）のブロック数の和
  std::uint64_t piece_ecc_blocks = 0;      // 続けて置くものごとに切り上げた ECC ブロックの数の和
  std::uint64_t recording_ecc_blocks = 0;  // 記録の途中のものが使う ECC ブロックの数
};

[[nodiscard]] std::uint64_t placed_ecc_blocks(const UnrecordedLoad& load,
                                              std::uint64_t singles) noexcept;

[[nodiscard]] std::uint64_t name_bytes_of(std::string_view name) noexcept;

class TreeWriter {
 public:
  TreeWriter(SnapshotSource& source, MetadataCommitter& committer, DeviceIoLock& lock,
             std::uint64_t next_unique_id);

  [[nodiscard]] EditGuard hold_edits();
  void add_abandoned(const EditGuard& edits, const MetadataTree& next, std::span<const Ino> changed,
                     std::span<const EntryEdit> entries = {});
  void date_back(const EditGuard& edits, Ino ino, std::chrono::steady_clock::time_point since);
  void add_unused(const EditGuard& edits, std::span<const BlockRange> unused);
  void add_allocated(const EditGuard& edits, std::span<const DataRun> runs);
  void add_change(const EditGuard& edits, NamespaceChange change);
  [[nodiscard]] std::vector<NamespaceChange> pending_changes(const EditGuard& edits) const;
  [[nodiscard]] Result<std::uint64_t> take_unique_id(const EditGuard& edits);
  [[nodiscard]] bool is_unrecorded(const EditGuard& edits, Ino ino) const;
  [[nodiscard]] std::optional<std::uint64_t> entry_ecc_block(const EditGuard& edits, Ino ino) const;
  [[nodiscard]] NodeLoad node_load(const EditGuard& edits, Ino ino) const;
  [[nodiscard]] std::vector<Ino> unrecorded_inos(const EditGuard& edits) const;
  [[nodiscard]] Recording begin_record(const EditGuard& edits, std::span<const Ino> selected,
                                       std::span<const std::uint64_t> changes);
  [[nodiscard]] Result<RecordOutcome> record(const Recording& recording, ReadOrder::Turn& turn);
  void end_record(const EditGuard& edits, const Recording& recording,
                  const RecordOutcome* outcome);
  void settle_recorded(const EditGuard& edits);
  [[nodiscard]] UnrecordedLoad unrecorded_load(const EditGuard& edits) const;
  [[nodiscard]] UnrecordedLoad load_after(const EditGuard& edits,
                                          std::span<const std::shared_ptr<const Node>> nodes,
                                          std::span<const Ino> removed,
                                          std::span<const EntryEdit> entries) const;
  [[nodiscard]] bool has_embedded_record(const EditGuard& edits, Ino ino) const;
  [[nodiscard]] std::map<Ino, std::chrono::steady_clock::time_point> edit_times(
      const EditGuard& edits) const;
  void reserve_unique_id(const EditGuard& edits, std::uint64_t unique_id);
  [[nodiscard]] IntegrityValues integrity_values(const EditGuard& edits) const;
  [[nodiscard]] Result<void> record_journal_key(const JournalKey& key, ReadOrder::Turn& turn);

 private:
  [[nodiscard]] std::set<Ino> partial_directories(
      std::span<const NamespaceChange* const> chosen,
      const std::unordered_map<Ino, std::shared_ptr<const Node>>& replaced) const;
  [[nodiscard]] std::shared_ptr<const MetadataTree> partial_version(
      const Snapshot& current, std::span<const Ino> selected,
      std::span<const NamespaceChange* const> chosen, std::span<const Ino> removed) const;
  [[nodiscard]] std::shared_ptr<const Node> partial_directory(
      Ino directory, std::span<const NamespaceChange* const> selected, const Snapshot& current,
      const std::unordered_map<Ino, std::shared_ptr<const Node>>& replaced) const;
  void mark_edited(const EditGuard& edits, const MetadataTree& next, std::span<const Ino> changed,
                   std::span<const EntryEdit> entries);
  [[nodiscard]] std::optional<std::uint64_t> entry_block_of(const Node* node, Ino ino) const;
  [[nodiscard]] EditedNode edited_after(Ino ino, const Node* next,
                                        std::span<const EntryEdit> entries) const;
  [[nodiscard]] std::uint64_t list_bytes_after(const Node& next,
                                               std::span<const EntryEdit> entries) const;
  static void add_load(UnrecordedLoad& load, const EditedNode& edited);
  static void remove_load(UnrecordedLoad& load, const EditedNode& edited);
  void count_edited();
  void count_names(const NamespaceChange& change);

  // 記録していない編集を持つノード 1 つ
  struct EditedNode {
    std::chrono::steady_clock::time_point since;
    std::optional<std::chrono::steady_clock::time_point> taken;  // 今の編集をすべて記録し始めた時刻
    std::optional<std::uint64_t> entry_block;
    std::uint64_t attribute_ecc_blocks = 0;
    std::optional<std::uint64_t> list_bytes;  // ディレクトリの内容の長さ
    std::uint64_t single_blocks = 0;
    std::uint64_t piece_blocks = 0;
    std::uint64_t piece_ecc_blocks = 0;
  };

  SnapshotSource& source_;
  MetadataCommitter& committer_;
  DeviceIoLock& lock_;
  std::mutex edits_;
  Snapshot recorded_;
  Snapshot recording_;
  std::vector<BlockRange> unused_;
  std::vector<BlockRange> allocated_;
  std::deque<NamespaceChange> changes_;
  std::set<std::pair<Ino, std::string>> names_;
  std::uint64_t name_bytes_ = 0;
  std::uint64_t next_sequence_ = 0;
  std::uint64_t next_unique_id_ = 0;
  std::unordered_map<Ino, LogicalBlockAddress> placed_;
  std::unordered_map<Ino, EditedNode> edited_;
  std::set<std::uint64_t> edited_blocks_;
  std::uint64_t recording_ecc_blocks_ = 0;
  UnrecordedLoad edited_load_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `TreeWriter()`（コンストラクタ） | `public` | `source`: バージョンの保持者。`committer`: ディスクへの記録。`lock`: デバイス I/O ロック。`next_unique_id`: マウントで読んだ LVID の Next UniqueID | 次に振る UniqueID を`first_unique_id()`で求める | - |
| `EditGuard`（コンストラクタ） | `private` | `edits`: 編集のロック | ロックを取った`EditGuard`。`TreeWriter`だけが作る。写しも移動もできないので、持つ間はロックを持っている | - |
| `hold_edits` | `public` | なし | 編集のロックを取った`EditGuard`。ほかの`EditGuard`が放されるまで待つ | 失敗しない |
| `add_abandoned` | `public` | `edits`: 持っている編集のロック。`next`: これから公開する次のバージョン。`changed`: ノードを差し替えた inode 番号。`entries`: ディレクトリのエントリの変更（無ければ空） | なし（`void`）。`mark_edited()`し、`changed`について、今のバージョンから`next`への`abandoned_blocks()`を`unused_`へ積む | 失敗しない |
| `add_unused` | `public` | `edits`: 同上。`unused`: 割り当てた ECC ブロックのうち、どのエクステントも占めないブロック | なし（`void`）。`unused_`へ積む | 失敗しない |
| `add_allocated` | `public` | `edits`: 同上。`runs`: 割り当てた run | なし（`void`）。`allocated_`へ積む。次の記録が、その範囲のビットを今の空きから書く（空きに戻した run を積めば、空きと書く） | 失敗しない |
| `add_change` | `public` | `edits`: 同上。`change`: `NamespaceChange` | なし（`void`）。通し番号と今の時刻を入れて`changes_`の末尾に積み、`count_names()`する | 失敗しない |
| `pending_changes` | `public` | `edits`: 同上 | 記録していない`NamespaceChange`の写し（積んだ順） | 失敗しない |
| `take_unique_id` | `public` | `edits`: 同上 | 次に振る UniqueID。返した後に UDF の規則で進める（下位 32 ビットが FFFFFFFFh なら上位 32 ビットを 1 増やし、下位 32 ビットを 16 にする。そうでなければ 1 増やす） | 返す値が`kSubstituteBit − 2`以上（inode 番号が`kSubstituteBit`以上になるか、64 ビットを超える。`kNoSpace`。値を進めない） |
| `is_unrecorded` | `public` | `edits`: 同上。`ino`: 対象 | 今のノードと`recorded_`のノードが違うか | 失敗しない |
| `entry_ecc_block` | `public` | `edits`: 同上。`ino`: 対象 | ディスクに File Entry があれば、それがある ECC ブロックの番号（`MetadataCommitter::ecc_block_of()`）。無ければ`std::nullopt` | 失敗しない |
| `node_load` | `public` | `edits`: 同上。`ino`: 対象 | 今のバージョンのノードを記録するときに要るもの（`NodeLoad`）。`pieces`は、File Entry が無ければその 1 ブロック、Extended Attribute ICB が最後に記録したものと違えばその File Entry と内容、File Entry に収まらないエクステントの一覧の Allocation Extent Descriptor（`extension_blocks_of()`）。ノードが無ければ空の`NodeLoad` | 失敗しない（確保の失敗を除く） |
| `unrecorded_inos` | `public` | `edits`: 同上 | 今のノードと`recorded_`のノードが違う inode 番号（昇順） | 失敗しない |
| `begin_record` | `public` | `edits`: 同上。`selected`: 記録する inode 番号（`unrecorded_inos()`の中から）。`changes`: 記録する`NamespaceChange`の通し番号（`pending_changes()`の中から） | 記録の内容（`Recording`）。`selected`が`unrecorded_inos()`のすべてを含み、`changes`が記録していない`NamespaceChange`のすべてなら、今のバージョンを`target`にする。そうでなければ「設計上の要点」の途中の版を`target`にする。`recording_`に残し、`unused_`と`allocated_`を移し、`NamespaceChange`の通し番号と次に振る UniqueID を入れる。記録するノードの`EditedNode`の量を`placed_ecc_blocks()`で ECC ブロックの数にして、`recording_ecc_blocks_`に足す。今のノードをそのまま記録するものは、`edited_load_`から引く（記録の間に編集すれば、もう一度書き直すものとして数え直す） | 失敗しない |
| `record` | `public` | `recording`: `begin_record()`の結果。`turn`: この記録の`Turn` | 作った File Entry の inode 番号と位置と、空きに戻したブロック（`RecordOutcome`）。編集のロックを持たずに呼ぶ。`base`から`target`への違いから要求（`recording.next_unique_id`を Next UniqueID に入れる）を作り、`turn.wait()`で順番を待ってから（ロックを持たない）、`lock.begin_session()`で取った`DeviceSession`の中で`MetadataCommitter::commit()`を呼ぶ。バージョンは差し替えない | `MetadataCommitter::commit()`の`Error` |
| `end_record` | `public` | `edits`: 同上。`recording`: 同上。`outcome`: 記録の結果（失敗なら`nullptr`） | なし（`void`）。`recording_`を空にし、成功なら`recorded_`を`target`にし、記録した`NamespaceChange`を`changes_`から除いて残りから`names_`と`name_bytes_`を数え直し、`outcome`の位置を`placed_`に入れ、`target`に無いノードを`placed_`から除く。失敗なら`unused`と`allocated`を戻し、`target`から今のバージョンへの`abandoned_blocks()`を`unused_`へ積む（記録の間の編集は、`target`が占めるブロックを積んでいないため）。成功したときは、`edited_`のうち、今のバージョンのノードが`target`と同じもの（作って記録の前に消し、どちらにも無いものを含む）を消す。どちらの場合も`count_edited()`する。`recording_ecc_blocks_`は残す | 失敗しない |
| `settle_recorded` | `public` | `edits`: 同上 | なし（`void`）。`recording_ecc_blocks_`を 0 にする。`Flusher::settle_space()`が、記録の後の空きを読み直すのと同じロックの中で呼ぶ | 失敗しない |
| `mark_edited` | `private` | `edits`: 同上。`next`: これから公開する次のバージョン。`changed`: 変えた inode。`entries`: 同上 | なし。`changed`ごとに`edited_after()`の結果を`edited_`に入れ（時刻は古いほうを残す）、`edited_blocks_`・`edited_load_`を合わせる | 失敗しない |
| `edited_after` | `private` | `ino`: 変えた inode。`next`: 変えた後のノード（除いたなら`nullptr`）。`entries`: 同上 | そのノードを記録するときに要るもの（`EditedNode`）。File Entry の ECC ブロック、Extended Attribute ICB の内容（`recorded_`と違うとき）の ECC ブロックの数、新しく置くブロックの数（「設計上の要点」の「新しく置くブロックの数え方」）。時刻は、`edited_`にあればその値、無ければ今 | 失敗しない |
| `list_bytes_after` | `private` | `next`: 変えた後のディレクトリ。`entries`: 同上 | ディレクトリの内容の長さ。`edited_`に長さがあれば、`entries`の名前ごとに、今と後のどちらにあるかの違いだけを増減する。無ければ全部の名前から求める | 失敗しない |
| `add_load` / `remove_load` | `private static` | `load`: 編集の量。`edited`: ノード 1 つの量 | なし（`void`）。`edited`の同じ名前の欄を、`load`に足す / から引く | 失敗しない |
| `entry_block_of` | `private` | `node`/`ino`: 今のノード | File Entry があれば、それがある Metadata Partition の ECC ブロックの番号（ブロック番号 ÷ 32）。物理 LBA で引く`entry_ecc_block()`の表は、記録の間に書き出しのスレッドが差し替えるので、編集のスレッドからは使えない | 失敗しない |
| `extension_blocks_of` | `-`（匿名名前空間） | `node`: ノード | File Entry に収まらないエクステントを続ける Allocation Extent Descriptor の数。100 個までは 0、超えた分は 125 個ごとに 1 と数える。実際より多めの見積もりである | 失敗しない |
| `count_edited` | `private` | なし | なし（`void`）。`edited_`の各ノードを`edited_after()`で求め直し、`edited_blocks_`と`edited_load_`を作り直す。記録の後は、File Entry のできたノードや、書いた Extended Attribute ICB を数えないためである | 失敗しない |
| `count_names` | `private` | `change`: `NamespaceChange` | なし（`void`）。`edits`ごとに、`names_`からディレクトリと名前の組を除き、名前を足す変更なら入れ、`name_bytes_`を合わせる。足した名前を記録の前に消せば 0 に戻る | 失敗しない |
| `unrecorded_load` | `public` | `edits`: 同上 | 記録していない編集の量（`UnrecordedLoad`） | 失敗しない |
| `load_after` | `public` | `edits`: 同上。`nodes`: 差し替えるか足すノード。`removed`: 除く inode 番号。`entries`: ディレクトリのエントリの変更 | その編集を公開した後の`UnrecordedLoad`（足す名前の長さの和は、今の値のまま）。何も変えない。`SpaceAccount::admits_edit()`に渡す | 失敗しない |
| `placed_ecc_blocks` | `public`（非メンバ関数） | `load`: 編集の量。`singles`: 1 ブロックずつ置くものの数 | 1 回の記録で新しく置くのに要る ECC ブロックの数（「SpaceAccount」の`recorded_need()`の式） | 失敗しない |
| `name_bytes_of` | `public`（非メンバ関数） | `name`: 名前 | 名前 1 つの File Identifier Descriptor の長さの見積もり。固定部の 38 バイトと、符号化した名前の長さの和を 4 の倍数に切り上げる。符号化した長さは、CS0 にした長さである。どの文字も U+00FF 以下なら 1 + 文字数、そうでなければ 1 + UTF-16 にした長さで、255 までとする | 失敗しない |
| `has_embedded_record` | `public` | `edits`: 同上。`ino`: 対象 | 最後に記録したバージョンのノードが、空でない embedded data を持つか | 失敗しない |
| `date_back` | `public` | `edits`: 同上。`ino`: `add_abandoned()`した inode。`since`: そのファイルの最も古い dirty データの時刻 | なし（`void`）。編集の時刻（`since`と`taken`）を`since`より後にしない。`FileEditor`が公開の前に呼ぶ | 失敗しない |
| `edit_times` | `public` | `edits`: 同上 | inode ごとの、記録していない編集の最も古い時刻 | 失敗しない |
| `reserve_unique_id` | `public` | `edits`: 同上。`unique_id`: ジャーナルから戻したノードの UniqueID | なし。次に振る UniqueID を`unique_id`より後にする（下位 32 ビットが 16 未満になれば 16 に進める）。すでに後なら何もしない | 失敗しない |
| `integrity_values` | `public` | `edits`: 同上 | LVID の Close の値。次に振る UniqueID、最後に記録したバージョンのファイル数とディレクトリ数（リンクの無いノードを除く）、空きは`MetadataCommitter::closing_values()`から | 失敗しない |
| `record_journal_key` | `public` | `key`: 識別鍵。`turn`: この記録の`Turn` | なし（`Result<void>`）。編集のロックの中で`integrity_values()`を求めて放し、`turn.wait()`で順番を待ってから、`DeviceSession`の中で`MetadataCommitter::record_journal_key()`を呼ぶ | `MetadataCommitter::record_journal_key()`の`Error` |
| `ecc_blocks_of`（TreeWriter） | `-`（匿名名前空間） | `blocks`: 論理ブロックの数 | ECC ブロックの数（切り上げ） | 失敗しない |
| `has_child` | `-`（匿名名前空間） | `directory`: ディレクトリ。`name`: 名前 | 名前があるか | 失敗しない |
| `list_blocks_of` | `-`（匿名名前空間） | `directory`: ディレクトリ。`bytes`: 内容の長さ。`is_write_once`: BD-R か | 内容の全体を新しい場所へ書き直すブロックの数（「設計上の要点」の「新しく置くブロックの数え方」） | 失敗しない |
| `changed_inos` | `-`（匿名名前空間） | `before`/`after`: 2 つのバージョン | ノードが違う inode 番号（昇順。片方にしか無いものを含む）。同じ区画を指す区画は調べない | 失敗しない |
| `collect_directories` | `-`（匿名名前空間） | `walk`: 要求を組み立てる状態（記録するバージョン・最後に記録したバージョン・`placed_`・先に切り替えるディレクトリ・作るものの添字）。`directory`: 積むディレクトリ。`parent`: その親（ルートは自分）。`request`: 積み先 | なし（`void`）。`directory`と、その下のすべてのディレクトリを親から子の順に辿り、`base`とノードが違うものだけを、ノードの許可と所有者（`owner_of`）と日時と`link_count`を添えて`request.directories`へ積む。File Entry を持たないディレクトリは`created_index()`で`request.created`の添字にする。親を指す FID の UDF Unique ID は`InodeAllocator::unique_id_of()`の下位 32 ビットにする。子は名前・ICB の位置（File Entry を持たなければ添字）・FID の UDF Unique ID・ディレクトリか・隠しかを積む。木に無い子（`tree.node()`が`nullptr`）は積まない。先に切り替えるディレクトリは`switches_first`を立てる | 失敗しない |
| `attribute_change` | `-`（匿名名前空間） | `walk`: 同上。`ino`/`node`: 記録するノード | `AttributeChange`。File Entry を持つノードは、`base`のノードと`embedded`・`icb`それぞれの内容を比べ、違う側だけに今の内容を入れる（ノードが空間を持たなければ空）。`collect_directories`・`collect_files`・`collect_entry`が書き直しに入れる | 失敗しない |
| `created_attributes` | `-`（匿名名前空間） | `node`: 作るノード | `AttributeChange`。ノードの空間の空でない側に内容を入れる。`created_index`が`CreatedEntry::attributes`に入れる | 失敗しない |
| `owner_of` | `-`（匿名名前空間） | `attr`: ノードの属性 | `OwnerAttributes{mode, uid, gid}`。`collect_directories`と`collect_files`が書き直しに入れる | 失敗しない |
| `collect_files` | `-`（匿名名前空間） | `walk`: 同上。`changed`: 違うノードの inode 番号。`request`: 積み先 | なし（`void`）。`changed`のうち、エクステントの列を持つ通常のファイルを、ICB の位置（File Entry を持たなければ添字）・エクステントの列・サイズ・日時（`FileRewrite::times`）・許可と所有者（`owner_of`）・`link_count`・空きに戻すブロック（`released_blocks()`）にして`request.files`へ積む。File Entry を持たず`link_count`が 0 のファイルは積まず、空きに戻すブロックを`request.unused_data`に足す。エクステントの列を持たないノード（embedded data のファイル・シンボリックリンク）は`collect_entry()`へ回す | 失敗しない |
| `collect_entry` | `-`（匿名名前空間） | `walk`/`ino`/`node`/`request`: 同上 | なし（`void`）。File Entry を持てば ICB の位置・許可と所有者・日時・`link_count`を`request.entries`へ積む。持たないシンボリックリンクなら、`created_index()`でリンク先を持つ作るものにする | 失敗しない |
| `collect_removed` | `-`（匿名名前空間） | `walk`: 同上。`changed`: 違うノードの inode 番号。`request`: 積み先 | なし（`void`）。`changed`のうち、`base`にあり`target`に無いノードを、File Entry の位置（持たなければ無し）・ディレクトリか・データのブロック（後のエクステントを空にした`released_blocks()`）にして`request.removed`へ積む | 失敗しない |
| `collect_orphaned` | `-`（匿名名前空間） | `walk`/`changed`/`request`: 同上 | なし（`void`）。`changed`のうち、`target`でリンク数が 0 で File Entry を持つノード（開いたまま名前を除いたもの）を、File Entry の位置・ディレクトリか・データのブロックにして`request.orphaned`へ積む。異常終了の後に空きに戻せるようにするためである（functional-design-journal.md「空きに戻す候補」） | 失敗しない |
| `count_nodes` | `-`（匿名名前空間） | `tree`: 記録するバージョン。`request`: 書き込み先 | なし（`void`）。リンク数が 0 でないノードを数え、ディレクトリの数を`request.directory_count`に、ほかを`request.file_count`に足す（LVID の Implementation Use に入れる） | 失敗しない |
| `created_index` | `-`（匿名名前空間） | `walk`: 同上。`ino`/`node`: 作るノード | `request.created`の添字。無ければ種類・UniqueID（`InodeAllocator::unique_id_of()`）・許可と所有者・日時・`link_count`・リンク先を積んで、その inode 番号を結果の順に覚える | 失敗しない |
| `has_entry` | `-`（匿名名前空間） | `placed`: `placed_`。`ino`/`node`: 対象 | File Entry を持つか。`placed`にあるか、ノードの ICB の位置が (0, 0) でない（マウントで読んだノード） | 失敗しない |
| `location_of` | `-`（匿名名前空間） | 同上 | File Entry の位置。`placed`にあればその値、なければノードの ICB の位置 | 失敗しない |
| `first_unique_id` | `-`（匿名名前空間） | `recorded`: マウントで読んだ LVID の Next UniqueID。`tree`: 今のバージョン | 次に振る UniqueID。`recorded`・`tree`の UniqueID の最大値 + 1・16 の最大で、下位 32 ビットが 16 より小さければ 16 にする。最大値は、代わりの番号でない inode 番号から`InodeAllocator::unique_id_of()`で求める。LVID の値が最初の記録の時点のまま残るディスクでも、既にある UniqueID と重ならないようにするためである | 失敗しない（確保の失敗を除く） |
| `partial_directories` | `private` | `chosen`: 選んだ`NamespaceChange`。`replaced`: 差し替えるノード | 途中の版にするディレクトリ。選んだ`NamespaceChange`の`edits`のディレクトリと、記録していない`NamespaceChange`の`edits`のディレクトリのうち`replaced`にあるもの | 失敗しない |
| `partial_version` | `private` | `current`: 今のバージョン。`selected`: 選んだノード。`chosen`: 選んだ`NamespaceChange`。`removed`: 除くノード | 途中の版のバージョン（「設計上の要点」の図）。`recorded_`に、選んだノードと`partial_directory()`のディレクトリを差し替え、`removed`を除く。`partial_directory()`に通すのは`partial_directories()`のディレクトリである（選んだノードを今のノードのまま記録すると、選ばなかった`NamespaceChange`の変更がディスクに漏れ、`rename`の`NamespaceChange`が分かれるため） | 失敗しない |
| `partial_directory` | `private` | `directory`: ディレクトリ。`selected`: 選んだ`NamespaceChange`（積んだ順）。`current`: 今のバージョン。`replaced`: 差し替えるノード | 途中の版のノード。属性は今のノード（無ければ`recorded_`のノード。どちらにも無ければ`nullptr`）、子は`recorded_`の子に選んだ`NamespaceChange`の変更を`apply_edit()`で順に当て、`keeps_child()`が偽の子を除いた列。そのディレクトリの記録していない`NamespaceChange`をすべて選び、属性が今のノードなら、今のノードをそのまま返す | 失敗しない |
| `apply_edit` | `-`（匿名名前空間） | `children`: 子の列（名前の昇順）。`edit`: 変更 | なし（`void`）。名前を除くか、名前の位置のエントリを置き換えるか入れる | 失敗しない |
| `keeps_child` | `-`（匿名名前空間） | `ino`: 子。`base`: 最後に記録したバージョン。`replaced`: 差し替えるノード | 途中の版に残すか。`base`にある（File Entry を持つ）か、`replaced`にある（この記録で作る）なら残す。`link_count` 0 のノードと木から除いたノードは、どのディレクトリの子にもならないので見ない | 失敗しない |
| `with_children` | `-`（匿名名前空間） | `node`: ノード。`children`: 子の列 | 子の列だけを差し替えたノード | 失敗しない |
| `touches` | `-`（匿名名前空間） | `change`: `NamespaceChange`。`directory`: ディレクトリ | `NamespaceChange`の`edits`がそのディレクトリのエントリを変えるか | 失敗しない |
| `record_of` | `-`（匿名名前空間） | `walk`/`entry`/`child`/`request`: 子のエントリとノード | `DirectoryRecord`。File Entry を持てば位置、持たなければ`created_index()`の添字 | 失敗しない |
| `link_count_of` | `-`（匿名名前空間） | `node`: ノード | File Link Count に書く値（16 ビット） | 失敗しない |
| `Walk` | `-`（匿名名前空間） | - | 要求を組み立てる状態（記録するバージョン・最後に記録したバージョン・`placed_`・先に切り替えるディレクトリ・Physical Partition の番号・作るものの添字と inode 番号） | - |
| `released_by` | `-`（匿名名前空間） | `request`: 記録の要求 | 記録が成功したときに空きに戻るブロック（`unused_data`、書き直したファイルと除いたノードの`released`） | 失敗しない |
| `attribute_icb_of` | `-`（匿名名前空間） | `node`: ノード（`nullptr`でもよい） | Extended Attribute ICB に置く内容。無ければ空 | 失敗しない |
| `kParentIdentifierBytes` / `kPaddingBytes` | `-`（匿名名前空間） | - | ディレクトリの内容の、親を指す File Identifier Descriptor の長さ（40）と、1 ブロックの終わりの詰めの長さ（32） | - |
| `kFirstUniqueId` / `kLowerMask` / `kIdentifierFixedBytes` / `kIdentifierAlignment` / `kMaxEncodedNameBytes` | `-`（匿名名前空間） | - | Next UniqueID の最初の値（16）と、下位 32 ビットの全ビット。`name_bytes_of()`が使う固定部の長さ（38）・そろえる単位（4）・符号化した名前の最大の長さ（255） | - |
| `kContinuationFirst` / `kLeadFirst` / `kSixteenBitLeadFirst` / `kFourByteLeadFirst` | `-`（匿名名前空間） | - | `name_bytes_of()`が UTF-8 のバイトの種類を見分ける境界。続きのバイト（80h）、先頭のバイト（C0h）、16 ビットの符号化が要る文字の先頭（C4h）、4 バイトの文字の先頭（F0h） | - |
| `add_differing` | `-`（匿名名前空間） | `from`/`other`: 2 つのバージョンの同じ番号の区画。`inos`: 積み先 | なし（`void`）。`from`のノードのうち、`other`に無いか違うノードの inode 番号を積む | 失敗しない |
| `extents_in` | `-`（匿名名前空間） | `snapshot`: バージョン。`ino`: 対象 | そのノードのエクステントの列。ノードが無いか、エクステントの列を持たなければ空 | 失敗しない |
| `abandoned_blocks` | `-`（匿名名前空間） | `before`/`next`: 差し替える前と後のバージョン。`changed`: 調べる inode 番号。`recorded`/`recording`: 最後に記録したバージョンと、記録しているバージョン（無ければ空の`Snapshot`）。`physical`: Physical Partition の Partition Reference Number | `changed`のファイルごとに、`before`のエクステントが占めるブロックのうち、`next`・`recorded`・`recording`のどのエクステントも占めないものの範囲の列（`released_blocks()`で求める）。記録の前に割り当て、記録の前に参照されなくなったブロックである | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `source_` | `private` | 今のバージョンを読む |
| `committer_` | `private` | ディスクへの記録 |
| `lock_` | `private` | 記録 1 回のコマンド列を取るロック |
| `edits_` | `private` | 編集のロック。バージョンの差し替えと、次の記録に入れるブロックの記録を、編集と書き出しの間で直列にする |
| `recorded_` | `private` | 最後に記録したバージョン（作ったときは今のバージョン） |
| `recording_` | `private` | 記録しているバージョン（記録の間だけ持つ） |
| `unused_` | `private` | 次の記録で空きに戻すブロック |
| `allocated_` | `private` | 前の記録の後に割り当てたブロック |
| `changes_` | `private` | 記録していない`NamespaceChange`（積んだ順）。記録が成功したら、記録した`NamespaceChange`を除く |
| `next_sequence_` | `private` | 次に振る`NamespaceChange`の通し番号 |
| `next_unique_id_` | `private` | 次に振る UniqueID。記録に入れ、LVID を書くときの Next UniqueID になる |
| `edited_` | `private` | 記録していない編集を持つノード（inode 番号から）。編集のロックで守る |
| `EditedNode::since` / `taken` / `entry_block` / `attribute_ecc_blocks` / `list_bytes` / `single_blocks` / `piece_blocks` / `piece_ecc_blocks` | `private` | 最も古い編集の時刻、今の編集をすべて記録し始めた時刻（記録の間だけ持つ）、File Entry がある ECC ブロックの番号（無ければ値が無い）、記録していない Extended Attribute ICB の内容が占める ECC ブロックの数、ディレクトリの内容の長さ（ディレクトリでなければ値が無い）、新しく置くブロックの数（`UnrecordedLoad`の同じ名前の欄に足す分） |
| `edited_blocks_` / `edited_load_` | `private` | `edited_`の`entry_block`の集合と、`attribute_ecc_blocks`・新しく置くブロックの数の和 |
| `recording_ecc_blocks_` | `private` | 記録の途中のものが使う ECC ブロックの数。`begin_record()`が足し、`settle_recorded()`が 0 にする |
| `names_` / `name_bytes_` | `private` | 記録していない`NamespaceChange`が足す名前（ディレクトリの inode 番号と名前の組）と、その`name_bytes_of()`の和 |
| `placed_` | `private` | このマウントで作って記録した File Entry の位置（inode 番号から）。書き換えるのは、書き出しのスレッドが編集のロックを持って呼ぶ`end_record()`だけである。`record()`は同じスレッドなので、編集のロックを持たずに読む。編集のスレッドは、編集のロックを持って読む（`entry_block_of()`） |
| `EntryEdit::directory` / `name` / `entry` | `public` | 変えるディレクトリ、名前、入れるエントリ（無ければ除く） |
| `NamespaceChange::sequence` / `made` / `edits` / `members` / `removed` / `first` | `public` | 通し番号、積んだ時刻、エントリの変更、File Entry を書くノード（ディレクトリを含み、`link_count` 0 のノードと除いたノードを含まない。最大 4）、除いたノード、先に切り替えるディレクトリ |
| `Recording::fills_gaps` / `max_gap_writes` | `public` | 使っている ECC ブロックの空いたブロックにも入れるか、半分以上空いた ECC ブロックへの`WRITE(12)`の数の上限（「Flusher」の`gap_writes_limit()`）。`record()`が`CommitRequest`の同じ名前の欄に写す |
| `Recording::fresh_blocks` / `spare_ecc_blocks` | `public` | 全体が空いた ECC ブロックに置くブロックの数の見込みと、空きを残したまま Metadata File を伸ばすのに使ってよい ECC ブロックの数。`CommitRequest`の同じ名前の欄に写す |
| `NodeLoad::entry_block` / `pieces` / `list_blocks` | `public` | ノード 1 つの記録に要るもの。File Entry がある ECC ブロックの番号（無ければ値が無い）、新しく置くもの（ディレクトリの内容を除く）の続くブロック数、ディレクトリの内容の全体のブロック数（File Entry に収まれば 0） |
| `Recording::changes` / `first` / `next_unique_id` | `public` | 記録する`NamespaceChange`の通し番号、先に切り替えるディレクトリ（選んだ`NamespaceChange`の`first`。`record()`は編集のロックを持たないので、`NamespaceChange`を読まずにここから取る）、LVID に記録する Next UniqueID |
| `RecordOutcome::placed` / `released` | `public` | 作った File Entry の inode 番号と位置、空きに戻したブロック |
| `UnrecordedLoad::nodes` / `entry_ecc_blocks` / `attribute_ecc_blocks` / `name_bytes` / `single_blocks` / `piece_blocks` / `piece_ecc_blocks` / `recording_ecc_blocks` | `public` | 記録していない編集を持つノードの数、その File Entry がある異なる ECC ブロックの数、Extended Attribute ICB の内容が占める ECC ブロックの数、足す名前の File Identifier Descriptor の長さの和、1 ブロックずつ新しく置くものの数、続けて新しく置くもののブロック数の和、それを 1 つずつ切り上げた ECC ブロックの数の和、記録の途中のものが使う ECC ブロックの数 |

**依存関係**: `SnapshotSource` / `Snapshot` / `MetadataTree` / `InodeAllocator` / `MetadataCommitter`（functional-design-udf-tree.md） / `DeviceIoLock` / `ReadOrder`（`Turn`） / `extent_edit`

**設計上の要点**:
- **編集の時刻を inode ごとに持つ**（`edit_times()`）。`add_abandoned()`が、変えた inode の時刻を入れる（あれば古いほうを残す）。`end_record()`は、記録した inode のうち、記録の間に編集されなかったもの（今のバージョンのノードが記録したノードと同じもの）の時刻を消す。記録の間に編集されたものは、残るのが記録を始めた後の編集だけなので、時刻を記録を始めた時刻（`EditedNode::taken`）に進める。一部の`NamespaceChange`だけを記録したディレクトリの時刻は進めない。dirty を持つファイルの編集は、最も古い dirty データの時刻まで古くする（`date_back()`）。穴あけなどで dirty データを捨てても、書いて伸びたサイズのように残る変更が、書き込みのレコードにあるためである。時刻はレコードを書く前に編集のロックの中で入れるので、ジャーナルの古い部分を消す境目に使える（functional-design-journal.md「古い部分を消す」）
- **新しく置くブロックの数え方**（`edited_after()`）: `SpaceAccount`が、編集を記録できるかを、公開する前に決めるのに使う。
  - 1 ブロックずつ置くもの: File Entry を持たず`link_count`が 1 以上のノードの File Entry と、書き直す Extended Attribute ICB の File Entry
  - 続けて置くもの: 書き直す Extended Attribute ICB の内容と、ディレクトリの内容。Extended Attribute ICB の内容は、最後の ECC ブロックが埋まると次の File Entry が新しい ECC ブロックから始まるので、内容の ECC ブロックの数（切り捨て）に 1 を足して数える
  - ディレクトリの内容は、親の 40 バイトと名前ごとの`name_bytes_of()`の和に、1 ブロックにつき 32 バイト（ブロックの終わりの詰め）を足した長さから求める。File Entry に収まれば 0 とする。1 ECC ブロックを超えれば、Allocation Extent Descriptor の 1 ブロックを足す。BD-R は、変わったブロックだけを置き換えるとき消した名前の分も残るので、2 倍にする
  - ディレクトリの内容の長さは`edited_`に持ち、最初の 1 回だけ全部の名前から求める。多数のファイルを消す時間が、個数の 2 乗で増えないようにするためである
- `record_journal_key()`は`record()`と同じく、呼び出し側が取った`Turn`を受け取り、ほかのロックを持たずに待つ。`KeyRecorder`は`ReadOrder`を持つ`Flusher`が実装し、ここを呼ぶ（「Flusher」）
- **編集は記録せずに公開し、次の記録で一緒に記録する**（PRD F-25 の dirty データにメタデータを含む）。記録するものは、公開済みのバージョンと最後に記録したバージョン（`recorded_`）との差から決める
- **差の一部だけを記録できる**（`begin_record()`）。1 回の記録に入れる変更を、呼び出し側が上限までにするためである（「Flusher」の「1 回の記録の上限」）。一部だけを記録した後の`recorded_`は、公開したことの無いバージョンになる。公開済みのバージョンは変えない
- **編集のロックは RAM 上の処理の間だけ持ち、`Turn`の待ちとディスク I/O の間は持たない**（PRD F-20）。`EditGuard`を引数に取ることで、ロックを持たずに呼べないようにする。
  PRD F-20 のロック階層の「書き手直列化ロック」（順位 1）に当たる
- **記録の間に公開された編集は、次の記録で記録する**。記録しているバージョンは不変なので、編集を待たせる必要が無い。記録の途中のディレクトリをもう一度変えると、内容を 2 回書くので、`unrecorded_load()`は両方を数える
- **要求に入れるもの**: `base`と`target`でノードが違うディレクトリとファイルである。記録はディレクトリとファイルの File Entry を同じ位置で上書きし、
  ディレクトリは内容を、ファイルは Allocation Descriptor を書き直すので、ノードが変わっていないものは書き直さなくてよい（functional-design-udf-tree.md「MetadataCommitter」）。エクステントの列を持たないノードは、許可・所有者・日時・`link_count`だけを書き直す（`collect_entry()`）。
  File Entry を持たないノードは作るもの（`CommitRequest::created`）にし、`target`に無いノードは除いたもの（`CommitRequest::removed`）にする。ファイルの数とディレクトリの数は`target`の`link_count`が 1 以上のノードから数える
- **記録は、読み出しと同じ`Turn`の順番を待ってから行う**（PRD F-20「ディスクへの I/O は、発生した順に行う」）。記録のコマンド列が、先に並んだ読み出しを追い越さないためである。
  公開は`Turn`を取る前なので、記録の後に空きに戻すブロックを指すバージョンを持つ読み出しは、すべて記録より前に並んでいる
- **記録するのは書き出しのスレッドだけなので、記録どうしは重ならない**。`DeviceSession`の中ではほかのロックは取らない（PRD F-20 は、デバイス I/O ロックの保持中に Logger 以外のロックを取らないことを定める）
- **名前空間の変更は`NamespaceChange`を単位に記録する**。`NamespaceEditor`が操作 1 つにつき 1 つ積む。1 つの`NamespaceChange`の途中で記録を分けると、異なるディレクトリ間の`rename`で移動元だけを記録したディスクが、どちらのディレクトリにも無い状態になるためである（PRD F-32）。
  記録するものは、同じノードに関わる`NamespaceChange`の順を保って選ぶ（「FlushSelection」）。同じディレクトリへの変更を行った順に当てるためである
- **ディレクトリは途中の版で記録する**（`begin_record()`）。選んだ`NamespaceChange`の変更だけを、最後に記録したバージョンのディレクトリの子に当てる。1 つのディレクトリへの多くの変更を複数の記録に分けるためである（記録の大きさの上限は「Flusher」）。

  ```mermaid
  flowchart TD
    A["最後に記録したバージョン（recorded_）"] --> B["選んだ NamespaceChange の removed を除く"]
    B --> C["選んだノード（NamespaceChange の members と単独で選んだもの）を今のノードに差し替える"]
    C --> D{"選んだ NamespaceChange の edits に出るディレクトリと、選んだディレクトリのうち選ばなかった NamespaceChange の edits に出るもの D ごと"}
    D --> E["子 = recorded_ の D の子（無ければ空）に、選んだ NamespaceChange の D への edits を積んだ順に当てる"]
    E --> F["子のうち、File Entry を持たず、この記録でも作らないものを外す"]
    F --> G{"D の記録していない NamespaceChange をすべて選び、D が今のバージョンにある"}
    G -- はい --> H["今の D のノードをそのまま使う"]
    G -- いいえ --> I["今の D（無ければ recorded_ の D）の属性と、作った子の列のノードを作る"]
    H --> J["記録するバージョン"]
    I --> J
  ```

  「File Entry を持つ」は、マウントで読んだノードか、このマウントで作って記録した（`placed_`）ことをいう。「この記録で作る」は、選んだノードで、記録するバージョンにあり、`link_count`が 1 以上で、File Entry を持たないことをいう。
  File Entry の無い子を外すので、どの記録の後でも、ディスク上のどの File Identifier Descriptor も読める File Entry を指す。途中の版は公開したことの無いノードであり、今のノードと違うので、そのディレクトリは記録していない編集を持つまま残る
- **Extended Attributes Space は、変わった側だけを記録する**（`attribute_change()`）。Extended Attribute ICB を書き直すと新しい位置に書くため、変わっていない側を書き直さない。作るものの空間は`CreatedEntry`に入れる（作るシンボリックリンクは`CreatedEntry`だけになるため）
- **作った File Entry の位置は`placed_`に持つ**。位置は記録のときに`MetadataCommitter`が割り当てる（functional-design-udf-tree.md「MetadataCommitter」）。`Node`は不変で、位置を書き換えたバージョンを書き出しのスレッドが公開すると、編集と別の公開が生じるためである。
  マウントで読んだノードは`Node::icb()`が位置を持つ。作ったノードの`Node::icb()`は (0, 0) のままである
- **`link_count`が 0 のノード（開いたまま最後のリンクを消したファイル）には File Entry を作らない**。どの File Identifier Descriptor からも指されないためである。既に File Entry を持てば、ほかのファイルと同じく書き直す（どこからも指されないので、書き直しても読まれない）。
  書き出したデータの領域は、記録のたびに Unallocated Space Bitmap に使用中と書き、ノードを木から除いた`NamespaceChange`の記録で空きに戻す（`collect_removed()`）
- **UniqueID は作るときに振る**（`take_unique_id()`。UDF の Next UniqueID の規則）。値は作ったノードの inode 番号になり、記録の成否で変わらない。次に振る値はマウントの間`next_unique_id_`が持つので、記録に失敗した間に振った値も、そのマウントでは再び振らない（異常終了の後は functional-design-algorithms.md「新しいファイルの番号」）
- **木から除いたノードの File Entry・Allocation Extent Descriptor・ディレクトリの内容・データの領域は、除いた`NamespaceChange`を記録したときに空きに戻す**（`collect_removed()`）。親ディレクトリを切り替えた後に`MetadataCommitter`が戻す。除いたノード自身は選ばないので、記録する数の上限の枠を使わない
- **空きに戻すブロックは、`base`と`target`のエクステントの差で決める**（`released_blocks()`）。書き出しで置き換えた範囲の古いブロックと、縮小・穴あけ・範囲の削除で外したブロックがこれに当たる
- **記録の前に割り当てて記録の前に参照されなくなったブロック（予約した後に縮小した範囲など）は、公開のたびに`abandoned_blocks()`で拾い、次の記録で空きに戻す**。最後に記録したバージョンに無いので、`released_blocks()`では拾えないためである。
  記録しているバージョン（`recording_`）が占めるブロックを除くのは、記録が成功するとディスクがそのブロックを指すためである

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
    static constexpr std::uint64_t kInitialWindow = std::uint64_t{256} * 1024;
    static constexpr std::uint64_t kMaxWindow = std::uint64_t{4} * 1024 * 1024;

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
- ディスクに記録された xattr を見せる。`user.DOSATTRIB` の記録が無ければ、`get()` だけが UDF の欄から合成した値を返す (F-16)
- `trusted.*` へのアクセス可否を、リクエストの資格情報から判定する

**インターフェース**:
```cpp
[[nodiscard]] std::vector<XattrEntry> collect_xattrs(const ExtendedAttributeSpaces* spaces,
                                                    Logger& log);

class XattrView {
public:
    XattrView(const Node& node, const RequestContext& context);

    [[nodiscard]] Result<std::size_t> list(std::span<char> out) const;
    [[nodiscard]] Result<std::size_t> get(std::string_view name, std::span<std::byte> out) const;

private:
    [[nodiscard]] const XattrEntry* find_stored(std::string_view name) const noexcept;

    std::vector<XattrEntry> entries_;
    InodeAttr attr_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `XattrView()`（コンストラクタ） | `public` | `node`: 対象ノード。`context`: 要求元の資格情報（`trusted.*`可否の判定に使う） | 構築時に`node.xattr_spaces()`を解析して`entries_`を得て、`node.attr()`を`attr_`にコピーする | - |
| `list` | `public` | `out`: 書き込み先。空のスパンは必要バイト数の問い合わせとして扱う | 見せてよい、記録された属性の名前をNUL終端で連ねた必要バイト数。合成した`user.DOSATTRIB`は含めない | `out`が足りなければ`kBufferTooSmall` |
| `get` | `public` | `name`: 名前空間を含む完全名。`out`: 書き込み先。空のスパンは必要バイト数の問い合わせとして扱う | 値のバイト数。記録された値が無く、名前が`user.DOSATTRIB`なら、`synthesize_dosattrib()`の値 | 記録された値も合成した値も無ければ`kNoXattr`、`out`が足りなければ`kBufferTooSmall` |
| `find_stored` | `private` | `name`: 探す完全名 | 一致する`XattrEntry`。無ければ`nullptr` | 失敗しない |
| `copy_value` | `-`（匿名名前空間） | `value`: 値。`out`: 書き込み先 | 値のバイト数。`out`が空なら書かない | `out`が足りなければ`kBufferTooSmall` |
| `synthesize_dosattrib` | `-`（匿名名前空間） | `attr`: ノードの属性 | 合成した`user.DOSATTRIB`の 24 バイトの値（functional-design-algorithms.md「7.」）。通常のファイルでもディレクトリでもなければ`std::nullopt` | 失敗しない |
| `creation_ticks_of` | `-`（匿名名前空間） | `times`: ノードの日時 | 生成日時を、1601-01-01 UTC からの 100 ナノ秒の数にしたもの。無い・`create_invalid`が立っている・1601 年より前なら`std::nullopt` | 失敗しない |
| `put_le` | `-`（匿名名前空間） | `field`: 欄。`value`: 値 | なし（`void`）。欄の長さだけ、リトルエンディアンで書く | 失敗しない |
| `collect` | `-`（匿名名前空間） | `node`/`context`: コンストラクタと同じ | `collect_xattrs()`の結果から、`CAP_SYS_ADMIN`を持たない要求元に対して`trusted.`で始まるものを除いた列 | 失敗しない |
| `collect_xattrs` | `public`（非メンバ関数） | `spaces`: ノードの Extended Attributes Space（無ければ`nullptr`）。`log`: 解析の WARNING の出し先 | 2 つの領域を`ExtendedAttributeParser`で解析し、まとめて`XattrMapper`で写した属性の列（`trusted.`も含む）。`spaces`が`nullptr`なら空。`XattrEditor`・`FileEditor`・`NamespaceEditor`も今の属性を読むのに使う | 失敗しない（解析の失敗はマウント時に記録済みのため、件数だけを数える記録先へ渡して捨てる） |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `entries_` | `private` | 構築時に`Node::xattr_spaces()`を解析して得た Extended Attribute の一覧 |
| `attr_` | `private` | ノードの属性。`user.DOSATTRIB`の合成に使う |

**依存関係**: `Node`(参照のみ)/ `InodeAttr` / `RequestContext`

**設計上の要点**:
- リクエストのスコープで生成する軽量オブジェクトとし、状態を持ち越さない
- 実体は `Node::xattr_spaces()` が返す生バイト列を `XattrMapper` で解析して得る。
  ディスクリードは発生しない (F-15)
- 解決順序(記録された値 → 合成 → `ENODATA`)と、合成した値を一覧に出さない理由は`functional-design-algorithms.md`
  「7. `user.DOSATTRIB` の合成 (F-16)」を参照
- 合成に使うのは、ノードの種類・隠しか・生成日時だけである。`AttrPolicy` が変えない欄なので、`AttrPolicy::apply()` を通さなくても `stat(2)` の値と食い違わない (F-21)
- `buf.size() == 0` は必要バイト数の問い合わせであり、不足時は `ERANGE` (F-15)

## XattrEditor

**説明**: `setxattr(2)`・`removexattr(2)`を、RAM 上のバージョンに反映する（PRD F-28・F-29）。ディスクへは書かない。
ノードの Extended Attributes Space を`with_xattr()`（functional-design-udf-descriptor.md「xattr_space」）で組み直したノードを公開し、書き出しのスレッドの次のラウンドが記録する（PRD F-25）。読み書きできるマウントのときだけ`main()`が作り、`FuseAdapter`が呼ぶ。

**責務**:
- 名前・値・フラグを確かめ、今の属性に対して設定・削除できるかを決める
- Access ACL の設定では、許可ビットを ACL に合わせ、許可ビットだけで表せる ACL は記録しない
- 組み直した空間と属性変更日時を入れたノードを、編集のロックの中で公開する

**インターフェース**:
```cpp
enum class XattrSetMode : std::uint8_t { kAny, kCreate, kReplace };

[[nodiscard]] std::size_t attribute_room(const Node& node);

class XattrEditor {
 public:
  XattrEditor(SnapshotSource& source, TreeWriter& writer, SpaceAccount& space,
              Logger& logger) noexcept;

  [[nodiscard]] Result<void> set(Ino ino, std::string_view name, std::span<const std::byte> value,
                                 XattrSetMode mode);
  [[nodiscard]] Result<void> remove(Ino ino, std::string_view name);
  void set_journal(JournalSink* journal) noexcept;
  [[nodiscard]] Result<void> replay(const NodeRecord& record);

 private:
  [[nodiscard]] Result<void> apply(Ino ino, std::string_view name,
                                   std::optional<std::span<const std::byte>> value,
                                   XattrSetMode mode);
  [[nodiscard]] Result<void> admit(const EditGuard& edits, const Node& node,
                                   const std::shared_ptr<const Node>& next);

  SnapshotSource& source_;
  TreeWriter& writer_;
  SpaceAccount& space_;
  Logger& logger_;
  JournalSink* journal_ = nullptr;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `XattrEditor()`（コンストラクタ） | `public` | `source`: バージョンの保持者。`writer`: 編集のロック。`space`: 使える空き。`logger`: `collect_xattrs()`に渡す | - | - |
| `set` | `public` | `ino`: 対象。`name`: 名前。`value`: 値。`mode`: `XATTR_CREATE`（`kCreate`）・`XATTR_REPLACE`（`kReplace`）・どちらでもない（`kAny`） | なし（`Result<void>`）。`apply()`に値を渡す | `apply()`の`Error` |
| `remove` | `public` | `ino`: 対象。`name`: 名前 | なし（`Result<void>`）。`apply()`に値なしで渡す | `apply()`の`Error` |
| `set_journal` | `public` | `journal`: 変更のログ（無ければ`nullptr`） | なし。要求を受ける前に入れる | 失敗しない |
| `replay` | `public` | `record`: ノードの値のレコード | なし（`Result<void>`）。編集のロックを持って、ノードの許可・所有者・グループ・日時と Extended Attributes Space（空なら持たない）をレコードの値にしたノードを作り、`admit()`してから、`TreeWriter::add_abandoned()`で編集の時刻を入れて公開する | ノードが無い（`kNotFound`）。`admit()`の`Error` |
| `admit` | `private` | `edits`: 持っている編集のロック。`node`: 今のノード。`next`: 差し替えるノード | なし（`Result<void>`）。Extended Attribute ICB の内容（`icb_bytes_of()`）が今より大きくなれば、ノード 1 つと新しい icb 側の ECC ブロック数を`SpaceAccount::admits_load()`に問う。続けて、`TreeWriter::load_after()`を`admits_edit()`に問う | 入らない（`kNoSpace`） |
| `apply` | `private` | `ino`/`name`/`mode`: 同上。`value`: 値（無ければ削除） | なし（`Result<void>`）。`check_name()`の後、編集のロックを持って、ノードを引き、`collect_xattrs()`で今の属性を読んで`check_presence()`で確かめ、`apply_access_acl()`で Access ACL を許可ビットに合わせる（許可ビットだけで表せる ACL は記録せず、名前を除く）。`with_xattr()`に`attribute_room()`を渡して空間を作る。空間（両方が空なら持たない）・許可・属性変更日時（今の時刻）を入れたノードを作り、`admit()`してから、次のバージョンを作り、`TreeWriter::add_abandoned()`で編集の時刻を入れ、変更のログがあればノードの値のレコード（`node_value_of()`）を書いてから、`SnapshotSource::publish()`で公開する | `check_name()`の`Error`。ノードが無い（`kNotFound`）。`kCreate`で名前がある（`kExists`）。`kReplace`か削除で名前が無い（`kNoXattr`）。`parse_acl()`・`with_xattr()`の`Error`。使える空きに入らない（`kNoSpace`） |
| `attribute_room` | `public`（非メンバ関数） | `node`: ノード | File Entry に Extended Attributes 欄として置ける大きさ。シンボリックリンクは 0（xattr はすべて Extended Attribute ICB に置く。リンク先の長さを求めない）。ほかは 2048 から Extended File Entry の固定部（216）を引き、ディレクトリでない embedded data のファイルは内容の長さ、ほかは`long_ad` 2 つ（32）を引いた値。0 を下回れば 0。`FileEditor`・`NamespaceEditor`も使う | 失敗しない |
| `check_name` | `-`（匿名名前空間） | `name`: 名前。`value`: 値（無ければ削除） | なし（`Result<void>`） | 255 バイトを超える・値が 64 KiB を超える（`kTooBig`）。`user.udf.`で始まる（`kPermissionDenied`）。`user.`・`security.`・`trusted.`で始まらず、`kAccessAclName`・`kDefaultAclName`でもない（`kNotSupported`） |
| `icb_bytes_of` | `-`（匿名名前空間） | `node`: ノード | Extended Attribute ICB の内容のバイト数。空間を持たなければ 0 | 失敗しない |
| `check_presence` | `-`（匿名名前空間） | `current`: 今の属性。`name`/`mode`: 同上（削除は`kReplace`） | なし（`Result<void>`） | `kCreate`で名前がある（`kExists`）、`kReplace`で名前が無い（`kNoXattr`） |
| `apply_access_acl` | `-`（匿名名前空間） | `name`/`value`: 同上。`attr`: 書き換える属性。`stored`: 記録する値（書き換える） | なし（`Result<void>`）。`kAccessAclName`の設定なら`parse_acl()`し、許可を`permission_bits_of()`にし、`is_mode_equivalent()`なら`stored`を無くす。ほかは何もしない | `parse_acl()`の`Error` |
| `now_file_time` | `-`（匿名名前空間） | なし | 今の時刻（マイクロ秒に切り捨て） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `source_` 〜 `logger_` | `private` | コンストラクタで受けたもの |
| `journal_` | `private` | 変更のログ。無ければレコードを書かない |

**依存関係**: `SnapshotSource` / `Snapshot` / `MetadataTree` / `Node` / `TreeWriter`（`EditGuard`・`add_abandoned`） / `SpaceAccount` / `JournalSink` / journal_format（`node_value_of`） / `collect_xattrs()` / `posix_acl` / `xattr_space`（UDF レイヤー）

**設計上の要点**:
- **公開するとき、ノードの値のレコードを編集のロックの中で`JournalSink::on_change()`に渡し、その前に`TreeWriter::add_abandoned()`で編集の時刻を入れる**。`replay()`は、レコードの値で Extended Attributes Space と属性を置き換えて公開する
- **確かめる・作る・公開するを、編集のロックを 1 回持つ間に行う**。同じファイルへの`setxattr`が重なっても、片方の変更を失わない
- **値はディスクへ書かずに公開する**。書き出しのスレッドの次のラウンドが`TreeWriter`の差として記録する。応答は記録を待たない（PRD F-25）
- **`user.udf.`の名前は、ある・無いによらず書き込みも削除も拒む**（PRD F-28）。書けば、ほかの OS が書いた同じ名前の属性と取り違えるためである
- **Access ACL は許可ビットに合わせ、許可ビットだけで表せる ACL は記録しない**（PRD F-29）。ACL の削除では許可ビットを変えない
- **公開は`SpaceAccount::Change`を持って行い、`replace()`で編集の量を知らせる**。Extended Attribute ICB の内容が使う場所を、使える空きから引くためである
- **空きは、設定と削除の時点で確かめる**（`admit()`）。大きくならない設定と削除も、icb 側の内容かディレクトリの内容を書き直す場所が要ることがある。Extended Attribute ICB は書き直すたびに全体を新しい位置へ書くので、増えた分ではなく全体を数える。記録のときに足りないと分かっても、`setxattr`の応答は済んでいるためである

## posix_acl（`posix_acl.hpp`）

**説明**: Linux の xattr の形式の POSIX ACL（版 2 の 4 バイトの後に、tag 2・perm 2・id 4 の項目）を解き、許可ビットとの対応を求める非メンバ関数（PRD F-29）。I/O を持たない。

**インターフェース**:
```cpp
inline constexpr std::string_view kAccessAclName = "system.posix_acl_access";
inline constexpr std::string_view kDefaultAclName = "system.posix_acl_default";
inline constexpr std::uint16_t kAclUserObj = 0x01;
inline constexpr std::uint16_t kAclUser = 0x02;
inline constexpr std::uint16_t kAclGroupObj = 0x04;
inline constexpr std::uint16_t kAclGroup = 0x08;
inline constexpr std::uint16_t kAclMask = 0x10;
inline constexpr std::uint16_t kAclOther = 0x20;

struct AclEntry {
  std::uint16_t tag = 0;
  std::uint16_t permissions = 0;
  std::uint32_t id = 0;
  friend bool operator==(const AclEntry&, const AclEntry&) = default;
};

[[nodiscard]] Result<std::vector<AclEntry>> parse_acl(std::span<const std::byte> value);
[[nodiscard]] std::vector<std::byte> encode_acl(std::span<const AclEntry> entries);
[[nodiscard]] bool is_mode_equivalent(std::span<const AclEntry> entries) noexcept;
[[nodiscard]] std::uint32_t permission_bits_of(std::span<const AclEntry> entries) noexcept;
[[nodiscard]] std::vector<AclEntry> with_permission_bits(std::span<const AclEntry> entries,
                                                         std::uint32_t mode);
[[nodiscard]] std::vector<AclEntry> inherited_acl(std::span<const AclEntry> defaults,
                                                  std::uint32_t& mode);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `parse_acl` | `public` | `value`: xattr の値 | 項目の列 | 版が 2 でない、長さが項目の倍数でない、`ACL_USER_OBJ`・`ACL_GROUP_OBJ`・`ACL_OTHER`のどれかが無い（`kInvalidOption`） |
| `encode_acl` | `public` | `entries`: 項目の列 | xattr の値 | 失敗しない |
| `is_mode_equivalent` | `public` | 同上 | `ACL_USER_OBJ`・`ACL_GROUP_OBJ`・`ACL_OTHER`だけか（許可ビットだけで表せるか） | 失敗しない |
| `permission_bits_of` | `public` | 同上 | 所有者（`ACL_USER_OBJ`）・グループ（`ACL_MASK`があればそれ、無ければ`ACL_GROUP_OBJ`）・その他（`ACL_OTHER`）の rwx の 9 ビット | 失敗しない |
| `with_permission_bits` | `public` | `entries`: 同上。`mode`: 新しい許可 | `ACL_USER_OBJ`・グループの項目（同上）・`ACL_OTHER`を`mode`の各 3 ビットにした列（`chmod`） | 失敗しない |
| `inherited_acl` | `public` | `defaults`: 親の Default ACL。`mode`: 作るものの許可（書き換える） | 受け継ぐ Access ACL。`ACL_USER_OBJ`・グループの項目・`ACL_OTHER`の許可を`mode`の対応する 3 ビットと AND し、`mode`のその 3 ビットも ACL の値にする。許可の外のビットは変えない | 失敗しない |
| `has_tag` / `group_class_tag` / `permissions_of` | `-`（匿名名前空間） | `entries`: 同上。`tag`: 種類 | その種類の項目があるか / グループの許可を持つ項目の種類 / その種類の許可（無ければ 0） | 失敗しない |
| `mask_class` / `set_class` | `-`（匿名名前空間） | `entries`: 書き換える列。`tag`: 種類。`mode`/`shift` または `permissions` | なし（`void`）。その種類の許可を`mode`の 3 ビットと AND して`mode`にも戻す / 許可を入れる | 失敗しない |
| `le_at` / `push_le` / `invalid_acl` | `-`（匿名名前空間） | - | リトルエンディアンの読み書き、`kInvalidOption`の`Error` | 失敗しない |

**依存関係**: なし

**設計上の要点**:
- **形式は Linux の xattr の形式のまま記録する**（PRD F-29）
- **グループの許可ビットは、`ACL_MASK`があればそれと対応させる**。`ls -l`の表示と、ACL を解さない実装（File Entry の Permissions を読む）の判定がこれになる

---

## unrecorded_check

**説明**: 記録済み範囲の外を指すファイルの判定と、マウント時の一括検証を置く (F-19)。
マウント（`MountLifecycle`）と `rurifs-dump` の表示用ツリー（`build_tree_view()`）が同じ判定を使う。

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
| `report_files_referencing_unrecorded` | `logger`: 出力先。`found`: 集めた結果 | なし（`void`）。`count`が 0 なら何も出さない。1 以上なら WARNING で`<count> files reference unrecorded areas`、`first_paths`を 1 件 1 行（先頭に 2 文字の空白）、`count`がパスの件数を超えれば`  ... <残りの数> more (truncated; see rurifs-dump --section=tree)`を出す | 失敗しない |
| `visit`（匿名名前空間） | `walk`: 走査の状態（ツリー・変換・記録済み範囲・上限・結果・祖先の ino）。`node`: 辿るノード。`path`: その絶対パス | なし（`void`）。`refers_to_unrecorded()`が真なら数えてパスを積み、子を`find_files_referencing_unrecorded`の順で辿る | 失敗しない |
| `extent_refers_to_unrecorded`（匿名名前空間） | `extent`: エクステント 1 つ。`partitions`/`range`: `refers_to_unrecorded`と同じ | `refers_to_unrecorded`の判定をエクステント 1 つについて行った結果 | 失敗しない |
| `child_path`（匿名名前空間） | `parent`: 親の絶対パス。`name`: 子の名前 | 親がルートなら`/`の直後に、それ以外は`/`を挟んで名前をつないだパス | 失敗しない |

非メンバ関数群と値型のため、アクセス列・フィールド一覧の対象外とする。

**依存関係**: `MetadataTree` / `Node` / `FileExtent` / `PartitionMapper`（UDF レイヤー） / `RecordedRangeMap`（ブロック / キャッシュレイヤー） / `Logger`

**設計上の要点**:
- **ディスクを読まない**。判定と走査は装置を受け取らず、RAM 上のツリーと記録済み範囲だけで行う。マウント時間を悪化させないためである (F-19)
- WARNING を組み立てる処理をマウント（`MountLifecycle`）ではなくここに置くのは、マウントのテストが全域を記録済みの仮想ディスクイメージでしか起動できず、
  範囲外のファイルを作れないためである。出す内容はここで検証する
- 出すパスを 5 件に限るのは、未記録を指すファイルが多いディスクでログを埋めないためである。全件は `rurifs-dump --section=tree` の ` [unrecorded]` の印で確かめられる

## journal_format（`journal_format.hpp`）

**説明**: ホスト側ジャーナルのレコードの値と、`.seg` のバイト列との間の変換（functional-design-journal-format.md）。I/O を行わない。

**インターフェース**:
```cpp
inline constexpr std::size_t kSegmentHeaderBytes = 64;
inline constexpr std::size_t kRecordHeaderBytes = 32;

enum class JournalLog : std::uint8_t { kChanges = 1, kDisc = 2 };
enum class StopReason : std::uint8_t { kLimit = 1, kHostIo = 2, kNotReplayed = 3 };

struct NodeValue {
  Ino ino = 0;
  FileKind kind = FileKind::kRegular;
  std::uint64_t unique_id = 0;
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint32_t link_count = 0;
  std::uint64_t size = 0;
  Timestamps times;
  std::string symlink_target;
  ExtendedAttributeSpaces spaces;
};

struct EntryValue {
  Ino directory = 0;
  std::string name;
  std::optional<DirEntry> entry;   // 無ければ名前を除いた
};

struct DataRecord { Ino ino = 0; std::uint64_t offset = 0; std::vector<std::byte> bytes; };
struct NamespaceRecord { std::vector<EntryValue> entries; std::vector<NodeValue> nodes; std::vector<Ino> removed; };
struct AttributeRecord { Ino ino = 0; AttrChange change; };
struct AllocateRecord { Ino ino = 0; FallocateMode mode = FallocateMode::kReserve; std::uint64_t offset = 0; std::uint64_t length = 0; };
struct NodeRecord { NodeValue node; };
struct BeginMarker { bool is_resumed = false; };
struct StopMarker { StopReason reason = StopReason::kLimit; };
struct UnrecordedFrom { Ino ino = 0; std::uint64_t first = 0; };
struct RecordedMarker { std::uint64_t through = 0; std::vector<UnrecordedFrom> unrecorded; };
struct WatchedBlock { Lba lba = 0; std::uint64_t crc = 0; };
struct StateRecord { std::vector<WatchedBlock> blocks; std::optional<std::uint64_t> recorded_blocks; bool is_applicable = true; BlockCandidates candidates{}; };
struct AppendNotice { Lba first = 0; std::uint32_t blocks = 0; };
struct OverwriteImage { Lba lba = 0; std::vector<std::byte> bytes; };
struct OverwriteRecord { std::vector<OverwriteImage> images; };
struct CandidateRecord { BlockCandidates added; };

using ChangeRecord = std::variant<DataRecord, NamespaceRecord, AttributeRecord, AllocateRecord,
                                  NodeRecord, BeginMarker, StopMarker, RecordedMarker>;
using DiscRecord = std::variant<StateRecord, AppendNotice, OverwriteRecord, CandidateRecord>;

template <typename Record>
struct Sequenced { std::uint64_t sequence = 0; Record record; };

struct SegmentHeader { JournalLog log = JournalLog::kChanges; std::uint32_t number = 0; JournalKey key{}; std::uint64_t first_sequence = 0; };

struct RecordPart {
  std::vector<std::byte> fields;          // 小さな欄のバイト列
  std::span<const std::byte> borrowed;    // fields の後ろに続く、コピーしないバイト列（無ければ空）
};

class EncodedRecord {
 public:
  explicit EncodedRecord(std::vector<RecordPart> parts) noexcept;
  [[nodiscard]] std::vector<std::span<const std::byte>> pieces() const&;
  [[nodiscard]] std::vector<std::span<const std::byte>> pieces() const&& = delete;

 private:
  std::vector<RecordPart> parts_;
};

[[nodiscard]] NodeValue node_value_of(const Node& node);
[[nodiscard]] std::vector<std::byte> encode_segment_header(const SegmentHeader& header);
[[nodiscard]] Result<SegmentHeader> decode_segment_header(std::span<const std::byte> bytes, JournalLog log, const JournalKey& key);
[[nodiscard]] EncodedRecord encode_change(std::uint64_t sequence, const ChangeRecord& record);
EncodedRecord encode_change(std::uint64_t sequence, const ChangeRecord&& record) = delete;
[[nodiscard]] EncodedRecord encode_disc(std::uint64_t sequence, const DiscRecord& record);
EncodedRecord encode_disc(std::uint64_t sequence, const DiscRecord&& record) = delete;
[[nodiscard]] EncodedRecord encode_overwrite(std::uint64_t sequence, std::span<const EccImage> images);
[[nodiscard]] Result<std::vector<Sequenced<ChangeRecord>>> decode_changes(std::span<const std::byte> segment, const JournalKey& key);
[[nodiscard]] Result<std::vector<Sequenced<DiscRecord>>> decode_discs(std::span<const std::byte> segment, const JournalKey& key);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `node_value_of` | `public` | `node`: ノード | ノードの値。UniqueID は inode 番号から求め（`InodeAllocator::unique_id_of()`）、リンク先はシンボリックリンクの内容、Extended Attributes Space は無ければ空 | 失敗しない |
| `encode_segment_header` | `public` | `header`: 先頭の値 | 64 バイトの先頭 | 失敗しない |
| `decode_segment_header` | `public` | `bytes`: `.seg` の先頭から。`log`/`key`: 期待するログの種類と識別鍵 | 先頭の値 | 64 バイトに満たない、magic・形式の版・ログの種類・識別鍵・CRC が合わなければ`kUnsupportedFormat` |
| `encode_change` / `encode_disc` | `public` | `sequence`: 通し番号。`record`: レコード（一時オブジェクトは渡せない） | 見出しと中身と 8 の倍数への埋め（CRC 込み）を、書く順の部分に分けたもの。書き込まれたデータのバイト列と、メタデータの上書きのレコードの ECC ブロックの中身は、`record`の中を指す。ほかの種類は 1 つの部分になる | 失敗しない |
| `encode_overwrite` | `public` | `sequence`: 通し番号。`images`: 上書きする ECC ブロック | メタデータの上書きのレコード。中身は`images`の`bytes`が指すものをそのまま指す。`images`の列そのものは指さない | 失敗しない |
| `EncodedRecord()`（コンストラクタ） | `public` | `parts`: 書く順の部分 | - | - |
| `EncodedRecord::pieces` | `public` | なし（一時オブジェクトに対しては呼べない） | 書く順の、空でないバイト列の場所の列 | 失敗しない |
| `encode_record` | `-`（匿名名前空間） | `encode_change()`・`encode_disc()`と同じ | 両方の本体 | 失敗しない |
| `begin_record` | `-`（匿名名前空間） | なし | 見出しの 32 バイトの分を空けた`FieldWriter` | 失敗しない |
| `finish_record` | `-`（匿名名前空間） | `writer`: 見出しの分を空けて中身を積んだ`FieldWriter`。`sequence`: 通し番号。`kind`: 種類 | 埋めを足し、見出しと CRC を入れた`EncodedRecord` | 失敗しない |
| `write_images` | `-`（匿名名前空間） | `writer`: 積み先。`images`: ECC ブロック | なし（`void`）。メタデータの上書きのレコードの中身を並べる。`encode_disc()`と`encode_overwrite()`の両方が使う | 失敗しない |
| `FieldWriter::borrow` | `-`（匿名名前空間） | `data`: 場所 | なし（`void`）。それまでに積んだ欄の後ろに、コピーせずに挟む | 失敗しない |
| `FieldWriter::take_parts` | `-`（匿名名前空間） | なし | 積んだ欄と挟んだ場所の列。最後の部分は挟んだ場所を持たない | 失敗しない |
| `record_crc_of` | `-`（匿名名前空間） | `record`: レコード 1 件のバイト列 | CRC の欄を 0 とみなした CRC。レコードをコピーしない | 失敗しない |
| `FieldWriter` | `-`（匿名名前空間） | `u8`〜`u64`・`i64`・`raw`・`bytes`・`text`・`time`・`times`: 積む値 | 欄をリトルエンディアンで積むクラス。`bytes`と`text`は長さを先に積む。`take`は積んだバイト列を返す。`put`（`private`）は整数を幅の分だけ積む | 失敗しない |
| `FieldReader` | `-`（匿名名前空間） | `data`: 読むバイト列 | 欄を順に読むクラス。読む関数は`FieldWriter`と対になる。`ok`は足りなくなっていないか、`remaining`は残りのバイト数。`take`・`get`（`private`）は残りを確かめて読む | 足りなければ 0 か空を返し、`ok`が`false`になる |
| `PayloadWriter` | `-`（匿名名前空間） | レコード | `ChangeRecord`と`DiscRecord`の型ごとに中身を`FieldWriter`に積み、種類の値を返す | 失敗しない |
| `write_node` / `read_node` | `-`（匿名名前空間） | `writer`/`reader`、`node`: ノードの値 | ノードの値を積む / 読んだ値 | 足りなければ`FieldReader::ok`が`false`になる |
| `write_ranges` / `read_ranges` / `write_candidates` / `read_candidates` | `-`（匿名名前空間） | `writer`/`reader`、ブロックの範囲の列か候補 | 範囲の数と範囲を積む / 読んだ値。候補は Physical と Metadata の 2 つの列 | 同上 |
| `read_namespace` / `read_attributes` / `read_recorded` | `-`（匿名名前空間） | `reader`: 中身 | 名前空間の変更、属性の変更、記録した印 | 同上 |
| `read_change` / `read_disc` | `-`（匿名名前空間） | `kind`: 種類の値。`reader`: 中身 | 種類に応じて読んだ`ChangeRecord` / `DiscRecord` | 種類がそのログのものでなければ値なし |
| `decode_records` | `-`（匿名名前空間） | `segment`: `.seg`の全体。`read_record`: `read_change`か`read_disc` | 先頭の後ろのレコードを、読むのをやめるまで読んだ列。`decode_changes`と`decode_discs`が使う | 失敗しない |
| `changed_value` | `-`（匿名名前空間） | `changed`: 変えた属性のビット。`bit`: 見るビット。`value`: 読んだ値 | ビットが立っていれば値、立っていなければ値なし | 失敗しない |
| `le32_of` / `put_le32` | `-`（匿名名前空間） | `data`/`offset`: バイト列と位置 | 4 バイトの整数をリトルエンディアンで読む / 書く | 失敗しない |
| `unsupported` | `-`（匿名名前空間） | `detail`: 理由 | `kUnsupportedFormat`の`Error` | 失敗しない |
| `kSegmentMagic` / `kFormatVersion` / `kRecordMagic` / `kKind…` / `kChanged…` / `kSegmentCrcOffset` / `kRecordCrcOffset` / `kRecordAlignment` / `kMinCandidateBytes` | `-`（匿名名前空間） | - | `.seg`の先頭の magic と形式の版、レコードの見出しの magic、レコードの種類の値、変えた属性のビット、CRC の欄の位置、レコードの長さの単位（8）、範囲の無い候補の欄の大きさ（8）。値は functional-design-journal-format.md | - |
| `decode_changes` / `decode_discs` | `public` | `segment`: `.seg` の全体。`key`: 期待する識別鍵 | 先頭のあとのレコードを、読むのをやめるまで（functional-design-journal-format.md「レコードの見出し」）通し番号と組にした列 | `decode_segment_header()`の`Error` |

**フィールド一覧**: `RecordPart::fields` / `borrowed`（上のコメントのとおり）。`EncodedRecord::parts_`（`private`。書く順の部分）

**依存関係**: `Crc32c`・`crc32c()`（共通基盤） / `JournalKey`（共通基盤の型） / `AttrChange`・`FallocateMode`（`attr_change.hpp`。`FileEditor`と共有する） / `DirEntry`・`Timestamps`・`ExtendedAttributeSpaces`・`Node`（データモデル） / `InodeAllocator` / `BlockCandidates`・`EccImage`（UDF レイヤー）

**設計上の要点**:
- **書く側は、大きなバイト列をコピーせずに場所を指す**（`EncodedRecord`）。多くの File Entry を一度に切り替えると、メタデータの上書きのレコードは切り替えるすべての ECC ブロックの中身を持つので、1 つのバイト列につなげると、その分の RAM がもう一度要るためである。書き方は、どの種類のレコードでも同じにする
- `EncodedRecord`は、渡されたレコードか`EccImage::bytes`の指す先より先に使い終える。CRC を求めてから書き終えるまで、指す先を変えない。一時オブジェクトを指す呼び方は`= delete`し、`static_assert`で表明する
- **読む側のレコードは、自分で中身を持つ**。読んだ`.seg`を先に手放せるようにするためである
- 読むのをやめたところより後は無いものとし、`Error`にしない。最後のレコードは書きかけで残りうるためである
- 中身の欄が中身の長さを越えるレコード（数の欄が残りより大きいものを含む）は、壊れたものとして読むのをやめる
- 種類の値が、読んでいるログのものでないレコードでも読むのをやめる
- ディスクの状態の候補の欄は、残りが 8 バイト以上あるときだけ読む。無いのは以前の版が書いたレコードで、候補が無いものとする（functional-design-journal-format.md「16」）

## DiscState（`disc_state.hpp`）

**説明**: ディスクの照合に使う状態（functional-design-journal.md「ディスクの照合」）。見張る ECC ブロックの CRC と、BD-R の記録済みのブロックの数を持つ。

**インターフェース**:
```cpp
struct DiscStateSource {
  Lba integrity_lba = 0;                                // LVID の LBA
  std::vector<std::pair<Lba, std::uint32_t>> bitmaps;   // BD-RE の Bitmap の先頭の LBA とブロック数
  std::optional<std::uint64_t> recorded_blocks;         // BD-R の記録済みのブロックの数
};

struct CapturedState {
  StateRecord state;
  std::vector<Lba> unreadable;   // 読めなかった見張る ECC ブロック
};

[[nodiscard]] std::vector<Lba> watched_ecc_blocks(const DiscStateSource& source);
[[nodiscard]] CapturedState capture_blocks(DeviceSession& session, std::span<const Lba> lbas,
                                           std::optional<std::uint64_t> recorded_blocks);
[[nodiscard]] CapturedState capture_disc_state(DeviceSession& session, const DiscStateSource& source);
[[nodiscard]] StateRecord with_images(const StateRecord& base, std::span<const EccImage> images);
[[nodiscard]] std::vector<std::string> check_disc_state(const StateRecord& base,
                                                        std::span<const DiscRecord> tail,
                                                        const CapturedState& current);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `watched_ecc_blocks` | `public` | `source`: 見張る構造の位置 | LVID を含む ECC ブロックと、`bitmaps`に重なる ECC ブロックの先頭の LBA（昇順、重複なし） | 失敗しない |
| `capture_blocks` | `public` | `session`: 読むためのセッション。`lbas`: 見張る ECC ブロックの先頭。`recorded_blocks`: BD-R の記録済みのブロックの数 | ECC ブロックを 1 つずつ、復旧した中身の表を使わずに（`read10_from_medium()`）読んだ CRC-64 と`recorded_blocks`の状態（当ててよい）と、読めなかった ECC ブロックの列 | 失敗しない（読めない ECC ブロックは`unreadable`に入れる） |
| `capture_disc_state` | `public` | `session`: 同上。`source`: 見張る構造の位置 | `watched_ecc_blocks(source)`を`capture_blocks()`で読んだ状態 | 失敗しない |
| `with_images` | `public` | `base`: 前の状態。`images`: 上書きする ECC ブロックの位置と中身（書いた順） | `images`にある見張る ECC ブロックの CRC を、その中身の CRC に差し替えた状態。同じ位置が 2 つあれば後のもの | 失敗しない |
| `check_disc_state` | `public` | `base`: ディスクのログの最後の状態。`tail`: その後のレコード。`current`: 今の状態 | 受け入れる範囲（functional-design-journal.md「判定」）に入らない項目の文の列。空なら一致 | 失敗しない |
| `ecc_start_of` | `-`（匿名名前空間） | `lba`: LBA | その LBA を含む ECC ブロックの先頭の LBA | 失敗しない |
| `find_block` | `-`（匿名名前空間） | `state`: 状態。`lba`: ECC ブロックの先頭 | 状態が持つその ECC ブロック。無ければ`nullptr` | 失敗しない |
| `TailBounds` | `-`（匿名名前空間） | レコード | 途中のメタデータの上書きのレコードから、受け入れる「位置と CRC の組」（`image_crcs`）と、上書きした位置（`overwritten_lbas`）を集める | 失敗しない |
| `check_block` | `-`（匿名名前空間） | `expected`: 見張る ECC ブロック。`current`: 今の状態。`bounds`: 受け入れる範囲。`mismatches`: 積み先 | なし（`void`）。読めない（上書きした位置を除く）か、CRC がどれとも合わなければ、項目の文を足す | 失敗しない |
| `check_recorded` | `-`（匿名名前空間） | `base`/`current`: 前と今の状態。`mismatches`: 積み先 | なし（`void`）。BD-R の記録済みのブロックの数が減っていれば、項目の文を足す | 失敗しない |

**依存関係**: `DeviceSession` / `crc64()` / journal_format（`StateRecord`・`DiscRecord`） / `EccImage`（UDF レイヤー）

**設計上の要点**:
- マウントの後の状態は、`with_images()`と`MetadataCommitter::recorded_blocks()`から作り、ディスクを読み直さない
- `check_disc_state()`は、`base`の持つ LBA で読んだ状態を受け取る。位置が違うかは比べない（functional-design-journal.md「判定」）

## JournalStore（`journal_store.hpp`）

**説明**: ホスト側ジャーナルのファイル（functional-design-journal.md「ホストに置くファイル」）を、`FileCalls`で作り・読み・書き・消す。変更のログとディスクのログを別々に扱う。書き手どうしの排他は持たず、呼ぶ側が持つ（「Journal」）。

**インターフェース**:
```cpp
inline constexpr std::uint64_t kSegmentLimitBytes = std::uint64_t{64} * 1024 * 1024;

struct SyncPlan {
  std::vector<int> segments;      // fdatasync する .seg
  std::vector<int> closing;       // 同期の後に閉じる .seg（追記先でなくなったもの）
  bool syncs_directory = false;   // .seg を作ったのでディレクトリも同期する
};

class JournalStore {
 public:
  JournalStore(FileCalls& calls, Logger& logger, std::string root, std::uint64_t limit_bytes,
               std::uint64_t segment_bytes = kSegmentLimitBytes) noexcept;
  JournalStore(const JournalStore&) = delete;
  JournalStore& operator=(const JournalStore&) = delete;
  ~JournalStore();

  [[nodiscard]] Result<void> prepare_root();
  [[nodiscard]] bool has_any_journal();
  [[nodiscard]] bool has_journal(const JournalKey& key);
  [[nodiscard]] Result<void> open(const JournalKey& key, bool create);
  void open_for_reading(std::string directory, const JournalKey& key);
  [[nodiscard]] Result<std::vector<std::vector<std::byte>>> read_log(JournalLog log);
  [[nodiscard]] Result<bool> start_log(JournalLog kind, std::uint64_t first_sequence);
  [[nodiscard]] Result<bool> append(JournalLog kind,
                                    std::span<const std::span<const std::byte>> pieces,
                                    std::uint64_t sequence, bool rotates = true);
  [[nodiscard]] SyncPlan prepare_sync(JournalLog kind);
  [[nodiscard]] Result<void> run_sync(const SyncPlan& plan);
  [[nodiscard]] Result<void> sync(JournalLog kind);
  [[nodiscard]] bool is_open() const noexcept;
  [[nodiscard]] std::vector<std::uint32_t> segments(JournalLog log) const;
  [[nodiscard]] Result<void> remove_segments_before(JournalLog kind, std::uint32_t number);
  [[nodiscard]] std::uint32_t current_segment(JournalLog log) const noexcept;
  [[nodiscard]] bool is_used_elsewhere() const noexcept;
  [[nodiscard]] Result<std::string> reject(const JournalKey& key);
  [[nodiscard]] Result<std::string> keep_copy();
  [[nodiscard]] Result<void> remove();
  void close() noexcept;
  [[nodiscard]] const std::string& directory() const noexcept;

 private:
  struct Log {
    int fd = -1;
    std::uint32_t number = 0;              // 今追記している .seg の番号（無ければ 0）
    std::uint64_t written = 0;             // 今の .seg の大きさ
    std::vector<std::uint32_t> numbers;    // ある .seg の番号（昇順）
    std::vector<int> unsynced;             // 前回の同期の後に書いた .seg（閉じていないもの）
    std::map<std::uint32_t, int> retired;  // 追記先でなくなり、次の同期が閉じる .seg（番号から）
    bool is_directory_dirty = false;       // 前回の同期の後に .seg を作った
  };

  [[nodiscard]] Log& log_of(JournalLog log) noexcept;
  [[nodiscard]] std::string segment_path(JournalLog log, std::uint32_t number) const;
  [[nodiscard]] Result<void> make_directories(const std::string& path);
  [[nodiscard]] Result<void> check_root(const FileStatus& status);
  void warn(const std::string& message);
  void scan_segments();
  [[nodiscard]] Result<void> open_segment(JournalLog kind, std::uint32_t number,
                                          std::uint64_t first_sequence);
  [[nodiscard]] Result<bool> make_room();
  struct Usage {
    std::uint64_t bytes = 0;
    std::int64_t newest = 0;  // 中のファイルの最も新しい更新時刻（ナノ秒）
  };
  [[nodiscard]] Usage directory_usage(const std::string& path);
  [[nodiscard]] std::uint64_t total_bytes();
  [[nodiscard]] bool is_unused(const std::string& path);
  [[nodiscard]] Result<void> remove_tree(const std::string& path);
  [[nodiscard]] std::vector<std::string> entries_of(const std::string& path);
  [[nodiscard]] Result<std::vector<std::byte>> read_file(const std::string& path);
  [[nodiscard]] Result<void> write_all(int fd, std::span<const std::span<const std::byte>> pieces);
  [[nodiscard]] Error host_error(const std::string& what) const;
  void close_log(Log& log) noexcept;
  void close_removed(Log& log, std::uint32_t number) noexcept;

  FileCalls& calls_;
  Logger& logger_;
  std::string root_;
  std::uint64_t limit_bytes_;
  std::uint64_t segment_bytes_;
  std::string directory_;
  JournalKey key_{};
  int lock_fd_ = -1;
  bool is_used_elsewhere_ = false;
  std::array<Log, 2> logs_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `JournalStore()`（コンストラクタ） | `public` | `calls`: ホストのファイル操作。`logger`: WARNING の出力先。`root`: 置き場所。`limit_bytes`: 置き場所全体の上限。`segment_bytes`: `.seg`の大きさの上限（テストが小さくする） | - | - |
| `prepare_root` | `public` | なし | なし。置き場所を「置き場所の状態」の表のとおりに用意する | ほかのユーザーの所有なら`kPermissionDenied`。ディレクトリでない・作れない・許可を変えられなければ`kHostIo` |
| `has_any_journal` | `public` | なし | 置き場所に、識別鍵の名前（16 進 32 文字）のディレクトリが 1 つでもあるか | 失敗しない（一覧を読めなければ`false`） |
| `has_journal` | `public` | `key`: 識別鍵 | 識別鍵のディレクトリがあるか | 失敗しない |
| `open` | `public` | `key`: 識別鍵。`create`: 無ければ作るか | なし。ディレクトリを開き（`create`なら`0700`で作る）、`lock`を`0600`で開いて`flock(LOCK_EX | LOCK_NB)`を取る。今ある`.seg`の番号を覚える | 作れない・`lock`を開けない・取れなければ`kHostIo` |
| `open_for_reading` | `public` | `directory`: ジャーナルのディレクトリ。`key`: 識別鍵 | なし。`lock`を取らずに、今ある`.seg`の番号を覚える（`rurifs-dump --journal=`が使う） | 失敗しない（一覧を読めなければ`.seg`なし） |
| `read_log` | `public` | `log`: ログ | 番号の順の`.seg`の中身 | 開けない・読めなければ`kHostIo` |
| `start_log` | `public` | `kind`: ログ。`first_sequence`: 先頭に書く最初の通し番号 | 次の番号の`.seg`を先頭付きで作ったら`true`。変更のログでは先に全体の大きさを数え（「上限」）、使っていないジャーナルを消しても下回らなければ`false`（作らない） | `kHostIo` |
| `append` | `public` | `kind`: 追記するログ。`pieces`: 1 件のレコードの、書く順の部分（`EncodedRecord::pieces()`）。書き終えてから戻り、場所を覚えておかない。`sequence`: 次の`.seg`に移るときに先頭に書く通し番号。`rotates`: 今の`.seg`が上限を超えるとき次へ移るか | 追記したら`true`。次の`.seg`へ移るとき、変更のログでは全体の大きさを数え、下回らなければ`false`（追記しない） | 書けなければ`kHostIo` |
| `prepare_sync` | `public` | `kind`: ログ | 前回の同期の後に書いた`.seg`と、`.seg`を作ったか。写した後は同期を待つものが無い状態にする。書き手の排他の中で呼ぶ | 失敗しない |
| `run_sync` | `public` | `plan`: `prepare_sync()`の結果 | なし。`.seg`を`fdatasync`し、追記先でなくなった`.seg`を閉じ、`.seg`を作っていればディレクトリも同期する。書き手の排他の外で呼んでよい | `kHostIo` |
| `sync` | `public` | `kind`: ログ | `run_sync(prepare_sync(kind))` | `kHostIo` |
| `is_open` | `public` | なし | `lock`を持っているか | 失敗しない |
| `segments` | `public` | `log`: ログ | ある`.seg`の番号（昇順） | 失敗しない |
| `remove_segments_before` | `public` | `kind`/`number`: この番号より前の`.seg`を消す | なし | `kHostIo` |
| `current_segment` | `public` | `log`: ログ | 今追記している`.seg`の番号（無ければ 0） | 失敗しない |
| `is_used_elsewhere` | `public` | なし | 最後の`open()`が、別のマウントが`lock`を持つために失敗したか | 失敗しない |
| `reject` | `public` | `key`: 識別鍵 | 開いたファイルを閉じ（`lock`も放す）、その識別鍵のディレクトリを`<識別鍵>.rejected-<日時>`に名前を変えた後のパス。開いていなくても使える | `kHostIo` |
| `keep_copy` | `public` | なし | `<識別鍵>.rejected-<日時>`のディレクトリを`0700`で作り、2 本のログの今ある`.seg`をハードリンクで置いた後のパス。開いているファイルはそのまま使う | 作れなければ`kHostIo` |
| `remove` | `public` | なし | なし。開いたファイルを閉じ、ディレクトリを中身ごと消す | `kHostIo` |
| `close` | `public` | なし | なし。開いたファイルを閉じる（`lock`も放す） | 失敗しない |
| `directory` | `public` | なし | ジャーナルのディレクトリのパス | 失敗しない |
| `write_all` | `private` | `fd`: 書く`.seg`。`pieces`: 書く順の部分 | なし。部分ごとに`write_some()`で書き、途中までしか書けなければ続きから書く | 書けなければ`kHostIo`。書けたところまでが残る |
| `close_removed` | `private` | `log`: ログ。`number`: 消した`.seg`の番号 | なし。その`.seg`を開いていれば閉じ、同期を待つものから除く（`remove_segments_before()`が呼ぶ） | 失敗しない |
| `~JournalStore()`（デストラクタ） | `public` | なし | なし。`close()`する | 失敗しない |
| `log_of` | `private` | `log`: ログ | そのログの状態（`Log`） | 失敗しない |
| `segment_path` | `private` | `log`/`number`: ログと番号 | `.seg`のパス | 失敗しない |
| `make_directories` | `private` | `path`: ディレクトリ | なし。先頭から順に、無いディレクトリを`0700`で作る | `kHostIo` |
| `check_root` | `private` | `status`: 置き場所の状態 | なし。置き場所がディレクトリで、所有者が自分かを確かめ、ほかのユーザーが書けるなら`0700`に変える | `prepare_root()`と同じ |
| `warn` | `private` | `message`: 文 | なし（`void`）。WARNING に出す | 失敗しない |
| `scan_segments` | `private` | なし | なし（`void`）。ディレクトリにある`.seg`の番号を、ログごとに昇順で覚える | 失敗しない |
| `open_segment` | `private` | `kind`: ログ。`number`: 番号。`first_sequence`: 先頭に書く通し番号 | なし。`.seg`を作って先頭を書き、追記先にする | `kHostIo` |
| `make_room` | `private` | なし | 置き場所の全体の大きさを上限以下にできたか。超えていれば、使っていないジャーナルを更新時刻の古いものから消す | `kHostIo` |
| `directory_usage` | `private` | `path`: ジャーナルのディレクトリ | 中のファイルの大きさの和と、最も新しい更新時刻（`Usage`） | 失敗しない |
| `total_bytes` | `private` | なし | 置き場所の全体の大きさ | 失敗しない |
| `is_unused` | `private` | `path`: 同上 | `lock`を取れるか（無ければ使っていないとする） | 失敗しない |
| `remove_tree` | `private` | `path`: 同上 | なし。中のファイルとディレクトリを消す | `kHostIo` |
| `entries_of` | `private` | `path`: ディレクトリ | 中の名前の列 | 失敗しない（一覧を読めなければ空） |
| `read_file` | `private` | `path`: ファイル | 中身 | `kHostIo` |
| `host_error` | `private` | `what`: 何をしようとしたか | `errno`の番号を添えた`kHostIo`の`Error` | 失敗しない |
| `close_log` | `private` | `log`: ログの状態 | なし（`void`）。開いている`.seg`をすべて閉じる | 失敗しない |
| `prefix_of` / `index_of` | `-`（匿名名前空間） | `log`: ログ | `.seg`の名前の先頭 / `logs_`の添字 | 失敗しない |
| `segment_number` | `-`（匿名名前空間） | `name`/`prefix`: ファイルの名前と先頭 | `.seg`ならその番号 | `.seg`の名前でなければ値なし |
| `padded` / `utc_stamp` | `-`（匿名名前空間） | `value`/`width`: 数と桁数 | 先頭を 0 で埋めた 10 進 / 今の UTC の日時の文字列（`.rejected-`の名前に使う） | 失敗しない |
| `Candidate` | `-`（匿名名前空間） | - | 消してよいジャーナル 1 つの、更新時刻・大きさ・パス | - |
| `kDirectoryMode` / `kFileMode` / `kGroupOrOtherWrite` / `kReadChunk` / `kLockName` / `kSegmentSuffix` / `kRejectedInfix` / `kSegmentDigits` | `-`（匿名名前空間） | - | ディレクトリとファイルの許可、ほかのユーザーの書き込みの許可のビット、1 回に読む大きさ（1 MiB）、ファイルの名前の部分と番号の桁数（8） | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `calls_` / `logger_` | `private` | ホストのファイル操作と、WARNING の出力先 |
| `root_` / `directory_` | `private` | 置き場所と、開いたジャーナルのディレクトリ |
| `limit_bytes_` / `segment_bytes_` | `private` | 置き場所の全体の上限と、`.seg`の大きさの上限 |
| `key_` | `private` | 開いたジャーナルの識別鍵 |
| `lock_fd_` | `private` | `lock`のファイル記述子。持っていなければ -1 |
| `is_used_elsewhere_` | `private` | 最後の`open()`が、別のマウントが`lock`を持つために失敗したか |
| `logs_` | `private` | 変更のログとディスクのログの状態 |
| `Log::…` / `Usage::…` | `private` | 上のコメントのとおり。`Log::fd`は今追記している`.seg`、`Usage::bytes`は大きさの和 |

**依存関係**: `FileCalls`（デバイスレイヤー） / `Logger` / `journal_format`（`encode_segment_header`） / `journal_key_name()`（UDF レイヤー）

**設計上の要点**:
- 置き場所全体の大きさは、置き場所の直下のディレクトリの中のファイルの「大きさ ÷ ハードリンクの数」の和である（functional-design-journal.md「上限」）。上限を超えたら、`lock`を取れる（使っていない）ジャーナルを、中のファイルの最新の更新時刻の古い順に消し、消したパスを WARNING に出す
- ディスクのログは上限で止めない。メタデータの上書きのレコードを書けないと、ディスクへ書く前の同期ができなくなるためである
- `.seg`の名前は`changes-%08u.seg`と`disc-%08u.seg`である
- 次の`.seg`へ移った後の前の`.seg`は、次の同期が同期してから閉じる。同期の途中で閉じないためである。その前に`remove_segments_before()`で消す`.seg`は、消すときに閉じる。開いたままだとホストのファイルシステムが領域を解放せず、置き場所の上限の数え方からも外れるためである

## JournalSink（`journal_sink.hpp`）

**説明**: 変更を RAM に載せる部品（`DirtyLayer`・`FileEditor`・`NamespaceEditor`・`XattrEditor`）が、変更のログにレコードを書かせるインターフェース。`Journal`が実装する。

**インターフェース**:
```cpp
class JournalSink {
 public:
  JournalSink() = default;
  JournalSink(const JournalSink&) = delete;
  JournalSink& operator=(const JournalSink&) = delete;
  JournalSink(JournalSink&&) = delete;
  JournalSink& operator=(JournalSink&&) = delete;
  virtual ~JournalSink() = default;

  virtual void on_write(Ino ino, std::uint64_t offset, std::span<const std::byte> data) = 0;
  virtual void on_change(const ChangeRecord& record) = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `on_write` | `public pure virtual` | `ino`/`offset`/`data`: 書き込まれたデータ | なし | 戻り値で失敗を返さない（書けなければジャーナルが停止する） |
| `on_change` | `public pure virtual` | `record`: メタデータの変更のレコード | なし | 同上 |

**依存関係**: journal_format

**設計上の要点**:
- 呼ぶ側は、変更を RAM に載せるのと同じロックの中で呼ぶ（functional-design-journal.md「書く時点と同期」）

## Journal（`journal.hpp`）

**説明**: ホスト側ジャーナルの書き手（functional-design-journal.md）。変更のログとディスクのログにレコードを追記し、同期し、古い部分を消し、上限で停止・再開する。識別鍵の無いディスクでは、最初の変更の前に識別鍵を記録させる。

**インターフェース**:
```cpp
class KeyRecorder {   // 識別鍵をディスクに記録させる相手（Flusher が実装する）
 public:
  KeyRecorder() = default;
  KeyRecorder(const KeyRecorder&) = delete;
  KeyRecorder& operator=(const KeyRecorder&) = delete;
  KeyRecorder(KeyRecorder&&) = delete;
  KeyRecorder& operator=(KeyRecorder&&) = delete;
  virtual ~KeyRecorder() = default;

  [[nodiscard]] virtual Result<void> record_journal_key(const JournalKey& key) = 0;
};

class Journal final : public JournalSink, public OverwriteObserver {
 public:
  enum class State : std::uint8_t { kWaitingKey, kRecordingKey, kActive, kStopped, kResuming, kOff };
  using Clock = std::chrono::steady_clock;

  struct Unrecorded {
    Clock::time_point gathered_at;            // 集め始めた時刻。入れなければ、何も消さない
    std::uint64_t through = 0;                // 集める前の position()
    std::map<Ino, Clock::time_point> since;   // inode ごとの、最も古い記録していない変更の時刻
  };

  Journal(JournalStore& store, FileCalls& calls, Logger& logger, StateRecord disc_state,
          std::optional<JournalKey> key) noexcept;

  [[nodiscard]] Result<void> start(const JournalKey& key, bool continues,
                                   std::uint64_t next_sequence);
  void set_key_recorder(KeyRecorder* recorder) noexcept;
  void prepare_for_change();
  void sync();
  [[nodiscard]] std::uint64_t position();
  void prune(const Unrecorded& unrecorded, bool was_committed);
  void stop_after_partial_replay();
  [[nodiscard]] Result<void> finish_clean();
  [[nodiscard]] State state() const noexcept;

  void on_write(Ino ino, std::uint64_t offset, std::span<const std::byte> data) override;
  void on_change(const ChangeRecord& record) override;
  void before_overwrite(std::span<const EccImage> images) override;
  void before_reclaimable(const BlockCandidates& added) override;
  void after_commit(std::optional<std::uint64_t> recorded_blocks,
                    const BlockCandidates& remaining) override;
  void after_incomplete_commit() override;
  void after_recovery(const BlockCandidates& remaining) override;
  [[nodiscard]] bool is_recording_overwrites() const noexcept override;

 private:
  [[nodiscard]] Result<void> record_key();
  [[nodiscard]] Error abandon(bool continues, Error error);
  void append_change(const ChangeRecord& record);
  [[nodiscard]] RecordedMarker marker_of(const Unrecorded& unrecorded) const;
  void stop(StopReason reason);
  [[nodiscard]] Result<bool> begin_changes(bool is_resumed);
  [[nodiscard]] bool write_disc(const DiscRecord& record, bool starts_segment);
  [[nodiscard]] bool append_disc(const EncodedRecord& encoded, std::uint64_t sequence);
  void replace_state(bool is_applicable);
  [[nodiscard]] bool begin_disc_log(bool continues, bool is_active);
  void warn(const std::string& message);

  JournalStore& store_;
  FileCalls& calls_;
  Logger& logger_;
  KeyRecorder* recorder_ = nullptr;
  std::atomic<State> state_;
  std::mutex mutex_;                  // 変更のログのロック
  std::condition_variable changed_;
  bool is_syncing_ = false;
  std::uint64_t written_ = 0;
  std::uint64_t synced_ = 0;
  std::uint64_t next_change_ = 1;
  std::map<std::uint32_t, Clock::time_point> segment_times_;
  std::deque<std::pair<Clock::time_point, std::uint64_t>> appended_;
  Clock::time_point resumed_at_;
  Clock::time_point replayed_at_;
  StateRecord disc_state_;            // 以下はディスクのログ（std::atomic のほかは、デバイス I/O ロックの中で触る）
  std::uint64_t next_disc_ = 1;
  std::atomic<bool> is_disc_open_{false};
  std::atomic<bool> is_applicable_on_disc_{false};  // ディスクのログに最後に書けた状態が当ててよいか
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `Journal()`（コンストラクタ） | `public` | `store`: 置き場所を用意した`JournalStore`。`calls`: 乱数を取るシーム。`logger`: WARNING の出力先。`disc_state`: マウントで取ったディスクの状態（当てたジャーナルに続けるなら`RecoveryResult::disc_state`）。`key`: ディスクの識別鍵（無ければ`kWaitingKey`、あれば`start()`まで`kOff`） | - | - |
| `start` | `public` | `key`: ディスクの識別鍵。`continues`: 当てたジャーナルに続けて書くか。`next_sequence`: 変更のログの次の通し番号 | なし。`store`が開いていなければ識別鍵のディレクトリを開き（無ければ作る）、変更のログの次の`.seg`を書き始めた印から始める。続けないなら、ディスクのログの次の`.seg`にディスクの状態を書いて同期し、前のディスクのログを消す。続けるなら、ディスクのログの次の`.seg`を作るだけにして前の`.seg`を残し（基準と途中のレコードと候補が残る）、変更のログの前の`.seg`の時刻と`replayed_at_`を今にする。上限で変更のログを始められなければ`kStopped`（続けないときのディスクの状態は当ててよくない）、始めれば`kActive`。変更を戻し終えてから呼ぶ | 開けない・書けなければ`kOff`にして`Error`。続けないときは、作ったジャーナルのディレクトリを消す（ディスクの状態の無いジャーナルを残すと、次のマウントが当てられないため） |
| `set_key_recorder` | `public` | `recorder`: 識別鍵を記録させる相手 | なし | 失敗しない |
| `prepare_for_change` | `public` | なし | なし。`kWaitingKey`なら`kRecordingKey`にしてロックを放し、`record_key()`を呼び、失敗したら`kOff`にして WARNING を出す。`kRecordingKey`の間に来た呼び出しは条件変数で待つ。ほかの状態では何もしない | 失敗しない |
| `sync` | `public` | なし | なし。`kActive`で、ディスクのログに最後に書けた状態が当ててよいときだけ（`is_applicable_on_disc_`）、変更のログのロックの中で`prepare_sync()`し、ロックを放して`run_sync()`する。同期している間に来た呼び出しは、その同期が終わった後にまだ同期していない分があれば同期する | 失敗しない（同期できなければ停止） |
| `position` | `public` | なし | 変更のログに最後に書いたレコードの通し番号 | 失敗しない |
| `prune` | `public` | `unrecorded`: まだ記録していない変更。`was_committed`: そのラウンドで記録が成功したか | なし。停止していて記録が成功し、ディスクのログに最後に書けた状態が当ててよくなければ（`is_applicable_on_disc_`が偽）、変更のログの`.seg`をすべて消し、作り直した書き始めた印から再開して（`kResuming`）終わる。そうでなければ、境目を、`unrecorded.gathered_at`と`unrecorded.since`の最も古い時刻の、早いほうとする。再開した状態で境目が再開の時刻より後なら`kActive`にする。追記している状態なら、最後に書いた時刻が境目より前の`.seg`を、今の`.seg`を除いて消す。記録が成功していれば、記録した印（`marker_of()`）を追記する | 失敗しない |
| `stop_after_partial_replay` | `public` | なし | なし。`kActive`なら、理由が「戻さなかった」の書くのをやめた印を書いて`kStopped`にし、WARNING を出す（`stop()`）。ほかの状態では何もしない。`main()`が、`JournalReplayer::replay()`が最後まで戻さなかったときに呼ぶ | 失敗しない |
| `finish_clean` | `public` | なし | なし。`kActive`・`kStopped`・`kResuming`ならジャーナルのディレクトリを消す。ほかの状態では何もしない | `JournalStore::remove()`の`Error` |
| `state` | `public` | なし | 今の状態 | 失敗しない |
| `on_write` / `on_change` | `public override` | レコード | なし。`kActive`・`kResuming`なら、変更のログのロックを取って追記し、`.seg`の時刻を入れる。上限なら理由が上限、書けなければホストのストレージの、書くのをやめた印を書いて（上限を超えても今の`.seg`に書く）`kStopped`にし、WARNING を出す | 失敗しない |
| `before_overwrite` | `public override` | `images`: 上書きする ECC ブロックの位置と中身 | なし。ディスクのログを書いていれば、メタデータの上書きのレコード（`encode_overwrite()`）を追記して同期する。中身はコピーせず、戻った後は使わない。ディスクのログを書いていなくても見張る ECC ブロックの状態を差し替える（`with_images()`。識別鍵の記録の後に書くディスクの状態に使う）。ロックを取らない | 失敗しない（書けなければディスクのログを止め、以後書かない。照合で拒まれる向きにずれる） |
| `before_reclaimable` | `public override` | `added`: 空きに戻す候補に足すブロック | なし。ディスクのログを書いていれば、候補のレコードを追記して同期する。ロックを取らない | `before_overwrite`と同じ |
| `after_commit` | `public override` | `recorded_blocks`: 記録済みのブロックの数。`remaining`: 残っている候補 | なし。状態に`recorded_blocks`と`remaining`を入れ、`replace_state()`でディスクの状態（当ててよいかは`kActive`のときだけ真）を書く。ロックを取らない | 失敗しない |
| `after_incomplete_commit` | `public override` | なし | なし。`kActive`なら何もしない（メタデータの上書きのレコードと候補が残り、次のマウントでやり直せる）。ほかの状態なら、`replace_state()`で「当ててよくない」ディスクの状態を書く。ロックを取らない | 失敗しない |
| `after_recovery` | `public override` | `remaining`: 残っている候補 | なし。状態に`remaining`を入れ、`replace_state()`でディスクの状態を書く。当ててよいかは`is_applicable_on_disc_`のままにする（変更はまだ記録していないので、停止していても前の変更のログを当ててよい）。ロックを取らない | 失敗しない |
| `is_recording_overwrites` | `public override` | なし | `is_disc_open_`。変更のログを停止していても、ディスクのログを書いていれば真 | 失敗しない |
| `abandon` | `private` | `continues`: `start()`の引数。`error`: 失敗 | `error`。`kOff`にし、ディスクのログを止め、`continues`が偽ならジャーナルのディレクトリを消す | 失敗しない |
| `record_key` | `private` | なし | なし。`make_journal_key()`で識別鍵を作り、`KeyRecorder::record_journal_key()`で記録させ、`start(key, false, 1)`する | 記録させる相手が無ければ`kNotSupported`。乱数・記録・`start()`の`Error` |
| `append_change` | `private` | `record`: レコード | なし。`on_write`・`on_change`の本体。変更のログのロックの中で呼ぶ | 失敗しない |
| `marker_of` | `private` | `unrecorded`: まだ記録していない変更 | 記録した印。inode ごとの時刻を、その時刻以後に最初に書いたレコードの通し番号（`appended_`。無ければ`through`の次）にする。前のマウントから戻した変更（`replayed_at_`以前）は、どのレコードから残っているかが分からないので 0 にする | 失敗しない |
| `stop` | `private` | `reason`: 理由 | なし。書くのをやめた印を書き、`kStopped`にして WARNING を出す | 失敗しない |
| `begin_changes` | `private` | `is_resumed`: 作り直したか | 変更のログの次の`.seg`を作り、書き始めた印を書いたか（上限なら`false`） | `JournalStore`の`Error` |
| `write_disc` | `private` | `record`: レコード。`starts_segment`: 次の`.seg`に書くか | 書いて同期したか。ディスクのログを書いていなければ`false` | 失敗しない（書けなければディスクのログを止め、`is_applicable_on_disc_`を偽にして WARNING） |
| `append_disc` | `private` | `encoded`: レコード。`sequence`: その通し番号 | ディスクのログに追記して同期したか。`write_disc()`と`before_overwrite()`が使う | `write_disc`と同じ |
| `replace_state` | `private` | `is_applicable`: 変更のログを当ててよいか | なし。次の`.seg`にディスクの状態を書いて同期し、書けたら前の`.seg`を消して`is_applicable_on_disc_`を`is_applicable`に、書けなければ偽にする | 失敗しない |
| `begin_disc_log` | `private` | `continues`: `start()`の引数。`is_active`: 使っている状態で始めるか | ディスクのログを始められたか。`continues`が偽なら`replace_state(is_active)`。真なら次の`.seg`を作って同期するだけで、前の`.seg`を残す | 書けなければ偽 |
| `warn` | `private` | `message`: 文 | なし（`void`）。WARNING に出す | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `store_` / `calls_` / `logger_` | `private` | コンストラクタで受け取る。ジャーナルのファイル、乱数を取るシーム、WARNING の出力先 |
| `recorder_` | `private` | 識別鍵を記録させる相手。`set_key_recorder()`が入れる |
| `next_change_` / `next_disc_` | `private` | 変更のログとディスクのログの、次のレコードの通し番号 |
| `state_` | `private` | 状態。ディスクのログの書き手がロックを取らずに読むので`std::atomic` |
| `mutex_` / `changed_` | `private` | 変更のログのロックと、識別鍵の記録と同期を待つ条件変数 |
| `written_` / `synced_` / `is_syncing_` | `private` | 追記したレコードの数、同期を終えたところまでの数、同期している間か |
| `segment_times_` | `private` | 変更のログの`.seg`の番号から、最後に書いた時刻 |
| `appended_` | `private` | このマウントで書いたレコードの、書いた時刻と通し番号。境目より前のものは`prune()`で除く |
| `resumed_at_` / `replayed_at_` | `private` | 再開した時刻、前のマウントの変更を戻し終えた時刻 |
| `disc_state_` | `private` | ディスクの状態（メタデータの上書きのレコードで差し替え、記録の後に記録済みのブロックの数と、残っている候補を入れる） |
| `is_disc_open_` | `private` | ディスクのログを書いているか。`is_recording_overwrites()`がデバイス I/O ロックを持たずに読むので`std::atomic` |
| `is_applicable_on_disc_` | `private` | ディスクのログに最後に書けたディスクの状態が当ててよいか（書けなくなったら偽）。`start()`・`replace_state()`が変更のログのロックを取らずに書き、`prune()`・`sync()`が変更のログのロックの中で読むので`std::atomic` |

**依存関係**: `JournalStore` / `JournalSink` / `OverwriteObserver`（UDF レイヤー） / `KeyRecorder` / `make_journal_key()`（UDF レイヤー） / `FileCalls` / `Logger` / journal_format / `DiscState`（`with_images`）

**設計上の要点**:
- **変更のログのロックは、Logger のすぐ外の順位で、中でほかのロックを取らない**。`on_write`・`on_change`は`DirtyLayer`の inode 単位のデータロックや編集のロックの中で呼ばれる
- **ディスクのログはロックを取らない**。`OverwriteObserver`の関数はデバイス I/O ロックの中で呼ばれ、ほかの書き手が無い（PRD F-20）。`start()`はセッションを作る前か、識別鍵の記録の後に呼ぶ
- **`prepare_for_change`は`Turn`を待つ間ロックを持たない**（functional-design-block.md「ReadOrder」）
- 再開するときは、前の変更のログを消してから書き始める。記録の後のディスクの状態が当ててよくないので前の変更のログは使わず、消せば上限が空くためである

## JournalRecovery（`journal_recovery.hpp`）

**説明**: マウントで、残ったジャーナルを照合し、当てるものを返す（functional-design-journal.md「当て方」「判定」）。ディスクにもジャーナルにも書かない。

**インターフェース**:
```cpp
struct RecoveryResult {
  std::vector<Sequenced<ChangeRecord>> changes;  // 当てる変更のログのレコード
  bool had_leftover = false;                     // 識別鍵のジャーナルが残っていた
  bool is_rejected = false;                      // ディスクが書き換えられていたので当てない
  std::uint64_t next_sequence = 1;               // 変更のログの次の通し番号
  BlockCandidates candidates;                    // 空きに戻す候補（BD-RE）
  std::vector<OverwriteImage> images;            // 途中のメタデータの上書きのレコードの中身（書いた順）
  std::optional<StateRecord> disc_state;         // 当てるときの、続けて使うディスクの状態
};

[[nodiscard]] Result<RecoveryResult> recover_journal(JournalStore& store, const JournalKey& key,
                                                     DeviceSession& session,
                                                     std::optional<std::uint64_t> recorded_blocks,
                                                     Logger& logger);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `recover_journal` | `public` | `store`: 置き場所を用意した`JournalStore`。`key`: ディスクの識別鍵。`session`: 読むセッション。`recorded_blocks`: BD-R の記録済みのブロックの数（BD-RE なら値なし）。`logger`: 出力先 | ジャーナルが無ければ残っていない結果。あれば開き、ディスクのログを読み、最後の状態の持つ LBA を`capture_blocks()`で読んで、`check_disc_state()`で比べる。一致しなければ、一致しなかった項目を ERROR に出し、`is_rejected`を真にしてレコードの無い結果を返す（名前は変えない）。一致すれば、変更のログを読み、そのレコードから、書くのをやめた印から次の書き始めた印までを除き、`select_replayed()`で選んだものと、次の通し番号と、`disc_state`を入れる。最後の状態の後のメタデータの上書きのレコードの中身を`images`に入れる。BD-RE では、最後の状態の候補とその後の候補のレコードを合わせて`candidates`に入れる。開いた`store`は閉じない（`Journal::start()`が続けて使う） | 別のマウントが使っていれば`kHostIo`（`JournalStore::is_used_elsewhere()`が真）。開けない・読めない・ディスクのログの先頭が識別鍵と合わない・ディスクの状態が無い・最後の状態が当ててよくなければ`kJournalNotApplied`（`detail`は理由と置き場所） |
| `state_after` | `-`（匿名名前空間） | `base`: 最後のディスクの状態。`tail`: その後のレコード。`recorded_blocks`: 今の記録済みのブロックの数（BD-RE なら値なし） | 続けて使うディスクの状態。`base`に`tail`のメタデータの上書きをすべて反映したもの。BD-R では、記録済みのブロックの数を今の値にする | 失敗しない |
| `candidates_of` | `-`（匿名名前空間） | `base`: 最後のディスクの状態。`tail`: その後のレコード | 最後のディスクの状態に残っていた候補と、その後に足した候補を合わせたもの | 失敗しない |
| `log_error` | `-`（匿名名前空間） | `logger`/`message`: 出力先と文 | なし（`void`）。ERROR に出す | 失敗しない |
| `not_applied` | `-`（匿名名前空間） | `store`: 開こうとしたジャーナル。`reason`: 理由 | ジャーナルのディレクトリと理由を`detail`に入れた`kJournalNotApplied` | 失敗しない |
| `read_disc_log` | `-`（匿名名前空間） | `store`/`key`: 同上 | ディスクのログの最後のディスクの状態と、その後のレコード（`DiscLog`）。先頭より短い`.seg`は、作った直後に止まったものなので読み飛ばす | 読めない、先頭が識別鍵と合わない`.seg`がある、ディスクの状態が無いときは`kJournalNotApplied` |
| `disc_records` | `-`（匿名名前空間） | `segments`: ディスクのログの`.seg`の中身。`key`: 識別鍵 | 全レコード。`.seg`は 1 つ解くごとに手放す | 先頭が合わない`.seg`があれば値なし |
| `change_records` | `-`（匿名名前空間） | `segments`: 変更のログの`.seg`の中身。`key`: 識別鍵 | 当てるレコードと次の通し番号を入れた`RecoveryResult`。`.seg`は 1 つ解くごとに手放す | 失敗しない（先頭が合わない`.seg`は読み飛ばす） |
| `views_of` | `-`（匿名名前空間） | `tail`: 最後のディスクの状態の後のレコード | メタデータの上書きのレコードの中身の場所を、書いた順に並べたもの。`tail`を指す | 失敗しない |
| `images_of` | `-`（匿名名前空間） | `tail`: 同上。受け取って使い切る | メタデータの上書きのレコードの中身を、書いた順に移したもの | 失敗しない |
| `lbas_of` | `-`（匿名名前空間） | `state`: ディスクの状態 | 見張る ECC ブロックの LBA | 失敗しない |

**依存関係**: `JournalStore` / `DiscState` / journal_format / replay_selection / `DeviceSession` / `Logger` / `CandidateSet`（UDF レイヤー）

**設計上の要点**:
- **メタデータとファイルのデータは、`.seg`からレコードへ 1 回だけコピーし、その後は持ち主を移す**。記録の途中で止まったジャーナルは、切り替えるすべての ECC ブロックの中身を持つので、渡すたびにコピーすると、その分の RAM が何度も要るためである。`images_of()`は`tail`の中身を持ち去るので、照合・`state_after()`・候補を求めた後に、最後に呼ぶ
- 名前を変えるのは呼び出し側である。記録できるマウントになると決まる前に呼ぶためである（functional-design-journal.md「判定」）

## replay_selection（`replay_selection.hpp`）

**説明**: 変更のログのレコードのうち RAM に戻すものと、後のレコードで無くなる部分を求める（functional-design-journal.md「当て方」）。I/O をせず、ロックを持たない。

**インターフェース**:
```cpp
[[nodiscard]] std::vector<Sequenced<ChangeRecord>> select_replayed(
    std::vector<Sequenced<ChangeRecord>> records);

class ReplacedParts {
 public:
  void add(const ChangeRecord& record);
  [[nodiscard]] bool removes(Ino ino) const;
  [[nodiscard]] std::vector<ByteRange> remaining_of(const DataRecord& record) const;

 private:
  void add_range(Ino ino, std::uint64_t begin, std::uint64_t end);

  std::set<Ino> removed_;
  std::map<Ino, std::map<std::uint64_t, std::uint64_t>> ranges_;
};
```

**関数・メソッド一覧**:

| 名前 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `select_replayed` | `public`（非メンバ関数） | `records`: 書かれた順のレコード | 戻すレコード（書かれた順）。すべての記録した印を`ReplayStart::skip()`に渡してから、先頭から順に`ReplayStart::takes()`が真のものを選ぶ | 失敗しない |
| `ReplacedParts::add` | `public` | `record`: レコード。後ろから順に渡す | なし（`void`）。書き込まれたデータの範囲、縮めたサイズから後ろ、除いたノードを足す | 失敗しない（確保の失敗を除く） |
| `ReplacedParts::removes` | `public` | `ino`: ファイル | 足したレコードのどれかが除くか | 失敗しない |
| `ReplacedParts::remaining_of` | `public` | `record`: 書き込まれたデータ | 書いた範囲のうち、足したレコードの後にも残る部分（ファイル内の位置の昇順）。除かれるファイルなら空 | 失敗しない（確保の失敗を除く） |
| `ReplacedParts::add_range` | `private` | `ino`・範囲 | なし（`void`）。重なるか接する範囲と 1 つにして足す | 失敗しない（確保の失敗を除く） |
| `ChangedInos` | `-`（匿名名前空間） | レコード | レコードが変えた inode 番号。名前空間の変更は、エントリのディレクトリ・ノードの値・除いたノード。印は空 | 失敗しない |
| `ReplayStart` | `-`（匿名名前空間） | `skip()`: 記録した印。`takes()`: レコード | `takes()`は、戻すレコードか。変えた inode のどれかについて、通し番号が、その inode の戻す最初の通し番号以後なら真。真なら、変えたすべての inode の戻す最初の通し番号を、そのレコードまで下げる | 失敗しない |
| `ReplayStart::first_of` | `-`（匿名名前空間）、`private` | `ino`: inode 番号 | その inode の戻す最初の通し番号。`firsts_`に無ければ`first_` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `ReplayStart::first_` / `firsts_` | `private` | `firsts_`に無い inode の戻す最初の通し番号と、inode ごとの戻す最初の通し番号 |
| `removed_` / `ranges_` | `private` | 除かれるファイルと、ファイルごとの、置き換わるか捨てられる範囲（先頭から終わり。重ならない） |

**依存関係**: journal_format / extent_edit（`ByteRange`）

**設計上の要点**:
- 記録した印が複数あれば、どれか 1 つで記録済みと分かるものを記録済みとする。一度記録したものは記録済みのままだからである。前のマウントの印は、そのマウントのレコードを判定するのに使える
- **あるレコードを戻すなら、同じ inode に関わる後のレコードは、記録済みでもすべて戻す**（`ReplayStart::takes()`）。戻したレコードは、名前や属性をその時点の値に戻す。例えば、まだ記録していないデータのあるファイルの`rename`を戻し、その後に同じ名前で作ったファイルのレコードを飛ばすと、ディスクにある新しいファイルの名前が消える

## JournalReplayer（`journal_replayer.hpp`）

**説明**: `select_replayed()`が選んだレコードを先頭から順に RAM に戻す（functional-design-journal.md「当て方」）。

**インターフェース**:
```cpp
struct ReplayOutcome {
  bool is_complete = true;     // 空きが足りずに途中でやめていないか
  std::size_t failed = 0;      // 戻せなかったレコードの数
  std::string first_failure;   // 最初に戻せなかったレコードと理由
  std::vector<DirectoryName> second_names;  // 戻した変更で書き直されない、2 つ目の名前
};

class JournalReplayer {
 public:
  JournalReplayer(FileSystem& filesystem, FileEditor& files, NamespaceEditor& namespaces,
                  XattrEditor& xattrs, Flusher& flusher, SpaceAccount& space,
                  Logger& logger) noexcept;

  [[nodiscard]] ReplayOutcome replay(std::span<const Sequenced<ChangeRecord>> records,
                                     std::span<const DirectoryName> second_names);

  [[nodiscard]] Result<void> operator()(const DataRecord& record);
  [[nodiscard]] Result<void> operator()(const NamespaceRecord& record);
  [[nodiscard]] Result<void> operator()(const AttributeRecord& record);
  [[nodiscard]] Result<void> operator()(const AllocateRecord& record);
  [[nodiscard]] Result<void> operator()(const NodeRecord& record);
  [[nodiscard]] Result<void> operator()(const BeginMarker& record);
  [[nodiscard]] Result<void> operator()(const StopMarker& record);
  [[nodiscard]] Result<void> operator()(const RecordedMarker& record);

 private:
  struct Outlook {
    std::vector<ByteRange> remaining;  // 書き込まれたデータのうち、後のレコードの後にも残る部分
    bool is_removed_later = false;     // 対象のファイルが後で除かれるか
  };

  [[nodiscard]] static std::vector<Outlook> outlook_of(
      std::span<const Sequenced<ChangeRecord>> records);
  [[nodiscard]] bool fits_when_skipping(std::span<const Sequenced<ChangeRecord>> records,
                                        std::span<const Outlook> outlook);
  [[nodiscard]] Result<void> write_parts(const DataRecord& record,
                                         std::span<const ByteRange> parts);
  [[nodiscard]] bool may_run_short(std::span<const Sequenced<ChangeRecord>> records);
  [[nodiscard]] bool is_already_there(const DataRecord& record);
  void note_failure(const Sequenced<ChangeRecord>& record, const std::string& reason);

  FileSystem& fs_;
  FileEditor& files_;
  NamespaceEditor& namespaces_;
  XattrEditor& xattrs_;
  Flusher& flusher_;
  SpaceAccount& space_;
  Logger& logger_;
  std::set<Ino> written_files_;
  std::uint64_t written_bytes_ = 0;
  bool compares_ = false;  // 今の内容と同じ書き込みを除くか
  ReplayOutcome outcome_;
};

[[nodiscard]] Ino target_of(const ChangeRecord& record);
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `JournalReplayer()`（コンストラクタ） | `public` | 戻す先の部品 | - | - |
| `replay` | `public` | `records`: 通し番号とレコード。`second_names`: ツリーを組み立てるときに飛ばした、ディレクトリを指す 2 つ目の名前 | 途中でやめていないかと、戻せなかったレコードの数と、最初の理由と、`second_names`のうち、戻した変更が書き直さないもの。レコードごとに種類の`operator()`を`std::visit`で呼ぶ。`may_run_short()`と`fits_when_skipping()`がどちらも真なら、書き込まれたデータは`Outlook::remaining`だけを戻す（`write_parts()`）。戻せなかったレコードは通し番号と inode 番号（`target_of()`）を WARNING に出して次へ進む（後で除かれるファイルが無いときは出さない。除いたことが記録済みだからである）。空きが足りなければ（`kNoSpace`）、そのレコードと後ろのレコードを 1 つずつ WARNING に出して終わる。戻す間は`SpaceAccount::set_restoring(true)`にする。最後に、戻したレコードの数と、書き込まれたデータを戻したファイルの数とバイト数を INFO に出す | 失敗しない |
| `operator()`（書き込まれたデータ） | `public` | `record`: レコード | `FileSystem::write_file()`で dirty 層に載せ、`Flusher::on_written()`を呼ぶ。`may_run_short()`が真で`is_already_there()`なら、何もせずに成功とする | `write_file()`の`Error` |
| `is_already_there` | `private` | `record`: 書き込まれたデータのレコード | レコードの範囲の今の内容（`FileSystem::read_file()`）が、レコードの内容と同じか。読めなければ偽 | 失敗しない |
| `note_failure` | `private` | `record`: 通し番号とレコード。`reason`: 理由 | なし（`void`）。戻せなかった数を増やし、最初なら理由を覚え、通し番号と inode 番号と理由を WARNING に出す | 失敗しない |
| `outlook_of` | `private static` | `records`: 戻すレコード | レコードごとの`Outlook`。後ろから順に`ReplacedParts`に渡して求める | 失敗しない（確保の失敗を除く） |
| `fits_when_skipping` | `private` | `records`/`outlook`: 戻すレコードと、その`Outlook` | 最後まで残る部分だけを載せれば、すべて使える空きに入るか。残る部分のうち今の内容と違うもの（前のレコードがサイズか領域を変えるファイルでは、比べずにすべて）と、領域の操作の範囲が触れる ECC ブロックの数（`ReplayDemand`）に、サイズと領域の変更 1 つにつき 2 と、Extended Attribute ICB の内容の分と、メタデータの分（`kMetadataMargin`（16）+ 変えた名前とノードの数 ÷ `kEditsPerMetadataEccBlock`（16））を足して比べる。何も載せないうちに呼ぶ | 失敗しない |
| `ReplayDemand` | `-`（匿名名前空間） | レコード | 戻すレコードが使う ECC ブロックの数を多めに数える | 失敗しない（確保の失敗を除く） |
| `part_of` | `-`（匿名名前空間） | `record`: 書き込まれたデータ。`part`: その一部 | その部分だけのレコード | 失敗しない（確保の失敗を除く） |
| `write_parts` | `private` | `record`: 書き込まれたデータ。`parts`: そのうち戻す部分 | なし（`Result<void>`）。部分ごとに`operator()`で戻す | `operator()`の`Error` |
| `may_run_short` | `private` | `records`: 戻すレコード | 書き込まれたデータの全体が、使える空きに入らないことがあるか。1 つのレコードが、長さ ÷ 64 KiB（切り捨て）+ 2 個の ECC ブロックに触れるとして数える | 失敗しない |
| `operator()`（名前空間の変更） | `public` | 同上 | `NamespaceEditor::replay()`し、ノードの値の inode ごとに`Flusher::on_edited()`を呼び、レコードのエントリと同じ名前を`ReplayOutcome::second_names`から除く | `replay()`の`Error` |
| `operator()`（属性の変更） | `public` | 同上 | `FileEditor::set_attributes()`し、`on_edited()`を呼ぶ。レコードはアクセス日時・更新日時を決めた値で持つので、同じ日時になる | `set_attributes()`の`Error` |
| `operator()`（領域の操作） | `public` | 同上 | `FileEditor::allocate()`し、`on_edited()`を呼ぶ | `allocate()`の`Error` |
| `operator()`（ノードの値） | `public` | 同上 | `XattrEditor::replay()`し、`on_edited()`を呼ぶ | `replay()`の`Error` |
| `operator()`（印） | `public` | 同上 | 何もしない | 失敗しない |
| `target_of`（非メンバ関数） | `public` | `record`: レコード | ログに出す inode 番号。名前空間の変更は最初のエントリのディレクトリ、印は 0 | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `fs_` / `files_` / `namespaces_` / `xattrs_` / `flusher_` / `space_` / `logger_` | `private` | コンストラクタで受け取る、戻す先の部品と WARNING の出力先 |
| `written_files_` / `written_bytes_` | `private` | データを戻したファイルと、戻したバイト数 |
| `compares_` | `private` | 今の内容と同じ書き込みを除くか |
| `outcome_` | `private` | `replay()`の戻り値 |
| `Outlook::remaining` / `is_removed_later` | `private` | 上のコメントのとおり |

**依存関係**: `FileSystem`（`write_file`） / `FileEditor`（`set_attributes`・`allocate`） / `NamespaceEditor`（`replay`） / `XattrEditor`（`replay`） / `Flusher`（`on_written`・`on_edited`） / `SpaceAccount`（`free_blocks`・`set_restoring`） / `Logger` / journal_format

**設計上の要点**:
- 空きが足りない操作が出たら、そこでやめる。後ろの操作だけを戻すと、ディスクに残っていたファイルを壊すことがあるためである（functional-design-journal.md「当て方」）
- **2 つ目の名前は、戻せたレコードのエントリにあれば解消したとする**。レコードは変えたディレクトリの値を持つので、戻すとそのディレクトリを記録し直し、中身はツリーにある名前だけになる。レコードに無い名前は、いつ・なぜできたかが分からないので、解消したとしない
- **後のレコードで無くなる内容は、すべてのレコードが空きに入ると分かったときだけ飛ばす**（`fits_when_skipping()`）。順に載せると、最後の状態は空きに入るのに、途中で入らなくなることがあるためである。入らないときは飛ばさず、先頭から順に戻して、入らない所でやめる。やめるときに飛ばしていると、置き換えるはずのレコードを戻さないので、`tmp`に書いて`rename`したファイルが空になる
- 空きに入らないことがあるときは、書き込まれたデータを今の内容と比べ、同じなら載せない。記録が終わってから記録した印を書くまでに止まると、最後のラウンドで記録したものも戻す。同じ内容をもう一度載せると、まだ記録していないものが空きに入らなくなるためである。余裕があるときは比べない。ディスクを読む時間がかかるためである
- `Journal::start()`より前に呼ぶので、戻す変更を変更のログに書かない（前のマウントの`.seg`を残して使う）
