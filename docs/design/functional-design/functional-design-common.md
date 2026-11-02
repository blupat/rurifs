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
        -mutex mu_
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
        -bool colorize_
        +write(level: LogLevel, msg: string_view) void
    }

    class SyslogSink {
        -Writer writer_
        +write(level: LogLevel, msg: string_view) void
        +to_syslog(priority: int, line: const char*)$ void
    }

    class MemorySink {
        -RingBuffer~string~ records_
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
        +snapshot() StatisticsView
    }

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
  ロケール依存の整形を避けるため、数値の書式化には `std::format` の既定
  (ロケール非依存)を用い、`std::locale` を注入する形式(`std::format(std::locale…)`)や
  `std::setlocale` は使わない。ソースコード上のコメントは日本語のままでよい
- `Error::message` が保持する説明文字列も英語とする。ログへそのまま流れるため
  (`functional-design-error-handling.md`「内部エラー型」を参照)

## Sink

**説明**: ログの出力先を多態で差し替えるための抽象基底。`StderrSink`（標準エラー
出力）、`SyslogSink`（`syslog(3)`）、`MemorySink`（メモリ上への蓄積。ユニットテストが
ログ出力を検証するために使う）の3つの具象実装を持つ。`blurayfs` では、どれを使うかを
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
  `main.cpp`は`openlog("blurayfs", LOG_PID, LOG_DAEMON)`の後、`startup()`より前に
  `Logger::set_level()`と`add_sink(make_default_sink(...))`を行い、マウント処理中のログも残す
- `SyslogSink`の書き手を差し替えられるのは、ユニットテストが priority と 1 行を
  syslog を経ずに確かめるためである（`BlockCache::ReadBarrier`と同じ関数ポインタの形）
- `blurayfs-dump`は`Sink`を登録せず、ログを捨てる。解析の失敗と対応範囲の判定はレポートに出る (F-11) ため、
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

`StatisticsView`（`snapshot()`の戻り値）は`Statistics`と同じ11フィールドを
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
- `bytes_used` / `bytes_read` の比は隙間吸収の効率を表す。
  不要領域ごと連結する判断 (F-19) が過剰でないことを実測で確認するために持つ

---


## kVersion

**説明**: `blurayfs` と `blurayfs-dump` が `--version` で出す版の文字列（F-34）。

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
  `blurayfs_common` にコンパイル定義 `BLURAYFS_VERSION` で渡し、`version.cpp` だけがそれを読む
