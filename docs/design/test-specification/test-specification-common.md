# テスト仕様書: 共通基盤

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
共通基盤に属する対象クラスのユニットテストの観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## Result

### 値の保持と取り出し

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-01-01 | `Result<int> r = 42;` | 値からの暗黙変換 | `bool(r)` が `true`、`has_value()` が `true`、`*r.value_or_null() == 42` |
| TU-01-02 | `Result<int> r = Error{ErrorCode::kBadTagCrc};` | `Error` からの暗黙変換 | `bool(r)` が `false`、`r.error_if_failed()->code == kBadTagCrc` |
| TU-01-03 | `Result<std::string> r = std::string{"x"};` | ポインタ経由でメンバを参照する | `r.value_or_null()->size() == 1` |
| TU-01-04 | `Result<std::unique_ptr<int>>` に値を格納 | `std::move(*r.value_or_null())` で所有権を取り出す | 取り出したポインタが値を保持し、元は `nullptr` になる |
| TU-01-05 | `Result<int>` のエラー | 別の `Result<std::string>` へ `return *r.error_if_failed();` | エラーコードと `detail` がそのまま伝播する |
| TU-01-06 | `Result<void> r;` | 既定構築 | `bool(r)` が `true`、`has_value()` が `true` |
| TU-01-07 | `Result<void> r = Error{ErrorCode::kDeviceIo};` | エラー構築 | `bool(r)` が `false`、`r.error_if_failed()->code == kDeviceIo` |

> **TU-01-08 を削除した。**非 const の `error()` を廃止し、`error_if_failed()` には
> 非 const のオーバーロードを設けない。保持しているエラーを書き換える経路が無くなる。
> この経路は `src/` と `include/` から 1 度も使われておらず、
> 存在を維持するために書かれたテストだった（`MutableErrorAccessorAllowsRewritingDetail`）。
> 一方 `value_or_null()` の非 const 版は残す。`src/` に `std::move(*result)` が 4 箇所ある。

### 答えが無いときの戻り値

`value_or_null()` と `error_if_failed()` は全域関数であり、事前条件を持たない。
保持していない側を尋ねたときは `nullptr` を返す。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-01-13 | エラーを保持する `Result<int>` | `value_or_null()` を呼ぶ | `nullptr` を返す |
| TU-01-14 | 値を保持する `Result<int>` | `error_if_failed()` を呼ぶ | `nullptr` を返す |
| TU-01-15 | 値を保持する `Result<int>` の非 const 左辺値 | `value_or_null()` が指す先を書き換える | 書き換えが反映される |
| TU-01-16 | 成功の `Result<void>` | `error_if_failed()` を呼ぶ | `nullptr` を返す |

> **TU-01-09〜12（`ResultDeathTest` 4 件）を削除した。**事前条件そのものが無くなり、
> 「事前条件違反」という状態が存在しなくなるためである。
> **番号 TU-01-08〜12 は欠番とし、再利用しない。**過去のコミットと作業記録に残る ID が
> 別のテストを指すことになるのを避ける。
>
> **番号 TU-01-17〜18 は欠番とし、再利用しない。** 右辺値修飾オーバーロードが呼べない
> ことの検証は、型の制約として `src/common/result.cpp` の `static_assert` へ移した
> （[development-guidelines.md](../development-guidelines.md)「型の制約は `static_assert`
> で表明する」）。

## Error

### to_string(ErrorCode)

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-02-01 | `ErrorCode` の全列挙値 | `to_string()` を呼ぶ | すべて空でない ASCII 文字列を返し、値どうしが重複しない |
| TU-02-02 | `Error{ErrorCode::kDeviceIo, sense, lba, "read failed"}` | 全メンバを設定して構築 | 各メンバがそのまま読み出せる |
| TU-02-03 | `Error{ErrorCode::kNotFound}` | 省略可能メンバを既定のままにする | `sense` と `lba` が `std::nullopt`、`detail` が空 |
| TU-02-04 | 列挙に存在しない値（`static_cast<ErrorCode>(0xFFFF)`） | `to_string()` を呼ぶ | `"unknown_error"` を返す（`ErrorCode` は基底型 `std::uint16_t` を持つため任意の 16 bit 値が有効値であり、この分岐は到達可能） |

## Logger

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-03-01 | 既定レベルの `Logger` | `enabled(kError)` を呼ぶ | `true` を返す |
| TU-03-02 | `set_level(kWarn)` した `Logger` | `enabled(kInfo)` / `enabled(kDebug)` / `enabled(kTrace)` を呼ぶ | すべて `false` を返す |
| TU-03-03 | `set_level(kTrace)` した `Logger` | 全レベルで `enabled()` を呼ぶ | すべて `true` を返す |
| TU-03-04 | `MemorySink` を 1 つ追加した `Logger` | `log(kError, loc, "boom")` を呼ぶ | `records()` に 1 件記録され、内容に `"boom"` が含まれる |
| TU-03-05 | `MemorySink` を 2 つ追加した `Logger` | `log()` を 1 回呼ぶ | 両方の Sink に配送される |
| TU-03-06 | `set_level(kWarn)` した `Logger` | `log(kDebug, loc, "x")` を呼ぶ | Sink に何も記録されない（レベルで捨てられる） |
| TU-03-07 | 容量 2 の `MemorySink` | 3 件記録する | 最も古い 1 件が失われ、`records()` の件数が 2 になる |
| TU-03-19 | 容量 0 の `MemorySink` | 1 件記録する | 何も保持せず、`records()` が空 |
| TU-03-08 | `MemorySink` に蓄積した全メッセージ | 全バイトを検査する | すべて ASCII（0x20〜0x7E と改行）である（言語ポリシー） |
| TU-03-09 | `StderrSink` | `write(kError, "msg")` を呼ぶ | 標準エラーへ出力され、レベル名と本文を含む |
| TU-03-10 | Sink を持たない `Logger` | `log()` を呼ぶ | 何も起こらず、クラッシュしない |
| TU-03-11 | `log()` が渡す `std::source_location` | 記録された文字列を検査する | 呼び出し元のファイル名と行番号を含む |
| TU-03-12 | `LogLevel` の全列挙値 | `to_string()` を呼ぶ | すべて空でない ASCII 文字列を返し、値どうしが重複しない |
| TU-03-13 | 列挙に存在しない値（`static_cast<LogLevel>(0xFF)`） | `to_string()` を呼ぶ | `"UNKNOWN"` を返す（`LogLevel` は基底型 `std::uint8_t` を持つため任意の 8 bit 値が有効値であり、この分岐は到達可能） |
| TU-03-14 | 絶対パスを含む `std::source_location` を持つログ | 記録された文字列を検査する | ディレクトリ部が落ちたファイル名だけが含まれる |
| TU-03-15 | 書き手を差し替えた `SyslogSink` | `LogLevel` の全列挙値で `write()` を呼ぶ | kError は `LOG_ERR`、kWarn は `LOG_WARNING`、kInfo は `LOG_INFO`、kDebug と kTrace は `LOG_DEBUG` の priority で、レベル名と本文を含む 1 行が書き手へ渡る |
| TU-03-16 | 既定の書き手 | `to_syslog()` で 1 行を書く（syslog の受け口が無い環境を含む） | 例外を投げず、プロセスを止めずに戻る |
| TU-03-17 | foreground 実行 / そうでない実行 | `make_default_sink()` を呼ぶ | foreground なら `StderrSink`、そうでなければ `SyslogSink` を返す |
| TU-03-18 | 列挙に存在しない値（`static_cast<LogLevel>(0xFF)`）を持つ書き込み | 書き手を差し替えた `SyslogSink` の `write()` を呼ぶ | `LOG_DEBUG` の priority で書き手へ渡る |

## Statistics

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-04-01 | 既定構築した `Statistics` | `snapshot()` を呼ぶ | 全カウンタが 0 |
| TU-04-02 | 11 個のカウンタすべてに異なる値を加算 | `snapshot()` を呼ぶ | 各フィールドが加算値と一致する |
| TU-04-03 | 2 スレッドから同一カウンタへ 1000 回ずつ加算 | 加算後に `snapshot()` を呼ぶ | 値が 2000 になる（`memory_order_relaxed` でも加算は失われない） |
| TU-04-04 | `unit_attention_retries` だけを加算 | `snapshot()` を呼ぶ | `unit_attention_retries` のみが増え、`retries` は 0 のまま（F-10 と F-13 を別勘定にする） |
| TU-04-05 | `cache_evictions` だけを加算 | `snapshot()` を呼ぶ | `cache_evictions` のみが増え、`cache_hits` / `cache_misses` は 0 のまま（F-08 のエビクション数はヒット・ミスと別勘定である） |

## ParseFailureLog

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-05-01 | `ParseFailureLog log{4}` | 何も記録しない | `empty()` が `true`、`total()` が 0、`truncated()` が `false` |
| TU-05-02 | `ParseFailureLog log{4}` | 3 件記録する | `entries().size() == 3`、`total() == 3`、`truncated()` が `false` |
| TU-05-03 | `ParseFailureLog log{2}` | 5 件記録する | `entries().size() == 2`、`total() == 5`、`truncated()` が `true` |
| TU-05-04 | `ParseFailureLog log{0}` | 1 件記録する | `entries()` が空、`total() == 1`、`truncated()` が `true` |
| TU-05-05 | 記録した `ParseFailure` | `entries()` の内容を検査する | `location` / `descriptor` / `error` / `action` / `detail` が保持される |
| TU-05-06 | `FailureAction` の全列挙値 | `to_string()` を呼ぶ | すべて空でない ASCII 文字列を返し、値どうしが重複しない |
| TU-05-07 | 列挙に存在しない値（`static_cast<FailureAction>(0xFF)`） | `to_string()` を呼ぶ | `"unknown"` を返す（`FailureAction` は基底型 `std::uint8_t` を持つため任意の 8 bit 値が有効値であり、この分岐は到達可能） |

## 基本型

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-06-01 | `ExtentKind::kRecorded` | `is_hole()` を呼ぶ | `false` を返す |
| TU-06-02 | `ExtentKind::kNotRecorded` / `kNotAllocated` | `is_hole()` を呼ぶ | いずれも `true` を返す |
| TU-06-03 | 定数 `kLogicalBlockSize` / `kEccBlockSize` / `kLogicalBlocksPerEccBlock` / `kRootIno` | 値を検査する | 2048 / 65536 / 32 / 1 |
| TU-06-04 | `EntityId`（識別子に `*OSTA UDF Compliant`） | `identifier_string()` を呼ぶ | 末尾の空白を除いた文字列を返す |
| TU-06-10 | `EntityId`（識別子がすべて空白） | `identifier_string()` を呼ぶ | 空文字列を返す |
| TU-06-05 | `EntityId`（識別子に 0x00〜0x1F を含む） | `identifier_string()` を呼ぶ | 制御文字が `\xNN` へエスケープされる |
| TU-06-06 | 既定構築した `LogicalBlockAddress` / `PhysicalExtent` / `FileExtent` / `Timestamp` | 各メンバを検査する | すべて 0 相当の既定値を持つ |
| TU-06-07 | `ExtentKind` の全列挙値と、列挙にない値 (0xFF) | `to_string()` を呼ぶ | `recorded` / `not_recorded` / `not_allocated` を返し、列挙外は `unknown` を返す |
| TU-06-08 | `FileKind` の全列挙値と、列挙にない値 (0xFF) | `to_string()` を呼ぶ | 各列挙に対応する名前を返し、列挙外は `unknown` を返す |
| TU-06-09 | `ExtendedAttributeSpace` の全列挙値と、列挙にない値 (0xFF) | `to_string()` を呼ぶ | `embedded` / `icb` を返し、列挙外は `unknown` を返す |

## inode_mode_of（許可ビットと種別ビットの合成）

UDF の Permissions と File Type から
`st_mode` を組み立てる `inode_mode_of()` のテストである。
`common/file_mode.hpp` に置き、udf レイヤーと fs レイヤーの双方から使う。

Alternate Permissions と ChAttr / Delete のビットは捨てる。前者は UDF 2.60
が記録を禁じており、後者に対応する POSIX の許可ビットが無いためである。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-38-01 | Owner の Read / Write / Execute だけを立てた Permissions、`kRegular` | `inode_mode_of()` を呼ぶ | `0100700` になる |
| TU-38-02 | Group の 3 ビットだけを立てた Permissions、`kRegular` | 同上 | `0100070` になる |
| TU-38-03 | Other の 3 ビットだけを立てた Permissions、`kRegular` | 同上 | `0100007` になる |
| TU-38-04 | 9 ビットすべてを立てた Permissions、`kDirectory` | 同上 | `0040777` になる |
| TU-38-05 | Permissions が 0、`kDirectory` | 同上 | `0040000` になる（許可ビットが 1 つも立たない） |
| TU-38-06 | ChAttr / Delete のビットだけを立てた Permissions、`kRegular` | 同上 | `0100000` になる（対応する POSIX ビットが無いため捨てる） |
| TU-38-07 | `kSymlink` | 同上 | 種別ビットが `S_IFLNK` になる |
| TU-38-08 | `kBlockDevice` / `kCharDevice` | 同上 | 種別ビットが `S_IFBLK` / `S_IFCHR` になる |
| TU-38-09 | `kFifo` / `kSocket` | 同上 | 種別ビットが `S_IFIFO` / `S_IFSOCK` になる |
| TU-38-10 | `kUnsupported`、および範囲外の値を `FileKind` へキャストしたもの | 同上 | 種別ビットが 0 になる（許可ビットはそのまま残る） |

## kVersion

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-63-01 | なし | `kVersion` を読む | 空でなく、CMake の `project()` の `VERSION` と一致する |
