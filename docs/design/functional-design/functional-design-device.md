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
        +test_unit_ready() Result~void~
        +start_unit(load_medium: bool) Result~void~
        +eject_medium() Result~void~
        +can_load_medium() Result~bool~
        +prevent_medium_removal() Result~void~
        +allow_medium_removal() Result~void~
        +read_capacity() Result~Capacity~
        +get_configuration() Result~Configuration~
        +read_disc_information() Result~DiscInformation~
        +read_track_information(track: uint16) Result~TrackInformation~
        +get_feature_current(feature: uint16) Result~bool~
        +read10(lba: Lba, count: uint16, out: span~byte~) Result~size_t~
        +max_transfer_blocks() uint32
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

    class ImageOpticalDevice {
        -vector~byte~ image_
        -Config config_
        -vector~InjectionState~ rules_
        +execute(cdb, data, timeout) Result~CommandOutcome~
        +capabilities() DeviceCapabilities
        +add_injection_rule(rule: InjectionRule) void
        +inject_read_error(lba: Lba, sense: SenseData) void
        -take_matching_injection(opcode: uint8, lba: optional~Lba~) optional~SenseData~
        -dispatch(opcode: uint8, cdb, data) CommandOutcome
        -execute_read_capacity(data) CommandOutcome
        -execute_read10(cdb, data) CommandOutcome
        -execute_get_configuration(cdb, data) CommandOutcome
        -execute_read_disc_information(cdb, data) CommandOutcome
        -execute_read_track_information(cdb, data) CommandOutcome
        -execute_start_stop_unit(cdb) CommandOutcome
        -execute_prevent_allow(cdb) CommandOutcome
        -unrecorded_within(lba: Lba, count: uint16) optional~Lba~
        -total_blocks() uint64
    }

    class MediaProfile {
        +uint16 current_profile
        +uint8 disc_status
        +Lba next_writable_address
        +bool next_writable_valid
        +Lba last_recorded_address
        +bool last_recorded_valid
        +optional~Lba~ unrecorded_start
        +UnrecordedRead unrecorded_read
        +uint8 last_session_state
        +optional~uint64~ capacity_blocks
        +optional~bool~ removable_medium_load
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
    }

    note for SenseData "is_unit_attention() 等の判定は\nSenseDataのメンバではなく\ndevice/sense_data.hppの非メンバ関数"

    DeviceIoLock ..> DeviceSession
    DeviceSession --> OpticalDevice
    DeviceSession ..> SenseData
    ScsiOpticalDevice ..|> OpticalDevice
    ScsiOpticalDevice --> SystemCalls
    ImageOpticalDevice ..|> OpticalDevice
    ImageOpticalDevice o-- MediaProfile
    ReadyWaiter ..> DeviceSession
    ReadyWaiter --> WaitClock
    SteadyWaitClock ..|> WaitClock
    DeviceIoLock *-- MediumWatch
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
        kToDevice     // ホスト → デバイス (WRITE 系。P1 で使う)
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
        std::uint32_t             unit_attention_retry_limit = 4;
        std::chrono::milliseconds timeout{30000};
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

**依存関係**: `OpticalDevice` / `Statistics` / `Logger` / `DeviceSession`（`begin_session`の戻り値） / `MediumWatch`

**設計上の要点**:
- `purpose` は待ち時間統計とデバッグログのラベルに使う(どのコマンド列が長く占有したかを
  特定できるようにする)
- `stats_mutex_`を`device_mutex_`と分けるのは、`DeviceSession`を保持したまま別スレッドが
  `wait_statistics()`を呼べるようにするためである
- `Config::start_stop_unit_timeout`（既定 120 秒）は `DeviceSession::start_unit()` だけが使う。
  `start_unit()` は Immed=0 で出すため、スピンアップやトレイを閉じる動作が終わるまで戻らない。
  ドライブによっては 60 秒程度かかることがあり（PRD F-17）、ほかのコマンドの `timeout`（30 秒）では打ち切ってしまう

## DeviceSession

**説明**: デバイスを触る権利を表すRAII型。`DeviceIoLock::begin_session()`からのみ
生成でき（`friend class DeviceIoLock`）、コピー・ムーブを禁止する。**「ロックを
保持していない`DeviceSession`は存在しえない」ことを型で保証する** (F-20)。
型付きのMMCコマンドはすべて本クラスのメソッドとして持つ。

**責務**: **デバイス I/O ロックを保持した状態でのみ生成できる RAII オブジェクト**として、
MMC コマンドの型付き API を提供する (F-20)。

```cpp
class DeviceSession {
public:
    ~DeviceSession() = default;   // 保持していたロックを解放する

    Result<void>              test_unit_ready();
    Result<void>              start_unit(bool load_medium);   // START STOP UNIT (Start=1, Immed=0)
    Result<void>              eject_medium();                 // START STOP UNIT (LoEj=1, Start=0, Immed=0)
    Result<bool>              can_load_medium();
    Result<void>              prevent_medium_removal();   // PREVENT ALLOW MEDIUM REMOVAL (Prevent=01b)
    Result<void>              allow_medium_removal();     // 同 (Prevent=00b)
    Result<Capacity>          read_capacity();
    Result<Configuration>     get_configuration();
    Result<DiscInformation>   read_disc_information();
    Result<TrackInformation>  read_track_information(std::uint16_t track);
    Result<bool>              get_feature_current(std::uint16_t feature);
    Result<std::size_t>       read10(Lba lba, std::uint16_t block_count, std::span<std::byte> out);
    std::uint32_t             max_transfer_blocks() const;   // A-11: 1 コマンドの上限
    // P1 で追加: write12 / synchronize_cache / mode_sense10 / mode_select10 /
    //            reserve_track / close_track_session

private:
    friend class DeviceIoLock;

    DeviceSession(OpticalDevice& device, Statistics& statistics, std::unique_lock<std::mutex> held,
                 MediumWatch& medium, std::uint32_t unit_attention_retry_limit,
                 std::chrono::milliseconds timeout, std::chrono::milliseconds start_stop_unit_timeout);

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
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~DeviceSession()`（デストラクタ） | `public` | なし | なし。保持していたロックを解放する | - |
| `test_unit_ready` | `public` | なし | なし（`Result<void>`） | コマンド失敗を`Error`として返す |
| `start_unit` | `public` | `load_medium`: トレイを閉じるか（LoEj） | なし（`Result<void>`）。`START STOP UNIT` を Start=1・LoEj=`load_medium`・Power Conditions=0・Immed=0 で、`start_stop_unit_timeout_` を渡して出す | コマンド失敗を`Error`として返す |
| `eject_medium` | `public` | なし | なし（`Result<void>`）。`START STOP UNIT` を LoEj=1・Start=0・Power Conditions=0・Immed=0 で、`timeout_` を渡して出す（F-18） | コマンド失敗を`Error`として返す |
| `can_load_medium` | `public` | なし | GET CONFIGURATIONをRT = 10b・Starting Feature Number = Removable Medium（`kFeatureRemovableMedium`）で発行し、`parse_removable_medium_load`で解釈した値（ドライブがトレイを閉じられるか） | コマンドの失敗と`parse_removable_medium_load`の失敗をそのまま返す |
| `prevent_medium_removal` | `public` | なし | なし（`Result<void>`）。PREVENT ALLOW MEDIUM REMOVAL（`kOpcodePreventAllowMediumRemoval`、6 バイト）をバイト 4 = 01h（Prevent）で出し、成功したら`medium_.set_removal_prevented(true)` | コマンド失敗を`Error`として返し、抑止中にしない |
| `allow_medium_removal` | `public` | なし | なし（`Result<void>`）。先に`medium_.set_removal_prevented(false)`とし、同じコマンドをバイト 4 = 00h（Allow）で出す | コマンド失敗を`Error`として返す |
| `read_capacity` | `public` | なし | READ CAPACITY(10)の応答（`Capacity`） | 転送が`kReadCapacity10DataSize`未満なら`kDeviceIo`（ゼロ初期化バッファを容量0として誤って返さないため） |
| `get_configuration` | `public` | なし | GET CONFIGURATIONの応答を解釈した`Configuration` | `parse_configuration`の失敗をそのまま返す |
| `read_disc_information` | `public` | なし | READ DISC INFORMATIONの応答を解釈した`DiscInformation` | `parse_disc_information`の失敗をそのまま返す |
| `read_track_information` | `public` | `track`: 対象トラック番号 | READ TRACK INFORMATIONの応答を解釈した`TrackInformation` | `parse_track_information`の失敗をそのまま返す |
| `get_feature_current` | `public` | `feature`: 問い合わせる Feature Code | GET CONFIGURATIONをRT = 10b（Starting Feature Number の Feature Descriptor だけを返す）・Starting Feature Number = `feature`で発行し、`parse_feature_current`で解釈した値 | コマンドの失敗と`parse_feature_current`の失敗をそのまま返す |
| `read10` | `public` | `lba`/`block_count`: 読み出す範囲。`out`: 転送先 | 転送したバイト数 | `max_transfer_blocks()`を超える要求はI/Oを発行せず`Error`を返す |
| `max_transfer_blocks` | `public` | なし | 1コマンドで転送できる論理ブロック数の上限（A-11） | 失敗しない |
| `DeviceSession()`（コンストラクタ） | `private` | `device`/`statistics`: 制御対象とKPIカウンタ。`held`: 取得済みのロック。`medium`: `DeviceIoLock`が持つ`MediumWatch`。`unit_attention_retry_limit`/`timeout`/`start_stop_unit_timeout`: `DeviceIoLock::Config`からそのまま渡す | - | - |
| `issue`（3引数） | `private` | `cdb`/`data`: `execute`と同じ。`lba`: `Error`に載せるLBA（位置を持たないコマンドでは`std::nullopt`） | 下の 4 引数の版に`timeout_`を渡した結果 | 同左 |
| `issue`（4引数） | `private` | 上に加え`timeout`: `execute()`へ渡すコマンドタイムアウト | `issue_within_budget()`の結果。成功なら`ua_budget_.reset()`してから返す | `issue_within_budget()`の`Error`をそのまま返す |
| `issue_within_budget` | `private` | `issue`（4引数）と同じ | `Result`が成功なら**コマンドが成功したと扱ってよい**。発行のたびに`Statistics::commands_issued`を加算し、UNIT ATTENTIONの再実行も1本と数える。下の「メディア交換の検出」のとおり、無効になった後はドライブへ送らない。予算は戻さない | 成功しなかったステータスをここで`Error`へ変換する。センスの無い失敗は`kDeviceIo`、UNIT ATTENTION でないセンスは`failure_from()`、イジェクト抑止中の 6/28/xx は`kMediaChanged`、予算を使い切ったら`kUnitAttentionExhausted`、リセットの後の PREVENT の送り直しが失敗したらその`Error` |
| `failure_from` | `private` | `sense`: UNIT ATTENTION でないセンス。`lba`: `Error`に載せる LBA | 監視中でメディアが無いセンス（`is_no_medium`）なら`medium_.report_change()`して`kMediaChanged`、それ以外は`sense_to_code`の`Error`（センスを残す） | 失敗しない |
| `prepare_retry` | `private` | `cdb`: 出し直す CDB。`sense`: 受けた UNIT ATTENTION。`lba`: `Error`に載せる LBA | なし（`Result<void>`）。成功なら`issue_within_budget()`は同じ CDB を出し直す。予算を 1 消費して`unit_attention_retries`を加算し、`reestablish_after_reset()`の結果を返す | イジェクト抑止中の 6/28/xx は`medium_.report_change()`して`kMediaChanged`。予算を使い切っていれば`kUnitAttentionExhausted`。送り直しの失敗はその`Error` |
| `reestablish_after_reset` | `private` | `cdb`: 出し直す CDB。`sense`: 受けた UNIT ATTENTION | なし（`Result<void>`）。イジェクト抑止中で 6/29/xx（`is_power_on_or_reset`）を受け、`cdb`が PREVENT ALLOW でなければ、PREVENT（Prevent=01b）を`issue_within_budget()`を通して出す（予算を戻さない）。リセットの後に続く 6/28/00 は PREVENT が受け取るため、`issue_within_budget()`を通してメディア交換として検出させる。`cdb`が PREVENT ALLOW なら送り直さない。抑止中に出し直す PREVENT ALLOW は PREVENT であり、出し直しが抑止をかけ直すためである。送り直しの入れ子はこれで 1 段までになる | 送り直しの`Error`（`kMediaChanged`を含む）を返す。`issue_within_budget()`は元のコマンドを出し直さずにそれを返す |
| `sense_to_code` | `-`（匿名名前空間） | `sense`: CHECK CONDITION のセンス | トレイが開いているセンス（`is_tray_open`）なら`kTrayOpen`、メディアが無いセンスなら`kNoMedium`、それ以外は`kDeviceIo` | 失敗しない |
| `make_single_feature_cdb` | `-`（匿名名前空間） | `feature`: Starting Feature Number | GET CONFIGURATION を RT = 10b（Starting Feature Number の Feature Descriptor だけを返す）・Starting Feature Number = `feature`・アロケーション長 16 で出す CDB。`get_feature_current`と`can_load_medium`が使う | 失敗しない |
| `make_prevent_allow_cdb` | `-`（匿名名前空間） | `prevent`: 抑止するか | PREVENT ALLOW MEDIUM REMOVAL の CDB（6 バイト。バイト 4 の Prevent が抑止なら 01b、解除なら 00b） | 失敗しない |
| `medium_changed_error` | `-`（匿名名前空間） | `sense`: 残すセンス（ドライブへ送らなかったときは無い）。`lba`: `Error`に載せる LBA | `kMediaChanged`の`Error`（`detail`は`medium changed while mounted`） | 失敗しない |
| `is_prevent_allow` | `-`（匿名名前空間） | `cdb`: CDB | オペコードが PREVENT ALLOW MEDIUM REMOVAL なら`true` | 失敗しない |
| `is_blocked` | `-`（匿名名前空間） | `medium`: `MediumWatch`。`cdb`: 発行しようとしている CDB | メディア交換を検出した後で、CDB が PREVENT ALLOW でなければ`true`（ドライブへ送らない） | 失敗しない |
| `detects_medium_change` | `-`（匿名名前空間） | `medium`: `MediumWatch`。`sense`: 受けた UNIT ATTENTION | イジェクト抑止中で 6/28/xx なら`true` | 失敗しない |
| `make_read10_cdb` | `-`（匿名名前空間） | `lba`/`block_count`: 読む範囲 | READ(10) の CDB（10 バイト。LBA はバイト 2-5、転送長はバイト 7-8） | 失敗しない |
| `make_parameter_cdb` | `-`（匿名名前空間） | `opcode`: GET CONFIGURATION / READ DISC INFORMATION などのオペコード。`allocation_length`: 受け取る応答の長さ | オペコードとアロケーション長（バイト 7-8）だけを入れた 10 バイトの CDB | 失敗しない |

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

**依存関係**: `OpticalDevice` / `Statistics` / `UnitAttentionBudget` / `MediumWatch` / `DeviceIoLock`（`friend`、生成元）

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

## ImageOpticalDevice

**説明**: メモリ上のイメージを読む `OpticalDevice`。実ドライブを使わずにテストするための
バックエンドであり、`load_image_file()` でファイルから読み込んだバイト列を保持する。
エラー注入 (F-06) の規則（`InjectionRule`）を保持し、`execute()` が発行されたCDBと
照合して人工的な失敗を返す。メディアの状態（`MediaProfile`）は`Config`経由で注入する。

**責務**: イメージファイルの保持と、エラー注入規則に基づくコマンド応答の生成。

```cpp
[[nodiscard]] Result<std::vector<std::byte>> load_image_file(const std::filesystem::path& path);

struct InjectionRule {
    std::optional<std::uint8_t> opcode;      // nulloptなら全オペコードに一致
    std::optional<Lba>          lba;         // nulloptならLBAを見ない
    std::uint32_t               skip_count = 0;   // 発火までにスキップする回数
    std::uint32_t               fire_count = 1;   // 発火する回数
    SenseData                   sense;

    [[nodiscard]] bool matches(std::uint8_t command_opcode,
                               std::optional<Lba> read_lba) const noexcept;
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

    std::optional<bool>       pow_feature = std::nullopt;  // nullopt なら POW 機能に対応しない
    std::vector<TrackProfile> tracks;                      // 空なら上の 1 トラックの値を使う

    std::uint8_t                 last_session_state = 3;            // State of Last Session（11b = Complete）
    std::optional<std::uint64_t> capacity_blocks = std::nullopt;    // READ CAPACITY の総ブロック数。nullopt ならイメージの大きさ
    std::optional<bool>          removable_medium_load = std::nullopt;  // nullopt なら Removable Medium Feature を持たない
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

class ImageOpticalDevice final : public OpticalDevice {
public:
    struct Config {
        std::uint32_t max_transfer_blocks = 128;
        MediaProfile  media;
    };

    explicit ImageOpticalDevice(std::vector<std::byte> image);
    ImageOpticalDevice(std::vector<std::byte> image, Config config);

    Result<CommandOutcome> execute(std::span<const std::byte> cdb, DataBuffer& data,
                                   std::chrono::milliseconds timeout) override;

    [[nodiscard]] DeviceCapabilities capabilities() const override;

    void add_injection_rule(InjectionRule rule);
    void inject_read_error(Lba lba, SenseData sense);

private:
    struct InjectionState {
        InjectionRule rule;
        std::uint32_t seen = 0;

        [[nodiscard]] bool should_fire() noexcept;
    };

    [[nodiscard]] std::optional<SenseData> take_matching_injection(
        std::uint8_t opcode, std::optional<Lba> read_lba) noexcept;

    [[nodiscard]] CommandOutcome dispatch(std::uint8_t opcode, std::span<const std::byte> cdb,
                                          DataBuffer& data) const;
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

    [[nodiscard]] std::optional<Lba> unrecorded_within(Lba lba,
                                                       std::uint16_t block_count) const noexcept;

    [[nodiscard]] TrackProfile track_profile(std::uint32_t track) const noexcept;

    [[nodiscard]] std::uint64_t total_blocks() const noexcept;

    std::vector<std::byte>       image_;
    Config                        config_;
    std::vector<InjectionState>   rules_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `load_image_file`（非メンバ関数） | `public` | `path`: イメージファイルのパス | 読み込んだバイト列 | 読めなければ`kDeviceNotFound`または`kDeviceIo` |
| `InjectionRule::matches` | `public` | `command_opcode`: 実行しようとしているCDBのオペコード。`read_lba`: READ(10)の開始LBA（他のコマンドでは`std::nullopt`） | 規則の対象になるコマンドかどうか（発火回数は見ない） | 失敗しない |
| `ImageOpticalDevice()`（コンストラクタ、1引数） | `public explicit` | `image`: イメージのバイト列 | 既定の`Config`で構築する | - |
| `ImageOpticalDevice()`（コンストラクタ、2引数） | `public` | 上記に加え`config`: 転送上限とメディア状態（ムーブして持つ） | - | - |
| `execute` | `public override` | `OpticalDevice::execute`と同じ | 規則に一致すれば注入したエラー、それ以外は`dispatch()`の結果 | - |
| `capabilities` | `public override` | なし | `config_.max_transfer_blocks`を持つ`DeviceCapabilities` | 実装依存 |
| `add_injection_rule` | `public` | `rule`: 追加する規則 | なし | 規則は追加順に評価し、最初に発火したものを返す |
| `inject_read_error` | `public` | `lba`: 対象LBA。`sense`: 返すセンス | なし | 「特定のLBAのREAD(10)を1回だけ失敗させる」糖衣（`add_injection_rule`を1回呼ぶのと同じ） |
| `InjectionState::should_fire` | `private` | なし | `skip_count`を消化した後、`fire_count`の範囲内かどうか | 失敗しない |
| `take_matching_injection` | `private` | `opcode`/`read_lba`: 照合対象 | 一致し発火すべき規則があれば、その`SenseData` | 失敗しない |
| `dispatch` | `private` | `opcode`: オペコード。`cdb`/`data`: 発行内容 | オペコードに応じた`execute_*`へ振り分けた結果。TEST UNIT READY は GOOD | 未対応オペコードは失敗を表す`CommandOutcome` |
| `execute_start_stop_unit` | `private static` | `cdb`: 発行された CDB | `START STOP UNIT` を受け付けた GOOD。トレイや回転の状態は持たないため、Start・LoEj の値で応答を変えない | CDB が 6 バイトに満たなければ SK=5 / ASC=24h |
| `execute_prevent_allow` | `private static` | `cdb`: 発行された CDB | PREVENT ALLOW MEDIUM REMOVAL を受け付けた GOOD。抑止の状態は持たないため、Prevent の値で応答を変えない | CDB が 6 バイトに満たなければ SK=5 / ASC=24h |
| `execute_read_capacity`〜`execute_read_track_information` | `private` | `cdb`/`data`: 発行内容 | `media`（`MediaProfile`）から組み立てた応答。GET CONFIGURATIONは、RT = 10b で Starting Feature Number が POW 機能（0038h）のときは`pow_feature`があればその Current を持つ Feature Descriptor を、Removable Medium（0003h）のときは`removable_medium_load`があれば Current = 1 で 4 バイト目の bit 4（Load）にその値を入れた Feature Descriptor を付け、それ以外は Feature Header だけを返す。READ DISC INFORMATIONの最終トラック番号は`tracks`があればその数、無ければ`last_track`で、byte 2 の bit 3-2 に`last_session_state`を書く。READ CAPACITYは`capacity_blocks`があればそれを、無ければイメージの大きさを総ブロック数とする（READ(10) の範囲はイメージの大きさのまま。総ブロック数より後ろを読めるドライブを模擬する）。READ TRACK INFORMATIONは`track_profile()`の値（Free Blocks を含む）を返す | 要求が短すぎる等の形式不備を表す`CommandOutcome` |
| `track_profile` | `private` | `track`: トラック番号 | `tracks`が空なら、どの番号にも`MediaProfile`の 1 トラックの値（セッション 1、`track_size`が 0 ならイメージ全体の大きさ）。`tracks`があれば`track`番目の値、範囲外（0 またはトラック数超）なら既定値の`TrackProfile`（開始位置・大きさ 0、有効ビットなし） | 失敗しない |
| `unrecorded_within` | `private` | `lba`/`block_count`: 読み出そうとしている範囲 | 範囲内に未記録開始位置があれば、その位置 | 失敗しない |
| `total_blocks` | `private` | なし | イメージ全体のブロック数 | 失敗しない |
| `transfer_length` | `-`（匿名名前空間） | `cdb`: 発行された CDB。`data`: 転送先。`response_size`: 応答の全長 | CDB のアロケーション長（バイト 7-8）と`response_size`の小さい方 | CDB が短い、または転送先がその長さに足りなければ`std::nullopt` |
| `make_good` | `-`（匿名名前空間） | `transferred`: 転送したバイト数 | GOOD ステータスの`CommandOutcome` | 失敗しない |
| `put_feature_descriptor` | `-`（匿名名前空間） | `response`: GET CONFIGURATION の応答の書き込み先。`feature`: Feature Code。`current`: Current ビット。`flags`: 4 バイト目 | なし（`void`）。Feature Header の直後に 8 バイトの Feature Descriptor（Feature Code・Current・Additional Length 4・4 バイト目）を書く | 失敗しない |
| `make_check_condition` | `-`（匿名名前空間） | `sense`: 返すセンス | CHECK CONDITION とそのセンスを持つ`CommandOutcome`（転送 0） | 失敗しない |
| `make_illegal_request` | `-`（匿名名前空間） | `asc`: 返す ASC | センスキー ILLEGAL REQUEST と`asc`の CHECK CONDITION | 失敗しない |
| `read10_lba` | `-`（匿名名前空間） | `cdb`: 発行された CDB | READ(10) の CDB なら開始 LBA。注入規則の照合に使う | READ(10) でないか CDB が短ければ`std::nullopt` |
| `read_all` | `-`（匿名名前空間） | `stream`: 開いたイメージファイル。`size`: ファイルの大きさ | 読めた分のバイト列（`load_image_file`が使う） | 失敗しない（読めた長さで切る） |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `image_` | `private` | 保持しているイメージのバイト列 |
| `config_` | `private` | 転送上限とメディア状態（`MediaProfile`） |
| `rules_` | `private` | 登録済みのエラー注入規則と、各規則の発火状況 |

**依存関係**: `OpticalDevice`（基底）

**設計上の要点**:
- **`MediaProfile`は`current_profile`（GET CONFIGURATION由来）と`disc_status`（READ DISC
  INFORMATION由来）の組み合わせを検証しない**。実機でも両者は独立に壊れうるため、
  食い違う組み合わせも作れるままにする（`identify_media`が片方の失敗だけで
  もう片方の判定を止めないのと同じ理由。「MediaInfo / identify_media」設計上の要点参照）

## MediaInfo / identify_media

**説明**: `MediaType`/`DiscStatus`/`MediaInfo`の由来はいずれもMMCコマンドの応答
である。応答バイト列を値型へ写す純関数を同じ場所（`media_info.hpp`）に置き、
`DeviceSession`を介さずに全分岐を検証できるようにする。`identify_media()`
（`media_probe.hpp`）は、GET CONFIGURATION / READ DISC INFORMATION /
READ CAPACITY(10)の3本から`MediaInfo`を組み立てる唯一の入口である。

**責務**: 3 つの MMC コマンドの応答を解釈し、メディアの種別・状態・容量を確定する (F-05)。あわせて、ドライブのトラックの Free Blocks から空きのブロック数を求める。

```cpp
// device/media_info.hpp: 応答の解釈は純関数として置く。
// デバイスもロックも要らないため、単体で検査できる
Result<Configuration>   parse_configuration(std::span<const std::byte> response);
Result<DiscInformation> parse_disc_information(std::span<const std::byte> response);
Result<TrackInformation> parse_track_information(std::span<const std::byte> response);
Result<bool>            parse_feature_current(std::span<const std::byte> response,
                                              std::uint16_t feature);
Result<bool>            parse_removable_medium_load(std::span<const std::byte> response);
MediaType               media_type_of(std::uint16_t current_profile) noexcept;
bool                    is_unsupported_media(MediaType type) noexcept;

inline constexpr std::uint16_t kProfileBdRSequential = 0x0041;      // BD-R SRM
inline constexpr std::uint16_t kFeatureRemovableMedium = 0x0003;    // Removable Medium Feature
inline constexpr std::uint16_t kFeatureBdRPseudoOverwrite = 0x0038; // BD-R POW 機能

// device/media_probe.hpp: コマンドの発行と失敗時の方針をまとめる
Result<MediaInfo> identify_media(DeviceSession& session, Logger& logger);

// ロックからセッションを開き、識別し終えたら閉じる
Result<MediaInfo> identify_media(DeviceIoLock& lock, Logger& logger);

// 全トラックの Free Blocks の和
Result<std::uint64_t> count_free_blocks(DeviceSession& session);
```

**非メンバ関数一覧**:

| メソッド | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `identify_media` | `session`: デバイスセッション。`logger`: WARNING記録先 | 組み立てた`MediaInfo`。現在のプロファイルが BD-R SRM（`kProfileBdRSequential`）のときだけ POW 機能を`get_feature_current()`で問い合わせ、current でなければ`sequential_without_pow`を真にする | `READ CAPACITY(10)`の失敗だけが致命的（Disc Status が空なら致命的にせず、`total_blocks`を 0 のまま返す）。`GET CONFIGURATION`/`READ DISC INFORMATION`の失敗はWARNINGを残して続け、対応欄を`kUnknown`/`kOther`のままにする。POW 機能の問い合わせの失敗は WARNING を残し、POW でない（`sequential_without_pow`が真）とみなす |
| `identify_media`（`DeviceIoLock`を受ける版） | `lock`: デバイスI/Oロック。`logger`: WARNING記録先 | `begin_session("media")`で開いたセッションを上の版へ渡した結果。返る前にセッションを閉じる | 上の版と同じ |
| `count_free_blocks` | `session`: デバイスセッション | READ DISC INFORMATION で最終トラック番号を得て、トラック 1 から最終トラックまでの READ TRACK INFORMATION の Free Blocks を足した値。Free Space Table の値が FFFFFFFFh の partition の空きを求めるために`MountLifecycle`が呼ぶ（functional-design-fs.md「FileSystem」の設計上の要点） | READ DISC INFORMATION か READ TRACK INFORMATION の失敗をそのまま返す |
| `parse_configuration` | `response`: GET CONFIGURATIONの応答バイト列 | 解釈した`Configuration` | 応答が`kConfigurationHeaderSize`に満たなければ`kDeviceIo` |
| `parse_disc_information` | `response`: READ DISC INFORMATIONの応答バイト列 | 解釈した`DiscInformation`。`last_session_complete`は byte 2 の State of Last Session（bit 3-2）が 11b（Complete）のとき`true` | 応答が`kDiscInformationMinSize`に満たなければ`kDeviceIo` |
| `parse_track_information` | `response`: READ TRACK INFORMATIONの応答バイト列 | 解釈した`TrackInformation`。セッション番号は LSB（3 バイト目）と MSB（33 バイト目）から組み立て、MSB を含まない短い応答では LSB だけを使う。`free_blocks`は 16〜19 バイト目の Free Blocks | 応答が`kTrackInformationMinSize`に満たなければ`kDeviceIo` |
| `parse_feature_current` | `response`: GET CONFIGURATION（RT = 10b）の応答バイト列。`feature`: 求めた Feature Code | Feature Descriptor の Feature Code が`feature`と一致すればその Current ビット（Feature Descriptor の 2 バイト目の bit 0）。Feature Header だけの応答（機能に対応しないドライブ）と、Feature Code が一致しない応答は`false` | 応答が`kConfigurationHeaderSize`に満たなければ`kDeviceIo` |
| `parse_removable_medium_load` | `response`: GET CONFIGURATION（RT = 10b・Starting Feature Number 0003h）の応答バイト列 | ヘッダの直後に Feature Code 0003h の Feature Descriptor があり、Feature Descriptor の 4 バイト目まで含まれていれば、その bit 4（Load。ドライブがトレイを閉じられるか）。Feature Descriptor が無い・Feature Code が一致しない・4 バイト目が無い応答は`false` | 応答が`kConfigurationHeaderSize`に満たなければ`kDeviceIo` |
| `media_type_of` | `current_profile`: GET CONFIGURATIONのCurrent Profile | MMC-6 Table 92 の Profile Name の字面で写した`MediaType`。`BD-`で始まるもの（0040h〜0043h）は`kBdRom`/`kBdR`/`kBdRe`、`CD-`で始まるもの（0008h〜000Ah）は`kCd`、`DVD`で始まるもの（0010h〜0018h・001Ah・001Bh・002Ah・002Bh）は`kDvd`、`HD DVD`で始まるもの（0050h〜0053h・0058h・005Ah）は`kHdDvd`、Removable disk・MO Erasable・Optical Write-Once・AS-MO（0002h〜0005h）は`kRemovableDisk` | それ以外（Reserved・Obsolete・Legacy・0000h・FFFFh）は`kUnknown` |
| `is_unsupported_media` | `type`: 媒体の種類 | `kCd`/`kDvd`/`kHdDvd`/`kRemovableDisk`（Blu-ray 以外の媒体）なら`true` | 失敗しない |
| `may_have_unrecorded_area` | `media`: `MediaInfo` | 記録済み範囲を切り取る媒体かどうか（F-19）。`sequential_without_pow`をそのまま返す | 失敗しない |
| `to_string(MediaType)` / `to_string(DiscStatus)` | 変換したい列挙値 | 空でないASCII文字列 | 失敗しない |
| `too_short`（匿名名前空間） | `command`: コマンド名。`expected`/`actual`: 必要な長さと実際の長さ | 応答が短いことを示す`kDeviceIo`の`Error`（`detail`にコマンド名と両方の長さ） | 失敗しない |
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
    explicit UnitAttentionBudget(std::uint32_t limit);  // MountOptions::ua_retry_limit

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
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `parse_sense` | `public`（非メンバ関数） | `buffer`: ドライブが返したセンスバッファ | 解釈できた`SenseData` | 解釈できなければ`std::nullopt` |
| `is_unit_attention`〜`is_unreadable_block`・`is_tray_open`・`is_medium_change`・`is_power_on_or_reset` | `public`（非メンバ関数） | `sense`: 判定対象 | 各条件（SK/ASC/ASCQの一致）の真偽。`is_medium_change`・`is_power_on_or_reset`は ASCQ を見ない | 失敗しない |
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

**依存関係**: なし

**設計上の要点**:
- 呼び出し側に `sense_key == 8` のような生値の比較を書かせない。
  **Blank Check をエラーとして扱わない**という判断を 1 箇所に閉じ込めることが目的である
- Copy Protection を示すセンス（ASC `6Fh` 系）を特別に扱わない。ほかのセンスと同じく `kDeviceIo` になり、
  F-13 のリトライの対象になる (F-03)
- `not_ready_reason()` は 3Ah の ASCQ のうち 02h だけを分け、ほかの ASCQ（00h・01h と、それ以外）はメディア無しとする。
  `is_no_medium()` が ASCQ を見ずにメディア無しと判定する範囲と揃えるためである

---

