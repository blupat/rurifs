# テスト仕様書

## 分割方針

本書は計画のたびに全文を読む。そのため本書には、すべてのテストにかかる内容（テスト方針・番号体系・追跡性・食い違いの向き）だけを置き、それ以外は次の単位でサブドキュメントへ分ける。各サブドキュメントが扱う範囲は「サブドキュメント」の表が定める。

- 「ユニットテスト」は、対象クラスのレイヤー単位（[functional-design.md](functional-design.md)のレイヤー分割と同じ単位。`rurifs-dump`と`rurifs-format`と`rurifs-umount`の専用クラスは、それぞれ 1 つのレイヤーとして扱う）で分ける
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
| [test-specification-dump.md](test-specification/test-specification-dump.md) | `rurifs-dump` 専用クラスのユニットテストの観点 | 同上 |
| [test-specification-format.md](test-specification/test-specification-format.md) | `rurifs-format` 専用クラスのユニットテストの観点 | 同上 |
| [test-specification-umount.md](test-specification/test-specification-umount.md) | `rurifs-umount` 専用クラスのユニットテストの観点 | 同上 |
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
| 前提条件 / 入力値 | 機能設計書で使っている言葉で表した状態・入力（例: `retry_limit = 3`、常に MEDIUM ERROR を返すデバイス） | ハーネス・フィクスチャ・生成器の型名や関数名、Given ブロックの組み立て方 |
| シナリオ | 呼ぶメソッドと操作 | 呼び出しの細部（ロックの取り方など） |
| 期待結果 | 戻り値・`ErrorCode`・観測できる状態 | アサーションの書き方 |

テストダブルのうち機能設計書に登場するもの（`ImageOpticalDevice` / `FakeSystemCalls`）は、
その名前で書いてよい。

### テストの種別

- **ユニットテスト**: `tests/unit/<レイヤー>/<対象>_test.cpp`（分け方は repository-structure.md「テストファイル」）。対象は `src/` と `include/` の全実装。
  実ドライブを一切使わず、仮想ディスクイメージ生成器 (`tests/support/image/`) と
  フェイク (`FakeSystemCalls` / `MemorySink`)・スタブのみで完結する (F-06)
- **統合テスト**: `tests/integration/`。`DumpCli::run()` を境界とし、部品を差し替えずに
  `rurifs-dump` の出力までを通す（M2-b で追加）
- **E2E テスト**: `tests/e2e/`。テスト用の実行バイナリ（テスト用でないものと同じ `main` に仮想ディスクの開き方をリンクしたもの）を
  プロセスとして起動し、マウントを伴う挙動を外部から観測する（M3-c で追加）。テスト用でない実行バイナリは、
  仮想ディスクイメージを開かないことだけを確かめる（TE-06）。光ディスクを開かない `rurifs-umount` にはテスト用のものが無く、
  利用者向けの実行バイナリを起動して確かめる（TE-15）

`rurifs-dump` は FUSE を伴わない非対話 CLI であり、その解析パイプラインは
`DumpCli::run()` を直接呼ぶユニットテストと統合テストで検証する。

---

## テスト方針

**テストコードの書き方（命名・Given / When / Then・`Result` の取り出し・死亡テストを
書かない）は
[development-guidelines.md](development-guidelines.md)「テストコードの書き方」が定める。
本書には書かない。** 配置とファイル名は
[repository-structure.md](repository-structure.md)「tests/」が定める。
本節が定めるのは、テスト種別ごとの**対象**と、本物を呼ぶとテストを続けられない処理の**確かめ方**と、
本書の行とテストコードの**追跡性**である。

### ユニットテスト

- テスト対象: `src/**` と `include/rurifs/**` の全実装
- デバイス: `ImageOpticalDevice`（メモリ上のイメージ）と `FakeSystemCalls` を使い、
  ファイルシステムにも実デバイスにも依存しない
- 本物を呼ぶとテストを続けられない処理（プロセスを止めるなど）は、呼ぶ関数をスタブ（本物の代わりに呼ばれ、
  渡された値を覚えて戻る関数）に差し替えて確かめる。スタブでは本物の動作を確かめられないので、本物を呼ぶテストも別に置く
- 構造カバレッジを測る唯一の階層である。水準は
  [architecture.md](architecture.md)「構造カバレッジ」が定める

### 統合テスト

M2-b で `tests/integration/` を作成した。`DumpCli::run()` を境界とし、
部品を差し替えずに `rurifs-dump` の出力までを一続きで確かめる。

`VolumeProbe` と生成器を組み合わせた検証は統合テストにしない。生成器が
`src/` に依存しない独立実装であるため、**ユニットテスト**として
`tests/unit/udf/volume_probe_test.cpp` に置く。

### CLI E2E テスト

M3-c で `tests/e2e/` を作成した。テスト用の `rurifs` バイナリをプロセスとして起動し、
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

クラス番号・テスト番号はともに 2 桁のゼロ埋め数値（クラス番号の 100 以降は 3 桁）。クラスごとに番号空間が独立しているため、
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
| TU-15 | `OstaCompressedUnicode`（デコード・エンコード） | M1 |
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
| TU-36 | `DirectoryTreeBuilder`（`directory_tree_builder_test.cpp` と `tree_build_pipeline_test.cpp`） | M2-b |
| TU-37 | `build_tree_view()`（`MetadataTree` → 表示用ツリー） | M2-b |
| TU-38 | `inode_mode_of()` / `udf_permissions_of()`（`common/file_mode.hpp`） | M2-c |
| TU-39 | `ExtendedAttributeParser`（Extended Attributes Space の解析） | M2-c |
| TU-40 | `ExtendedAttributeReader`（Extended Attributes Space の取得） | M2-c |
| TU-41 | `XattrMapper`（xattr 名前空間へのマッピング） | M2-c |
| TU-42 | `classify_format()` / `FormatSupport` / `classify_write_support()` / `WriteSupport` | M2-c |
| TU-43 | `AttrPolicy` | M3-a |
| TU-44 | `SnapshotSource` / `Snapshot` | M3-a |
| TU-45 | `BlockCache` の補助型 (`BlockRef` / `LruList`) | M3-a |
| TU-46 | `BlockCache` | M3-a |
| TU-47 | `FileSystem` | M3-a |
| TU-48 | `decode_pathname()` | M3-a |
| TU-49 | `XattrView` / `collect_xattrs()` | M3-a |
| TU-50 | `to_errno()`（`ErrorCode` → errno） | M3-b |
| TU-51 | `MountOptions` | M3-b |
| TU-52 | `MountLifecycle` | M3-b |
| TU-53 | `parse_cap_sys_admin()` / `has_cap_sys_admin()`（`fuse_adapter.cpp` 内） | M3-b |
| TU-54 | `FuseAdapter` | M3-b |
| TU-55 | `describe_mount_failure()`（`mount_diagnostics.cpp` 内） | M3-b followup |
| TU-57 | `to_time_point()` / `to_timestamp()` / `has_out_of_range_timezone()` / `has_out_of_range_fields()`（`icb_reader.cpp`） | M4 |
| TU-58 | `ReadOrder` / `ReadOrder::Turn` | M4 |
| TU-59 | `ReadAhead` | M4 |
| TU-60 | `refers_to_unrecorded()` / `find_files_referencing_unrecorded()`（`unrecorded_check.cpp`） | M4 |
| TU-61 | `TreeStartAcceptance`（`tree_build_pipeline.cpp`） | M4 |
| TU-62 | `annotate_block()`（`descriptor_layout.cpp`。descriptor のフィールドの解釈） | M4 |
| TU-63 | `kVersion`（`common/version.hpp`） | M4 |
| TU-64 | `TreeBuildPipeline`（`tree_build_pipeline.cpp`） | M4 |
| TU-65 | `ReadyWaiter` / `SteadyWaitClock`（`ready_waiter.cpp`） | M4 |
| TU-66 | `MediumWatch`（`medium_watch.cpp`） | M4 |
| TU-67 | `DriveWriteBuffer` | M5 |
| TU-68 | `format_media_state()` / `parse_media_state()`（`media_state_file.cpp`） | M5 |
| TU-69 | `open_image_device()` / `ImageFileWriter`（`image_file.cpp`。同じファイルの `load_image_file()` は TU-09-21〜24・173） | M5 |
| TU-70 | `DriveFormatter` | M5 |
| TU-71 | `DescriptorWriter` | M5 |
| TU-72 | `compute_disc_layout()` | M5 |
| TU-73 | `make_format_identity()` / `make_volume_set_identifier()` / `build_format_regions()` | M5 |
| TU-74 | `LogicalFormatter` | M5 |
| TU-75 | `FormatCli` | M5 |
| TU-76 | `DiscFormatter` | M5 |
| TU-77 | `FormatProgress` | M5 |
| TU-78 | `ScsiDeviceOpener`（`device_opener.cpp`） | M6 |
| TU-79 | `ImageDeviceOpener` / `make_device_opener()` のテスト用の定義（`virtual_disc/make_device_opener.cpp`） | M6 |
| TU-80 | `FreeSpaceMap` / `spans_of()` / `write_once_free_space_of()` / `metadata_last_lba_of()` / `first_free_run()`（`free_space.cpp`） | M6 |
| TU-81 | `FreeSpaceReader` | M6 |
| TU-82 | `DirectoryTreeBuilder`（inode 番号と System Stream Directory。ほかの観点は TU-36） | M6 |
| TU-83 | `MetadataCommitter` / `commit_targets_of()` / `write_once_targets_of()`（`metadata_committer.cpp`） | M6 |
| TU-84 | `TreeWriter` | M6 |
| TU-85 | `DirtyLayer` | M6 |
| TU-86 | `Flusher` | M6 |
| TU-87 | `flush_plan.hpp` の関数と `EccDemand` | M6 |
| TU-88 | `FileEditor` | M6 |
| TU-89 | `extent_edit.hpp` の関数（エクステントの列の編集） | M6 |
| TU-90 | `ImageBuffer`（`image_buffer.cpp`） | M6 |
| TU-91 | `NamespaceEditor` | M6 |
| TU-92 | `choose_trigger()` / `wake_deadline()` / `choose_files()` / `choose_edits()`（`flush_selection.cpp`） / `CommitLoad` / `changed_list_blocks()`（`commit_load.cpp`） | M6 |
| TU-93 | `TrackSpace` | M7 |
| TU-94 | `compute_capacity()`（`capacity.cpp`。BD-R の容量の消費） | M7 |
| TU-95 | `with_xattr()` / `new_xattr_spaces()` / `encode_xattr_attribute()` / `stamp_attribute_header()` / `attribute_icb_entry()`（`xattr_space.cpp`） | M8 |
| TU-96 | `posix_acl.hpp` の関数 | M8 |
| TU-97 | `XattrEditor` / `attribute_room()` | M8 |
| TU-98 | `Crc32c` / `crc32c()` / `crc64()`（`common/checksum.cpp`） | M9 |
| TU-99 | `PosixFileCalls`（`posix_system_calls.cpp`） | M9 |
| TU-100 | `EncodedRecord` / `journal_format.hpp` の関数（ジャーナルのレコードの符号化と読み出し） | M9 |
| TU-101 | `JournalStore` | M9 |
| TU-102 | `disc_state.hpp` の関数（ディスクの照合） | M9 |
| TU-103 | `Journal` | M9 |
| TU-104 | `recover_journal()`（`journal_recovery.cpp`） | M9 |
| TU-105 | `JournalReplayer` | M9 |
| TU-106 | `journal_key.hpp` の関数（識別鍵） | M9 |
| TU-107 | `report_journal()`（`journal_report.cpp`。`--journal=` の出力） | M9 |
| TU-108 | `SpaceAccount` | M10 |
| TU-109 | `select_replayed()` / `ReplacedParts`（`replay_selection.cpp`） | M10 |
| TU-110 | `BlockSet`（`block_set.cpp`） | M10 |
| TU-111 | `RecordedBitmap` / `CandidateSet` / `ReferenceFilter`（`reclaim_candidates.cpp`） | M10 |
| TU-112 | `RecoveredBlocks` | M10 |
| TU-113 | `mount_journal.hpp` の関数（残っていたジャーナルの扱い） | M10 |
| TU-114 | `CachedWrites` | M10 |
| TU-115 | `BlockPlacer` / `write_order()` / `FreshRanges`（`block_placer.cpp`） | M10 |
| TU-116 | `FlushFailures` | M10 |
| TU-117 | `MetadataReads` | M10 |
| TU-118 | `parse_mount_table()` / `read_mount_table()` / `mount_at()`（`mount_table.cpp`） | M10 |
| TU-119 | `PosixSocketCalls`（`posix_socket_calls.cpp`） | M10 |
| TU-120 | `ScopedFd`（`posix_socket_calls.cpp`） | M10 |
| TU-121 | `message_of()` / `new_mount_source()` / `unmount_endpoint_name()`（`unmount_report.cpp`） | M10 |
| TU-122 | `UnmountEndpoint` / `open_unmount_endpoint()` / `unmount_outcome_of()` | M10 |
| TU-123 | `UmountCli` | M10 |
| TU-124 | `PosixUmountCalls` | M10 |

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

番号は 2 桁のゼロ埋め数値。対象は 1 つ（`rurifs-dump`）に限るため、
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
| TE-05 | `format_command_test.cpp` |
| TE-06 | `product_program_test.cpp` |
| TE-07 | `write_test.cpp` |
| TE-08 | `namespace_test.cpp` |
| TE-09 | `packing_test.cpp` |
| TE-10 | `concurrent_write_test.cpp` |
| TE-11 | `xattr_acl_test.cpp` |
| TE-12 | `journal_test.cpp`（TE-12-09〜12 は `full_disc_test.cpp`） |
| TE-13 | `copy_command_test.cpp` |
| TE-14 | `full_disc_test.cpp` |
| TE-15 | `umount_command_test.cpp` |
