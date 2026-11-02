# テスト仕様書

## 分割方針

本書は計画のたびに全文を読む。そのため本書には、すべてのテストにかかる内容（テスト方針・番号体系・追跡性・食い違いの向き）だけを置き、それ以外は次の単位でサブドキュメントへ分ける。各サブドキュメントが扱う範囲は「サブドキュメント」の表が定める。

- 「ユニットテスト」は、対象クラスのレイヤー単位（[functional-design.md](functional-design.md)のレイヤー分割と同じ単位。`blurayfs-dump`専用クラスは 1 つのレイヤーとして扱う）で分ける
- テスト資産（仮想ディスクイメージ生成器）・統合テスト・E2E テストは、`tests/` の配置（`tests/support/`・`tests/integration/`・`tests/e2e/`）と同じ単位で分ける

## サブドキュメント

| ファイル | 扱う範囲 | 本書との境界 |
|---------|---------|-------------|
| [test-specification-block.md](test-specification/test-specification-block.md) | ブロック / キャッシュレイヤーの対象クラスのユニットテストの観点 | 複数レイヤーにまたがるテスト方針・番号体系は本書に残す。単一レイヤーに閉じた観点はサブへ |
| [test-specification-common.md](test-specification/test-specification-common.md) | 共通基盤の対象クラスのユニットテストの観点 | 同上 |
| [test-specification-device.md](test-specification/test-specification-device.md) | デバイスレイヤーの対象クラスのユニットテストの観点 | 同上 |
| [test-specification-fs.md](test-specification/test-specification-fs.md) | ファイルシステムレイヤーの対象クラスのユニットテストの観点 | 同上 |
| [test-specification-fuse.md](test-specification/test-specification-fuse.md) | FUSE レイヤーの対象クラスのユニットテストの観点 | 同上 |
| [test-specification-udf.md](test-specification/test-specification-udf.md) | UDF レイヤーの対象クラスのユニットテストの観点 | 同上 |
| [test-specification-dump.md](test-specification/test-specification-dump.md) | `blurayfs-dump` 専用クラスのユニットテストの観点 | 同上 |
| [test-specification-support.md](test-specification/test-specification-support.md) | 仮想ディスクイメージ生成器（`tests/support/`）の観点 | `tests/support/` に置くテスト資産の観点はここへ |
| [test-specification-integration.md](test-specification/test-specification-integration.md) | 統合テスト（`tests/integration/`）の観点 | `tests/integration/` のテストの観点はここへ |
| [test-specification-e2e.md](test-specification/test-specification-e2e.md) | E2E テスト（`tests/e2e/`）の観点 | `tests/e2e/` のテストの観点はここへ |

## 概要

**本書は `tests/` のテストコードが何を検証するか（観点）を定める。
どう検証するか（手順）はテストコードが定め、本書には書かない。**
テストの全体像を知るときは `tests/` ではなく本書を読む。

`docs/design/` の文書区分は [repository-structure.md](repository-structure.md)「docs/」が
一覧を持つ。本書はサブドキュメントを宣言できる（前述「サブドキュメント」）。

**本書の権威は、`tests/` の全テストを漏れなく定めていることをテスト追跡性ゲートが
保証していることから来る。** ゲートは次の 4 つを検査し、1 つでも違反があれば
終了コード 1 を返す（実行方法は [process-guidelines.md](../process-guidelines.md)）。

1. すべてのテストの直前行に ID コメントが 1 つある
2. テストコードに現れる ID が、本書（親と全サブドキュメント）の表に存在する
3. 本書の表にある ID が、テストコードに 1 件以上存在する
4. 同じ ID が本書の表に重複して定義されていない

ゲートが落ちている間は「本書を読めば全テストが分かる」という前提が成り立っていない。

### 食い違いの向き

| 状態 | 意味 | 直す側 |
|------|------|-------|
| 行があってテストが無い | 未実装 | テストを書く。**行を消してゲートを通してはならない** |
| テストがあって行が無い | 観点の追加漏れ | 行を足す。既存の観点と同じならその ID を付ける |
| 行とテストで検証内容が違う | 観点の誤り | `product-requirements.md` / `functional-design.md` に照らして判断し、行を直してからテストを直す |

観点は**本書が先、テストが後**である。実装中に新しい観点が要ると分かったときも、
行を足してからテストを書く（機能設計書が実装中に変わるときと同じ向き）。

### 行に書くこと・書かないこと

| 列 | 書くこと | 書かないこと |
|----|---------|------------|
| 前提条件 / 入力値 | 機能設計書で使っている言葉で表した状態・入力（例: `read_retries = 3`、常に MEDIUM ERROR を返すデバイス） | ハーネス・フィクスチャ・生成器の型名や関数名、Given ブロックの組み立て方 |
| シナリオ | 呼ぶメソッドと操作 | 呼び出しの細部（ロックの取り方など） |
| 期待結果 | 戻り値・`ErrorCode`・観測できる状態 | アサーションの書き方 |

テストダブルのうち機能設計書に登場するもの（`ImageOpticalDevice` / `FakeSystemCalls`）は、
その名前で書いてよい。

### テストの種別

- **ユニットテスト**: `tests/unit/<レイヤー>/<対象>_test.cpp`。対象は `src/` と `include/` の全実装。
  実ドライブを一切使わず、仮想ディスクイメージ生成器 (`tests/support/image/`) と
  フェイク (`FakeSystemCalls` / `MemorySink`) のみで完結する (F-06)
- **統合テスト**: `tests/integration/`。`DumpCli::run()` を境界とし、部品を差し替えずに
  `blurayfs-dump` の出力までを通す（M2-b で追加）
- **E2E テスト**: `tests/e2e/`。`blurayfs` バイナリをプロセスとして起動し、マウントを伴う
  挙動を外部から観測する（M3-c で追加）

`blurayfs-dump` は FUSE を伴わない非対話 CLI であり、その解析パイプラインは
`DumpCli::run()` を直接呼ぶユニットテストと統合テストで検証する。

---

## テスト方針

**テストコードの書き方（命名・Given / When / Then・`Result` の取り出し・死亡テストを
書かない）は
[development-guidelines.md](development-guidelines.md)「テストコードの書き方」が定める。
本書には書かない。** 配置とファイル名は
[repository-structure.md](repository-structure.md)「tests/」が定める。
本節が定めるのは、テスト種別ごとの**対象**と、本書の行とテストコードの**追跡性**である。

### ユニットテスト

- テスト対象: `src/**` と `include/blurayfs/**` の全実装
- デバイス: `ImageOpticalDevice`（メモリ上のイメージ）と `FakeSystemCalls` を使い、
  ファイルシステムにも実デバイスにも依存しない
- 構造カバレッジを測る唯一の階層である。水準は
  [architecture.md](architecture.md)「構造カバレッジ」が定める

### 統合テスト

M2-b で `tests/integration/` を作成した。`DumpCli::run()` を境界とし、
部品を差し替えずに `blurayfs-dump` の出力までを一続きで確かめる。

`VolumeProbe` と生成器を組み合わせた検証は統合テストにしない。生成器が
`src/` に依存しない独立実装であるため、**ユニットテスト**として
`tests/unit/udf/volume_probe_test.cpp` に置く。

### CLI E2E テスト

M3-c で `tests/e2e/` を作成した。`blurayfs` バイナリをプロセスとして起動し、
外部から観測できる挙動を確かめる（[test-specification-e2e.md](test-specification/test-specification-e2e.md)）。

### 追跡性

- 本書の各行の ID を、対応するテストの直前行にコメントで書く。コメントの形は
  [development-guidelines.md](development-guidelines.md)「テスト ID コメント」が定める
- **1 つの行（ID）に観点は 1 つ。** 条件を並べて複数の観点を 1 行にまとめない
- **1 つの ID が複数のテストを持ってよいのは、1 つの観点を複数の手順で確かめる必要が
  どうしてもあるときだけである。** MC/DC 100% のために 1 つの観点を複数のテストで
  確かめる場合はこれで表す
- **1 つのテストが複数の ID を持つことはできない。** どの観点を確かめているかが
  一意に決まらなくなる
- 対応はテスト追跡性ゲートが検査する（前述「概要」）

---

## 番号体系

接頭辞はテスト種別ごとに `TU-`（ユニット）・`TI-`（統合）・`TE-`（E2E）とする。
接頭辞を変えたのは、統合テストの `I-nn` が課題管理表（`open-issues.md`）の `I-n` と
同じ形になり、取り違えるためである。

### ユニットテスト

```
TU-[クラス番号]-[テスト番号]
```

クラス番号・テスト番号はともに 2 桁のゼロ埋め数値。クラスごとに番号空間が独立しているため、
テストの追加・削除が他のクラスに影響しない。

| クラス番号 | 対象クラス / 対象ファイル | 追加マイルストーン |
|-----------|--------------------------|------------------|
| TU-01 | `Result<T>` / `Result<void>` | M1 |
| TU-02 | `Error` / `to_string(ErrorCode)` | M1 |
| TU-03 | `Logger` / `Sink` / `MemorySink` / `StderrSink` / `SyslogSink` / `make_default_sink` | M1 |
| TU-04 | `Statistics` / `StatisticsView` | M1 |
| TU-05 | `ParseFailureLog` | M1 |
| TU-06 | 基本型 (`is_hole` / `LogicalBlockAddress` / `EntityId` / `Timestamp`) | M1 |
| TU-07 | `SenseData` | M1 |
| TU-08 | `UnitAttentionBudget` | M1 |
| TU-09 | `ImageOpticalDevice` | M1 |
| TU-10 | `DeviceIoLock` / `DeviceSession` | M1 |
| TU-11 | `PosixSystemCalls` | M1 |
| TU-12 | `ScsiOpticalDevice` | M1 |
| TU-13 | `ByteReader` | M1 |
| TU-14 | `crc_ccitt` | M1 |
| TU-15 | `OstaCompressedUnicode`（デコード） | M1 |
| TU-16 | `DescriptorFactory` / `Descriptor` 階層 | M1 |
| TU-17 | `VolumeProbe` | M1 |
| TU-18 | `JsonWriter` | M1 |
| TU-19 | `TextReporter` | M1 |
| TU-20 | `JsonReporter` | M1 |
| TU-21 | `DumpCli` | M1 |
| TU-22 | `tests/support/image/`（生成器の自己検証） | M1 |
| TU-23 | `optical_device.hpp` の値型 (`DataBuffer` / `CommandOutcome` / `DeviceCapabilities` / `Capacity`) | M1 |
| TU-24 | `media_info.hpp` の値型と MMC 応答の解釈 | M2-a |
| TU-25 | `identify_media` | M2-a |
| TU-26 | `BlockReadOutcome` | M2-a |
| TU-28 | `RetryingBlockReader` | M2-a |
| TU-29 | `RecordedRangeMap` | M2-a |
| TU-30 | `Chunk` / `ChunkSize` / `TransferUnit` | M2-a |
| TU-31 | `MetadataPrefetcher` / `ChunkStore` | M2-a |
| TU-32 | `MetadataTree` / `Node` | M2-b |
| TU-33 | `InodeAllocator` | M2-b |
| TU-34 | `PartitionMapper` / `MetadataPartition` | M2-b |
| TU-35 | `AllocationDescriptorReader` | M2-b |
| TU-36 | `DirectoryTreeBuilder` | M2-b |
| TU-37 | `build_tree_view()`（`MetadataTree` → 表示用ツリー） | M2-b |
| TU-38 | `inode_mode_of()`（`common/file_mode.hpp`） | M2-c |
| TU-39 | `ExtendedAttributeParser`（Extended Attributes Space の解析） | M2-c |
| TU-40 | `ExtendedAttributeReader`（Extended Attributes Space の取得） | M2-c |
| TU-41 | `XattrMapper`（xattr 名前空間へのマッピング） | M2-c |
| TU-42 | `classify_format()` / `FormatSupport` | M2-c |
| TU-43 | `AttrPolicy` | M3-a |
| TU-44 | `SnapshotSource` / `Snapshot` | M3-a |
| TU-45 | `BlockCache` の補助型 (`BlockRef` / `LruList`) | M3-a |
| TU-46 | `BlockCache` | M3-a |
| TU-47 | `FileSystem` | M3-a |
| TU-48 | `decode_pathname()` | M3-a |
| TU-49 | `XattrView` | M3-a |
| TU-50 | `to_errno()`（`ErrorCode` → errno） | M3-b |
| TU-51 | `MountOptions` | M3-b |
| TU-52 | `MountLifecycle` | M3-b |
| TU-53 | `parse_cap_sys_admin()` / `has_cap_sys_admin()`（`fuse_adapter.cpp` 内） | M3-b |
| TU-54 | `FuseAdapter` | M3-b |
| TU-55 | `describe_mount_failure()`（`mount_diagnostics.cpp` 内） | M3-b followup |
| TU-57 | `to_time_point()` / `has_out_of_range_timezone()` / `has_out_of_range_fields()`（`icb_reader.cpp`） | M4 |
| TU-58 | `ReadOrder` / `ReadOrder::Turn` | M4 |
| TU-59 | `ReadAhead` | M4 |
| TU-60 | `refers_to_unrecorded()` / `find_files_referencing_unrecorded()`（`unrecorded_check.cpp`） | M4 |
| TU-61 | `TreeStartAcceptance`（`tree_build_pipeline.cpp`） | M4 |
| TU-62 | `annotate_block()`（`descriptor_layout.cpp`。descriptor のフィールドの解釈） | M4 |
| TU-63 | `kVersion`（`common/version.hpp`） | M4 |
| TU-64 | `TreeBuildPipeline`（`tree_build_pipeline.cpp`） | M4 |
| TU-65 | `ReadyWaiter` / `SteadyWaitClock`（`ready_waiter.cpp`） | M4 |
| TU-66 | `MediumWatch`（`medium_watch.cpp`） | M4 |

> **番号 TU-27 は欠番とし、再利用しない。** `SparingTableMapper` は、Sparable Partition
> (Sparable Partition / Sparing Table) を非サポートにした (A-24) ことに伴い削除した。

> **番号 TU-56 は欠番とし、再利用しない。** `as_char_view()`/`byte_view` は、
> 同じ変換を `std::as_writable_bytes`（標準ライブラリ）で書けることが判明したため
> 削除した。`do_read()`/`do_getxattr()` は `std::vector<char>` を確保し
> `std::as_writable_bytes()` で `std::span<std::byte>` へ変換して下位へ渡す形に
> 書き換え、独自のポインタ読み替えと `.clang-tidy` の抑制（`bugprone-bitwise-pointer-cast`）
> が不要になった。過去のコミットと作業記録に残る ID が別のテストを指すことになるのを避ける。

### 統合テスト

```
TI-[番号]
```

番号は 2 桁のゼロ埋め数値。対象は 1 つ（`blurayfs-dump`）に限るため、
ユニットテストのようなクラス番号は設けない。M2-b から使用する。

### CLI E2E テスト

```
TE-[ファイル番号]-[テスト番号]
```

ファイル番号・テスト番号はともに 2 桁のゼロ埋め数値。ファイル番号は
`tests/e2e/`のテストファイル単位で連番を振る（M3-cから使用）。

| ファイル番号 | 対象ファイル |
|-------------|-------------|
| TE-01 | `mount_and_read_test.cpp` |
| TE-02 | `startup_failure_test.cpp` |
| TE-03 | `concurrent_read_test.cpp` |
| TE-04 | `d1_memory_test.cpp` |
