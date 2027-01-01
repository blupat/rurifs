# 機能設計書: `rurifs-format`

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、フォーマットコマンド `rurifs-format` のコマンドラインとクラスを定める。

ディスクに何をどう記録するかは [functional-design-disc-layout.md](functional-design-disc-layout.md)、記録する部品は [functional-design-udf.md](functional-design-udf.md)「LogicalFormatter」にある。

## コマンドライン

```
rurifs-format [--force] <device>
rurifs-format -h | --help | -V | --version
```

| オプション | 意味 |
|---|---|
| `--force` | Blank でない媒体も対象にする。行う段階は「判定と実行」のとおり |
| `-h` / `--help` | 使い方を標準出力へ出す |
| `-V` / `--version` | 版を標準出力へ出す |

対象をドライブとして排他で開く（`DeviceOpener`。functional-design-device.md「DeviceOpener / ScsiDeviceOpener / make_device_opener」）。

| 終了ステータス | 意味 |
|---|---|
| 0 | `rurifs-format` の処理が完了した。または `--help`・`--version` |
| 1 | オプションの誤り、対象を開けない、拒否した、`rurifs-format` の処理に失敗した |

## 判定と実行

中身を読まず、ドライブが返す媒体の状態だけで決める。読めないディスクや壊れたディスクも、状態で同じように決まる。

| 媒体の状態 | `--force` なし | `--force` |
|---|---|---|
| Blank（Descriptor Type 01b） | `FORMAT UNIT` の完了を待ち、論理フォーマットへ進む。完了の後も SRM-POW の BD-R は`kUnsupportedFormat` | 同じ |
| Descriptor Type 11b の BD-R | `kUnsupportedFormat`。物理フォーマットの状態が分からない | 同じ |
| BD-R / BD-RE でない媒体、Blank でない SRM-POW の BD-R | `kUnsupportedFormat` | 同じ |
| Blank でない BD-RE | `kInvalidOption` | 内容を破棄し、`FORMAT UNIT` の完了を待ち、論理フォーマットへ進む |
| 物理フォーマットだけがされている BD-R | `kInvalidOption` | `FORMAT UNIT` を発行せず、論理フォーマットだけを行う |
| それ以外の Blank でない BD-R | `kUnsupportedFormat` | 同じ |

物理フォーマットだけがされている BD-R とは、トラックが 1 本で、NWA が有効で 0 のものをいう。

`--force`の BD-RE は`READ FORMAT CAPACITIES`を発行しない。Blank かどうかで動作が変わらないので、応答が無効でも再フォーマットできる。`READ CAPACITY`も`FORMAT UNIT`の前には発行しない。

`--force`の BD-RE は、`TEST UNIT READY`が Medium Format Corrupted を返しても`FORMAT UNIT`から再フォーマットする。`--force`なしと BD-RE でない媒体では、その失敗で止める。

## DiscFormatter

**説明**: 媒体の状態を判定し、必要な段階だけを実行する。**構成の起点ではなく**、`FormatCli`が組み立てた`DeviceIoLock`を受ける。

**インターフェース**:
```cpp
class DiscFormatter {
 public:
  struct Config {
    bool force = false;
    std::filesystem::path random_source = "/dev/urandom";
  };

  static constexpr std::chrono::milliseconds kPollInterval{1000};

  DiscFormatter(DeviceIoLock& lock, WaitClock& clock, FormatProgress& progress, Logger& logger,
                Config config);

  [[nodiscard]] Result<void> format();

 private:
  [[nodiscard]] Result<std::optional<Error>> acquire_medium();
  [[nodiscard]] Result<void> run_stages(const std::optional<Error>& not_ready);
  [[nodiscard]] Result<MediaType> prepare_stages(const MediaInfo& media);
  [[nodiscard]] Result<MediaType> prepare_not_blank(const MediaInfo& media);
  [[nodiscard]] Result<bool> is_physical_format_only();
  void release_medium();
  [[nodiscard]] Result<CapacityDescriptorType> read_capacity_type();
  [[nodiscard]] Result<MediaType> run_physical_format();
  [[nodiscard]] Result<void> wait_for_physical_format(DeviceSession& session);
  [[nodiscard]] Result<void> run_logical_format(MediaType media);

  DeviceIoLock& lock_;
  WaitClock& clock_;
  FormatProgress& progress_;
  Logger& logger_;
  Config config_;
};
```

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `Config::force` | `public` | Blank でない媒体も対象にするか |
| `Config::random_source` | `public` | ボリューム集合識別子の乱数と、ホスト側ジャーナルの識別鍵の乱数を読むファイル |
| `kPollInterval` | `public` | `request_sense()`の間隔。1 秒。ドライブの進捗の更新より細かく問い合わせても表示は変わらない |
| `lock_` / `clock_` / `progress_` / `logger_` / `config_` | `private` | コンストラクタで受けた依存と設定 |

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `DiscFormatter()`（コンストラクタ） | `public` | 依存と設定 | - | - |
| `format` | `public` | なし | なし（`Result<void>`）。媒体を押さえ、段階を実行し、イジェクト抑止を解く | 最初の失敗を返す。抑止の解除は失敗でも行う |
| `acquire_medium` | `private` | なし | レディ待ちとイジェクト抑止の後、`--force`で受け流した Medium Format Corrupted の`Error`（無ければ空） | コマンドの失敗 |
| `run_stages` | `private` | `not_ready`: `acquire_medium()`が受け流した失敗 | なし（`Result<void>`）。上の表のとおりに実行する | 拒否、各段階の失敗。`not_ready`があり BD-RE でなければ`not_ready` |
| `prepare_stages` | `private` | `media`: 媒体の情報 | 論理フォーマットしてよい媒体の種類。`--force`の BD-RE と Blank は`run_physical_format()`の結果を返す | 上の表の拒否、各段階の失敗 |
| `prepare_not_blank` | `private` | `media`: Blank でない媒体の情報（`--force`の BD-RE を除く） | 論理フォーマットしてよい媒体の種類 | 上の表の拒否、判定の失敗 |
| `is_physical_format_only` | `private` | なし | 物理フォーマットだけがされている BD-R なら`true` | READ DISC INFORMATION・READ TRACK INFORMATION の失敗 |
| `release_medium` | `private` | なし | なし（`void`） | 解除に失敗したら WARN のログを出す。`rurifs-format` の結果は変えない |
| `read_capacity_type` | `private` | なし | `read_format_capacities()`の Descriptor Type | その失敗 |
| `run_physical_format` | `private` | なし | `FORMAT UNIT`の完了を待った後の媒体の種類 | コマンドの失敗、SRM-POW の BD-R |
| `wait_for_physical_format` | `private` | `session`: デバイスセッション | なし（`Result<void>`）。`kPollInterval`ごとに`request_sense()`する | Unit Attention なら`kMediaChanged`、進行中でも完了でもないセンスなら`kDeviceIo`（センスを載せる）、コマンドの失敗 |
| `run_logical_format` | `private` | `media`: 媒体の種類 | なし（`Result<void>`）。識別の値を作り、`LogicalFormatter::format()`を呼ぶ | 乱数を読めない、記録の失敗 |
| `rejected` | `-`（匿名名前空間） | `code`: コード。`detail`: 説明 | `Error` | 失敗しない |
| `check_formattable` | `-`（匿名名前空間） | `media`: 媒体の種類 | なし（`Result<void>`） | BD-R / BD-RE でなければ`kUnsupportedFormat` |
| `check_pseudo_overwrite` | `-`（匿名名前空間） | `media`: 媒体の情報 | なし（`Result<void>`） | SRM-POW の BD-R なら`kUnsupportedFormat` |

**依存関係**: `DeviceIoLock` / `DeviceSession` / `ReadyWaiter` / `WaitClock` / `identify_profile` / `LogicalFormatter` / `FormatProgress`

**設計上の要点**:
- Unit Attention で止めるのは、`REQUEST SENSE`が保留中の Unit Attention をセンスとして返して消し、`DeviceSession`のメディア交換の検出を通らないためである。読み飛ばすと、交換された別のディスクへ記録するおそれがある。このコマンドはメディア交換の待ち受けを持たないので、`MediumWatch`へ通知しない
- 物理フォーマットの待ちに時間の上限を設けない。物理フォーマットは数十分かかることがあり、ドライブが応答する間は待つ
- SRM-POW の BD-R を拒否するのは、物理フォーマットの後の書き込み（F-22）が、SRM+POW の媒体を前提にするためである

## FormatProgress

**説明**: 物理フォーマットと論理フォーマットの段階と進捗を伝える。

**インターフェース**:
```cpp
class FormatProgress {
 public:
  FormatProgress(std::ostream& out, Logger& logger, bool is_interactive) noexcept;

  void begin_physical();
  void report_physical(std::optional<std::uint16_t> progress);
  void begin_logical();
  void finish();

 private:
  void announce(std::string_view message);

  std::ostream& out_;
  Logger& logger_;
  bool is_interactive_;
  std::optional<std::uint32_t> last_percent_;
};
```

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `out_` / `logger_` | `private` | 端末のときの出力先と、端末でないときの出力先 |
| `is_interactive_` | `private` | 標準出力が端末か |
| `last_percent_` | `private` | 最後に出した進捗 |
| `kPercent` / `kProgressRange` | `-`（匿名名前空間） | 百分率への換算の 100 と、進捗の値の範囲 65536 |

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FormatProgress()`（コンストラクタ） | `public` | 依存と、標準出力が端末か | - | - |
| `begin_physical` / `begin_logical` / `finish` | `public` | なし | なし（`void`）。段階の開始と完了を伝える | 失敗しない |
| `report_physical` | `public` | `progress`: 進捗（65536 で 100%）。無ければ何もしない | なし（`void`）。端末のときだけ、百分率が変わったら 1 行出す | 失敗しない |
| `announce` | `private` | `message`: 文 | なし（`void`）。端末なら標準出力へ、端末でなければ INFO のログへ出す | 失敗しない |

**依存関係**: `Logger`

## FormatCli

**説明**: `rurifs-format`のフロントエンド。本ツールにおける**構成の起点 (composition root)** で、対象を開き、`DeviceIoLock`と`DiscFormatter`を組み立てる。

**インターフェース**:
```cpp
inline constexpr int kFormatExitSuccess = 0;
inline constexpr int kFormatExitFailure = 1;

struct FormatOptions {
  std::string target;
  bool force = false;
};

struct ParsedFormatCommand {
  FormatOptions options;
  bool help_requested = false;
  bool version_requested = false;
};

class FormatCli {
 public:
  FormatCli(DeviceOpener& opener, WaitClock& clock, Logger& logger) noexcept;

  [[nodiscard]] static Result<ParsedFormatCommand> parse(int argc, const char* const* argv);
  static void write_usage(std::ostream& out);
  static void write_version(std::ostream& out);

  [[nodiscard]] int run(const FormatOptions& options, std::ostream& out, std::ostream& err,
                        bool is_interactive);

 private:
  DeviceOpener& opener_;
  WaitClock& clock_;
  Logger& logger_;
};
```

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `FormatOptions::target` / `force` | `public` | 対象のパスと`--force`の有無 |
| `ParsedFormatCommand::options` / `help_requested` / `version_requested` | `public` | 解析の結果 |
| `opener_` / `clock_` / `logger_` | `private` | コンストラクタで受けた依存。`opener_`は対象を開く`DeviceOpener`で、利用者向けのプログラムでは実ドライブを開く`ScsiDeviceOpener` |

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FormatCli()`（コンストラクタ） | `public` | 依存 | - | - |
| `parse` | `public static` | `argc`/`argv`: コマンドライン | 解析の結果。`--help`・`--version`があれば、そこで解析を終える | 未知のオプション、対象が無い、対象が 2 つ以上なら`kInvalidOption` |
| `write_usage` / `write_version` | `public static` | `out`: 出力先 | なし（`void`） | 失敗しない |
| `run` | `public` | `options`: 解析の結果。`out`/`err`: 出力先。`is_interactive`: 標準出力が端末か | 終了ステータス。`opener_.open(options.target, /*exclusive=*/true)`で対象を開いてから「判定と実行」を行う | 失敗は`err`へ書き、`kFormatExitFailure` |
| `invalid_option` | `-`（匿名名前空間） | `detail`: 説明 | `kInvalidOption`の`Error` | 失敗しない |

**依存関係**: `DeviceOpener` / `DeviceIoLock` / `DiscFormatter` / `FormatProgress`

## 非メンバ関数: main.cpp

`main`は引数を`FormatCli::parse()`へ渡し、`PosixSystemCalls`と`make_device_opener(calls)`で作った開き方を`FormatCli`へ渡し、`isatty(3)`で標準出力が端末かを調べて`FormatCli::run()`を呼ぶだけで、判断を持たない。
