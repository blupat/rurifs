# 機能設計書 (Functional Design Document)

本書は [product-requirements.md](../prd/product-requirements.md) が定義した「何を作るか」を、
「どう実現するか」へ落とし込む。対象は **MVP (P0) の F-01〜F-21 と F-34** とし、
P1 / P2 の要件については **P0 の実装が後から破綻しないための構造** のみを規定する。

## 分割方針

本書は計画のたびに全文を読む。そのため本書には、どの変更にも効く内容だけを置き、特定のレイヤーや話題に属する内容は次の単位でサブドキュメントへ分ける。各サブドキュメントが扱う範囲は「サブドキュメント」の表が定める。

- 「コンポーネント設計」はレイヤー単位で分ける。`blurayfs-dump`専用のクラスは 1 つのレイヤーとして扱う
- 1 つのレイヤーのクラスが持つ状態遷移は、そのレイヤーの文書に置く
- 複数レイヤーにまたがる話題（データモデル定義・アルゴリズム設計・エラーハンドリング）は話題単位で分ける
- クラス設計を含まない外部仕様（`blurayfs`と`blurayfs-dump`の CLI、`blurayfs-dump`の出力形式）は、クラス設計と分ける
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
| [functional-design-dump.md](functional-design/functional-design-dump.md) | `blurayfs-dump` のクラス設計（コンポーネント設計・主要フロー） | `blurayfs` 本体の設計が依存する記述は本書に残す。`blurayfs-dump` にしか現れないクラスの設計はサブへ |
| [functional-design-dump-output.md](functional-design/functional-design-dump-output.md) | `blurayfs-dump` の出力仕様（CLI オプション・終了ステータス・テキスト出力・JSON 出力スキーマ） | `blurayfs-dump` のクラス設計は`functional-design-dump.md`に残す。利用者・スクリプトから見える出力の外部仕様はこちらへ |
| [functional-design-block.md](functional-design/functional-design-block.md) | ブロック / キャッシュレイヤーのクラス図・クラス詳細 | 複数レイヤーにまたがる内容は本書に残す。単一レイヤーに閉じた設計はサブへ |
| [functional-design-common.md](functional-design/functional-design-common.md) | 共通基盤のクラス図・クラス詳細 | 同上 |
| [functional-design-device.md](functional-design/functional-design-device.md) | デバイスレイヤーのクラス図・クラス詳細 | 同上 |
| [functional-design-fs.md](functional-design/functional-design-fs.md) | ファイルシステムレイヤーのクラス図・クラス詳細 | 同上 |
| [functional-design-fuse.md](functional-design/functional-design-fuse.md) | FUSE レイヤーのクラス図・クラス詳細 | 同上 |
| [functional-design-fuse-cli.md](functional-design/functional-design-fuse-cli.md) | `blurayfs` の CLI（受け付けるオプション・終了ステータス・マウント失敗時のメッセージ形式） | オプションを解析・適用するクラス（`MountOptions`など）の設計は`functional-design-fuse.md`に残す。利用者から見える`blurayfs`のコマンドラインの外部仕様はこちらへ |
| [functional-design-udf.md](functional-design/functional-design-udf.md) | UDF レイヤーのクラス図と、ボリューム構造（VRS から Partition Map と LVID まで）を読む部品のクラス詳細 | 同上。UDF レイヤーの中では、下の 2 文書に当たらない部品をここへ |
| [functional-design-udf-descriptor.md](functional-design/functional-design-udf-descriptor.md) | UDF レイヤーのうち、descriptor・文字列のバイト列を値へ解釈する部品（I/O を行わない）のクラス詳細 | 同上。デバイスから読む部品は`functional-design-udf.md`か`functional-design-udf-tree.md`へ |
| [functional-design-udf-tree.md](functional-design/functional-design-udf-tree.md) | UDF レイヤーのうち、ファイル構造（File Set Descriptor から下）を読み、メタデータツリーを組み立てる部品のクラス詳細 | 同上 |
| [functional-design-data-model.md](functional-design/functional-design-data-model.md) | 複数レイヤーにまたがる基本型・エンティティの定義（ER図を含む） | 単一レイヤーに閉じた値型は各レイヤーのサブドキュメントへ。本書には残さない |
| [functional-design-algorithms.md](functional-design/functional-design-algorithms.md) | 複数レイヤーにまたがるアルゴリズム（inode番号算出・チャンク計画等） | 単一クラスの責務で説明しきれる手順は各レイヤーのサブドキュメントへ |
| [functional-design-error-handling.md](functional-design/functional-design-error-handling.md) | `Result<T>`/`Error`/`ErrorCode`の定義・errno マッピング・エラー処理の原則 | 個々のクラスのエラー返却の詳細は各レイヤーのサブドキュメントへ |

---

## システム構成図

本図は**責務のかたまりとレイヤーの積み重なり**を示す。
1 つのブロックが 1 つのクラスに対応するとは限らない。
型としての構造(所有関係・インターフェースの実現・どのクラスがどの型を持つか)は
「コンポーネント設計」のクラス図で示す。

```mermaid
flowchart TB
    subgraph app["実行バイナリ"]
        Blurayfs["blurayfs<br/>FUSE デーモン"]
        Dump["blurayfs-dump<br/>解析 CLI"]
    end

    subgraph fuse["FUSE レイヤー（blurayfs 専用）"]
        FuseIf["FUSE インターフェース<br/>ハンドラ登録・errno 変換"]
        Lifecycle["マウント制御<br/>起動と停止の順序・ステートマシン・メディア無効化"]
        Options["マウントオプション<br/>-o の解析・既定値・--help・--version"]
    end

    subgraph fs["ファイルシステムレイヤー"]
        Logical["論理ファイルアクセス<br/>inode とファイル内オフセットの世界<br/>区間分割と合成・ xattr の合成"]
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
        Common["ログ・統計・エラー型"]
    end

    Blurayfs --> FuseIf
    Blurayfs --> Lifecycle
    Blurayfs --> Options
    Dump --> Probe
    Dump --> Builder
    Dump --> Occupy

    FuseIf --> Logical
    FuseIf --> Options
    Lifecycle --> Options
    Lifecycle --> Probe
    Lifecycle --> Builder
    Lifecycle --> Occupy
    Lifecycle --> Ready

    Logical --> Meta
    Logical --> Mapping
    Logical --> Cache

    Builder --> Meta
    Builder --> Parse
    Builder --> Bulk
    Builder --> AdRead
    AdRead --> Parse
    AdRead --> Bulk
    Probe --> Parse
    Probe --> Mapping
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
```

### 責務ブロックと実装クラスの対応

| 責務ブロック | 実装クラス |
|-------------|-----------|
| FUSE インターフェース | `FuseAdapter` |
| マウント制御 | `MountLifecycle` |
| マウントオプション | `MountOptions` |
| 論理ファイルアクセス | `FileSystem` / `AttrPolicy` / `XattrView` |
| メタデータツリー | `SnapshotSource` / `Snapshot` / `MetadataTree` / `Node` / `InodeAllocator` |
| ボリューム解析 | `VolumeProbe` |
| ディレクトリツリー構築 | `DirectoryTreeBuilder` |
| Allocation Descriptor の解決 | `AllocationDescriptorReader` |
| Extended Attribute の読み出し・解析・マッピング | `ExtendedAttributeReader` / `ExtendedAttributeParser` / `XattrMapper` |
| 対応範囲外フォーマットの判定 | `classify_format()` / `FormatSupport` |
| descriptor 解析 | `DescriptorFactory` / `Descriptor` 階層 / `ByteReader` |
| partition mapping | `PartitionMapper` / `MetadataPartition` |
| ブロックキャッシュ | `BlockCache` |
| 読み出しの順序（受付順） | `ReadOrder` |
| 先読み（開いたファイルごと） | `ReadAhead` |
| メタデータ一括読み込み | `MetadataPrefetcher` / `RecordedRangeMap` |
| デバイス I/O 直列化 | `DeviceIoLock` / `DeviceSession` |
| レディ待ち | `ReadyWaiter` / `WaitClock` |
| デバイス占有制御 | `ScsiOpticalDevice`（排他オープン） / `DeviceSession`（イジェクト抑止） / `MediumWatch`（メディア交換の検出） |
| I/O バックエンド | `OpticalDevice` / `ScsiOpticalDevice` / `ImageOpticalDevice` |
| ログ・統計・エラー型 | `Logger` / `Sink` 階層 / `Statistics` / `Result` / `Error` |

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

**構成の起点は 2 つだけ**である。`MountLifecycle`(FUSE レイヤー) と
`DumpCli`(`blurayfs-dump` 専用、[functional-design-dump.md](functional-design/functional-design-dump.md))。
これ以外のクラスが、ライフサイクル経路を理由に要求処理経路の規則を外れることは認めない。

| 規則 | 根拠 |
|------|------|
| **要求処理経路において、FUSE レイヤーは UDF レイヤーを直接呼ばない**。必ず論理ファイルアクセスを経由する | F-11 が「FUSE 本体やマウントを介さずに、単体で動作する」ことを要求し、`blurayfs-dump` は FUSE レイヤーをリンクしないため |
| **ライフサイクル経路には要求処理経路の規則を適用しない**。`MountLifecycle` は起動・無効化・停止に限り `ScsiOpticalDevice` / `DeviceIoLock` / `MediumWatch`(デバイスレイヤー) と `VolumeProbe` / `DirectoryTreeBuilder`(UDF レイヤー) を直接扱う | F-10 / F-17 / F-18 の順序制約(排他確保 → レディ待ち → イジェクト抑止 → プローブ)を **1 箇所だけで表現する**ことが本クラスの責務であり、順序を各レイヤーへ分散させると順序そのものを検証できなくなる。組み立て後、`VolumeProbe` / `DirectoryTreeBuilder` は保持しない。メディア交換の待ち受けとイジェクト抑止の解除のために `MediumWatch` と `DeviceIoLock` を使い続けるが、要求処理経路からは触れない(→`functional-design-fuse.md`「MountLifecycle」) |
| **FUSE の `read` ハンドラは物理層 (`BlockCache::read_block`) を直接呼ばない** | F-20 の構造的制約。P1 で論理層の先頭に dirty 層を挿入するため |
| デバイスレイヤーへのアクセスは必ず `DeviceSession` 経由。`OpticalDevice` を直接握らない | F-20 のデバイス I/O ロックによる直列化。例外は `ScsiOpticalDevice` の `open(2)` / `close(2)` のみ |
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
| JSON 出力 | **自作の JsonWriter**(外部ライブラリなし) | F-11 の JSON 出力は blurayfs からの一方向のシリアライズのみで、パーサーを必要としない。PRD「外部ライブラリに依存しない」方針と構造カバレッジ 100% の品質ゲートに合わせ、書き出し専用の最小実装とする |
| エラー伝播 | 自作 `Result<T>`(`std::expected` 相当) | 後述「例外を使用しない方針」参照。`std::expected` は C++23 のため自作する |
| テスト | Google Test / Google Mock | PRD 指定 |

### 例外を使用しない方針

blurayfs は **通常のエラー経路に C++ 例外を用いない**。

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
`-fuse.md` / `-udf.md` / `-udf-descriptor.md` / `-udf-tree.md`。`blurayfs-dump`専用クラスは従来どおり
[functional-design-dump.md](functional-design/functional-design-dump.md)）。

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
    }

    namespace ファイルシステムレイヤー {
        class FileSystem
        class AttrPolicy
        class SnapshotSource
        class Snapshot
        class MetadataTree
        class Node
        class InodeAllocator
        class XattrView
        class ReadAhead
    }

    namespace UDFレイヤー {
        class VolumeProbe
        class VolumeAcceptance {
            <<interface>>
        }
        class TreeStartAcceptance
        class TreeBuildPipeline
        class DescriptorFactory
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
        class ScsiOpticalDevice
        class ImageOpticalDevice
        class ReadyWaiter
        class WaitClock {
            <<interface>>
        }
        class MediumWatch
    }

    namespace 共通基盤 {
        class Logger
        class Sink {
            <<interface>>
        }
        class Statistics
    }

    FuseAdapter --> FileSystem
    FuseAdapter --> XattrView
    FuseAdapter *-- MountOptions
    FuseAdapter --> ReplySink
    MountLifecycle --> OpticalDevice
    MountLifecycle --> DeviceIoLock
    MountLifecycle ..> ReadyWaiter
    MountLifecycle --> VolumeProbe
    MountLifecycle --> TreeStartAcceptance
    MountLifecycle --> PartitionMapper
    MountLifecycle ..> TreeBuildPipeline
    MountLifecycle --> DirectoryTreeBuilder
    MountLifecycle ..> KernelCacheNotifier
    MountLifecycle ..> MediumWatch

    FileSystem --> SnapshotSource
    FileSystem --> BlockCache
    FileSystem --> ReadOrder
    FileSystem ..> ReadAhead
    FuseAdapter ..> ReadAhead
    FileSystem --> PartitionMapper
    SnapshotSource ..> Snapshot
    Snapshot o-- MetadataTree
    MetadataTree *-- Node
    XattrView ..> Node
    XattrView --> ExtendedAttributeParser
    XattrView --> XattrMapper

    VolumeProbe --> DescriptorFactory
    VolumeProbe --> PartitionMapper
    VolumeProbe --> DeviceIoLock
    VolumeProbe --> RecordedRangeMap
    VolumeProbe ..> VolumeAcceptance
    VolumeAcceptance <|.. TreeStartAcceptance
    TreeStartAcceptance ..> DirectoryTreeBuilder
    TreeStartAcceptance ..> TreeBuildPipeline
    TreeBuildPipeline *-- MetadataPrefetcher
    TreeBuildPipeline *-- AllocationDescriptorReader
    TreeBuildPipeline *-- DirectoryTreeBuilder
    TreeStartAcceptance --> DeviceIoLock
    TreeStartAcceptance --> RecordedRangeMap
    DirectoryTreeBuilder --> DescriptorFactory
    DirectoryTreeBuilder --> MetadataPrefetcher
    DirectoryTreeBuilder --> InodeAllocator
    DirectoryTreeBuilder ..> MetadataTree
    DirectoryTreeBuilder --> AllocationDescriptorReader
    DirectoryTreeBuilder --> ExtendedAttributeReader
    AllocationDescriptorReader --> DescriptorFactory
    AllocationDescriptorReader --> MetadataPrefetcher
    ExtendedAttributeReader --> MetadataPrefetcher
    ExtendedAttributeReader --> PartitionMapper
    ExtendedAttributeReader --> AllocationDescriptorReader
    DescriptorFactory ..> Descriptor
    DescriptorFactory --> ByteReader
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
    ScsiOpticalDevice ..|> OpticalDevice
    ImageOpticalDevice ..|> OpticalDevice

    Logger *-- Sink
    FileSystem *-- AttrPolicy
    MountOptions ..> AttrPolicy
```

**図の読み方**:

- 本図は**全クラスと全関連を省略なく収録する**。クラスがどのレイヤーに属し、どの関連が存在するかは本図が基準となる
- 次のクラスは、同一レイヤー内の別クラスに所有される実装細部である。**レイヤー間の依存を追うときは読み飛ばしてよい**:
  `MountOptions` / `Node` / `MetadataPartition` / `ByteReader` / `ScsiOpticalDevice` / `ImageOpticalDevice` / `Sink`
- 共通基盤(`Logger` / `Sink` / `Statistics`)は全レイヤーから参照されるため、**各レイヤーから共通基盤への関連線は引かない**。
  `Statistics` に関連線が無いのはこのためである(→[レイヤー間の規則](#レイヤー間の規則))
- `MetadataPrefetcher` → `PartitionMapper::resolve_metadata()` → `AllocationDescriptorReader` →
  `DirectoryTreeBuilder` の組み立ては `TreeBuildPipeline`（`blurayfs_core`、[functional-design-udf-tree.md](functional-design/functional-design-udf-tree.md)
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
    participant Main as blurayfs (main)
    participant Life as MountLifecycle
    participant Dev as ScsiOpticalDevice
    participant Wait as ReadyWaiter
    participant Sess as DeviceSession
    participant Probe as VolumeProbe
    participant Tree as DirectoryTreeBuilder
    participant Fuse as FuseAdapter

    User->>Main: blurayfs /dev/sr0 /mnt/bd
    activate Main
    Main->>Main: MountOptions の解析
    Main->>Life: startup(opts)
    activate Life

    Note over Life,Dev: F-10: 排他確保が最初。レディ待ちより前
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
    Life->>Probe: probe(media, range, failures, TreeStartAcceptance)
    activate Probe
    Note over Probe: F-02: SRM-POW の BD-R ではセッションを選び、その開始位置 S を基準にする<br/>(クローズドセッションを後ろから、無ければ最後のセッション)。ツリーの起点を読めない候補も飛ばす。Blu-ray 以外の媒体とブランクディスクは読まない
    Probe->>Probe: Volume Recognition Sequence の走査 (S+16 から)
    Probe->>Probe: Anchor 探索 (S+256 / N-256 / N。オープンセッションは S+256 / S+512)
    Probe->>Probe: Volume Descriptor Sequence の読み込み
    Probe->>Probe: Partition Map 解析 → PartitionMapper 構築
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
    Life->>Life: 一括検証: 記録済み範囲の外を指すファイルを WARNING へ (F-19。ディスクは読まない)
    Life->>Sess: count_free_blocks(): has_unknown_free_space() が真のときだけ READ DISC INFORMATION と<br/>全トラックの READ TRACK INFORMATION (Free Blocks)。失敗は WARNING を出して空きを 0 とする
    Life->>Life: lock->medium().start_watching()（ここからメディアが無いセンスも交換として扱う）

    Life-->>Main: FileSystemHandle
    deactivate Life
    Main->>Life: watch_medium(handle, notifier)<br/>（FUSE のセッションを作った後。SIGHUP・SIGINT・SIGTERM を止めて呼ぶ）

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
    Fuse->>FS: acquire_snapshot()
    FS-->>Fuse: Snapshot (ロック取得なし)
    Fuse->>FS: begin_read()
    FS-->>Fuse: Turn (受付順)
    Fuse->>FS: read_file(snap, ino, 1MiB, 4096, turn)
    activate FS

    FS->>Snap: node(ino)
    Snap-->>FS: const Node*
    FS->>FS: split() で区間へ分解
    Note over FS: P0: kPhysical / kZeroFill / kEmbedded<br/>P1: 先頭に kDirty を挿入 (F-26)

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
                    Cache-->>FS: kUnrecorded (リトライしない: F-13)
                    Note over FS: 種別 0 の AD が指す範囲 → EIO<br/>-o ignore_unrecorded 指定時のみゼロ埋め (F-02)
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
            FS->>FS: ゼロ埋め (種別 1 / 2 の AD。I/O を発行しない: F-02)
        else kEmbedded
            FS->>FS: ICB 内のデータをコピー
        end
    end

    FS-->>Fuse: 合成した 4096 バイト
    deactivate FS
    Fuse->>Fuse: fh の ReadAhead::on_read(off, 4096) で先読みの範囲を決める
    Fuse-->>App: fuse_reply_buf
    Fuse->>FS: read_ahead(snap, ino, range, turn)
    Note over FS: 順番どおりの読み出しなら、同じ Turn の中で<br/>同じエクステントの後続を prefetch_block() する
    Fuse->>Fuse: Turn と Snapshot を破棄
    deactivate Fuse
```

---

### メディア交換の検出

マウントが成り立った後（イジェクト抑止中）にメディアが交換された、または強制的に取り出されたことを、
blurayfs が発行したコマンドのセンスで検出する (F-10)。検出は `DeviceSession` の中で完結し、
上の層は `MediumWatch` を読むか待つ（functional-design-device.md「DeviceSession」の「メディア交換の検出」）。

要求のスレッドと待ち受けのスレッドの関係は「スレッドの関係」の図に示す。

カーネルのキャッシュを捨てさせるのは、`keep_cache` で残したページと属性のキャッシュから、
前のディスクの内容が blurayfs を通らずに返るためである（PRD「誤った内容を返すのではなく `EIO` で失敗させる」）。
要求のスレッドからは呼ばない。libfuse のヘッダは、関係するファイル操作の実行中に呼ぶとデッドロックするという注意を `fuse_lowlevel_notify_inval_entry()` には付けているが、`fuse_lowlevel_notify_inval_inode()` には付けていない。
それでも、同じ inode の処理中に呼んで安全かは確かめていない。待ち受けのスレッド 1 本が、
メディア交換を 1 回検出したときに全 inode について呼ぶことで、全 inode の無効化を一度だけ、要求の応答と切り離して行う。

---

### スレッドの関係

blurayfs のプロセスで動くスレッドと、要求の処理・メディア交換の検出と無効化・シグナルによる停止の関係を示す。
blurayfs が自分で作るスレッドは待ち受けのスレッド 1 本だけで、要求を処理するスレッドは libfuse が作る
（シグナルの扱いは functional-design-fuse.md「非メンバ関数: main.cpp の `on_` で始まる関数と main」の「シグナルの扱い」）。

| ラベル | 意味 |
|---|---|
| `[main]` | `main()` を実行するスレッド |
| `[要求]` | FUSE の要求を処理するスレッド。既定（`fuse_session_loop_mt()`）では libfuse のワーカー、`-s`（`fuse_session_loop()`）では main のスレッド |
| `[watcher]` | `MountLifecycle::watch_medium()` が起こす待ち受けのスレッド（`std::jthread`） |
| `[MediumWatch]` | `MediumWatch` の条件変数による通知。スレッドではない |
| `[利用者]`・`[カーネル]` | blurayfs の外 |

```mermaid
sequenceDiagram
    autonumber
    actor User as 利用者
    participant Kernel as カーネル
    participant Main as main のスレッド
    participant Fuse as libfuse のセッション
    participant Req as 要求を処理するスレッド
    participant Watcher as 待ち受けのスレッド
    participant Dev as DeviceSession / MediumWatch
    participant Handler as libfuse のシグナルハンドラ

    Main->>Main: [main] MountLifecycle::startup()
    Main->>Fuse: [main] fuse_session_new()
    Main->>Fuse: [main] fuse_set_signal_handlers()
    Main->>Fuse: [main] fuse_session_mount()
    Main->>Fuse: [main] fuse_daemonize()（-f でなければ）
    Main->>Main: [main] SIGHUP・SIGINT・SIGTERM を止める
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

    Main->>Fuse: [main] fuse_session_unmount()
    Main->>Main: [main] has_changed() を読む
    Main->>Watcher: [main] shutdown() で停止を求めて join
    Main->>Dev: [main] ALLOW → eject_on_unmount なら排出
    Main->>Fuse: [main] fuse_remove_signal_handlers()
    Main->>Fuse: [main] fuse_session_destroy()
```

---

> `blurayfs-dump` の起動フローは
> [functional-design-dump.md](functional-design/functional-design-dump.md) を参照。

---

## ファイル構造

blurayfs はディスク以外に永続的なデータを持たない(P2 の F-30 ジャーナルを除く)。

```
（永続データなし）
実行時に参照するもの:
  /dev/sr0                                デバイスノード
  /etc/fuse.conf                          user_allow_other (F-09)
```

`blurayfs-dump --format=json` の出力スキーマは
[functional-design-dump-output.md](functional-design/functional-design-dump-output.md) で定義する (F-11)。

---

## パフォーマンス最適化

プロジェクト全体のパフォーマンス要件は [architecture.md](architecture.md) を参照。
ここでは本設計に固有の最適化のみ記す。

- **チャンク計画による発行コマンド数の削減** (F-19): 隙間吸収の閾値をチャンクサイズと
  一致させることで、「シーク 1 回 ≒ チャンク 1 個の転送時間」という近似の下で
  総所要時間を最小化する。閾値を独立のオプションにしない(調整点を増やさない)
- **`readdir` の二分探索**: `Node::children_` を名前昇順に整列済みとし、
  `lookup` を O(log n) にする。ディレクトリあたり 10,000 エントリでも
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
| `-o allow_other` 時の権限昇格 | blurayfs は setuid を用いず、デバイスへの権限はデバイスノードのグループ所属で得る。マウントは常に読み取り専用 (F-01) |
| `--image` に信頼できないイメージを渡された場合 | 実デバイスと同一の解析経路を通る。上記の境界チェックと循環検出がそのまま防御となる |
