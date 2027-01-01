# 機能設計書 (Functional Design Document)

本書は [product-requirements.md](../prd/product-requirements.md) が定義した「何を作るか」を、
「どう実現するか」へ落とし込む。対象は **P0 と P1 の要件**とする。

## 分割方針

本書は計画のたびに全文を読む。そのため本書には、どの変更にも効く内容だけを置き、特定のレイヤーや話題に属する内容は次の単位でサブドキュメントへ分ける。各サブドキュメントが扱う範囲は「サブドキュメント」の表が定める。

- 「コンポーネント設計」はレイヤー単位で分ける。`rurifs-dump`と`rurifs-format`と`rurifs-umount`の専用のクラスは、それぞれ 1 つのレイヤーとして扱う
- 1 つのレイヤーのクラスが持つ状態遷移は、そのレイヤーの文書に置く
- 複数レイヤーにまたがる話題（データモデル定義・アルゴリズム設計・エラーハンドリング）は話題単位で分ける
- クラス設計を含まない外部仕様（`rurifs`と`rurifs-dump`の CLI、`rurifs-dump`の出力形式）は、クラス設計と分ける。`rurifs-format`と`rurifs-umount`のコマンドラインはクラスと同じ文書に置く
- 複数レイヤーが従う永続データ（光ディスクとホストに置くもの）の配置・形式と、記録・復旧の手順は、クラス設計と分ける。それを行うクラスは、各レイヤーの文書に置く
- レイヤーの文書が目安の 1000 行を超えたら、新しいクラスをどちらへ書くかを一意に決められる境界があるときだけ、レイヤーの中で分ける（UDF レイヤーは、ボリューム構造・descriptor と文字列の解釈・ファイル構造で分ける）。境界が無ければ、目安を超えても分けない。境界の無い分割は、新しいクラスをどの文書へ書くかを書き手ごとに変えてしまう
- 技術スタック・システム構成図・レイヤー間の規則・クラス図（全体構造）・主要フロー・ファイル構造・パフォーマンス最適化・セキュリティ考慮事項は、複数レイヤーにまたがるため本書に残す
- 分けるときは既存の`## `見出しブロックをそのまま移し、移した見出しを指す参照を移動先へ直す（確かめ方は [development-guidelines.md](development-guidelines.md)「設計文書を分割するとき」）

## クラス詳細の記載方針

[architecture.md](architecture.md)「アーキテクチャ決定記録」A-23に基づき、
ソースコードとのトレーサビリティを重視する。本書と全サブドキュメントの
クラス詳細は、`.claude/skills/functional-design/template.md`が定める標準の
6項目（説明/責務/インターフェース/メソッド一覧/依存関係/設計上の要点）に
加え、次の4点を拡張する。

- **「メソッド一覧」に「アクセス」列を追加する**。`public`/`private`を
  問わずそのクラスの全メソッドを対象とし、呼び出し元から使われるかどうかに
  関わらず記載する
- **「フィールド一覧」節を新設する**。`public`/`private`を問わず
  そのクラスの全データメンバを対象に、`フィールド | アクセス | 意味`の
  3列で記載する
- **「インターフェース」は実際のクラス定義と完全に一致させる**。`public`/
  `private`を問わず全メンバ(メソッド・データメンバ)を省略せず記載する。
  代表的な一部だけを示す略記はしない(「メソッド一覧」「フィールド一覧」
  が全メンバを対象とすることと一貫させるため)
- **1つの見出しには、メソッドを持つクラスを1つだけ記載する**。メソッドを
  持たない値型構造体・非メンバ関数は、それを主に使うクラスの見出しに含めるか、
  複数の値型・非メンバ関数だけをまとめた見出し(「共有ユーティリティ」等)に
  含めてよい

匿名名前空間の関数（どのクラスにも属さない非メンバ関数）は、それを主に使うクラスの
「メソッド一覧」に、アクセスを`-`として書く。クラスに属さない関数群の見出し
（「共有ユーティリティ」等）では、その見出しの関数の表に書く。載る関数がすべて
非メンバ関数の表は、「メソッド一覧」ではなく「非メンバ関数一覧」と呼ぶ。
WHYはメソッド一覧・非メンバ関数一覧の欄か「設計上の要点」に、関数名を明記して書く。

新しいクラス詳細を追加するときは、既存のクラス詳細と同じ項目構成
（上記4点を含む）に揃える。

## サブドキュメント

| ファイル | 扱う範囲 | 本書との境界 |
|---------|---------|-------------|
| [functional-design-dump.md](functional-design/functional-design-dump.md) | `rurifs-dump` のクラス設計（コンポーネント設計・主要フロー） | `rurifs` 本体の設計が依存する記述は本書に残す。`rurifs-dump` にしか現れないクラスの設計はサブへ |
| [functional-design-dump-output.md](functional-design/functional-design-dump-output.md) | `rurifs-dump` の出力仕様（CLI オプション・終了ステータス・テキスト出力・JSON 出力スキーマ） | `rurifs-dump` のクラス設計は`functional-design-dump.md`に残す。利用者・スクリプトから見える出力の外部仕様はこちらへ |
| [functional-design-format.md](functional-design/functional-design-format.md) | `rurifs-format` のコマンドラインとクラス | ディスク上の位置と値は`functional-design-disc-layout.md`、記録する部品は`functional-design-udf.md`。判定と段階の実行、コマンドの外部仕様はサブへ |
| [functional-design-umount.md](functional-design/functional-design-umount.md) | `rurifs-umount` のコマンドラインとクラス | アンマウントを頼んで待つ側はサブへ。頼まれる`rurifs`の側は`functional-design-fuse.md`、両方が使う部品は`functional-design-common.md` |
| [functional-design-block.md](functional-design/functional-design-block.md) | ブロック / キャッシュレイヤーのクラス図・クラス詳細 | 複数レイヤーにまたがる内容は本書に残す。単一レイヤーに閉じた設計はサブへ |
| [functional-design-common.md](functional-design/functional-design-common.md) | 共通基盤のクラス図・クラス詳細 | 同上 |
| [functional-design-device.md](functional-design/functional-design-device.md) | デバイスレイヤーのクラス図・クラス詳細 | 同上 |
| [functional-design-fs.md](functional-design/functional-design-fs.md) | ファイルシステムレイヤーのクラス図・クラス詳細 | 同上 |
| [functional-design-fuse.md](functional-design/functional-design-fuse.md) | FUSE レイヤーのクラス図・クラス詳細 | 同上 |
| [functional-design-fuse-cli.md](functional-design/functional-design-fuse-cli.md) | `rurifs` の CLI（受け付けるオプション・終了ステータス・マウント失敗時のメッセージ形式） | オプションを解析・適用するクラス（`MountOptions`など）の設計は`functional-design-fuse.md`に残す。利用者から見える`rurifs`のコマンドラインの外部仕様はこちらへ |
| [functional-design-udf.md](functional-design/functional-design-udf.md) | UDF レイヤーのクラス図と、ボリューム構造（VRS から Partition Map と LVID まで）を読む部品、論理フォーマットの部品のクラス詳細 | 同上。UDF レイヤーの中では、下の 2 文書に当たらない部品をここへ |
| [functional-design-udf-descriptor.md](functional-design/functional-design-udf-descriptor.md) | UDF レイヤーのうち、descriptor・文字列のバイト列を値へ解釈する部品と、値からバイト列へ書き出す部品（どちらも I/O を行わない）のクラス詳細 | 同上。デバイスから読む部品は`functional-design-udf.md`か`functional-design-udf-tree.md`へ |
| [functional-design-udf-tree.md](functional-design/functional-design-udf-tree.md) | UDF レイヤーのうち、ファイル構造（File Set Descriptor から下）を読み、メタデータツリーを組み立てる部品と、`DirectoryTreeBuilder` が部品として持つ、空き領域を読む部品と、空き領域を管理する部品（BD-RE のビットマップと BD-R のトラック）と、メタデータの変更を記録する部品のクラス詳細 | 同上 |
| [functional-design-disc-layout.md](functional-design/functional-design-disc-layout.md) | BD-R / BD-RE のディスク上の配置と記録の手順 | ディスク上の位置と値、記録の順序はサブへ。配置を計算して記録するクラスは`functional-design-udf.md` |
| [functional-design-data-model.md](functional-design/functional-design-data-model.md) | 複数レイヤーにまたがる基本型・エンティティの定義（ER図を含む） | 単一レイヤーに閉じた値型は各レイヤーのサブドキュメントへ。本書には残さない |
| [functional-design-algorithms.md](functional-design/functional-design-algorithms.md) | 複数レイヤーにまたがるアルゴリズム（inode番号算出・チャンク計画等） | 単一クラスの責務で説明しきれる手順は各レイヤーのサブドキュメントへ |
| [functional-design-error-handling.md](functional-design/functional-design-error-handling.md) | `Result<T>`/`Error`/`ErrorCode`の定義・errno マッピング・エラー処理の原則 | 個々のクラスのエラー返却の詳細は各レイヤーのサブドキュメントへ |
| [functional-design-journal.md](functional-design/functional-design-journal.md) | ホスト側ジャーナル（F-30）のデータ設計: 識別鍵、ホストに置くファイル、レコード、書く時点と同期、ディスクの照合、古い部分を消す規則、上限、当て方、メタデータの上書きのレコード、LVID を閉じる時点 | ディスクとホストに何を置き、いつ書き・読み・消すかはこちら。それを何バイト目にどの型で置くかは`functional-design-journal-format.md`、行うクラスは各レイヤーのサブドキュメント |
| [functional-design-journal-format.md](functional-design/functional-design-journal-format.md) | ホスト側ジャーナルの`.seg`と識別鍵の Extended Attribute のバイト単位の形式 | 各欄を何バイト目にどの型で置くかはこちら。何を入れ、いつ書くかは`functional-design-journal.md` |

---

## システム構成図

本図は**責務のかたまりとレイヤーの積み重なり**を示す。
1 つのブロックが 1 つのクラスに対応するとは限らない。
型としての構造(所有関係・インターフェースの実現・どのクラスがどの型を持つか)は
「コンポーネント設計」のクラス図で示す。

```mermaid
flowchart TB
    subgraph app["実行バイナリ"]
        Rurifs["rurifs<br/>FUSE デーモン"]
        Dump["rurifs-dump<br/>解析 CLI"]
        Format["rurifs-format<br/>フォーマットコマンド"]
        Umount["rurifs-umount<br/>アンマウントのコマンド"]
    end

    subgraph fuse["FUSE レイヤー（rurifs 専用）"]
        FuseIf["FUSE インターフェース<br/>ハンドラ登録・errno 変換"]
        Lifecycle["マウント制御<br/>起動と停止の順序・ステートマシン・メディア無効化"]
        Options["マウントオプション<br/>-o の解析・既定値・--help・--version"]
        Endpoint["接続口<br/>アンマウントの結果を知らせる"]
    end

    subgraph fs["ファイルシステムレイヤー"]
        Logical["論理ファイルアクセス<br/>inode とファイル内オフセットの世界<br/>区間分割と合成・ xattr の合成・dirty 層"]
        Flush["書き出し（遅延フラッシュ）<br/>契機・ライトバックスロットリング・コマンド列への分割"]
        Meta["メタデータツリー<br/>不変スナップショット・inode 採番"]
    end

    subgraph udf["UDF レイヤー"]
        Probe["ボリューム解析<br/>VRS / Anchor / VDS・Partition Map の確定"]
        Builder["ディレクトリツリー構築<br/>File Set → ツリー"]
        AdRead["Allocation Descriptor の解決<br/>AED 連鎖の追跡・エクステント種別の判定"]
        Parse["descriptor 解析<br/>Tag 検証・境界チェック付き読み出し"]
        Mapping["partition mapping<br/>論理ブロック → 物理 LBA"]
    end

    subgraph cache["ブロック / キャッシュレイヤー"]
        Cache["ブロックキャッシュ<br/>ECC ブロック単位 LRU・重複要求の集約"]
        Bulk["メタデータ一括読み込み<br/>チャンク計画・記録済み範囲の判定"]
    end

    subgraph dev["デバイスレイヤー"]
        Serial["デバイス I/O 直列化<br/>コマンド列単位のロック・MMC コマンド発行"]
        Ready["レディ待ち<br/>TEST UNIT READY・START STOP UNIT"]
        Occupy["デバイス占有制御<br/>O_EXCL・イジェクト抑止・メディア交換の検出"]
        Backend["I/O バックエンド<br/>実ドライブ SG_IO / 仮想ディスクイメージ"]
    end

    subgraph common["共通基盤"]
        Common["ログ・統計・エラー型<br/>マウントの一覧・ソケット"]
    end

    Rurifs --> FuseIf
    Rurifs --> Lifecycle
    Rurifs --> Options
    Dump --> Probe
    Dump --> Builder
    Dump --> Occupy
    Format --> Occupy
    Format --> Ready
    Format --> Serial
    Rurifs --> Endpoint
    Umount -. つないで結果を待つ .-> Endpoint

    FuseIf --> Logical
    FuseIf --> Options
    Lifecycle --> Options
    Lifecycle --> Probe
    Lifecycle --> Builder
    Lifecycle --> Mapping
    Lifecycle --> Occupy
    Lifecycle --> Ready

    Logical --> Meta
    Logical --> Mapping
    Logical --> Cache
    FuseIf --> Flush
    Flush --> Logical
    Flush --> Meta
    Flush --> Builder
    Flush --> Cache

    Builder --> Meta
    Builder --> Parse
    Builder --> Bulk
    Builder --> AdRead
    AdRead --> Parse
    AdRead --> Bulk
    Probe --> Parse
    Probe --> Serial

    Cache --> Serial
    Bulk --> Serial

    Ready --> Serial
    Occupy --> Serial
    Occupy --> Backend
    Serial --> Backend

    fuse -.-> common
    fs -.-> common
    udf -.-> common
    cache -.-> common
    dev -.-> common
    Umount -.-> common
```

### 責務ブロックと実装クラスの対応

| 責務ブロック | 実装クラス |
|-------------|-----------|
| FUSE インターフェース | `FuseAdapter` |
| マウント制御 | `MountLifecycle` / `mount_journal.hpp`の関数 |
| マウントオプション | `MountOptions` |
| 論理ファイルアクセス | `FileSystem` / `AttrPolicy` / `XattrView` / `DirtyLayer` |
| 書き出し（遅延フラッシュ） | `Flusher` / `FlushFailures` / `flush_plan.hpp`の関数 / `flush_selection.hpp`の関数 / `CommitLoad` |
| 使える空き | `SpaceAccount` |
| 属性・領域・名前空間・xattr の編集 | `FileEditor` / `extent_edit.hpp`の関数 / `NamespaceEditor` / `XattrEditor` / `posix_acl.hpp`の関数 |
| メタデータツリー | `SnapshotSource` / `Snapshot` / `MetadataTree` / `Node` / `InodeAllocator` / `TreeWriter` |
| ボリューム解析 | `VolumeProbe` |
| ディレクトリツリー構築 | `DirectoryTreeBuilder` |
| Allocation Descriptor の解決 | `AllocationDescriptorReader` |
| Extended Attribute の読み出し・解析・マッピング・組み直し | `ExtendedAttributeReader` / `ExtendedAttributeParser` / `XattrMapper` / `xattr_space.hpp`の関数 |
| 空き領域の管理 | `FreeSpaceReader` / `FreeSpaceMap` / `FreeSpace` / `BlockPlacer` / `FreshRanges` / `TrackSpace` / `BlockSet` |
| どこからも指されないブロックを空きに戻す | `CandidateSet` / `RecordedBitmap` / `ReferenceFilter` |
| メタデータの記録 | `MetadataCommitter` / `MetadataReads` / `OverwriteObserver` |
| ホスト側ジャーナル | `Journal` / `JournalSink` / `JournalStore` / `EncodedRecord` / `journal_format.hpp`の関数 / `DiscState` / `recover_journal()` / `ReplacedParts` / `replay_selection.hpp`の関数 / `JournalReplayer` / `journal_key.hpp`の関数 / `FileCalls` / `PosixFileCalls` |
| 対応範囲外フォーマットの判定 | `classify_format()` / `FormatSupport` / `classify_write_support()` / `WriteSupport` |
| descriptor 解析 | `DescriptorFactory` / `Descriptor` 階層 / `ByteReader` |
| descriptor の書き出し | `DescriptorWriter` |
| 論理フォーマット | `compute_disc_layout()` / `build_format_regions()` / `LogicalFormatter` |
| フォーマットコマンド | `FormatCli` / `DiscFormatter` / `FormatProgress` |
| アンマウントのコマンド | `UmountCli` / `UmountCalls` / `PosixUmountCalls` |
| 接続口 | `UnmountEndpoint` |
| partition mapping | `PartitionMapper` / `MetadataPartition` |
| ブロックキャッシュ | `BlockCache` |
| ディスク I/O の順序（受付順） | `ReadOrder` |
| 先読み（開いたファイルごと） | `ReadAhead` |
| メタデータ一括読み込み | `MetadataPrefetcher` / `RecordedRangeMap` |
| デバイス I/O 直列化 | `DeviceIoLock` / `DeviceSession` / `RecoveredBlocks` / `CachedWrites` |
| レディ待ち | `ReadyWaiter` / `WaitClock` |
| デバイス占有制御 | `ScsiOpticalDevice`（排他オープン） / `DeviceSession`（イジェクト抑止） / `MediumWatch`（メディア交換の検出） |
| I/O バックエンド | `OpticalDevice` / `DeviceOpener` / `ScsiDeviceOpener` / `ImageDeviceOpener` / `ScsiOpticalDevice` / `ImageOpticalDevice` / `ImageBuffer` / `DriveWriteBuffer` / `DriveFormatter` / `RecordSink` / `ImageFileWriter` |
| ログ・統計・エラー型 | `Logger` / `Sink` 階層 / `Statistics` / `Result` / `Error` |
| マウントの一覧・ソケット | `mount_table.hpp`の関数 / `unmount_report.hpp`の関数 / `SocketCalls` / `PosixSocketCalls` / `ScopedFd` |

### レイヤー間の規則

本節の規則は、次の 2 つの経路を区別して適用する。

| 経路 | 何を指すか | 性質 |
|------|-----------|------|
| **要求処理経路** | マウント後、カーネルから来た 1 回のシステムコールを処理して返すまでの経路。`FuseAdapter` → `FileSystem` → `Snapshot` / `BlockCache` → `DeviceSession` → `OpticalDevice` | マウント中に繰り返し実行され、複数スレッドが同時に走る (F-20) |
| **ライフサイクル経路** | マウントの起動・無効化・停止という状態遷移の経路。`MountLifecycle::startup()` / `watch_medium()` / `shutdown()` | マウントごとに一度だけ実行される。**順序そのものが要件** (F-10 / F-17 / F-18) |

**区別する理由**: ライフサイクル経路は性質上、要求処理経路の規則を守れない — 部品を組み立てる者は、
組み立てる部品すべてを知っていなければならないからである。この組み立て役を
**構成の起点 (composition root)** と呼ぶ。ここに同じ規則を課すと起動順序を
各レイヤーへ分散させることになり、F-10 / F-17 / F-18 が要求する順序が
どこにも一箇所として書かれていない状態になる。

**構成の起点は 3 つだけ**である。`MountLifecycle`(FUSE レイヤー) と
`DumpCli`(`rurifs-dump` 専用、[functional-design-dump.md](functional-design/functional-design-dump.md))と
`FormatCli`(`rurifs-format` 専用、[functional-design-format.md](functional-design/functional-design-format.md))。
これ以外のクラスが、ライフサイクル経路を理由に要求処理経路の規則を外れることは認めない。
`rurifs-umount` は光ディスクにも下位のレイヤーにも触らず、共通基盤だけを使うので、構成の起点を持たない。

| 規則 | 根拠 |
|------|------|
| **要求処理経路において、FUSE レイヤーは UDF レイヤーを直接呼ばない**。必ず論理ファイルアクセスを経由する | F-11 が「FUSE 本体やマウントを介さずに、単体で動作する」ことを要求し、`rurifs-dump` は FUSE レイヤーをリンクしないため |
| **ライフサイクル経路には要求処理経路の規則を適用しない**。`MountLifecycle` は起動・無効化・停止に限り `DeviceOpener` / `DeviceIoLock` / `MediumWatch`(デバイスレイヤー) と `VolumeProbe` / `DirectoryTreeBuilder`(UDF レイヤー) を直接扱う | F-10 / F-17 / F-18 の順序制約(排他確保 → レディ待ち → イジェクト抑止 → プローブ)を **1 箇所だけで表現する**ことが本クラスの責務であり、順序を各レイヤーへ分散させると順序そのものを検証できなくなる。組み立て後、`VolumeProbe` / `DirectoryTreeBuilder` は保持しない。メディア交換の待ち受けとイジェクト抑止の解除のために `MediumWatch` と `DeviceIoLock` を使い続けるが、要求処理経路からは触れない(→`functional-design-fuse.md`「MountLifecycle」) |
| **FUSE の `read` ハンドラは物理層 (`BlockCache::read_block`) を直接呼ばない** | F-20 の構造的制約。P1 で論理層の先頭に dirty 層を挿入するため |
| 光ディスクのドライブへのアクセスは必ず `DeviceSession` 経由。`OpticalDevice` を直接握らない。ホストのファイル操作（`FileCalls`）はドライブを触らないので対象外 | F-20 のデバイス I/O ロックによる直列化。例外は `ScsiOpticalDevice` の `open(2)` / `close(2)` のみ |
| 共通基盤は全レイヤーから参照してよいが、**共通基盤から上位レイヤーを呼ばない** | F-20 のロック階層。Logger は最内 |
| 下位レイヤーは上位レイヤーのヘッダを include しない。**唯一の例外が `DirectoryTreeBuilder`** で、UDF レイヤーに属しながらファイルシステムレイヤーの `MetadataTree` / `Node` / `InodeAllocator` を include する | 依存の一方向性。`DirectoryTreeBuilder` は**メタデータツリーの構築器**であり、構築対象の型を知る必要がある。構築はマウント時に一度だけ行われ、構築後は UDF レイヤーからツリーへ触れない(→`functional-design-udf-tree.md`「DirectoryTreeBuilder」) |

---

## 技術スタック

プロジェクト全体の技術選定は [architecture.md](architecture.md) を参照。ここでは本設計で
**新規に採用を確定する** ものと、その選定理由を示す。

| 分類 | 技術 | 選定理由 |
|------|------|----------|
| 言語 | C++20 | PRD 指定。`std::span` / `<bit>` の `std::endian`・`byteswap` 相当・指示付き初期化を、オンディスク構造の境界安全な解析に用いる |
| FUSE | libfuse3 **Low Level API** (`fuse_lowlevel.h`) | F-01 指定。High Level API はパス解決をライブラリ側が行うため、F-09 の安定 inode と `FUSE_CAP_EXPORT_SUPPORT` を制御できない |
| セッションループ | `fuse_session_loop_mt` | F-20。`-s` 指定時のみ `fuse_session_loop` |
| デバイス I/O | Linux `ioctl(SG_IO)` (`<scsi/sg.h>`) | F-06。libcdio 等の高レベルライブラリに依存しない |
| JSON 出力 | **自作の JsonWriter**(外部ライブラリなし) | F-11 の JSON 出力は rurifs からの一方向のシリアライズのみで、パーサーを必要としない。PRD「外部ライブラリに依存しない」方針と構造カバレッジ 100% の品質ゲートに合わせ、書き出し専用の最小実装とする |
| エラー伝播 | 自作 `Result<T>`(`std::expected` 相当) | 後述「例外を使用しない方針」参照。`std::expected` は C++23 のため自作する |
| テスト | Google Test / Google Mock | PRD 指定 |

### 例外を使用しない方針

rurifs は **通常のエラー経路に C++ 例外を用いない**。

1. FUSE の Low Level ハンドラは libfuse(C)から呼ばれる。例外を境界外へ透過させられないため、
   どのみち全ハンドラで捕捉が必要になる
2. メディア交換を待つスレッド (F-10) から例外が漏れるとプロセスが `std::terminate` する
3. RC / BC / MC/DC 100%(KPI)の達成において、暗黙の例外伝播経路は網羅の対象として扱いにくい

エラーは `Result<T>` で返し、呼び出し元が明示的に分岐する。
`std::bad_alloc` のみ例外として送出されうるものとし、これは捕捉せずプロセス終了を許容する
(メタデータの RAM 全展開 (F-08) が失敗した時点で継続する意味がないため)。

---

## コンポーネント設計

本章には、レイヤーをまたぐ依存の全体像を把握するための**クラス図（全体構造）**
のみを置く。各レイヤーのクラス図（属性・操作つき）と、そのレイヤーに属する
クラスの詳細（責務・インターフェース・依存関係・設計上の要点）は、
「## 分割方針」に従いレイヤー単位のサブドキュメントへ分割している
（`functional-design-block.md` / `-common.md` / `-device.md` / `-fs.md` /
`-fuse.md` / `-udf.md` / `-udf-descriptor.md` / `-udf-tree.md`。`rurifs-dump`専用クラスは従来どおり
[functional-design-dump.md](functional-design/functional-design-dump.md)、`rurifs-format`専用クラスは
[functional-design-format.md](functional-design/functional-design-format.md)、`rurifs-umount`専用クラスは
[functional-design-umount.md](functional-design/functional-design-umount.md)）。

### クラス図（全体構造）

> **属性・操作は省略し、クラスとレイヤーの関係のみを示す。**
> 各クラスの内部構造は各レイヤーのサブドキュメント（`functional-design-block.md`ほか）の
> 「クラス図」に記載する。

```mermaid
classDiagram
    namespace FUSEレイヤー {
        class FuseAdapter
        class MountOptions
        class MountLifecycle
        class ReplySink {
            <<interface>>
        }
        class KernelCacheNotifier {
            <<interface>>
        }
        class UnmountEndpoint
    }

    namespace ファイルシステムレイヤー {
        class FileSystem
        class DirtyLayer
        class Flusher
        class FlushFailures
        class CommitLoad
        class SpaceAccount
        class FileEditor
        class AttrPolicy
        class SnapshotSource
        class Snapshot
        class MetadataTree
        class Node
        class InodeAllocator
        class XattrView
        class ReadAhead
        class TreeWriter
        class NamespaceEditor
        class XattrEditor
        class Journal
        class JournalSink {
            <<interface>>
        }
        class KeyRecorder {
            <<interface>>
        }
        class JournalStore
        class EncodedRecord
        class JournalReplayer
    }

    namespace UDFレイヤー {
        class VolumeProbe
        class VolumeAcceptance {
            <<interface>>
        }
        class TreeStartAcceptance
        class TreeBuildPipeline
        class DescriptorFactory
        class DescriptorWriter
        class LogicalFormatter
        class Descriptor {
            <<interface>>
        }
        class ByteReader
        class PartitionMapper
        class MetadataPartition
        class DirectoryTreeBuilder
        class AllocationDescriptorReader
        class ExtendedAttributeReader
        class ExtendedAttributeParser
        class XattrMapper
        class FreeSpaceReader
        class FreeSpaceMap
        class BlockPlacer
        class FreshRanges
        class TrackSpace
        class BlockSet
        class CandidateSet
        class RecordedBitmap
        class ReferenceFilter
        class MetadataReads
        class MetadataCommitter
        class OverwriteObserver {
            <<interface>>
        }
    }

    namespace ブロックキャッシュレイヤー {
        class BlockCache
        class ReadOrder
        class MetadataPrefetcher
        class RecordedRangeMap
    }

    namespace デバイスレイヤー {
        class DeviceIoLock
        class DeviceSession
        class OpticalDevice {
            <<interface>>
        }
        class DeviceOpener {
            <<interface>>
        }
        class ScsiDeviceOpener
        class ImageDeviceOpener
        class ScsiOpticalDevice
        class ImageOpticalDevice
        class ImageBuffer
        class DriveWriteBuffer
        class DriveFormatter
        class RecordSink {
            <<interface>>
        }
        class ImageFileWriter
        class ReadyWaiter
        class WaitClock {
            <<interface>>
        }
        class MediumWatch
        class RecoveredBlocks
        class CachedWrites
        class FileCalls {
            <<interface>>
        }
        class PosixFileCalls
    }

    namespace フォーマットコマンド {
        class FormatCli
        class DiscFormatter
        class FormatProgress
    }

    namespace アンマウントのコマンド {
        class UmountCli
        class UmountCalls {
            <<interface>>
        }
        class PosixUmountCalls
    }

    namespace 共通基盤 {
        class Logger
        class Sink {
            <<interface>>
        }
        class Statistics
        class Crc32c
        class SocketCalls {
            <<interface>>
        }
        class PosixSocketCalls
        class ScopedFd
    }

    FuseAdapter --> FileSystem
    FuseAdapter ..> XattrView
    FuseAdapter --> MountOptions
    FuseAdapter --> ReplySink
    MountLifecycle --> DeviceOpener
    MountLifecycle ..> OpticalDevice
    MountLifecycle ..> DeviceIoLock
    MountLifecycle ..> ReadyWaiter
    MountLifecycle ..> VolumeProbe
    MountLifecycle ..> TreeStartAcceptance
    MountLifecycle ..> PartitionMapper
    MountLifecycle ..> TreeBuildPipeline
    MountLifecycle ..> DirectoryTreeBuilder
    MountLifecycle ..> KernelCacheNotifier
    MountLifecycle ..> MediumWatch

    FileSystem --> SnapshotSource
    TreeWriter --> SnapshotSource
    TreeWriter --> MetadataCommitter
    TreeWriter --> DeviceIoLock
    MountLifecycle ..> TreeWriter
    MountLifecycle ..> MetadataCommitter
    MetadataCommitter *-- FreeSpaceMap
    MetadataCommitter *-- TrackSpace
    MetadataCommitter ..> BlockPlacer
    MetadataCommitter ..> FreshRanges
    MetadataCommitter ..> MetadataReads
    MetadataReads --> DeviceSession
    MetadataCommitter *-- CandidateSet
    MetadataCommitter *-- RecordedBitmap
    CandidateSet *-- BlockSet
    ReferenceFilter *-- CandidateSet
    PartitionMapper --> ReferenceFilter
    MountLifecycle ..> ReferenceFilter
    MetadataCommitter ..> DeviceSession
    MetadataCommitter ..> DescriptorFactory
    MetadataCommitter ..> DescriptorWriter
    FileSystem --> BlockCache
    FileSystem --> ReadOrder
    FileSystem --> DirtyLayer
    FileSystem --> SpaceAccount
    SpaceAccount --> DirtyLayer
    SpaceAccount --> SnapshotSource
    SpaceAccount --> MetadataCommitter
    Flusher --> SpaceAccount
    Flusher ..> CommitLoad
    Flusher *-- FlushFailures
    CommitLoad ..> BlockPlacer
    CommitLoad *-- FreshRanges
    FileEditor --> SpaceAccount
    NamespaceEditor --> SpaceAccount
    XattrEditor --> SpaceAccount
    Flusher --> FileSystem
    Flusher --> DirtyLayer
    Flusher --> SnapshotSource
    Flusher --> BlockCache
    Flusher --> ReadOrder
    Flusher --> TreeWriter
    Flusher --> MetadataCommitter
    FuseAdapter --> Flusher
    FuseAdapter --> FileEditor
    FileEditor --> SnapshotSource
    FileEditor --> DirtyLayer
    FileEditor --> TreeWriter
    FileEditor --> MetadataCommitter
    FileEditor --> FileSystem
    FuseAdapter --> NamespaceEditor
    NamespaceEditor --> SnapshotSource
    NamespaceEditor --> DirtyLayer
    NamespaceEditor --> TreeWriter
    NamespaceEditor --> FileSystem
    FuseAdapter --> XattrEditor
    XattrEditor --> SnapshotSource
    XattrEditor --> TreeWriter
    MountLifecycle ..> Flusher
    TreeWriter ..> ReadOrder
    FuseAdapter ..> ReadAhead
    FileSystem --> PartitionMapper
    SnapshotSource ..> Snapshot
    Snapshot o-- MetadataTree
    MetadataTree *-- Node
    XattrView ..> Node
    XattrView ..> ExtendedAttributeParser
    XattrView ..> XattrMapper

    VolumeProbe ..> DescriptorFactory
    VolumeProbe --> DeviceIoLock
    VolumeProbe ..> RecordedRangeMap
    VolumeProbe ..> VolumeAcceptance
    VolumeAcceptance <|.. TreeStartAcceptance
    TreeStartAcceptance ..> DirectoryTreeBuilder
    TreeStartAcceptance ..> TreeBuildPipeline
    TreeBuildPipeline *-- MetadataPrefetcher
    TreeBuildPipeline *-- AllocationDescriptorReader
    TreeBuildPipeline *-- DirectoryTreeBuilder
    TreeStartAcceptance --> DeviceIoLock
    TreeStartAcceptance --> RecordedRangeMap
    DirectoryTreeBuilder ..> DescriptorFactory
    DirectoryTreeBuilder --> MetadataPrefetcher
    DirectoryTreeBuilder ..> InodeAllocator
    DirectoryTreeBuilder ..> MetadataTree
    DirectoryTreeBuilder --> AllocationDescriptorReader
    DirectoryTreeBuilder *-- ExtendedAttributeReader
    DirectoryTreeBuilder *-- FreeSpaceReader
    FreeSpaceReader --> PartitionMapper
    FreeSpaceReader --> MetadataPrefetcher
    FreeSpaceReader --> AllocationDescriptorReader
    FreeSpaceReader ..> FreeSpaceMap
    TrackSpace ..> DeviceSession
    AllocationDescriptorReader ..> DescriptorFactory
    AllocationDescriptorReader --> MetadataPrefetcher
    ExtendedAttributeReader --> MetadataPrefetcher
    ExtendedAttributeReader --> PartitionMapper
    ExtendedAttributeReader --> AllocationDescriptorReader
    DescriptorFactory ..> Descriptor
    DescriptorWriter ..> Descriptor
    LogicalFormatter ..> DescriptorWriter
    LogicalFormatter ..> DeviceSession
    DescriptorFactory ..> ByteReader
    PartitionMapper *-- MetadataPartition

    BlockCache --> DeviceIoLock
    MetadataPrefetcher --> RecordedRangeMap
    MetadataPrefetcher --> DeviceIoLock
    RecordedRangeMap ..> DeviceSession

    DeviceIoLock ..> DeviceSession
    DeviceSession --> OpticalDevice
    ReadyWaiter ..> DeviceSession
    ReadyWaiter --> WaitClock
    DeviceIoLock *-- MediumWatch
    DeviceSession --> MediumWatch
    DeviceIoLock *-- RecoveredBlocks
    DeviceSession --> RecoveredBlocks
    DeviceIoLock *-- CachedWrites
    DeviceSession --> CachedWrites
    ScsiOpticalDevice ..|> OpticalDevice
    ImageOpticalDevice ..|> OpticalDevice
    ScsiDeviceOpener ..|> DeviceOpener
    ImageDeviceOpener ..|> DeviceOpener
    ScsiDeviceOpener ..> ScsiOpticalDevice
    ImageDeviceOpener ..> ImageOpticalDevice
    ImageOpticalDevice *-- ImageBuffer
    ImageOpticalDevice *-- DriveWriteBuffer
    ImageOpticalDevice *-- DriveFormatter
    ImageOpticalDevice *-- RecordSink
    ImageFileWriter ..|> RecordSink

    FormatCli --> DeviceOpener
    FormatCli ..> OpticalDevice
    FormatCli ..> DeviceIoLock
    FormatCli ..> DiscFormatter
    FormatCli ..> FormatProgress
    DiscFormatter --> DeviceIoLock
    DiscFormatter --> WaitClock
    DiscFormatter --> FormatProgress
    DiscFormatter ..> ReadyWaiter
    DiscFormatter ..> LogicalFormatter

    Journal ..|> JournalSink
    Journal ..|> OverwriteObserver
    Journal --> JournalStore
    Journal ..> EncodedRecord
    JournalStore --> FileCalls
    PosixFileCalls ..|> FileCalls
    JournalReplayer --> FileSystem
    JournalReplayer --> FileEditor
    JournalReplayer --> NamespaceEditor
    JournalReplayer --> XattrEditor
    JournalReplayer --> Flusher
    JournalReplayer --> SpaceAccount
    DirtyLayer --> JournalSink
    NamespaceEditor --> JournalSink
    XattrEditor --> JournalSink
    Flusher --> Journal
    Journal --> KeyRecorder
    Flusher ..|> KeyRecorder
    MetadataCommitter --> OverwriteObserver
    FuseAdapter --> Journal
    MountLifecycle ..> Journal
    MountLifecycle ..> JournalStore
    Logger *-- Sink
    PosixSocketCalls ..|> SocketCalls
    ScopedFd --> SocketCalls
    UmountCli --> UmountCalls
    PosixUmountCalls ..|> UmountCalls
    FileSystem *-- AttrPolicy
    MountOptions ..> AttrPolicy
```

**図の読み方**:

- 本図は、レイヤーの間の依存を追うための主なクラスと関連を示す。**載っていないクラスがある**。各レイヤーのクラスは、そのレイヤーのサブドキュメントのクラス詳細が定める
- 次のクラスは、同一レイヤー内の別クラスに所有される実装細部である。**レイヤー間の依存を追うときは読み飛ばしてよい**:
  `MountOptions` / `Node` / `MetadataPartition` / `ByteReader` / `ScsiDeviceOpener` / `ImageDeviceOpener` / `ScsiOpticalDevice` / `ImageOpticalDevice` / `ImageBuffer` / `DriveWriteBuffer` / `DriveFormatter` / `ImageFileWriter` / `Sink`
- 共通基盤(`Logger` / `Sink` / `Statistics` / `SocketCalls` / `ScopedFd` など)は全レイヤーから参照されるため、**各レイヤーから共通基盤への関連線は引かない**。
  `Statistics` に関連線が無いのはこのためである(→[レイヤー間の規則](#レイヤー間の規則))
- `MetadataPrefetcher` → `PartitionMapper::resolve_metadata()` → `AllocationDescriptorReader` →
  `DirectoryTreeBuilder` の組み立ては `TreeBuildPipeline`（`rurifs_core`、[functional-design-udf-tree.md](functional-design/functional-design-udf-tree.md)
  「TreeBuildPipeline」）が持ち、`MountLifecycle`（本節）と `DumpCli::collect_file_tree()`
  （[functional-design-dump.md](functional-design/functional-design-dump.md)）の両方がこれを使う

**関連の種類の読み方**:

| 記法 | 意味 | 本設計での例 |
|------|------|-------------|
| `*--` | コンポジション(所有し、生存期間を共にする) | `PartitionMapper *-- MetadataPartition` |
| `o--` | 集約(参照を保持するが所有しない) | `Snapshot o-- MetadataTree`(バージョンを共有する) |
| `-->` | 参照・利用(メンバとして参照を保持する) | `FileSystem --> BlockCache` |
| `..>` | 一時的な依存(戻り値・引数・局所変数としてのみ現れる) | `DeviceIoLock ..> DeviceSession` |
| `..\|>` | インターフェースの実現 | `ScsiOpticalDevice ..\|> OpticalDevice` |

---

## 主要フロー（シーケンス図）

### マウント処理

> `Main->>Fuse: run()` は `FuseAdapter` のメンバではなく、
> `src/fuse/main.cpp` の `main()` 自身が `fuse_session_new()` 以降を直接呼ぶ
> （→`functional-design-fuse.md`「FuseAdapter」）。

```mermaid
sequenceDiagram
    actor User
    participant Main as rurifs (main)
    participant Life as MountLifecycle
    participant Dev as ScsiOpticalDevice
    participant Wait as ReadyWaiter
    participant Sess as DeviceSession
    participant Probe as VolumeProbe
    participant Tree as DirectoryTreeBuilder
    participant Fuse as FuseAdapter

    User->>Main: rurifs /dev/sr0 /mnt/bd
    activate Main
    Main->>Main: MountOptions の解析
    Main->>Life: startup(opts)
    activate Life

    Note over Life,Dev: F-10: 排他確保が最初。レディ待ちより前。<br/>開くのは DeviceOpener::open()（テスト用でないプログラムでは ScsiDeviceOpener）
    Life->>Dev: open("/dev/sr0", exclusive)
    activate Dev
    Dev->>Dev: stat(2): ブロックデバイスノードか
    Dev->>Dev: open(O_RDWR | O_NONBLOCK | O_EXCL)<br/>カーネルのメディア変更の問い合わせが止まる
    Dev-->>Life: OK (state = kAcquired)
    deactivate Dev

    Note over Life,Sess: F-17: レディ待ちからメディア情報の取得までを 1 コマンド列で
    Life->>Sess: begin_session("ready")
    activate Sess
    Life->>Wait: wait(session)
    activate Wait
    Wait->>Sess: TEST UNIT READY
    alt 2/04/02・2/04/00
        Wait->>Sess: START STOP UNIT (Start=1, LoEj=0, Immed=0)
    else 2/3A/02 かつ -o load_medium
        Wait->>Sess: GET CONFIGURATION (Removable Medium の Load ビット)
        Wait->>Sess: START STOP UNIT (Start=1, LoEj=1, Immed=0)
    end
    loop Ready になるまで（ready_timeout まで、1 秒間隔）
        Wait->>Sess: TEST UNIT READY
    end
    alt Ready
        Wait-->>Life: OK
    else メディア無し・トレイ開放・デバイス入出力エラー・タイムアウト
        Wait-->>Life: Error(kNoMedium / kTrayOpen / kDeviceIo / kReadyTimeout)
        Life-->>Main: マウント失敗 (F-04 / F-17)
    end
    deactivate Wait
    Life->>Sess: prevent_medium_removal(): PREVENT ALLOW MEDIUM REMOVAL (Prevent)
    Note over Sess: 失敗したらマウント失敗 (F-10)
    Sess->>Sess: identify_media(): GET CONFIGURATION / READ DISC INFORMATION /<br/>READ CAPACITY
    Sess-->>Life: MediaInfo
    deactivate Sess

    Life->>Sess: RecordedRangeMap.refresh(): SRM-POW の BD-R だけ READ DISC INFORMATION と<br/>全トラックの READ TRACK INFORMATION (NWA / LRA・セッション番号)
    opt -o ro でなく、置き場所にジャーナルがある
        Life->>Sess: recover_leftover_journal(): ボリューム構造と識別鍵を読み、その識別鍵のジャーナルがあれば照合し、メタデータの上書きの途中だった中身を表に入れる。以後の read10() は表を優先する（functional-design-journal.md「当て方」）
    end
    Life->>Probe: probe(media, range, failures, TreeStartAcceptance)
    activate Probe
    Note over Probe: F-02: SRM-POW の BD-R ではセッションを選び、その開始位置 S を基準にする<br/>(クローズドセッションを後ろから、無ければ最後のセッション)。ツリーの起点を読めない候補も飛ばす。Blu-ray 以外の媒体とブランクディスクは読まない
    Probe->>Probe: Volume Recognition Sequence の走査 (S+16 から)
    Probe->>Probe: Anchor 探索 (S+256 / N-256 / N。オープンセッションは S+256 / S+512)
    Probe->>Probe: Volume Descriptor Sequence の読み込み
    Probe->>Probe: Partition Map 解析 → VolumeLayout::partitions
    Probe-->>Life: VolumeLayout (走査が失敗したときは Error。マウントはその Error で失敗する)
    deactivate Probe
    Life->>Life: classify_format(layout, media)
    alt kSupported
        Note over Life: 次の build(layout) へ進む
    else Virtual Partition・Sparable Partition・Metadata Partition なし・ブランク等
        Note over Life: 非サポート。partition mapping を試みない
        Life-->>Main: Error(kUnsupportedFormat, 理由) → マウント失敗 (F-04)
    end

    Life->>Tree: build(layout)
    activate Tree
    Note over Tree: F-19: LBA 昇順のチャンク計画で一括読み込み
    Tree->>Sess: READ(10) x 転送単位数
    Tree->>Tree: File Entry / FID を解析しツリー構築
    Tree-->>Life: MetadataTree
    deactivate Tree
    opt -o ro でない
        Life->>Tree: read_free_space(): Unallocated Space Bitmap と Metadata Bitmap File を読む（Access Type が 0 なら読まずに追記型の空き領域を返す）。読めなければ解析の失敗として記録する
        Life->>Tree: has_unique_id_mapping(): System Stream Directory を読み、Unique ID Mapping Data Stream の有無を調べる。読めなければ解析の失敗として記録する
        Life->>Sess: identify_write_features(): GET CONFIGURATION（BD Write Feature・Real Time Streaming Feature）
        Life->>Sess: TrackSpace::load(): SRM+POW の BD-R だけ READ DISC INFORMATION と全トラックの READ TRACK INFORMATION。失敗は解析の失敗として記録する
        Life->>Life: refusal_of(): classify_write_support()（Unique ID Mapping Data Stream・Named Stream の有無と、ドライブが書けるかを含む）と、Mirror File へ切り替えた記録を除いた解析の失敗の有無で記録できるかを判定する。変更を当てるなら、2 つ以上の名前から参照されるディレクトリは後で判定する<br/>記録できなければ（表があれば空にして、probe() からもう一度行う）、当てるジャーナルが残っていれば kDiscNotRecovered、-o rw なら kReadOnly でマウント失敗、指定なしなら読み取り専用にする
        Life->>Life: 記録できるなら、残っていたジャーナルを当てられなければ kJournalNotApplied でマウント失敗。当てたなら、Journal を作り、どこからも指されていない候補を RAM の空き領域で空きに戻す
    end
    Life->>Life: 一括検証: 記録済み範囲の外を指すファイルを WARNING へ (F-19。ディスクは読まない)
    Life->>Sess: count_free_blocks(): TrackSpace を持つ読み書きできるマウントでなく、has_unknown_free_space() が真のときだけ READ DISC INFORMATION と<br/>全トラックの READ TRACK INFORMATION (Free Blocks)。失敗は WARNING を出して空きを 0 とする
    Life->>Life: lock->medium().start_watching()（ここからメディアが無いセンスも交換として扱う）

    Life-->>Main: FileSystemHandle
    deactivate Life
    opt ジャーナルを使う
        Main->>Main: set_up_journal(): 残っていたジャーナルの変更を RAM に戻し、ジャーナルを始める。失敗したらマウント失敗
    end
    Main->>Main: build_fuse_args(handle.is_writable, new_mount_source())（読み書きできるマウントでなければ ro を付ける。取り付け元をマウントごとに違う名前にする）
    Main->>Main: fuse_session_new() → fuse_session_mount() → fuse_daemonize()
    Main->>Main: open_unmount_endpoint(): rurifs-umount がつなぐ接続口を開く。開けなければ WARNING を出して続ける
    opt 読み書きできるマウント
        Main->>Main: 書き出しのスレッドを起こす
    end
    Main->>Life: watch_medium(handle, notifier)<br/>（SIGHUP・SIGINT・SIGTERM を止めて呼ぶ）
    Main->>Fuse: run()
    activate Fuse
    Note over Fuse: ここで初めて FUSE 要求を受け付ける (F-20)
    Fuse-->>User: マウント完了
    deactivate Fuse
    deactivate Main
```

**フロー説明**:
1. `MountOptions` を解析し、不正な値はこの時点で拒否する(マウント後に発覚させない)
2. **`O_EXCL` の取得を最初に行う** (F-10)。レディ待ちの数十秒に割り込まれる窓を作らない
3. レディ待ち〜イジェクト抑止〜メディア情報取得を **1 つの `DeviceSession`** で実行する (F-20)。
   レディ待ちの分岐とタイムアウトは [functional-design-device.md](functional-design/functional-design-device.md)「ReadyWaiter」が定める。
   メディア情報の取得は `identify_media()` にまとめてある。どの失敗でマウントを止めるかは
   `identify_media()` の仕様に従う（[functional-design-device.md](functional-design/functional-design-device.md)）
4. マウントを失敗させる条件は [functional-design-fuse.md](functional-design/functional-design-fuse.md)「MountLifecycle」の
   「マウントの成否」に従う (F-04)
5. ツリー構築は `fuse_session_loop_mt` の開始**前**に完了する (F-20)
6. ツリー構築の後、記録済み範囲の外を指すファイルの件数と先頭 5 件のパスを WARNING に出す (F-19)。
   RAM 上のツリーと記録済み範囲だけで判定し、ディスクは読まない

---

### read(2)(キャッシュミス)

```mermaid
sequenceDiagram
    actor App as アプリケーション
    participant Fuse as FuseAdapter
    participant FS as FileSystem
    participant Snap as Snapshot
    participant Cache as BlockCache
    participant Lock as DeviceIoLock
    participant Sess as DeviceSession

    App->>Fuse: read(fd, buf, 4096) @ offset 1MiB
    activate Fuse
    Fuse->>FS: begin_read()
    FS-->>Fuse: Turn (受付順)
    Fuse->>FS: read_file(ino, 1MiB, 4096, turn)
    activate FS

    FS->>FS: dirty_.collect() で dirty 層から要求範囲を写し取り、同じロックの中でスナップショットを取る（データロックはこの中だけ。Turn の後）
    FS->>Snap: node(ino)
    Snap-->>FS: const Node*
    FS->>FS: split() で区間へ分解
    Note over FS: 取得元: kDirty / kEmbedded / kPhysical / kZeroFill<br/>dirty 層に無い範囲だけをディスクの区間にする (F-26)

    loop 各区間
        alt kPhysical
            FS->>Cache: read_block(ecc_no, turn)
            activate Cache
            Cache->>Cache: キャッシュロック取得
            alt ヒット
                Cache-->>FS: BlockReadResult{ref} (I/O なし)
            else 実行中 (他スレッドが読み込み中)
                Cache->>Cache: PendingRead を共有し、ロック解放して待機
                Cache-->>FS: BlockReadResult{ref} (重複読み出しなし: F-20)
            else ミス
                Cache->>Cache: キャッシュロック解放 → Turn を待つ → 再取得して表を引き直す
                Cache->>Cache: PendingRead 登録 → キャッシュロック解放
                Cache->>Lock: begin_session("read-block")
                activate Lock
                Lock-->>Sess: DeviceSession
                Cache->>Sess: read10(lba, 32)
                alt Blank Check (SK=8)
                    Sess-->>Cache: SenseData
                    Cache-->>FS: BlockReadResult{unrecorded = true} (リトライしない: F-13)
                    Note over FS: 種別 0 の AD が指す範囲 → EIO (F-02)
                else その他の読み込みエラー
                    Sess-->>Cache: SenseData
                    Cache->>Cache: F-13 リトライ (指数バックオフ)
                end
                Sess-->>Cache: 64 KiB
                deactivate Lock
                Cache->>Cache: キャッシュロック再取得 → 登録 → 待機者を起床
                Cache-->>FS: BlockReadResult{ref}
            end
            deactivate Cache
        else kZeroFill
            FS->>FS: ゼロ埋め (種別 1 / 2 の AD、またはノードの末尾と dirty 範囲の末尾の間。I/O を発行しない: F-02)
        else kEmbedded / kDirty
            FS->>FS: ICB 内のデータ、または写し取った dirty 層の内容をコピー
        end
    end

    FS-->>Fuse: 合成した 4096 バイト
    deactivate FS
    Fuse->>Fuse: fh の ReadAhead::on_read(off, 4096) で先読みの範囲を決める
    Fuse-->>App: fuse_reply_buf
    Fuse->>FS: read_ahead(ino, range, turn)
    Note over FS: 順番どおりの読み出しなら、同じ Turn の中で<br/>同じエクステントの後続を prefetch_block() する
    Fuse->>Fuse: Turn を破棄
    deactivate Fuse
```

---

### write(2) と書き出し

`write(2)` は dirty 層に載せて返り、ディスクへの書き出しは書き出しのスレッドが後で行う（PRD F-25 の遅延耐久性）。
dirty の総量が `dirty_limit` を超えている間は、`write(2)` の応答を保留し、総量が戻った後に書き出しのスレッドが応答する（ライトバックスロットリング）。書き出しに失敗して総量を減らせないときは、`EIO` で応答する。
要求を処理するスレッドは待たないので、その間も読み出しの要求を受け取る（functional-design-fs.md「Flusher」の「応答待ちの列」）。

```mermaid
sequenceDiagram
    actor App as アプリケーション
    participant Fuse as FuseAdapter
    participant Fl as Flusher
    participant FS as FileSystem
    participant D as DirtyLayer

    App->>Fuse: write(fd, buf, n) @ offset
    Fuse->>FS: write_file(ino, offset, buf)
    Note over FS: SpaceAccount で使える空きに入るかを確かめる
    alt 入らない
        FS-->>Fuse: kNoSpace
        Fuse->>Fl: on_refused()（記録すると空く場所があれば、書き出しのスレッドを起こす）
        Fuse-->>App: fuse_reply_err(ENOSPC)
    else 入る
        FS->>D: write()（データロックの中で区間に載せる）
        D-->>FS: WriteEffect（初めて dirty になったか）
        FS-->>Fuse: WriteOutcome
        Fuse->>Fl: on_written(effect)（初めて dirty になった・総量が dirty_limit の半分以上・空きのための書き出しが要るときだけ、書き出しのスレッドを起こす）
        Fuse->>Fl: reply_when_admitted(WriteReply)
        alt 総量が dirty_limit 以下で、応答待ちの列が空
            Fl-->>App: fuse_reply_write(n)（要求を処理するスレッドから）
        else ライトバックスロットリング
            Note over Fl: 応答待ちの列に入れ、要求を処理するスレッドは抜ける
            Fl-->>App: 総量が戻った後に fuse_reply_write(n)、書き出せなければ fuse_reply_err(EIO)（書き出しのスレッドから）
        end
    end
    Note over Fl: 書き込みに失敗し、書き直しも失敗したら、以後の変更する操作は<br/>dirty 層に載せる前に EIO で断る
    Note over Fl: 契機が来たら、Turn を取ったコマンド列で<br/>データを書き、File Entry を切り替え、dirty 層から外す<br/>（functional-design-fs.md「Flusher」のラウンドの手順）
```

`fsync(2)` と `close(2)` は書き出しを待たない（functional-design-fuse.md「FuseAdapter」）。`fsync(2)` はジャーナルの変更のログを同期してから返す（functional-design-journal.md「書く時点と同期」）。
アンマウントでは、`MountLifecycle::shutdown()` が ALLOW の前に `Flusher::finish()` で全 dirty データを書き出す。
`fusermount3 -u` はこの書き出しを待たずに戻る。`rurifs-umount` は、書き出しの結果が届くまで待つ（[functional-design-umount.md](functional-design/functional-design-umount.md)）。

---

### 書き込みから記録の後の読み出しまでのデータの流れ

64 KiB（1 ECC ブロック）の記録済みのファイルの位置 100 に 10 バイトを書き、読み、書き出し、もう一度読む例で、データがどこにあるかの変化を示す。
読み出しは、ページキャッシュに無いとき（捨てた後）の流れである。手順の細部は、各段の `Note` が指す図に任せる。

```mermaid
sequenceDiagram
    actor App as アプリ
    participant FS as FileSystem
    participant D as DirtyLayer
    participant Cache as BlockCache
    participant Fl as Flusher
    participant Disk as ディスク

    rect rgb(240, 240, 240)
    Note over App,D: 1. write(2) 位置 100 に 10 バイト。応答の保留とロックは「write(2) と書き出し」
    App->>FS: write
    FS->>D: [100, 110) を載せる
    end

    rect rgb(240, 240, 240)
    Note over App,Disk: 2. read(2) 位置 0 から 64 KiB。Turn・集約・リトライは「read(2)(キャッシュミス)」
    App->>FS: read
    FS->>D: [100, 110) を写す
    FS->>Cache: 位置 A の ECC ブロックを読む
    Cache->>Disk: 無ければ位置 A の 64 KiB を読む
    FS-->>App: [0, 100)・[110, 65536) はディスクの内容、[100, 110) は dirty で合成
    end

    rect rgb(240, 240, 240)
    Note over FS,Disk: 3. 書き出し。契機・相乗り・失敗時の扱いは functional-design-fs.md「Flusher」
    Fl->>FS: [0, 64 KiB) を読む（2 と同じ合成）
    Fl->>Cache: 空いている位置 B のブロックを捨てる
    Fl->>Disk: 位置 B に 64 KiB を書く
    Fl->>Disk: File Entry を位置 B を指すように切り替え、位置 A を空きに戻す
    Fl->>D: [100, 110) を外す
    end

    rect rgb(240, 240, 240)
    Note over App,Disk: 4. ページキャッシュを捨ててから read(2) 位置 0 から 64 KiB。「read(2)(キャッシュミス)」
    App->>FS: read
    FS->>Cache: 位置 B の ECC ブロックを読む
    Cache->>Disk: 3 で捨てたので、位置 B の 64 KiB を読む
    end
```

| 段 | ページキャッシュ | dirty 層 | BlockCache | ディスク・メタデータ |
|---|---|---|---|---|
| 1 の後 | （カーネルが扱う） | [100, 110) | 位置 A（あれば） | File Entry は位置 A、A は使用中 |
| 2 の後 | 読んだ 64 KiB が残る（`keep_cache`） | [100, 110) | 位置 A | 同上 |
| 3 の後 | 同上 | なし | 位置 A（もう読まれない）。位置 B は無い | File Entry は位置 B、B は使用中、A は空き |
| 4 の後 | 捨てた後に読んだ 64 KiB | なし | 位置 B | 同上 |

ページキャッシュに残すのは `keep_cache` による。理由は functional-design-fuse.md「FuseAdapter」の設計上の要点にある。

---

### 異常終了の後の再マウント

読み書きできるマウントで、識別鍵のジャーナルが残っていれば、`MountLifecycle::startup()` が照合し、メタデータの上書きの途中だった中身をメモリの表に入れてから、ボリュームを読む。続いて `main()` が FUSE のセッションを作る前に、変更を RAM に戻す。ディスクへは、マウントの後に書き出しのスレッドが書く。変更を戻せないか、戻しても記録できないディスクなら、ディスクを変えずにマウントを失敗させる。順序と規則は [functional-design-journal.md](functional-design/functional-design-journal.md)「当て方」が定める。

---

### メディア交換の検出

マウントが成り立った後（イジェクト抑止中）にメディアが交換された、または強制的に取り出されたことを、
rurifs が発行したコマンドのセンスで検出する (F-10)。検出は `DeviceSession` の中で完結し、
上の層は `MediumWatch` を読むか待つ（functional-design-device.md「DeviceSession」の「メディア交換の検出」）。

要求のスレッドと待ち受けのスレッドの関係は「スレッドの関係」の図に示す。

カーネルのキャッシュを捨てさせるのは、`keep_cache` で残したページと属性のキャッシュから、
前のディスクの内容が rurifs を通らずに返るためである（PRD「誤った内容を返すのではなく `EIO` で失敗させる」）。
要求のスレッドからは呼ばない。libfuse のヘッダは、関係するファイル操作の実行中に呼ぶとデッドロックするという注意を `fuse_lowlevel_notify_inval_entry()` には付けているが、`fuse_lowlevel_notify_inval_inode()` には付けていない。
それでも、同じ inode の処理中に呼んで安全かは確かめていない。待ち受けのスレッド 1 本が、
メディア交換を 1 回検出したときに全 inode について呼ぶことで、全 inode の無効化を一度だけ、要求の応答と切り離して行う。

---

### スレッドの関係

rurifs のプロセスで動くスレッドと、要求の処理・メディア交換の検出と無効化・シグナルによる停止の関係を示す。
rurifs が自分で作るスレッドは待ち受けのスレッドと、読み書きできるマウントの書き出しのスレッドで、要求を処理するスレッドは libfuse が作る
（シグナルの扱いは functional-design-fuse.md「非メンバ関数: main.cpp の `on_` で始まる関数と main」の「シグナルの扱い」）。

| ラベル | 意味 |
|---|---|
| `[main]` | `main()` を実行するスレッド |
| `[要求]` | FUSE の要求を処理するスレッド。既定（`fuse_session_loop_mt()`）では libfuse のワーカー、`-s`（`fuse_session_loop()`）では main のスレッド |
| `[watcher]` | `MountLifecycle::watch_medium()` が起こす待ち受けのスレッド（`std::jthread`） |
| `[flusher]` | 読み書きできるマウントで `Flusher` が起こす書き出しのスレッド（`std::jthread`）。ディスクへの書き出しのほか、応答を保留した `write(2)`・サイズや領域の編集に応答する。functional-design-fs.md「Flusher」 |
| `[MediumWatch]` | `MediumWatch` の条件変数による通知。スレッドではない |
| `[利用者]`・`[カーネル]` | rurifs の外 |

```mermaid
sequenceDiagram
    autonumber
    actor User as 利用者
    participant Kernel as カーネル
    participant Main as main のスレッド
    participant Fuse as libfuse のセッション
    participant Req as 要求を処理するスレッド
    participant Watcher as 待ち受けのスレッド
    participant Flusher as 書き出しのスレッド
    participant Dev as DeviceSession / MediumWatch
    participant Handler as libfuse のシグナルハンドラ

    Main->>Main: [main] MountLifecycle::startup()
    Main->>Main: [main] 残ったジャーナルがあれば JournalReplayer::replay()、続けて start_journal()（セッションの前）
    Main->>Fuse: [main] fuse_session_new()
    Main->>Fuse: [main] fuse_set_signal_handlers()
    Main->>Fuse: [main] fuse_session_mount()
    Main->>Fuse: [main] fuse_daemonize()（-f でなければ）
    Main->>Main: [main] open_unmount_endpoint()（接続口を開く。スレッドは作らない）
    Main->>Main: [main] SIGHUP・SIGINT・SIGTERM を止める
    Main->>Flusher: [main] 読み書きできるマウントなら start() でスレッドを起こす（止めたマスクを受け継ぐ。Flusher 自体はセッションの前に作ってある）
    Main->>Watcher: [main] watch_medium() でスレッドを起こす（止めたマスクを受け継ぐ）
    Main->>Main: [main] マスクを元に戻す
    Watcher->>Dev: [watcher] wait_for_change(stop_token) で待つ
    Main->>Fuse: [main] fuse_session_loop_mt()（-s なら fuse_session_loop()）
    activate Fuse

    par 要求の処理
        User->>Kernel: [利用者] ファイル操作
        Kernel->>Req: [カーネル] FUSE 要求
        Req->>Dev: [要求] begin_session() で I/O ロックを取り、DeviceSession で I/O
        alt I/O が成功
            Dev-->>Req: [要求] 結果
            Req-->>Kernel: [要求] 応答（DeviceSession を壊してロックを放す）
        else メディア交換を検出
            Dev->>Dev: [要求] report_change()
            Dev-->>Watcher: [MediumWatch] 条件変数で起こす
            Dev-->>Req: [要求] kMediaChanged
            Req-->>Kernel: [要求] EIO（DeviceSession を壊してロックを放す）
        end
    and キャッシュの無効化
        Watcher->>Watcher: [watcher] wait_for_change() が true で戻る
        loop ツリーの全 inode
            Watcher->>Kernel: [watcher] fuse_lowlevel_notify_inval_inode()
        end
        Note over Watcher: I/O ロックを取らない。<br/>要求の側がロックを放すのと並行しうる
    and シグナルによる停止
        User->>Kernel: [利用者] SIGTERM・SIGINT・SIGHUP
        Note over Kernel: 3 つを止めていないのは main のスレッドだけなので、<br/>main のスレッドに届く
        Kernel->>Handler: [main] main のスレッドの上で動く
        Handler->>Fuse: [main] fuse_session_exit()（終わらせる印を付けるだけ）
        Fuse-->>Main: [main] セッションループから戻る（シグナルの番号を返す）
    end
    deactivate Fuse

    Main->>Main: [main] UnmountEndpoint::stop_accepting()（rurifs-umount がつないでいれば受け、接続口を閉じる）
    Main->>Flusher: [main] 読み書きできるマウントなら close_replies()（書き出しのスレッドからの応答を止める）
    Main->>Fuse: [main] fuse_session_unmount()
    Main->>Main: [main] has_changed() を読む
    Main->>Flusher: [main] shutdown() の中で finish()。全 dirty データを書き出して join
    Main->>Watcher: [main] shutdown() で停止を求めて join
    Main->>Dev: [main] ALLOW → eject_on_unmount なら排出
    Main->>Main: [main] 書き出しに成功していれば Journal::finish_clean()
    Main->>Main: [main] SIGHUP・SIGINT・SIGTERM を止める（block_session_signals()）
    Main->>Fuse: [main] fuse_remove_signal_handlers()
    Main->>Fuse: [main] fuse_session_destroy()
    Main->>Main: [main] FileSystemHandle を壊し、ドライブとジャーナルを放す
    Main->>User: [main] 受けた接続があれば、rurifs-umount へ結果を送る
```

---

> `rurifs-dump` の起動フローは
> [functional-design-dump.md](functional-design/functional-design-dump.md) を参照。

---

## ファイル構造

rurifs がディスクのほかに持つ永続的なデータは、ホスト側ジャーナル（F-30）だけである。置き場所と中身は [functional-design-journal.md](functional-design/functional-design-journal.md)「ホストに置くファイル」が定める。

```
<journal_dir>/<識別鍵>/                    ホスト側ジャーナル（読み書きできるマウント）
実行時に参照するもの:
  /dev/sr0                                デバイスノード
  /etc/fuse.conf                          user_allow_other (F-09)
  /proc/self/mountinfo                    マウントの一覧。rurifs-umount が読む (F-37)
```

`rurifs-dump --format=json` の出力スキーマは
[functional-design-dump-output.md](functional-design/functional-design-dump-output.md) で定義する (F-11)。

---

## パフォーマンス最適化

プロジェクト全体のパフォーマンス要件は [architecture.md](architecture.md) を参照。
ここでは本設計に固有の最適化のみ記す。

- **チャンク計画による発行コマンド数の削減** (F-19): 隙間吸収の閾値をチャンクサイズと
  一致させることで、「シーク 1 回 ≒ チャンク 1 個の転送時間」という近似の下で
  総所要時間を最小化する。閾値を独立のオプションにしない(調整点を増やさない)
- **`readdir` の二分探索**: `Node::children_` を名前昇順に整列済みとし、
  子の名前の `lookup` を O(log n) にする。ディレクトリあたり 10,000 エントリでも
  1 ms 以内(非機能要件)を満たす
- **メタデータ常駐メモリの節約** (F-08 / KPI: 1 ファイルあたり 2 KiB 以内):
  Extended Attribute はマウント時に読み終え、`Node` が生バイト列 (`ExtendedAttributeSpaces`)
  として持つ。要求時にディスクリードを起こさないためである (F-15)。
  大多数のノードは Extended Attribute を持たないため、空の場合はベクタ 2 本を置かず
  `shared_ptr` 1 本を `nullptr` にする。名前は `std::string`、エクステント列は
  `std::vector<FileExtent>` のままとし、名前の連結バッファ化や小容量最適化は行わない。
  M3-c の実測（104,976 ファイルの仮想ディスクイメージ）で 1 ファイルあたり約 400 バイトと
  KPI の 5 分の 1 に収まったためである
- **ゼロコピーの回避を明示**: `fuse_reply_buf` へ渡すバッファは合成結果のコピーとする。
  `BlockCache` のブロックを直接返す最適化は、区間合成 (F-26) が必ず入る P1 で
  破綻するため P0 でも採らない
- **統計カウンタ**: `std::atomic<std::uint64_t>` の `memory_order_relaxed` 更新とし、
  ホットパスにロックを持ち込まない (F-20)

---

## セキュリティ考慮事項

一般原則は [architecture.md](architecture.md) を参照。本設計に固有の点のみ記す。

| 考慮事項 | 対策 |
|----------|------|
| ディスク由来の長さ・オフセットによるバッファオーバーラン | オンディスク構造の解析は `ByteReader` 経由に限定する。`ByteReader` は全ての読み出しで残量を検査し、`Result` を返す。生ポインタ演算による解析コードを書かない |
| 整数オーバーフロー(エクステント長の総和、`offset + size`) | 累算先を `std::uint64_t` とし、**加算回数と 1 項あたりの最大値の双方に上限を設けて桁あふれを構造的に排除する**。エクステント長の総和は 1 項が 2^30-1 バイト (長さ欄の下位 30 bit)、加算回数が `max_extents_per_file`(既定 65536) で打ち切られるため 2^46 を超えない。FID 走査のオフセットはループ条件が生バイト列の大きさで抑えられる。上限を緩める変更を入れる際はこの見積もりを再計算する。実行時検査のヘルパ (`checked_add`) は導入しない (真になる条件が存在しない分岐が増えるだけになる)。UBSan(`./scripts/sanitize.sh asan`)で符号付きオーバーフローを検出する |
| ICB 参照の循環による無限再帰 | ツリー構築時に訪問済み ICB の集合を保持し、再訪を検出したら当該枝を切って WARNING を記録する。ディレクトリ階層の深さ上限を **1024** とする |
| Metadata File の自己参照 | Metadata File のエクステント解決は `PartitionMapper` の**Physical Partition 経路のみ**を用いる。Metadata Partition を経由した解決を構造的に禁じる(型で区別する) |
| 巨大な Allocation Descriptor 列による OOM | 1 ファイルあたりのエクステント数に上限を設け(既定 65536)、超過時は解決を打ち切って WARNING を記録する。打ち切った範囲への `read(2)` のみ `EIO` とする |
| **AED 連鎖の循環による無限ループ** | 訪問済みブロック位置の集合で循環を検出し、連鎖長にも上限(既定 1024)を設ける。AED を格納するエクステント長が 1 論理ブロックを超える場合も不正として打ち切る (F-02) |
| シンボリックリンクによるマウントポイント外への誘導 | リンク先文字列を返すのみで解決しない (F-02)。閉じ込めは VFS の責務 |
| `trusted.*` xattr の参照 | `fuse_req_ctx()` から得た資格情報で `CAP_SYS_ADMIN` を確認し、なければ `EPERM` (F-15) |
| `-o allow_other` 時の権限昇格 | rurifs は setuid を用いず、デバイスへの権限はデバイスノードのグループ所属で得る。`-o ro` を指定するか、rurifs が記録できないディスクなら読み取り専用でマウントする（当てるジャーナルが残っていれば失敗させる）(F-01)。読み書きできるマウントでは、ファイルへの書き込み・属性の変更・領域の操作と、名前空間の操作（デバイスファイル・FIFO・ソケットの作成を除く。F-32）を受け付ける |
| アンマウントの接続口（F-37） | 抽象名前空間の UNIX ソケットで、同じネットワーク名前空間のどのユーザーもつなげる。rurifs は内容を受け取らず、結果の文を送るだけである。ほかのユーザーのプロセスが同じ名前を先に付けても、`rurifs-umount` は、相手のユーザーがマウントしたユーザーと違えば、アンマウントせずに終わる |
| 仮想ディスクイメージのファイルを渡された場合 | テスト用でないプログラムは仮想ディスクバックエンドを含まず、対象を実ドライブとして開く（ブロックデバイスノードでなければ `kNotBlockDevice`。architecture.md A-25）。テスト用のプログラムに渡されたイメージは実デバイスと同一の解析経路を通り、上記の境界チェックと循環検出がそのまま防御となる |
