# 機能設計書: デバイスレイヤー

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
デバイスレイヤーのクラス図とクラス詳細（責務・インターフェース・依存関係・設計上の要点）を定める。

親文書との境界は次のとおり:

- **本書に書く**: デバイスレイヤーに属する各クラスの設計
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。横断的な話題
  （データモデル定義・アルゴリズム設計・エラーハンドリング）は
  `functional-design-data-model.md`・`functional-design-algorithms.md`・
  `functional-design-error-handling.md`にある

---

## クラス図

```mermaid
classDiagram
    class DeviceIoLock {
        -OpticalDevice& device_
        -Statistics& statistics_
        -Logger& logger_
        -Config config_
        -mutex device_mutex_
        -mutex stats_mutex_
        -LockWaitStats wait_stats_
        -MediumWatch medium_
        -RecoveredBlocks recovered_
        -CachedWrites cached_writes_
        +begin_session(purpose: string_view) DeviceSession
        +wait_statistics() LockWaitStats
        +medium() MediumWatch&
        -record_wait(waited_us: uint64, purpose: string_view) void
    }

    class DeviceSession {
        -OpticalDevice& device_
        -Statistics& statistics_
        -unique_lock~mutex~ held_
        -MediumWatch& medium_
        -UnitAttentionBudget ua_budget_
        -milliseconds timeout_
        -milliseconds start_stop_unit_timeout_
        -RecoveredBlocks& recovered_
        -CachedWrites& cached_writes_
        +recovered() RecoveredBlocks&
        +test_unit_ready() Result~void~
        +start_unit(load_medium: bool) Result~void~
        +eject_medium() Result~void~
        +can_load_medium() Result~bool~
        +can_stream_write() Result~bool~
        +can_vnr_write() Result~bool~
        +prevent_medium_removal() Result~void~
        +allow_medium_removal() Result~void~
        +read_capacity() Result~Capacity~
        +get_configuration() Result~Configuration~
        +read_disc_information() Result~DiscInformation~
        +read_track_information(track: uint16) Result~TrackInformation~
        +get_feature_current(feature: uint16) Result~bool~
        +read10(lba: Lba, count: uint16, out: span~byte~) Result~size_t~
        +read10_from_medium(lba: Lba, count: uint16, out: span~byte~) Result~size_t~
        +write12(lba: Lba, data: span~const byte~) Result~void~
        +write12_streaming(lba: Lba, data: span~const byte~) Result~void~
        +write12_vnr(lba: Lba, data: span~const byte~) Result~void~
        +synchronize_cache() Result~void~
        +reserve_track(lba: Lba) Result~void~
        +format_unit() Result~void~
        +request_sense() Result~DriveSense~
        +read_format_capacities() Result~FormatCapacity~
        +max_transfer_blocks() uint32
        -read_blocks(lba: Lba, count: uint16, out: span~byte~, force_unit_access: bool) Result~size_t~
        -write_blocks(lba: Lba, data: span~const byte~, style: WriteStyle) Result~void~
        -issue(cdb: span~const byte~, data: DataBuffer&, lba: optional~Lba~) Result~CommandOutcome~
        -issue(cdb, data, lba, timeout: milliseconds) Result~CommandOutcome~
        -issue_within_budget(cdb, data, lba, timeout: milliseconds) Result~CommandOutcome~
        -failure_from(sense: SenseData, lba: optional~Lba~) Error
        -prepare_retry(cdb: span~const byte~, sense: SenseData, lba: optional~Lba~) Result~void~
        -reestablish_after_reset(cdb: span~const byte~, sense: SenseData) Result~void~
    }

    class OpticalDevice {
        <<interface>>
        +execute(cdb: span~const byte~, data: DataBuffer&, timeout) Result~CommandOutcome~
        +capabilities() DeviceCapabilities
    }

    class ScsiOpticalDevice {
        -SystemCalls& calls_
        -int fd_
        -DeviceCapabilities capabilities_
        +open(path: string, exclusive: bool) Result~void~
        +execute(cdb, data, timeout) Result~CommandOutcome~
        +capabilities() DeviceCapabilities
        -query_max_transfer_blocks() Result~uint32~
        -close_if_open() void
    }

    class DeviceOpener {
        <<interface>>
        +open(target: string, exclusive: bool) Result~unique_ptr~OpticalDevice~~
    }

    class ScsiDeviceOpener {
        -SystemCalls& calls_
        +open(target: string, exclusive: bool) Result~unique_ptr~OpticalDevice~~
    }

    class ImageDeviceOpener {
        -Faults faults_
        +open(target: string, exclusive: bool) Result~unique_ptr~OpticalDevice~~
    }

    class ImageBuffer {
        -unique_ptr~byte, ImageUnmapper~ data_
        +size() size_t
        +bytes() span~byte~
    }

    class ImageOpticalDevice {
        -ImageBuffer image_
        -Config config_
        -uint64 accepted_writes_
        -vector~InjectionState~ rules_
        -optional~LostWrite~ lost_write_
        -DriveWriteBuffer write_buffer_
        -unique_ptr~RecordSink~ record_sink_
        -DriveFormatter formatter_
        -vector~Lba~ streamed_writes_
        -vector~Lba~ vnr_writes_
        -UnsyncedLoss unsynced_loss_
        -map~Lba, vector~byte~~ unsynced_
        +execute(cdb, data, timeout) Result~CommandOutcome~
        +capabilities() DeviceCapabilities
        +add_injection_rule(rule: InjectionRule) void
        +set_unsynced_loss(loss: UnsyncedLoss) void
        +inject_read_error(lba: Lba, sense: SenseData) void
        +attach_record_sink(sink: unique_ptr~RecordSink~) void
        +streamed_writes() span~const Lba~
        +vnr_writes() span~const Lba~
        -take_matching_injection(opcode: uint8, command_lba: optional~Lba~) optional~InjectionRule~
        -take_lost_write_report(opcode: uint8) optional~SenseData~
        -dispatch(opcode: uint8, cdb, data) CommandOutcome
        -execute_read_capacity(data) CommandOutcome
        -execute_read10(cdb, data) CommandOutcome
        -execute_get_configuration(cdb, data) CommandOutcome
        -execute_read_disc_information(cdb, data) CommandOutcome
        -execute_read_track_information(cdb, data) CommandOutcome
        -execute_start_stop_unit(cdb) CommandOutcome
        -execute_prevent_allow(cdb) CommandOutcome
        -execute_write12(cdb, data) CommandOutcome
        -execute_synchronize_cache(cdb) CommandOutcome
        -appendable_track(lba: Lba, count: uint32) optional~size_t~
        -stop_after_accepted_write() void
        -keep_unsynced(lba: Lba, block_count: uint32) void
        -lose_unsynced() void
        -record_write(copies: optional~vector~CopyPlacement~~, lba: Lba, data: span~const byte~) bool
        -accept_bd_r_write(lba: Lba, count: uint32, copies: optional~vector~CopyPlacement~~) bool
        -copy_positions(lba: Lba, count: uint32) optional~vector~CopyPlacement~~
        -place_copies(tracks: span~const TrackProfile~, from: size_t, lba: Lba, count: uint32)$ optional~vector~CopyPlacement~~
        -overwrite(copies: span~const CopyPlacement~, lba: Lba, data: span~const byte~) bool
        -record_copy(placement: CopyPlacement) bool
        -record(extent: BufferedExtent, waiting: span~const BufferedExtent~) bool
        -advance_next_writable(track: TrackProfile, next: Lba) void
        -is_sequential() bool
        -media_to_record(waiting: span~const BufferedExtent~) MediaProfile
        -rewind_next_writable(media: MediaProfile, lba: Lba) void
        -execute_reserve_track(cdb) CommandOutcome
        -record_media_state() bool
        -execute_format_unit(cdb, data) CommandOutcome
        -execute_request_sense(cdb, data) CommandOutcome
        -execute_read_format_capacities(cdb, data) CommandOutcome
        -complete_format() bool
        -needs_format() bool
        -capacity_descriptor_type() byte
        -has_closed_session() bool
        -is_bd_write_current() bool
        -accepts_streaming() bool
        -refuses_vnr(cdb) bool
        -refuses_streaming(cdb) bool
        -is_unrecorded(lba: Lba) bool
        -is_unrecorded_in_track(track: TrackProfile, lba: Lba) bool
        -touches_unrecorded(lba: Lba, count: uint32) bool
        -clear_unrecorded(lba: Lba, buffer: span~byte~) void
        -total_blocks() uint64
        -track_profile(track: uint32) TrackProfile
    }

    class DriveWriteBuffer {
        -Lba start_
        -vector~byte~ pending_
        +accept(lba: Lba, data: span~const byte~) vector~BufferedExtent~
        +drain() optional~BufferedExtent~
        +pending_start() optional~Lba~
        -pending_end() Lba
        -take_all() BufferedExtent
        -take_complete_ecc_blocks() optional~BufferedExtent~
    }

    class RecordSink {
        <<interface>>
        +recorded(start: Lba, data: span~const byte~, media: MediaProfile) Result~void~
    }

    class ImageFileWriter {
        -path image_
        +recorded(start: Lba, data: span~const byte~, media: MediaProfile) Result~void~
        -write_extent(start: Lba, data: span~const byte~) Result~void~
        -write_state(media: MediaProfile) Result~void~
    }

    note for ImageFileWriter "状態のファイルの書式は\nvirtual_disc/media_state_file.hppの非メンバ関数"

    class MediaProfile {
        +uint16 current_profile
        +uint8 disc_status
        +Lba next_writable_address
        +bool next_writable_valid
        +Lba last_recorded_address
        +bool last_recorded_valid
        +optional~Lba~ unrecorded_start
        +UnrecordedRead unrecorded_read
        +bool unrecorded_from_tracks
        +uint8 last_session_state
        +optional~uint64~ capacity_blocks
        +optional~bool~ removable_medium_load
        +optional~bool~ bd_write_feature
        +bool bd_write_svnr
        +optional~RealTimeStreaming~ real_time_streaming
    }

    class DriveFormatter {
        -uint32 polls_
        -uint32 remaining_
        -bool running_
        -optional~SenseData~ failure_
        +start(polls: uint32, failure: optional~SenseData~) void
        +in_progress() bool
        +poll() FormatPoll
    }

    class ReadyWaiter {
        -WaitClock& clock_
        -Logger& logger_
        -Config config_
        +wait(session: DeviceSession&) Result~void~
        -timed_out(started: time_point) bool
        -timeout_error(last: SenseData) Error
    }

    class WaitClock {
        <<interface>>
        +now() time_point
        +sleep_for(duration: milliseconds) void
    }

    class SteadyWaitClock {
        +now() time_point
        +sleep_for(duration: milliseconds) void
    }

    class MediumWatch {
        -atomic~bool~ removal_prevented_
        -atomic~bool~ watching_
        -atomic~bool~ changed_
        -mutex mutex_
        -condition_variable_any changed_signal_
        +set_removal_prevented(prevented: bool) void
        +is_removal_prevented() bool
        +start_watching() void
        +is_watching() bool
        +report_change() void
        +has_changed() bool
        +wait_for_change(token: stop_token) bool
    }

    class SenseData {
        +uint8 sense_key
        +uint8 asc
        +uint8 ascq
        +bool is_deferred
    }

    note for SenseData "is_unit_attention() 等の判定は\nSenseDataのメンバではなく\ndevice/sense_data.hppの非メンバ関数"

    DeviceIoLock ..> DeviceSession
    DeviceSession --> OpticalDevice
    DeviceSession ..> SenseData
    ScsiOpticalDevice ..|> OpticalDevice
    ScsiOpticalDevice --> SystemCalls
    ImageOpticalDevice ..|> OpticalDevice
    ImageOpticalDevice o-- MediaProfile
    ImageOpticalDevice *-- DriveWriteBuffer
    ImageOpticalDevice *-- DriveFormatter
    ImageOpticalDevice *-- ImageBuffer
    ImageOpticalDevice *-- RecordSink
    ImageFileWriter ..|> RecordSink
    ScsiDeviceOpener ..|> DeviceOpener
    ScsiDeviceOpener --> SystemCalls
    ScsiDeviceOpener ..> ScsiOpticalDevice
    ImageDeviceOpener ..|> DeviceOpener
    ImageDeviceOpener ..> ImageOpticalDevice
    ReadyWaiter ..> DeviceSession
    ReadyWaiter --> WaitClock
    SteadyWaitClock ..|> WaitClock
    DeviceIoLock *-- MediumWatch
    DeviceIoLock *-- RecoveredBlocks
    DeviceIoLock *-- CachedWrites
    DeviceSession --> RecoveredBlocks
    DeviceSession --> CachedWrites
    DeviceSession --> MediumWatch
```

> `DeviceSession` は `DeviceIoLock::begin_session()` からのみ生成でき、
> コピー・ムーブを禁止する。**「ロックを保持していない `DeviceSession` は
> 存在しえない」ことを型で保証する** (F-20)。

## OpticalDevice

**説明**: 光学ドライブは1本のコマンドキューしか持たない。並行してCDBを投げても
速くならず、シーク競合で遅くなる。`OpticalDevice`はCDBを運ぶだけの薄い抽象に保ち、
型付きのMMCコマンドは`DeviceSession`側に置く（バックエンドを増やしてもコマンドの
組み立ては1箇所のままになる）。実装は`ScsiOpticalDevice`（Linux SG_IOによる実ドライブ）
と`ImageOpticalDevice`（仮想ディスクイメージ）の2つ。

**責務**: 「CDB を渡してデータとセンスを受け取る」だけの薄い抽象を提供する (F-06)。

```cpp
// F-06: 抽象は「CDB の実行」の 1 点のみ。P1 の WRITE(12) 等は
// DeviceSession 側にメソッドを足すだけでよく、この抽象は変更されない
class OpticalDevice {
public:
    virtual ~OpticalDevice() = default;

    virtual Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                           std::chrono::milliseconds timeout) = 0;

    virtual DeviceCapabilities capabilities() const = 0;
};

// SCSI コマンドのデータバッファ。方向と領域を運ぶだけの値型。
// 方向はホスト視点ではなく **デバイス視点** で表す
struct DataBuffer {
    enum class Direction : std::uint8_t {
        kNone,        // データ転送なし
        kFromDevice,  // デバイス → ホスト (READ 系)
        kToDevice     // ホスト → デバイス (WRITE 系)
    };
    Direction            direction = Direction::kNone;
    std::span<std::byte> buffer;
};

struct CommandOutcome {
    std::uint8_t             status = 0;        // SCSI status
    std::optional<SenseData> sense;             // CHECK CONDITION 時のみ
    std::size_t              transferred = 0;
};

// バックエンドが課す制約。CDB では表現されない、実行環境側の上限を運ぶ (A-11)
struct DeviceCapabilities {
    // 1 コマンドで転送できる論理ブロック数の上限。
    // ScsiOpticalDevice:  ioctl(BLKSECTGET) の値 (512 バイト単位) を 2048 単位へ換算する。
    //                     この ioctl が有効なのはブロックデバイスノードだけである (A-12)。
    //                     sg 文字デバイスでは ENOTTY を返さず「成功して 0 を書く」ため、
    //                     戻り値だけを見ると誤った上限を掴む (差異記録 HW-2)。
    //                     0 は上限として無意味なので、取得値が 0 ならエラーとして扱う
    // ImageOpticalDevice: 注入された固定値。テストが小さな上限を再現できるようにする
    std::uint32_t max_transfer_blocks = 0;
};

// READ CAPACITY(10) の応答 (MMC)
struct Capacity {
    std::uint64_t last_lba = 0;      // 最終 LBA (総ブロック数 - 1)
    std::uint32_t block_length = 0;  // Logical Block Size。BD では 2048
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~OpticalDevice()`（デストラクタ） | `public virtual` | なし | なし | - |
| `execute` | `public pure virtual` | `cdb`: 発行するCDB。`data`: 転送方向とバッファ。`timeout`: 上限時間 | コマンド1回の実行結果（`CommandOutcome`）。**CHECK CONDITIONは「実行できた」に含め、`status`と`sense`で表す**（コマンドが実行できたことと成功したことは別であり、前者は`Result`の成否、後者は`status`で表す） | コマンドを発行できなかった場合に限り`Error` |
| `capabilities` | `public pure virtual` | なし | バックエンドが課す転送上限（`DeviceCapabilities`） | 実装依存 |
| `scsi_be16`（非メンバ関数） | `public` | `data`: CDB または応答のバイト列。`offset`: 読み始める位置 | `offset`から 2 バイトをビッグエンディアンとして組み立てた値（SCSI の CDB と応答は多バイト整数をビッグエンディアンで持つ） | 失敗しない（範囲は呼び出し側が確かめる） |
| `scsi_be32`（非メンバ関数） | `public` | `data`/`offset`: 同上 | `offset`から 4 バイトをビッグエンディアンとして組み立てた値 | 同上 |
| `scsi_put_be16`（非メンバ関数） | `public` | `out`: 書き込み先。`offset`: 書き始める位置。`value`: 書く値 | なし（`void`）。`value`をビッグエンディアンで 2 バイト書く | 失敗しない（範囲は呼び出し側が確かめる） |
| `scsi_put_be32`（非メンバ関数） | `public` | 同上 | なし（`void`）。`value`をビッグエンディアンで 4 バイト書く | 同上 |

**依存関係**: なし

## DeviceIoLock

**説明**: デバイス I/O ロックそのもの。「デバイスを触る権利」を`DeviceSession`という
RAII型で表し、生存期間中だけロックを保持する。所有者は1つ (F-20)。

**責務**: コマンド列を不可分に実行するためのスコープ（`DeviceSession`）を発行し、
ロック取得待ちの統計を集計する (F-20)。

```cpp
class DeviceIoLock {
public:
    struct Config {
        std::uint32_t             unit_attention_retry_limit = 8;
        std::chrono::milliseconds timeout{120000};
        std::chrono::milliseconds start_stop_unit_timeout{120000};
    };

    DeviceIoLock(OpticalDevice& device, Statistics& statistics, Logger& logger);
    DeviceIoLock(OpticalDevice& device, Statistics& statistics, Logger& logger, Config config);

    // コマンド列を不可分に実行するためのスコープ。ロックはこのオブジェクトの生存期間
    [[nodiscard]] DeviceSession begin_session(std::string_view purpose);

    [[nodiscard]] LockWaitStats wait_statistics() const;

    [[nodiscard]] MediumWatch& medium() noexcept;

private:
    void record_wait(std::uint64_t waited_us, std::string_view purpose);

    OpticalDevice&      device_;
    Statistics&         statistics_;
    Logger&             logger_;
    Config              config_;
    std::mutex          device_mutex_;
    mutable std::mutex  stats_mutex_;
    LockWaitStats       wait_stats_;
    MediumWatch         medium_;
    RecoveredBlocks     recovered_;
    CachedWrites        cached_writes_;
};

struct LockWaitStats {
    std::uint64_t acquisitions = 0;
    std::uint64_t total_wait_us = 0;
    std::uint64_t max_wait_us = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `DeviceIoLock()`（コンストラクタ、2引数） | `public` | `device`: 制御対象。`statistics`: KPI実測用カウンタ。`logger`: 待ち時間トレースの出力先 | `Config{}`（既定値）で構築する | - |
| `DeviceIoLock()`（コンストラクタ、3引数） | `public` | 上記に加え`config`: 再試行上限・タイムアウト（`START STOP UNIT` だけに使う長いタイムアウトを含む）の構成 | - | - |
| `begin_session` | `public` | `purpose`: 待ち時間統計とデバッグログのラベル | コマンド列を不可分に実行するためのスコープ（`DeviceSession`）。ロックはこのオブジェクトの生存期間 | - |
| `wait_statistics` | `public` | なし | ロック取得待ちの集計（`LockWaitStats`）。セッション保持中でも呼べる。「直列化が効いているか」ではなく「直列化が詰まっていないか」を見るための値である | 失敗しない |
| `medium` | `public` | なし | 持っている`MediumWatch`。セッションを開かずに、イジェクト抑止の状態とメディア交換の検出を読む・待つために渡す | 失敗しない |
| `record_wait` | `private` | `waited_us`: 今回の待ち時間。`purpose`: `begin_session`から渡されたラベル | なし（`void`）。`wait_stats_`を更新し、`kTrace`が有効なら整形前にレベルを見てからログへ残す (F-12) | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `device_` | `private` | 制御対象の`OpticalDevice` |
| `statistics_` | `private` | `DeviceSession`へそのまま渡すKPI実測用カウンタ |
| `logger_` | `private` | 待ち時間トレース（`kTrace`）の出力先 |
| `config_` | `private` | 再試行上限・タイムアウトの構成 |
| `device_mutex_` | `private` | デバイスを触る権利そのものを表すロック。`begin_session()`が取得し`DeviceSession`へ移す |
| `stats_mutex_` | `private` | `wait_stats_`を守るロック。`device_mutex_`とは別に持ち、セッション保持中でも`wait_statistics()`を呼べるようにする |
| `wait_stats_` | `private` | ロック取得待ちの集計（回数・合計・最大） |
| `medium_` | `private` | イジェクト抑止の状態とメディア交換の検出（「MediumWatch」）。`begin_session()`が`DeviceSession`へ渡す |
| `recovered_` | `private` | 復旧した中身の表（「RecoveredBlocks」）。同上。デバイス I/O ロックの中だけで触る |
| `cached_writes_` | `private` | 記録されたことを確かめていない書き込みの状態（「CachedWrites」）。同上。デバイス I/O ロックの中だけで触る |

**依存関係**: `OpticalDevice` / `Statistics` / `Logger` / `DeviceSession`（`begin_session`の戻り値） / `MediumWatch` / `RecoveredBlocks` / `CachedWrites`

**設計上の要点**:
- `purpose` は待ち時間統計とデバッグログのラベルに使う(どのコマンド列が長く占有したかを
  特定できるようにする)
- `stats_mutex_`を`device_mutex_`と分けるのは、`DeviceSession`を保持したまま別スレッドが
  `wait_statistics()`を呼べるようにするためである
- `Config::timeout`（既定 120 秒）は、ディスクを入れてから最初の記録の OPC を待てる長さにする。
  OPC は 30 秒を超えることがあり、OPC の間は、ドライブにまだ書いていないデータがあればどのコマンドも待たされうる。
  どのコマンドが待つかはホストから決められないので、すべてのコマンドに同じ値を使う
- `Config::start_stop_unit_timeout`（既定 120 秒）は `DeviceSession::start_unit()` だけが使う。
  `start_unit()` は Immed=0 で出すため、スピンアップやトレイを閉じる動作が終わるまで戻らない。
  ドライブによっては 60 秒程度かかる（PRD F-17）

## DeviceSession

**説明**: デバイスを触る権利を表すRAII型。`DeviceIoLock::begin_session()`からのみ
生成でき（`friend class DeviceIoLock`）、コピー・ムーブを禁止する。**「ロックを
保持していない`DeviceSession`は存在しえない」ことを型で保証する** (F-20)。
型付きのMMCコマンドはすべて本クラスのメソッドとして持つ。

**責務**: **デバイス I/O ロックを保持した状態でのみ生成できる RAII オブジェクト**として、
MMC コマンドの型付き API を提供する (F-20)。

```cpp
// WRITE(12) の CDB のバイト 10 に立てる指定。Streaming と VNR (Verify Not Required) は同時に立てない
enum class WriteStyle { kNormal, kStreaming, kVnr };

class DeviceSession {
public:
    ~DeviceSession() = default;   // 保持していたロックを解放する

    [[nodiscard]] RecoveredBlocks& recovered() noexcept;

    Result<void>              test_unit_ready();
    Result<void>              start_unit(bool load_medium);   // START STOP UNIT (Start=1, Immed=0)
    Result<void>              eject_medium();                 // START STOP UNIT (LoEj=1, Start=0, Immed=0)
    Result<bool>              can_load_medium();
    Result<bool>              can_stream_write();   // Real Time Streaming Feature が Current で SW が 1 か
    Result<bool>              can_vnr_write();      // BD Write Feature が Current で SVNR が 1 か
    Result<void>              prevent_medium_removal();   // PREVENT ALLOW MEDIUM REMOVAL (Prevent=01b)
    Result<void>              allow_medium_removal();     // 同 (Prevent=00b)
    Result<Capacity>          read_capacity();
    Result<Configuration>     get_configuration();
    Result<DiscInformation>   read_disc_information();
    Result<TrackInformation>  read_track_information(std::uint16_t track);
    Result<bool>              get_feature_current(std::uint16_t feature);
    Result<std::size_t>       read10(Lba lba, std::uint16_t block_count, std::span<std::byte> out);
    Result<std::size_t>       read10_from_medium(Lba lba, std::uint16_t block_count,
                                                 std::span<std::byte> out);   // FUA=1。媒体から読む
    Result<void>              write12(Lba lba, std::span<const std::byte> data);
    Result<void>              write12_streaming(Lba lba, std::span<const std::byte> data);   // Streaming=1
    Result<void>              write12_vnr(Lba lba, std::span<const std::byte> data);         // VNR=1（BD-R で書き込み後ベリファイを省く）
    Result<void>              synchronize_cache();   // Immed=0。記録が終わってから返る
    Result<void>              reserve_track(Lba lba);   // RESERVE TRACK（ARSV=1）。Reservation LBA でトラックを分ける
    Result<void>              format_unit();         // FORMAT UNIT（Format Type 00h、Sub-type 00b、Immed=1）
    Result<DriveSense>        request_sense();
    Result<FormatCapacity>    read_format_capacities();
    std::uint32_t             max_transfer_blocks() const;   // A-11: 1 コマンドの上限

private:
    friend class DeviceIoLock;

    DeviceSession(OpticalDevice& device, Statistics& statistics, std::unique_lock<std::mutex> held,
                 MediumWatch& medium, std::uint32_t unit_attention_retry_limit,
                 std::chrono::milliseconds timeout, std::chrono::milliseconds start_stop_unit_timeout,
                 RecoveredBlocks& recovered, CachedWrites& cached_writes);

    [[nodiscard]] Result<void> check_read(Lba lba, std::uint16_t block_count,
                                          std::size_t out_bytes) const;
    Result<std::size_t> read_blocks(Lba lba, std::uint16_t block_count, std::span<std::byte> out,
                                    bool force_unit_access);
    Result<void> write_blocks(Lba lba, std::span<const std::byte> data, WriteStyle style);
    Result<CommandOutcome> issue(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::optional<Lba> lba);
    Result<CommandOutcome> issue(std::span<const std::byte> cdb, DataBuffer& data,
                                 std::optional<Lba> lba, std::chrono::milliseconds timeout);
    Result<CommandOutcome> issue_within_budget(std::span<const std::byte> cdb, DataBuffer& data,
                                               std::optional<Lba> lba,
                                               std::chrono::milliseconds timeout);

    [[nodiscard]] Error failure_from(const SenseData& sense, std::optional<Lba> lba);
    [[nodiscard]] Result<void> prepare_retry(std::span<const std::byte> cdb, const SenseData& sense,
                                             std::optional<Lba> lba);
    [[nodiscard]] Result<void> reestablish_after_reset(std::span<const std::byte> cdb,
                                                       const SenseData& sense);

    OpticalDevice&                device_;
    Statistics&                   statistics_;
    std::unique_lock<std::mutex>  held_;
    MediumWatch&                  medium_;
    UnitAttentionBudget           ua_budget_;   // F-10: 無限ループ防止
    std::chrono::milliseconds     timeout_;
    std::chrono::milliseconds     start_stop_unit_timeout_;
    RecoveredBlocks&              recovered_;
    CachedWrites&                 cached_writes_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~DeviceSession()`（デストラクタ） | `public` | なし | なし。保持していたロックを解放する | - |
| `recovered` | `public` | なし | `DeviceIoLock`が持つ復旧した中身の表 | 失敗しない |
| `test_unit_ready` | `public` | なし | なし（`Result<void>`） | コマンド失敗を`Error`として返す |
| `start_unit` | `public` | `load_medium`: トレイを閉じるか（LoEj） | なし（`Result<void>`）。`START STOP UNIT` を Start=1・LoEj=`load_medium`・Power Conditions=0・Immed=0 で、`start_stop_unit_timeout_` を渡して出す | コマンド失敗を`Error`として返す |
| `eject_medium` | `public` | なし | なし（`Result<void>`）。`START STOP UNIT` を LoEj=1・Start=0・Power Conditions=0・Immed=0 で、`timeout_` を渡して出す（F-18） | コマンド失敗を`Error`として返す |
| `can_load_medium` | `public` | なし | GET CONFIGURATIONをRT = 10b・Starting Feature Number = Removable Medium（`kFeatureRemovableMedium`）で発行し、`parse_removable_medium_load`で解釈した値（ドライブがトレイを閉じられるか） | コマンドの失敗と`parse_removable_medium_load`の失敗をそのまま返す |
| `can_vnr_write` | `public` | なし | GET CONFIGURATION を RT = 10b・Starting Feature Number = BD Write Feature（`kFeatureBdWrite`）で発行し、`parse_vnr_writing`で解釈した値（ドライブが VNR を指定した`WRITE(12)`を受け付けるか） | コマンドの失敗と`parse_vnr_writing`の失敗をそのまま返す |
| `can_stream_write` | `public` | なし | GET CONFIGURATIONをRT = 10b・Starting Feature Number = Real Time Streaming Feature（`kFeatureRealTimeStreaming`）で発行し、`parse_stream_writing`で解釈した値（ドライブが Streaming を 1 にした`WRITE(12)`を受け付けるか） | コマンドの失敗と`parse_stream_writing`の失敗をそのまま返す |
| `prevent_medium_removal` | `public` | なし | なし（`Result<void>`）。PREVENT ALLOW MEDIUM REMOVAL（`kOpcodePreventAllowMediumRemoval`、6 バイト）をバイト 4 = 01h（Prevent）で出し、成功したら`medium_.set_removal_prevented(true)` | コマンド失敗を`Error`として返し、抑止中にしない |
| `allow_medium_removal` | `public` | なし | なし（`Result<void>`）。先に`medium_.set_removal_prevented(false)`とし、同じコマンドをバイト 4 = 00h（Allow）で出す | コマンド失敗を`Error`として返す |
| `read_capacity` | `public` | なし | READ CAPACITY(10)の応答（`Capacity`） | 転送が`kReadCapacity10DataSize`未満なら`kDeviceIo`（ゼロ初期化バッファを容量0として誤って返さないため） |
| `get_configuration` | `public` | なし | GET CONFIGURATIONの応答を解釈した`Configuration` | `parse_configuration`の失敗をそのまま返す |
| `read_disc_information` | `public` | なし | READ DISC INFORMATIONの応答を解釈した`DiscInformation` | `parse_disc_information`の失敗をそのまま返す |
| `read_track_information` | `public` | `track`: 対象トラック番号 | READ TRACK INFORMATIONの応答を解釈した`TrackInformation` | `parse_track_information`の失敗をそのまま返す |
| `get_feature_current` | `public` | `feature`: 問い合わせる Feature Code | GET CONFIGURATIONをRT = 10b（Starting Feature Number の Feature Descriptor だけを返す）・Starting Feature Number = `feature`で発行し、`parse_feature_current`で解釈した値 | コマンドの失敗と`parse_feature_current`の失敗をそのまま返す |
| `read10` | `public` | `lba`/`block_count`: 読み出す範囲。`out`: 転送先 | 読んだバイト数。復旧した中身の表（`recovered_`）にある部分は表からコピーし、続けて表に無い部分ごとに、FUA を立てない`read_blocks`で読む。表に当たらなければ`read_blocks` 1 回になる | `max_transfer_blocks()`を超える要求はI/Oを発行せず`Error`を返す。`read_blocks`の`Error` |
| `read10_from_medium` | `public` | 同上 | 転送したバイト数。FUA を立てた`read_blocks`で、ドライブはキャッシュではなく媒体から読む。表は使わない。記録できたかを確かめる読み直しと、ディスクの照合に使う | `read10`と同じ |
| `check_read` | `private` | `lba`/`block_count`: 読み出す範囲。`out_bytes`: 転送先の大きさ | なし（`Result<void>`） | ブロック数が`max_transfer_blocks()`を超えるか、転送先が足りなければ`kDeviceIo` |
| `read_blocks` | `private` | `lba`/`block_count`/`out`: 同上。`force_unit_access`: FUA を立てるか | 転送したバイト数。`make_read10_cdb()`の CDB を出し、`Statistics::bytes_read`に足す | `check_read`の`Error`、コマンドの失敗 |
| `write12` | `public` | `lba`: 書き始める位置。`data`: 書くデータ（Logical Block Size の整数倍） | なし（`Result<void>`）。`WriteStyle::kNormal`の`write_blocks` | `write_blocks`と同じ |
| `write12_streaming` | `public` | `write12`と同じ | なし（`Result<void>`）。`WriteStyle::kStreaming`の`write_blocks`。ドライブは書き込み後ベリファイと交替処理をしない | `write_blocks`と同じ |
| `write12_vnr` | `public` | `write12`と同じ | なし（`Result<void>`）。`WriteStyle::kVnr`の`write_blocks`。BD-R で、ドライブは書き込み後ベリファイを省く（BD-R 以外ではドライブが指定を無視する） | `write_blocks`と同じ |
| `write_blocks` | `private` | `lba`/`data`: 同上。`style`: Streaming と VNR のどちらを立てるか | なし（`Result<void>`）。`data`を写したバッファを転送方向`kToDevice`で載せ、`make_write12_cdb()`の CDB を出し、成否を問わず`cached_writes_.add()`を呼ぶ。`lba`を`Error`に載せる | `data`の大きさが Logical Block Size の整数倍でない、またはブロック数が`max_transfer_blocks()`を超える要求は I/O を発行せず`kDeviceIo`。コマンド失敗を`Error`として返す |
| `synchronize_cache` | `public` | なし | なし（`Result<void>`）。`make_synchronize_cache_cdb()`の CDB を転送なしで、`timeout_`を渡して出し、結果を問わず`cached_writes_.settle()`を呼ぶ。成功は、前の呼び出しの後に書いたものがすべて記録されたことを表す | コマンド失敗を`Error`として返す。コマンドが成功しても、失われたものがあれば`kDeviceIo` |
| `reserve_track` | `public` | `lba`: 分割する位置 | なし（`Result<void>`）。`make_reserve_track_cdb()`の CDB を発行する | コマンドの失敗 |
| `make_reserve_track_cdb` | `-`（匿名名前空間） | `lba`: 分割する位置 | RESERVE TRACK の CDB（10 バイト。バイト 1 は ARSV=1、バイト 2〜5 が Reservation LBA） | 失敗しない |
| `format_unit` | `public` | なし | なし（`Result<void>`）。`make_format_unit_cdb()`の CDB と`make_format_parameter_list()`のパラメータリスト（転送方向`kToDevice`）を出す。Immed=1 なので物理フォーマットの完了を待たずに戻る | コマンド失敗を`Error`として返す |
| `request_sense` | `public` | なし | `make_request_sense_cdb()`で受けた固定形式センスを`parse_sense()`と`parse_progress_indication()`で解釈した`DriveSense`。物理フォーマットの間は 2/04/04 と進捗が返る | コマンドの失敗はそのまま、固定形式として解釈できなければ`kDeviceIo` |
| `read_format_capacities` | `public` | なし | READ FORMAT CAPACITIES（`make_parameter_cdb()`、Allocation Length`kFormatCapacitiesResponseSize`）の応答を`parse_format_capacity()`で解釈した`FormatCapacity` | コマンドの失敗と`parse_format_capacity()`の失敗をそのまま返す |
| `max_transfer_blocks` | `public` | なし | 1コマンドで転送できる論理ブロック数の上限（A-11） | 失敗しない |
| `DeviceSession()`（コンストラクタ） | `private` | `device`/`statistics`: 制御対象とKPIカウンタ。`held`: 取得済みのロック。`medium`: `DeviceIoLock`が持つ`MediumWatch`。`unit_attention_retry_limit`/`timeout`/`start_stop_unit_timeout`: `DeviceIoLock::Config`からそのまま渡す。`recovered`/`cached_writes`: `DeviceIoLock`が持つ復旧した中身の表と、記録されたことを確かめていない書き込みの状態 | - | - |
| `issue`（3引数） | `private` | `cdb`/`data`: `execute`と同じ。`lba`: `Error`に載せるLBA（位置を持たないコマンドでは`std::nullopt`） | 下の 4 引数の版に`timeout_`を渡した結果 | 同左 |
| `issue`（4引数） | `private` | 上に加え`timeout`: `execute()`へ渡すコマンドタイムアウト | `issue_within_budget()`の結果。成功なら`ua_budget_.reset()`してから返す | `issue_within_budget()`の`Error`をそのまま返す |
| `issue_within_budget` | `private` | `issue`（4引数）と同じ | `Result`が成功なら**コマンドが成功したと扱ってよい**。発行のたびに`Statistics::commands_issued`を加算し、UNIT ATTENTIONの再実行も1本と数える。下の「メディア交換の検出」のとおり、無効になった後はドライブへ送らない。Deferred Error は、`cached_writes_.lose()`が真なら同じ CDB を出し直す（1 回の呼び出しで`kDeferredErrorLimit`（4）回まで。UNIT ATTENTION より先に見る）。予算は戻さない | 成功しなかったステータスをここで`Error`へ変換する。センスの無い失敗は`kDeviceIo`、UNIT ATTENTION でないセンスは`failure_from()`、イジェクト抑止中の 6/28/xx は`kMediaChanged`、予算を使い切ったら`kUnitAttentionExhausted`、リセットの後の PREVENT の送り直しが失敗したらその`Error` |
| `failure_from` | `private` | `sense`: UNIT ATTENTION でないセンス。`lba`: `Error`に載せる LBA | 監視中でメディアが無いセンス（`is_no_medium`）なら`medium_.report_change()`して`kMediaChanged`、それ以外は`sense_to_code`の`Error`（センスを残す） | 失敗しない |
| `prepare_retry` | `private` | `cdb`: 出し直す CDB。`sense`: 受けた UNIT ATTENTION。`lba`: `Error`に載せる LBA | なし（`Result<void>`）。成功なら`issue_within_budget()`は同じ CDB を出し直す。6/29/xx なら`cached_writes_.lose()`を呼ぶ。予算を 1 消費して`unit_attention_retries`を加算し、`reestablish_after_reset()`の結果を返す | イジェクト抑止中の 6/28/xx は`medium_.report_change()`して`kMediaChanged`。予算を使い切っていれば`kUnitAttentionExhausted`。送り直しの失敗はその`Error` |
| `reestablish_after_reset` | `private` | `cdb`: 出し直す CDB。`sense`: 受けた UNIT ATTENTION | なし（`Result<void>`）。イジェクト抑止中で 6/29/xx（`is_power_on_or_reset`）を受け、`cdb`が PREVENT ALLOW でなければ、PREVENT（Prevent=01b）を`issue_within_budget()`を通して出す（予算を戻さない）。リセットの後に続く 6/28/00 は PREVENT が受け取るため、`issue_within_budget()`を通してメディア交換として検出させる。`cdb`が PREVENT ALLOW なら送り直さない。抑止中に出し直す PREVENT ALLOW は PREVENT であり、出し直しが抑止をかけ直すためである。送り直しの入れ子はこれで 1 段までになる | 送り直しの`Error`（`kMediaChanged`を含む）を返す。`issue_within_budget()`は元のコマンドを出し直さずにそれを返す |
| `sense_to_code` | `-`（匿名名前空間） | `sense`: CHECK CONDITION のセンス | トレイが開いているセンス（`is_tray_open`）なら`kTrayOpen`、メディアが無いセンスなら`kNoMedium`、それ以外は`kDeviceIo` | 失敗しない |
| `make_single_feature_cdb` | `-`（匿名名前空間） | `feature`: Starting Feature Number | GET CONFIGURATION を RT = 10b（Starting Feature Number の Feature Descriptor だけを返す）・Starting Feature Number = `feature`・アロケーション長 16 で出す CDB。`get_feature_current`・`can_load_medium`・`can_stream_write`・`can_vnr_write`が使う | 失敗しない |
| `make_prevent_allow_cdb` | `-`（匿名名前空間） | `prevent`: 抑止するか | PREVENT ALLOW MEDIUM REMOVAL の CDB（6 バイト。バイト 4 の Prevent が抑止なら 01b、解除なら 00b） | 失敗しない |
| `medium_changed_error` | `-`（匿名名前空間） | `sense`: 残すセンス（ドライブへ送らなかったときは無い）。`lba`: `Error`に載せる LBA | `kMediaChanged`の`Error`（`detail`は`medium changed while mounted`） | 失敗しない |
| `is_prevent_allow` | `-`（匿名名前空間） | `cdb`: CDB | オペコードが PREVENT ALLOW MEDIUM REMOVAL なら`true` | 失敗しない |
| `is_blocked` | `-`（匿名名前空間） | `medium`: `MediumWatch`。`cdb`: 発行しようとしている CDB | メディア交換を検出した後で、CDB が PREVENT ALLOW でなければ`true`（ドライブへ送らない） | 失敗しない |
| `detects_medium_change` | `-`（匿名名前空間） | `medium`: `MediumWatch`。`sense`: 受けた UNIT ATTENTION | イジェクト抑止中で 6/28/xx なら`true` | 失敗しない |
| `make_read10_cdb` | `-`（匿名名前空間） | `lba`/`block_count`: 読む範囲。`force_unit_access`: FUA を立てるか | READ(10) の CDB（10 バイト。FUA はバイト 1 の 08h、LBA はバイト 2-5、転送長はバイト 7-8） | 失敗しない |
| `make_write12_cdb` | `-`（匿名名前空間） | `lba`/`block_count`: 書く範囲。`style`: Streaming と VNR のどちらを立てるか | WRITE(12) の CDB（12 バイト。LBA はバイト 2-5、転送長はバイト 6-9。`kStreaming`ならバイト 10 を 80h（Streaming）、`kVnr`なら 40h（VNR）、`kNormal`なら 0 にする。FUA は 0） | 失敗しない |
| `make_synchronize_cache_cdb` | `-`（匿名名前空間） | なし | SYNCHRONIZE CACHE の CDB（10 バイト。Immed=0、LBA と Number of Blocks は 0 でバッファ全体を記録させる） | 失敗しない |
| `make_format_unit_cdb` | `-`（匿名名前空間） | なし | FORMAT UNIT の CDB（6 バイト。バイト 1 は 11h で、FmtData=1・CmpList=0・Format Code=001b） | 失敗しない |
| `make_format_parameter_list` | `-`（匿名名前空間） | なし | FORMAT UNIT のパラメータリスト（12 バイト）。Format List Header は FOV=0・Immed=1・Format Descriptor Length 8。Format Descriptor は Format Type 00h・Sub-type 00b（BD-R では SRM+POW、BD-RE では Reserved）、Number of Blocks と Type Dependent Parameter は 0（Format Type 00h ではドライブが無視し、既定の大きさでフォーマットする） | 失敗しない |
| `make_request_sense_cdb` | `-`（匿名名前空間） | なし | REQUEST SENSE の CDB（6 バイト。バイト 4 の Allocation Length は`kRequestSenseDataSize`） | 失敗しない |
| `make_parameter_cdb` | `-`（匿名名前空間） | `opcode`: GET CONFIGURATION / READ DISC INFORMATION / READ FORMAT CAPACITIES などのオペコード。`allocation_length`: 受け取る応答の長さ | オペコードとアロケーション長（バイト 7-8）だけを入れた 10 バイトの CDB | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `device_` | `private` | 制御対象の`OpticalDevice` |
| `statistics_` | `private` | `commands_issued`/`unit_attention_retries`を加算するKPIカウンタ |
| `held_` | `private` | `DeviceIoLock::device_mutex_`を保持したロック。本オブジェクトの生存期間そのもの |
| `medium_` | `private` | `DeviceIoLock`が持つ`MediumWatch`。イジェクト抑止の状態を書き、メディア交換を報告する |
| `ua_budget_` | `private` | UNIT ATTENTIONによる再実行回数の予算（F-10。「UnitAttentionBudget」参照） |
| `timeout_` | `private` | `issue()`（3引数）が`execute()`へ渡すコマンドタイムアウト |
| `start_stop_unit_timeout_` | `private` | `start_unit()`が`execute()`へ渡すコマンドタイムアウト（`DeviceIoLock`「設計上の要点」） |
| `recovered_` | `private` | `DeviceIoLock`が持つ復旧した中身の表 |
| `cached_writes_` | `private` | `DeviceIoLock`が持つ、記録されたことを確かめていない書き込みの状態 |

**依存関係**: `OpticalDevice` / `Statistics` / `UnitAttentionBudget` / `MediumWatch` / `RecoveredBlocks` / `CachedWrites` / `DeviceIoLock`（`friend`、生成元）

**メディア交換の検出** (F-10): 6/28/xx はイジェクト抑止の後（`medium_.is_removal_prevented()`）から検出する。
レディ待ちの最中の 6/28/00（利用者がメディアを入れてトレイを閉じた直後に返る）は抑止の前なので出し直す。
メディアが無いセンスを交換として扱うのは、マウントが成り立った後（`medium_.is_watching()`。`MountLifecycle`が
ツリーを構築し終えたときに始める）だけである。マウントの途中でメディアが無いと分かったときは
`kNoMedium`などの理由で失敗させる。リセットの後の PREVENT の送り直しは、イジェクト抑止中ずっと働く。

| 起きたこと | 振る舞い |
|---|---|
| 発行しようとしたとき、`medium_.has_changed()`が真 | PREVENT ALLOW 以外はドライブへ送らず`kMediaChanged`（`detail`は`medium changed while mounted`）。ALLOW はアンマウントで送るため通す |
| 抑止中に 6/28/xx（`is_medium_change`） | `medium_.report_change()`し、出し直さずに`kMediaChanged`（センスを残す）。UNIT ATTENTION は報告されると消えるため、出し直すと新しいメディアの内容が GOOD で返る |
| 監視中にメディアが無いセンス（2/3A/xx） | `medium_.report_change()`し`kMediaChanged`。取り出された後に別のメディアが入っても読まないため |
| 抑止中に 6/29/xx（`is_power_on_or_reset`） | 予算を消費して出し直す前に PREVENT を`issue_within_budget()`を通して送り直す。リセットでドライブの抑止が外れるため。出し直すのが PREVENT ALLOW なら送り直さない。リセットの後は、メディアがあれば 6/28/00 が続き、送り直した PREVENT が受け取って上の行で無効になる。送り直しが失敗したら、元のコマンドを出し直さずにその`Error`を返す |
| 抑止も監視もしていないとき | 今までどおり。UNIT ATTENTION は出し直し、メディアが無いセンスは`kNoMedium`/`kTrayOpen` |
| 抑止したが監視していないときのメディアが無いセンス | `kNoMedium`/`kTrayOpen` |

**設計上の要点**:
- `start_unit()` と `eject_medium()` の CDB はバイト 4 の bit 0 が Start（`kStartBit`）、bit 1 が LoEj（`kLoadEjectBit`）で、
  Power Conditions（bit 7-4）は 0 のまま、Immed（バイト 1 の bit 0）も 0 のままにする。排出（Start=0、LoEj=1）は
  `eject_medium()` が出すため、`start_unit()` は Start を引数に持たない
- `eject_medium()` は `start_stop_unit_timeout_` ではなく `timeout_` を渡す。排出はスピンアップと違い長くかからない
  （ENV-1 で約 1.6 秒）
- **`DeviceSession` を跨いだコマンド列は存在しない**。F-20 が列挙した 4 つのコマンド列は
  それぞれ 1 つの `DeviceSession` の中で完結させる
- **`synchronize_cache()`の成功は、前に`synchronize_cache()`を呼んだ後に書いたものが、すべて記録されたことを表す**。
  ドライブは`WRITE(12)`に`GOOD`を返した後で記録に失敗すると、その失敗を後のコマンドへの応答で返す（Deferred Error）。ドライブの開発の経験では、`WRITE`系のコマンドで Deferred Error が返るのは一般的である。
  Deferred Error を返したコマンドは処理されていないので、同じ CDB を出し直し、書いたものが失われたことを`CachedWrites`に覚える。どの書き込みが失われたかは決められないので、次の`synchronize_cache()`の失敗として返す。
  失敗を受けた呼び出し側は、前の`synchronize_cache()`の後に書いたものを、すべて書き直すか、記録できなかったものとして扱う。失敗を返したら覚えたことを消すので、書き直した後の`synchronize_cache()`は、書き直しの結果だけを表す
- リセットの通知（6/29/xx）でも、書いたものが失われたと覚える。リセットでドライブのキャッシュの中身が無くなりうるためである
- `write_blocks()`は、コマンドを出した後に`CachedWrites::add()`を呼ぶ。先に呼ぶと、前に何も書いていないのに受けた Deferred Error を、これから書くもののエラーとして扱ってしまう。失敗した`WRITE(12)`でも呼ぶのは、一部がドライブのキャッシュに残りうるためである
- 書いたものが無いときの Deferred Error は、今出したコマンドの失敗として返す。rurifs が書いたもののエラーではなく、書き直すものが無いためである
- RECOVERED ERROR（応答コード 70h、Sense Key 1h）は、ほかのセンスと同じく失敗として扱う。成功として扱うと、途中までしか転送されていないデータを正しいものとして使うおそれがある
- UNIT ATTENTION の処理は `issue()` の内部で完結する。呼び出し側は再実行を意識しない。
  再実行は `UnitAttentionBudget` で数え、**F-13 のリトライ回数を消費しない** (F-10)。
  呼び出し側が求めたコマンドが成功したら`ua_budget_.reset()`で予算を戻す（累積で打ち切ると長時間動作で偽陽性になる）。
  リセットの後に送り直す PREVENT の成功では戻さない
- **`read10()` は発行のたびに `Statistics::commands_issued` を加算する**。
  リトライによる再発行も 1 本として数える。数える場所を発行地点 1 箇所に限ることで、
  メタデータ読み込み KPI の分子が呼び出し側の実装に依存しなくなる
- **`read10()` は `max_transfer_blocks()` を超える要求を受け付けない** (A-11)。
  分割は呼び出し側の責務とし、超過要求は I/O を発行せず `Error` を返す。
  `ioctl(SG_IO)` はブロック層の上限を超える要求を分割せず失敗するため、
  「センスデータを伴わない errno 起因の失敗」を実行時の経路から取り除く。
  **このときの errno は単一値ではない**(実測でブロックデバイスノードは `EIO`、
  sg 文字デバイスは `EINVAL`。差異記録 HW-1)。**errno 値による分岐を書かない**。
  上限値は `OpticalDevice` が開いた fd から取得する(実デバイスは `ioctl(BLKSECTGET)`、
  イメージバックエンドは注入された固定値)。**512 バイト単位で返る値を
  論理ブロック (2048 バイト) 数へ換算する**のはデバイスレイヤーの責務であり、
  `max_transfer_blocks()` は論理ブロック数で返す。
  `ioctl(BLKSECTGET)` が成功しても値が 0 なら上限として使えないため、
  **0 はエラーとして扱いマウントを失敗させる**(A-12、HW-2)
- **`write12()`・`write12_streaming()`・`write12_vnr()` も `max_transfer_blocks()` を超える要求を受け付けない**。転送の上限はブロック層が決めるもので、
  転送の向きによらない（`read10()` と同じ理由。A-11）
- Streaming を立てるのは `write12_streaming()` だけ、VNR を立てるのは `write12_vnr()` だけである。同時には立てない。`MetadataCommitter` が、ドライブが対応するときにファイルデータを書くのに使う（PRD F-36。functional-design-udf-tree.md「MetadataCommitter」）。
  Streaming は FUA と同時に立てられず、LBA と転送長が 32 の倍数でなければならない。VNR は BD-R だけで効く
- `write_blocks()` は `data` を `std::vector<std::byte>` へ写してから `DataBuffer` に載せる。`DataBuffer::buffer` は
  書き換えられる領域（`std::span<std::byte>`）であり、`const` のデータをそのまま載せるには `const_cast` が要るためである。
  1 コマンド分を写す負担は、メディアへの書き込みの所要時間に比べて問題にならない

## RecoveredBlocks（`recovered_blocks.hpp`）

**説明**: 復旧した中身の表。異常終了のときにメタデータの上書きの途中だった ECC ブロックの、書こうとしていた中身を、ディスクに書くまで持つ（functional-design-journal.md「メタデータの上書きのレコード」）。

**責務**: ECC ブロックの中身を位置で引けるように、書く順に持つ。

```cpp
struct RecoveredBlock {
    Lba lba = 0;                     // ECC ブロックの先頭
    std::vector<std::byte> image;    // 64 KiB の中身
};

class RecoveredBlocks {
public:
    void put(Lba lba, std::vector<std::byte> image);
    void forget(Lba first, std::uint64_t block_count);
    void clear() noexcept;
    [[nodiscard]] bool empty() const noexcept;
    [[nodiscard]] const std::vector<RecoveredBlock>& in_order() const noexcept;
    [[nodiscard]] std::span<const std::byte> part_at(Lba lba, Lba end) const;
    [[nodiscard]] Lba next_from(Lba lba, Lba end) const;

private:
    std::vector<RecoveredBlock> blocks_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `put` | `public` | `lba`: ECC ブロックの先頭。`image`: 中身。受け取って持つ（渡す側は移す） | なし（`void`）。末尾に足す。同じ位置があれば除いてから足す | 失敗しない（確保の失敗を除く） |
| `forget` | `public` | `first`/`block_count`: 論理ブロックの範囲 | なし（`void`）。先頭が範囲に入る ECC ブロックを除く | 失敗しない |
| `clear` | `public` | なし | なし（`void`）。すべて除く | 失敗しない |
| `empty` | `public` | なし | 1 つも持たないか | 失敗しない |
| `in_order` | `public` | なし | 持っている ECC ブロック（入れた順） | 失敗しない |
| `part_at` | `public` | `lba`: 読む位置。`end`: 読む範囲の終わり | `lba`を含む ECC ブロックの中身の、`lba`から、ECC ブロックの終わりか`end`の早いほうまで。持っていなければ空 | 失敗しない |
| `next_from` | `public` | `lba`: 位置。`end`: 範囲の終わり | `lba`より後ろで、最初に持っている ECC ブロックの先頭。`end`までに無ければ`end` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `blocks_` | `private` | 持っている ECC ブロック（入れた順。位置の重複は無い） |

**依存関係**: なし

**設計上の要点**:
- ロックを持たない。デバイス I/O ロックの中だけで触るためである（`DeviceSession::recovered()`）
- 持つのは 1 回の記録の途中で上書きした ECC ブロックだけで数が少ないので、並びを先頭から調べる
- マウントの読み込みからアンマウントまで、メタデータを読むすべての部品が`DeviceSession::read10()`を通る。ここで表を使えば、部品ごとに直さずに済む

## CachedWrites（`cached_writes.hpp`）

**説明**: 記録されたことを確かめていない書き込みの状態。

**責務**: 前の`SYNCHRONIZE CACHE`の後に`WRITE(12)`を出したかと、そのどれかが失われたかを持つ。

```cpp
class CachedWrites {
public:
    void add() noexcept;
    [[nodiscard]] bool lose() noexcept;
    [[nodiscard]] bool settle() noexcept;

private:
    bool has_writes_ = false;
    bool has_lost_ = false;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `add` | `public` | なし | なし（`void`）。`WRITE(12)`を出したことを覚える | 失敗しない |
| `lose` | `public` | なし | `WRITE(12)`を出していたか。出していれば、失われたと覚える | 失敗しない |
| `settle` | `public` | なし | 失われたものがあったか。どちらも忘れる | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `has_writes_` | `private` | 前の`settle()`の後に`WRITE(12)`を出したか |
| `has_lost_` | `private` | そのどれかが失われたか |

**依存関係**: なし

**設計上の要点**:
- `DeviceIoLock`が 1 つ持ち、`DeviceSession`が参照で使う。書き込みと`SYNCHRONIZE CACHE`は別の`DeviceSession`で出すことがあり、間に入った読み出しが Deferred Error を受けることもあるためである
- 使い方は「DeviceSession」の設計上の要点が定める

---

## ScsiOpticalDevice

**説明**: Linux SG_IO による実ドライブの`OpticalDevice`実装。`SystemCalls`越しに
システムコールを呼ぶ（実機がなければ通らないコードを1行も残さないため。
「SystemCalls」節を参照）。

**責務**: SG_IO による実ドライブへのコマンド発行と、転送上限の取得 (F-06)。

```cpp
class ScsiOpticalDevice final : public OpticalDevice {
public:
    explicit ScsiOpticalDevice(SystemCalls& calls) noexcept;
    ~ScsiOpticalDevice() override;

    [[nodiscard]] Result<void> open(const std::string& path, bool exclusive);

    Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                   std::chrono::milliseconds timeout) override;

    [[nodiscard]] DeviceCapabilities capabilities() const override;

private:
    // 換算結果が 0 になる場合（値が 0、または 1 論理ブロックに満たない）は
    // 上限として使えないためエラーにする (HW-2 / A-12)。
    [[nodiscard]] Result<std::uint32_t> query_max_transfer_blocks();

    // 閉じ損ねても打つ手がないため戻り値は見ない。
    void close_if_open() noexcept;

    SystemCalls&        calls_;
    int                  fd_ = -1;
    DeviceCapabilities   capabilities_{};
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ScsiOpticalDevice()`（コンストラクタ） | `public explicit` | `calls`: システムコールを仲介するシーム | - | - |
| `~ScsiOpticalDevice()`（デストラクタ） | `public override` | なし | なし。開いていれば`close_if_open()`相当の後始末を行う | - |
| `open` | `public` | `path`: デバイスノードのパス。`exclusive`: `O_EXCL`を付けるか | なし（`Result<void>`）。`stat_mode()`でブロックデバイスノードであることを確かめてから`fd_`を確立し、`capabilities_`を`query_max_transfer_blocks()`で埋める | 下記「開くときのエラー」の`ErrorCode` |
| `execute` | `public override` | `OpticalDevice::execute`と同じ | 同上 | 同上 |
| `capabilities` | `public override` | なし | `open()`時に取得した転送上限（`DeviceCapabilities`） | 実装依存 |
| `query_max_transfer_blocks` | `private` | なし | `ioctl(BLKSECTGET)`の値を論理ブロック数へ換算した上限 | 換算結果が0なら`Error`（HW-2 / A-12） |
| `close_if_open` | `private` | なし | なし（`void`）。`fd_`が開いていれば閉じる | 失敗しても戻り値を見ない（打つ手が無いため） |
| `open_flags` | `-`（匿名名前空間） | `exclusive`: `O_EXCL`を付けるか | `O_RDWR`と`O_NONBLOCK`、`exclusive`なら`O_EXCL`も足したフラグ | 失敗しない |
| `errno_to_code` | `-`（匿名名前空間） | `error_number`: `stat(2)`・`open(2)`が残した errno | 下記「開くときのエラー」の表の`ErrorCode`。表に無い値は`kDeviceIo` | 失敗しない |
| `to_sg_direction` | `-`（匿名名前空間） | `direction`: 転送方向 | `SG_DXFER_FROM_DEV` / `SG_DXFER_TO_DEV` / `SG_DXFER_NONE`。列挙外の値は`SG_DXFER_NONE` | 失敗しない |
| `transfer_length` | `-`（匿名名前空間） | `data`: 転送先 | 方向が`kNone`なら 0、それ以外はバッファの長さ | 失敗しない |
| `moved_bytes` | `-`（匿名名前空間） | `requested`: 要求した長さ。`residual`: SG_IO が返した残り（負の値を含む） | 実際に転送した長さ（`requested`から 0 以上に切った残りを引く。残りが要求を超えれば 0） | 失敗しない |
| `extract_sense` | `-`（匿名名前空間） | `raw`: センスバッファ。`written`: ドライブが書いた長さ | 書かれた長さ（バッファの大きさで切る）を`parse_sense`で解釈した`SenseData` | 解釈できなければ`std::nullopt` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `calls_` | `private` | システムコールを仲介するシーム。テストでは偽の実装に差し替える |
| `fd_` | `private` | 開いたデバイスノードのファイルディスクリプタ。未オープンなら`-1` |
| `capabilities_` | `private` | `open()`時に確定した転送上限のキャッシュ |

**依存関係**: `OpticalDevice`（基底） / `SystemCalls`

**設計上の要点**:
- `ScsiOpticalDevice`が要求するセンスバッファ長(`kSenseBufferSize`、32バイト)は、
  fixed formatセンスが使う最大長(18バイト)を上回る大きさを取る。
  ドライブが返した長さは`extract_sense()`が`kSenseBufferSize`で切り詰める
- `BLKSECTGET`が返す値は512バイト単位の個数である(`kBlkSectGetUnit`)。Logical Block Size
  (2048バイト)とは単位が違うため、`query_max_transfer_blocks()`が
  `kLogicalBlockSize / kBlkSectGetUnit`で割って論理ブロック数に直す
- `open(2)`のフラグは`open_flags()`が組み立て、`SystemCalls`には組み立て済みの値だけを渡す。
  判定をシームへ漏らすと、テストできない分岐になるためである。`O_NONBLOCK`を常に付けるのは、
  媒体が入っていないドライブで`open(2)`が待たされないようにするためである
- **書き込みで開く**（`O_RDWR`）。SG_IO でイジェクト抑止（PREVENT ALLOW MEDIUM REMOVAL）を送れるのは、
  fd を書き込みで開いたときか`CAP_SYS_RAWIO`があるときだけである（カーネルの SG_IO の絞り込み）。
  また書き込みかつ`O_EXCL`で開いている間は、カーネルがそのドライブのメディア変更の問い合わせを止める。
  udev がイジェクトボタンを受けて抑止を外して取り出すことが無くなり、PRD F-10「マウント中は、カーネルによる
  メディア変更ポーリングが止まっている」を root なしで満たす（ENV-1 とカーネルのソースで確かめた）。
  利用者はデバイスノードへの書き込み権限が要る。`cdrom`グループには既定で付いている

**開くときのエラー** (F-14 / A-12):

`O_NONBLOCK`で開くので、メディアが無くても`open(2)`は成功し、メディアが無いことは開いた後の
センス（2/3A/xx）で`kNoMedium`として分かる（「ReadyWaiter」）。ほかのプログラムがドライブの設定を変えたときは、
`open(2)`が`ENOMEDIUM`や、書き込めない媒体で`EROFS`を返すことがある。

| 段 | 原因 | `ErrorCode` | 案内 |
|---|---|---|---|
| `stat(2)` / `open(2)` | `ENOENT` | `kDeviceNotFound` | デバイスパスを確かめる |
| `stat(2)` / `open(2)` | `EACCES` | `kDevicePermission` | グループへの所属を案内する |
| `stat(2)` | ブロックデバイスノードでない（sg 文字デバイスなど） | `kNotBlockDevice` | `/dev/sr0` のようなブロックデバイスノードを指定させる |
| `open(2)` | `EBUSY` | `kDeviceBusy` | 自動マウントなどの占有を`findmnt`/`lsof`で特定させる |
| `open(2)` | `ENOMEDIUM` | `kNoMedium` | メディアを入れる |
| `stat(2)` / `open(2)` | 上の表に無い errno（`EROFS`を含む） | `kDeviceIo` | `detail`を確かめさせる |
| `BLKSECTGET` | 失敗、または上限が 1 論理ブロックに満たない | `kDeviceIo` | 同上 |

**ブロックデバイスノードだけを受け付ける**のは、sg 文字デバイス（`/dev/sg*`）では 2 つの前提が壊れるためである（A-12）。
sg の`O_EXCL`は in-kernel の`mount(2)`を防がず、`ioctl(BLKSECTGET)`は成功して 0 を返す。
どちらも`open`自体は成功してしまい後続の動作が静かに壊れるため、`open`より前に検査する。

```mermaid
flowchart TD
    Start([ScsiOpticalDevice::open]) --> Stat{"stat(2) が成功したか"}
    Stat -- いいえ --> E1[["errno から kDeviceNotFound / kDevicePermission / kDeviceIo"]]
    Stat -- はい --> Blk{"S_ISBLK か"}
    Blk -- いいえ --> E2[["kNotBlockDevice。open(2) を呼ばない"]]
    Blk -- はい --> Open{"open(2) O_RDWR / O_NONBLOCK / O_EXCL が成功したか"}
    Open -- いいえ --> E3[["errno から kDeviceBusy / kNoMedium / kDevicePermission / kDeviceNotFound / kDeviceIo"]]
    Open -- はい --> Max{"BLKSECTGET で 1 論理ブロック以上の上限を得たか"}
    Max -- いいえ --> E4[["kDeviceIo。fd を閉じる"]]
    Max -- はい --> Ready{"レディ待ち（ReadyWaiter）が成功したか"}
    Ready -- いいえ --> E5[["kNoMedium / kTrayOpen / kReadyTimeout / kDeviceIo"]]
    Ready -- はい --> Prevent{"PREVENT ALLOW MEDIUM REMOVAL が成功したか"}
    Prevent -- いいえ --> E6[["prevent_medium_removal() の Error（kDeviceIo / kNoMedium / kTrayOpen / kUnitAttentionExhausted）"]]
    Prevent -- はい --> OK([メディアの識別へ])
```

レディ待ちとイジェクト抑止は`MountLifecycle::startup()`が行う（functional-design-fuse.md「MountLifecycle」）。
図はマウントの冒頭のどこでどのエラーになるかを 1 つにまとめたものである。

## DeviceOpener / ScsiDeviceOpener / make_device_opener

**説明**: 対象のパスを開いて`OpticalDevice`を返す抽象。構成の起点（`MountLifecycle`・`DumpCli`・`FormatCli`）は
これだけを通して対象を開き、どのバックエンドを開くかを知らない（PRD F-06）。
テスト用でないプログラムの実装は実ドライブを開く`ScsiDeviceOpener`だけであり、仮想ディスクを開く`ImageDeviceOpener`は
テスト用でないプログラムに含めない（architecture.md A-25）。

**責務**: 対象のパスから`OpticalDevice`を作って開くこと。どの実装を使うかを`make_device_opener()`の定義に閉じること。

```cpp
class DeviceOpener {
public:
    DeviceOpener() = default;
    DeviceOpener(const DeviceOpener&) = delete;
    DeviceOpener& operator=(const DeviceOpener&) = delete;
    virtual ~DeviceOpener() = default;

    [[nodiscard]] virtual Result<std::unique_ptr<OpticalDevice>> open(const std::string& target,
                                                                      bool exclusive) = 0;
};

class ScsiDeviceOpener final : public DeviceOpener {
public:
    explicit ScsiDeviceOpener(SystemCalls& calls) noexcept;

    [[nodiscard]] Result<std::unique_ptr<OpticalDevice>> open(const std::string& target,
                                                              bool exclusive) override;

private:
    SystemCalls& calls_;
};

[[nodiscard]] std::unique_ptr<DeviceOpener> make_device_opener(SystemCalls& calls);
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `DeviceOpener::open` | `public pure virtual` | `target`: 対象のパス。`exclusive`: 他のプロセスと共有せずに開くか | 開いた`OpticalDevice` | 開けなければ`Error` |
| `ScsiDeviceOpener()`（コンストラクタ） | `public explicit` | `calls`: `ScsiOpticalDevice`へ渡すシステムコールのシーム | - | - |
| `ScsiDeviceOpener::open` | `public override` | 同上 | `ScsiOpticalDevice(calls_)`を作り、`open(target, exclusive)`で開いたもの | `ScsiOpticalDevice::open()`の`Error`（ブロックデバイスノードでなければ`kNotBlockDevice`） |
| `make_device_opener`（非メンバ関数） | `public` | `calls`: 実ドライブを開くときに使うシステムコールのシーム | 実行ファイルが使う開き方。テスト用でない定義（`src/device/make_device_opener.cpp`）は`ScsiDeviceOpener`を、テスト用の定義（`src/virtual_disc/make_device_opener.cpp`）は、`faults_from_environment()`の指定を渡した`ImageDeviceOpener`を返す。テスト用の定義は`calls`を使わない | 失敗しない |
| `faults_from_environment` | `-`（匿名名前空間。テスト用の定義） | なし | 環境変数から読んだ`ImageDeviceOpener::Faults`。`RURIFS_TEST_WRITE_DELAY_MS`（記録の待ち時間。10 進のミリ秒）、`RURIFS_TEST_KILL_AFTER_WRITES`（止めるまでの`WRITE(12)`の回数）、`RURIFS_TEST_FAIL_WRITE_LBA`（失敗させる`WRITE(12)`の開始 LBA）、`RURIFS_TEST_FAIL_WRITE_COUNT`（失敗させる回数）、`RURIFS_TEST_LOSE_UNSYNCED`（止めるときに失うもの。`odd`か`even`）。E2E テストが、記録に時間をかけさせる・異常終了を作る・識別鍵の記録を失敗させるのに使う | 無いか、10 進の数として読めない変数は指定しない（待ち時間は 0） |
| `number_from_environment` | `-`（匿名名前空間。テスト用の定義） | `name`: 環境変数の名前 | 10 進の数として読んだ値 | 無いか読めなければ値なし |
| `count_from_environment` | `-`（匿名名前空間。テスト用の定義） | `name`: 環境変数の名前 | `number_from_environment()`の値のうち、32 ビットに収まるもの。`RURIFS_TEST_FAIL_WRITE_COUNT`を読む | 無いか、読めないか、32 ビットに収まらなければ値なし |
| `loss_from_environment` | `-`（匿名名前空間。テスト用の定義） | `name`: 環境変数の名前 | `odd`なら`kOdd`、`even`なら`kEven`、ほかは`kNone` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `ScsiDeviceOpener::calls_` | `private` | `ScsiOpticalDevice`へ渡すシステムコールのシーム |

**依存関係**: `OpticalDevice` / `ScsiOpticalDevice` / `SystemCalls`

**設計上の要点**:
- **`make_device_opener()`の定義は 2 つあり、どちらをリンクするかを実行ファイルが決める**。
  テスト用でない定義はどのライブラリにも入れず、テスト用でない 3 つの実行ファイルにだけリンクする。
  テスト用の定義は`rurifs_virtual_disc`に入れる。`main`は同じ翻訳単位を両方の実行ファイルへ入れるため、
  テスト用でないプログラムとテスト用のプログラムの違いはこの定義だけになる（PRD F-06。architecture.md「ビルドターゲット構成」）
- **模擬の指定（記録の待ち時間・止める回数・失敗させる LBA）を環境変数で渡す**。マウントオプションにするとテスト用でないプログラムにも入る。状態のファイルに入れると記録のたびに書き戻され、待ち時間を付けて開いたイメージが以後も遅くなる。
  環境変数ならテスト用の定義だけが読む。数として読めないときに開くのを失敗させないのは、`make_device_opener()`が失敗を返さず、テスト用の値の書き誤りでも遅くならないだけだからである
- 構成の起点は`DeviceOpener&`を受け取り、`make_device_opener()`を呼ばない。ユニットテストが
  仮想ディスクの開き方（`ImageDeviceOpener`）と、偽のシステムコールを渡した`ScsiDeviceOpener`を選んで渡せるようにするためである

## SystemCalls

**説明**: 実機がなければ通らないコードを1行も残さないためのOS境界シーム。
システムコールを1回呼んで戻り値をそのまま返すメソッドに限る（`errno`の解釈や
CDBの組み立ては行わない）。`PosixSystemCalls`が本番用の唯一の実装であり、
テストは偽の実装に差し替える。

**責務**: システムコール呼び出しを1箇所の薄い層に閉じ込め、単体テストから
差し替え可能にする。

```cpp
class SystemCalls {
public:
    virtual ~SystemCalls() = default;

    virtual int open_device(const char* path, int flags) = 0;
    virtual int close_device(int fd) = 0;
    virtual int sg_io(int fd, void* header) = 0;
    virtual int block_sect_get(int fd, unsigned int* out) = 0;
    virtual int stat_mode(const char* path, unsigned int* mode) = 0;

    [[nodiscard]] virtual int last_errno() const = 0;
};

// 本番用の唯一の実装。各メソッドは対応するシステムコールを1回呼ぶだけである
class PosixSystemCalls final : public SystemCalls {
public:
    int open_device(const char* path, int flags) override;
    int close_device(int fd) override;
    int sg_io(int fd, void* header) override;
    int block_sect_get(int fd, unsigned int* out) override;
    int stat_mode(const char* path, unsigned int* mode) override;

    [[nodiscard]] int last_errno() const override;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~SystemCalls()`（デストラクタ） | `public virtual` | なし | なし | - |
| `open_device` | `public pure virtual` | `path`/`flags`: `::open`にそのまま渡す | `::open`の戻り値をそのまま返す | フラグの組み立ては呼び出し側の責務 |
| `close_device` | `public pure virtual` | `fd`: 閉じる対象 | `::close`の戻り値をそのまま返す | - |
| `sg_io` | `public pure virtual` | `fd`: 対象fd。`header`: `sg_io_hdr_t*`（型を伏せてLinux固有ヘッダから抽象を切り離す） | `::ioctl(fd, SG_IO, header)`の戻り値をそのまま返す | - |
| `block_sect_get` | `public pure virtual` | `fd`: 対象fd。`out`: 512バイト単位のセクタ数が書かれる（換算は呼び出し側） | `::ioctl(fd, BLKSECTGET, out)`の戻り値をそのまま返す | - |
| `stat_mode` | `public pure virtual` | `path`: 調べるパス。`mode`: `st_mode`が書かれる | `::stat`の戻り値をそのまま返す（失敗したときの`mode`の値は意味を持たない） | - |
| `last_errno` | `public pure virtual` | なし | 直前の呼び出しで設定された`errno`の値 | - |

**フィールド一覧**: なし（`PosixSystemCalls`を含め、いずれもデータメンバを持たない）

**依存関係**: なし

**設計上の要点**:
- **`errno`の解釈やCDBの組み立ては行わない**。システムコールを1回呼んで戻り値を
  そのまま返すことに徹し、意味づけは呼び出し元（`ScsiOpticalDevice`）が行う

## FileCalls / PosixFileCalls

**説明**: ホストのファイル操作の OS 境界シーム。ホスト側ジャーナル（functional-design-journal.md）の `JournalStore` が使う。
`SystemCalls` と同じく、システムコールを 1 回呼んで戻り値をそのまま返すメソッドに限り、`errno` の解釈は呼び出し側が行う。
光ディスクのドライブを触らないので、`DeviceSession` を通さない（functional-design.md「レイヤー間の規則」）。

**責務**: ホストのファイル操作を 1 箇所の薄い層に閉じ込め、単体テストから差し替え可能にする。

```cpp
struct FileStatus {
    std::uint32_t mode = 0;          // st_mode
    std::uint32_t uid = 0;           // st_uid
    std::uint64_t size = 0;          // st_size
    std::int64_t modified_ns = 0;    // st_mtim（ナノ秒）
    std::uint64_t links = 1;         // st_nlink
};

class FileCalls {
public:
    FileCalls() = default;
    FileCalls(const FileCalls&) = delete;
    FileCalls& operator=(const FileCalls&) = delete;
    virtual ~FileCalls() = default;

    virtual int open_file(const char* path, int flags, unsigned int mode) = 0;
    virtual int close_file(int fd) = 0;
    virtual long write_some(int fd, const void* data, std::size_t size) = 0;
    virtual long read_some(int fd, void* data, std::size_t size) = 0;
    virtual int data_sync(int fd) = 0;
    virtual int lock_file(int fd, int operation) = 0;
    virtual int make_directory(const char* path, unsigned int mode) = 0;
    virtual int change_mode(const char* path, unsigned int mode) = 0;
    virtual int status(const char* path, FileStatus* out) = 0;
    virtual int rename_path(const char* source, const char* target) = 0;
    virtual int link_path(const char* source, const char* target) = 0;
    virtual int remove_file(const char* path) = 0;
    virtual int remove_directory(const char* path) = 0;
    virtual void* open_directory(const char* path) = 0;
    virtual const char* next_entry(void* directory) = 0;
    virtual int close_directory(void* directory) = 0;
    [[nodiscard]] virtual unsigned int current_uid() const = 0;
    virtual long get_random(void* data, std::size_t size) = 0;
    [[nodiscard]] virtual int last_errno() const = 0;
};

// 各メソッドは対応するシステムコールを 1 回呼ぶだけである
class PosixFileCalls final : public FileCalls {
public:
    int open_file(const char* path, int flags, unsigned int mode) override;
    int close_file(int fd) override;
    long write_some(int fd, const void* data, std::size_t size) override;
    long read_some(int fd, void* data, std::size_t size) override;
    int data_sync(int fd) override;
    int lock_file(int fd, int operation) override;
    int make_directory(const char* path, unsigned int mode) override;
    int change_mode(const char* path, unsigned int mode) override;
    int status(const char* path, FileStatus* out) override;
    int rename_path(const char* source, const char* target) override;
    int link_path(const char* source, const char* target) override;
    int remove_file(const char* path) override;
    int remove_directory(const char* path) override;
    void* open_directory(const char* path) override;
    const char* next_entry(void* directory) override;
    int close_directory(void* directory) override;
    [[nodiscard]] unsigned int current_uid() const override;
    long get_random(void* data, std::size_t size) override;
    [[nodiscard]] int last_errno() const override;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~FileCalls()`（デストラクタ） | `public virtual` | なし | なし | - |
| `open_file` | `public pure virtual` | `path`/`flags`/`mode`: `::open`にそのまま渡す | `::open`の戻り値 | - |
| `close_file` | `public pure virtual` | `fd` | `::close`の戻り値 | - |
| `write_some` | `public pure virtual` | `fd`/`data`/`size` | `::write`の戻り値 | - |
| `read_some` | `public pure virtual` | `fd`/`data`/`size` | `::read`の戻り値 | - |
| `data_sync` | `public pure virtual` | `fd` | `::fdatasync`の戻り値 | - |
| `lock_file` | `public pure virtual` | `fd`/`operation`: `::flock`にそのまま渡す | `::flock`の戻り値 | - |
| `make_directory` | `public pure virtual` | `path`/`mode` | `::mkdir`の戻り値 | - |
| `change_mode` | `public pure virtual` | `path`/`mode` | `::chmod`の戻り値 | - |
| `status` | `public pure virtual` | `path`: 調べるパス（シンボリックリンクを辿らない）。`out`: 書き先 | `::lstat`の戻り値。成功したら`out`に`st_mode`・`st_uid`・`st_size`・`st_mtim`・`st_nlink`を写す（失敗したときの`out`は意味を持たない） | - |
| `rename_path` | `public pure virtual` | `source`/`target` | `::rename`の戻り値 | - |
| `link_path` | `public pure virtual` | `source`: 今あるファイル。`target`: 足す名前 | `::link`の戻り値 | - |
| `remove_file` | `public pure virtual` | `path` | `::unlink`の戻り値 | - |
| `remove_directory` | `public pure virtual` | `path` | `::rmdir`の戻り値 | - |
| `open_directory` | `public pure virtual` | `path` | `::opendir`の戻り値（`DIR*`の型を伏せる） | - |
| `next_entry` | `public pure virtual` | `directory`: `open_directory()`の戻り値 | `::readdir`が返した項目の名前。無ければ`nullptr` | - |
| `close_directory` | `public pure virtual` | `directory` | `::closedir`の戻り値 | - |
| `current_uid` | `public pure virtual` | なし | `::geteuid`の戻り値 | - |
| `get_random` | `public pure virtual` | `data`/`size` | `::getrandom(data, size, 0)`の戻り値 | - |
| `last_errno` | `public pure virtual` | なし | 直前の呼び出しで設定された`errno` | - |

**フィールド一覧**: なし（`FileStatus`の 5 つの欄は上のコメントのとおり）

**依存関係**: なし

**設計上の要点**:
- **`PosixFileCalls`は`posix_system_calls.cpp`に置く**。`::open`は可変長引数の関数で、呼んでよいのはこのファイルだけである（architecture.md「ディレクトリ単位の無効化」）
- **分岐を持たない**。例外は`next_entry`で、`::readdir`が`nullptr`を返したら`nullptr`を返す（`dirent`の型を呼び出し側に見せないため）

## ImageOpticalDevice

**説明**: メモリ上のイメージを読む `OpticalDevice`。仮想ディスクのライブラリ`rurifs_virtual_disc`（テスト用でないプログラムはリンクしない。architecture.md A-25）に属する。実ドライブを使わずにテストするための
バックエンドであり、イメージを`ImageBuffer`で保持する（`load_image_file()` でファイルから読み込んだもの、または大きさだけを与えたゼロのもの）。
エラー注入 (F-06) の規則（`InjectionRule`）を保持し、`execute()` が発行されたCDBと
照合して人工的な失敗を返す。メディアの状態（`MediaProfile`）は`Config`経由で注入する。
`WRITE(12)` と `SYNCHRONIZE CACHE` を受け、ドライブの内蔵バッファを含めて記録を模擬する。記録した範囲は`RecordSink`へ渡す。`RESERVE TRACK` を受け、トラックの分割を模擬する。`FORMAT UNIT` を受け、物理フォーマットの進行と失敗を模擬する（「DriveFormatter」）。

**責務**: イメージファイルの保持と、エラー注入規則に基づくコマンド応答の生成。書き込みを受けたときの、ドライブによるメディアへの記録の模擬。`RESERVE TRACK` を受けたときの、トラックの分割の模擬。`FORMAT UNIT` を受けたときの、物理フォーマットの模擬。

```cpp
struct InjectionRule {
    std::optional<std::uint8_t> opcode;      // nulloptなら全オペコードに一致
    std::optional<Lba>          lba;         // nulloptならLBAを見ない
    std::uint32_t               skip_count = 0;   // 発火までにスキップする回数
    std::uint32_t               fire_count = 1;   // 発火する回数。0 なら何度でも発火する
    SenseData                   sense;
    bool                        loses_write = false;   // 一致した WRITE(12) に GOOD を返し、記録しない
    std::optional<std::uint8_t> reported_by = std::nullopt;   // 失わせた後に sense を返すコマンド。nulloptなら次のコマンド

    [[nodiscard]] bool matches(std::uint8_t command_opcode,
                               std::optional<Lba> command_lba) const noexcept;
};

// ドライブが応答として返す値をまとめて注入するための構成。値の意味は各応答の対応フィールドと同じ
struct MediaProfile {
    enum class UnrecordedRead : std::uint8_t { kBlankCheck, kZeros };

    std::uint16_t current_profile = 0x0043;
    std::uint8_t  disc_status = 2;
    std::uint16_t last_track = 1;
    Lba           track_start = 0;
    std::uint64_t track_size = 0;
    Lba           next_writable_address = 0;
    Lba           last_recorded_address = 0;
    bool          next_writable_valid = false;
    bool          last_recorded_valid = false;

    std::optional<Lba> unrecorded_start;
    UnrecordedRead      unrecorded_read = UnrecordedRead::kBlankCheck;
    bool                unrecorded_from_tracks = false;  // 真なら未記録を tracks から判定し、unrecorded_start を見ない

    std::optional<bool>       pow_feature = std::nullopt;  // nullopt なら POW 機能に対応しない
    std::vector<TrackProfile> tracks;                      // 空なら上の 1 トラックの値を使う

    std::uint8_t                 last_session_state = 3;            // State of Last Session（11b = Complete）
    std::optional<std::uint64_t> capacity_blocks = std::nullopt;    // READ CAPACITY の総ブロック数。nullopt ならイメージの大きさ
    std::optional<bool>          removable_medium_load = std::nullopt;  // nullopt なら Removable Medium Feature を持たない
    std::optional<bool>          bd_write_feature = std::nullopt;       // BD Write Feature の Current。nullopt なら is_bd_write_current() が決める
    bool                         bd_write_svnr = false;                 // BD Write Feature の SVNR
    std::optional<RealTimeStreaming> real_time_streaming = std::nullopt;  // nullopt なら Real Time Streaming Feature を持たない
};

// Real Time Streaming Feature の Current と、Feature Descriptor の 4 バイト目 bit 0 の SW（Stream Writing）
struct RealTimeStreaming {
    bool current = true;
    bool stream_writing = true;
};

// READ TRACK INFORMATION がトラック番号ごとに返す値
struct TrackProfile {
    std::uint16_t session = 1;
    Lba           start = 0;
    std::uint64_t size = 0;
    Lba           next_writable_address = 0;
    Lba           last_recorded_address = 0;
    bool          next_writable_valid = false;
    bool          last_recorded_valid = false;
    std::uint64_t free_blocks = 0;          // Free Blocks
};

// ドライブがメディアへ記録した範囲を受け取る。仮想ディスクの記録をファイルへ書き戻すのに使う。
// data が空なら、記録を伴わない状態の変化（物理フォーマットの完了）だけを渡す
class RecordSink {
public:
    virtual ~RecordSink() = default;
    [[nodiscard]] virtual Result<void> recorded(Lba start, std::span<const std::byte> data,
                                                const MediaProfile& media) = 0;
};

// 止めるときに失う、SYNCHRONIZE CACHE していない ECC ブロック（番号が奇数か偶数のもの）
enum class UnsyncedLoss : std::uint8_t { kNone, kOdd, kEven };

class ImageOpticalDevice final : public OpticalDevice {
public:
    struct Config {
        std::uint32_t            max_transfer_blocks = 128;
        MediaProfile             media;
        std::uint32_t            format_polls = 2;   // 物理フォーマットが終わるまでに進捗を返す REQUEST SENSE の回数
        std::optional<SenseData> format_failure = std::nullopt;  // あれば物理フォーマットの終わりにこのセンスで失敗する
        std::chrono::milliseconds write_delay{0};   // WRITE(12)・SYNCHRONIZE CACHE を実行する前に眠る時間
        std::optional<std::uint64_t> kill_after_writes = std::nullopt;  // あれば、その回数の WRITE(12) を受け付けた後にプロセスを SIGKILL で止める
        int (*raise_signal)(int) = &::raise;  // 止めるときにシグナルを送る関数
    };

    explicit ImageOpticalDevice(std::vector<std::byte> image);
    ImageOpticalDevice(std::vector<std::byte> image, Config config);
    ImageOpticalDevice(ImageBuffer image, Config config);
    ImageOpticalDevice(std::uint64_t total_blocks, Config config);

    Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                   std::chrono::milliseconds timeout) override;

    [[nodiscard]] DeviceCapabilities capabilities() const override;

    void add_injection_rule(InjectionRule rule);
    void set_unsynced_loss(UnsyncedLoss loss) noexcept;
    void inject_read_error(Lba lba, SenseData sense);
    void attach_record_sink(std::unique_ptr<RecordSink> sink);
    [[nodiscard]] std::span<const Lba> streamed_writes() const noexcept;
    [[nodiscard]] std::span<const Lba> vnr_writes() const noexcept;

private:
    struct InjectionState {
        InjectionRule rule;
        std::uint32_t seen = 0;

        [[nodiscard]] bool should_fire() noexcept;
    };

    struct LostWrite {
        SenseData sense;
        std::optional<std::uint8_t> reported_by;
    };

    struct CopyPlacement {
        Lba source = 0;
        Lba destination = 0;
    };

    [[nodiscard]] std::optional<InjectionRule> take_matching_injection(
        std::uint8_t opcode, std::optional<Lba> command_lba) noexcept;
    [[nodiscard]] std::optional<SenseData> take_lost_write_report(std::uint8_t opcode) noexcept;

    [[nodiscard]] CommandOutcome dispatch(std::uint8_t opcode, std::span<const std::byte> cdb,
                                          DataBuffer& data);
    [[nodiscard]] CommandOutcome execute_read_capacity(DataBuffer& data) const;
    [[nodiscard]] CommandOutcome execute_read10(std::span<const std::byte> cdb,
                                                DataBuffer& data) const;
    [[nodiscard]] CommandOutcome execute_get_configuration(std::span<const std::byte> cdb,
                                                           DataBuffer& data) const;
    [[nodiscard]] CommandOutcome execute_read_disc_information(std::span<const std::byte> cdb,
                                                               DataBuffer& data) const;
    [[nodiscard]] CommandOutcome execute_read_track_information(std::span<const std::byte> cdb,
                                                                DataBuffer& data) const;
    [[nodiscard]] static CommandOutcome execute_start_stop_unit(std::span<const std::byte> cdb);
    [[nodiscard]] static CommandOutcome execute_prevent_allow(std::span<const std::byte> cdb);
    [[nodiscard]] CommandOutcome execute_write12(std::span<const std::byte> cdb, const DataBuffer& data);
    [[nodiscard]] CommandOutcome execute_synchronize_cache(std::span<const std::byte> cdb);
    [[nodiscard]] CommandOutcome execute_reserve_track(std::span<const std::byte> cdb);
    [[nodiscard]] bool record_media_state();
    [[nodiscard]] CommandOutcome execute_format_unit(std::span<const std::byte> cdb, const DataBuffer& data);
    [[nodiscard]] CommandOutcome execute_request_sense(std::span<const std::byte> cdb, DataBuffer& data);
    [[nodiscard]] CommandOutcome execute_read_format_capacities(std::span<const std::byte> cdb,
                                                                DataBuffer& data) const;
    [[nodiscard]] bool complete_format();
    [[nodiscard]] bool needs_format() const noexcept;
    [[nodiscard]] std::byte capacity_descriptor_type() const noexcept;
    [[nodiscard]] bool has_closed_session() const noexcept;
    [[nodiscard]] bool is_bd_write_current() const noexcept;
    [[nodiscard]] bool accepts_streaming() const noexcept;
    [[nodiscard]] bool refuses_streaming(std::span<const std::byte> cdb) const noexcept;
    [[nodiscard]] bool refuses_vnr(std::span<const std::byte> cdb) const noexcept;

    [[nodiscard]] std::optional<std::size_t> appendable_track(Lba lba,
                                                              std::uint32_t block_count) const noexcept;
    void stop_after_accepted_write();
    void keep_unsynced(Lba lba, std::uint32_t block_count);
    void lose_unsynced();
    [[nodiscard]] bool record_write(const std::optional<std::vector<CopyPlacement>>& copies, Lba lba,
                                    std::span<const std::byte> data);
    [[nodiscard]] bool accept_bd_r_write(Lba lba, std::uint32_t block_count,
                                         std::optional<std::vector<CopyPlacement>>& copies);
    [[nodiscard]] std::optional<std::vector<CopyPlacement>> copy_positions(
        Lba lba, std::uint32_t block_count) const;
    [[nodiscard]] static std::optional<std::vector<CopyPlacement>> place_copies(
        std::span<const TrackProfile> tracks, std::size_t from, Lba lba, std::uint32_t block_count);
    [[nodiscard]] bool overwrite(std::span<const CopyPlacement> copies, Lba lba,
                                 std::span<const std::byte> data);
    [[nodiscard]] bool record_copy(const CopyPlacement& placement);
    [[nodiscard]] bool record(const BufferedExtent& extent, std::span<const BufferedExtent> waiting);
    static void advance_next_writable(TrackProfile& track, Lba next) noexcept;
    [[nodiscard]] bool is_sequential() const noexcept;

    [[nodiscard]] MediaProfile media_to_record(std::span<const BufferedExtent> waiting) const;
    static void rewind_next_writable(MediaProfile& media, Lba lba) noexcept;
    [[nodiscard]] bool is_unrecorded(Lba lba) const noexcept;
    [[nodiscard]] static bool is_unrecorded_in_track(const TrackProfile& track, Lba lba) noexcept;
    [[nodiscard]] bool touches_unrecorded(Lba lba, std::uint32_t block_count) const noexcept;
    void clear_unrecorded(Lba lba, std::span<std::byte> buffer) const noexcept;

    [[nodiscard]] TrackProfile track_profile(std::uint32_t track) const noexcept;

    [[nodiscard]] std::uint64_t total_blocks() const noexcept;

    ImageBuffer                  image_;
    Config                        config_;
    UnsyncedLoss                  unsynced_loss_ = UnsyncedLoss::kNone;
    std::map<Lba, std::vector<std::byte>> unsynced_;  // 同期していない ECC ブロックの、書く前の中身
    std::uint64_t                 accepted_writes_ = 0;  // 受け付けた WRITE(12) の数（kill_after_writes に使う）
    std::vector<InjectionState>   rules_;
    std::optional<LostWrite>      lost_write_;
    DriveWriteBuffer              write_buffer_;
    std::unique_ptr<RecordSink>   record_sink_;
    DriveFormatter                formatter_;
    std::vector<Lba>              streamed_writes_;
    std::vector<Lba>              vnr_writes_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `InjectionRule::matches` | `public` | `command_opcode`: 実行しようとしているCDBのオペコード。`command_lba`: READ(10)・WRITE(12)の開始LBA（他のコマンドでは`std::nullopt`） | 規則の対象になるコマンドかどうか（発火回数は見ない） | 失敗しない |
| `ImageOpticalDevice()`（コンストラクタ、1引数） | `public explicit` | `image`: イメージのバイト列 | 既定の`Config`で構築する。バイト列は`ImageBuffer`へコピーする | `ImageBuffer`を確保できなければ 0 ブロックのデバイスになる |
| `ImageOpticalDevice()`（コンストラクタ、2引数） | `public` | 上記に加え`config`: 転送上限・メディア状態・物理フォーマットの模擬の設定（ムーブして持つ） | - | 同上 |
| `ImageOpticalDevice()`（コンストラクタ、`ImageBuffer`） | `public` | `image`: イメージ（ムーブして持つ）。`config`: 同上 | - | - |
| `ImageOpticalDevice()`（コンストラクタ、大きさ） | `public` | `total_blocks`: ブロックの数。`config`: 同上 | その大きさのゼロの`ImageBuffer`で構築する | `ImageBuffer`を確保できなければ 0 ブロックのデバイスになる |
| `execute` | `public override` | `OpticalDevice::execute`と同じ | 失わせた書き込みを報告する番なら（`take_lost_write_report()`）そのセンス、規則に一致すれば注入したエラー（`loses_write`なら、記録せずに GOOD を返し、報告するセンスを`lost_write_`に入れる）、それ以外は`dispatch()`の結果 | - |
| `capabilities` | `public override` | なし | `config_.max_transfer_blocks`を持つ`DeviceCapabilities` | 実装依存 |
| `add_injection_rule` | `public` | `rule`: 追加する規則 | なし | 規則は追加順に評価し、最初に発火したものを返す |
| `attach_record_sink` | `public` | `sink`: 記録した範囲を渡す先（所有を移す） | なし。以後の`record()`が記録のたびに`sink`へ渡す | - |
| `streamed_writes` | `public` | なし | 受け付けた、Streaming を 1 にした`WRITE(12)`の開始 LBA（受け付けた順）。テストが、どのコマンドに Streaming が立ったかを読む | 失敗しない |
| `vnr_writes` | `public` | なし | 受け付けた、VNR を 1 にし Streaming を 0 にした`WRITE(12)`の開始 LBA（受け付けた順）。テストが、どのコマンドに VNR が立ったかを読む | 失敗しない |
| `inject_read_error` | `public` | `lba`: 対象LBA。`sense`: 返すセンス | なし | 「特定のLBAのREAD(10)を1回だけ失敗させる」糖衣（`add_injection_rule`を1回呼ぶのと同じ） |
| `set_unsynced_loss` | `public` | `loss`: 失うもの | なし（`void`）。`kill_after_writes`で止めるときに、最後の`SYNCHRONIZE CACHE`の後に書いた ECC ブロックのうち、番号が奇数か偶数のものを失うようにする（ドライブのキャッシュの内容の一部が失われた状態を作る） | 失敗しない |
| `InjectionState::should_fire` | `private` | なし | `skip_count`を消化した後、`fire_count`の範囲内かどうか。`fire_count`が 0 なら、消化した後は常に`true` | 失敗しない |
| `take_matching_injection` | `private` | `opcode`/`command_lba`: 照合対象 | 一致し発火すべき規則があれば、その規則 | 失敗しない |
| `take_lost_write_report` | `private` | `opcode`: 実行しようとしているコマンド | `lost_write_`があり、`reported_by`が無いか`opcode`と同じなら、そのセンス。`lost_write_`を空にする | 無ければ`std::nullopt` |
| `dispatch` | `private` | `opcode`: オペコード。`cdb`/`data`: 発行内容 | オペコードに応じた`execute_*`へ振り分けた結果（WRITE(12)・SYNCHRONIZE CACHE・RESERVE TRACK・FORMAT UNIT・REQUEST SENSE・READ FORMAT CAPACITIES を含む）。TEST UNIT READY は GOOD。物理フォーマットの間は、下の「物理フォーマットの模擬」のとおり 2/04/04 を返す | 未対応オペコードは失敗を表す`CommandOutcome` |
| `execute_start_stop_unit` | `private static` | `cdb`: 発行された CDB | `START STOP UNIT` を受け付けた GOOD。トレイや回転の状態は持たないため、Start・LoEj の値で応答を変えない | CDB が 6 バイトに満たなければ SK=5 / ASC=24h |
| `execute_prevent_allow` | `private static` | `cdb`: 発行された CDB | PREVENT ALLOW MEDIUM REMOVAL を受け付けた GOOD。抑止の状態は持たないため、Prevent の値で応答を変えない | CDB が 6 バイトに満たなければ SK=5 / ASC=24h |
| `execute_read_capacity`〜`execute_read_track_information` | `private` | `cdb`/`data`: 発行内容 | `media`（`MediaProfile`）から組み立てた応答。GET CONFIGURATIONは、RT = 10b で Starting Feature Number が POW 機能（0038h）のときは`pow_feature`があればその Current を持つ Feature Descriptor を、Removable Medium（0003h）のときは`removable_medium_load`があれば Current = 1 で 4 バイト目の bit 4（Load）にその値を入れた Feature Descriptor を、BD Write（0041h）のときは`is_bd_write_current()`の Current を持つ Feature Descriptor（4 バイト目の bit 0 に`bd_write_svnr`を入れる）を、Real Time Streaming（0107h）のときは`real_time_streaming`があればその`current`を Current に、`stream_writing`を 4 バイト目の bit 0（SW）に入れた Feature Descriptor を付け、それ以外は Feature Header だけを返す。READ DISC INFORMATIONの最終トラック番号は`tracks`があればその数、無ければ`last_track`で、byte 2 の bit 3-2 に`last_session_state`を書く。READ CAPACITYは`capacity_blocks`があればそれを、無ければイメージの大きさを総ブロック数とする（READ(10) の範囲はイメージの大きさのまま。総ブロック数より後ろを読めるドライブを模擬する）。READ TRACK INFORMATIONは`track_profile()`の値（Free Blocks を含む）を返す | 要求が短すぎる等の形式不備を表す`CommandOutcome` |
| `execute_write12` | `private` | `cdb`/`data`: 発行内容 | `config_.write_delay`だけ眠ってから、下の「書き込みの模擬」の順に判定して受け付け、Streaming が 1 なら開始 LBA を`streamed_writes_`に、VNR が 1 で Streaming が 0 なら`vnr_writes_`に積み、`keep_unsynced()`で書く前の中身を控えてから`record_write()`で記録し、`stop_after_accepted_write()`を呼んだ GOOD。転送長 0 は何もせず GOOD | 判定で当たったセンスの CHECK CONDITION。`record_write()`が`false`なら SK=3 / ASC=0Ch（WRITE ERROR） |
| `stop_after_accepted_write` | `private` | なし | なし（`void`）。`accepted_writes_`を 1 足し、`kill_after_writes`に達したら、ドライブのバッファに残る分も記録してイメージファイルへ書き戻し、`lose_unsynced()`した後に`config_.raise_signal(SIGKILL)`でプロセスを止める（E2E テストが異常終了を作る。テスト用のプログラムだけが使う。プロセスが止まってもドライブは受け取った記録を終えるので、バッファの分も書き戻す） | 失敗しない |
| `keep_unsynced` | `private` | `lba`/`block_count`: `WRITE(12)`の範囲 | なし（`void`）。`unsynced_loss_`が`kNone`でなければ、範囲に重なる ECC ブロックの書く前の中身を`unsynced_`に控える（控えてあるものはそのまま） | 失敗しない（確保の失敗を除く） |
| `lose_unsynced` | `private` | なし | なし（`void`）。`unsynced_`のうち`unsynced_loss_`に合う ECC ブロックを、書く前の中身に戻す | 失敗しない |
| `execute_synchronize_cache` | `private` | `cdb`: 発行された CDB | `config_.write_delay`だけ眠ってから、`write_buffer_.drain()`が返した範囲があれば`record()`し、`unsynced_`を空にした GOOD | CDB が 10 バイトに満たなければ SK=5 / ASC=24h。`record()`が`false`なら SK=3 / ASC=0Ch |
| `execute_reserve_track` | `private` | `cdb`: 発行内容 | 含むトラックを`lba`で 2 つに分け、前の Free Blocks は`advance_next_writable()`で決め直し（NWA で分けると前は NWA_V を落として閉じる。実ドライブで確かめた動き）、後ろは NWA = `lba`で未記録とし、`record_media_state()`で状態を残す | CDB が 10 バイトに満たない、記録順の BD-R でない、ARSV が 0 は INVALID FIELD IN CDB。範囲外は LOGICAL BLOCK ADDRESS OUT OF RANGE。`can_split()`を満たすトラックが無ければ INVALID FIELD IN CDB。状態を残せなければ書き込みエラー |
| `can_split` | `-`（匿名名前空間） | `track`: トラック。`lba`: 位置 | `lba`がトラックの中でその先頭でなく、クラスタ境界で、後ろが 32 ブロック以上あり、トラックが開いていて、NWA 以降なら真 | 失敗しない |
| `record_media_state` | `private` | なし | `record_sink_`へ`media_to_record({})`を渡す。`record_sink_`が無ければ何もせず真 | 渡せなければ偽 |
| `execute_format_unit` | `private` | `cdb`/`data`: 発行内容 | 下の「物理フォーマットの模擬」の順に判定して受け付け、`formatter_.start(config_.format_polls, config_.format_failure)`した GOOD | 判定で当たったセンスの CHECK CONDITION |
| `execute_request_sense` | `private` | `cdb`/`data`: 発行内容 | `formatter_.poll()`の結果から組み立てた固定形式センス（18 バイト）を Allocation Length まで返した GOOD。フォーマット中でなければ 0/00/00、フォーマット中なら 2/04/04 と SKSV・Progress Indication、終わったら`complete_format()`の後に 0/00/00（`complete_format()`が`false`なら 3/0C/00）、失敗で終わったら`format_failure` | CDB が 6 バイトに満たない、または転送先が Allocation Length と 18 の小さい方に足りなければ SK=5 / ASC=24h |
| `execute_read_format_capacities` | `private` | `cdb`/`data`: 発行内容 | Capacity List Length 8 と Current/Maximum Capacity Descriptor（Number of Blocks は`capacity_blocks`があればそれ、無ければイメージの大きさ。Descriptor Type は`capacity_descriptor_type()`。Block Length/Spare Area Size は 0） | `transfer_length()`が`std::nullopt`なら SK=5 / ASC=24h |
| `complete_format` | `private` | なし | 成功なら`true`。BD-R なら Disc Status を 1（Incomplete）にし、POW 機能を current にし（`pow_feature`を真）、`tracks`をトラック 1（開始 0、大きさはイメージ全体、NWA 0 で有効、Free Blocks は大きさ）の 1 本に置き換え、未記録をトラックから判定してゼロとして読む（SRM+POW）。BD-RE なら Disc Status を 2（Finalized）、State of Last Session を 3（Complete）にする。最後に`record_media_state()`で状態を残す | `record_sink_`が失敗したら`false` |
| `capacity_descriptor_type` | `private` | なし | READ FORMAT CAPACITIES の Descriptor Type。Disc Status が Empty（物理フォーマットしていない）なら 01b。BD-R でなければ 10b。BD-R なら、`pow_feature`が真（SRM+POW）か`has_closed_session()`なら 10b、それ以外は 11b（クローズドセッションが無く記録のある SRM-POW） | 失敗しない |
| `is_bd_write_current` | `private` | なし | BD Write Feature の Current。`bd_write_feature`があればその値。無ければ、BD-RE は Disc Status が Empty でないとき、BD-R SRM は`pow_feature`が真（SRM+POW）で Disc Status が Incomplete のとき`true`。ほかの Current Profile では`false` | 失敗しない |
| `accepts_streaming` | `private` | なし | `real_time_streaming`があり、`current`と`stream_writing`がどちらも真なら`true` | 失敗しない |
| `refuses_streaming` | `private` | `cdb`: WRITE(12) の CDB（12 バイト以上） | `is_streaming(cdb)`で、FUA（バイト 1 の bit 3）が 1 か`accepts_streaming()`が偽なら`true`（「書き込みの模擬」の順 2） | 失敗しない |
| `refuses_vnr` | `private` | `cdb`: WRITE(12) の CDB（12 バイト以上） | VNR（バイト 10 の bit 6）が 1 で Streaming（bit 7）が 0 のとき、`bd_write_svnr`が偽か`is_bd_write_current()`が偽なら`true`（「書き込みの模擬」の順 2） | 失敗しない |
| `is_vnr` | `-`（匿名名前空間） | `cdb`: WRITE(12) の CDB（12 バイト以上） | バイト 10 の bit 6（VNR）が 1 で、`is_streaming(cdb)`が偽なら`true` | 失敗しない |
| `is_streaming` | `-`（匿名名前空間） | `cdb`: WRITE(12) の CDB（12 バイト以上） | バイト 10 の bit 7（Streaming）が 1 なら`true` | 失敗しない |
| `has_closed_session` | `private` | なし | クローズドセッションがあれば`true`。`last_session_state`が 3（Complete）か、`tracks`の session 番号の最小が最大より小さいとき | 失敗しない |
| `needs_format` | `private` | なし | Current Profile が BD-RE で、Disc Status が Empty（物理フォーマットしていない）なら`true`。`execute_read10()`は CDB の長さを確かめた次に、`execute_write12()`は「書き込みの模擬」の順 7 で使う | 失敗しない |
| `record_write` | `private` | `copies`: 上書きとして受け付けたときのコピーの置き方。`lba`/`data`: 受け付けた範囲 | `copies`があれば`overwrite()`の結果。なければ`write_buffer_.accept()`が返した範囲を順に`record()`して、すべて成功なら`true` | `overwrite()`または`record()`が`false`なら、それ以降の範囲を記録せず`false` |
| `accept_bd_r_write` | `private` | `lba`/`block_count`: 書こうとしている範囲。`copies`: 上書きとして受け付けたときにコピーの置き方を書く | 追記（`appendable_track()`）なら、そのトラックの NWA を転送長だけ進めて`true`。追記でなければ`copy_positions()`の結果を`copies`に書き、上書きできれば`true` | 追記も上書きもできなければ`false`（「書き込みの模擬」の順 8） |
| `copy_positions` | `private` | `lba`/`block_count`: 書こうとしている範囲 | `pow_feature`が真で、範囲に`is_unrecorded()`のブロックが無く、`lba`を含むトラックがあれば、そのトラックの添字から`place_copies()`で決めたコピーの置き方 | 当たらないか、`place_copies()`が値を返さなければ`std::nullopt` |
| `place_copies` | `private static` | `tracks`: トラックの一覧。`from`: 上書きする範囲の先頭を含むトラックの添字。`lba`/`block_count`: 上書きする範囲 | 範囲が含む ECC ブロックごとの`CopyPlacement`の列。各トラックの次の位置を NWA を ECC ブロックの境界へ切り上げた値にし、`from`から後ろへ巡回して 1 周だけ見る。`has_copy_room()`が真の間、範囲の次の ECC ブロックをそのトラックの位置に置いて 32 ブロック進め、範囲の ECC ブロックをすべて置いたら止める | 1 周で置き切れなければ`std::nullopt` |
| `overwrite` | `private` | `copies`: コピーの置き方。`lba`/`data`: 上書きする範囲 | 下の「SRM+POW の BD-R の上書きの模擬」の手順で完了させたとき`true` | `record()`または`record_sink_`が失敗したら`false` |
| `record_copy` | `private` | `placement`: コピーの置き方 1 つ | イメージの`source`からの 1 ECC ブロックを`destination`へ`record()`した結果。`overwrite()`が`copies`の要素ごとに呼ぶ | `record()`が`false`なら`false` |
| `has_copy_room` | `-`（匿名名前空間） | `track`: トラック。`next`: そのトラックに次のコピーを置く位置 | トラックの NWA が有効で、`next`から 32 ブロックを置いてもトラックの終わりを超えないとき`true` | 失敗しない |
| `appendable_track` | `private` | `lba`/`block_count`: 書こうとしている範囲 | `tracks`のうち、NWA が有効で`lba`に一致し、`lba + block_count`がトラックの終わりを超えないトラックの添字 | 無ければ`std::nullopt` |
| `record` | `private` | `extent`: ドライブがメディアへ記録する範囲。`waiting`: 同じコマンドで`extent`の後に記録する範囲 | 成功なら`true`。範囲をイメージへ写す。BD-R なら範囲の終わりから次の ECC ブロックの境界（イメージの終わりがそれより前ならイメージの終わり）までをゼロで埋め、範囲の開始位置を含むトラックの LRA を埋めた後の終わりの 1 つ前にして LRA_V を立て、`advance_next_writable()`で NWA を埋めた後の終わりへ進める。BD-RE は ECC ブロックの残りの内容をそのまま残す。どちらも、`unrecorded_start`が記録した範囲（埋めた分を含む）の中にあれば、その終わりへ進める。最後に、`record_sink_`があれば記録した範囲（埋めた分を含む）と`media_to_record(waiting)`の状態を渡す | `record_sink_`が失敗したら`false` |
| `advance_next_writable` | `private static` | `track`: NWA を進めるトラック / `next`: 進め先 | なし（`void`）。NWA が`next`より前なら`next`へ進め、Free Blocks を「トラックの終わり − NWA」にする。NWA がトラックの終わりに達したら NWA_V を落とす（書けないトラックは NWA を持たない）。Free Blocks を NWA に合わせるのは、空きを Free Blocks から求める`count_free_blocks()`が、書いた後も書く前の空きを返さないためである | 失敗しない |
| `is_sequential` | `private` | なし | Current Profile が BD-R SRM（`kProfileBdRSequential`）なら`true` | 失敗しない |
| `track_profile` | `private` | `track`: トラック番号 | `tracks`が空なら、どの番号にも`MediaProfile`の 1 トラックの値（セッション 1、`track_size`が 0 ならイメージ全体の大きさ）。`tracks`があれば`track`番目の値、範囲外（0 またはトラック数超）なら既定値の`TrackProfile`（開始位置・大きさ 0、有効ビットなし） | 失敗しない |
| `media_to_record` | `private` | `waiting`: `write_buffer_.accept()`が返したが、まだ`record()`していない範囲 | `RecordSink`へ渡す状態。`config_.media`のコピーで、BD-R なら`waiting`の各範囲の開始位置と`write_buffer_.pending_start()`について`rewind_next_writable()`を呼ぶ（まだ記録していない範囲は、開き直したときに失われているため）。BD-RE はトラックの NWA を進めないため、コピーをそのまま返す | 失敗しない |
| `rewind_next_writable` | `private static` | `media`: 書き換える状態。`lba`: まだ記録していない範囲の開始位置 | なし（`void`）。`lba`を含むトラックの NWA を、今の NWA と`lba`の小さい方にし、NWA_V を立てる | 失敗しない |
| `is_unrecorded` | `private` | `lba`: 判定する位置 | `unrecorded_from_tracks`が偽なら、`unrecorded_start`があり`lba`がそれ以上のとき`true`。真なら、`lba`を含むトラックの`is_unrecorded_in_track()`。どのトラックにも入らなければ`false` | 失敗しない |
| `is_unrecorded_in_track` | `private static` | `track`: `lba`を含むトラック。`lba`: 判定する位置 | LRA が有効なら`lba`が LRA より後ろのとき、LRA が無効で NWA が有効なら`lba`が NWA 以上のとき`true`。どちらも無効なら`false` | 失敗しない |
| `touches_unrecorded` | `private` | `lba`/`block_count`: 調べる範囲 | 範囲に`is_unrecorded()`のブロックがあれば`true` | 失敗しない |
| `clear_unrecorded` | `private` | `lba`: `buffer`の先頭のブロックの位置。`buffer`: 読んだブロック列 | なし（`void`）。`is_unrecorded()`のブロックをゼロで埋める | 失敗しない |
| `total_blocks` | `private` | なし | イメージ全体のブロック数 | 失敗しない |
| `transfer_length` | `-`（匿名名前空間） | `cdb`: 発行された CDB。`data`: 転送先。`response_size`: 応答の全長 | CDB のアロケーション長（バイト 7-8）と`response_size`の小さい方 | CDB が短い、または転送先がその長さに足りなければ`std::nullopt` |
| `make_good` | `-`（匿名名前空間） | `transferred`: 転送したバイト数 | GOOD ステータスの`CommandOutcome` | 失敗しない |
| `put_feature_descriptor` | `-`（匿名名前空間） | `response`: GET CONFIGURATION の応答の書き込み先。`feature`: Feature Code。`current`: Current ビット。`flags`: 4 バイト目 | なし（`void`）。Feature Header の直後に 8 バイトの Feature Descriptor（Feature Code・Current・Additional Length 4・4 バイト目）を書く | 失敗しない |
| `make_check_condition` | `-`（匿名名前空間） | `sense`: 返すセンス | CHECK CONDITION とそのセンスを持つ`CommandOutcome`（転送 0） | 失敗しない |
| `make_illegal_request` | `-`（匿名名前空間） | `asc`: 返す ASC | センスキー ILLEGAL REQUEST と`asc`の CHECK CONDITION | 失敗しない |
| `make_not_ready_format_in_progress` | `-`（匿名名前空間） | なし | 2/04/04（LOGICAL UNIT NOT READY, FORMAT IN PROGRESS）の CHECK CONDITION | 失敗しない |
| `put_fixed_sense` | `-`（匿名名前空間） | `sense`: 書き込み先（18 バイト）。`value`: 書くセンス。`progress`: Progress Indication | なし（`void`）。固定形式センス（Response Code 70h、Additional Sense Length 10）を書き、`progress`があれば SKSV を立ててバイト 16-17 に書く | 失敗しない |
| `has_supported_format_parameters` | `-`（匿名名前空間） | `parameters`: FORMAT UNIT のパラメータリスト（12 バイト以上） | Immed が 1、Format Descriptor Length が 8、Format Type が 00h のすべてを満たせば`true` | 失敗しない |
| `make_write_error` | `-`（匿名名前空間） | なし | センスキー MEDIUM ERROR・ASC 0Ch（WRITE ERROR）の CHECK CONDITION | 失敗しない |
| `command_lba` | `-`（匿名名前空間） | `cdb`: 発行された CDB | READ(10)・WRITE(12) の CDB なら開始 LBA（どちらもバイト 2-5）。注入規則の照合に使う | どちらでもないか CDB が短ければ`std::nullopt` |
| `track_contains` | `-`（匿名名前空間） | `track`: トラック。`lba`: 位置 | `lba`がトラックの開始位置以上で終わりより前なら`true` | 失敗しない |
| `round_up_to_ecc_block` | `-`（匿名名前空間） | `lba`: 範囲の終わり | `lba` 以上で最も近い ECC ブロックの境界（`kLogicalBlocksPerEccBlock` の倍数） | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `image_` | `private` | 保持しているイメージ（「ImageBuffer」） |
| `config_` | `private` | 転送上限・メディア状態（`MediaProfile`）・物理フォーマットの模擬の設定（`format_polls`・`format_failure`）・記録の待ち時間（`write_delay`）・止める回数（`kill_after_writes`）・シグナルを送る関数（`raise_signal`） |
| `accepted_writes_` | `private` | 受け付けた`WRITE(12)`の数（`kill_after_writes`と比べる。`stop_after_accepted_write()`が数える） |
| `unsynced_loss_` / `unsynced_` | `private` | 止めるときに失うものと、最後の`SYNCHRONIZE CACHE`の後に書いた ECC ブロックの、書く前の中身（ECC ブロックの先頭の LBA から） |
| `rules_` | `private` | 登録済みのエラー注入規則と、各規則の発火状況 |
| `lost_write_` | `private` | 失わせた`WRITE(12)`について、後のコマンドで返すセンスと、返すコマンド（`LostWrite`） |
| `write_buffer_` | `private` | 受け付けたがまだメディアへ記録していない書き込み（「DriveWriteBuffer」） |
| `formatter_` | `private` | 物理フォーマットの進み方（「DriveFormatter」） |
| `streamed_writes_` | `private` | 受け付けた、Streaming を 1 にした`WRITE(12)`の開始 LBA |
| `vnr_writes_` | `private` | 受け付けた、VNR を 1 にし Streaming を 0 にした`WRITE(12)`の開始 LBA |
| `record_sink_` | `private` | 記録した範囲を渡す先。無ければ渡さない（書き込みで開いたときだけ`ImageFileWriter`を持つ） |
| `CopyPlacement::source` / `destination` | `private` | 上書きした ECC ブロックの先頭 LBA と、そのコピーを記録する位置 |

**依存関係**: `OpticalDevice`（基底） / `ImageBuffer` / `DriveWriteBuffer` / `DriveFormatter` / `RecordSink`

**設計上の要点**:
- **書き込みの模擬**: `WRITE(12)` は次の順に判定し、最初に当たったセンスで失敗させる

  | 順 | 条件 | センス |
  |---|---|---|
  | 1 | CDB が 12 バイトに満たない | 5/24/00 |
  | 2 | `refuses_streaming()`（Streaming が 1 で、FUA が 1 か、`accepts_streaming()`が偽）、または`refuses_vnr()`（VNR が 1 で Streaming が 0 で、`bd_write_svnr`が偽か BD Write Feature が Current でない） | 5/24/00 |
  | 3 | 転送長が 0 | （何もせず GOOD） |
  | 4 | `lba + 転送長`がイメージの大きさを超える | 5/21/00 |
  | 5 | 転送元バッファが転送長に足りない | 5/24/00 |
  | 6 | Current Profile が BD-R SRM でも BD-RE（`kProfileBdRe`）でもない | 5/30/05（書けない媒体） |
  | 7 | `needs_format()`（物理フォーマットしていない BD-RE） | 5/30/10 |
  | 8 | BD-R で、追記（`appendable_track()`）も上書き（`copy_positions()`）もできない | 5/21/02 |

  BD-R への追記として受け付けた書き込みは`write_buffer_`へ入れ、そのトラックの NWA を転送長だけ進める（BD-RE も`write_buffer_`へ入れる）。NWA がトラックの終わりに達したトラックは NWA_V を落とす。
  メディアへの記録は、`DriveWriteBuffer`が返した範囲と BD-R の上書きのコピーを`record()`が行い（イメージと LRA の更新）、上書きした範囲を`overwrite()`がイメージへ写す。
  記録していないデータは LRA に含めず、読み出しても返さない。LRA を取り直さずに読む誤りをテストで見つけられるようにするためである
- **SRM+POW の BD-R の上書きの模擬**: NWA への追記（`appendable_track()`）に当たらない書き込みだけを、上書きとして判定する。
  POW 機能が current（`pow_feature`が真）で、範囲に未記録のブロックが無く、範囲の先頭を含むトラックがあり、コピーの位置がすべて決まる書き込みは、`DriveWriteBuffer`を通さず受け付けた時点で完了させる。
  SRM+POW の媒体は、上書きを、ドライブが追記と置き換え表の更新で行い、置き換え先をドライブが決めるためである。
  手順は、バッファに溜まった範囲を`record()`で記録し、書き込んだ範囲をイメージへ写して`record_sink_`があればその範囲と`media_to_record({})`を渡し、`copies`の要素ごとに、写した後の`source`からの ECC ブロックを`destination`へ`record()`で記録する（`record()`が位置を含むトラックの NWA を 32 ブロック進め、LRA を NWA の 1 つ前にする）。
  ECC ブロックの一部だけを書いたときの残りは BD-RE と同じく保つ。コピーの位置は、ECC ブロックごとに、範囲の先頭を含むトラックから後ろへ巡回して（最後のトラックの次は先頭）、NWA を ECC ブロックの境界へ切り上げた位置から 32 ブロックを置ける最初のトラックにする（`place_copies()`）。閉じたトラック・NWA で分割した前側のトラックは置ける空きが無いので選ばれない。実ドライブで 1 ECC ブロックずつ上書きして確かめた選び方（functional-design-disc-layout.md「上書きのコピーの記録先」）に合わせたものである。どのトラックにも置けなければ受け付けない。
  上書きの前の NWA の位置は記録済みになるので、そこへの書き込みも上書きになる。元の NWA の位置を読むと、コピーが返る。
  範囲が複数のトラックにまたがるかは見ない
- **記録の待ち時間（`write_delay`）**: `WRITE(12)`と`SYNCHRONIZE CACHE`を、実行する前に`write_delay`だけ眠らせる（既定 0 で眠らない）。
  記録に時間がかかる状態をテストで作るためである。
  眠る間は`DeviceSession`のロックを持ったままになる。実ドライブも記録の間は次のコマンドを受けないので、それを模擬する
- **シグナルを送る関数（`raise_signal`）を差し替えられるようにする**。`SIGKILL`で止まったプロセスは構造カバレッジの計測データを書き出せないため、
  単体テストは、渡されたシグナルを覚えて戻る関数に替えて、止める処理を確かめる。
  `raise(3)`を呼ぶだけの関数を`src/`に作らず関数ポインタにするのは、その関数も同じ理由で計測に入らないためである
- **書き込み後ベリファイは模擬しない**。Streaming を立てたかは`streamed_writes()`で、VNR を立てたかは`vnr_writes()`で読める。
  `is_bd_write_current()` は、SRM-POW の BD-R で Current になることを模擬しない。
  rurifs が記録する BD-R は SRM+POW だけである
- **未記録の判定**: `unrecorded_from_tracks`が真なら、トラックごとに LRA・NWA から判定する（`is_unrecorded_in_track()`）。
  LRA・NWA・どちらも無効のときの扱いは、ブロック層が記録済みの範囲を求める規則（`recorded_track_of`）に合わせる。
  ただしブロック層は LRA を ECC ブロックの境目へ切り上げ、仮想ディスクは LRA のすぐ後ろから未記録とする。`record()`が作る状態では LRA が常に ECC ブロックの境目の 1 つ前なので、両者の結果は一致する。
  偽なら`unrecorded_start`から後ろを未記録とする。トラックを宣言する読み出しのテストは、READ TRACK INFORMATION の応答を作るために LRA を宣言してその後ろも読むため、既定は偽にする。
  READ(10) はブロックごとに判定し、未記録のブロックが 1 つでもあれば Blank Check、ゼロとして読む媒体なら未記録のブロックだけをゼロにする
- **記録の書き戻し**: `record()`は記録した範囲を`record_sink_`へ渡す。渡せなければ WRITE ERROR（3/0C/00）を返し、それ以降の範囲を記録しない。
  ファイルへの書き込みは`ImageFileWriter`が持ち、本クラスはファイルを知らない
- **BD-R と BD-RE で、記録する範囲の後ろの扱いが違う**。BD-R の追記は部分 ECC ブロックの残りをゼロで埋めて確定する（PRD F-25）。
  BD-RE は、ドライブが ECC ブロックを読み出してから書き直すことを模擬し、残りの内容を保つ
- **BD-R の書き込みは`tracks`を宣言したイメージに限る**。`tracks`が空のときの 1 トラックの値は、どのトラック番号にも
  同じ値を返す読み出しの模擬であり、追記で進める位置を 1 つに決められないためである
- **BD-R の書き込みを模擬するトラックは、開始位置と大きさを ECC ブロックの整数倍で宣言する**。BD-R のトラックは ECC ブロックの並びであり、
  `record()`はゼロ埋めがトラックの終わりを越えない前提で、範囲の開始位置を含むトラックだけを更新する。`MediaProfile`の他の値と同じく、構築時には検証しない
- **物理フォーマットの模擬**: `FORMAT UNIT` は次の順に判定し、最初に当たったセンスで失敗させる

  | 順 | 条件 | センス |
  |---|---|---|
  | 1 | CDB が 6 バイトに満たない、またはバイト 1 が 11h（FmtData=1・CmpList=0・Format Code=001b）でない | 5/24/00 |
  | 2 | パラメータリストが 12 バイトに満たない | 5/24/00 |
  | 3 | Immed が 0、Format Descriptor Length が 8 でない、または Format Type が 00h でない | 5/26/00 |
  | 4 | Current Profile が BD-R SRM でも BD-RE でもない | 5/30/05（書けない媒体は WRITE(12) と同じセンスで失敗させる） |
  | 5 | BD-R SRM で、Disc Status が Empty でない | 5/30/06（BD-R は記録した時点で記録モードが決まり、変えられないため） |

  仮想ディスクは rurifs が発行する形（Immed=1 の Full Format）だけを受け付ける。受け付けた後は`format_polls`回の REQUEST SENSE に進捗を返し、その次の REQUEST SENSE で終える。
  終えるまでは、REQUEST SENSE と GET CONFIGURATION 以外のコマンドに 2/04/04 を返す（仮想ディスクは INQUIRY と GET EVENT STATUS NOTIFICATION に対応しない）。
  進捗を時刻でなく回数で進めるのは、テストが時刻に左右されないようにするためである。
  物理フォーマットしていないかは Disc Status が Empty かで決める。
  物理フォーマットしていない BD-RE への READ(10)・WRITE(12) は 5/30/10（MEDIUM NOT FORMATTED）で失敗させる。BD-RE は物理フォーマットするまで読み書きできないためである
- 注入規則の照合は`dispatch()`より前に行う。注入で失敗した`WRITE(12)`はバッファへ入らず、
  失敗した`SYNCHRONIZE CACHE`は溜まった分を記録しない
- `loses_write`の規則に一致した`WRITE(12)`は、GOOD を返すが、バッファへ入れず、NWA も進めない。ドライブが GOOD を返した後で記録に失敗したことを模擬する。
  センスを返したコマンドは処理しない。`sense`の`is_deferred`を真にすれば Deferred Error、偽にすれば`SYNCHRONIZE CACHE`などがそのコマンド自身のエラーとして返す場合になる
- **`MediaProfile`は`current_profile`（GET CONFIGURATION由来）と`disc_status`（READ DISC
  INFORMATION由来）の組み合わせを検証しない**。実機でも両者は独立に壊れうるため、
  食い違う組み合わせも作れるままにする（`identify_media`が片方の失敗だけで
  もう片方の判定を止めないのと同じ理由。「MediaInfo / identify_media」設計上の要点参照）

## ImageBuffer

**説明**: 仮想ディスクのイメージの入れ物。匿名の`mmap`で確保したゼロのメモリを持ち、`munmap`で解放する。仮想ディスクのライブラリ`rurifs_virtual_disc`に属する。

**責務**: イメージのメモリの確保と解放。

```cpp
struct ImageUnmapper {
    std::size_t size = 0;
    void operator()(std::byte* data) const noexcept;
};

class ImageBuffer {
public:
    ImageBuffer() noexcept = default;
    explicit ImageBuffer(std::size_t size);

    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::span<std::byte> bytes() noexcept;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept;

private:
    std::unique_ptr<std::byte, ImageUnmapper> data_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ImageBuffer()`（既定コンストラクタ） | `public` | - | 空（大きさ 0） | - |
| `ImageBuffer()`（コンストラクタ） | `public explicit` | `size`: バイト数 | すべてゼロの`size`バイト | `size`が 0 か、確保できなければ空 |
| `size` | `public` | なし | バイト数。空（ムーブした後を含む）なら 0 | 失敗しない |
| `bytes` | `public` | なし | 全体の`std::span`。空なら空の`std::span` | 失敗しない |
| `ImageUnmapper::operator()` | `public` | `data`: 確保した先頭 | なし（`void`）。`munmap`で解放する | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `data_` | `private` | 確保したメモリ。削除子が大きさを持ち、`munmap`する |
| `ImageUnmapper::size` | `public` | 確保したバイト数 |

**依存関係**: なし

**設計上の要点**:
- **匿名の`mmap`で確保する**。OS は触ったページだけを割り当て、触っていない所をゼロとして見せる。書き込みのテストの仮想ディスクは約 1.1 GB で、`std::vector`のようにゼロで埋めると、テストごとに全ページに触って時間がかかるためである
- **確保の失敗は空で表す**。例外を使わないため（development-guidelines.md「エラーハンドリング」）。使う側が大きさで確かめる
- ムーブはでき、コピーはできない（`std::unique_ptr`）
- ASan は、このメモリの範囲外のアクセスと解放後のアクセスを報告しない。仮想ディスクはテスト用のコードで、テストする対象の検知は変わらないので問題にしない

## DriveWriteBuffer

**説明**: 仮想ディスク（`ImageOpticalDevice`）が模擬する、ドライブの内蔵バッファ。仮想ディスクのライブラリ`rurifs_virtual_disc`（テスト用でないプログラムはリンクしない。architecture.md A-25）に属する。書き込まれたデータを、
ECC ブロック分が揃う・`SYNCHRONIZE CACHE` を受ける・連続しない位置への書き込みを受ける、のいずれかまでメディアへ記録しない (PRD F-25)。
本クラスはこの規則だけを持ち、いつどの範囲を記録するかを返す。記録した範囲の後ろをどう扱うか（ゼロで埋めるか保つか）は
媒体で決まるため、呼び出し側（`ImageOpticalDevice::record()`）が決める。

**責務**: 受け付けた書き込みを溜め、メディアへ記録してよくなった範囲を返す。

```cpp
// メディアへ記録する、連続した範囲
struct BufferedExtent {
    Lba                    start = 0;
    std::vector<std::byte> data;   // 論理ブロックの整数倍
};

class DriveWriteBuffer {
public:
    [[nodiscard]] std::vector<BufferedExtent> accept(Lba lba, std::span<const std::byte> data);
    [[nodiscard]] std::optional<BufferedExtent> drain();
    [[nodiscard]] std::optional<Lba> pending_start() const noexcept;

private:
    [[nodiscard]] Lba pending_end() const noexcept;
    [[nodiscard]] BufferedExtent take_all();
    [[nodiscard]] std::optional<BufferedExtent> take_complete_ecc_blocks();

    Lba                    start_ = 0;
    std::vector<std::byte> pending_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `accept` | `public` | `lba`: 書き始める位置。`data`: 書くデータ（Logical Block Size の整数倍） | 記録してよくなった範囲の列（記録する順）。溜まっているデータがあり`lba`がその続きでなければ、`take_all()`で溜まっている分すべてを先頭に置く。続けて`data`を溜め、`take_complete_ecc_blocks()`が返した範囲を置く | 失敗しない |
| `drain` | `public` | なし | `take_all()`で取り出した、溜まっている分すべて | 空なら`std::nullopt` |
| `pending_end` | `private` | なし | 溜まっている範囲の終わり（`start_`に溜まったブロック数を足した位置） | 失敗しない |
| `pending_start` | `public` | なし | 溜まっている範囲の開始位置（`start_`） | 空なら`std::nullopt` |
| `take_all` | `private` | なし | 溜まっている分すべて。返した後は空になる | 失敗しない |
| `take_complete_ecc_blocks` | `private` | なし | 溜まっている範囲の終わり以前で最も後ろにある ECC ブロックの境界（LBA が`kLogicalBlocksPerEccBlock`の倍数の位置）までの範囲。境界より後ろは残し、`start_`を境界にする | 境界が`start_`より後ろに無ければ`std::nullopt` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `start_` | `private` | 溜まっている範囲の開始位置。空のときは意味を持たない |
| `pending_` | `private` | 溜まっているデータ |

**依存関係**: なし

**設計上の要点**:
- 返す範囲の終わりが ECC ブロックの境界に揃わないのは、`drain()` と、連続しない書き込みで追い出したときだけである
- ECC ブロックの境界は LBA の絶対位置で決める。ECC ブロックの途中から書き始めた範囲も、境界まで揃えば返す

## DriveFormatter

**説明**: 仮想ディスク（`ImageOpticalDevice`）が模擬する、ドライブの中の物理フォーマットの進み方。仮想ディスクのライブラリ`rurifs_virtual_disc`（テスト用でないプログラムはリンクしない。architecture.md A-25）に属する。
FORMAT UNIT（Immed=1）を受けると、決まった回数の REQUEST SENSE に進捗を返し、その次の REQUEST SENSE で終える。
応答のセンスの組み立てと、終えたときの媒体の状態の変え方は、呼び出し側（`ImageOpticalDevice`）が決める。

**責務**: 物理フォーマットの開始・進捗・終わり（成功か失敗か）を持つ。

```cpp
struct FormatPoll {
    enum class State : std::uint8_t { kIdle, kInProgress, kCompleted, kFailed };
    State         state = State::kIdle;
    std::uint16_t progress = 0;   // kInProgress のときの Progress Indication（65536 分率）
    SenseData     failure{};      // kFailed のときに返すセンス
};

class DriveFormatter {
public:
    void start(std::uint32_t polls, std::optional<SenseData> failure);
    [[nodiscard]] bool in_progress() const noexcept;
    [[nodiscard]] FormatPoll poll();

private:
    std::uint32_t            polls_ = 0;
    std::uint32_t            remaining_ = 0;
    bool                     running_ = false;
    std::optional<SenseData> failure_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `start` | `public` | `polls`: フォーマット中として進捗を返す`poll()`の回数。`failure`: あれば終わりに返す失敗 | なし（`void`）。フォーマット中にする | 失敗しない |
| `in_progress` | `public` | なし | フォーマット中なら`true` | 失敗しない |
| `poll` | `public` | なし | フォーマット中でなければ`kIdle`。残りがあれば、終えた回数を`polls`で割った 65536 分率を進捗として`kInProgress`（残りを 1 減らす）。残りが無ければフォーマットを終え、`failure`があれば`kFailed`、無ければ`kCompleted` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `polls_` | `private` | `start()`で受けた回数（進捗の分母） |
| `remaining_` | `private` | フォーマット中として返す残りの回数 |
| `running_` | `private` | フォーマット中か |
| `failure_` | `private` | 終わりに返す失敗 |

**依存関係**: `SenseData`

## 状態のファイル（media_state_file）

**説明**: 仮想ディスクの媒体の状態（`MediaProfile`）を、イメージファイルの隣の状態のファイル（`<イメージ>.media`）に書く書式と、その読み書き。仮想ディスクのライブラリ`rurifs_virtual_disc`（テスト用でないプログラムはリンクしない。architecture.md A-25）に属する。
イメージファイルはディスクのバイト列のまま保つ（PRD F-06「通常のファイルをディスクイメージとして扱い」）。

**責務**: `MediaProfile`とテキストの相互変換。

```cpp
[[nodiscard]] std::filesystem::path media_state_path(const std::filesystem::path& image);
[[nodiscard]] std::string format_media_state(const MediaProfile& media);
[[nodiscard]] Result<MediaProfile> parse_media_state(std::string_view text);
```

**書式**: 1 行に 1 つの値を「キー 値」で書く。`#` で始まる行と空行は読み飛ばす。数値は 10 進、真偽値は`0`か`1`、値が無い（`std::nullopt`）ことは`-`で書く。

```
rurifs-media-state 1
current_profile 65
disc_status 1
last_track 1
track_start 0
track_size 0
next_writable_address 0
last_recorded_address 0
next_writable_valid 0
last_recorded_valid 0
unrecorded_start -
unrecorded_read blank-check
unrecorded_from_tracks 1
pow_feature -
last_session_state 3
capacity_blocks -
removable_medium_load -
track 1 0 32 0 0 1 0 32
```

1 行目は書式の版である。`track` より前の行は、この順にすべて書く。`MediaProfile`の`bd_write_feature`と`real_time_streaming`は書かず、読んだ`MediaProfile`ではどちらも`std::nullopt`になる（`bd_write_svnr`も書かず、偽になる）。`unrecorded_read` は`blank-check`か`zeros`。
`track` 行は 0 個以上で、値は session・start・size・NWA・LRA・NWA_V・LRA_V・Free Blocks の順に並べる。

`parse_media_state()`は、匿名名前空間の`FieldReader`で行を決まった順に読む。最初の失敗だけを覚えて読み出しを続け、
すべての欄を読んだ後で 1 回だけ失敗を確かめる（欄ごとに失敗を確かめる分岐を並べないため）。

```cpp
// 匿名名前空間
struct Line {
    std::size_t      number = 0;   // 状態のファイルの行番号（1 から）
    std::string_view key;          // 行の最初の語
    std::string_view value;        // キーの後ろの値（前後の空白を除く）
};

class FieldReader {
 public:
    explicit FieldReader(std::string_view text);

    void read_header();
    template <typename T>
    void read(std::string_view key, T& out);
    void read(std::string_view key, bool& out);
    void read(std::string_view key, std::optional<std::uint64_t>& out);
    void read(std::string_view key, std::optional<bool>& out);
    void read(std::string_view key, MediaProfile::UnrecordedRead& out);
    void read_tracks(std::vector<TrackProfile>& out);
    [[nodiscard]] const std::optional<std::string>& failure() const noexcept;

 private:
    std::optional<std::string_view> take(std::string_view key);
    void fail(std::string message);

    std::vector<Line>          lines_;
    std::size_t                next_ = 0;
    std::optional<std::string> failure_;
};
```

**フィールド一覧**（`FieldReader`）:

| フィールド | アクセス | 意味 |
|---|---|---|
| `lines_` | `private` | 空行と`#`で始まる行を除いた行（`Line`） |
| `next_` | `private` | 次に読む`lines_`の添字 |
| `failure_` | `private` | 最初に覚えた失敗の説明（行番号を含む）。無ければ`std::nullopt` |

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `media_state_path`（非メンバ関数） | `public` | `image`: イメージファイルのパス | `image`の後ろに`.media`を付けたパス | 失敗しない |
| `format_media_state`（非メンバ関数） | `public` | `media`: 書く状態 | 上の書式のテキスト | 失敗しない |
| `parse_media_state`（非メンバ関数） | `public` | `text`: 状態のファイルの中身 | 読んだ状態 | 版が 1 でない・キーの順が違う・欠ける・値が読めない・欄の型に入らない・`track`の後に`track`以外の行がある、のどれかなら`kDeviceIo`。`detail`に行番号と誤りを書く |
| `FieldReader::FieldReader` | `-`（匿名名前空間） | `text`: 状態のファイルの中身 | `collect_lines()`で読み飛ばす行を除いた行を持つ | - |
| `FieldReader::read_header` | `-`（匿名名前空間） | なし | なし。1 行目の版が 1 であることを確かめる | 違えば失敗を覚える |
| `FieldReader::read`（符号なし整数のテンプレート） | `-`（匿名名前空間） | `key`: 次の行のキー。`out`: 書き込み先 | なし。`parse_unsigned()`で`out`の型に入る数として読む | 失敗を覚え、`out`を変えない |
| `FieldReader::read`（`bool`・`std::optional<std::uint64_t>`・`std::optional<bool>`・`UnrecordedRead`） | `-`（匿名名前空間） | 同上 | なし。それぞれ`parse_flag()`・`-`か`parse_unsigned()`・`-`か`parse_flag()`・`parse_unrecorded_read()`で読む | 同上 |
| `FieldReader::read_tracks` | `-`（匿名名前空間） | `out`: 書き込み先 | なし。残りの行をすべて`track`行として`parse_track()`で読み、順に`out`へ足す | 同上 |
| `FieldReader::failure` | `-`（匿名名前空間） | なし | 最初に覚えた失敗の説明 | 失敗が無ければ`std::nullopt` |
| `FieldReader::take` | `-`（匿名名前空間）、`private` | `key`: 次の行に期待するキー | 次の行の値。読んだ行を進める | 行が無い・キーが違えば失敗を覚えて`std::nullopt` |
| `FieldReader::fail` | `-`（匿名名前空間）、`private` | `message`: 誤りの説明 | なし。最後に読んだ行の行番号と一緒に失敗を覚える（上書きする）。最初の失敗だけが残るのは、`take()`が失敗を覚えた後は値を返さず、呼び出し側は`take()`が値を返した後にしか`fail()`を呼ばないため | 失敗しない |
| `collect_lines` | `-`（匿名名前空間） | `text`: 状態のファイルの中身 | 空行と`#`で始まる行を除いた行（行番号・キー・値） | 失敗しない |
| `split_words` | `-`（匿名名前空間） | `text`: 空白で区切った値 | 空白で区切った語の列 | 失敗しない |
| `parse_unsigned` | `-`（匿名名前空間） | `text`: 10 進の数 | 型`T`に入る値 | 数でない・余りがある・`T`に入らなければ`std::nullopt` |
| `parse_flag` | `-`（匿名名前空間） | `text`: `0`か`1` | 真偽値 | それ以外なら`std::nullopt` |
| `parse_unrecorded_read` | `-`（匿名名前空間） | `text`: `blank-check`か`zeros` | `UnrecordedRead`の値 | それ以外なら`std::nullopt` |
| `parse_track` | `-`（匿名名前空間） | `text`: `track`行の値 | 8 個の値を順に読んだ`TrackProfile` | 値が 8 個でない・どれかが読めなければ`std::nullopt` |
| `append_field` | `-`（匿名名前空間） | `out`: 書き足す先。`key`/`value`: 書く行 | なし。「キー 値」の行を足す | 失敗しない |
| `flag_text` | `-`（匿名名前空間） | `value`: 真偽値 | `1`か`0` | 失敗しない |
| `optional_text`（`std::optional<std::uint64_t>`・`std::optional<bool>`） | `-`（匿名名前空間） | `value`: 値が無いことのある欄 | 値の文字列（真偽値は`flag_text()`）。無ければ`-` | 失敗しない |
| `unrecorded_read_text` | `-`（匿名名前空間） | `value`: `UnrecordedRead`の値 | `blank-check`か`zeros` | 失敗しない |
| `track_text` | `-`（匿名名前空間） | `track`: 書くトラック | `track`行の値（8 個を空白で区切る） | 失敗しない |

**依存関係**: `MediaProfile` / `TrackProfile`（「ImageOpticalDevice」）

**設計上の要点**:
- **状態をイメージファイルと分けて置く**。イメージファイルに埋め込むと、今あるイメージと他の UDF の実装がそのまま読めなくなる。
  イメージファイルだけを複製すると状態は付いてこず、状態の無いイメージとして既定の状態で開く
- **テキストにする**。未記録の BD-R など、テストや手作業で用意したい状態を人が書けるようにするため
- **`track`より前のキーは、すべて固定の順で書く**。読む側を 1 通りにし、欠けた値を既定値で黙って埋めないため

## load_image_file / open_image_device / ImageFileWriter（image_file）

**説明**: 仮想ディスクのイメージファイルを開き、書き込みで開いたときは記録した範囲と媒体の状態をファイルへ書き戻す。仮想ディスクのライブラリ`rurifs_virtual_disc`（テスト用でないプログラムはリンクしない。architecture.md A-25）に属する。

**責務**: イメージファイルの読み込み、イメージファイルと状態のファイルからの`ImageOpticalDevice`の構築と、記録のファイルへの書き戻し。

```cpp
[[nodiscard]] Result<ImageBuffer> load_image_file(const std::filesystem::path& path);

enum class ImageAccess : std::uint8_t { kReadOnly, kReadWrite };

[[nodiscard]] Result<std::unique_ptr<ImageOpticalDevice>> open_image_device(
    const std::filesystem::path& image, ImageAccess access,
    std::chrono::milliseconds write_delay = std::chrono::milliseconds{0},
    std::optional<std::uint64_t> kill_after_writes = std::nullopt);

class ImageFileWriter final : public RecordSink {
public:
    explicit ImageFileWriter(std::filesystem::path image);
    [[nodiscard]] Result<void> recorded(Lba start, std::span<const std::byte> data,
                                        const MediaProfile& media) override;

private:
    [[nodiscard]] Result<void> write_extent(Lba start, std::span<const std::byte> data) const;
    [[nodiscard]] Result<void> write_state(const MediaProfile& media) const;

    std::filesystem::path image_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `load_image_file`（非メンバ関数） | `public` | `path`: イメージファイルのパス | ファイルの大きさの`ImageBuffer`に、ファイルを読んだもの（`kReadChunkBytes`ずつ）。読めた長さが足りなければ、残りはゼロのまま | 読めなければ`kDeviceNotFound`または`kDeviceIo`。`ImageBuffer`が確保できなければ`kDeviceIo` |
| `open_image_device`（非メンバ関数） | `public` | `image`: イメージファイルのパス。`access`: 読み取り専用か書き込みか。`write_delay`: `ImageOpticalDevice::Config::write_delay`に入れる記録の待ち時間。`kill_after_writes`: 同じく`Config::kill_after_writes`に入れる回数 | `load_image_file()`で読んだ`ImageBuffer`と、`load_media_state()`の状態で作った`ImageOpticalDevice`。`kReadWrite`なら`ImageFileWriter`を付ける | イメージが読めなければ`load_image_file()`の`Error`。状態のファイルが読めなければその`Error` |
| `ImageFileWriter()`（コンストラクタ） | `public explicit` | `image`: 書き戻すイメージファイルのパス | - | - |
| `recorded` | `public override` | `start`: 記録した範囲の開始位置。`data`: 記録した内容。`media`: 記録した後の状態 | `write_extent()`の後に`write_state()`した成功 | どちらかの失敗の`Error` |
| `write_extent` | `private` | `start`/`data`: 書く範囲 | イメージファイルの`start`のブロックの位置から`data`を書いた成功。ほかのバイトは変えない | イメージファイルを開けない・書けなければ`kDeviceIo` |
| `write_state` | `private` | `media`: 書く状態 | `format_media_state()`の結果を一時ファイル（状態のファイルのパスの後ろに`.tmp`を付けたもの）に書き、状態のファイルへ名前を変えた成功 | 一時ファイルに書けない・名前を変えられなければ`kDeviceIo` |
| `kReadChunkBytes` | `-`（匿名名前空間） | - | `load_image_file()`が 1 回に読むバイト数（1 MiB）。`ImageBuffer`へは、この大きさの`char`の列に読んでから写す | - |
| `load_media_state` | `-`（匿名名前空間） | `state`: 状態のファイルのパス | 状態のファイルがあれば`parse_media_state()`した状態、無ければ`MediaProfile{}` | 読めなければ`kDeviceIo`。書式の誤りは`parse_media_state()`の`Error` |
| `io_error` | `-`（匿名名前空間） | `detail`: 説明 | `kDeviceIo`の`Error` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `image_` | `private` | 書き戻すイメージファイルのパス。状態のファイルのパスは`media_state_path()`で求める |

**依存関係**: `ImageBuffer` / `ImageOpticalDevice` / `RecordSink`（基底） / 状態のファイル（media_state_file）

**設計上の要点**:
- **読み取り専用で開いた仮想ディスクはファイルを変えない**。`RecordSink`を付けないため、書き込みを受けても記録はメモリの中だけに残る
- **記録のたびに書き戻す**。実際のディスクは、プロセスが途中で終わってもドライブが記録した分は残る（PRD F-25 のトレードオフは、異常終了で失われるのを未フラッシュのデータに限っている）。
  ドライブの内蔵バッファに残っている書き込みは、プロセスが終わると失われる。状態のファイルには最後に記録したときの状態が残る。NWA は記録した範囲の終わりを書き、内蔵バッファに残っている範囲を含めない（開き直したときに、失われた範囲の後ろへ書かせないため）
- **状態のファイルは、一時ファイルに書いてから名前を変えて置き換える**。書く途中で終わっても、状態のファイルが途中までの内容にならないようにするため

## ImageDeviceOpener

**説明**: 仮想ディスクのイメージファイルを開く`DeviceOpener`。仮想ディスクのライブラリ`rurifs_virtual_disc`（テスト用でないプログラムはリンクしない。architecture.md A-25）に属する。

**責務**: 対象のパスのイメージファイルから`ImageOpticalDevice`を作ること。

```cpp
class ImageDeviceOpener final : public DeviceOpener {
public:
    // テスト用のプログラムが環境変数から作る、開いたデバイスの模擬の指定
    struct Faults {
        std::chrono::milliseconds write_delay{0};
        std::optional<std::uint64_t> kill_after_writes = std::nullopt;
        std::optional<std::uint32_t> fail_write_count = std::nullopt;
        std::optional<Lba> fail_write_lba = std::nullopt;
        UnsyncedLoss unsynced_loss = UnsyncedLoss::kNone;
    };

    ImageDeviceOpener() noexcept;
    explicit ImageDeviceOpener(Faults faults) noexcept;

    [[nodiscard]] Result<std::unique_ptr<OpticalDevice>> open(const std::string& target,
                                                              bool exclusive) override;

private:
    Faults faults_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ImageDeviceOpener()`（コンストラクタ） | `public` | `faults`: 開いたデバイスの記録の待ち時間・止める回数・失敗させる LBA と回数・止めるときに失うもの（引数の無いものは何も模擬しない） | - | - |
| `open` | `public override` | `target`: イメージファイルのパス。`exclusive`: 使わない（イメージファイルには排他を確保する相手がいない） | `open_image_device(target, ImageAccess::kReadWrite, faults_.write_delay, faults_.kill_after_writes)`で開き、`set_unsynced_loss(faults_.unsynced_loss)`した`ImageOpticalDevice`。`fail_write_lba`があれば、その LBA から始まる`WRITE(12)`を`fail_write_count`回（無ければいつまでも）MEDIUM ERROR（SK=3 / ASC=0Ch）にする`InjectionRule`を足す | `open_image_device()`の`Error` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `faults_` | `private` | 開いたデバイスの模擬の指定 |
| `Faults::write_delay` / `kill_after_writes` / `fail_write_count` / `fail_write_lba` / `unsynced_loss` | `public` | 記録の待ち時間（`ImageOpticalDevice::Config::write_delay`）、止めるまでの`WRITE(12)`の回数、失敗させる回数、失敗させる`WRITE(12)`の開始 LBA、止めるときに失うもの |

**依存関係**: `DeviceOpener`（基底） / `open_image_device`

**設計上の要点**:
- **常に書き込みで開く**。書き込みで開いたときの違いは`ImageFileWriter`を付けることだけで、ファイルへ書き戻すのは
  記録のコマンド（`WRITE(12)`・`SYNCHRONIZE CACHE`・`FORMAT UNIT`など）を受けたときに限られる。読み取り専用のマウントと
  `rurifs-dump`は記録のコマンドを発行しないため、イメージファイルは変わらない。読み書きできるマウントが書き出すと変わる。開き方に「書き込むか」を渡さないのは、
  実ドライブを開く`ScsiDeviceOpener`が常に書き込みで開き（「ScsiOpticalDevice」）、渡しても使う実装が無いためである
- **`rurifs_test_mount`にはイメージファイルを絶対パスで渡す**。`ImageFileWriter`は記録のたびにイメージファイルと状態のファイルをパスで開くが、
  `rurifs`は起動の途中で作業ディレクトリを`/`に変えるため、相対パスでは別の場所を指し、書いた内容がイメージファイルに記録されない

## MediaInfo / identify_media

**説明**: `MediaType`/`DiscStatus`/`MediaInfo`の由来はいずれもMMCコマンドの応答
である。応答バイト列を値型へ写す純関数を同じ場所（`media_info.hpp`）に置き、
`DeviceSession`を介さずに全分岐を検証できるようにする。`identify_media()`
（`media_probe.hpp`）は、GET CONFIGURATION / READ DISC INFORMATION /
READ CAPACITY(10)の3本から`MediaInfo`を組み立てる。`identify_profile()`は、種類と POW の有無だけを問い合わせて埋める。`identify_write_features()`は、ドライブが今のディスクへ書けるかと、Streaming・VNR の`WRITE(12)`を受け付けるかを問い合わせる。

**責務**: 3 つの MMC コマンドの応答を解釈し、メディアの種別・状態・容量を確定する (F-05)。READ FORMAT CAPACITIES の応答から、Descriptor Type と Number of Blocks を読む (F-24)。あわせて、ドライブのトラックの Free Blocks から空きのブロック数を求める。

```cpp
// device/media_info.hpp: 応答を解釈した値
struct Configuration {
    std::uint16_t current_profile = 0;
};
struct DiscInformation {
    DiscStatus    status = DiscStatus::kOther;
    std::uint16_t last_track = 0;
    bool          last_session_complete = false;   // State of Last Session が Complete か
};
struct TrackInformation {
    Lba           track_start = 0;
    std::uint64_t track_size = 0;
    Lba           next_writable_address = 0;
    Lba           last_recorded_address = 0;
    bool          next_writable_valid = false;     // NWA_V
    bool          last_recorded_valid = false;     // LRA_V
    std::uint16_t session = 0;
    std::uint64_t free_blocks = 0;
};

// device/media_info.hpp: 応答の解釈は純関数として置く。
// デバイスもロックも要らないため、単体で検査できる
Result<Configuration>   parse_configuration(std::span<const std::byte> response);
Result<DiscInformation> parse_disc_information(std::span<const std::byte> response);
Result<TrackInformation> parse_track_information(std::span<const std::byte> response);
Result<bool>            parse_feature_current(std::span<const std::byte> response,
                                              std::uint16_t feature);
Result<bool>            parse_removable_medium_load(std::span<const std::byte> response);
Result<bool>            parse_stream_writing(std::span<const std::byte> response);
Result<bool>            parse_vnr_writing(std::span<const std::byte> response);
Result<FormatCapacity>  parse_format_capacity(std::span<const std::byte> response);
MediaType               media_type_of(std::uint16_t current_profile) noexcept;
bool                    is_unsupported_media(MediaType type) noexcept;

inline constexpr std::uint16_t kProfileBdRSequential = 0x0041;      // BD-R SRM
inline constexpr std::uint16_t kProfileBdRe = 0x0043;               // BD-RE
inline constexpr std::uint16_t kFeatureRemovableMedium = 0x0003;    // Removable Medium Feature
inline constexpr std::uint16_t kFeatureBdRPseudoOverwrite = 0x0038; // BD-R POW 機能
inline constexpr std::uint16_t kFeatureBdWrite = 0x0041;            // BD Write Feature
inline constexpr std::uint16_t kFeatureRealTimeStreaming = 0x0107;  // Real Time Streaming Feature

// READ FORMAT CAPACITIES の Current/Maximum Capacity Descriptor
enum class CapacityDescriptorType : std::uint8_t {
    kUnformatted,   // 01b: 物理フォーマットしていない、または Blank
    kFormatted,     // 10b: 物理フォーマット済み（BD-R では、クローズドセッションのある SRM-POW も含む）
    kUnknownCapacity  // 11b: メディアが無い、または容量が分からない（BD-R では、クローズドセッションが無く記録のある SRM-POW）
};
struct FormatCapacity {
    CapacityDescriptorType type = CapacityDescriptorType::kUnknownCapacity;
    std::uint32_t          blocks = 0;   // Number of Blocks
};

// device/media_probe.hpp: コマンドの発行と失敗時の方針をまとめる
MediaInfo identify_profile(DeviceIoLock& lock, Logger& logger);
Result<MediaInfo> identify_media(DeviceSession& session, Logger& logger);

// ロックからセッションを開き、識別し終えたら閉じる
Result<MediaInfo> identify_media(DeviceIoLock& lock, Logger& logger);

// 全トラックの Free Blocks の和
Result<std::uint64_t> count_free_blocks(DeviceSession& session);

// ドライブが今のディスクへ書けるか、Streaming・VNR の WRITE(12) を受け付けるか（WriteFeatures は functional-design-data-model.md）
WriteFeatures identify_write_features(DeviceSession& session, Logger& logger);
```

**非メンバ関数一覧**:

| メソッド | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `identify_profile` | `lock`: デバイス I/O ロック。`logger`: WARNING記録先 | `type`と`sequential_without_pow`と`has_pseudo_overwrite`だけを埋めた`MediaInfo`。容量とディスクの状態を読まない | 失敗しない。`GET CONFIGURATION`の失敗は WARNING を残して`type`を`kUnknown`のままにする。POW 機能の問い合わせの失敗は WARNING を残し、`sequential_without_pow`を真、`has_pseudo_overwrite`を偽にする |
| `fill_profile` | （匿名名前空間）`session`: デバイスセッション。`logger`: WARNING記録先。`media`: 埋める先 | なし（`void`）。`identify_profile`と`identify_media`が共有する | 失敗しない |
| `identify_media` | `session`: デバイスセッション。`logger`: WARNING記録先 | 組み立てた`MediaInfo`。現在のプロファイルが BD-R SRM（`kProfileBdRSequential`）のときだけ POW 機能を`get_feature_current()`で問い合わせ、current でなければ`sequential_without_pow`を、current なら`has_pseudo_overwrite`を真にする | `READ CAPACITY(10)`の失敗だけが致命的（Disc Status が空なら致命的にせず、`total_blocks`を 0 のまま返す）。`GET CONFIGURATION`/`READ DISC INFORMATION`の失敗はWARNINGを残して続け、対応欄を`kUnknown`/`kOther`のままにする。POW 機能の問い合わせの失敗は WARNING を残し、POW でない（`sequential_without_pow`が真、`has_pseudo_overwrite`が偽）とみなす |
| `identify_media`（`DeviceIoLock`を受ける版） | `lock`: デバイスI/Oロック。`logger`: WARNING記録先 | `begin_session("media")`で開いたセッションを上の版へ渡した結果。返る前にセッションを閉じる | 上の版と同じ |
| `count_free_blocks` | `session`: デバイスセッション | READ DISC INFORMATION で最終トラック番号を得て、トラック 1 から最終トラックまでの READ TRACK INFORMATION の Free Blocks を足した値。Free Space Table の値が FFFFFFFFh の partition の空きを求めるために`MountLifecycle`が呼ぶ（functional-design-fs.md「FileSystem」の設計上の要点） | READ DISC INFORMATION か READ TRACK INFORMATION の失敗をそのまま返す |
| `identify_write_features` | `session`: デバイスセッション。`logger`: WARNING記録先 | `can_write`に`get_feature_current(kFeatureBdWrite)`、`can_stream`に`can_stream_write()`、`can_vnr`に`can_vnr_write()`の値を入れた`WriteFeatures` | 失敗しない。問い合わせの失敗は`warn_and_continue`で WARNING を出し、その欄を`false`にする |
| `parse_configuration` | `response`: GET CONFIGURATIONの応答バイト列 | 解釈した`Configuration` | 応答が`kConfigurationHeaderSize`に満たなければ`kDeviceIo` |
| `parse_disc_information` | `response`: READ DISC INFORMATIONの応答バイト列 | 解釈した`DiscInformation`。`last_session_complete`は byte 2 の State of Last Session（bit 3-2）が 11b（Complete）のとき`true` | 応答が`kDiscInformationMinSize`に満たなければ`kDeviceIo` |
| `parse_format_capacity` | `response`: READ FORMAT CAPACITIES の応答バイト列 | Current/Maximum Capacity Descriptor（4 バイト目から 8 バイト）の Descriptor Type と Number of Blocks | 応答が`kFormatCapacitiesResponseSize`に満たない、Capacity List Length が 8 未満、または Descriptor Type が 00b（Reserved）なら`kDeviceIo` |
| `parse_track_information` | `response`: READ TRACK INFORMATIONの応答バイト列 | 解釈した`TrackInformation`。セッション番号は LSB（3 バイト目）と MSB（33 バイト目）から組み立て、MSB を含まない短い応答では LSB だけを使う。`free_blocks`は 16〜19 バイト目の Free Blocks | 応答が`kTrackInformationMinSize`に満たなければ`kDeviceIo` |
| `parse_feature_current` | `response`: GET CONFIGURATION（RT = 10b）の応答バイト列。`feature`: 求めた Feature Code | Feature Descriptor の Feature Code が`feature`と一致すればその Current ビット（Feature Descriptor の 2 バイト目の bit 0）。Feature Header だけの応答（機能に対応しないドライブ）と、Feature Code が一致しない応答は`false` | 応答が`kConfigurationHeaderSize`に満たなければ`kDeviceIo` |
| `parse_removable_medium_load` | `response`: GET CONFIGURATION（RT = 10b・Starting Feature Number 0003h）の応答バイト列 | ヘッダの直後に Feature Code 0003h の Feature Descriptor があり、Feature Descriptor の 4 バイト目まで含まれていれば、その bit 4（Load。ドライブがトレイを閉じられるか）。Feature Descriptor が無い・Feature Code が一致しない・4 バイト目が無い応答は`false` | 応答が`kConfigurationHeaderSize`に満たなければ`kDeviceIo` |
| `parse_vnr_writing` | `response`: GET CONFIGURATION（RT = 10b・Starting Feature Number 0041h）の応答バイト列 | ヘッダの直後に Feature Code 0041h の Feature Descriptor があり、Current（2 バイト目の bit 0）が 1 で、4 バイト目の bit 0（SVNR）が 1 なら`true`。Feature Descriptor が無い・Feature Code が一致しない・4 バイト目が無い応答は`false` | 応答が`kConfigurationHeaderSize`に満たなければ`kDeviceIo` |
| `parse_stream_writing` | `response`: GET CONFIGURATION（RT = 10b・Starting Feature Number 0107h）の応答バイト列 | ヘッダの直後に Feature Code 0107h の Feature Descriptor があり、Current（2 バイト目の bit 0）が 1 で、4 バイト目の bit 0（SW）が 1 なら`true`。Feature Descriptor が無い・Feature Code が一致しない・4 バイト目が無い応答は`false` | 応答が`kConfigurationHeaderSize`に満たなければ`kDeviceIo` |
| `media_type_of` | `current_profile`: GET CONFIGURATIONのCurrent Profile | MMC-6 Table 92 の Profile Name の字面で写した`MediaType`。`BD-`で始まるもの（0040h〜0043h）は`kBdRom`/`kBdR`/`kBdRe`、`CD-`で始まるもの（0008h〜000Ah）は`kCd`、`DVD`で始まるもの（0010h〜0018h・001Ah・001Bh・002Ah・002Bh）は`kDvd`、`HD DVD`で始まるもの（0050h〜0053h・0058h・005Ah）は`kHdDvd`、Removable disk・MO Erasable・Optical Write-Once・AS-MO（0002h〜0005h）は`kRemovableDisk` | それ以外（Reserved・Obsolete・Legacy・0000h・FFFFh）は`kUnknown` |
| `is_unsupported_media` | `type`: 媒体の種類 | `kCd`/`kDvd`/`kHdDvd`/`kRemovableDisk`（Blu-ray 以外の媒体）なら`true` | 失敗しない |
| `may_have_unrecorded_area` | `media`: `MediaInfo` | 記録済み範囲を切り取る媒体かどうか（F-19）。`sequential_without_pow`をそのまま返す | 失敗しない |
| `to_string(MediaType)` / `to_string(DiscStatus)` | 変換したい列挙値 | 空でないASCII文字列 | 失敗しない |
| `too_short`（匿名名前空間） | `command`: コマンド名。`expected`/`actual`: 必要な長さと実際の長さ | 応答が短いことを示す`kDeviceIo`の`Error`（`detail`にコマンド名と両方の長さ） | 失敗しない |
| `descriptor_type_of`（匿名名前空間） | `bits`: Current/Maximum Capacity Descriptor のバイト 4 | 下位 2 ビットの Descriptor Type（01b → `kUnformatted`、10b → `kFormatted`、11b → `kUnknownCapacity`） | 00b（Reserved）なら`std::nullopt` |
| `malformed_format_capacity`（匿名名前空間） | `reason`: 誤りの説明 | READ FORMAT CAPACITIES の応答の誤りを示す`kDeviceIo`の`Error` | 失敗しない |
| `disc_status_of`（匿名名前空間） | `bits`: Disc Information のバイト 2 | 下位 2 ビットの Disc Status（00b → `kEmpty`、01b → `kIncomplete`、10b → `kFinalized`、11b → `kOther`） | 失敗しない |
| `byte_at`（匿名名前空間、`media_info.cpp`） | `data`: 応答。`offset`: 位置 | その位置の 1 バイト | 失敗しない（範囲は呼び出し側が確かめる） |
| `session_of`（匿名名前空間） | `response`: Track Information の応答 | セッション番号。MSB（33 バイト目）が応答に含まれれば LSB と組み合わせ、含まれなければ LSB だけ | 失敗しない |
| `warn_and_continue`（匿名名前空間） | `logger`: 出力先。`command`: 失敗したコマンド名。`error`: その失敗 | なし（`void`）。WARNING の水準が有効なら、コマンド名とエラーの種類を 1 行出す | 失敗しない |
| `pseudo_overwrite_current`（匿名名前空間） | `session`: デバイスセッション。`logger`: 出力先 | POW 機能（0038h）が current なら`true` | 問い合わせが失敗すれば`warn_and_continue`で WARNING を出し`false`（SRM-POW とみなす） |

**依存関係**: `DeviceSession`（引数としてのみ）/ `Logger`

**設計上の要点**:
- `DeviceIoLock`を受ける版は、`MountLifecycle`と`DumpCli`が同じ手順（セッションを開いて識別し、閉じる）を使うために置く。
  セッションを閉じてから返すため、呼び出し側は続けて別のセッションを開ける
- **致命的なのは `READ CAPACITY(10)` の失敗だけ**とする。総ブロック数はセッションの区切りを持たない媒体の
  AVDP の候補 (N-256 / N) の算出に要るため、欠けるとボリューム走査そのものが成立しない。
  ただし Disc Status が空なら致命的にしない。未フォーマットの BD-RE は READ CAPACITY を CHECK CONDITION
  （MEDIUM FORMAT CORRUPTED / MEDIUM NOT FORMATTED）で終えるため、致命的にすると
  ブランクとして判定できず、マウントの失敗の理由が「デバイス入出力エラー」になる (F-04)
- `GET CONFIGURATION` が失敗したら `MediaType::kUnknown`、
  `READ DISC INFORMATION` が失敗したら `DiscStatus::kOther` として WARNING を残し、走査を続ける。
  どちらも欠けても読み出しはできる。読めるディスクを、付随情報が取れないことを理由に
  マウント失敗にしない
- **Blu-ray 以外の媒体（`is_unsupported_media()`）では、ボリュームを読まない** (F-04)。`kUnknown`は対応外の媒体に含めない
- **記録済み範囲を切り取るのは BD-R の SRM-POW だけ**とする（`may_have_unrecorded_area()`）。
  BD-R SRM+POW・BD-RE・BD-ROM では未記録を読んでもドライブがゼロを返す。
  POW 機能の問い合わせに失敗したときに SRM-POW とみなすのは、未記録を記録済みとして読むよりも、
  トラックの LRA で読む前に切るほうが、ドライブに未記録の読み出しを出さずに済むためである
- 型と解釈を `device/` に置き、`udf/volume_probe.hpp` からは移した。
  `RecordedRangeMap`（block レイヤー）が `MediaInfo` を必要とするため、
  udf レイヤーに置くと下位レイヤーが上位へ依存する
- **`identify_write_features()` は、読み書きできるマウントにするかを決めるときだけ`MountLifecycle`が呼ぶ**（functional-design-fuse.md「MountLifecycle」）。
  `identify_media()`に入れないのは、`rurifs-dump`と`-o ro`のマウントで要らない問い合わせを出さないためである。
  問い合わせの失敗を、書けない・Streaming と VNR に対応しないとみなすのは、書けるかが分からないディスクに書かず、ベリファイを省けるかが分からないときは省かずに記録するためである（PRD F-36）
- **層数は取得しない**。容量は READ CAPACITY から取り、読み出しの位置も LBA だけで決めるため、
  層数を使う処理が無い (F-05)。READ DISC STRUCTURE が返す層数の欄の意味は、使ってよいと
  確かめられる資料からは一意に決められない
- **応答バイト列上のオフセット定数の位置**:
  - GET CONFIGURATION の Feature Header では、6 バイト目が Current Profile
    (`kCurrentProfileOffset`)
  - READ DISC INFORMATION の Standard Disc Information では、2 バイト目が
    Disc Status (`kDiscStatusOffset`)
  - READ TRACK INFORMATION の Track Information では、7 バイト目が
    Valid Bits (`kValidBitsOffset`)

## UnitAttentionBudget

**説明**: UNIT ATTENTION の再実行回数を数え、無限ループを防ぐ。F-13の読み出し
リトライとは別勘定であり、互いに消費しない。UNIT ATTENTIONは「コマンドが実行
されなかった」ことを意味し、I/Oの失敗ではない。

**責務**: UNIT ATTENTION による自動再実行の回数を数え、無限ループを防ぐ (F-10)。

```cpp
class UnitAttentionBudget {
public:
    explicit UnitAttentionBudget(std::uint32_t limit) noexcept;  // DeviceIoLock::Config::unit_attention_retry_limit

    [[nodiscard]] bool consume() noexcept;  // 上限内なら 1 消費して true
    void reset() noexcept;                  // コマンドが成功したら戻す

private:
    std::uint32_t limit_;
    std::uint32_t used_ = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `UnitAttentionBudget()`（コンストラクタ） | `public explicit` | `limit`: 再実行を許す回数 | - | - |
| `consume` | `public` | なし | 上限内なら1消費して`true`。使い切っていたら`false` | 失敗しない |
| `reset` | `public` | なし | なし（`void`）。コマンドが成功したときに呼ぶ | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `limit_` | `private` | 再実行を許す回数の上限 |
| `used_` | `private` | 消費済みの回数。`reset()`で0に戻る |

**依存関係**: なし(値型)

**設計上の要点**:
- **F-13 の読み出しリトライとは別勘定**であり、互いに消費しない (F-10)。
  UNIT ATTENTION は「コマンドが実行されなかった」ことを意味し、I/O の失敗ではない
- メディア交換が繰り返されると UNIT ATTENTION が再発し続けるため、上限がないと
  `DeviceSession::issue()` が終わらない
- `consume()` が false を返した場合は `kUnitAttentionExhausted` を上位へ返す。
  マウントは無効にしない。マウントが成り立った後のメディアの交換は 6/28/xx の 1 回目で検出して無効にする
  （「DeviceSession」の「メディア交換の検出」）
- **呼び出し側が求めたコマンドが成功したら `reset()` する**。セッション内の累積で打ち切ると、
  長時間の正常動作のあとに偽陽性で失敗する。リセットの後に送り直す PREVENT の成功では戻さない。
  戻すと、リセットを返し続けるドライブで予算を使い切らない

## ReadyWaiter

**説明**: マウントの冒頭で、ドライブが Ready になるまで待つ（レディ待ち。F-17）。
`TEST UNIT READY` の応答のセンスから次の動きを決め、必要なら `START STOP UNIT` で
スピンアップさせるか、`-o load_medium` のときはトレイを閉じる。
時間は `WaitClock` から取り、本番は `SteadyWaitClock`、テストは時刻を進められる偽の時計を渡す。

**責務**: 1 つの `DeviceSession` の上で、レディ待ちの状態遷移を最後まで進め、
Ready になったか、どの理由で失敗したかを返す (F-17)。

```cpp
class WaitClock {
public:
    virtual ~WaitClock() = default;

    [[nodiscard]] virtual std::chrono::steady_clock::time_point now() const = 0;
    virtual void sleep_for(std::chrono::milliseconds duration) = 0;
};

class SteadyWaitClock final : public WaitClock {
public:
    [[nodiscard]] std::chrono::steady_clock::time_point now() const override;
    void sleep_for(std::chrono::milliseconds duration) override;
};

class ReadyWaiter {
public:
    struct Config {
        std::chrono::milliseconds ready_timeout{90000};
        bool                      load_medium = false;
    };

    static constexpr std::chrono::milliseconds kPollInterval{1000};

    ReadyWaiter(WaitClock& clock, Logger& logger, Config config) noexcept;

    [[nodiscard]] Result<void> wait(DeviceSession& session);

private:
    [[nodiscard]] bool  timed_out(std::chrono::steady_clock::time_point started) const;
    [[nodiscard]] Error timeout_error(const SenseData& last) const;

    WaitClock& clock_;
    Logger&    logger_;
    Config     config_;
};
```

**状態遷移**: 状態は確認・起動・待機・トレイを閉じるの 4 つ。

```mermaid
stateDiagram-v2
    確認 : 確認（TEST UNIT READY）
    起動 : 起動（START STOP UNIT Start=1, Immed=0）
    待機 : 待機（Ready になるのを待つ）
    トレイを閉じる : トレイを閉じる（GET CONFIGURATION → START STOP UNIT LoEj=1, Start=1, Immed=0）

    [*] --> 確認
    確認 --> Ready : GOOD
    確認 --> 起動 : 2/04/02・2/04/00
    確認 --> 待機 : 2/04/01
    確認 --> 確認 : 2/04/07・2/3E/00（間隔をあけて出し直す）
    確認 --> トレイを閉じる : 2/3A/02（load_medium あり、トレイを閉じる前）
    確認 --> 失敗_kNoMedium : 2/3A/00・2/3A/01
    確認 --> 失敗_kTrayOpen : 2/3A/02（load_medium 無し、またはトレイを閉じた後）
    確認 --> 失敗_kDeviceIo : 2/04/04・2/04/08・上に無い応答
    確認 --> 失敗_kReadyTimeout : 続けて何かをする応答で、全体のタイムアウトを超えていた
    トレイを閉じる --> 確認 : 成功
    トレイを閉じる --> 失敗_kTrayOpen : Load ビットが無い・Removable Medium Feature が無い
    トレイを閉じる --> 失敗_kDeviceIo : GET CONFIGURATION か START STOP UNIT が失敗
    起動 --> 待機 : 成功
    起動 --> 失敗_kDeviceIo : START STOP UNIT が失敗
    待機 --> Ready : GOOD
    待機 --> 待機 : 2/04/01（間隔をあけて出し直す）
    待機 --> 失敗_kNoMedium : 2/3A/00・2/3A/01
    待機 --> 失敗_kTrayOpen : 2/3A/02
    待機 --> 失敗_kDeviceIo : 2/04/02・2/04/00・2/04/04・2/04/08・上に無い応答
    待機 --> 失敗_kReadyTimeout : 2/04/01 で、全体のタイムアウトを超えていた
    Ready --> [*]
```

| 今の状態 | 起きたこと | 次の状態 |
|---|---|---|
| 確認 | GOOD | Ready（成功） |
| 確認 | 2/04/02・2/04/00（`kStartRequired`） | 起動 |
| 確認 | 2/04/01（`kBecomingReady`） | 待機（間隔をあけて） |
| 確認 | 2/04/07・2/3E/00（`kBusy`） | 確認（間隔をあけて出し直す） |
| 確認 | 2/3A/02（`kTrayOpen`）で、`load_medium` があり、まだトレイを閉じていない | トレイを閉じる |
| 確認 | 2/3A/02 で、`load_medium` が無いか、トレイを閉じた後 | 失敗（`kTrayOpen`） |
| 確認 | 2/3A/02 以外の 2/3A/xx（`kNoMedium`） | 失敗（`kNoMedium`） |
| 確認 | 上に無い応答（`kOther`。2/04/04・2/04/08 を含む）、センスの無い失敗 | 失敗（`kDeviceIo`） |
| 起動 | `START STOP UNIT` が成功 | 待機（間をあけずに `TEST UNIT READY`） |
| 起動 | `START STOP UNIT` が失敗（SG_IO のタイムアウトを含む） | 失敗（`kDeviceIo`） |
| 待機 | GOOD | Ready（成功） |
| 待機 | 2/04/01 | 待機（間隔をあけて出し直す） |
| 待機 | 2/3A/02 | 失敗（`kTrayOpen`） |
| 待機 | 2/3A/02 以外の 2/3A/xx | 失敗（`kNoMedium`） |
| 待機 | それ以外（2/04/02・2/04/00 を含む。`START STOP UNIT` を出し直さない）、センスの無い失敗 | 失敗（`kDeviceIo`） |
| トレイを閉じる | Load ビットがあり、`START STOP UNIT` が成功 | 確認（間をあけずに `TEST UNIT READY`） |
| トレイを閉じる | Load ビットが無い、または Removable Medium Feature が無い | 失敗（`kTrayOpen`。`START STOP UNIT` を出さない） |
| トレイを閉じる | GET CONFIGURATION か `START STOP UNIT` が失敗 | 失敗（`kDeviceIo`） |

**全体のタイムアウト**: 時計は最初の `TEST UNIT READY` の直前に読み、1 つの時計で測る。
`TEST UNIT READY` の応答を受けた後、**続けて何かをする応答**（上の表で、今の状態が確認か待機で、次の状態が失敗でも Ready でもないもの）
のときだけ経過を求め、`ready_timeout` 以上なら `kReadyTimeout` で失敗する。GOOD と、失敗が決まる応答では時計を見ない。
`START STOP UNIT` の途中では打ち切らない（SG_IO のタイムアウトは `DeviceIoLock::Config::start_stop_unit_timeout`）。
`START STOP UNIT` が長くかかっても、戻った後の `TEST UNIT READY` が GOOD なら成功になる。

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~WaitClock()`（デストラクタ） | `public virtual` | なし | なし | - |
| `WaitClock::now` | `public pure virtual` | なし | 今の時刻 | 失敗しない |
| `WaitClock::sleep_for` | `public pure virtual` | `duration`: 待つ長さ | なし（`void`） | 失敗しない |
| `SteadyWaitClock::now` | `public override` | なし | `std::chrono::steady_clock::now()` | 失敗しない |
| `SteadyWaitClock::sleep_for` | `public override` | `duration`: 待つ長さ | なし（`void`）。`std::this_thread::sleep_for`で待つ | 失敗しない |
| `ReadyWaiter()`（コンストラクタ） | `public` | `clock`: 時刻と待ち。`logger`: タイムアウトの記録先。`config`: 全体のタイムアウトと`load_medium` | - | - |
| `wait` | `public` | `session`: デバイスセッション | なし（`Result<void>`）。上の状態遷移を Ready まで進める | 上の表の失敗の`Error`。`kNoMedium`・`kTrayOpen`・`kDeviceIo`は失敗したコマンドの`Error`の`code`を差し替えたもので、センスと`detail`は残る。ただし、Load ビットが無いときの`kTrayOpen`はセンスを持たない（`close_tray`）。`kReadyTimeout`は`timeout_error`の`Error` |
| `timed_out` | `private` | `started`: 最初の`TEST UNIT READY`の直前の時刻 | 今の時刻までの経過が`ready_timeout`以上なら`true` | 失敗しない |
| `timeout_error` | `private` | `last`: 最後に受けたセンス | `kReadyTimeout`の`Error`。`sense`は`last`、`detail`は`not ready within <秒> s (last sense <SK>/<ASC>/<ASCQ>)`。同じ文を ERROR でログに出す (F-17) | 失敗しない |
| `fail_with` | `-`（匿名名前空間） | `code`: 失敗の種別 | 失敗する`Decision` | 失敗しない |
| `poll_into` | `-`（匿名名前空間） | `next`: 出し直した後の状態 | 間隔をあけて出し直す`Decision` | 失敗しない |
| `decide` | `-`（匿名名前空間） | `progress`: 今の状態とトレイを閉じたか。`sense`: 応答のセンス。`load_medium`: オプション | 次の動き（`Decision`）。待機なら`decide_in_wait`、確認なら`decide_in_check`の結果 | 失敗しない |
| `decide_in_check` | `-`（匿名名前空間） | `sense`: 応答のセンス。`can_close_tray`: `load_medium`があり、まだトレイを閉じていないか | 確認での次の動き（上の表） | 失敗しない |
| `decide_in_wait` | `-`（匿名名前空間） | `sense`: 応答のセンス | 待機での次の動き（上の表） | 失敗しない |
| `carry_out` | `-`（匿名名前空間） | `session`/`clock`: 部品。`progress`: 今の状態。`decision`: 次の動き | 次の`Progress`。起動なら`start_unit(false)`、トレイを閉じるなら`close_tray`、出し直しなら`kPollInterval`だけ待つ | 起動の失敗は`kDeviceIo`、`close_tray`の失敗はその`Error` |
| `close_tray` | `-`（匿名名前空間） | `session`: デバイスセッション | なし（`Result<void>`）。`can_load_medium()`が真なら`start_unit(true)` | Load ビットが無ければ`kTrayOpen`（`START STOP UNIT`を出さない）。GET CONFIGURATIONか`START STOP UNIT`の失敗は`kDeviceIo` |
| `with_code` | `-`（匿名名前空間） | `error`: 元の失敗。`code`: 差し替える種別 | `code`だけを差し替えた`Error` | 失敗しない |
| `describe_sense` | `-`（匿名名前空間） | `sense`: センス | `2/04/01`の形の文字列（SK は 16 進 1 桁、ASC・ASCQ は 16 進 2 桁、大文字） | 失敗しない |

匿名名前空間の型: `Step`（確認 / 待機）、`Move`（失敗する / 間隔をあけて出し直す / 起動する / トレイを閉じる）、
`Progress`（`Step` とトレイを閉じたか）、`Decision`（`Move` と、失敗するときの`ErrorCode`、出し直した後の`Step`）。

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `clock_` | `private` | 時刻と待ちの出どころ |
| `logger_` | `private` | タイムアウトを ERROR で出す先 |
| `config_` | `private` | 全体のタイムアウト（`ready_timeout`）と、トレイを閉じてよいか（`load_medium`） |
| `kPollInterval` | `public static constexpr` | 出し直す間隔。1 秒の固定値で、オプションにしない |

`Config` の欄: `ready_timeout` は全体のタイムアウト（`-o ready_timeout`、既定 90 秒）、`load_medium` は `-o load_medium`。

**依存関係**: `DeviceSession`（引数としてのみ） / `WaitClock` / `Logger` / `not_ready_reason()`

**設計上の要点**:
- **センスの解釈は `not_ready_reason()`（`device/sense_data.hpp`）に任せ、ASC・ASCQ の生値を比べない**。
  確認と待機で同じ理由から違う動きを決めるため、理由（`NotReadyReason`）と動き（匿名名前空間の`Decision`）を分けている
- **時刻と待ちを `WaitClock` で差し替える**。`RetryingBlockReader::Sleeper` のような関数ポインタは状態を持てず、
  テストで時刻を進められない。インターフェースにして、テストは時刻を進める偽の時計を渡す
- **`-o load_medium` でトレイを閉じるのは 1 回だけ**。閉じた後の確認でまだ 2/3A/02 なら、閉じられなかったとみなす。
  `START STOP UNIT` を Immed=0 で出すため、閉じきってから確認へ戻る
- **GET CONFIGURATION はトレイを閉じる状態に入ったときだけ出す**。PRD F-17 は、トレイを閉じる場合に事前に Load ビットを
  確かめると定める。MMC-6 は GET CONFIGURATION を Not Ready を報告すべきでないコマンドに挙げており、トレイが開いた状態でも応答する
  （ENV-1 で、トレイが開いた状態の Removable Medium Feature の 4 バイト目は 0x39、Load=1 だった）
- 待つ間、`DeviceSession`（デバイス I/O ロック）を持ち続ける。マウントの起動中で、ほかにロックを使う者はいない

---

## MediumWatch

**説明**: イジェクト抑止の状態と、マウント中のメディア交換を検出したことを持つ。
`DeviceIoLock`が 1 つ持ち、`DeviceSession`が書き（抑止の開始と解除、交換の報告）、`MountLifecycle`がメディアが無いセンスを交換として扱い始めさせ、
上の層が読む（`BlockCache::medium_changed()`）か待つ（`MountLifecycle`の待ち受け）。
検出は`DeviceSession::issue()`の中で完結し、デバイスレイヤーから上の層を呼ばない。

**責務**: イジェクト抑止の状態と、メディア交換の検出を、デバイス I/O ロックを持たずに読める・待てる形で保持する (F-10)。

```cpp
class MediumWatch {
public:
    void               set_removal_prevented(bool prevented) noexcept;
    [[nodiscard]] bool is_removal_prevented() const noexcept;

    void               start_watching() noexcept;
    [[nodiscard]] bool is_watching() const noexcept;

    void               report_change();
    [[nodiscard]] bool has_changed() const noexcept;
    [[nodiscard]] bool wait_for_change(std::stop_token token);

private:
    std::atomic<bool>           removal_prevented_{false};
    std::atomic<bool>           watching_{false};
    std::atomic<bool>           changed_{false};
    std::mutex                  mutex_;
    std::condition_variable_any changed_signal_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `set_removal_prevented` | `public` | `prevented`: イジェクトを抑止しているか | なし（`void`） | 失敗しない |
| `is_removal_prevented` | `public` | なし | イジェクトを抑止しているか。抑止している間、6/28/xx をメディア交換として検出し、リセットの後に PREVENT を送り直す | 失敗しない |
| `start_watching` | `public` | なし | なし（`void`）。メディアが無いセンスをメディア交換として扱い始める。`MountLifecycle`がマウントが成り立ったときに呼ぶ | 失敗しない |
| `is_watching` | `public` | なし | メディアが無いセンスをメディア交換として扱っているか | 失敗しない |
| `report_change` | `public` | なし | なし（`void`）。`mutex_`を取って`changed_`を立て、解放してから`changed_signal_`で待っている者をすべて起こす | 失敗しない |
| `has_changed` | `public` | なし | メディア交換を検出したか。一度立つと戻らない | 失敗しない |
| `wait_for_change` | `public` | `token`: 待ちをやめさせる停止トークン | 検出していれば`true`。検出しないまま停止を求められたら`false` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `removal_prevented_` | `private` | イジェクトを抑止しているか |
| `watching_` | `private` | メディアが無いセンスをメディア交換として扱っているか。一度立つと戻らない |
| `changed_` | `private` | メディア交換を検出したか |
| `mutex_` | `private` | `changed_signal_`の待ちと`changed_`の書き込みを揃えるロック |
| `changed_signal_` | `private` | 検出を待つ者を起こす条件変数。停止トークンで待ちを解ける`condition_variable_any`を使う |

**依存関係**: なし

**設計上の要点**:
- **検出を通知しない**。`report_change()`は`DeviceSession::issue()`の中、つまりデバイス I/O ロックを持ったまま呼ばれる。
  ここで通知先を呼ぶと、ロックを保持したままコールバックを呼ぶことになる
  （[development-guidelines.md](../development-guidelines.md)「並行性」）。上の層は値を読むか、別のスレッドで待つ
- 値をアトミックに持つのは、`FuseAdapter`の要求ごとの確認をロック無しで済ませるためである

## SenseData

**説明**: `SenseData`の値そのものは`common/error.hpp`にある（`Error`が保持するため）。
「Sense Key の生値を呼び出し側に比較させない」ためのプレディケート関数を
`device/sense_data.hpp`に集める。これらは`SenseData`の**非メンバ関数**であり、
メンバ関数ではない（`SenseData`自身は`Error`に載って全レイヤーを流れる値であり、
SCSI Sense Key の解釈はdeviceレイヤーの知識であるため。メンバにすると`common/`が
SCSIを知ることになり一方向依存が崩れる。glossary.md「プレディケート関数」参照）。

**責務**: SCSI のセンス情報をドメイン値として保持し、判定をプレディケート関数として提供する。

**インターフェース**:
```cpp
struct SenseData {
    std::uint8_t sense_key = 0;
    std::uint8_t asc = 0;
    std::uint8_t ascq = 0;
    bool is_deferred = false;   // Deferred Error（応答コード 71h）か
};

// 以下はすべて device/sense_data.hpp の非メンバ関数（SenseData のメンバではない）
bool is_unit_attention(const SenseData& sense) noexcept;   // SK=6
bool is_not_ready(const SenseData& sense) noexcept;        // SK=2
bool is_blank_check(const SenseData& sense) noexcept;      // SK=8  → 未記録。リトライしない (F-13)
bool is_no_medium(const SenseData& sense) noexcept;        // SK=2 かつ ASC=3Ah
bool is_tray_open(const SenseData& sense) noexcept;        // SK=2 かつ ASC=3Ah かつ ASCQ=02h
bool is_medium_change(const SenseData& sense) noexcept;    // SK=6 かつ ASC=28h
bool is_power_on_or_reset(const SenseData& sense) noexcept; // SK=6 かつ ASC=29h

// NOT READY の理由。レディ待ち（ReadyWaiter）が次の動きを決めるのに使う
enum class NotReadyReason : std::uint8_t {
    kStartRequired,   // 04h/00h・04h/02h: START STOP UNIT で起動させる
    kBecomingReady,   // 04h/01h: Ready になる途中
    kBusy,            // 04h/07h・3Eh/00h: 別の処理・ドライブの準備の途中
    kNoMedium,        // 3Ah（02h を除く）: 媒体が無い
    kTrayOpen,        // 3Ah/02h: 媒体が無く、トレイが開いている
    kOther            // 上記以外と、NOT READY でないセンス
};
NotReadyReason not_ready_reason(const SenseData& sense) noexcept;

// 特定のブロックが読めない失敗か（SK=3 かつ ASC=11h・15h）。MEDIUM ERROR でも媒体全体の失敗（ASC=31h など）は含めない
bool is_unreadable_block(const SenseData& sense) noexcept;

// 固定形式センスバッファを解釈する。descriptor 形式 (72h/73h) は M1 では解釈しない
std::optional<SenseData> parse_sense(std::span<const std::byte> buffer) noexcept;

// 物理フォーマットの途中か（SK=2 かつ ASC=04h かつ ASCQ=04h）
bool is_format_in_progress(const SenseData& sense) noexcept;

// 媒体のフォーマットが壊れているか（ASC=31h。Sense Key と ASCQ は見ない）
bool is_medium_format_corrupted(const SenseData& sense) noexcept;

// 固定形式センスの Sense Key Specific の Progress Indication（SKSV が 1 のときだけ）
std::optional<std::uint16_t> parse_progress_indication(std::span<const std::byte> buffer) noexcept;

// REQUEST SENSE の結果
struct DriveSense {
    SenseData                    sense;
    std::optional<std::uint16_t> progress;   // Progress Indication（65536 分率）。SKSV が 0 なら nullopt
};
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `parse_sense` | `public`（非メンバ関数） | `buffer`: ドライブが返したセンスバッファ | 解釈できた`SenseData`。応答コードが 71h なら`is_deferred`を真にする | 解釈できなければ`std::nullopt` |
| `is_unit_attention`〜`is_unreadable_block`・`is_tray_open`・`is_medium_change`・`is_power_on_or_reset` | `public`（非メンバ関数） | `sense`: 判定対象 | 各条件（SK/ASC/ASCQの一致）の真偽。`is_medium_change`・`is_power_on_or_reset`は ASCQ を見ない | 失敗しない |
| `is_format_in_progress` | `public`（非メンバ関数） | `sense`: 判定対象 | SK=2・ASC=04h・ASCQ=04h なら`true` | 失敗しない |
| `is_medium_format_corrupted` | `public`（非メンバ関数） | `sense`: 判定対象 | ASC=31h なら`true`。Sense Key と ASCQ は見ない | 失敗しない |
| `parse_progress_indication` | `public`（非メンバ関数） | `buffer`: 固定形式センスバッファ | バイト 15 の bit 7（SKSV）が 1 なら、バイト 16-17 の Progress Indication | 18 バイトに満たない、または SKSV が 0 なら`std::nullopt` |
| `not_ready_reason` | `public`（非メンバ関数） | `sense`: 判定対象 | 上の`NotReadyReason`の対応。SK=2 でなければ`kOther` | 失敗しない |
| `reason_for_logical_unit_not_ready` | `-`（匿名名前空間） | `ascq`: ASC=04h のときの ASCQ | 00h・02h → `kStartRequired`、01h → `kBecomingReady`、07h → `kBusy`、それ以外 → `kOther` | 失敗しない |
| `byte_at` | `-`（匿名名前空間、`sense_data.cpp`） | `buffer`: センスバッファ。`index`: 位置 | その位置の 1 バイト | 失敗しない（範囲は呼び出し側が確かめる） |
| `is_fixed_format` | `-`（匿名名前空間） | `response_code`: Response Code（下位 7 ビット） | 固定形式（70h / 71h）なら`true` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `sense_key` | `public` | SCSI Sense Key |
| `asc` | `public` | Additional Sense Code |
| `ascq` | `public` | Additional Sense Code Qualifier |
| `is_deferred` | `public` | Deferred Error（前のコマンドのエラー。応答コード 71h）なら真。応答を返したコマンド自身のエラー（70h）なら偽 |

**依存関係**: なし

**設計上の要点**:
- 呼び出し側に `sense_key == 8` のような生値の比較を書かせない。
  **Blank Check をエラーとして扱わない**という判断を 1 箇所に閉じ込めることが目的である
- Copy Protection を示すセンス（ASC `6Fh` 系）を特別に扱わない。ほかのセンスと同じく `kDeviceIo` になり、
  F-13 のリトライの対象になる (F-03)
- `not_ready_reason()` は 3Ah の ASCQ のうち 02h だけを分け、ほかの ASCQ（00h・01h と、それ以外）はメディア無しとする。
  `is_no_medium()` が ASCQ を見ずにメディア無しと判定する範囲と揃えるためである

---

