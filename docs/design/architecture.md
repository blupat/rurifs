# 技術仕様書 (Architecture Design Document)

本書は rurifs を**どの技術で、どのような構造で作るか**を定める。
[product-requirements.md](../prd/product-requirements.md) が定義した非機能要件を、
検証可能な技術的制約へ落とし込むことが目的である。

他文書との境界は次のとおり。

| 文書 | 扱う範囲 | 本書との境界 |
|------|---------|-------------|
| [product-requirements.md](../prd/product-requirements.md) | 何を作るか。要件 ID (F-nn)・KPI・スコープ | 本書は要件を**技術で満たす方法**を書く。要件そのものは書かない |
| [functional-design.md](functional-design.md) | どう実現するか。クラス・データモデル・フロー | 本書は**プロジェクト全体に適用される決定**を書く。個々のクラスの設計は機能設計書 |
| [repository-structure.md](repository-structure.md) | ファイル・ディレクトリの配置 | 本書はレイヤーとディレクトリの**対応規則**まで。実際の配置は同書 |
| [development-guidelines.md](development-guidelines.md) | 開発者が従う規約・手順 | 本書は**ツールと設定の決定**まで。日々の運用手順は同書 |

---

## テクノロジースタック

### 言語・コンパイラ

| 技術 | バージョン | 選定理由 |
|------|-----------|----------|
| C++ | 20 | `std::span` によるオンディスク構造の境界安全な走査、`<bit>` の `std::endian` によるエンディアン判定、指示付き初期化による descriptor 構造体の可読性。いずれも UDF 解析の中核で使う |
| clang | 20 以上（開発環境は 20 (LLVM 20)） | **clang のみをサポートし、g++ は対象外**。理由は下記 |

**clang 単一サポートの理由**:

- 信頼性要件が要求する ASan / LSan / UBSan / TSan と、品質ゲートが要求する
  `-fcoverage-mcdc` による MC/DC 計装は、いずれも clang 側の実装が先行しており
  挙動が安定している
- コンパイラを 2 つ支えると、sanitizer の抑制リスト・カバレッジ計装・警告設定を
  二重に維持することになる。開発者は 1 人であり、その手間は割に合わない
- 配布形式がソースビルドのみであり、利用者に特定コンパイラを要求できる

### ビルド・ツールチェーン

| 技術 | バージョン | 用途 | 選定理由 |
|------|-----------|------|----------|
| CMake | 3.24 以上 | ビルドシステム | `CMakePresets.json` スキーマ version 2（3.20 で導入）によるプリセットでの構成切り替えが要件。警告をエラーにするかを構成ごとに切り替える `CMAKE_COMPILE_WARNING_AS_ERROR` が 3.24 で導入された |
| Ninja | — | ジェネレータ | フルビルド 5 分以内（PRD）の達成と、インクリメンタルビルドの応答性 |
| CMakePresets.json | schema v2 | 構成管理 | ジェネレータ・コンパイラをコマンドラインで毎回指定しない |

### ライブラリ・フレームワーク

| 技術 | バージョン | 用途 | 選定理由 |
|------|-----------|------|----------|
| libfuse3 | libfuse3-dev (Ubuntu 24.04) | FUSE **Low Level API** | High Level API はパス解決をライブラリ側が行うため、F-09 の安定 inode と `FUSE_CAP_EXPORT_SUPPORT` を制御できない |
| Linux `ioctl(SG_IO)` | `<scsi/sg.h>` | SCSI MMC コマンド発行 | F-06。カーネル同梱のインターフェースであり追加依存が不要 |
| Google Test / Google Mock | libgtest-dev (Ubuntu 24.04) | テスト | PRD 指定。apt 提供版を使い、FetchContent によるネットワーク依存を避ける |

### 開発ツール

| 技術 | バージョン | 用途 | 選定理由 |
|------|-----------|------|----------|
| clang-format | 20 | コード整形 | `.clang-format` で統一。pre-commit で強制 |
| clang-tidy | 20 | 静的解析 | `.clang-tidy` で統一。`WarningsAsErrors: '*'` により警告を許さない |
| llvm-profdata / llvm-cov | 20 | 構造カバレッジ計測 | `structural-coverage` スキルが RC / BC / MC/DC を算出する |
| pre-commit | venv (`/opt/venv`) | コミット前チェック | 整形・静的解析の実行漏れを構造的に防ぐ |
| fio | apt | スループット測定 | シーケンシャル読み込みスループット KPI の測定手段として PRD が指定 |
| lsscsi | apt | デバイス特定 | 実機テスト時のドライブ列挙 |

### 採用しない技術と理由

依存を増やさない判断は、後から覆すと影響が大きいため明示して固定する。

| 不採用 | 代替 | 理由 |
|--------|------|------|
| libcdio 等の光ディスク高レベルライブラリ | `ioctl(SG_IO)` 直接発行 | F-06 が要求するエラー注入可能な I/O 抽象化を、ライブラリの内部挙動に妨げられずに実装するため |
| nlohmann/json 等の JSON ライブラリ | 自作 `JsonWriter`（書き出し専用） | 必要なのは一方向のシリアライズのみでパーサーを要しない。品質ゲート（構造カバレッジ 100%）の対象範囲を必要最小限に保つ |
| spdlog | 自作 `Logger` / `Sink` 階層 | ログメッセージの ASCII 限定（言語ポリシー）をテストで機械検証する必要があり、Sink を差し替え可能な自前実装のほうが単純になる |
| Poco 等の汎用 C++ フレームワーク | 標準ライブラリ | PRD「外部ライブラリに依存しない」方針 |
| Valgrind | sanitizer（ASan / LSan / UBSan / TSan） | sanitizer と排他であり、FUSE デーモンを Valgrind 下で実行すると実用的な速度が出ない |
| 例外による通常のエラー伝播 | `Result<T>` | 後述「エラーハンドリングの一般原則」 |
| C++23 の `std::expected` | 自作 `Result<T>` | 言語標準が C++20 のため。インターフェースは `std::expected` に寄せ、将来の置き換えを容易にする |

---

## アーキテクチャパターン

### レイヤードアーキテクチャ

rurifs は 5 つのレイヤーと、全レイヤーから参照される共通基盤で構成する。
上位ほど POSIX の語彙（inode・オフセット・errno）に近く、下位ほど
メディアの語彙（LBA・SCSI コマンド・センスデータ）に近い。

```
┌──────────────────────────────────────────────┐
│ FUSE レイヤー                                 │ ← カーネルとの境界。errno へ変換
├──────────────────────────────────────────────┤
│ ファイルシステムレイヤー                       │ ← inode とファイル内オフセットの世界
├──────────────────────────────────────────────┤
│ UDF レイヤー                                  │ ← descriptor・partition mapping の世界
├──────────────────────────────────────────────┤
│ ブロック / キャッシュレイヤー                  │ ← 論理ブロック ↔ 物理 LBA
├──────────────────────────────────────────────┤
│ デバイスレイヤー                               │ ← SCSI コマンドと I/O バックエンド
└──────────────────────────────────────────────┘
        ↓ 参照が許可される向き（各レイヤー → 共通基盤）
        ✕ 逆向き（共通基盤 → 各レイヤー）の呼び出しは禁止
┌──────────────────────────────────────────────┐
│ 共通基盤（ログ・統計・エラー型）                │
└──────────────────────────────────────────────┘
```

各レイヤーに属する責務ブロックと実装クラスの対応は
[functional-design.md](functional-design.md) の「システム構成図」を参照。

### 各レイヤーの責務と依存規則

| レイヤー | 責務 | 禁止される依存 |
|---------|------|--------------|
| FUSE | ハンドラ登録、`fuse_reply_*`、`Error` → errno 変換、マウント制御、オプション解析 | 要求処理経路における **UDF レイヤー以下への直接アクセス** |
| ファイルシステム | inode 採番、メタデータツリーの保持、区間分割と合成、xattr の合成、属性ポリシーの適用、ホスト側ジャーナル (F-30) | FUSE レイヤーへの依存 |
| UDF | descriptor の解析と書き出し、Tag 検証、ボリューム解析、ディレクトリツリー構築、partition mapping、論理フォーマット | 上位レイヤーへの依存（下記の例外を除く） |
| ブロック / キャッシュ | ECC ブロック単位の LRU、重複要求の集約、一括読み込みのチャンク計画、読み出しのリトライ (F-13)、記録済み範囲の判定 (F-19) | **UDF の構造を解釈すること** |
| デバイス | I/O の直列化、MMC コマンド発行、メディア情報の識別 (F-05)、デバイス占有、メディア交換の検出、バックエンド切り替え、ホストのファイル操作のシーム（`FileCalls`。ドライブを触らないので `DeviceSession` を通さない） | 上位レイヤーへの依存 |
| 共通基盤 | ログ、統計、`Result` / `Error`、フロントエンドの間で共有する部品（マウントの一覧・ソケット） | **全ての上位レイヤー** |

**依存方向の原則**: 図の縦の並びがそのまま依存の向きである。
上位レイヤーから下位レイヤーへの呼び出しと include は、表の「禁止される依存」に当たらなければ、途中のレイヤーを飛ばしてもよい。
下位レイヤーから上位レイヤーへの呼び出しと include は、下記「明文化された例外」の表に載せたものに限る。
4 つのフロントエンド（FUSE レイヤーと、`rurifs-dump`・`rurifs-format`・`rurifs-umount` のそれぞれの専用コード）は互いに依存しない。

**適用範囲**: 「禁止される依存」の列のうち**要求処理経路**（マウント後、1 回のシステムコールを処理して返すまで）
についての禁止は、**ライフサイクル経路**（起動・無効化・停止）には適用しない。
この禁止を外れてよいのは、ライフサイクル経路を担う構成の起点（composition root）だけである。
2 つの経路の定義、区別する理由、および構成の起点が `MountLifecycle` と `DumpCli` と `FormatCli` の
3 つに限られることは [functional-design.md](functional-design.md) の「レイヤー間の規則」が定める。

**明文化された例外**（上向きの依存だけを載せる。増やさない。追加する場合は本書の改訂を伴う）:

| 例外 | 内容 | 根拠 |
|------|------|------|
| `DirectoryTreeBuilder` → ファイルシステムレイヤー | UDF レイヤーに属しながら `MetadataTree` / `Node` / `InodeAllocator` を include する | 本クラスは**メタデータツリーの構築器**であり、構築対象の型を知る必要がある。構築はマウント時に一度だけで、以降 UDF レイヤーからツリーへ触れない |

**`rurifs-dump` はファイルシステムレイヤーのマウント機構**（`FileSystem` / `SnapshotSource` / `Snapshot` / `AttrPolicy` / `XattrView`）**を一切使わない**（F-11。FUSE 本体の完成を待たずに単体で動作することが要件）。
UDF レイヤーの解析結果をそのまま出力する。`DirectoryTreeBuilder` が返す `MetadataTree` / `Node` は**値として読むだけ**であり、
表示用ツリーへ写す作業は `src/dump/tree_view.cpp` の 1 か所に閉じる。

レイヤー間の規則の詳細と、各規則が満たしている要件は
[functional-design.md](functional-design.md) の「レイヤー間の規則」に一覧がある。

### ビルドターゲット構成

光ディスクを扱う 3 つの実行バイナリが UDF のコードを共有する。`rurifs-umount` は光ディスクを扱わず、共通基盤だけを使う。共有部分を静的ライブラリとして切り出し、
**FUSE レイヤーを `rurifs` 専用ターゲットに閉じ込める**ことで、
「`rurifs-dump` は FUSE をリンクしない」(F-11) をビルド構成として強制する。

**命名規約**: 実行バイナリは利用者が入力する名前であり、ハイフン区切りとする
（`rurifs` / `rurifs-dump`）。内部の静的ライブラリは CMake ターゲット名であり、
`rurifs_` プレフィックスとアンダースコア区切りで表記を分ける
（`add_library` の対象と `add_executable` の対象を名前だけで区別できるようにするため）。
ライブラリは**インストールせず**、本プロジェクトのビルド内でのみ使用する。

**ターゲット定義**:

| ターゲット | 種別 | 含むもの | 対応ディレクトリ | リンクする外部ライブラリ |
|-----------|------|---------|----------------|--------------------|
| `rurifs` | 実行バイナリ | `main` と、実ドライブの開き方を作る `make_device_opener()` の定義 | `src/fuse/` `src/device/` | （なし。ライブラリ経由） |
| `rurifs-dump` | 実行バイナリ | 同上 | `src/dump/` `src/device/` | （なし。ライブラリ経由） |
| `rurifs-format` | 実行バイナリ | 同上 | `src/format/` `src/device/` | （なし。ライブラリ経由） |
| `rurifs-umount` | 実行バイナリ | `main` | `src/umount/` | （なし） |
| `rurifs_fuse` | 静的ライブラリ | FUSE レイヤー全体（ハンドラ、errno 変換、マウント制御、オプション解析、`MountLifecycle`、`UnmountEndpoint`） | `src/fuse/` | **libfuse3（このターゲットのみ）** |
| `rurifs_dump_cli` | 静的ライブラリ | `rurifs-dump` 専用のフロントエンド（`DumpCli` / `Reporter` / `JsonWriter` / `build_tree_view()`） | `src/dump/` | （なし） |
| `rurifs_format_cli` | 静的ライブラリ | `rurifs-format` 専用のフロントエンド（`FormatCli` / `DiscFormatter` / `FormatProgress`） | `src/format/` | （なし） |
| `rurifs_umount_cli` | 静的ライブラリ | `rurifs-umount` 専用のフロントエンド（`UmountCli` / `UmountCalls`）。`rurifs_common` だけをリンクする | `src/umount/` | （なし） |
| `rurifs_core` | 静的ライブラリ | ファイルシステム / UDF / ブロック・キャッシュ / デバイスの 4 レイヤー。`InodeAllocator` はヘッダだけで完結する | `src/fs/` `src/udf/` `src/block/` `src/device/` | （なし） |
| `rurifs_common` | 静的ライブラリ | 共通基盤（ログ・統計・`Result` / `Error`・マウントの一覧・ソケット） | `src/common/` | （なし） |
| `rurifs_virtual_disc` | 静的ライブラリ（テスト） | 仮想ディスクバックエンド（`ImageOpticalDevice` とそれだけが使う部品）と、仮想ディスクの開き方を作る `make_device_opener()` の定義。`BUILD_TESTING` が `ON` のときだけ構成する | `src/virtual_disc/` | （なし） |
| `rurifs_test_mount` / `rurifs_test_dump` / `rurifs_test_format` | 実行バイナリ（テスト） | 光ディスクを扱う、テスト用でない 3 つと同じ `main` に、`rurifs_virtual_disc` をリンクしたもの。E2E テストが起動する。`BUILD_TESTING` が `ON` のときだけ構成する | `src/fuse/` `src/dump/` `src/format/` | libfuse3（`rurifs_test_mount` が `rurifs_fuse` 経由で） |
| `rurifs_image_support` | 静的ライブラリ（テスト） | 仮想ディスクイメージ生成器。**`src/` に依存せず**、標準ライブラリのみをリンクする | `tests/support/image/` | （なし） |
| `rurifs_unit_test` | 実行バイナリ（テスト） | ユニットテスト。上記の製品ライブラリすべてと `rurifs_virtual_disc`・`rurifs_image_support` をリンクする | `tests/unit/` | **Google Test** |
| `rurifs_integration_test` | 実行バイナリ（テスト） | 統合テスト。**`rurifs_unit_test` とは別ターゲットにする**（構造カバレッジは `<build>/tests/unit/` 直下のバイナリだけから測るため、同じ場所へ出すと単体テストからは到達しない分岐が覆われたことになる） | `tests/integration/` | **Google Test** |
| `rurifs_e2e_tests` | 実行バイナリ（テスト） | E2E テストと実機テストの駆動。製品ライブラリをリンクせず、テスト用とテスト用でない実行バイナリを**プロセスとして起動**する | `tests/e2e/` | **Google Test** |

ユニットテストの実行ファイルの名前を `*_test` とし、`<build>/tests/unit` 直下へ出力するのは、
`structural-coverage` スキルの探索規則に合わせるためである。この制約があるため、
テストの `CMakeLists.txt` は `tests/` と、その下の `tests/unit/` / `tests/integration/` の
2 段になる。
統合テストのバイナリは `<build>/tests/integration/` へ出し、計測対象から外す。

`rurifs_image_support` を製品ライブラリから独立させているのは、
**テスト用の期待値を実装コードで作らない**ためである。イメージ生成器が
`src/` の descriptor パーサーを使うと、パーサーの誤りがそのまま期待値の誤りになり、
テストが誤りを検出できなくなる。

`main` と `make_device_opener()` の定義だけを実行バイナリに残すのは、フロントエンドの実装をライブラリ側に置いて
ユニットテストからリンクできるようにするためである。`DumpCli::parse()` の
オプション解析やマウントオプションの検証を、プロセス起動なしで検証できる。

E2E テストだけは製品ライブラリをリンクしない。検証対象がデーモンプロセスの挙動
（sanitizer の検出結果、終了ステータス、`fusermount3 -u` による正常終了）であり、
同一プロセス内にリンクしてしまうとその検証が成立しないためである。
Google Test に依存するのはテスト用の 2 ターゲットのみで、
`rurifs_core` / `rurifs_common` は依存しない（後述「依存関係管理」）。

4 レイヤーを `rurifs_core` 1 つにまとめ、レイヤーごとのターゲットに分割しないのは、
ターゲットを分けてもレイヤー間の依存規則を強制できないためである。静的ライブラリの
リンク順は循環を許すうえ、規則違反は主に `#include` として現れる。
レイヤー規則は include パスの規約（`rurifs/<レイヤー>/...`）に対するレビューで守り、
ビルド構成には**外部ライブラリの到達範囲**という機械的に検出できる制約だけを担わせる。
これが F-11 に対する `rurifs_fuse` の切り出しである。

```mermaid
flowchart TB
    subgraph bins["実行バイナリ"]
        A["rurifs"]
        B["rurifs-dump"]
        C["rurifs-format"]
        D["rurifs-umount"]
    end

    subgraph front["フロントエンド（互いに依存しない）"]
        Fuse["rurifs_fuse<br/>FUSE レイヤー"]
        Dump["rurifs_dump_cli<br/>DumpCli / Reporter"]
        Format["rurifs_format_cli<br/>FormatCli / DiscFormatter"]
        Umount["rurifs_umount_cli<br/>UmountCli"]
    end

    subgraph libs["共有する内部静的ライブラリ"]
        Core["rurifs_core<br/>ファイルシステム / UDF /<br/>ブロック・キャッシュ / デバイス"]
        Common["rurifs_common<br/>共通基盤"]
    end

    Ext["libfuse3"]

    A --> Fuse
    B --> Dump
    C --> Format
    D --> Umount
    Fuse --> Core
    Dump --> Core
    Format --> Core
    Fuse --> Ext
    Core --> Common
    Fuse --> Common
    Dump --> Common
    Format --> Common
    Umount --> Common
```

図は製品ターゲットのみを示す。テストターゲットは上表を参照。

**規則**:

- **`libfuse3` へのリンクは `rurifs_fuse` ターゲットのみが行う。**
  `rurifs_core` や `rurifs_dump_cli` の `target_link_libraries` に FUSE が現れたら
  規則違反であり、これはレビューではなくビルド定義の目視で検出できる。
  これが「`rurifs-dump` は FUSE レイヤーを一切リンクしない」(F-11) の担保である
- **フロントエンドは互いに依存しない。** 共有したいコードが生じた場合は
  `rurifs_core` または `rurifs_common` へ降ろす
- 出力整形 (`Reporter`) を実行バイナリではなく静的ライブラリに置くのは、
  テキスト / JSON 出力をユニットテストから直接検証できるようにするため
- **テスト用でない実行バイナリは `rurifs_virtual_disc` をリンクしない。** テスト用でない実行バイナリとテスト用の実行バイナリの違いは、
  リンクする `make_device_opener()` の定義だけにする（PRD F-06。A-25）。`main` は同じ翻訳単位を両方へ入れる

`rurifs-dump` の CLI・出力仕様は
[functional-design-dump-output.md](functional-design/functional-design-dump-output.md) が定める。

### レイヤーとディレクトリの対応

| レイヤー | ディレクトリ |
|---------|------------|
| FUSE | `src/fuse/` `include/rurifs/fuse/` |
| ファイルシステム | `src/fs/` `include/rurifs/fs/` |
| UDF | `src/udf/` `include/rurifs/udf/` |
| ブロック / キャッシュ | `src/block/` `include/rurifs/block/` |
| デバイス | `src/device/` `include/rurifs/device/` |
| 共通基盤 | `src/common/` `include/rurifs/common/` |

レイヤーに属さない `rurifs-dump` 専用コード（`DumpCli` / `Reporter`）は
`src/dump/` `include/rurifs/dump/` に置く。ここは FUSE レイヤーと同位のフロントエンドであり、
**他のレイヤーから `src/dump/` を参照してはならない**。
`rurifs-format` 専用コードは `src/format/` `include/rurifs/format/` に、`rurifs-umount` 専用コードは `src/umount/` `include/rurifs/umount/` に、同じ扱いで置く。

デバイスレイヤーのうち仮想ディスクバックエンドは、`src/virtual_disc/` `include/rurifs/virtual_disc/` に置く。
テスト用でないプログラムはリンクしない（A-25）。**`src/` のうち `src/virtual_disc/` の外から `include/rurifs/virtual_disc/` を include してはならない**。

公開ヘッダは `include/rurifs/<layer>/` に置き、実装は `src/<layer>/` に置く。
名前空間は単一の `rurifs` とし、`rurifs::<layer>` のような入れ子を作らない
（[repository-structure.md](repository-structure.md)「ディレクトリと名前空間の対応」）。
実際のファイル一覧と命名規則も同書が定める。

---

## ビルド構成

構成の切り替えは `CMakePresets.json`（schema version 2）で行い、
`cmake --preset <name>` に統一する。

| プリセット | `binaryDir` | 目的 | 主な指定 | テスト |
|-----------|------------|------|---------|-------|
| `dev` | `build/` | 日常の開発。既定 | `-O0 -g`、sanitizer なし。コンパイラは clang-20 | 構成する |
| `release` | `build-release/` | 利用者のビルド、KPI 測定・ベンチマーク | `-O2 -DNDEBUG`。警告をエラーにしない。コンパイラは最初の configure の `CXX` で決まる | 構成しない（`-DBUILD_TESTING=ON` で構成する） |

**設計上の要点**:

- 各構成は**別々の `binaryDir`** を使う。構成を切り替えても再ビルドが発生しない
- `dev` に sanitizer も計装も含めない。ビルド・テストの実行速度を保つため
- テストコードはビルド構成間で共通とし、`#ifdef` による分岐を設けない。
  同じテストが構成を変えて実行されることが検証の前提になる
- UBSan は `-fno-sanitize-recover=all` を指定する。既定の「報告して継続」では
  テストが緑のまま通過してしまう。指定は `sanitizers` スキルのスクリプトが行う
- テストを構成するかは `BUILD_TESTING` で決め、既定は `ON` とする。プリセットを使わずに
  構成するスキルのスクリプト（静的解析・構造カバレッジ・sanitizer）がテストを構成するためである。
  `release` だけが `OFF` にし、利用者のビルドに Google Test を要求しない
- `release` のテストプリセットは、テストが 0 件なら失敗する（`noTestsAction`）。`ctest` は既定で
  テスト 0 件を成功として返すため、`-DBUILD_TESTING=ON` を付け忘れるとテストを 1 件も実行しないまま合格になる
- コンパイラが Clang 20 以上でなければ configure を失敗させる（`cmake/CompilerOptions.cmake`）。
  `release` はコンパイラを固定しないため、`CXX` を指定しなければ `c++`（Ubuntu では g++）が選ばれ、この検査で止まる
- 警告をエラーにするかは `CMAKE_COMPILE_WARNING_AS_ERROR` で決め、未指定なら `ON` にする（ルートの `CMakeLists.txt`）。
  プリセットを使わずに構成するスキルのスクリプトでも警告をエラーにするためである。`release` だけが `OFF` にする。
  利用者は開発環境（Clang 20）で確かめていない新しい版の Clang を使いうるため、その版が増やした警告で利用者のビルドを止めない。
  タグを付ける前の Release テスト（`tools/release.sh`）は `-DCMAKE_COMPILE_WARNING_AS_ERROR=ON` で構成し、警告をエラーにする

**プリセットに含まれないビルドツリー**:

| ディレクトリ | 目的 | 構成する主体 |
|------------|------|------------|
| `build-tidy/` | clang-tidy をビルドに統合した静的解析 | `static-analysis` スキルのスクリプトが `-DCMAKE_CXX_CLANG_TIDY` を直接指定して構成する |
| `build-coverage/` | 構造カバレッジ計測 | `structural-coverage` スキルのスクリプトが `-DCMAKE_CXX_FLAGS` / `-DCMAKE_EXE_LINKER_FLAGS` へ計装フラグを直接指定して構成する（A-19） |
| `build-sanitize-asan/` | ASan/UBSan によるテスト実行 | `sanitizers` スキルのスクリプトが `-DCMAKE_CXX_FLAGS` / `-DCMAKE_EXE_LINKER_FLAGS` へ sanitizer フラグを直接指定して構成する（A-19 と同じ方式） |
| `build-sanitize-tsan/` | TSan によるテスト実行 (F-20) | 同上。実行前に ASLR を無効化できるかを判定する（A-20） |

`build-tidy/` にプリセットを作らないのは、構成のレシピが
`CMakePresets.json` とスキルのスクリプトの 2 箇所に分かれるためである
（A-18）。また `dev` などの既存プリセットに `CMAKE_CXX_CLANG_TIDY` を
足すこともしない。コンパイル時間が伸び、`ctest` までの所要時間に影響する。
既にビルド済みのツリーへ後から足しても、ビルド済みの翻訳単位は
再コンパイルされず解析されないまま残る。

sanitizer とカバレッジも同じ理由でプリセットを持たない。以前あった
`asan` / `tsan` プリセットを削除した経緯は A-21 にある。

---

## エラーハンドリングの一般原則

### 例外を使用しない

rurifs は**通常のエラー経路に C++ 例外を用いない**。

1. FUSE の Low Level ハンドラは libfuse (C) から呼ばれる。例外を境界外へ透過させられないため、
   どのみち全ハンドラで捕捉が必要になる
2. メディア交換を待つスレッド (F-10) から例外が漏れるとプロセスが `std::terminate` する
3. RC / BC / MC/DC 100%（PRD 信頼性）の達成において、暗黙の例外伝播経路は
   網羅の対象として扱いにくい

`std::bad_alloc` のみ例外として送出されうるものとし、捕捉せずプロセス終了を許容する。
メタデータの RAM 全展開 (F-08) が失敗した時点で継続する意味がないため。

### `Result<T>` と `Error`

- エラーは `Result<T>`（`std::expected<T, Error>` 相当）で返し、呼び出し元が明示的に分岐する
- `Error` は `ErrorCode`（列挙）に加え、SCSI 由来のセンスデータと位置 (LBA) を
  任意で保持する。**errno フィールドも `to_errno()` のような変換メンバも持たない**。
  エラーを生成する側は errno を決めない（変換の責務は次項）
- `Error::detail` は利用者向けの補足文字列であり、**英語**とする（PRD 言語ポリシー）
- `Result<T>` は**共通基盤**（`rurifs_common`）に置き、全レイヤーが同じ型を使う
- **クラスに `[[nodiscard]]` を付ける**。`WarningsAsErrors: '*'` と組み合わせることで、
  戻り値を捨てた時点でビルドエラーになる
- **取り出しは全域関数だけで行う**（`value_or_null()` / `error_if_failed()`。A-22）

型の定義と、インターフェースを `std::expected` の部分集合に留める判断、
右辺値修飾のオーバーロード、`std::variant` による保持とその制約は
[functional-design-error-handling.md](functional-design/functional-design-error-handling.md)
の「内部エラー型」が定める。

### errno への変換責務

**`ErrorCode` から errno へのマッピングは FUSE レイヤーだけが行う**。マッピングは `Error` のメンバではなく
FUSE レイヤー側の関数として実装し、`fuse_reply_err()` へ渡す直前に 1 回だけ適用する。

デバイスレイヤーが `<errno.h>` に依存するのは、この規則の対象外である逆方向の用途による。
`ScsiOpticalDevice` は `open(2)` 等が返す errno を読み取り `ErrorCode` へ写す
（`errno_to_code()`）。`PosixSystemCalls` はこの変換を行わない。`last_errno()`
（`src/device/posix_system_calls.cpp`）で OS が立てた生の errno を呼び出し元
（`ScsiOpticalDevice`）へ渡すためだけに `<errno.h>` に依存する。
共通基盤の `PosixSocketCalls` も同じく生の errno を渡し、それを使う `UnmountEndpoint` と `UmountCli` が、
表示する理由を作り、`UmountCli` は、待ってつなぎ直す理由（まだ待ち受けていない）を見分ける。
`rurifs-umount` の `PosixUmountCalls` は、パスを解決できない理由を作るために errno を直接読む。

`Error` 型にマッピングを持たせない理由は、持たせた時点でマッピングが共通基盤に住み、
FUSE を持たない `rurifs-dump` まで POSIX の errno 概念を抱え込むためである。
`rurifs-dump` は同じ `Error` を `ErrorCode` の名前とセンスデータのまま
テキスト / JSON へ出力し、errno を一度も必要としない。

エラーの語彙はメディア側のまま上位へ運び、POSIX の語彙への翻訳は境界で 1 回だけ行う。
マッピング表は [functional-design-error-handling.md](functional-design/functional-design-error-handling.md)
の「エラーの分類と errno へのマッピング」にある。

---

## データ永続化戦略

### ストレージ方式

| データ種別 | ストレージ | フォーマット | 理由 |
|-----------|----------|-------------|------|
| ファイル本体・メタデータ | 光ディスク | UDF 2.50 / 2.60 | **選択の余地がない前提**。他の UDF 実装が記録したディスクを読み、rurifs が記録したディスクを他の UDF 実装が読めるようにするため（F-02 / F-33）。rurifs が記録する位置と手順は [functional-design-disc-layout.md](functional-design/functional-design-disc-layout.md) |
| メタデータのスナップショット | プロセスメモリ | 不変ツリー | マウント時に一括構築し、以降ディスクへ問い合わせない (F-08) |
| ユーザーデータキャッシュ | プロセスメモリ | ECC ブロック単位 LRU | 既定上限 256 MiB（`cache_size` で変更可） |
| ツリー構築中のメタデータ | プロセスメモリ | チャンク単位 LRU（先読みあり） | 上限は `cache_size` と同じ。ツリー構築の後に解放する (F-19) |
| ホスト側ジャーナル | ホストのファイルシステム（`journal_dir`） | 操作単位のレコードの列（[functional-design-journal-format.md](functional-design/functional-design-journal-format.md)） | 記録していない変更を異常終了から取り戻す (F-30)。置き場所と規則は [functional-design-journal.md](functional-design/functional-design-journal.md) |

### バックアップ戦略

**本プロダクトはバックアップ機構を持たない**。理由:

- rurifs がディスクのほかに持つ永続データは、ホスト側ジャーナル (F-30) だけである。ジャーナルは記録していない変更を一時的に持つもので、正常にアンマウントすれば消える。それ自体を守る仕組みは持たない

ジャーナルはユーザーデータを**平文で**ホストへ書き出すため、
ファイルは `0600`、ディレクトリは `0700` で作成し、アンマウント正常完了時に削除する。

---

## パフォーマンス要件

### スループット・レイテンシ

| 項目 | 目標 | 測定方法 |
|------|------|---------|
| シーケンシャル読み込み | 同じ位置をブロックデバイスから直接読んだ速度の **80% 以上** | `fio` bs=1MiB, iodepth=1 の順次読み込みで、rurifs 経由と直接読みを比較 |
| マウント完了時間（10,000 ファイル） | **30 秒以内** | `time` によるマウントコマンドの計測。F-17 のレディ待ちを除く |
| マウント完了時間（100,000 ファイル） | **120 秒以内** | 同上。仮想ディスクイメージで計測 |
| `readdir(2)` / `getattr(2)` | **1ms 以内**（平均） | 他スレッドがディスク I/O 待ちの状態で計測する (F-20) |
| **メタデータ読み込みの** SCSI READ 発行回数 (F-08 / F-19) | `commands_issued ≤ ceil(metadata_extent_bytes ÷ transfer_bytes) × 2`。分子はリトライと ECC ブロック単位の読み直しによる発行を**含む** | `rurifs-dump --section=tree --format=json` の統計出力から 3 つの値を取得する（ほかの区間では分母が 0 になる）。dump はメタデータ解析しか行わずユーザーデータを読まないため、`commands_issued` がそのまま分子になる |

`readdir` / `getattr` の目標は「ディスクアクセスを伴わない」ことに依存する。
これはメタデータの RAM 全展開 (F-08) と、読み出しロックの粒度 (F-20) によって成立する。

READ 発行回数だけが時間ではなく**回数**の目標である。マウント完了時間を支配するのは
転送量ではなくシーク回数であり、実測時間がドライブとメディアの個体差でぶれるのに対し、
発行回数は実装の質だけで決まる。仮想ディスクイメージ上でも測れるため、
実機を用意できない段階（M2）から劣化を検出できる。マウント完了時間 KPI の
代理指標として位置づける。計画アルゴリズムは
[functional-design-algorithms.md](functional-design/functional-design-algorithms.md)
の「メタデータのチャンク計画」にある。
**I/O 待ちスレッドが存在する状態で測定しなければ、この要件を検証したことにならない。**

### リソース使用量

| リソース | 上限 | 測定方法 |
|---------|------|---------|
| メタデータ常駐メモリ | ファイル 1 件あたり **2 KiB 以内** | 100,000 ファイルの仮想ディスクをマウントし、RSS の増分を実ファイル数で割る |
| ユーザーデータキャッシュ | 既定 **256 MiB**（`cache_size` で変更可） | 設計上の上限。実測で超過しないことを確認する |
| ツリー構築中のメタデータ | `cache_size` と同じ | 設計上の上限。ツリー構築の後に解放する |

**メタデータ常駐メモリの上限は、Extended Attribute が File Entry に収まっている場合の値である。**
Extended Attribute はマウント時に生バイト列のまま読み終えて常駐させる (F-15)。
`getxattr` / `listxattr` でディスクリードを発生させないためであり、
P1 で記録を対応したあとも、書き戻しと同時に常駐している値を更新する。
Extended Attribute ICB に退避された大きな Extended Attribute を持つ媒体では、
1 件あたりの常駐量がこの上限を超えうる。上限を守るために Extended Attribute を
常駐対象から外すことはしない。外せば `getxattr` のたびにディスクを読むことになり、
`readdir` / `getattr` の目標が依存している前提（ディスクアクセスを伴わない）が崩れる。

### 評価対象外

- **ランダムアクセス性能**: 光ディスクの物理特性上、意味のある目標を設定できない
- **仮想ディスクイメージ上での物理特性**: スループットとマウント時間の KPI は
  実ドライブでのみ測定する。イメージでは再現できない

### プロファイリング手法

```bash
# サンプリング
perf record -g ./build-release/src/rurifs ... && perf report

# スループット
fio --name=seq --rw=read --bs=1M --iodepth=1 --size=4G --verify=crc32c \
    --filename=/mnt/bd/large.bin

# SCSI コマンド発行回数（統計は JSON へ出力される）
rurifs-dump --format=json /dev/sr0 | jq '.statistics'
```

---

## セキュリティアーキテクチャ

### 権限モデル

- **setuid バイナリを必要としない**
- 非 root 実行を前提とし、デバイスへの権限は**デバイスノードのグループ所属**で得る (F-14)

### 信頼境界

**ディスク由来のデータはすべて非信頼入力として扱う。**
これが本プロダクトで最も広い攻撃面である。

| 対象 | 対策 |
|------|------|
| 長さ・オフセット・カウント値 | 使用前に境界チェックを行い、バッファオーバーラン・整数オーバーフローを構造的に防ぐ。`ByteReader` が `Result` を返し、全ての読み出しが検査を経る |
| ICB 参照 | 循環検出を行う。無限再帰を防ぐ |
| AED 連鎖 | 連鎖長の上限と循環検出を設ける |
| ディレクトリ階層 | 深さの上限を設ける |
| 未知・破損した descriptor | エラーにせず記録して継続する。クラッシュさせない (F-07 / F-11) |

### アクセス制御

- **ディスク由来の setuid / setgid / sticky ビットは常に落とす** (F-21)。
  外部から持ち込まれたメディアが特権昇格の踏み台にならない
- **`access` ハンドラを実装せず `-o default_permissions` を常時有効にする** (F-01 / F-21)。
  アクセス判定をカーネルに一本化し、判定ロジックの二重実装による齟齬を防ぐ
- `-o allow_other` 使用時の権限モデルを README に明記する

### 明示的な非目標と、利用者へ開示すべき限界

セキュリティ上「できないこと」は、実装で隠さず文書で開示する。

| 事項 | 内容 | 開示先 |
|------|------|--------|
| Copy Protection | AACS / BD+ / CSS 等は**扱わない**。ディスクに記録されたバイト列をそのまま返し、復号は上位のアプリケーションが行う | README |
| `O_EXCL` の限界 | マウント中のデバイス占有は他プロセスの `mount(2)` を防ぐが、デバイスノードへの権限を持つプロセスの `ioctl(SG_IO)` は防げない (F-10)。**特権は不要で、ドライブのグループに属していれば足りる**（実測 HW-4）。同一ドライブを指す sg 文字デバイスからも発行できるため、ブロックデバイスノードの権限を絞るだけでは塞がらない | README |
| BD-R の消去不能性 (P1) | `unlink(2)` も上書きも新しい位置への書き直しであり、**旧データは物理的にディスク上に残る**。機密を含む BD-R は**物理破壊以外に安全な廃棄手段がない** | README |
| ホスト側ジャーナル | ユーザーデータを**平文で**ホストのストレージへ書き出す (F-30) | `--help` と README |
| ジャーナルを当てる先の判定 | ディスクに記録した識別鍵で判定するため、ビット単位で複製したディスクを見分けられない。照合はディスク全体の内容を比べないため、使用中の領域をその場で書き換えるなどの書き換えを検出できない (F-30) | `--help` と README |

---

## スケーラビリティ設計

| 項目 | 上限 | 設計上の担保 |
|------|------|------------|
| メディア容量 | 25 / 50 / 100 / 128 GB（BDXL 含む） | Logical Block Address を **64 bit 幅**で保持する。LBA 自体は 128 GB でも約 6,250 万で 32 bit に収まるが、`lba × 2048` のバイト換算で桁あふれさせないため |
| ファイル数 | 100,000 件 | メタデータ 1 件あたり 2 KiB 以内。ツリーは不変スナップショットとして一度だけ構築する |
| 単一ファイルサイズ | メディア容量上限まで | 4 GB 超のファイルを扱う。オフセット・長さは 64 bit |
| xattr | 名前 255 バイト、値 64 KiB、1 ファイルの 2 つの Extended Attributes Space の合計 256 KiB（属性ごとの見出しとブロック境界への揃えを含む）、1 つの空間の属性 1024 個 | 上限超過は `E2BIG` |
| 同時アクセス | 16 プロセス以上の並行読み込み | 読み出しロックの粒度設計 (F-20)。`./scripts/sanitize.sh tsan` で警告 0 件をもって検証 |

### 機能拡張性

- **I/O バックエンドの差し替え** (F-06): `OpticalDevice` を抽象インターフェースとし、
  実ドライブ (`ScsiOpticalDevice`) と仮想ディスクイメージ (`ImageOpticalDevice`) を
  同一の型で扱う。エラー注入は仮想バックエンドの機能として提供する。
  対象を開くのは `DeviceOpener` であり、テスト用でないプログラムは実ドライブを開く `ScsiDeviceOpener` だけを持つ（A-25）
- **P1 書き込み対応に向けた構造的制約** (F-20): FUSE の `read` ハンドラは
  物理層を直接呼ばない。論理層の先頭に dirty 層を挿入できる形を保つ
- **設定のカスタマイズ**: 設定ファイルを持たない。全ての調整はマウントオプション
  (`-o`) と CLI オプションで行う。設定の探索順序という複雑さを持ち込まない

---

## テスト戦略

テストは 4 階層とし、**実ドライブを必要とする検証を最後段の 1 階層に集約する**。
ドライブや検証用のメディアが手に入らない間も、実機での検証のほかは開発を止めないためである。

| 階層 | 実行環境 | 対象 |
|------|---------|------|
| ユニットテスト | 実ドライブ不要 | 個別クラスのロジック、全ての `Result` エラー分岐 |
| 統合テスト | 仮想ディスクイメージ | 複数コンポーネントの結合、エラー注入 |
| E2E テスト | 仮想ディスクイメージ + テスト用の実行バイナリ | `ls` / `cat` / `cp` / `rsync` / `sha256sum` 等の外部コマンド |
| 実機テスト | 実ドライブ + 検証用ディスクセット | KPI 測定、NFS / Samba 再エクスポート、自動マウント抑止 |

ユニットテスト・統合テスト・E2E テストの対象と個々のテストケースは [test-specification.md](test-specification.md) に定義する。

### テスト資産としての仮想ディスクイメージ生成器

**イメージ生成器そのものをテスト資産として実装する。** 生成できる必要があるのは:

UDF 2.50 / 2.60、Metadata Partition あり / なし、BD-R（未記録領域あり）/ BD-RE /
BD-ROM（UDF Bridge）、ブランク、BDXL QL 相当（疎ファイル、4 GiB を超えるバイトオフセット）。

これがないと M1〜M3 が実ドライブに依存し、ドライブやメディアが手に入らない間は開発が止まる。

### sanitizer の適用

ASan/UBSan 構成 (`build-sanitize-asan/`) と TSan 構成 (`build-sanitize-tsan/`) では、
**ユニット・統合・E2E の全階層を** sanitizer 下で実行する。
どちらの構成も `sanitizers` スキルのスクリプトが作る（A-21）。

E2E テストは検証対象が gtest プロセスではなく **rurifs デーモンプロセス**であるため、
以下を満たさないと検出結果が失われる。

- デーモンを **foreground (`-f`) で起動する**。デーモン化すると sanitizer の出力を取り逃す
- アンマウントは `fusermount3 -u` か SIGTERM による**正常終了**で行う。
  LeakSanitizer は正常終了時に実行されるため、`SIGKILL` ではリーク検査自体が行われない
- `*SAN_OPTIONS` の `log_path` でデーモンの検出結果をファイルへ出力し、
  **テスト側でその内容と終了ステータスを検査する**。
  検査しなければ、sanitizer が検出しても E2E は緑のまま通過する
- TSan 構成の E2E では **`-s` を指定しない**。
  シングルスレッドではデータ競合が発生し得ず、検証が無意味になる

**`log_path` の受け渡し方法**: `ASAN_OPTIONS`/`UBSAN_OPTIONS`/`TSAN_OPTIONS`は
CMakeの`gtest_discover_tests()`の`ENVIRONMENT`テストプロパティでは渡さない。
複数の環境変数（`;`区切りの1つの文字列）を渡すと、内部の
`cmake_parse_arguments`・`set(properties ${_TEST_PROPERTIES})`という非quote展開を
2段階経由するため`;`が値の区切りとして再解釈され、`ENVIRONMENT`には先頭の1件
（`LSAN_OPTIONS`）しか渡らない（実測で確認済み。`\;`エスケープや
`$<SEMICOLON>`ジェネレータ式も、間に挟まる`add_custom_command`のCOMMAND引数
評価で早期に実体化してしまい効かない）。代わりに`RURIFS_SANITIZER_LOG_PREFIX`
を1つのコンパイル定義として`rurifs_e2e_tests`へ渡し、`MountedImage`
(`tests/support/e2e/mounted_fixture.cpp`)がfork後・exec前に構築する。
この構築は`setenv()`+`execv()`ではなく、`environ`をコピーして明示的に
組み立てた`envp`を`execve()`へ渡す方式で行う。TSan計装ビルドの
`rurifs_e2e_tests`から`setenv()`+`execv()`で子プロセスを起動すると、
execve自体には正しい環境が渡る（straceで実測確認済み）にもかかわらず、
子プロセス側のTSanが`log_path`を認識せず標準エラー出力へレポートしてしまう
現象を実測で確認したためである（原因はTSan計装下での`setenv()`の
インターセプタとの相互作用と見られるが特定には至っていない）。

---

## 静的解析・コード品質

### clang-tidy

#### 実行方法

**clang-tidy はビルドに統合して実行する。** `CMAKE_CXX_CLANG_TIDY` を指定した
専用のビルドツリー (`build-tidy/`) を構成し、各翻訳単位のコンパイルと同時に
clang-tidy を起動する。診断が出た翻訳単位はコンパイルが失敗する。

起動する場所は `.claude/skills/static-analysis/scripts/run_clang_tidy.sh` の
1 箇所に集約する。`scripts/lint.sh`・pre-push フック・`/add-feature` の品質ゲートは
すべてこのスクリプトを呼ぶ。

この方式を採る理由:

| 理由 | 内容 |
|------|------|
| 解析対象が一意に決まる | 対象を決めるのは CMake のビルドグラフであり、リポジトリのどこにも解析対象を列挙する記述が残らない。ソースファイルを列挙する方式では、**どの `.cpp` からもインクルードされないヘッダが一度も解析されない**うえ、列挙を書いた場所ごとに範囲が食い違う |
| 解析時間が変更量に比例する | ninja が依存関係を追い、影響を受ける翻訳単位だけを再解析する。実測で、変更なしの再実行 0.057 秒、`.cpp` 1 個の変更 1.4〜9.9 秒、全件 2 分 18 秒（56 翻訳単位） |
| テンプレート由来のプロジェクトでも動く | `CMAKE_CXX_CLANG_TIDY` は CMake の組み込み変数であり、プロジェクト側の CMake コードによる対応を必要としない |

ヘッダに出た指摘に適用される `.clang-tidy` は、**そのヘッダの位置ではなく
コンパイル中の翻訳単位 (`.cpp`) の位置**で決まる。同じヘッダでも
`src/` の `.cpp` から読まれたときと `tests/` の `.cpp` から読まれたときで
有効なチェックが変わる。

#### 設定

`.clang-tidy` は `WarningsAsErrors: '*'` を指定し、警告を残さない。

```yaml
Checks: >
  clang-analyzer-*, bugprone-*, cppcoreguidelines-*,
  modernize-*, readability-*, performance-*,
  -modernize-use-trailing-return-type,
  -cppcoreguidelines-avoid-magic-numbers,
  -readability-magic-numbers,
  -bugprone-easily-swappable-parameters,
  -performance-enum-size,
  -cppcoreguidelines-special-member-functions,
  -cppcoreguidelines-avoid-const-or-ref-data-members
WarningsAsErrors: '*'
HeaderFilterRegex: ".*/(src|include|tests)/.*"
```

上記に加え、`readability-function-cognitive-complexity` の閾値と
`readability-identifier-naming` の各規約を `CheckOptions` で指定する
（後述「認知的複雑度」および [development-guidelines.md](development-guidelines.md)）。

無効化の理由は次のとおり。**無効化した各チェックの理由は `.clang-tidy` 自身の
コメントにも書く**。設定を読む人が本書を開かずに理由へ辿り着けるようにするためである。

| 無効化 | 理由 |
|--------|------|
| `modernize-use-trailing-return-type` | 前置戻り値型で統一する（[development-guidelines.md](development-guidelines.md)） |
| `cppcoreguidelines-avoid-magic-numbers` / `readability-magic-numbers` | UDF の Tag Identifier や ECMA-167 の構造体オフセットなど、**規格が定めた数値をそのまま書くほうが規格書と照合しやすい**。値の意味は機能設計書の「フィールド一覧」「設計上の要点」に書き、コードコメントには書かない（[development-guidelines.md](development-guidelines.md)「コメント」）。名前付き定数にできるものは名前を付ける |
| `bugprone-easily-swappable-parameters` | LBA と長さのように同型の引数が並ぶのは規格側の都合であり、避けられない |
| `performance-enum-size` | ディスク上の幅に合わせた基底型を明示しており、縮める余地がない |
| `cppcoreguidelines-special-member-functions` | **デストラクタだけを宣言する多相基底が多く、5 個そろえる意味がない。**コピーを `delete` すればムーブは暗黙にも宣言されず、右辺値は delete 済みのコピーに束縛されるため複製は防げる。再有効化すると全クラスに rule of five の宣言を要求することになるため、ムーブ操作が実際に必要になった時点で改めて判断する |
| `cppcoreguidelines-avoid-const-or-ref-data-members` | 所有しない依存はコンストラクタで `T&` を受けて参照メンバに持つ、と [development-guidelines.md](development-guidelines.md) 「所有権とメモリ管理」が定めている。従うと文書と実装が食い違う |

### ディレクトリ単位の無効化

A-9 が `// NOLINT` を禁じているため、**ディレクトリ単位の `.clang-tidy` が
本プロジェクトで唯一の緩和手段**である。どこで何を外しているかを 1 か所で読めるよう、
全体を本節に一覧する。各ファイルは `InheritParentConfig: true` を指定し、
**ルートの設定は触らない**（`src/udf/` や `src/dump/` では検査が生きたままになる）。

#### `src/device/.clang-tidy`

| 無効化 | 理由 |
|--------|------|
| `cppcoreguidelines-pro-type-vararg` | POSIX の `::open` / `::ioctl` が可変長引数として宣言されており、光学ドライブを開く手段が他にない。**呼んでよいのは `posix_system_calls.cpp` だけ**であり、これは機械で強制できないためレビュー観点として残す |

#### `src/common/.clang-tidy`

| 無効化 | 理由 |
|--------|------|
| `cppcoreguidelines-pro-type-vararg` | `syslog(3)` が可変長引数として宣言されており、可変長引数を使わずに syslog へ書く API が無い。**呼んでよいのは `SyslogSink` の書き手だけ**であり、これは機械で強制できないためレビュー観点として残す |

#### `src/fs/.clang-tidy`

| 無効化 | 理由 |
|--------|------|
| `readability-convert-member-functions-to-static` | `FileSystem` は要求 1 件の入口を 1 つのクラスに集めた面である。`readdir()` / `readlink()` はインスタンスの状態を読まないため、このチェックは静的メンバ関数への変更を求める。ただし [functional-design-fs.md](functional-design/functional-design-fs.md)「FileSystem（論理層）」はこの 2 つを `const` メンバ関数として公開し、F-21 は `readdirplus` を含む属性の経路がすべて `AttrPolicy::apply()` を通ることを定める。静的にすると呼び出し側が `FileSystem::readdir(...)` と `fs.getattr(...)` の 2 つの書き方を持つことになり、上記の経路を実装した時点で元へ戻すことになる |

#### `src/fuse/.clang-tidy`

| 無効化 | 理由 |
|--------|------|
| `cppcoreguidelines-macro-usage` | `FUSE_USE_VERSION` は libfuse の API バージョンを選ぶマクロであり、`<fuse_lowlevel.h>` を include する前に定義しなければならない（libfuse 自身の規約。`fuse_common.h` が `#if FUSE_USE_VERSION < ...` で参照する）。`constexpr` 定数では置き換えられない |

#### `tests/.clang-tidy`

製品コード (`src/` `include/`) はルートの設定をそのまま満たす。ここで外すのは
**「テストコードであることが理由で満たせない」もの**だけに限る。

| 無効化 | 理由 |
|--------|------|
| `readability-function-cognitive-complexity` | 表駆動のテストは分岐ではなくデータの列挙であり、複雑度の指標が意味を持たない。Google Test の `ASSERT_*` / `EXPECT_*` が `switch` と `if` へ展開されることも加算に効く |
| `readability-identifier-naming` / `readability-identifier-length` | Google Test のマクロが生成する識別子（`VolumeProbeTest_ParsesAvdp_Test` 等）を誤検出する |
| `cppcoreguidelines-avoid-non-const-global-variables` | `TEST` マクロが静的な登録オブジェクトを定義する |
| `cppcoreguidelines-owning-memory` / `cppcoreguidelines-avoid-goto` | Google Test の内部マクロ展開に対する誤検出 |
| `bugprone-unchecked-optional-access` | `ASSERT_TRUE(x.has_value())` の直後の `*x` を検査済みと解釈できない。マクロが検査と参照の間に `switch` を挟み、解析器が経路を追えなくなる。製品コードが `std::optional` を避ける (A-14) のと同じ制約だが、テストでは「値があること」を確かめてから中身を見るのが正しい書き方である |
| `clang-analyzer-optin.core.EnumCastOutOfRange` | `to_string()` の既定分岐は、列挙の範囲外の値を渡さなければ到達できない。RC / BC 100% (A-8) が必達である以上この cast は必須であり、禁じると到達不能な分岐が残る |
| `modernize-use-designated-initializers` | 表駆動テストの入力を `{EIO, ErrorCode::kDeviceIo}` のように並べたとき、位置指定のほうが表として読める。**製品コードでは指定初期化子を使う** |
| `readability-use-anyofallof` | `std::ranges::all_of` へ畳むと、失敗した要素を名指しできなくなる。テストは失敗時にどの観点が壊れたか一意に分かることを優先する（[development-guidelines.md](development-guidelines.md)「1 テスト 1 検証観点」） |
| `cppcoreguidelines-pro-bounds-pointer-arithmetic` / `cppcoreguidelines-pro-bounds-constant-array-index` | C の構造体 (`sg_io_hdr`) を持つカーネル API をフェイクで模す以上、生ポインタと添字を避けられない。境界は模す対象の API が決めている |
| `readability-redundant-member-init` | イメージ生成器のパラメータ構造体は、既定値の要らない欄にも `{}` を書く。省くとその欄が既定メンバ初期化子を持たなくなり、より後ろの欄を指定初期化子で書くすべての呼び出し元が `-Wmissing-designated-field-initializers` を受ける |
| `cppcoreguidelines-non-private-member-variables-in-classes` | Google Test のフィクスチャは `protected` メンバでテスト本体へ値を渡す。枠組みが定める作法である |
| `performance-unnecessary-copy-initialization` | コピーそのものを検証対象にするテストがある（`Snapshot` のコピーが同じ版を指すこと。TU-44-05）。このチェックは「変更しないローカルへのコピー」を参照へ置き換えるよう求めるが、置き換えるとコピーが起きなくなり、テストが検証対象を失う |
| `cppcoreguidelines-macro-usage` | `fuse_adapter_test.cpp` が `fuse_adapter.hpp` を include する。同ヘッダは `FUSE_USE_VERSION` を `<fuse_lowlevel.h>` の include 前に定義する必要があり（libfuse 自身の規約）、`constexpr` 定数では置き換えられない（`src/fuse/.clang-tidy` と同じ理由。適用される `.clang-tidy` はコンパイル中の翻訳単位の位置で決まるため、ここにも登録する） |

#### `tests/e2e/.clang-tidy` / `tests/support/e2e/.clang-tidy`

| 無効化 | 理由 |
|--------|------|
| `cppcoreguidelines-pro-type-vararg` | `rurifs` をサブプロセスとして起動・検証するE2Eテスト（`MountedImage`/`run_rurifs()`）が POSIX の `::open` / `::execv` / `::execlp` を直接呼ぶ。いずれも可変長引数として宣言されている（`src/device/.clang-tidy` と同じ理由） |

### clang-format

```yaml
BasedOnStyle: Google
IndentWidth: 2
ColumnLimit: 100
```

ソースファイルの文字エンコーディングは **UTF-8 (BOM なし)** に統一する。
日本語コメントの桁数の数え方は clang-format の既定（UTF-8 のコードポイント単位）に従う。

### pre-commit

clang-format と clang-tidy をフックで強制する。実行漏れを人間の注意力に頼らない。
所要時間が 2 桁違うため、実行するステージを分ける。

| フック | ステージ | 対象 | 所要時間 |
|--------|---------|------|---------|
| clang-format | `pre-commit`, `pre-push` | pre-commit が渡した C++ ファイル | 1 秒未満 |
| clang-tidy | `pre-push` | CMake のビルドグラフ全体（`pass_filenames: false`） | 変更量に比例 |

**設計上の要点**:

- clang-tidy を `pre-push` に置く。commit のたびに数分待たされると
  `--no-verify` が常用され、フックが機能しなくなる
- clang-tidy フックは変更ファイルを受け取らず、`static-analysis` スキルの
  スクリプトを呼ぶ。変更した `.cpp` を個別に渡す方式では、
  **ヘッダだけを変更した push でフックが 1 件も実行されない**
- そのため `pass_filenames: false` と併せて `always_run: true` を指定する。
  `pass_filenames: false` だけでは、対象ファイルが 1 つもないときに
  フックが `Skipped` になる
- clang-format は `stages: [pre-commit, pre-push]` を明示する。
  `stages` を書かないフックは全ステージが既定であり、`pre-push` を導入した
  時点で push 時にも走る。暗黙にそうなるより明示する。
  `--no-verify` で通した commit の整形漏れを push 時に捕まえる意味もある
- `default_install_hook_types: [pre-commit, pre-push]` を指定し、
  `pre-commit install` だけで両ステージのフックが入るようにする

### 構造カバレッジ

`structural-coverage` スキルが `src/` 配下について **5 つのゲート**を検査する。
中核は RC / BC / MC/DC の 3 クライテリアであり、これに functions ゲートと
計装漏れ検知ゲートが加わる（後者 2 つは後述）。

| クライテリア | 内容 | 例外登録（`.structural-coverage-config.yaml`） |
|------------|------|------------------------------------------|
| RC（リージョン網羅） | llvm-cov の Region Coverage（SC の代用指標） | **不可** |
| BC（分岐網羅） | 各判定文が True / False 両方を取ったか | **不可** |
| MC/DC | 複合判定文の独立性ペア網羅 | **不可**。独立性ペアを作れない複合判定文は、例外登録ではなく**判定文の書き換え**で解消する（下記） |

**PRD とゲートの関係**: PRD 信頼性が「Region Coverage 100% かつ Branch Coverage 100%
かつ MC/DC 100%」と定めた 3 クライテリアをそのままゲートに含め、本書はこれに
**例外登録の可否**と、残る 2 つのゲートを加える。

例外登録を認めないのは、到達しないコードが存在するなら、それは仕様として不要な
コードだからである。例外を認めると「書いたが検証していないコード」が恒久的に残る。
したがって `.structural-coverage-config.yaml` の `exceptions` には何も登録しない。同ファイルに書くのは、
計測の対象から外すファイル（単体テストのバイナリに入らない、`main()` を持つファイル）だけである。
将来 100% を維持できない事態が生じた場合は、
例外を登録するのではなく**本書と PRD を改訂して水準そのものを見直す**。判断の記録が
設定ファイルの片隅ではなく設計文書に残るようにするためである。

**MC/DC を必達にできる根拠**: 独立性ペアを作れない複合判定文は、`&&` / `||` で結んだ条件の
一部が他方から導出できる場合に生じる。これは判定文の書き方の問題であり、
導出できる条件を落とせば必ず解消する。落とした条件が表す不変条件を実行時に検査して
担保することはしない (A-22)。書き方の例は
[development-guidelines.md](development-guidelines.md)「判定文の書き方」にある。

落とすのは**他方から導出できる条件**であって、複合判定文そのものではない。
独立に真偽を取れる条件どうしを `&&` / `||` で結ぶことは、むしろ推奨される。
かつては `src/` `include/` から `&&` / `||` の綴りを排除していたが（A-13。廃止）、
それでは複合判定文が 1 つも現れず、**MC/DC が BC と同じものを測る**状態になる
（M1 の実測は `Composite 0/0`）。MC/DC を必達にする意味があるのは、
測る対象となる複合判定文が実際に書かれているときだけである。

判定文の数が増えることの扱いは、後述「認知的複雑度」が定める。
Clang が計装できない形（否定された複合式のネスト、条件数の超過）はゲート 5a が名指しするため、
人が覚えて避ける必要はない。

3 クライテリアに例外を認めないため、**到達できないコードは書かない**ことが設計上の前提になる。
これを可能にしているのが仮想ディスクバックエンドの**エラー注入** (F-06) である。
デバイス I/O の失敗・センスデータ・破損 descriptor はすべてテストから注入できるため、
「実機でしか起きない分岐」を理由にした未検証コードは原理的に発生しない。
**エラー注入で到達できない分岐は、そもそも実装しない。**

**残る 2 つのゲート**は、**全関数が 1 回以上実行されたか**（functions）と、
**計装漏れの検知**である。

計装漏れ検知が必要なのは、llvm-cov が「計装されたもの」しか報告しないためである。
Clang が計装を諦めた論理式は、カバレッジの分母からも消える。
つまり**計装が漏れるほど数字は良くなる**。100% という表示が、
検証したことの証明ではなく検証を免れたことの結果になりうる。

検知は 2 段構えで行う:

- **5a**: 計測対象の翻訳単位を再コンパイルし、Clang が
  `unsupported MC/DC boolean expression` を出さないことを確かめる。
  この警告は CodeGen が通常の診断制御を経ずに出すため、`-Werror` でエラーに昇格せず
  `-w` でも消えない。ビルドの成否では捕まえられず、テキストとして読むしかない
- **5b**: 計測対象ソースに現れる `&&` / `||` の個数（`clang-query` による AST 問い合わせ）と、
  llvm-cov が報告した MC/DC の条件数・判定数の突き合わせ

**5b が AST を問い合わせるのは、`&&` が論理積か右辺値参照かを字句では決められない
ためである。** 構文解析を経て初めて定まるため、字面で数えると `T&&` を論理積として
誤カウントする（字面で数えていた時期の制約とその廃止は A-13）。

**計装ビルドは `CMAKE_BUILD_TYPE=Debug` を固定する。** 最適化が行の対応を崩し、
計測結果とソースの突き合わせができなくなるためである（A-19）。
`assert` を有効に保つためだった時期の理由は A-15 とともに廃止した。

---

### 認知的複雑度 (Cognitive Complexity)

判定文を単純に保つ方針を、レビューの判断ではなくビルドで固定する。

| 項目 | 内容 |
|------|------|
| 計測 | clang-tidy `readability-function-cognitive-complexity` |
| 閾値 | **関数あたり 15** |
| 対象 | `src/` `include/` |
| 違反時 | `WarningsAsErrors: '*'` によりビルド失敗 |
| 例外 | **`// NOLINT` による抑制を認めない。** 解消手段は関数の抽出に限る |

`.clang-tidy` に閾値を明示する。`readability-*` を有効にしているため本チェックは
すでに働いているが、既定の閾値は 25 である。基準を暗黙の既定値に委ねない。

```yaml
CheckOptions:
  readability-function-cognitive-complexity.Threshold: '15'
  readability-function-cognitive-complexity.DescribeBasicIncrements: 'true'
```

> `CheckOptions` はマップ形式で書く。既存の `readability-identifier-length.*` が
> この形式であり、同一ファイル内でリスト形式 (`- key: … value: …`) と混在させられない。

**閾値を 15 とする理由**: 認知的複雑度は入れ子に対して重く加算し、
平坦に並ぶガード節には 1 ずつしか加算しない。本プロジェクトは通常のエラー経路で
例外を使わず `Result<T>` を早期 return する (A-2) ため、descriptor の検証のように
条件が並ぶ関数でも入れ子が生じにくい。15 は「平坦な検証を 15 個まで許す」水準であり、
これを超えるということは、検証の塊を関数として切り出す段階に達したことを意味する。

**MC/DC 100% との関係**: 認知的複雑度は `if` の数だけでなく `&&` / `||` の連なりにも
加算するため、条件を分けて書いても 1 つの判定文に繋いでも上限には近づく。
上限に触れた場合、**検査そのものを削って複雑度を下げてはならない**。
解決は常に関数の抽出である。両者は「判定を単純にし、関数を小さく保つ」という同じ方向を
向いており、衝突は検証の塊が抽出を要求している合図として扱う。

**テストコードは対象外**とする（理由は前述「`tests/.clang-tidy`」の表）。
テストの複雑さは、パラメタライズドテストの活用と「1 テスト 1 検証」の原則で抑える。

---

## 技術的制約

### 環境要件

| 項目 | 要件 |
|------|------|
| OS | Ubuntu 24.04 LTS |
| アーキテクチャ | x86_64 |
| カーネル | FUSE3 (`/dev/fuse`) が利用可能であること |
| コンパイラ | Clang 20 以上（g++ はサポート対象外） |
| CMake | 3.24 以上、ジェネレータは Ninja |
| 実行時パッケージ | `fuse3` |
| ハードウェア | `ioctl(SG_IO)` を発行できる Blu-ray ドライブ |
| 開発環境 | devcontainer（Ubuntu 24.04 / clang-20）。実機検証時のみホストのデバイスノードを渡す |

### ビルド・配布の制約

- フルビルド時間: **5 分以内**（devcontainer 上、クリーンな `build/` から）
- 配布形式: **ソースビルドのみ**。パッケージ配布 (.deb 等) は Post-MVP
- インストール: `rurifs`・`rurifs-format`・`rurifs-umount` を `cmake --install` で導入する。導入先は `GNUInstallDirs` の
  `bin` を `--prefix` に連ねた場所である。`rurifs-dump` は開発者・解析者向けの出力を持つため導入しない
- アンインストール: `uninstall` ターゲットが、install の記録（ビルドディレクトリの `install_manifest.txt`）にある
  ファイルを消す。各パスに環境変数 `DESTDIR` を前置し、消せなければ失敗する。ディレクトリは他のソフトウェアと
  共有するため消さない。記録はビルドディレクトリにしか無いため、install したビルドディレクトリで実行する。
  記録には install の前からあったファイルかどうかが残らないため、上書きしたファイルも消す
- ライセンス: **MIT License**

### エンディアン

UDF はリトルエンディアンで記録される。ホストのエンディアンに依存しないよう、
**すべての多バイト整数はバイト単位で組み立てる**。
`reinterpret_cast` + `memcpy` によるホストエンディアン依存の読み出しを行わない (F-07)。
x86_64 のみをサポートするが、この規則は**テストで検証できる不変条件**として維持する。

---

## 依存関係管理

| ライブラリ | 用途 | 取得方法 | バージョン管理方針 |
|-----------|------|---------|------------------|
| libfuse3 | FUSE Low Level API | apt (`libfuse3-dev`) | Ubuntu 24.04 のディストリビューション提供版に従う |
| Google Test | テスト | apt (`libgtest-dev`) | 同上 |

**方針**:

- **`find_package` を用い、FetchContent は使わない**。依存が 2 件しかなく、
  いずれも Ubuntu 24.04 が提供している。ネットワークアクセスを伴うビルドは、
  devcontainer の再構築時とオフライン環境で失敗要因になる
- 本番依存とテスト依存を CMake ターゲットで分離する。
  `rurifs_core` / `rurifs_common` は Google Test に依存しない。
  Google Test を探すのは `BUILD_TESTING` が `ON` のときだけである
- 新たな依存を追加する場合は、本書の「採用しない技術と理由」に照らして判断し、
  採否の結果をどちらかの表に必ず記録する

---

## 実機ドライブとの差異の記録

**実機で観測した仕様との差異を本節に記録する**。

MMC-6 はドラフト規格であり、センスデータ・`START STOP UNIT`・
`GET EVENT STATUS NOTIFICATION` の挙動はドライブごとに異なる。
ドライブの実挙動が MMC-6 の記述と異なる場合は、実機の挙動を優先する。
実装で回避策を入れた場合、**本節に記録する。本節が正本である**。
コードコメントには回避策の要点も本節への参照も書かない
（[development-guidelines.md](development-guidelines.md)「コメント」）。観測環境・
観測手順・観測結果はここに集約する。

差異の相手は MMC-6 とは限らない。**Linux カーネルの API が文書化された挙動と
異なる場合も本節に記録する**。実装が依存しているのは規格そのものではなく、
規格をカーネル経由で叩いた結果だからである。

### 観測環境

| # | ドライブ / メディア | 経路とカーネル側の上限 |
|---|-------------------|--------------------|
| ENV-1 | HL-DT-ST BD-RE BH16NS58 rev 1.03 / BD-RE（Current Profile `0043h`、Last LBA 11826175、ブロック長 2048） | WSL2 のカーネル → devcontainer へデバイスノードを引き渡し。`/sys/block/sr0/queue/max_sectors_kb` = `max_hw_sectors_kb` = 256 |

### 観測した差異

| # | 環境 | 観測した挙動 | 期待 | 対応 |
|---|------|------------|------|------|
| HW-1 | ENV-1 | `READ(10)` の 1 コマンド転送上限が **128 論理ブロック (256 KiB)**。超過すると分割されず失敗し、errno はブロックノードで `EIO`、sg ノードで `EINVAL` と異なる | CDB の転送長は 16 bit だが、実際の上限はカーネルのブロック層が決める (A-11) | 回避策ではなく設計前提として採用。上限を実行時に取得して分割する (A-11)。**errno 値では分岐しない** |
| HW-2 | ENV-1 | sg 文字デバイスへの `ioctl(BLKSECTGET)` が **`ENOTTY` を返さず、成功して値 0 を書く** | ブロックデバイス用の ioctl であり、文字デバイスでは失敗するのが期待 | 回避せず、そもそも sg ノードを使わない (A-12)。0 を信じると `max_transfer_blocks = 0` となり全読み出しが失敗するため、**取得値が 0 の場合はマウントを失敗させる** |
| HW-3 | ENV-1 | sg 文字デバイスの `O_EXCL` は `O_RDONLY` では `EPERM`。`O_RDWR` なら取得できるが、保持中に他プロセスが同ノードを開くと `EBUSY` ではなく**ブロックし続ける**。さらに sg 側の `O_EXCL` 保持中でもブロックノードの `mount(2)` は成功する | `O_EXCL` は排他を確立し、競合者を `EBUSY` で即座に弾く | 回避せず、ブロックデバイスノードを使う (A-12)。ブロックノードでは `O_EXCL` 保持中の `mount(2)` が失敗することを実機で確認した（カーネルログ: `/dev/sr0: Can't open blockdev`） |
| HW-4 | ENV-1 | ブロックノードを `O_EXCL` で保持していても、`O_EXCL` なしで開いた同ノードおよび sg ノードからの `ioctl(SG_IO)` は成功する。**非 root（`cdrom` グループ）で足りる** | `O_EXCL` はコマンド発行を防がない（F-10 が既に想定） | 回避不能。README での開示で対応する（「セキュリティアーキテクチャ」の開示表） |

**記録の規則**:

- 1 行 1 事象。同じ環境で複数の差異があれば複数行に分ける
- 観測環境は `ENV-n` として上表に切り出し、差異の行からは番号で参照する。
  ドライブが増えたときに測定条件を書き写さずに済ませるため
- 差異には `HW-n` を振る。**課題管理表の `I-n` とは別系列**であり、
  他文書から参照するときは接頭辞で区別できるようにしてある
- 「対応」には**回避策を入れたか、入れずに許容したか**を書く。許容した場合はその理由も書く
- 差異が仕様の解釈誤りだった場合は行を削除せず、「対応」を訂正内容に書き換える。
  同じ誤解を繰り返さないため

---

## アーキテクチャ決定記録

後から「なぜこうなっているのか」を問われたときに参照する、影響範囲の大きい決定。

**覆した決定は行ごと削除せず、廃止として残す。** 本表は現行の規則の一覧ではなく
**決定の記録**である。行を消すと、なぜ一時期その制約があったのかを辿れなくなり、
同じ判断を繰り返すことになる。廃止したものは決定欄に取り消し線と廃止日を書き、
理由欄には**廃止した理由**を書く。

| # | 決定 | 理由 | 覆すときに影響する範囲 |
|---|------|------|--------------------|
| A-1 | clang のみをサポートし、g++ を対象外とする | sanitizer と MC/DC 計装の挙動が安定している。単独開発でツールチェーンを二重維持しない | ビルド設定全体、開発ガイドライン |
| A-2 | 通常のエラー経路に例外を使わず `Result<T>` で伝播する | C 境界（libfuse）、メディア交換を待つスレッド、構造カバレッジ 100% の 3 つが例外と相性が悪い | 全レイヤーのシグネチャ |
| A-3 | errno への変換を FUSE レイヤーに閉じる | `rurifs-dump` が FUSE を持たずに同じエラー型を扱えるようにするため | FUSE レイヤーとエラー型の設計 |
| A-4 | 外部ライブラリを libfuse3 と Google Test の 2 件に限定する | 構造カバレッジ 100% の対象範囲と、オフラインでのビルド可能性を保つため | JSON 出力、ログ、SCSI アクセスの各実装 |
| A-5 | I/O バックエンドを抽象化し、仮想ディスクイメージを検証の主軸に置く | ドライブやメディアが手に入らない間も開発を止めないため。デバイス I/O の失敗をテストから注入でき、実機でしか起きない分岐を残さずに構造カバレッジ 100% を満たせるため | デバイスレイヤー、テスト戦略全体、マイルストーン設計 |
| A-6 | 設定ファイルを持たず、マウントオプションと CLI オプションのみで調整する | 設定の探索順序・優先順位という複雑さを持ち込まない | オプション解析、`--help`、ドキュメント |
| A-7 | Virtual Partition (VAT) を非サポートとし、検出時はマウントを失敗させる | BD では Pseudo OverWrite が代替となり必須でない | partition mapping、`rurifs-dump` の出力、検証用ディスクセット |
| A-8 | RC / BC / MC/DC の 3 クライテリアすべてを必達とし、例外登録を一切認めない | 「到達できないコードは書かない」を設計前提に据える。エラー注入 (F-06) が RC / BC を、導出できる条件を判定文から落とすこと（不変条件は構築時に保証する）が MC/DC を達成可能にしている | 全レイヤーの実装方針、判定文の書き方、テスト設計、エラー注入機構の網羅範囲 |
| A-9 | 認知的複雑度の上限を 15 とし、`NOLINT` による抑制を認めない | 上限に触れたときの解消手段を、検査を削ることではなく関数の抽出へ向かわせる。複雑さの上限をレビューの判断ではなくビルドで固定する | 関数分割の粒度、`.clang-tidy`、テストコードの構成 |
| A-10 | データ読み出しに `READ(10)` (`28h`) を用い、`READ(12)` (`A8h`) を使わない | MMC-6 ではどちらも BD Read 機能 (`0040h`) で Mandatory であり、能力差はない。転送長フィールドの幅（16 bit / 32 bit）は選定理由にならない。1 コマンドの転送量を縛るのは CDB ではなくカーネル側の上限だからである (A-11)。差がない以上、Linux の `sr` ドライバ自身が発行しておりドライブのファームウェアで最も検証されている側を選ぶ | `DeviceSession::read10()`、許可コマンド一覧、用語集の該当項目 |
| A-11 | 1 コマンドの転送量を実行時に取得したデバイス上限で分割し、チャンクサイズとは別の値として扱う | `ioctl(SG_IO)` の要求はブロック層の上限（`max_hw_sectors` / `max_segments`）を超えると**分割されず失敗する**。上限は搬送路とドライブによって異なり、1 MiB のチャンクが 1 コマンドで通る保証はない（実測は 128 論理ブロック = 256 KiB で、1 MiB チャンクは 4 分割される。HW-1）。チャンク（計画単位）と転送単位（実行単位）を分けることで、隙間吸収の閾値をデバイス上限に引きずられずに保てる。**失敗時の errno は単一値ではない**（実測でブロックノードは `EIO`、sg ノードは `EINVAL`）ため、errno 値で分岐する実装を書かない | `MetadataPrefetcher` のステップ4、KPI の分母、`Statistics::transfer_bytes`、`rurifs-dump` の JSON 出力、上限の取得経路 (A-12) |
| A-12 | デバイスノードはブロックデバイスノード (`/dev/sr0` 等) を開き、sg 文字デバイス (`/dev/sg6` 等) を使わない | 3 点とも実機で確認した (HW-2 / HW-3)。第一に、**`O_EXCL` で in-kernel `mount(2)` を止められるのはブロックノードだけ**であり、sg ノードを `O_EXCL` で保持してもブロックノード側の `mount(2)` は成功する。F-10 の前提が sg では成立しない。第二に、**転送上限を `ioctl(BLKSECTGET)` で取得できるのもブロックノードだけ**で、sg ノードでは成功を返して 0 を書くため A-11 が成立しない。第三に、sg の `O_EXCL` は `O_RDWR` を要求し、かつ他プロセスを `EBUSY` で弾かずブロックさせる。逆に sg を選ぶ利点は見つからなかった（転送上限・非 root アクセス性はいずれも同一）。**両ノードは同一のドライブを指すため、この決定は排他の効かない側を選ばないという意味を持つ** | F-10 の排他確保、`ScsiOpticalDevice` の `open` と上限取得、CLI が受け付けるデバイス引数の検証 |
| A-13 | ~~`src/` と `include/` に `&&` / `||` を字句として一切書かない~~<br>**廃止** | **廃止した理由**: 制約の根拠が事実として消滅したため。当初の理由は、構造カバレッジの計装漏れ検知ゲートが論理演算子を**字面で**数えており、右辺値参照 `T&&` も論理演算子として計上されてゲートが偽陽性で落ちることだった。同日に同ゲートを `clang-query` による AST 問い合わせへ改め、`&&` が論理積か右辺値参照かを構文解析で判別するようにしたため、綴りを禁じる必要がなくなった。**緩和ではなく廃止である**（天秤の重みが変わったのではなく、根拠そのものが無くなった）。加えて、禁止を続けると複合判定文が 1 つも書かれず、MC/DC が BC と同じものを測り続ける（M1 の実測は `Composite 0/0`。「MC/DC 100% 必達」が何も要求しない状態だった）。判定文の独立性ペアの要求は A-8 が引き続き担う | **廃止に伴うコードの書き換えは不要**。制約が消えるだけで、複合判定文やムーブ操作を書くことを強制しない。判定文の書き方は [development-guidelines.md](development-guidelines.md)「判定文の書き方」へ、`Result<T>` のインターフェースは A-14 へ引き継いだ |
| A-14 | `Result<T>` の保持を `std::variant` で行う<br>**（右辺値修飾のオーバーロードを持たせない前半は A-13 とともに廃止）** | `std::optional<Error>` を使わないのは、`Result<T>` と `Result<void>` で持ち方をそろえ、双方の `error_if_failed()` を同じ `std::get_if<1>` で書けるようにするためである。当初の理由は別で、事前条件の検査を関数 (`detail::require_precondition()`) へ切り出すと「検査済みである」ことを clang-tidy のデータフロー解析が追えず `bugprone-unchecked-optional-access` が誤検知する、というものだった。**この理由は A-22 で事前条件そのものが無くなったため成り立たなくなった。決定は変えない。** `std::variant` は候補すべてのムーブ構築が `noexcept` でなければ `valueless_by_exception` を取りうるため、`static_assert` で強制する。廃止した前半（右辺値修飾のオーバーロードを持たない）は A-13 に従属していた。**A-22 で右辺値修飾のオーバーロードを持つようになった。**ただし持たせ方は `= delete` であり、一時オブジェクトから取り出そうとした時点でコンパイルエラーになる | `Result<T>` / `Result<void>` の定義、descriptor パーサーの失敗保持 |
| A-15 | ~~計装ビルドでは `NDEBUG` を定義せず、`assert` を単一の関数に集約する~~<br>**廃止** | **廃止した理由**: 集約する対象が無くなったため。当初の理由は、`assert` を無効化すると事前条件違反の分岐が計装から消え「検証していない分岐」が 100% の中に隠れる、というものだった。有効にしたうえで死亡テストが網羅し、`detail::require_precondition()` の 1 箇所に集約することで呼び出し箇所が増えても死亡テストが 1 件で済む形にしていた。A-22 で事前条件そのものを持たない API に作り替えたため、`src/` と `include/` の `assert` は 0 件になり、集約する対象も網羅すべき違反経路も無い。**緩和ではなく廃止である**（`assert` を減らしたのではなく、`assert` で守る対象を無くした）。計装ビルドが `CMAKE_BUILD_TYPE=Debug` を固定することは変わらないが、その理由は A-19 の側に移った | `include/rurifs/common/precondition.hpp` と `src/common/precondition.cpp`（削除済み）、`tests/unit/common/result_death_test.cpp` と `tests/unit/dump/json_writer_death_test.cpp`（削除済み）、`tests/unit/death_test_profile.cpp`（削除済み） |
| A-16 | `tests/` 配下の `CMakeLists.txt` を「3 箇所ルール」の例外とし、`tests/` と `tests/unit/` の 2 段構成にする<br>**適用範囲を拡張**: `tests/integration/` も同じ段に置く | `structural-coverage` スキルが単体テストのバイナリを `<build>/tests/unit/` 直下の `*_test` として探す。この配置はスキルの探索規則が決めるものであり、リポジトリ構造の都合で変えられない。**M2-b で統合テストを追加した際、同じ理由から `tests/integration/` を別ターゲット・別出力先にした**。統合テストのバイナリを `<build>/tests/unit/` 直下へ出すと計測対象に混ざり、単体テストからは到達しない分岐が覆われたことになってしまう。決定の趣旨（測る対象を配置で決める）は変わらないため、新しい ADR は起こさない | `repository-structure.md` の `CMakeLists.txt` 配置規則、`tests/CMakeLists.txt`、`tests/unit/CMakeLists.txt`、`tests/integration/CMakeLists.txt` |
| A-17 | ~~カバレッジ計装をプリセットではなく `ENABLE_COVERAGE` オプションで制御する~~<br>**廃止** | **廃止した理由**: この方式は計装漏れを失敗として検出できない。プロジェクト側に `ENABLE_COVERAGE` が定義されていない状態で `-DENABLE_COVERAGE=ON` を渡しても、CMake は「Manually-specified variables were not used」の警告を出すだけで終了コード 0 で成功する。計装されていないバイナリでテストが走り、カバレッジが測れていないことに気づけないまま合格扱いになる。`ENABLE_COVERAGE` を定義するのは `cmake/` 配下のモジュールであり、プロジェクトテンプレートは `cmake/` の中身を配布しないため、テンプレート由来のプロジェクトでは実際にこの状態になる。A-19 が置き換えた | **廃止に伴い削除した**: `cmake/Coverage.cmake`、ルート `CMakeLists.txt` の `include(Coverage)`、`CMakePresets.json` の `coverage` 構成、`ENABLE_COVERAGE` オプション、`rurifs_coverage` ターゲット |
| A-18 | clang-tidy をビルドに統合して実行し、起動する場所を `static-analysis` スキルのスクリプト 1 箇所に集約する | 解析対象を CMake のビルドグラフが決めるため、リポジトリのどこにも対象を列挙する記述が残らない。列挙する方式では、どの `.cpp` からもインクルードされないヘッダが解析されず、列挙を書いた場所ごとに範囲が食い違う。ninja が依存関係を追うため所要時間が変更量に比例し、変更なしの再実行は 0.057 秒で終わる。`CMAKE_CXX_CLANG_TIDY` は CMake の組み込み変数であり、プロジェクト側の CMake コードによる対応を必要としないため、テンプレート由来のプロジェクトでもそのまま動く。プリセットを作らないのは、構成のレシピが `CMakePresets.json` とスクリプトの 2 箇所に分かれるためである（A-17 と同じ理由） | `.claude/skills/static-analysis/`、`scripts/lint.sh`、`.pre-commit-config.yaml`、`.claude/skills/add-feature/SKILL.md`、`build-tidy/` |
| A-19 | カバレッジ計装フラグを CMake の組み込み変数（`CMAKE_CXX_FLAGS` / `CMAKE_EXE_LINKER_FLAGS`）でスキルのスクリプトが直接指定し、起動する場所を `run_coverage.sh` 1 箇所に集約する | 組み込み変数はプロジェクト側の CMake コードによる対応を必要としないため、テンプレート由来のプロジェクトでもそのまま動く。プロジェクト固有のオプションに頼る方式（A-17）は、オプションが無いプロジェクトへ渡しても終了コード 0 で成功してしまい、計装漏れが失敗として現れない。`CMAKE_CXX_FLAGS` は `target_compile_options` より前に置かれるため、`rurifs_compiler_options` の警告の指定と競合しない。`CMAKE_BUILD_TYPE=Debug` を固定するのは、最適化が行の対応を崩し、計測結果とソースの突き合わせができなくなるためである（当初の理由は A-15 が要求する「`assert` を有効にしたまま計装する」を構成の指定だけで満たすことだったが、A-15 は廃止した）。プリセットを作らないのは、構成のレシピが `CMakePresets.json` とスクリプトの 2 箇所に分かれるためである（A-18 と同じ理由） | `.claude/skills/structural-coverage/`、`scripts/coverage.sh`、`CMakePresets.json`（`coverage` 構成の削除）、ルート `CMakeLists.txt`、`src/CMakeLists.txt`、`tests/unit/CMakeLists.txt`、`build-coverage/` |
| A-20 | ThreadSanitizer が動く条件を devcontainer の seccomp プロファイルで固定し、実行前に ASLR を無効化できるかを判定する | TSan はシャドウメモリを固定アドレスに置くため、共有ライブラリとメインスレッドのスタックが `0x7e8000000000` 以上に配置されている必要がある。この環境の ASLR (Address Space Layout Randomization、アドレス空間配置のランダム化) はエントロピーが約 32 bit あり、TSan が想定する上限 30 bit を超える。実測で libc が必要な領域に載るのは 60 回中 4 回 (6%)、TSan が起動できるのは 60 回中 5 回 (8%) で、残りは `CHECK failed: tsan_platform_linux.cpp:290` で異常終了する。LLVM 18.1 以降の TSan は `personality(ADDR_NO_RANDOMIZE)` で ASLR を無効化して自身を再実行することで回避するが、Docker の既定 seccomp プロファイルがこのシステムコールを EPERM で拒否するため機能しない。**既定プロファイルへ規則を 1 件だけ追加する**方式を採るのは、`seccomp=unconfined` がすべてのシステムコールのフィルタを外し、ホストの `vm.mmap_rnd_bits` を下げる方法は影響がコンテナの外へ及ぶためである。既定プロファイルの `defaultAction` は `SCMP_ACT_ERRNO` (既定で拒否) であり、固定したプロファイルが古くなったときは上流で新設されたシステムコールが拒否されたままになる。許可されるべきものが拒否される向きにずれるのであって、逆ではない。保守上問題になるのは上流が許可を取り消した場合だけで、その頻度は 10.5 年で約 6 件である。**事前条件の判定を併せて置く**のは、プロファイルの適用にコンテナのリビルドが必要であり、また devcontainer 以外の環境でも実行されうるためである。TSan の失敗は 88% であって 100% ではないため、判定が無いと「データ競合が無かった」と「データ競合を調べられなかった」を取り違える | `.devcontainer/devcontainer.json`、`.devcontainer/seccomp-tsan.json`、`.devcontainer/make-seccomp-profile.sh`、`.claude/skills/sanitizers/`、F-20 の検証手順 |
| A-21 | sanitizer のフラグを CMake の組み込み変数（`CMAKE_CXX_FLAGS` / `CMAKE_EXE_LINKER_FLAGS`）でスキルのスクリプトが直接指定し、`asan` / `tsan` プリセットを削除する | A-19 と同じ判断を sanitizer にも適用した。プロジェクト固有のオプション（`ENABLE_ASAN` / `ENABLE_TSAN`）に頼る方式が、オプションの無いプロジェクトで sanitizer の付いていないバイナリのまま合格扱いになる理由は A-17 と同じである。**プリセットを残さないもう 1 つの理由は A-20 の事前条件判定である。**`ctest --preset tsan` は ASLR を無効化できるかを判定せずに走るため、この経路が残ると「データ競合が無かった」と「データ競合を調べられなかった」を取り違える余地が残る。[development-guidelines.md](development-guidelines.md) は規約として「`ctest --preset tsan` を直接使わない」と定めていたが、構成そのものを削除すれば規約ではなく構成で塞げる。フラグは削除前後で同一（ASan/UBSan は `-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer`、TSan は `-fsanitize=thread -fno-omit-frame-pointer`）であり、検証内容は変わらない。ASan と TSan の同時指定を禁じていた `FATAL_ERROR` が失われることも問題にならない。スクリプトは両者を別々のビルドディレクトリで構成するため、同時指定という状態が起こらない | **削除した**: `cmake/Sanitizers.cmake`、ルート `CMakeLists.txt` の `include(Sanitizers)`、`CMakePresets.json` の `asan` / `tsan` 構成（configure / build / test の 3 種）、`ENABLE_ASAN` / `ENABLE_TSAN` オプション、`rurifs_sanitizers` ターゲットと `src/CMakeLists.txt` / `tests/CMakeLists.txt` のリンク、`.gitignore` の `build-asan/` `build-tsan/` |
| A-22 | 事前条件を実行時に検査せず、破れない API で表現する | 事前条件は「呼び方を誤れば異常終了する」という規約であり、守られたかどうかを型では確かめられない。検査を書いても、誤りが見つかるのはその経路を通るテストを書いたときだけである。`Result` の取り出し系メンバを全域関数（`value_or_null()` / `error_if_failed()`）にすると、どちらの状態に対しても戻り値が決まるため、誤った呼び方そのものが書けなくなる。`JsonWriter` も同様に、閉じ方の取り違え・配列へのキー付け・オブジェクトへの裸値の書き込みを RAII のスコープ型（`ObjectScope` / `ArrayScope`）で表し、誤用をコンパイルエラーにした。**これは検査の強度を下げる決定ではない。**検査が実行時からコンパイル時へ移り、テストを書いたかどうかに依存しなくなる。副次的に 3 つが不要になった: `assert` を有効に保つための計装構成の制約 (A-15)、違反経路を網羅するための死亡テスト、`NDEBUG` 下で `assert` の中でしか使わない識別子が未使用になる問題（出荷構成のビルドが通らない原因）。取り出した先はポインタであり `nullptr` を取りうるため、呼び出し側は名前付き変数で受けて `nullptr` と比較してから使う。`if` の中で束縛しないのは、代入と比較を見分けにくくしないためである | `include/rurifs/common/result.hpp`、`include/rurifs/dump/json_writer.hpp`、`Result` を返す全 API とその呼び出し側、`tests/unit/` の全テスト、A-15（廃止）、A-14 の理由欄、[development-guidelines.md](development-guidelines.md)「事前条件を作らない書き方」 |
| A-23 | ソースコードと機能設計書（詳細設計書）のトレーサビリティを重視し、private メンバ・匿名名前空間のヘルパーを含む内部構造まで機能設計書に記載する | [product-requirements.md](../prd/product-requirements.md)「保守性」が要求する、機能設計書とのトレーサビリティを満たすため。既定（`.claude/skills/development-guidelines/template.md`が示す選択肢）は「内部構造の『何をするか』はどこにも書かない（名前だけで分かる粒度に保つ）」だが、本プロジェクトは内部構造まで機能設計書に書く側を選ぶ。WHY（なぜそう設計したか）についても同じ考え方を適用し、コードに残すのは機能設計書に置き場所が無い場合に限る | [development-guidelines.md](development-guidelines.md)「コメント」節の配置規則、[functional-design.md](functional-design.md)の全クラス詳細（「メソッド一覧」への「アクセス」列追加・「フィールド一覧」の新設）とその全サブドキュメント |
| A-24 | Sparable Partition (Sparable Partition Map / Sparing Table) を非サポートとし、検出時はマウントを失敗させる | UDF 2.60 は BD の 3 種すべてに共通する要件として「Sparable Partition Map and Sparing Table shall not be recorded.」と定め、BD の Defect Management はドライブが linear replacement で行う。対象を BD に限る rurifs では読み替えが働く場面が無い。表を無視して Physical Partition として読むと、表を持つディスクでは交替済みのブロックを交替前の位置から読み、誤った内容を黙って返すため、読めないことが利用者に分かるよう、マウントを失敗させる（A-7 と同じ扱い） | partition mapping、ボリューム解析、ブロック層の読み出し、`rurifs-dump` の出力、F-13 の受け入れ条件 |
| A-25 | 仮想ディスクバックエンドをテスト用でないプログラムに含めず、対象を開く関数（`make_device_opener()`）の定義だけを入れ替えたテスト用のプログラムで E2E テストを行う | テスト用でないプログラムに任意のデータをディスクイメージとして渡せる機能を持たせることは、セキュリティ上の問題になりうる。同じデータを実際のディスクに記録してマウントしても解析に渡るデータは同じだが、物理的なディスクの挿入が必要になるため、実現可能性が大きく異なる（PRD F-06）。テスト用のプログラムは同じ `main` を使うため、E2E テストが確かめる処理は、対象を開く部分のほかはテスト用でないプログラムと同じになる。今の E2E テストも実ドライブを開く分岐は通っておらず、その分岐は実機テストで確かめる | デバイスレイヤー（`DeviceOpener`）、3 つの構成の起点のコンストラクタ、ビルドターゲット、E2E テストが起動する実行バイナリ、`rurifs-dump` の出力（対象の種別を出さない） |
| A-26 | BD-R と BD-RE で、ボリューム構造の位置と、メタデータ・ファイルデータの範囲の先頭をそろえる | 媒体による違いを少なくするため。残る違いは [functional-design-disc-layout.md](functional-design/functional-design-disc-layout.md)「全体の配置」 | 論理フォーマット、空き領域の割り当て（すでに論理フォーマットしたディスクを含む）、メタデータの記録 |
| A-27 | ジャーナルを光ディスクではなくホストのストレージに置く | 光ディスクに置くと、レコードを書くたびに容量を消費し、遅延フラッシュにした意味が無くなるため（PRD F-30「背景」）。ディスクとジャーナルが別の場所にあるので、当てる先のディスクを見分ける処理が要る（[functional-design-journal.md](functional-design/functional-design-journal.md)「識別鍵」「ディスクの照合」） | 識別鍵、ディスクの照合、`fsync(2)` の動作、マウントオプション（`journal_dir` / `journal_limit`）、`rurifs-dump` のジャーナルの出力 |
