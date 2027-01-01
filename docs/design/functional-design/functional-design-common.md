# 機能設計書: 共通基盤

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
共通基盤のクラス図とクラス詳細（責務・インターフェース・依存関係・設計上の要点）を定める。

親文書との境界は次のとおり:

- **本書に書く**: 共通基盤に属する各クラスの設計
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。横断的な話題
  （データモデル定義・アルゴリズム設計・エラーハンドリング）は
  `functional-design-data-model.md`・`functional-design-algorithms.md`・
  `functional-design-error-handling.md`にある

---

## クラス図

```mermaid
classDiagram
    class LogLevel {
        <<enumeration>>
        kError
        kWarn
        kInfo
        kDebug
        kTrace
    }

    class Logger {
        -atomic~LogLevel~ level_
        -vector~unique_ptr~Sink~~ sinks_
        -mutex mutex_
        +set_level(level: LogLevel) void
        +add_sink(sink: SinkPtr) void
        +enabled(level: LogLevel) bool
        +log(level: LogLevel, loc: source_location, msg: string_view) void
    }

    class Sink {
        <<interface>>
        +write(level: LogLevel, msg: string_view) void
    }

    class StderrSink {
        +write(level: LogLevel, msg: string_view) void
    }

    class SyslogSink {
        -Writer writer_
        +write(level: LogLevel, msg: string_view) void
        +to_syslog(priority: int, line: const char*)$ void
    }

    class MemorySink {
        -vector~string~ records_
        -size_t capacity_
        +write(level: LogLevel, msg: string_view) void
        +records() span~const string~
    }

    class Statistics {
        +atomic~uint64~ commands_issued
        +atomic~uint64~ bytes_read
        +atomic~uint64~ bytes_used
        +atomic~uint64~ cache_hits
        +atomic~uint64~ cache_misses
        +atomic~uint64~ cache_evictions
        +atomic~uint64~ retries
        +atomic~uint64~ unit_attention_retries
        +atomic~uint64~ metadata_extent_bytes
        +atomic~uint64~ chunk_bytes
        +atomic~uint64~ transfer_bytes
        +atomic~uint64~ flush_rounds
        +atomic~uint64~ flush_rounds_started
        +atomic~uint64~ flush_throttles
        +atomic~uint64~ flushed_ecc_blocks
        +atomic~uint64~ flushed_data_bytes
        +atomic~uint64~ padding_flush_interval
        +atomic~uint64~ padding_dirty_limit
        +atomic~uint64~ padding_low_space
        +atomic~uint64~ padding_unmount
        +atomic~uint64~ fallocate_calls
        +atomic~uint64~ fallocate_bytes
        +snapshot() StatisticsView
    }

    class SocketCalls {
        <<interface>>
        +open_socket(is_blocking: bool) int
        +bind_name(fd: int, name: string) int
        +listen_on(fd: int) int
        +accept_waiting(fd: int) int
        +connect_name(fd: int, name: string) int
        +peer_of(fd: int, out: PeerProcess*) int
        +send_text(fd: int, text: string_view) long
        +receive_text(fd: int, out: span~char~) long
        +close_fd(fd: int) int
        +wait_briefly() void
        +last_errno() int
    }

    class PosixSocketCalls

    class ScopedFd {
        -SocketCalls* calls_
        -int fd_
        +get() int
    }

    class PeerProcess {
        +int pid
        +uint32 uid
    }

    class MountEntry {
        +string mountpoint
        +string source
        +optional~uint32~ user_id
    }

    class UnmountOutcome {
        <<enumeration>>
        kSucceeded
        kNotFlushed
        kMediumChanged
        kSessionFailed
    }

    PosixSocketCalls ..|> SocketCalls
    SocketCalls ..> PeerProcess
    ScopedFd --> SocketCalls
    Logger *-- Sink
    Logger ..> LogLevel
    Sink <|.. StderrSink
    Sink <|.. SyslogSink
    Sink <|.. MemorySink
```

> **`enabled(level)` によるレベル判定はメッセージの整形より前に行う** (F-12)。
> 呼び出し側は `if (log.enabled(LogLevel::kDebug)) { ... }` の形か、
> それを包むマクロを用い、破棄されるメッセージの整形コストを払わない。
> `MemorySink` はユニットテストがログ出力を検証するためのものである。

## Logger

**説明**: レベルフィルタつきのログ出力。メッセージの整形は`enabled()`が`true`を
返したあとに行い、破棄されるメッセージの整形コストを払わない。`Logger`は
ロック階層の最内に位置し、上位レイヤーを呼ばない (F-20)。出力先は`Sink`の
多態で差し替える（「Sink」節を参照）。

**責務**: レベルフィルタつきのログ出力を提供する (F-12)。

```cpp
class Logger {
public:
    Logger() = default;

    void set_level(LogLevel level) noexcept;

    void add_sink(std::unique_ptr<Sink> sink);

    // メッセージの整形より前に呼ぶこと (F-12)
    [[nodiscard]] bool enabled(LogLevel level) const noexcept;

    void log(LogLevel level, const std::source_location& location, std::string_view message);

private:
    std::atomic<LogLevel>              level_{LogLevel::kInfo};
    mutable std::mutex                 mutex_;
    std::vector<std::unique_ptr<Sink>> sinks_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `Logger()`（コンストラクタ） | `public` | なし | 既定レベル`kInfo`、シンク無しで構築する | - |
| `set_level` | `public` | `level`: 以後出力対象とする重大度の下限 | なし（`void`） | 失敗しない |
| `add_sink` | `public` | `sink`: 追加する出力先の所有権 | なし（`void`）。`sinks_`へ1件追加する | 失敗しない |
| `enabled` | `public` | `level`: 判定したい重大度 | 指定レベルが出力対象であれば`true`。**メッセージの整形より前に呼ぶこと** (F-12) | 失敗しない |
| `log` | `public` | `level`: 重大度。`location`: 呼び出し元位置。`message`: 出力する1行 | なし（`void`）。レベルが出力対象でなければ何もしない。対象なら、呼び出し元のファイル名（ディレクトリ部を落とす）・行番号・`message`を並べた1行を全`Sink`へ`write()`する | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `level_` | `private` | 以後出力対象とする重大度の下限。`std::atomic`のため`mutex_`無しで読める |
| `mutex_` | `private` | `sinks_`への追加・走査を守るロック |
| `sinks_` | `private` | 登録済みの出力先の所有権付き一覧 |

**依存関係**: `Sink`。**ロック階層の最内**に位置し、上位レイヤーを呼ばない (F-20)

**設計上の要点**:
- **レベル判定を整形より前に行う**。破棄されるメッセージの整形コストを払わない (F-12)
- ログローテーションは行わない(journald / logrotate の責務。スコープ外)
- 呼び出し元のファイル名はディレクトリ部を落として出す。ログ 1 行を短く保つためである。落とすのは最後の`/`の後ろを取る式 1 つで行い、
  区切りが無いときは`rfind`が返す`npos`に 1 を足して 0 になることを使う。分岐を持たないため、パスの形による網羅漏れが起きない
- **メッセージは英語(ASCII)で組み立てる**(PRD 言語ポリシー / F-12)。
  数値は `std::to_string()` などで文字列にして連結し、`std::setlocale` は使わない。ソースコード上のコメントは日本語のままでよい
- `Error::detail` が保持する説明文字列も英語とする。ログへそのまま流れるため
  (`functional-design-error-handling.md`「内部エラー型」を参照)

## Sink

**説明**: ログの出力先を多態で差し替えるための抽象基底。`StderrSink`（標準エラー
出力）、`SyslogSink`（`syslog(3)`）、`MemorySink`（メモリ上への蓄積。ユニットテストが
ログ出力を検証するために使う）の3つの具象実装を持つ。`rurifs` では、どれを使うかを
`make_default_sink()`が起動オプションから決める (F-12)。

**責務**: `Logger::log()`が整形した1行を、具象実装ごとの方法で書き出す。

```cpp
class Sink {
public:
    virtual ~Sink() = default;

    virtual void write(LogLevel level, std::string_view message) = 0;
};

class StderrSink final : public Sink {
public:
    void write(LogLevel level, std::string_view message) override;
};

class SyslogSink final : public Sink {
public:
    using Writer = void (*)(int priority, const char* line);

    explicit SyslogSink(Writer writer = &SyslogSink::to_syslog) noexcept;

    void write(LogLevel level, std::string_view message) override;

    static void to_syslog(int priority, const char* line) noexcept;

private:
    Writer writer_;
};

[[nodiscard]] std::unique_ptr<Sink> make_default_sink(bool foreground);

class MemorySink final : public Sink {
public:
    explicit MemorySink(std::size_t capacity);

    void write(LogLevel level, std::string_view message) override;

    std::span<const std::string> records() const;

private:
    std::vector<std::string> records_;
    std::size_t               capacity_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~Sink()`（デストラクタ） | `public virtual` | なし | なし | - |
| `Sink::write` | `public pure virtual` | `level`: 重大度。`message`: 整形済みの1行 | なし（`void`） | 実装依存。基底は純粋仮想 |
| `StderrSink::write` | `public override` | 同上 | なし（`void`）。標準エラー出力へ書く | 失敗しない |
| `SyslogSink()`（コンストラクタ） | `public explicit` | `writer`: priority と 1 行を受け取る書き手。既定は`to_syslog` | - | - |
| `SyslogSink::write` | `public override` | `level`: 重大度。`message`: 整形済みの1行 | なし（`void`）。「レベル名 本文」の 1 行を、`syslog_priority()`で写した priority とともに`writer_`へ渡す | 失敗しない |
| `SyslogSink::to_syslog` | `public static` | `priority`: syslog の priority。`line`: 書く 1 行 | なし（`void`）。`syslog(priority, "%s", line)`を呼ぶ | 失敗しない（受け口が無ければ glibc が黙って捨てる） |
| `to_string(LogLevel)`（非メンバ関数） | - | `level`: 重大度 | `ERROR`/`WARN`/`INFO`/`DEBUG`/`TRACE`。各`Sink`が行頭に置くレベル名。列挙に無い値は`UNKNOWN` | 失敗しない |
| `syslog_priority`（匿名名前空間） | - | `level`: 重大度 | kError→`LOG_ERR`、kWarn→`LOG_WARNING`、kInfo→`LOG_INFO`、kDebug・kTrace→`LOG_DEBUG`。列挙に無い値は`LOG_DEBUG` | 失敗しない |
| `make_default_sink`（非メンバ関数） | - | `foreground`: foreground 実行（`-f` / `-d`）か | foreground なら`StderrSink`、そうでなければ`SyslogSink` | 失敗しない |
| `MemorySink()`（コンストラクタ） | `public explicit` | `capacity`: 保持する最大件数。0を与えると何も保持しない | - | - |
| `MemorySink::write` | `public override` | `level`: 重大度。`message`: 整形済みの1行 | なし（`void`）。`records_`へ1件追加する。`capacity_`を超えた分は古いものから捨てる | 失敗しない |
| `MemorySink::records` | `public` | なし | 蓄積済みの行の一覧 | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `writer_`（`SyslogSink`） | `private` | priority と 1 行を受け取る書き手 |
| `records_`（`MemorySink`） | `private` | 蓄積済みの整形済み行。`capacity_`を超えた分は保持しない |
| `capacity_`（`MemorySink`） | `private` | 保持する最大件数 |

**依存関係**: なし

**設計上の要点**:
- `MemorySink` はユニットテストがログ出力を検証するためのもの
- **既定は syslog、foreground 実行では標準エラーへ切り替える** (F-12)。`-f` を付けないと
  `fuse_daemonize()` が標準エラーを`/dev/null`へつなぎ替えるため、標準エラーには残らない。
  `main.cpp`は`openlog("rurifs", LOG_PID, LOG_DAEMON)`の後、`startup()`より前に
  `Logger::set_level()`と`add_sink(make_default_sink(...))`を行い、マウント処理中のログも残す
- `SyslogSink`の書き手を差し替えられるのは、ユニットテストが priority と 1 行を
  syslog を経ずに確かめるためである（`BlockCache::ReadBarrier`と同じ関数ポインタの形）
- `rurifs-dump`は`Sink`を登録せず、ログを捨てる。解析の失敗と対応範囲の判定はレポートに出る (F-11) ため、
  ログとして重ねて出さない

## Statistics

**説明**: 発行コマンド数・転送バイト数などの実行時カウンタ。更新は
`memory_order_relaxed`で行い、ホットパスにロックを持ち込まない (F-20)。

**責務**: 発行コマンド数・転送バイト数・キャッシュヒット率・リトライ回数、および
メタデータ読み込み KPI の分母を集計する。

**インターフェース**:
```cpp
struct Statistics {
    std::atomic<std::uint64_t> commands_issued{0};
    std::atomic<std::uint64_t> bytes_read{0};    // 読み出した総バイト数
    std::atomic<std::uint64_t> bytes_used{0};    // うちメタデータとして使用した分
    std::atomic<std::uint64_t> cache_hits{0};
    std::atomic<std::uint64_t> cache_misses{0};
    std::atomic<std::uint64_t> cache_evictions{0};  // `BlockCache`が上限を守るために捨てたブロック数 (F-08)
    std::atomic<std::uint64_t> retries{0};   // F-13 の読み出しリトライ (RetryingBlockReader)
    std::atomic<std::uint64_t> unit_attention_retries{0};  // F-10 の再実行 (DeviceSession)

    // メタデータ読み込み KPI の分母（`functional-design-algorithms.md`「メタデータのチャンク計画」参照）
    std::atomic<std::uint64_t> metadata_extent_bytes{0};  // 正規化後・隙間吸収前の合計
    std::atomic<std::uint64_t> chunk_bytes{0};            // 計画単位。64 KiB 整数倍へ正規化後
    std::atomic<std::uint64_t> transfer_bytes{0};         // 発行単位。デバイス上限で抑えた実効値

    // 書き出し（F-25。Flusher が加算する）
    std::atomic<std::uint64_t> flush_rounds{0};           // 成功した書き出しの回数
    std::atomic<std::uint64_t> flush_rounds_started{0};   // 始めた書き出しの回数（書くものが無い・失敗したものを含む）
    std::atomic<std::uint64_t> flush_throttles{0};        // write(2) の応答を保留した回数
    std::atomic<std::uint64_t> flushed_ecc_blocks{0};     // 書き出した ECC ブロックの数
    std::atomic<std::uint64_t> flushed_data_bytes{0};     // 書き出した実データのバイト数
    // ゼロで埋めたバイト数の契機別の内訳
    std::atomic<std::uint64_t> padding_flush_interval{0};
    std::atomic<std::uint64_t> padding_dirty_limit{0};
    std::atomic<std::uint64_t> padding_low_space{0};
    std::atomic<std::uint64_t> padding_unmount{0};
    std::atomic<std::uint64_t> fallocate_calls{0};
    std::atomic<std::uint64_t> fallocate_bytes{0};

    StatisticsView snapshot() const;   // 一貫性のない瞬間値でよい
};

// snapshot() の戻り値。Statistics は std::atomic を持つためコピーできない。
// 表示・集計側はこの値型だけを扱う
struct StatisticsView {
    std::uint64_t commands_issued = 0;
    std::uint64_t bytes_read = 0;
    std::uint64_t bytes_used = 0;
    std::uint64_t cache_hits = 0;
    std::uint64_t cache_misses = 0;
    std::uint64_t cache_evictions = 0;
    std::uint64_t retries = 0;
    std::uint64_t unit_attention_retries = 0;
    std::uint64_t metadata_extent_bytes = 0;
    std::uint64_t chunk_bytes = 0;
    std::uint64_t transfer_bytes = 0;
    std::uint64_t flush_rounds = 0;
    std::uint64_t flush_rounds_started = 0;
    std::uint64_t flush_throttles = 0;
    std::uint64_t flushed_ecc_blocks = 0;
    std::uint64_t flushed_data_bytes = 0;
    std::uint64_t padding_flush_interval = 0;
    std::uint64_t padding_dirty_limit = 0;
    std::uint64_t padding_low_space = 0;
    std::uint64_t padding_unmount = 0;
    std::uint64_t fallocate_calls = 0;
    std::uint64_t fallocate_bytes = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `snapshot` | `public` | なし | 各カウンタの現在値（`StatisticsView`）。カウンタ間の整合は保証しない | 失敗しない |
| `add_counter`（非メンバ関数） | `public`（`struct`外の非メンバ関数） | `counter`: 加算対象。`amount`: 加算量 | なし（`void`）。加算の順序に意味は無いため`memory_order_relaxed`を用いる | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `commands_issued` | `public` | `DeviceSession`が発行地点で加算する、発行済みコマンドの総数 |
| `bytes_read` | `public` | 読み出した総バイト数 |
| `bytes_used` | `public` | うちメタデータとして使用した分 |
| `cache_hits` | `public` | キャッシュヒット数 |
| `cache_misses` | `public` | キャッシュミス数 |
| `cache_evictions` | `public` | `BlockCache`が上限を守るために捨てたブロック数 (F-08)。ヒット・ミスとは別勘定にする |
| `retries` | `public` | F-13 の読み出しリトライ回数（`RetryingBlockReader`が加算） |
| `unit_attention_retries` | `public` | F-10 の再実行回数（`DeviceSession`が加算） |
| `metadata_extent_bytes` | `public` | メタデータ読み込みKPIの分母。正規化後・隙間吸収前の合計。`MetadataPrefetcher::cache()`がツリー構築ごとに1回設定する |
| `chunk_bytes` | `public` | 計画単位。64 KiB 整数倍へ正規化後 |
| `transfer_bytes` | `public` | 発行単位。デバイス上限で抑えた実効値。KPIの分母として使う |
| `flush_rounds` | `public` | 成功した書き出し（ラウンド）の回数（F-25。`Flusher`が加算） |
| `flush_rounds_started` | `public` | 始めた書き出し（ラウンド）の回数。書くものが無かったラウンドと失敗したラウンドも数える（F-25。`Flusher::run()`が加算する） |
| `flush_throttles` | `public` | `write(2)`の応答を保留した回数（F-25。ライトバックスロットリング） |
| `flushed_ecc_blocks` / `flushed_data_bytes` | `public` | 書き出した ECC ブロックの数と、そのうち実データのバイト数（F-25） |
| `padding_flush_interval` / `padding_dirty_limit` / `padding_low_space` / `padding_unmount` | `public` | ゼロで埋めたバイト数の、契機別の内訳（F-25）。`padding_low_space`は空きのための 2 つの契機の分。和がパディングで浪費したバイト数 |
| `fallocate_calls` / `fallocate_bytes` | `public` | `fallocate(2)` の呼び出し回数と要求バイト数の和（F-31。`FileEditor::allocate`が数える） |

`StatisticsView`（`snapshot()`の戻り値）は`Statistics`と同じフィールドを
`std::atomic`を外した値型で持つ。`Statistics`が`std::atomic`を持つためコピー
できないのに対し、`StatisticsView`は表示・集計側が扱う値型である。

**依存関係**: なし

**設計上の要点**:
- 更新は `memory_order_relaxed`。ホットパスにロックを持ち込まない (F-20)。
  加算は非メンバ関数 `add_counter()` を通す
- **`cache_evictions` を `cache_hits`/`cache_misses` とは別勘定にする**。ミスが多いのが
  初回参照によるものか、一度読んだものを捨てた結果かを出力から区別できるようにする
- **`retries` と `unit_attention_retries` を分ける**。UNIT ATTENTION はコマンドが
  実行されなかったことを意味し、読み出しの失敗ではない (F-10)。混ぜると、どちらが
  起きたのか出力から分からなくなる。加算するのは前者が `RetryingBlockReader`、
  後者が `DeviceSession` であり、それぞれ 1 箇所に限る
- KPI(READ 発行回数、スループット、キャッシュ効率)の実測に用いる。
  `snapshot()` は個々のカウンタ間の整合を保証しない
- `commands_issued` は **`DeviceSession` が発行地点で加算する**。呼び出し側では加算しない。
  F-13 のリトライと F-19 の ECC ブロック単位の読み直しによる発行を数え漏らさないため
- `metadata_extent_bytes` / `chunk_bytes` / `transfer_bytes` は `MetadataPrefetcher::cache()` が
  ツリー構築ごとに 1 回だけ設定する。KPI の分母を実測値から計算可能にするために持つ
- **KPI の分母は `chunk_bytes` ではなく `transfer_bytes`** (A-11)。
  分子が実際に発行したコマンド本数である以上、分母も発行の単位で揃える。
  `chunk_bytes` は隙間吸収の閾値が何だったかを後から確認するために残す
- dirty の総量・最も古い dirty データの滞留時間・1 ファイルあたりの平均エクステント数・断片化により再利用できない空き・Metadata Partition の隙間の割合は、カウンタに持たない。
  出すときに`DirtyLayer`・メタデータツリー・空き領域から求める（functional-design-fs.md「Flusher」の`log_statistics`）。どれも今の状態の値で、加算で求まらないためである
- `bytes_used` / `bytes_read` の比は隙間吸収の効率を表す。
  不要領域ごと連結する判断 (F-19) が過剰でないことを実測で確認するために持つ

---


## kVersion

**説明**: 各実行バイナリが `--version` で出す版の文字列（F-34）。

**責務**: CMake の `project()` の `VERSION` を、コードから読める定数として持つ。

**インターフェース**:
```cpp
extern const std::string_view kVersion;
```

**メソッド一覧**: なし

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `kVersion` | `public`（名前空間スコープの定数） | ルートの `CMakeLists.txt` の `project()` の `VERSION`（例: `0.1.0`） |

**依存関係**: なし

**設計上の要点**:
- 版の数字は `project()` の `VERSION` だけが持ち、コードに書かない。`src/CMakeLists.txt` が
  `rurifs_common` にコンパイル定義 `RURIFS_VERSION` で渡し、`version.cpp` だけがそれを読む

---

## checksum（`checksum.hpp`）

**説明**: ホスト側ジャーナル（F-30）が使う 2 つの CRC。レコードの検査に CRC-32C、ディスクの照合に 64 ビットの CRC を使う（functional-design-journal.md）。

**責務**: バイト列から CRC を計算する。

**インターフェース**:
```cpp
class Crc32c {
 public:
  void add(std::span<const std::byte> data) noexcept;
  [[nodiscard]] std::uint32_t value() const noexcept;

 private:
  std::uint32_t state_ = 0xFFFFFFFFU;
};

[[nodiscard]] std::uint32_t crc32c(std::span<const std::byte> data) noexcept;
[[nodiscard]] std::uint64_t crc64(std::span<const std::byte> data) noexcept;
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `Crc32c::add` | `public` | `data`: 続きの範囲 | なし（`void`）。前に渡した範囲の後ろにつないで計算する | 失敗しない |
| `Crc32c::value` | `public` | なし | それまでに渡した範囲をつないだものの`crc32c()`と同じ値 | 失敗しない |
| `crc32c` | `public` | `data`: 計算する範囲 | 多項式 0x1EDC6F41、ビットを反転して計算し、初期値と最終 XOR が 0xFFFFFFFF の CRC。ASCII `123456789` で 0xE3069283 | 失敗しない |
| `crc64` | `public` | `data`: 計算する範囲 | 多項式 0x42F0E1EBA9EA3693、反転せず、初期値と最終 XOR が 0 の CRC。ASCII `123456789` で 0x6C40DF5F0B497347 | 失敗しない |
| `kCrc32cTable` / `kCrc64Table` | `-`（匿名名前空間） | - | 1 バイトごとの表（256 項目）。`constexpr` の関数でコンパイル時に作る | - |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `Crc32c::state_` | `private` | 最終 XOR をする前の、途中の CRC |

**依存関係**: なし

**設計上の要点**:
- 共通基盤に置くのは、ファイルシステムレイヤーのジャーナルと、`rurifs-dump` のジャーナルの読み出しの両方が使うためである
- `Crc32c`は、つながっていないバイト列の CRC を、1 つにつなげずに求めるためにある（functional-design-fs.md「journal_format」）
- 偶然の一致を避けることだけが目的で、改ざんを防ぐ強さは要らない

---

## mount_table（`mount_table.hpp`）

**説明**: 今のマウントの一覧（`/proc/self/mountinfo`）を読む。`rurifs-umount`が、指定されたマウントを探すのに使う（F-37）。

**責務**: 一覧の各行を、アンマウントに要る値にする。

**インターフェース**:
```cpp
struct MountEntry {
  std::string mountpoint;
  std::string source;
  std::optional<std::uint32_t> user_id;
};

[[nodiscard]] std::vector<MountEntry> parse_mount_table(std::istream& table);
[[nodiscard]] std::vector<MountEntry> read_mount_table();
[[nodiscard]] const MountEntry* mount_at(std::span<const MountEntry> mounts,
                                         std::string_view mountpoint) noexcept;
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `parse_mount_table` | `public` | `table`: 一覧の内容 | 行の順のマウントの列 | 失敗しない（欄が足りない行は飛ばす） |
| `read_mount_table` | `public` | なし | 自分のプロセスから見えるマウントの列 | 失敗しない（読めなければ空） |
| `mount_at` | `public` | `mounts`: マウントの列。`mountpoint`: 絶対パス | そこにあるマウント。重なっていれば最も後の行（一番上のマウント）。無ければ`nullptr` | 失敗しない |
| `entry_of` | `-`（匿名名前空間） | `line`: 1 行 | その行の`MountEntry` | 欄が足りないか、区切りの`-`が無ければ値なし |
| `decoded_path` | `-`（匿名名前空間） | `text`: 一覧に書かれたパス | `\`と 8 進の 3 桁で書かれた文字（空白など）を元に戻したパス | 失敗しない（8 進でなければそのまま残す） |
| `user_id_of` | `-`（匿名名前空間） | `options`: マウントのオプション（`,`区切り） | `user_id=`の値 | 無いか、数でなければ値なし |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `MountEntry::mountpoint` | `public` | マウント先の絶対パス |
| `MountEntry::source` | `public` | 取り付け元。rurifs のマウントでは`new_mount_source()`の名前。bind マウントは元のマウントと同じになる |
| `MountEntry::user_id` | `public` | マウントしたユーザー。FUSE のマウントだけが持つ |
| `kOctalDigits` / `kUserIdKey` | `-`（匿名名前空間） | 8 進で書かれた文字の桁数 3 と、`user_id=`の文字列 |

**依存関係**: なし

## unmount_report（`unmount_report.hpp`）

**説明**: アンマウントの結果と、それを`rurifs`から`rurifs-umount`へ伝える文、マウントの取り付け元と接続口の名前（F-37）。

**責務**: 2 つのプログラムが同じ名前と文を使うようにする。

**インターフェース**:
```cpp
enum class UnmountOutcome : std::uint8_t {
  kSucceeded,      // 記録がすべて終わった
  kNotFlushed,     // 書き出しに失敗した
  kMediumChanged,  // マウントの間にメディアが交換された
  kSessionFailed,  // FUSE のセッションが失敗した
};

[[nodiscard]] std::string_view message_of(UnmountOutcome outcome) noexcept;
[[nodiscard]] std::string new_mount_source();
[[nodiscard]] std::string unmount_endpoint_name(std::string_view source);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `message_of` | `public` | `outcome`: 結果 | 利用者に見せる英語の文。この文をそのまま送り、受ける側は成功の文と同じかで成否を分ける | 失敗しない（列挙に無い値は、失敗を表す文） |
| `new_mount_source` | `public` | なし | `rurifs-<乱数>`。マウントごとに違う取り付け元の名前 | 失敗しない |
| `unmount_endpoint_name` | `public` | `source`: 取り付け元 | `rurifs-unmount/<取り付け元>` | 失敗しない |

**依存関係**: なし

**設計上の要点**:
- マウントを、デバイス番号ではなく取り付け元の名前で見分ける。デバイス番号は、マウントが外れるとすぐ次のマウントに使われる。前の rurifs が接続口を閉じる前に次のマウントが同じ番号になると、前の結果を次のマウントのものとして伝えてしまう

## SocketCalls

**説明**: 接続口に使う UNIX ソケットのシステムコールの抽象と、その実装。名前は抽象名前空間に付けるので、ファイルを作らず、プロセスが終わればどの終わり方でも消える。名前が見えるのは、同じネットワーク名前空間の中である。

**責務**: ソケットの操作を、テストが失敗させられる形で提供する。

**インターフェース**:
```cpp
struct PeerProcess {
  int pid = 0;
  std::uint32_t uid = 0;
};

class SocketCalls {
 public:
  SocketCalls() = default;
  SocketCalls(const SocketCalls&) = delete;
  SocketCalls& operator=(const SocketCalls&) = delete;
  virtual ~SocketCalls() = default;

  virtual int open_socket(bool is_blocking) = 0;
  virtual int bind_name(int fd, const std::string& name) = 0;
  virtual int listen_on(int fd) = 0;
  virtual int accept_waiting(int fd) = 0;
  virtual int connect_name(int fd, const std::string& name) = 0;
  virtual int peer_of(int fd, PeerProcess* out) = 0;
  virtual long send_text(int fd, std::string_view text) = 0;
  virtual long receive_text(int fd, std::span<char> out) = 0;
  virtual int close_fd(int fd) = 0;
  virtual void wait_briefly() = 0;
  [[nodiscard]] virtual int last_errno() const = 0;
};

class PosixSocketCalls final : public SocketCalls {
 public:
  int open_socket(bool is_blocking) override;
  int bind_name(int fd, const std::string& name) override;
  int listen_on(int fd) override;
  int accept_waiting(int fd) override;
  int connect_name(int fd, const std::string& name) override;
  int peer_of(int fd, PeerProcess* out) override;
  long send_text(int fd, std::string_view text) override;
  long receive_text(int fd, std::span<char> out) override;
  int close_fd(int fd) override;
  void wait_briefly() override;
  [[nodiscard]] int last_errno() const override;
};
```

**メソッド一覧**（すべて`public`。失敗は負の値で返し、理由は`last_errno()`で得る）:

| メソッド | 引数の意味 | 戻り値の意味 |
|---|---|---|
| `open_socket` | `is_blocking`: 受信などで待つか | ソケット。1 回で送った文を 1 回で受け取れる種類（`SOCK_SEQPACKET`）にし、`exec`したプログラムに受け継がせない |
| `bind_name` | `fd`: ソケット。`name`: 抽象名前空間の名前 | 0。同じ名前が使われていれば`EADDRINUSE` |
| `listen_on` | `fd`: 名前を付けたソケット | 0。相手が`peer_of()`で得るのは、これを呼んだプロセスである |
| `accept_waiting` | `fd`: 待ち受けているソケット | 待っている接続 1 つ。無ければ待たずに失敗 |
| `connect_name` | `fd`: ソケット。`name`: 名前 | 0。受け入れ（`accept`）を待たない。待ち受けている者がいなければ`ECONNREFUSED` |
| `peer_of` | `fd`: つないだソケット。`out`: 書き込み先 | 0。受け入れの前でも分かる |
| `send_text` | `fd`: 接続。`text`: 文 | 送ったバイト数。相手が閉じていても SIGPIPE を受けない |
| `receive_text` | `fd`: 接続。`out`: 書き込み先 | 受けたバイト数。届くまで待つ。相手が送らずに閉じれば 0、受け入れられないまま相手が終われば失敗 |
| `close_fd` | `fd`: 記述子 | 0 |
| `wait_briefly` | なし | なし（`void`）。50 ミリ秒待つ。やり直しの間隔に使う |
| `last_errno` | なし | 直前の呼び出しが立てた errno |
| `abstract_address`（匿名名前空間） | `name`: 名前 | `sockaddr_un`とその長さ（`AbstractAddress`）。収まらない名前は切り詰める |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `PeerProcess::pid` / `uid` | `public` | 相手のプロセスと、その実効ユーザー |
| `AbstractAddress::address` / `length` | `public`（匿名名前空間の型） | アドレスと、名前までの長さ |
| `kBriefWait` | `-`（匿名名前空間） | `wait_briefly()`の 50 ミリ秒 |

**依存関係**: なし

**設計上の要点**:
- 共通基盤に置くのは、`rurifs`と`rurifs-umount`の両方が使い、フロントエンドは互いに依存しないためである

## ScopedFd

**説明**: 記述子を 1 つ持ち、壊すときに閉じる。

**責務**: ソケットと pidfd の閉じ忘れを無くす。

**インターフェース**:
```cpp
class ScopedFd {
 public:
  ScopedFd(SocketCalls& calls, int fd) noexcept;
  ScopedFd(ScopedFd&& other) noexcept;
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  ScopedFd& operator=(ScopedFd&&) = delete;
  ~ScopedFd();

  [[nodiscard]] int get() const noexcept;

 private:
  SocketCalls* calls_;
  int fd_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `ScopedFd()`（コンストラクタ） | `public` | `calls`: 閉じるのに使う。`fd`: 持つ記述子 | - | - |
| `ScopedFd(ScopedFd&&)` | `public` | `other`: 移す元。移した後は何も持たない | - | - |
| `~ScopedFd()` | `public` | なし | 持っていれば`close_fd()`する | - |
| `get` | `public` | なし | 持っている記述子 | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `calls_` | `private` | 閉じるのに使う |
| `fd_` | `private` | 持っている記述子。移した後は -1 |

**依存関係**: `SocketCalls`
