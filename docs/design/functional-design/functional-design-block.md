# 機能設計書: ブロック / キャッシュレイヤー

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
ブロック / キャッシュレイヤーのクラス図とクラス詳細（責務・インターフェース・依存関係・設計上の要点）を定める。

親文書との境界は次のとおり:

- **本書に書く**: ブロック / キャッシュレイヤーに属する各クラスの設計
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。横断的な話題
  （データモデル定義・アルゴリズム設計・エラーハンドリング）は
  `functional-design-data-model.md`・`functional-design-algorithms.md`・
  `functional-design-error-handling.md`にある

---

## クラス図

```mermaid
classDiagram
    class BlockCache {
        -mutex mutex_
        -HashMap~EccBlockNo~ map_
        -LruList lru_
        -Config config_
        -DeviceIoLock& lock_
        -RetryingBlockReader& reader_
        +read_block(block_no: EccBlockNo, turn: Turn*) Result~BlockReadResult~
        +prefetch_block(block_no: EccBlockNo, turn: Turn&) PrefetchOutcome
        +forget(first: EccBlockNo, count: uint64) void
        +statistics() CacheStats
        +medium_changed() bool
        -evict_if_needed() void
        -read_from_device(block_no: EccBlockNo) Result~DeviceReadResult~
        -read_once_from_device(block_no: EccBlockNo) optional~ByteBuffer~
        -use_cached(guard, block_no) optional~Result~BlockReadResult~~
        -join_pending(guard, block_no) Result~BlockReadResult~
        -fill(guard, block_no, pending) Result~BlockReadResult~
    }

    class BlockReadResult {
        +BlockRef ref
        +bool unrecorded
    }

    class Entry {
        +shared_ptr~ByteBuffer~ data
        +shared_ptr~PendingRead~ pending
        +uint32 refs
        +bool unrecorded
    }

    class BlockRef {
        -BlockCache* owner_
        -EccBlockNo block_no_
        -shared_ptr~ByteBuffer~ data_
        +data() span~const byte~
        -release() void
    }

    class LruList {
        -list~EccBlockNo~ order_
        -HashMap~EccBlockNo~ position_
        +touch(block_no: EccBlockNo) void
        +erase(block_no: EccBlockNo) void
        +oldest_first() list~EccBlockNo~
    }

    class MetadataPrefetcher {
        -DeviceIoLock& lock_
        -RecordedRangeMap& range_
        -RetryingBlockReader& reader_
        -Statistics& statistics_
        -ChunkSize chunk_
        -TransferUnit transfer_
        -uint64 cache_limit_bytes_
        -vector~Chunk~ cacheable_
        -map~size_t, HeldChunk~ held_
        -uint64 held_total_
        -uint64 clock_
        -bool has_filled_
        +plan(extents: span~PhysicalExtent~) vector~Chunk~
        +load(chunks: span~Chunk~) Result~ChunkStore~
        +set_cache_limit(bytes: uint64) void
        +cache(extents: span~PhysicalExtent~) void
        -plan_cacheable(extents: span~PhysicalExtent~) vector~Chunk~
        -can_cache() bool
        -cacheable_index(lba: Lba) optional~size_t~
        -copy_held(c: Chunk, out: span~byte~) vector~Chunk~
        -copy_block(block: Lba, part: Chunk, target: span~byte~) bool
        -fill_missing(s: DeviceSession&, missing: span~Chunk~) void
        -fill(s: DeviceSession&, index: size_t) bool
        -fill_range(s: DeviceSession&, first: size_t, last: size_t) bool
        -fill_chunk(s: DeviceSession&, index: size_t) bool
        -salvage_transfer(s: DeviceSession&, chunk: Chunk, transfer: Chunk, held: HeldChunk&) bool
        -mark_readable(held: HeldChunk&, chunk: Chunk, part: Chunk)$ void
        -evict_for(bytes: uint64) void
        -read_chunk(s: DeviceSession&, c: Chunk, out: span~byte~) Result~void~
        -reread_by_ecc_block(s: DeviceSession&, transfer: Chunk, out: span~byte~) Result~void~
    }

    class ChunkStore {
        -vector~Entry~ entries_
        +insert(chunk: Chunk, bytes: vector~byte~) void
        +bytes(lba: Lba, count: uint64) span~const byte~
        +copy_blocks(extents: span~PhysicalExtent~) vector~byte~
        +size() size_t
    }

    class Chunk {
        +Lba start_lba
        +uint64 block_count
        +byte_length() uint64
    }

    class ChunkSize {
        -size_t bytes_
        +from_bytes(bytes: size_t)$ ChunkSize
        +bytes() size_t
    }

    class TransferUnit {
        -size_t bytes_
        +create(chunk: ChunkSize, max_blocks: uint32)$ Result~TransferUnit~
        +bytes() size_t
        +blocks() uint16
    }

    class RecordedRangeMap {
        -MediaInfo media_
        -optional~Lba~ recorded_end_
        -optional~Lba~ last_recorded_
        -vector~RecordedTrack~ tracks_
        -vector~SessionExtent~ sessions_
        +refresh(session: DeviceSession&) Result~void~
        +is_recorded(lba: Lba, count) bool
        +recorded_parts(chunk: Chunk) vector~Chunk~
        +recorded_end() optional~Lba~
        +last_recorded_address() optional~Lba~
        +tracks() span~const RecordedTrack~
        +sessions() span~const SessionExtent~
        +has_session(number: uint16) bool
        -refresh_tracks(session: DeviceSession&) Result~void~
    }

    class SessionExtent {
        +uint16 number
        +Lba start
        +Lba end
        +bool closed
    }

    class RecordedTrack {
        +uint16 session
        +Lba start
        +uint64 size
        +optional~Lba~ last_recorded
        +optional~Lba~ recorded_end
    }

    class RetryingBlockReader {
        -Statistics& statistics_
        -Logger& logger_
        -Config config_
        -Sleeper sleeper_
        +sleep_for(d: milliseconds)$ void
        +read(s: DeviceSession&, lba: Lba, count: uint16, out: span~byte~) Result~BlockReadOutcome~
        -log_failure(lba: Lba, error: Error) void
    }

    class BlockReadOutcome {
        -bool unrecorded_
        -size_t transferred_
        +recorded(transferred: size_t)$ BlockReadOutcome
        +unrecorded()$ BlockReadOutcome
        +is_unrecorded() bool
        +transferred() size_t
    }

    BlockCache *-- Entry
    BlockCache ..> BlockReadResult
    BlockCache ..> ReadOrder

    class ReadOrder {
        -mutex mutex_
        -condition_variable changed_
        -uint64 next_ticket_
        -set~uint64~ unfinished_
        +begin() Turn
        +active() size_t
        -wait_for(ticket: uint64) void
        -finish(ticket: uint64) void
    }
    BlockCache *-- LruList
    BlockReadResult o-- BlockRef
    BlockCache --> RetryingBlockReader
    MetadataPrefetcher ..> Chunk
    MetadataPrefetcher ..> ChunkStore
    MetadataPrefetcher --> RecordedRangeMap
    MetadataPrefetcher --> RetryingBlockReader
    MetadataPrefetcher o-- ChunkSize
    MetadataPrefetcher o-- TransferUnit
    TransferUnit ..> ChunkSize
    RetryingBlockReader ..> BlockReadOutcome
```

## BlockCache（物理層）

**説明**: ECC ブロック単位の読み出しキャッシュ。読み出しの単位を ECC ブロック
（64 KiB）に固定し、同じブロックへの要求を 1 本のコマンドにまとめる。ロックは
本クラスの `mutex_`（表と LRU を守る）と `DeviceIoLock`（デバイスを触る権利）の
2 つが関わり、**装置を読むあいだ `mutex_` を保持しない**。生存中の参照は
`BlockRef`、追い出し順序は`LruList`が持つ（いずれも本書内で独立したクラスとして
記載する。functional-design.md「クラス詳細の記載方針」）。

**責務**: ECC ブロック単位の LRU キャッシュと、同一ブロックへの並行要求の集約 (F-08 / F-20)。

```cpp
// statistics() が返す、キャッシュ 1 つの現在値
struct CacheStats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t evictions = 0;
    std::uint64_t coalesced = 0;       // 読み出し中のブロックに合流した回数
    std::uint64_t prefetched = 0;      // 先読みで読んだ ECC ブロックの数
    std::size_t   resident_bytes = 0;
    std::size_t   entry_count = 0;
    std::size_t   limit_bytes = 0;
};

// 読み出し中の ECC ブロック 1 つ。合流した要求が完了を待つ。mutex_ の下で読み書きする
struct PendingRead {
    std::condition_variable done;
    bool                    finished = false;
    bool                    unrecorded = false;
    std::optional<Error>    error;
};

class BlockCache {
public:
    // read_block の結果は 3 値である (F-13)。
    // 「未記録」を「エラー」にも「ゼロ」にも寄せない。
    // ゼロ埋めするか EIO とするかは呼び出し元の文脈で決まるため、この層では決定しない。
    //   - メタデータ一括読み込み → ゼロ埋めして継続 (MetadataPrefetcher)
    //   - 種別 0 の AD が指す範囲 → EIO (FileSystem)
    struct BlockReadResult {
        BlockRef ref;                  // unrecorded が false のときのみ有効
        bool     unrecorded = false;   // Blank Check (SK/ASC/ASCQ = 08/00/00)
    };

    // 装置読み出しの直前に呼ばれる継ぎ目。キャッシュのロックを解放した後、
    // DeviceSession を取る前に呼ぶ。RetryingBlockReader::Sleeper と同じ形である
    using ReadBarrier = void (*)(EccBlockNo);
    static void no_barrier(EccBlockNo block_no) noexcept;

    // 上限・媒体の大きさ・装置読み出し直前の継ぎ目をまとめた構成。
    // 継ぎ目 (before_device_read) は、ロックを保持していないことと相乗りが起きることを
    // 単体テストが確かめるために置く。仮想関数を増やさないため関数ポインタとする
    struct Config {
        std::size_t   limit_bytes = std::size_t{256} * 1024 * 1024;
        std::uint64_t medium_blocks;       // これ以降を読む要求は装置へ出さない (既定値を置かない)
        ReadBarrier   before_device_read = &BlockCache::no_barrier;
    };

    BlockCache(DeviceIoLock& lock, RetryingBlockReader& reader, Statistics& statistics,
              Config config);

    BlockCache(const BlockCache&) = delete;
    BlockCache& operator=(const BlockCache&) = delete;

    // 戻り値は参照カウント付きハンドル。生存中はエビクションされない (F-20)。
    // turn を渡すと、装置から読む必要があるときだけ、その Turn が来るまで待つ
    Result<BlockReadResult> read_block(EccBlockNo block_no, ReadOrder::Turn* turn);

    // 先読み。読み出し中の印を登録せず、リトライせずに 1 回だけ読む
    enum class PrefetchOutcome : std::uint8_t { kFetched, kCached, kStopped };
    PrefetchOutcome prefetch_block(EccBlockNo block_no, ReadOrder::Turn& turn);

    // 書き出しが ECC ブロックを書く前に呼ぶ。その ECC ブロックの内容を表から外す
    void forget(EccBlockNo first, std::uint64_t count) noexcept;

    CacheStats statistics() const;

    [[nodiscard]] bool medium_changed() const noexcept;

private:
    friend class BlockRef;   // BlockRef::release() から release() を呼ばせるため

    struct Entry {
        std::shared_ptr<const ByteBuffer> data;    // 完了済み
        std::shared_ptr<PendingRead>      pending; // 実行中 (集約用)
        std::uint32_t                     refs = 0;
        bool                              unrecorded = false;
    };

    // read_from_device の生の結果。呼び出し元の mutex_ を取り直す前の値を運ぶ
    struct DeviceReadResult {
        ByteBuffer data;
        bool       unrecorded = false;
    };

    // BlockRef から呼ばれる。自ら mutex_ を取ってから drop_reference() へ委譲する
    void release(EccBlockNo block_no) noexcept;

    // 参照カウントを1減らす。mutex_ を保持済みであることを前提とする
    // (join_pending/fill の失敗経路と release() の両方から、二重ロックを避けて呼ぶため)。
    // 0 になっても実体があれば何もしない(通常のエントリとしてエビクション対象に残す)。
    // 実体が無ければ(装置読み出しに失敗し待ち手が全員起きた項目)map_から取り除く
    void drop_reference(EccBlockNo block_no) noexcept;

    // 表に実体か読み出し中の項目があれば、その結果を返す。無ければ空
    std::optional<Result<BlockReadResult>> use_cached(std::unique_lock<std::mutex>& guard,
                                                      EccBlockNo block_no);

    // 既に読み出し中の項目に合流する。参照を先に予約してから完了を待つ
    // (待っている間に別スレッドがこの項目をエビクションすることを防ぐため)
    Result<BlockReadResult> join_pending(std::unique_lock<std::mutex>& guard,
                                        EccBlockNo block_no);

    // mutex_ を手放して装置から読み、戻ってきてから結果を登録する
    Result<BlockReadResult> fill(std::unique_lock<std::mutex>& guard, EccBlockNo block_no,
                                const std::shared_ptr<PendingRead>& pending);

    Result<DeviceReadResult> read_from_device(EccBlockNo block_no);

    // 先読み用。リトライせずに 1 回だけ読む
    std::optional<ByteBuffer> read_once_from_device(EccBlockNo block_no);

    // 常駐バイト数が上限を超えている間、LRU の末尾(最も古い)から
    // 参照カウント0のエントリを取り除く
    void evict_if_needed() noexcept;

    DeviceIoLock&                           lock_;
    // リトライは RetryingBlockReader が持つ (M2-a で実装済み)。
    // MetadataPrefetcher とは別のインスタンスである
    RetryingBlockReader&                    reader_;
    Statistics&                             statistics_;
    Config                                  config_;

    mutable std::mutex                      mutex_;
    std::unordered_map<EccBlockNo, Entry>   map_;
    LruList                                 lru_;
    std::size_t                             resident_bytes_ = 0;
    std::uint64_t                           hits_ = 0;
    std::uint64_t                           misses_ = 0;
    std::uint64_t                           evictions_ = 0;
    std::uint64_t                           coalesced_ = 0;
    std::uint64_t                           prefetched_ = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `no_barrier` | `public static` | `block_no`: 読み出そうとしているECCブロック番号 | なし（`void`）。`before_device_read`の既定値であり、何もしない | 失敗しない |
| `BlockCache()`（コンストラクタ） | `public` | `lock`: デバイスI/Oロック。`reader`: 読み替え・リトライを行う読み出し口。`statistics`: KPI実測用カウンタ。`config`: 上限・媒体サイズ・継ぎ目の構成 | - | - |
| `read_block` | `public` | `block_no`: 読みたいECCブロック番号。`turn`: 読み出し要求の`Turn`（「ReadOrder」）。`nullptr`なら順番を待たない。ファイルの読み出し（`FileSystem`）は必ず`Turn`を渡す | 実体を指す持ち手（`BlockRef`）と未記録の別を持つ`BlockReadResult`。実体があればそれを返し、他スレッドが読み出し中なら待ち合わせる（いずれも順番を待たない）。どちらでもなければ、`turn`があればその`Turn`を待ってから装置から読む | 要求位置が媒体の末尾を超える場合、または装置側の失敗（`OpticalDevice`/`DeviceSession`由来の`Error`）をそのまま返す |
| `prefetch_block` | `public` | `block_no`: 先読みするECCブロック番号。`turn`: 先読みを引き起こした要求の`Turn` | 表にあれば（読み出し中を含む）`kCached`。無ければ`Turn`を待って装置を1回だけ読み、成功なら参照0で表に入れて`kFetched`。失敗・未記録・媒体の末尾より後は表に入れず`kStopped` | 失敗しない（失敗は`kStopped`で表す） |
| `forget` | `public` | `first`/`count`: 外す ECC ブロックの範囲 | なし（`void`）。`mutex_`を持って、範囲の項目を`map_`と`lru_`から外し、`resident_bytes_`を減らす。参照中の項目と読み出し中の項目は無い（その ECC ブロックを指すバージョンの読み出しと、装置から読む要求は、書き出しの`Turn`より前に終わっている。functional-design-fs.md「FileSystem」の設計上の要点） | 失敗しない |
| `statistics` | `public` | なし | キャッシュの現在値のスナップショット（`CacheStats`）。ヒット・ミス・エビクションの3つは`Statistics`にも加算するが、そちらはプロセス全体の累計であり、`CacheStats`はキャッシュ1つの現在の姿を表す | 失敗しない |
| `medium_changed` | `public` | なし | `lock_.medium().has_changed()`。マウント中にメディアが交換されたか（functional-design-device.md「MediumWatch」）。`FileSystem::medium_changed()`が使う | 失敗しない |
| `release` | `private` | `block_no`: 参照を手放すECCブロック番号 | なし（`void`）。`mutex_`を取得してから`drop_reference()`へ委譲する | 失敗しない |
| `drop_reference` | `private` | `block_no`: 参照カウントを減らすECCブロック番号 | なし（`void`）。`mutex_`保持済みを前提とする | 失敗しない |
| `use_cached` | `private` | `guard`: 保持中のロック。`block_no`: 引くECCブロック番号 | 実体があればその`BlockReadResult`、読み出し中なら合流した結果。表に無ければ空 | `join_pending`の失敗をそのまま返す |
| `join_pending` | `private` | `guard`: 保持中のロック。`block_no`: 合流するECCブロック番号 | 先行の読み出しが完了した後の`BlockReadResult` | 先行の読み出しが失敗していれば、その`Error`を返し参照を取り消す |
| `fill` | `private` | `guard`: 保持中のロック。`block_no`: 読み出すECCブロック番号。`pending`: 完了を待つ他スレッドへ通知する対象 | 装置から読み出した結果の`BlockReadResult` | `read_from_device`の失敗をそのまま返し、待ち手へ通知したうえで参照を取り消す |
| `read_once_from_device` | `private` | `block_no`: 読み出すECCブロック番号 | ECCブロック1つ分のデータ。`DeviceSession::read10`を転送単位ごとに1回ずつ出し、どれかが失敗（未記録を含む）すれば空 | 失敗は空で表す |
| `read_from_device` | `private` | `block_no`: 読み出すECCブロック番号 | ECCブロック1つ分の`DeviceReadResult`（末尾・未記録分はゼロのまま残る） | `RetryingBlockReader::read`の失敗をそのまま返す |
| `evict_if_needed` | `private` | なし | なし（`void`）。常駐バイト数が上限以下になるまでLRU末尾から取り除く | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `lock_` | `private` | 装置を触る権利を仲介するロック。装置読み出しの直前直後にのみ取得・解放する |
| `reader_` | `private` | リトライ・3値判定を行う読み出し口。`MetadataPrefetcher`とは別のインスタンスである |
| `statistics_` | `private` | ヒット・ミス・エビクションをプロセス全体の累計として加算するカウンタ |
| `config_` | `private` | 上限バイト数・媒体の大きさ・装置読み出し直前の継ぎ目 |
| `mutex_` | `private` | `map_`・`lru_`・`resident_bytes_`等の内部状態を守るロック。装置を読むあいだは保持しない |
| `map_` | `private` | ECCブロック番号から`Entry`への表。キャッシュ本体 |
| `lru_` | `private` | 追い出し順序を管理する`LruList` |
| `resident_bytes_` | `private` | 現在常駐しているバイト数の合計 |
| `hits_` | `private` | `statistics()`が返す`CacheStats`用のヒット数（キャッシュ1つの現在値） |
| `misses_` | `private` | 同上のミス数 |
| `evictions_` | `private` | 同上のエビクション数 |
| `coalesced_` | `private` | 同上の、既に読み出し中だった項目に合流した回数 |
| `prefetched_` | `private` | 同上の、先読みで表に入れた回数 |

**ロック順序**（F-20 のロック階層と「ReadOrder」の`Turn`の規則に従う）:

```
1. キャッシュロック取得
2. ヒット      → 参照カウント加算 → 解放 → 返す
   実行中      → PendingRead を共有 → 解放 → 完了を待つ (キャッシュロックを保持しない)
   ミス        → (turn があれば) キャッシュロック解放 → Turn を待つ → キャッシュロック再取得 → 表を引き直す
               → PendingRead を登録 → キャッシュロック解放
3. DeviceSession 取得 (デバイス I/O ロック)   ← キャッシュロックは保持していない
4. READ(10) 実行
5. DeviceSession 破棄 (デバイス I/O ロック解放)
6. キャッシュロック再取得 → 結果を登録 → PendingRead を完了させて待機者を起こす
7. 上限超過分を LRU 末尾からエビクション (参照カウント 0 のもののみ)
```

**依存関係**: `DeviceIoLock` / `RetryingBlockReader` / `Statistics` / `BlockRef`（`friend`） / `LruList` / `ReadOrder`（`Turn`）

**設計上の要点**:
- **`Turn`は `PendingRead` を登録する前に待つ**。登録してから待つと、前の`Turn`の要求が同じブロックへ合流したとき、
  前の`Turn`は後の`Turn`の読み出しを待ち、後の`Turn`は前の`Turn`の終了を待って、互いに止まる
- **ヒットと読み出し中への合流は`Turn`を待たない**。装置を読まないため、受付順を保つ必要が無い
- **先読み（`prefetch_block`）は読み出し中の印を登録しない**。先読みを引き起こした要求が`Turn`を持つ間、他の要求は装置を読めないため、
  重複読み出しは起きない。印を登録すると、先読みが失敗したときに合流した待ち手へ失敗を渡してしまう。
  先読みで失敗したブロックは、後で要求が読むときに通常どおりリトライする
- **先読みはリトライしない**（`RetryingBlockReader`を使わない）。要求していない範囲の読みにくさで、要求の応答を数秒遅らせないためである
- 先読みした分はグローバルな`cache_hits`/`cache_misses`に数えず、`CacheStats::prefetched`に数える
- **書き出しが ECC ブロックを書く前に、その ECC ブロックを表から外す**（`forget()`。functional-design-fs.md「Flusher」）。空きに戻した領域に新しいデータを書いた後に、古い内容を返さないためである
- **`release()`と`drop_reference()`を分ける**。`BlockRef`から呼ばれる`release()`は
  自ら`mutex_`を取得する必要があるのに対し、`join_pending`/`fill`の失敗経路は
  既に`mutex_`を保持したまま参照を取り消す必要がある。1つの関数にすると
  どちらかの経路で二重ロックになる

## ReadOrder

**説明**: ディスク I/O の要求（ファイルの読み出し要求と、書き出しのコマンド列）に受付順の番号を振り、番号の順に装置を使うことを許す（PRD F-20「ディスクへの I/O は、発生した順に行う」）。
複数のスレッドが同時に読み出し要求を処理しても、装置への READ が要求を受け付けた順に出るようにするためである。書き出し（functional-design-fs.md「Flusher」）も同じ順番に並び、先に並んだ読み出しを追い越さない。
各スレッドは ECC ブロックを 1 つ読むたびにデバイスのロック（`DeviceIoLock`）を取り直すため、ロックの取得順だけでは
要求の途中に別の要求の READ が割り込み、位置の順が崩れる。光ディスクドライブは位置の順に読まれると自ら先を読み、
手前に戻ると大きく遅くなる。

**責務**: 受付順の番号の発行と、「自分より前の`Turn`がすべて終わった」ことの判定。読み出しと書き出しを区別しない。

```cpp
class ReadOrder {
public:
    class Turn {                          // 1 つのディスク I/O の要求に振る受付順の権利
    public:
        Turn(const Turn&) = delete;       // コピー・ムーブは不可。begin() の戻り値をそのまま受ける
        Turn& operator=(const Turn&) = delete;
        Turn(Turn&&) = delete;
        Turn& operator=(Turn&&) = delete;
        ~Turn();                          // Turn を終える
        void wait();                      // 自分より前の Turn がすべて終わるまで待つ
    private:
        friend class ReadOrder;
        Turn(ReadOrder& order, std::uint64_t ticket) noexcept;
        ReadOrder&    order_;
        std::uint64_t ticket_;
    };

    ReadOrder() = default;
    ReadOrder(const ReadOrder&) = delete;
    ReadOrder& operator=(const ReadOrder&) = delete;
    ReadOrder(ReadOrder&&) = delete;
    ReadOrder& operator=(ReadOrder&&) = delete;
    ~ReadOrder() = default;

    [[nodiscard]] Turn        begin();         // 受付順の番号を振る
    [[nodiscard]] std::size_t active() const;  // 終えていない Turn の数

private:
    void wait_for(std::uint64_t ticket);
    void finish(std::uint64_t ticket);

    mutable std::mutex           mutex_;
    std::condition_variable      changed_;
    std::uint64_t                next_ticket_ = 0;
    std::set<std::uint64_t>      unfinished_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ReadOrder()`（既定コンストラクタ）/ `~ReadOrder()` | `public` | なし | `Turn`を持たない`ReadOrder`。コピー・ムーブはできない（`Turn`が発行元を参照するため） | - |
| `begin` | `public` | なし | 次の受付番号を持つ`Turn`。番号は単調に増える | 失敗しない |
| `active` | `public` | なし | 終えていない`Turn`の数（観測用） | 失敗しない |
| `wait_for` | `private` | `ticket`: 待つ`Turn`の番号 | なし。終えていない`Turn`のうち最小が`ticket`になるまで待つ | 失敗しない |
| `finish` | `private` | `ticket`: 終える`Turn`の番号 | なし。`Turn`を終え、待っている`Turn`へ知らせる | 失敗しない |
| `Turn::wait` | `public` | なし | なし。`wait_for`へ委譲する | 失敗しない |
| `Turn::~Turn` | `public` | - | `Turn`を終える（`finish`）。要求が失敗して途中で戻っても必ず呼ばれる | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `mutex_` | `private` | 以下の 2 つを守るロック |
| `changed_` | `private` | `Turn`が終わったことを待っている`Turn`へ知らせる |
| `next_ticket_` | `private` | 次に振る番号 |
| `unfinished_` | `private` | 終えていない`Turn`の番号の集合 |
| `Turn::order_` | `private` | `Turn`を発行した`ReadOrder` |
| `Turn::ticket_` | `private` | この`Turn`の番号 |

**依存関係**: なし

**設計上の要点**:
- **「自分の`Turn`が来た」は、終えていない`Turn`のうち自分が最小であること**とする。後の`Turn`が先に終わっても（キャッシュに当たって
  装置を読まなかった等）、前の`Turn`を妨げない
- **`Turn`は要求の単位で持つ**。要求が必要とする ECC ブロックをすべて読み終えるまで`Turn`を終えないため、要求の途中に
  後の要求の READ が割り込まない。代わりに、前の要求がリトライなどで時間がかかると後の要求も待つ
- `rurifs` の `main()`（`src/fuse/main.cpp`）が 1 つ持ち、`FileSystem` が参照する
- **`Turn`を待つときは、ほかのロックを持たない**。`Turn`は PRD F-20 のロック階層に含めない。ほかのロックはすべて`Turn`を待ち終えた後に取る。
  ロックを持ったまま待つと、前の`Turn`の持ち主がそのロックを待つ場合に、互いを待って止まる。`Turn`の待ちは`BlockCache::read_block()`・`prefetch_block()`の中で起きるので、
  inode 単位のデータロックと dirty ブロックマップのロックを持ったまま、これらを呼ばない。`PendingRead`を登録する前に待つことは「BlockCache（物理層）」の設計上の要点に書く

## BlockRef

**説明**: `BlockCache`が返す、生存中はエビクションされないことを保証する
参照カウント付きハンドル。コピー不可・ムーブのみで、破棄時に自動で参照を返す
RAII型である。

**責務**: `BlockCache`から借用したブロックデータへの安全な参照を1つ表す (F-20)。

```cpp
class BlockRef {
public:
    BlockRef() noexcept = default;

    BlockRef(BlockCache& owner, EccBlockNo block_no, std::shared_ptr<const ByteBuffer> data) noexcept;

    ~BlockRef();

    BlockRef(const BlockRef&) = delete;
    BlockRef& operator=(const BlockRef&) = delete;

    BlockRef(BlockRef&& other) noexcept;
    BlockRef& operator=(BlockRef&& other) noexcept;

    std::span<const std::byte> data() const noexcept;

private:
    // 破棄・ムーブ代入前に呼ぶ。owner_ が nullptr（既定構築 or ムーブ済み）なら何もしない
    void release() noexcept;

    BlockCache*                       owner_ = nullptr;
    EccBlockNo                        block_no_ = 0;
    std::shared_ptr<const ByteBuffer> data_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `BlockRef()`（既定コンストラクタ） | `public` | なし | 何も参照しない空のハンドル | - |
| `BlockRef()`（コンストラクタ） | `public` | `owner`: 参照元の`BlockCache`。`block_no`: 参照するECCブロック番号。`data`: 実体への共有ポインタ | `owner`が保持するブロックを指すハンドル。`BlockCache`のみが構築する（`friend`） | - |
| `~BlockRef()`（デストラクタ） | `public` | なし | なし。`release()`を呼び、生きていれば`owner_->release(block_no_)`で参照カウントを1減らす | 失敗しない（`noexcept`相当の操作のみ） |
| `BlockRef(BlockRef&&)`（ムーブコンストラクタ） | `public` | `other`: 移動元 | `other`が持っていた参照を引き継ぎ、`other`は空になる | 失敗しない |
| `operator=(BlockRef&&)`（ムーブ代入） | `public` | `other`: 移動元 | 自身が既に持っていた参照を`release()`で手放してから`other`の参照を引き継ぐ | 失敗しない |
| `data` | `public` | なし | 参照先のバイト列（`std::span`）。空のハンドルなら空の`span` | 失敗しない |
| `release` | `private` | なし | なし（`void`）。`owner_`が`nullptr`でなければ`owner_->release(block_no_)`を呼び、`owner_`を`nullptr`に、`data_`をリセットする | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `owner_` | `private` | 参照元の`BlockCache`。空のハンドル・ムーブ済みのハンドルでは`nullptr` |
| `block_no_` | `private` | 参照しているECCブロック番号 |
| `data_` | `private` | 実体への共有ポインタ。`BlockCache::Entry::data`と共有する |

**依存関係**: `BlockCache`（構築と`release()`の呼び出し先。`friend class BlockRef`により`BlockCache::release()`へアクセスする）

**設計上の要点**:
- **コピーできない**。参照を複製できると、どこで参照が尽きるのかを追えなくなるためである

## LruList

**説明**: ECC ブロック番号を古い順に並べ、`touch()`/`erase()`をO(1)で行うための
補助構造。`std::list`による順序と、番号からイテレータへの`std::unordered_map`を
併せ持つことで、末尾以外の要素の削除・移動も走査なしに行える。

**責務**: `BlockCache`のエビクション順序（最も古いブロックから追い出す）を管理する (F-20)。

```cpp
class LruList {
public:
    // 既に登録済みなら一度取り除いてから末尾へ積み直す(最新扱いにする)
    void touch(EccBlockNo block_no);

    void erase(EccBlockNo block_no);

    const std::list<EccBlockNo>& oldest_first() const noexcept { return order_; }

private:
    std::list<EccBlockNo>                                        order_;
    std::unordered_map<EccBlockNo, std::list<EccBlockNo>::iterator> position_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `touch` | `public` | `block_no`: 最新として扱いたいECCブロック番号 | なし（`void`）。登録済みなら`erase()`してから末尾へ積み直す。未登録なら新規に末尾へ積む | 失敗しない |
| `erase` | `public` | `block_no`: 取り除くECCブロック番号 | なし（`void`）。未登録なら何もしない | 失敗しない |
| `oldest_first` | `public` | なし | 古い順に並んだECCブロック番号の一覧（`order_`への参照） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `order_` | `private` | 古い順から新しい順に並んだECCブロック番号のリスト |
| `position_` | `private` | ECCブロック番号から`order_`内のイテレータへの表。`erase()`をO(1)にするために持つ |

**依存関係**: なし

## MetadataPrefetcher

**説明**: ICB を辿るランダムアクセスを LBA 昇順の少数のシーケンシャル読み出しへ
置き換える。計画（`plan()`）と発行（`load()`）を分けているのは、計画が I/O を
伴わない純粋な計算であり単体で検査できるようにするためである。
ツリー構築の間は、`cache()` で渡された範囲（Metadata File）を上限付きでキャッシュし、
ICB ごとの `load()` を装置から読まずに返す (F-19)。

**責務**: 読み出し対象のエクステント列を LBA 昇順のチャンクへ計画し、
1 つのコマンド列としてまとめて発行する。`cache()` で渡された範囲を、上限の中で
先読みと LRU を使って保持する (F-19)。

```cpp
class MetadataPrefetcher {
public:
    // 計画の単位 C と発行の単位 T は構築時に確定し、以後変わらない。
    // 呼び出しごとに渡すと、同じ prefetcher が呼び出しごとに別の粒度で計画しうる。
    MetadataPrefetcher(DeviceIoLock& lock, const RecordedRangeMap& range,
                       RetryingBlockReader& reader, Statistics& statistics,
                       ChunkSize chunk, TransferUnit transfer) noexcept;

    std::vector<Chunk> plan(std::span<const PhysicalExtent> extents) const;

    Result<ChunkStore> load(std::span<const Chunk> chunks);

    void set_cache_limit(std::uint64_t bytes) noexcept;

    void cache(std::span<const PhysicalExtent> extents);

private:
    struct HeldChunk {
        std::vector<std::byte> bytes;
        std::vector<bool>      readable;
        std::uint64_t          last_use = 0;
    };

    std::vector<Chunk> plan_cacheable(std::span<const PhysicalExtent> extents) const;
    bool can_cache() const noexcept;
    std::optional<std::size_t> cacheable_index(Lba lba) const noexcept;
    std::vector<Chunk> copy_held(const Chunk& chunk, std::span<std::byte> out);
    bool copy_block(Lba block, const Chunk& part, std::span<std::byte> target);
    void fill_missing(DeviceSession& session, std::span<const Chunk> missing);
    bool fill(DeviceSession& session, std::size_t index);
    bool fill_range(DeviceSession& session, std::size_t first, std::size_t last);
    bool fill_chunk(DeviceSession& session, std::size_t index);
    bool salvage_transfer(DeviceSession& session, const Chunk& chunk, const Chunk& transfer,
                          HeldChunk& held);
    static void mark_readable(HeldChunk& held, const Chunk& chunk, const Chunk& part) noexcept;
    void evict_for(std::uint64_t bytes);

    Result<void> read_chunk(DeviceSession& session, const Chunk& chunk, std::span<std::byte> out);

    Result<void> reread_by_ecc_block(DeviceSession& session, const Chunk& transfer,
                                     std::span<std::byte> out);

    DeviceIoLock&            lock_;
    const RecordedRangeMap&  range_;
    RetryingBlockReader&     reader_;
    Statistics&              statistics_;
    ChunkSize                chunk_;
    TransferUnit             transfer_;
    std::uint64_t                    cache_limit_bytes_ = 0;
    std::vector<Chunk>               cacheable_;
    std::map<std::size_t, HeldChunk> held_;
    std::uint64_t                    held_total_ = 0;
    std::uint64_t                    clock_ = 0;
    bool                             has_filled_ = false;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `MetadataPrefetcher()`（コンストラクタ） | `public` | `lock`: コマンド列を取るためのロック。`range`: 記録済み範囲（`refresh()`は呼び出し側が済ませておく）。`reader`: 読み替え・リトライ・3値判定を行う読み出し口。`statistics`: KPI実測用カウンタ。`chunk`: 計画の単位C。`transfer`: 発行の単位T | - | - |
| `plan` | `public` | `extents`: 順不同・重なりを許すエクステント列 | LBA昇順のチャンク（`std::vector<Chunk>`）。1つも読む必要が無ければ空。全体が未記録の範囲はチャンクにしない | I/Oを発行しないため失敗しない |
| `load` | `public` | `chunks`: `plan()`が返したチャンク列 | 各チャンクの内容（`ChunkStore`）。ECC ブロックごとにキャッシュから写す（転送・チャンクの境目をまたいでもよい）。写せない ECC ブロックがあれば、それを含む`cacheable_`のチャンクを`fill()`してから写し直し、なお写せないもの（範囲外・読めなかった ECC ブロック）だけを連続する範囲ごとに`read_chunk`で直接読む（キャッシュに入れない）。装置を読むのは 1 つの`DeviceSession`で、どのチャンクもキャッシュから写せればロックを取らない | 直接読んだ`read_chunk`が回復できない失敗を返せば`Error`を返す |
| `set_cache_limit` | `public` | `bytes`: キャッシュの上限（既定 0） | なし（`void`）。上限が`chunk_`より小さければキャッシュを使わない | 失敗しない |
| `cache` | `public` | `extents`: キャッシュする範囲（Metadata File の記録済み範囲） | なし（`void`）。`plan_cacheable(extents)`を`cacheable_`に持ち、持っていたキャッシュを捨て、KPI の分母（`metadata_extent_bytes`は正規化後・隙間吸収前の合計、`chunk_bytes`、`transfer_bytes`）を設定する。I/O を発行しない | 失敗しない |
| `plan_cacheable` | `private` | `extents`: キャッシュする範囲 | LBA 昇順のチャンク列。`plan()`と同じく隙間が`chunk_`未満の区間を連結し、ECC ブロックの境目へ揃え、揃えた後に重なる・接する区間をまとめ、記録済みの部分ごとに分け（`RecordedRangeMap::recorded_parts()`）、`chunk_`で区切る | I/O を発行しないため失敗しない |
| `can_cache` | `private` | なし | `cache_limit_bytes_`が`chunk_`以上なら`true` | 失敗しない |
| `cacheable_index` | `private` | `lba`: 論理ブロック | `lba`を含む`cacheable_`のチャンクの添字。キャッシュを使わない、または含むチャンクが無ければ`nullopt` | 失敗しない |
| `copy_held` | `private` | `chunk`: 写す範囲。`out`: 写し先（`chunk`の長さ） | `chunk`に重なる ECC ブロックのうち`copy_block()`で写せなかったものの、連続する範囲（`chunk`で切ったもの）の列 | 失敗しない |
| `copy_block` | `private` | `block`: ECC ブロックの先頭 LBA。`part`: その ECC ブロックのうち写す範囲。`target`: 写し先 | 含むチャンクが`held_`にあり、その ECC ブロックが`readable`なら写して使った時刻を新しくし`true`。そうでなければ`false` | 失敗しない |
| `fill_missing` | `private` | `session`: デバイスセッション。`missing`: 写せなかった範囲 | なし（`void`）。範囲の ECC ブロックを含む`cacheable_`のチャンクごとに`fill()`する。`fill()`が打ち切ったら、以後は`fill()`を呼ばない | 失敗しない |
| `fill` | `private` | `session`: デバイスセッション。`index`: 当たった`cacheable_`の添字 | 読み込みを打ち切れば`false`（`fill_range()`の結果）、それ以外は`true`。最初の読み込み（`has_filled_`が偽）は先頭から上限に収まるだけを`fill_range()`し、`index`がそこに含まれれば終える。以後は`index`が`held_`にあれば何もしない（読み込みを試みたチャンクは、一部が読めなくても捨てられるまで読み直さない）。無ければ`index`と、上限に収まれば後ろの 1 チャンク（先読み）を読む。範囲内で既に持つチャンクは使った時刻を新しくし、足りない量を`evict_for()`で空けてから`fill_range()`する | 失敗しない（読めなかった分は持たない） |
| `fill_range` | `private` | `session`: デバイスセッション。`first`/`last`: `cacheable_`の半開区間 | 範囲を読み終えれば`true`。`fill_chunk()`が打ち切れば`false` | 失敗しない |
| `fill_chunk` | `private` | `session`: デバイスセッション。`index`: 読む`cacheable_`の添字 | チャンク全体のバッファ（ゼロで確保）へ転送単位で読み、読めた ECC ブロックを`readable`にして`held_`に入れる。特定のブロックが読めない失敗（`is_unreadable_block()`）と未記録（Blank Check）の転送は`salvage_transfer()`し、次の転送へ進む。それ以外の失敗（メディアが無い・NOT READY・HARDWARE ERROR・MEDIUM FORMAT CORRUPTED・センスを伴わない失敗など）は、転送・読み直しのどちらで起きても読めた分を入れて`false` | 失敗しない |
| `salvage_transfer` | `private` | `session`: デバイスセッション。`chunk`: 入れ先のチャンク。`transfer`: 読めなかった転送。`held`: 入れ先 | ECC ブロック単位で読み直し、読めたもの（Blank Check でゼロと確定したものを含む）を`readable`にする。`is_unreadable_block()`の失敗は飛ばして続け、それ以外の失敗なら`false` | 失敗しない |
| `mark_readable` | `private static` | `held`: 入れ先。`chunk`: `held`のチャンク。`part`: 読めた範囲 | なし（`void`）。`part`に重なる ECC ブロックの`readable`を真にする | 失敗しない |
| `evict_for` | `private` | `bytes`: これから入れる量 | なし（`void`）。持つ量が上限を超えないよう、使った時刻が古いチャンクから捨てる | 失敗しない |
| `read_chunk` | `private` | `session`: デバイスセッション。`chunk`: 読み出す範囲。`out`: 転送先 | なし（`void`）。`transfer_`単位に分割して`reader_.read()`を呼び、未記録の転送は`reread_by_ecc_block`で読み直して次の転送へ進む | `reader_.read`・`reread_by_ecc_block`の失敗をそのまま返す |
| `reread_by_ecc_block` | `private` | `session`: デバイスセッション。`transfer`: Blank Check を返した転送。`out`: 転送先（`transfer`の長さ） | なし（`void`）。ECC ブロックごとにゼロで埋めてから読み、Blank Check のブロックはゼロのまま残して、転送の最後まで読み進める | ECC ブロックの読み出し失敗をそのまま返す |
| `to_sorted_chunks` | `-`（匿名名前空間） | `extents`: 順不同のエクステント列 | 同じ範囲を`Chunk`にして開始位置の昇順に並べた列 | 失敗しない |
| `coalesce` | `-`（匿名名前空間） | `regions`: 開始位置の昇順の区間。`slack`: 吸収する隙間の上限（論理ブロック数） | 重なる・接する区間と、隙間が`slack`以下の区間をつないだ列 | 失敗しない |
| `clip_to_recorded` | `-`（匿名名前空間） | `regions`: 区間の列。`range`: 記録済み範囲 | 各区間を`RecordedRangeMap::recorded_parts()`で記録済みの部分に分けて並べた列 | 失敗しない |
| `append_aligned_chunks` | `-`（匿名名前空間） | `region`: 区間。`chunk_blocks`: チャンクの大きさ（論理ブロック数）。`out`: 積み先 | なし（`void`）。区間の始まりを ECC ブロックの境目へ切り下げ、終わりを切り上げ、`chunk_blocks`ごとに区切って`out`へ積む | 失敗しない |
| `total_bytes` | `-`（匿名名前空間） | `regions`: 区間の列 | 各区間のバイト数の合計 | 失敗しない |
| `set_counter` | `-`（匿名名前空間） | `counter`: 統計のカウンタ。`value`: 設定する値 | なし（`void`）。`memory_order_relaxed`で値を書く（KPI の分母の設定に使う） | 失敗しない |
| `align_to_ecc` | `-`（匿名名前空間） | `regions`: 区間の列 | 各区間の始まりを ECC ブロックの境目へ切り下げ、終わりを切り上げた列（区切らない） | 失敗しない |
| `part_of` | `-`（匿名名前空間） | `whole_bytes`: `whole`の内容。`whole`: チャンク。`part`: `whole`に含まれる範囲 | `whole_bytes`のうち`part`に当たる部分 | 失敗しない（`part`が`whole`に含まれることは呼び出し側が保つ） |
| `is_unreadable_block_error` | `-`（匿名名前空間） | `error`: 読み出しの失敗 | センスを持ち、それが特定のブロックが読めない失敗（`is_unreadable_block()`）なら`true` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `lock_` | `private` | `load()`が装置を読むときに1つの`DeviceSession`を取るためのロック |
| `range_` | `private` | 記録済み範囲の判定に使う（`refresh()`は呼び出し側が済ませておく） |
| `reader_` | `private` | リトライ・3値判定を行う読み出し口。`BlockCache`とは別のインスタンスである |
| `statistics_` | `private` | 発行コマンド数・読み出しバイト数等のKPI実測用カウンタ |
| `chunk_` | `private` | 計画の単位C |
| `transfer_` | `private` | 発行の単位T |
| `cache_limit_bytes_` | `private` | キャッシュの上限（`set_cache_limit()`） |
| `cacheable_` | `private` | キャッシュする範囲の`plan_cacheable()`結果。`cache()`が設定する |
| `held_` | `private` | 読み込みを試みたチャンク（`cacheable_`の添字ごと）。チャンク全体のバッファ、ECC ブロックごとに読めたか（未記録でゼロと確定したものを含む）、使った時刻を持つ |
| `held_total_` | `private` | `held_`が確保したバッファの合計の大きさ。一部が読めなかったチャンクも確保した分を数える |
| `clock_` | `private` | 使った時刻を振るための通し番号。同時に読んだチャンクにも読み込んだ順に振り、捨てる順を決める |
| `has_filled_` | `private` | 最初の読み込み（先頭から上限まで）を済ませたか |

`Chunk`（`chunk.hpp`）は`start_lba`（開始位置）と`block_count`（論理ブロック数）を持つ値型で、
`byte_length()`（`public`）は`block_count × 2048`を返す。

記録済み範囲の終端は「LRA を ECC ブロック境界へ切り上げた位置」とする (F-19)。
BD の記録は 32 論理ブロック単位で行われるため、LRA を含む ECC ブロックは
全体が物理的に記録済みである。切り上げないと読めるはずの領域を未記録と誤判定する。
切り上げは `kLogicalBlocksPerEccBlock`（`common/types.hpp`）を用いる。

**依存関係**: `DeviceIoLock` / `RecordedRangeMap` / `RetryingBlockReader` / `Statistics` /
`DeviceSession`（引数としてのみ）

**設計上の要点**:
- 計画のアルゴリズムは`functional-design-algorithms.md`「メタデータのチャンク計画」を参照
- `load()` は装置を読むチャンクを **1 つの `DeviceSession`** で発行する
- **キャッシュは Metadata File を上限まで持つ** (F-19)。ツリー構築は ICB・ディレクトリ・EA・AD を 1 件ずつ`plan()`/`load()`するため、
  持たなければ 2 KiB の File Entry ごとに 64 KiB の ECC ブロックを装置から読み直す。最初の読み込みを先頭から上限までとするのは、
  上限に収まる Metadata File を LBA 昇順の 1 回の読み出しにするためである。上限を超える場合は、当たったチャンクと後ろの 1 チャンクを続けて読む。
  Metadata File はファイルの追加に伴って後ろへ伸び、一緒に書かれた File Entry は近くに並ぶためである
- `load()` で直接読んだもの（範囲外など）はキャッシュに入れない。Metadata Partition を使うボリュームでは、範囲外を読むのは
  Metadata File 自身の Extended File Entry などに限られ、持っても読み出しは減らない
- キャッシュは ECC ブロック単位で引く。要求が転送・チャンクの境目をまたいでも、手元にあるものは装置から読み直さない (F-19「RAM 上に保持したものを解析する」)
- 読み出しに失敗した転送があっても残りを読む。媒体の一部が読めないだけで Metadata File の残りを捨てると、ICB ごとの読み出しに戻るためである。
  先へ進むのは特定のブロックが読めない失敗（センスキー MEDIUM ERROR で ASC が 11h・15h）だけで、それ以外は打ち切る。
  `kDeviceIo` はタイムアウトなど通信の失敗も含み、MEDIUM ERROR は媒体全体の失敗（MEDIUM FORMAT CORRUPTED など）も含むため、
  エラーコードやセンスキーだけでは判定しない。装置全体の失敗で読み続けると、残りをすべて ECC ブロック単位のリトライ付きで読み、マウントが長時間止まる
- キャッシュを埋める処理の失敗はエラーにしない。エラーを返すのは、読めなかったブロックを含む要求を直接読んで失敗したときだけである
- キャッシュの範囲でも、Metadata File の区間どうしの隙間を`plan()`と同じく吸収する。吸収した隙間が未記録でも、記録済みの部分ごとに分けて読み、
  Blank Check を返した ECC ブロックだけをゼロにして後ろを読み続けるため、後ろの記録済みの区間は失われない（`functional-design-algorithms.md`「メタデータのチャンク計画」）。
  ECC ブロックの境目へ揃えた後に重なる区間をまとめるのは、同じ ECC ブロックを 2 つのチャンクに入れないためである（同じ ECC ブロックは一緒に記録される）
- キャッシュは prefetcher とともに、ツリー構築の後に解放される。マウント後の`BlockCache`と同時には持たない
- 発行コマンド数・読み出しバイト数・実際に使ったバイト数を統計へ記録し、KPI の実測に用いる
- **マウント時の一括検証** (F-19) は `RecordedRangeMap::is_recorded()` を使うファイルシステムレイヤーの処理である
  （`functional-design-fs.md`「unrecorded_check」）

## ChunkStore

**説明**: `MetadataPrefetcher::load()`が読み出した内容を LBA で引ける入れ物。

**責務**: 読み出し済みのチャンク群を保持し、LBA と論理ブロック数から対応するバイト列を引く。

```cpp
class ChunkStore {
public:
    void insert(const Chunk& chunk, std::vector<std::byte> bytes);

    std::span<const std::byte> bytes(Lba lba, std::uint64_t block_count) const noexcept;

    std::vector<std::byte> copy_blocks(std::span<const PhysicalExtent> extents) const;

    std::size_t size() const noexcept { return entries_.size(); }

private:
    struct Entry {
        Chunk                   chunk;
        std::vector<std::byte>  bytes;
    };

    std::vector<Entry> entries_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `insert` | `public` | `chunk`: 読み出した範囲。`bytes`: 読み出した内容 | なし（`void`）。`entries_`へ1件追加する | 失敗しない |
| `bytes` | `public` | `lba`: 引きたい範囲の開始。`block_count`: 論理ブロック数 | 要求範囲を丸ごと含むチャンクがあればそのバイト列。無ければ空の`span` | 失敗しない |
| `copy_blocks` | `public` | `extents`: 引きたい範囲の列 | 各範囲のブロックを、列の順に`bytes()`で引いてつないだコピー。範囲がチャンクをまたいでもよい。1 ブロックでも無ければ空 | 失敗しない |
| `size` | `public` | なし | 保持しているチャンク数 | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `entries_` | `private` | 読み出し済みのチャンクとバイト列の組の一覧 |

**依存関係**: `Chunk`（値型。読み出し範囲を表す）

**設計上の要点**:
- 長さがディスクの内容で決まる範囲（エクステントなど）の全体を、1 回の`bytes()`で求めない。`copy_blocks()`で取り出すか、1 ブロックずつ`bytes()`で引く。`plan()`が範囲をチャンクの大きさで区切るので、`bytes()`は 1 つのチャンクに収まらない範囲に空を返すためである

## RecordedRangeMap

**説明**: 記録済み範囲を判定する。BD-R の SRM-POW でだけトラックごとの記録済み範囲を持ち、
それ以外の媒体は全域を記録済みとする。終端が分からない場合は「未知」として扱い記録済みとみなす
（分からないことを未記録と決めつけると、読める領域を読まないまま終わるため）。

**責務**: トラックごとの NWA / LRA から記録済み範囲を判定し、未記録領域への読み出しを発行させない。
SRM-POW の BD-R では、トラックをまとめたセッションの一覧も持つ（`VolumeProbe`が読むセッションを選ぶのに使う。F-02）。

```cpp
struct RecordedTrack {
    std::uint16_t      session = 0;
    Lba                start = 0;
    std::uint64_t      size = 0;
    std::optional<Lba> last_recorded;   // LRA_V が無効なら nullopt
    std::optional<Lba> recorded_end;    // LRA・NWA とも無効なら nullopt（トラック全域）
};

struct SessionExtent {
    std::uint16_t number = 0;
    Lba           start = 0;     // 最初のトラックの開始位置（UDF の基準 S）
    Lba           end = 0;       // 最後のトラックの開始位置 + 大きさ。N は end - 1
    bool          closed = false;  // 最後のセッション以外、または State of Last Session が Complete
};

class RecordedRangeMap {
public:
    explicit RecordedRangeMap(const MediaInfo& media) noexcept;

    Result<void>       refresh(DeviceSession& session);
    bool               is_recorded(Lba lba, std::uint64_t count) const noexcept;
    std::vector<Chunk> recorded_parts(const Chunk& chunk) const;
    std::optional<Lba> recorded_end() const noexcept;
    std::optional<Lba> last_recorded_address() const noexcept;
    std::span<const RecordedTrack> tracks() const noexcept { return tracks_; }
    std::span<const SessionExtent> sessions() const noexcept { return sessions_; }
    bool               has_session(std::uint16_t number) const noexcept;

private:
    Result<void> refresh_tracks(DeviceSession& session);

    MediaInfo                  media_;
    std::optional<Lba>         recorded_end_;
    std::optional<Lba>         last_recorded_;
    std::vector<RecordedTrack> tracks_;
    std::vector<SessionExtent> sessions_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `RecordedRangeMap()`（コンストラクタ） | `public explicit` | `media`: 媒体の識別結果（`may_have_unrecorded_area()`の判定と総ブロック数に使う） | - | - |
| `refresh` | `public` | `session`: デバイスセッション | なし（`void`）。`may_have_unrecorded_area()`が偽なら I/O を発行せず、終端を総ブロック数にする。真なら`refresh_tracks()`する | `refresh_tracks()`の失敗をそのまま返す |
| `is_recorded` | `public` | `lba`/`count`: 検査したい範囲 | 範囲のどのブロックも、どれかのトラックの記録済みの部分に入っていれば`true`。トラックを持たなければ終端と比べ、終端が未知なら`true` | 失敗しない |
| `recorded_parts` | `public` | `chunk`: 分ける対象 | `chunk`と各トラックの記録済みの部分との重なりを LBA 昇順に並べたもの。トラックを持たなければ終端までに切り詰めたもの（終端が未知なら`chunk`そのもの）。記録済みの部分が無ければ空 | 失敗しない |
| `recorded_end` | `public` | なし | 最後のトラックの記録済みの終わり（トラックを持たなければ総ブロック数）。未知なら`nullopt` | 失敗しない |
| `last_recorded_address` | `public` | なし | 最後のトラックの切り上げ前の LRA。未知なら`nullopt` | 失敗しない |
| `tracks` | `public` | なし | トラックごとの記録済み範囲（開始位置の昇順）。SRM-POW 以外では空 | 失敗しない |
| `sessions` | `public` | なし | セッションごとの開始位置・終わり・クローズしたか（セッション番号の昇順）。SRM-POW 以外では空 | 失敗しない |
| `has_session` | `public` | `number`: セッション番号 | `sessions()`にその番号があれば`true`。`sessions()`が空なら、セッション 1 だけを持つ媒体として`number == 1` | 失敗しない |
| `refresh_tracks` | `private` | `session`: デバイスセッション | なし（`void`）。READ DISC INFORMATION の最終トラック番号まで READ TRACK INFORMATION を発行し、トラックごとに記録済みの終わりを決める（LRA を ECC ブロック境界へ切り上げた位置、LRA が無効なら NWA、どちらも無効なら無し＝トラック全域）。最終トラック番号が 0 なら終端を未知のままにする。トラックをセッション番号ごとにまとめて`sessions_`を作る（最後のセッションは READ DISC INFORMATION の State of Last Session が Complete のときだけクローズしたとする） | READ DISC INFORMATION・READ TRACK INFORMATION の失敗をそのまま返す |
| `recorded_track_of` | `-`（匿名名前空間） | `track`: READ TRACK INFORMATION の応答 | トラックの記録済み範囲。LRA が有効なら LRA を ECC ブロックの境目へ切り上げた位置を終わりとし、LRA が無効で NWA が有効なら NWA を終わりとする。どちらも無効なら終わりを持たない | 失敗しない |
| `recorded_limit` | `-`（匿名名前空間） | `track`: トラックの記録済み範囲 | 記録済みの部分の終わり。終わりを持たなければトラックの終わり、持てばトラックの終わりとの小さい方 | 失敗しない |
| `sessions_of` | `-`（匿名名前空間） | `tracks`: 開始位置の昇順のトラック。`last_session_complete`: 最後のセッションが Complete か | トラックをセッション番号ごとにまとめた`SessionExtent`の列（番号の昇順）。最後のセッションのクローズは`last_session_complete`、それ以外はクローズしている | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `media_` | `private` | 媒体の識別結果 |
| `recorded_end_` | `private` | 最後のトラックの記録済みの終わり、または総ブロック数。未知なら`nullopt` |
| `last_recorded_` | `private` | 最後のトラックの切り上げ前の LRA。未知なら`nullopt` |
| `tracks_` | `private` | トラックごとの記録済み範囲。開始位置の昇順 |
| `sessions_` | `private` | セッションの一覧。セッション番号の昇順 |

**依存関係**: `MediaInfo` / `DeviceSession`（`refresh`の引数としてのみ）/ `Chunk`

**設計上の要点**:
- **記録済み範囲を切り取るのは BD-R の SRM-POW だけである**（`may_have_unrecorded_area()`、`functional-design-device.md`）。
  BD-R SRM+POW・BD-RE・BD-ROM は未記録を読んでもドライブがゼロを返すため、全域を記録済みとする
- トラックごとに持つのは、SRM-POW のディスクが複数のセッション（トラック）を持ち、各トラックの LRA の後ろ
  （次のトラックの開始位置まで）が未記録になるためである。最後のトラックの値だけでは、途中のトラックの未記録を読んでしまう
- どのトラックにも入らない領域は未記録とする。トラックの外はディスクに記録されていない
- 記録済みの部分の終わりはトラックの終わりを超えない
- 記録済み範囲の中でも Blank Check が返ることはある。その扱いは`MetadataPrefetcher`が持つ
- 最後のセッション以外はクローズしている（READ DISC INFORMATION の Number of Sessions は「クローズしたセッション数 + 最後の
  未完了または空のセッション」である）。そのため最後のセッションの状態だけを State of Last Session から得る

## ChunkSize

**説明**: 計画の単位C。メタデータをまとめて読む粒度を表す。`TransferUnit`（発行の
単位T）とは別の型にして取り違えを型で防ぐ。生成経路を限り、値が不変条件を
破った状態では作れないようにする (A-22)。

**責務**: 計画の単位 C を表し、`TransferUnit` との取り違えを型で防ぐ (A-11)。

```cpp
class ChunkSize {
public:
    // 64 KiB の整数倍へ切り下げる。全域関数であり失敗しない。
    // 0 になる指定は 64 KiB とする。C は「まとめて読む量」であり、
    // 小さすぎる指定を拒否しても呼び出し側にできることがない
    static ChunkSize from_bytes(std::size_t bytes) noexcept;

    std::size_t bytes() const noexcept { return bytes_; }

private:
    explicit ChunkSize(std::size_t bytes) noexcept : bytes_(bytes) {}

    std::size_t bytes_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `from_bytes` | `public static` | `bytes`: 希望するチャンクサイズ | 64 KiB の整数倍へ切り下げた`ChunkSize`。0になる場合は64 KiBとする | 全域関数であり失敗しない |
| `bytes` | `public` | なし | 保持しているバイト数 | 失敗しない |
| `ChunkSize()`（コンストラクタ） | `private explicit` | `bytes`: バイト数 | - | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `bytes_` | `private` | 64 KiB の整数倍に確定済みのバイト数 |

**依存関係**: なし

**設計上の要点**:
- 生成経路を`from_bytes()`という静的関数に限り、64 KiB の整数倍であることを
  型の生成時点で確定させる (A-22)。利用側に検査が要らない
- `from_bytes()`を失敗させないのは、C の指定が小さすぎるときに呼び出し側が
  取れる回復手段が無いためである

## TransferUnit

**説明**: 1コマンドで発行する単位T。ドライブが1回で転送できる量に律速される。
`ChunkSize`（計画の単位C）とは別の型にして取り違えを型で防ぐ。

**責務**: 発行の単位 T を表し、`ChunkSize` との取り違えを型で防ぐ (A-11)。

```cpp
class TransferUnit {
public:
    // T = min(C, max_transfer_blocks × 2048) を 64 KiB の整数倍へ切り下げる。
    // 0 になるドライブは ECC ブロック 1 つを 1 コマンドで読めないため、
    // kUnsupportedDevice を返す (ECC ブロック単位の読み直しが成立しない)
    static Result<TransferUnit> create(ChunkSize chunk, std::uint32_t max_transfer_blocks);

    std::size_t   bytes()  const noexcept { return bytes_; }
    std::uint16_t blocks() const noexcept;   // READ(10) の転送長に入る値

private:
    explicit TransferUnit(std::size_t bytes) noexcept : bytes_(bytes) {}

    std::size_t bytes_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `create` | `public static` | `chunk`: 計画の単位C。`max_transfer_blocks`: バックエンドが1コマンドで転送できる論理ブロック数 | T = min(C, max_transfer_blocks×2048) を64 KiBの整数倍へ切り下げた`TransferUnit` | 切り下げた結果が0になるドライブでは`kUnsupportedDevice`を返す（ECCブロック1つを1コマンドで読めず、F-19の読み出し計画が成立しないため） |
| `bytes` | `public` | なし | 保持しているバイト数 | 失敗しない |
| `blocks` | `public` | なし | `READ(10)`の転送長に入る論理ブロック数（`bytes_ / kLogicalBlockSize`） | 失敗しない |
| `TransferUnit()`（コンストラクタ） | `private explicit` | `bytes`: バイト数 | - | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `bytes_` | `private` | 64 KiB の整数倍かつ1コマンドで転送可能なバイト数 |

**依存関係**: `ChunkSize`（`create`の引数）

**設計上の要点**:
- 生成経路を`create()`という静的関数に限り、64 KiB 以上であることを型の生成時点で
  確定させる (A-22)。利用側に検査が要らない
- `ChunkSize::from_bytes()`とは異なり、`create()`だけが失敗しうる

## RetryingBlockReader

**説明**: 読み出しの失敗回復をここ1箇所に置く。`DeviceSession::read10()`に組み込むと
`READ DISC INFORMATION`など読み出し以外のコマンドにも同じ再試行が乗るため、block
レイヤーに独立したクラスとして置く。`MetadataPrefetcher`と`BlockCache`はそれぞれ
別のインスタンスを持つ。UNIT ATTENTIONによる再実行は`DeviceSession`が処理済みで
あり、本クラスが数える`Statistics::retries`はF-13の再試行だけを表す。

**責務**: 失敗の再試行・読み出し結果の 3 値判定を 1 箇所に集める (F-13)。

```cpp
class RetryingBlockReader {
public:
    struct Config {
        std::uint32_t             retry_limit = 3;      // 再試行の上限（初回発行を含まない）
        std::chrono::milliseconds initial_backoff{100};
        std::chrono::milliseconds max_backoff{2000};
    };
    // 待ちの実装。テストは何もしない関数を渡し、実時間を消費しない。
    // 仮想関数とインターフェース型を増やさずに差し替えるため関数ポインタにする
    using Sleeper = void (*)(std::chrono::milliseconds);
    static void sleep_for(std::chrono::milliseconds duration);   // 既定の Sleeper

    RetryingBlockReader(Statistics& statistics, Logger& logger, Config config, Sleeper sleeper);

    Result<BlockReadOutcome> read(DeviceSession& session, Lba lba, std::uint16_t block_count,
                                  std::span<std::byte> out);

private:
    void log_failure(Lba lba, const Error& error) const;

    Statistics&         statistics_;
    Logger&             logger_;
    Config              config_;
    Sleeper             sleeper_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `sleep_for` | `public static` | `duration`: 待つ時間 | なし（`void`）。既定の`Sleeper`。実際に`duration`だけ待つ | 失敗しない |
| `RetryingBlockReader()`（コンストラクタ） | `public` | `statistics`: KPI実測用カウンタ。`logger`: 失敗時のログ出力先。`config`: 再試行回数・バックオフの構成。`sleeper`: 待ちの実装（テストでは何もしない関数を渡す） | - | - |
| `read` | `public` | `session`: デバイスセッション。`lba`: 開始物理LBA。`block_count`: 読み出す論理ブロック数（複数のECCブロックにまたがってよい）。`out`: 転送先 | 成功なら転送量を持つ`BlockReadOutcome`、未記録なら`unrecorded()`。要求範囲を1コマンドとして再試行つきで読む | 最後の試行の`Error`を返す。未記録領域（Blank Check）は再試行しない（同じ要求を投げ直しても結果が変わらないため） |
| `log_failure` | `private` | `lba`: 失敗したLBA。`error`: 発生した`Error` | なし（`void`）。LBAとセンス（SK/ASC/ASCQ）をERRORログへ残す | 失敗しない |
| `hex_byte` | `-`（匿名名前空間） | `value`: 1 バイト | `0x`と大文字 16 進 2 桁の文字列 | 失敗しない |
| `next_backoff` | `-`（匿名名前空間） | `current`: 今の待ち時間。`limit`: 上限 | `current`が上限の半分未満なら 2 倍、そうでなければ上限 | 失敗しない |
| `terminal_outcome` | `-`（匿名名前空間） | `error`: 読み出しの失敗 | 再試行しない失敗（Blank Check）なら、それに当たる結果（`unrecorded()`） | 再試行する失敗なら`std::nullopt` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `statistics_` | `private` | `Statistics::retries`（F-13の再試行のみ）を加算するカウンタ |
| `logger_` | `private` | 失敗のたびにLBAとセンスを記録するログ出力先 |
| `config_` | `private` | 再試行回数の上限とバックオフの構成 |
| `sleeper_` | `private` | 再試行前に待つ実装。単体テストでは実時間を消費しない関数に差し替える |

**依存関係**: `Statistics` / `Logger` / `DeviceSession`（引数としてのみ）

**設計上の要点**:
- **`DeviceSession::read10()` に組み込まない**。組み込むと READ DISC INFORMATION など
  読み出し以外のコマンドにも同じ再試行が乗る。再試行の要否はコマンドごとに異なる
- Blank Check は `unrecorded()` として返し、再試行しない。同じ要求を投げ直して結果が変わるものではない。
  再試行しない失敗の判定は匿名名前空間の `terminal_outcome` 1 か所に置く
- 失敗のたびに LBA とセンス（SK / ASC / ASCQ）を ERROR ログへ残す。センスの各値は匿名名前空間の
  `hex_byte` で `0x` 付きの 16 進 2 桁にする。MMC の資料が 16 進で書かれているため、ログから資料を
  引くときに変換を挟まずに済む
- **再試行の待ちは指数バックオフとする** (F-13)。匿名名前空間の `next_backoff` が待ち時間を倍にし、
  `Config::max_backoff` で頭打ちにする。倍にする前に上限の半分と比べ、倍にした値が上限を越えないようにする。
  既定の構成では、失敗のたびに 100・200・400 ms 待ち、3 回目の再試行も失敗すればエラーを返す
- **UNIT ATTENTION による再実行は数えない**。それは `DeviceSession` が処理済みであり、
  `Statistics::unit_attention_retries` が別に数える。本クラスが加算する
  `Statistics::retries` は F-13 の再試行だけを表す
- `MetadataPrefetcher` と `BlockCache` はそれぞれ別のインスタンスを持つ
- **Sparing Table による読み替えを行わない** (A-24)。BD の Defect Management はドライブが行い、ホストに見える
  論理空間に欠陥は無い

## BlockReadOutcome

**説明**: 読み出しの 3 値のうち、成功側の 2 値。失敗は `Result` のエラー側で表す。
生成を `recorded()` / `unrecorded()` の 2 つに限ることで、転送バイト数を持つ
未記録という組み合わせの値を作れないようにする (A-22)。

**責務**: 読み出し1回の結果（記録済み・転送量）または（未記録）を、不正な組み合わせを
作れない形で表す。

```cpp
class BlockReadOutcome {
public:
    static BlockReadOutcome recorded(std::size_t transferred) noexcept {
        return BlockReadOutcome{false, transferred};
    }

    static BlockReadOutcome unrecorded() noexcept { return BlockReadOutcome{true, 0}; }

    bool        is_unrecorded() const noexcept { return unrecorded_; }
    std::size_t transferred()   const noexcept { return transferred_; }   // 未記録なら 0

private:
    BlockReadOutcome(bool unrecorded, std::size_t transferred) noexcept
        : unrecorded_(unrecorded), transferred_(transferred) {}

    bool        unrecorded_;
    std::size_t transferred_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `recorded` | `public static` | `transferred`: 転送できたバイト数 | 記録済みを表す`BlockReadOutcome` | 失敗しない |
| `unrecorded` | `public static` | なし | 未記録を表す`BlockReadOutcome`（転送量は常に0） | 失敗しない |
| `is_unrecorded` | `public` | なし | 未記録かどうか | 失敗しない |
| `transferred` | `public` | なし | 転送できたバイト数。未記録なら0 | 失敗しない |
| `BlockReadOutcome()`（コンストラクタ） | `private` | `unrecorded`: 未記録かどうか。`transferred`: 転送量 | - | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `unrecorded_` | `private` | 未記録（Blank Check）かどうか |
| `transferred_` | `private` | 転送できたバイト数。未記録なら常に0 |

**依存関係**: なし

**設計上の要点**:
- 生成を `recorded()` / `unrecorded()` の 2 つに限る。転送バイト数を持つ未記録という値が
  作れないため、呼び出し側は組み合わせの妥当性を確かめずに使える (A-22)

