# リポジトリ構造定義書 (Repository Structure Document)

本書は rurifs の**ファイルとディレクトリの配置**を定める。
どこに何を置くか、新しいファイルをどの名前でどこへ作るかを、迷わず決められることが目的である。
定めるのは目標とする配置であり、現状との差分があること自体は問題としない。

他文書との境界は次のとおり。

| 文書 | 扱う範囲 | 本書との境界 |
|------|---------|-------------|
| [architecture.md](architecture.md) | レイヤーとディレクトリの**対応規則**、ビルドターゲットの定義 | 本書は**実際の配置**を書く。対応規則そのものは同書が定める |
| [functional-design.md](functional-design.md) | クラスの責務とインターフェース | 本書は**クラスをどのファイルに置くか**まで。クラスの中身は同書 |
| [development-guidelines.md](development-guidelines.md) | 開発者が従う規約・手順 | 本書は**ファイル名とディレクトリ名**の規則まで。**識別子（型・関数・変数）の命名規約は同書**が定める |

---

## プロジェクト構造

```
rurifs/
├── include/rurifs/            # ヘッダ。名前空間と 1 対 1 に対応する
│   ├── common/                # 共通基盤
│   ├── device/                # デバイスレイヤー
│   ├── block/                 # ブロック / キャッシュレイヤー
│   ├── udf/                   # UDF レイヤー
│   ├── fs/                    # ファイルシステムレイヤー
│   ├── fuse/                  # FUSE レイヤー
│   ├── dump/                  # rurifs-dump 専用フロントエンド
│   ├── format/                # rurifs-format 専用フロントエンド
│   ├── umount/                # rurifs-umount 専用フロントエンド
│   └── virtual_disc/          # 仮想ディスクバックエンド。テスト用でないプログラムはリンクしない
├── src/                       # 実装ファイルと非公開ヘッダ
│   ├── common/  device/  block/  udf/  fs/  fuse/  dump/  format/  umount/  virtual_disc/
│   │                          # 各実行バイナリの main は自身のディレクトリに置く
│   │                          # （src/fuse/main.cpp / src/dump/main.cpp / src/format/main.cpp / src/umount/main.cpp）
│   └── CMakeLists.txt         # 全ライブラリターゲットと、テスト用でない実行バイナリとテスト用の実行バイナリを定義
├── tests/
│   ├── unit/                  # ユニットテスト。src/ と同じ階層を持つ
│   │   └── CMakeLists.txt     # rurifs_unit_test。配置は A-16 が定める
│   ├── integration/           # 統合テスト。仮想ディスクイメージを使う
│   │   └── CMakeLists.txt     # rurifs_integration_test。構造カバレッジの
│   │                          # 計測対象に混ざらないよう unit/ と分ける
│   ├── e2e/                   # E2E テスト。バイナリをプロセスとして起動する
│   ├── support/               # テスト専用の共有資産（イメージ生成器・フィクスチャ）
│   ├── .clang-tidy            # テスト向けのチェック除外
│   └── CMakeLists.txt         # 支援ライブラリの定義と unit/ integration/ への委譲
├── docs/
│   ├── process-guidelines.md  # 開発プロセスの説明（プロセスの生成物ではない）
│   ├── prd/                   # 要求定義書
│   ├── plan/                  # 開発計画書・課題管理表
│   └── design/                # 設計文書（本書を含む）
├── cmake/                     # CMake モジュールと cmake -P で実行するスクリプト
├── scripts/                   # 開発補助スクリプト
├── tools/                     # 本プロジェクト固有の開発用の道具
├── assets/                    # README に載せる画像と、それを作るスクリプト
├── ideas/                     # 壁打ちメモ。プロセスの入力
├── .steering/                 # 作業単位のドキュメント
├── unversioned/               # コミットしないファイル置き場（git 管理外）
├── .devcontainer/             # 開発環境定義
├── .vscode/                   # VS Code のワークスペース設定
├── .github/                   # GitHub Actions のワークフローと、そこから呼ぶスクリプト
├── .claude/                   # Claude Code の設定・スキル
├── CMakeLists.txt             # ルート。共通設定、add_subdirectory、install 規則と uninstall ターゲット
├── CMakePresets.json          # ビルド構成（プリセット）
├── .clang-format  .clang-tidy  .pre-commit-config.yaml  .gitignore
├── .structural-coverage-config.yaml  # 構造カバレッジの計測の対象から外すファイル
├── LICENSE                    # MIT License の全文
├── AUTHORS                    # 著作者の一覧
├── README.md                  # ビルド手順と、利用者へ開示すべき限界（英語）
└── README.ja.md               # README.md の日本語版
```

`build/` `build-release/` は CMake プリセットが生成するビルドディレクトリであり、
リポジトリには含めない。
`build-tidy/` `build-coverage/` `build-sanitize-asan/` `build-sanitize-tsan/` も
同様に含めない。こちらはプリセットではなく `static-analysis` /
`structural-coverage` / `sanitizers` スキルのスクリプトが生成する。

---

## ディレクトリ詳細

### include/rurifs/

**役割**: すべてのヘッダを置く。rurifs はライブラリを公開しないため、
ここは「外部公開 API」ではなく**プロジェクトのヘッダルート**である。
それでも `src/` と分けるのは、`include/` 1 つをインクルードパスに加えるだけで
全ターゲットが同じ書き方で依存でき、`#include` のパスがレイヤーを明示するためである。

**`rurifs/` を 1 段挟む理由**: インクルード時のパスが
`#include "rurifs/udf/volume_probe.hpp"` となり、
プロジェクト外のヘッダとの衝突がなくなる。

**ディレクトリと名前空間の対応**: **レイヤーはディレクトリで表し、名前空間は
単一の `rurifs` とする**。`include/rurifs/<layer>/` のどのヘッダも
`namespace rurifs` 直下に定義を置き、`rurifs::<layer>` のような入れ子を作らない。

| ディレクトリ | 名前空間 | レイヤー |
|------------|---------|---------|
| `include/rurifs/common/` | `rurifs` | 共通基盤 |
| `include/rurifs/device/` | `rurifs` | デバイス |
| `include/rurifs/block/` | `rurifs` | ブロック / キャッシュ |
| `include/rurifs/udf/` | `rurifs` | UDF |
| `include/rurifs/fs/` | `rurifs` | ファイルシステム |
| `include/rurifs/fuse/` | `rurifs` | FUSE |
| `include/rurifs/dump/` | `rurifs` | （レイヤー外）`rurifs-dump` 専用 |
| `include/rurifs/format/` | `rurifs` | （レイヤー外）`rurifs-format` 専用 |
| `include/rurifs/umount/` | `rurifs` | （レイヤー外）`rurifs-umount` 専用 |
| `include/rurifs/virtual_disc/` | `rurifs` | デバイス（仮想ディスクバックエンド。テスト用） |

**入れ子にしない理由**: `Result<T>` / `Error` / `Lba` / `LogicalBlockAddress` は
全レイヤーのシグネチャに現れる。名前空間を分けると、下位レイヤーのヘッダが
ほぼ例外なく `common::` の修飾か `using` を必要とし、修飾は署名を長くし、
`using` は分けた意味を失わせる。加えて、**レイヤー規則を強制しているのは
名前空間ではなく include パスの規約**（`rurifs/<layer>/...`）とレビューである。
名前空間を分けても依存の向きは強制できない
（[architecture.md](architecture.md) が `rurifs_core` を 1 ターゲットに
まとめている理由と同じ論法）。

### src/

**役割**: 実装ファイルと、そのファイル群の外から使わない非公開ヘッダを置く。
`include/rurifs/<layer>/` と同じ名前のサブディレクトリを持ち、1 対 1 で対応させる。

```
include/rurifs/udf/volume_probe.hpp   ←→   src/udf/volume_probe.cpp
```

`main` は引数を渡してフロントエンドを呼ぶだけとし、ロジックを持たない
（[architecture.md](architecture.md) 「ビルドターゲット構成」）。

### tests/

| ディレクトリ | 役割 | 構造 |
|------------|------|------|
| `tests/unit/` | 個別クラスのロジック、全ての `Result` エラー分岐 | `src/` と同じ階層（`tests/unit/udf/volume_probe_test.cpp`） |
| `tests/integration/` | 複数コンポーネントの結合、エラー注入 | 機能単位（`tests/integration/dump/`） |
| `tests/e2e/` | 外部コマンド (`ls` / `cat` / `rsync` 等) による検証 | シナリオ単位（`tests/e2e/mount_and_read_test.cpp`） |
| `tests/support/` | テスト専用の共有資産 | 用途単位（`tests/support/image/`、`tests/support/fixture/`） |

**`tests/support/` の内容**: 仮想ディスクイメージ生成器、共通フィクスチャ、
`OpticalDevice` のフェイク実装。ユニット / 統合 / E2E のどこからでも使う。

**`tests/support/image/` は `src/` に依存してはならない。**
イメージ生成器は UDF を独立に組み立てる検証の基準であり、製品コードの descriptor 構築を
流用すると、同じ誤りを持つ生成器と解析器が互いに通してしまう。
生成器が参照してよいのは標準ライブラリと `tests/support/` 内のみとする。

**テストデータをリポジトリに置かない**。ディスクイメージは生成器がテスト実行時に
ビルドディレクトリへ生成する。数 GB のバイナリを git 管理下に置かないためであり、
また「どんなイメージなのか」がコードとして読める状態を保つためである。

### docs/

| パス | 内容 |
|------|------|
| `docs/process-guidelines.md` | 開発プロセスの説明。プロセスの生成物ではないため `design/` の外に置く |
| `docs/prd/` | 要求定義書。ユーザーが文面を承認したときだけ変える |
| `docs/plan/` | 開発計画書・課題管理表。開発計画書は初回の作成のときだけユーザーが承認する |
| `docs/design/` | 設計文書。プロセスが管理する |

設計文書は次の区分のみである（CLAUDE.md の規則）。

| 区分 | 内容 |
|------|------|
| **機能設計書・テスト仕様書など** | 「どう作るか」を定義する文書（`docs/design/` 直下に置く） |
| **サブドキュメント** | 上の文書が `## サブドキュメント` の表で宣言した従属文書。親文書の一部として扱う |

### cmake/

**役割**: ルートの `CMakeLists.txt` が `include()` する共通設定と、ターゲットが `cmake -P` で実行するスクリプト。

| ファイル | 内容 |
|---------|------|
| `cmake/CompilerOptions.cmake` | コンパイラの検査（Clang 20 以上）、警告設定、C++20 の指定、共通のコンパイルオプション |
| `cmake/Uninstall.cmake` | `uninstall` ターゲットが `cmake -P` で実行するスクリプト。install の記録にあるファイルを消す |
| `cmake/FindFUSE3.cmake` | `libfuse3` を見つけて `FUSE3::FUSE3` インポートターゲットを作る。`pkg_check_modules` ではなく `find_path`/`find_library` を使う（devcontainer に `pkg-config` バイナリが無いため、`fuse3.pc` があっても `pkg_check_modules` は使えない） |

**検査のためのフラグをここに置かない。**カバレッジ計装 (A-19)、
静的解析 (A-18)、sanitizer (A-21) のフラグは、いずれも対応するスキルの
スクリプトが `CMAKE_CXX_FLAGS` / `CMAKE_EXE_LINKER_FLAGS` /
`CMAKE_CXX_CLANG_TIDY` へ直接渡す。プロジェクト側の CMake コードに
依存を持たせないためである（[architecture.md](architecture.md) の該当 ADR）。

`cmake/` に置くのは、`dev` と `release` の両構成に共通して必要な設定とスクリプトに限る。

### scripts/

**役割**: 人間と CI の両方が同じ手順を実行するための入口。

何を置き何を置かないかの規則は [CLAUDE.md](../../CLAUDE.md)「実行スクリプト（`scripts/`）」
が定める。本書はファイルの一覧を持つ。

| ファイル | 内容 | 手順の所有文書 |
|---------|------|--------------|
| `scripts/format.sh` | clang-format の一括適用。対象が 0 件のときは何もせず終了コード 0 で終える | [process-guidelines.md](../process-guidelines.md) |
| `scripts/lint.sh` | clang-tidy をビルドに統合して実行する。`static-analysis` スキルのスクリプトを呼ぶだけの入口 | 同上 |
| `scripts/coverage.sh` | 構造カバレッジの計装ビルド・テスト実行・5 ゲート判定を行う。`structural-coverage` スキルのスクリプトを呼ぶだけの入口 | 同上 |
| `scripts/sanitize.sh` | ASan/UBSan と TSan でテストを実行する。`sanitizers` スキルのスクリプトを呼ぶだけの入口 | 同上 |
| `scripts/traceability.sh` | テスト仕様書の行と `tests/` のテストの対応を検査する。`test-traceability` スキルのスクリプトを呼ぶだけの入口 | 同上 |

### tools/

**役割**: 本プロジェクト固有の開発用の道具。テンプレートが配布する `scripts/` と `.claude/` には置かない。

| ファイル | 内容 | 手順の所有文書 |
|---------|------|--------------|
| `tools/release.sh` | リリースのタグを作り、`main` とタグを非公開リポジトリと公開リポジトリへ送る。引数はバージョン（`vX.Y.Z`） | [development-guidelines.md](development-guidelines.md)「リリース」 |
| `tools/fuzz/` | UDF 解析のファジングのハーネスと、シードを作るプログラム。ビルドと品質ゲートには組み込まない | [tools/fuzz/README.md](../../tools/fuzz/README.md) |

### .devcontainer/

**役割**: 開発環境の定義。VS Code がコンテナを起動するときに読む。

| ファイル | 内容 |
|---------|------|
| `.devcontainer/devcontainer.json` | ベースイメージ、`runArgs`、拡張機能、`postCreateCommand` |
| `.devcontainer/setup.sh` | コンテナ作成後に走る依存パッケージの導入 |
| `.devcontainer/seccomp-tsan.json` | ThreadSanitizer 用の seccomp プロファイル。生成物だがコミットする |
| `.devcontainer/make-seccomp-profile.sh` | 上記プロファイルの生成スクリプト |

`seccomp-tsan.json` をコミットするのは、コンテナの起動時にネットワーク取得が
走ると、オフラインで devcontainer を起動できなくなるためである。
生成スクリプトも併せて置くのは、上流の既定プロファイルを取り込み直す手順が
生成物の差分だけでは復元できないためである。

内容は Docker の既定 seccomp プロファイルへ、`personality(2)` に
`ADDR_NO_RANDOMIZE` を渡す呼び出しを許可する規則を 1 件だけ加えたものである。
理由は [architecture.md](architecture.md) A-20 を参照。

### .github/

**役割**: 非公開リポジトリの PR で動く GitHub Actions のワークフローと、ワークフローから呼ぶスクリプト。

| ファイル | 内容 |
|---------|------|
| `.github/workflows/publication-check.yml` | `develop` と `main` を統合先とする PR で、公開してよい内容かを検査する（[development-guidelines.md](development-guidelines.md)「ブランチ戦略」） |
| `.github/scripts/publication_check.py` | 上記の検査の本体。PR を作る前にローカルでも実行できる |
| `.github/publication-check-allow.txt` | 上記の検査の誤検知を除外する。1 行に検査の種類とパスの glob を書く。除外が無ければ置かない |

---

### 生成物と git 管理外のディレクトリ

| パス | 扱い |
|------|------|
| `build/` `build-release/` | プリセットごとのビルドディレクトリ。すべて gitignore する |
| `build-tidy/` | clang-tidy をビルドに統合した静的解析用のビルドディレクトリ。プリセットではなく `static-analysis` スキルのスクリプトが生成する。gitignore する |
| `build-coverage/` | 構造カバレッジ計測用のビルドディレクトリ。プリセットではなく `structural-coverage` スキルのスクリプトが生成する。gitignore する |
| `build-sanitize-asan/` `build-sanitize-tsan/` | sanitizer 実行用のビルドディレクトリ。プリセットではなく `sanitizers` スキルのスクリプトが生成する。gitignore する |
| `compile_commands.json` | `CMAKE_EXPORT_COMPILE_COMMANDS` の出力。ルートへのシンボリックリンクを許容し、gitignore する |
| `*.profraw` `*.profdata` `coverage_html/` | カバレッジ計測の中間・最終生成物 |
| `.cache/` | ビルド・テストツールのキャッシュ（clang-tidy / clangd / E2Eテストイメージ等）。`.cache/e2e-images/` にはE2Eテストが生成する仮想ディスクイメージをキャッシュする（`tests/support/e2e/cached_image.hpp`。生成条件（分岐数・階層数などのrevision）ごとに別名`<name>.<revision>.img`で置き、条件が変われば自動で作り直す。E2Eテストの呼び出し元は、revisionに生成パラメータに加え、生成器（`tests/support/image/`）の出力書式そのものを表す`image::kGeneratorFormatVersion`（`image_builder.hpp`）を含める。これにより、生成器を変更した人が`kGeneratorFormatVersion`を上げれば、生成パラメータが同じでもキャッシュ名が変わり、古いイメージは再利用されない。値の更新漏れを検出する仕組みは無い。古いrevisionのファイルは書き出し時に削除される） |
| `unversioned/` | コミットしたくない任意のファイル（外部資料・個人の作業用ファイルなど）。gitignore 対象。**`docs/design/` からここへのパスを書いてはならない** |

---

## ファイル配置規則

### ソースファイル

| 種別 | 配置先 | 命名 | 例 |
|------|--------|------|-----|
| ヘッダ | `include/rurifs/<layer>/` | `snake_case.hpp` | `volume_probe.hpp` |
| 実装 | `src/<layer>/` | `snake_case.cpp` | `volume_probe.cpp` |
| 非公開ヘッダ | `src/<layer>/` | `snake_case.hpp` | `descriptor_layout.hpp` |
| `main` | `src/<layer>/` | `main.cpp` | `src/dump/main.cpp`、`src/fuse/main.cpp` |

**1 ファイル 1 主要クラス**を原則とする。ただし密結合した小さな型
（`DescriptorFactory` と `Descriptor` 階層、`Logger` と `Sink` など）は 1 ファイルにまとめてよい。
ファイル名は主要クラス名を snake_case にしたものとする。

ファイルが 500 行を超えたら責務の分割を検討する。関数の複雑さは認知的複雑度 15 が
ビルドで強制するが（[architecture.md](architecture.md)）、ファイル単位の目安は本書が持つ。

### テストファイル

| 種別 | 配置先 | 命名 | 例 |
|------|--------|------|-----|
| ユニットテスト | `tests/unit/<layer>/` | `<対象>_test.cpp` | `tests/unit/udf/volume_probe_test.cpp` |
| 統合テスト | `tests/integration/<機能>/` | `<シナリオ>_test.cpp` | `tests/integration/dump/format_test.cpp` |
| E2E テスト | `tests/e2e/` | `<シナリオ>_test.cpp` | `tests/e2e/mount_and_read_test.cpp` |
| テスト支援 | `tests/support/<用途>/` | `snake_case.hpp` / `.cpp` | `tests/support/image/image_builder.hpp` |

**ユニットテストは対象ごとに `<対象>_test.cpp` を置く**。例えば `src/udf/volume_probe.cpp` に対して
`tests/unit/udf/volume_probe_test.cpp` を置く。構造カバレッジ 100% が必達要件であり、
どのファイルが未検証かをディレクトリ構造の差分で発見できるようにするためである。
同じ名前のテストを置かないのは、次の 2 つに限る。

- 別の対象のテストと一緒に確かめるもの。[test-specification.md](test-specification.md)「番号体系」の表の対象の欄に、ファイル名を書く
- 実行バイナリにだけリンクする翻訳単位（`main.cpp` と、`make_device_opener()` のテスト用でない定義）。E2E テストで確かめる

1 つのクラスのテストが大きくなったときは、観点で `<対象>_<観点>_test.cpp` に分けてよい。
分けたファイルも、対象と同じ `tests/unit/` のサブディレクトリに置く。

**死亡テストの区分は廃止した**（[architecture.md](architecture.md) A-22）。
事前条件を持つ API を作らなくなり、検証する対象が無くなったためである。
`*_death_test.cpp` と、死亡テストの子プロセスからカバレッジのプロファイルを
書き出していた `tests/unit/death_test_profile.cpp` は削除した。
誤った呼び方が書けるかどうかは、型を定義したモジュールの実装ファイル（`src/`）で
`static_assert` によりコンパイル時に確かめる（[development-guidelines.md](development-guidelines.md)
「型の制約は `static_assert` で表明する」）。

### 設定ファイル

| 種別 | 配置先 | 名前 |
|------|--------|------|
| ビルド定義 | ルート / `src/` / `tests/` / `tests/unit/` / `tests/integration/` / `tests/e2e/` の 6 箇所のみ | `CMakeLists.txt` |
| ビルド構成 | ルート | `CMakePresets.json` |
| CMake モジュール・スクリプト | `cmake/` | `PascalCase.cmake` |
| 静的解析 | ルートと、検査を外すディレクトリ（一覧は [architecture.md](architecture.md)「ディレクトリ単位の無効化」） | `.clang-tidy` |
| コード整形 | ルート | `.clang-format` |
| コミット前・push 前フック | ルート | `.pre-commit-config.yaml` |
| エディタ | `.vscode/` | `settings.json`（`build/` の `compile_commands.json` を参照させる） |

**`CMakeLists.txt` を限られた箇所に置く理由**: ターゲットとディレクトリが 1 対 1 でないためである。
`rurifs_core` は `src/fs/` `src/udf/` `src/block/` `src/device/` の 4 ディレクトリにまたがる
（[architecture.md](architecture.md) 「ターゲット定義」）。ディレクトリごとに `CMakeLists.txt` を置くと、
1 つのターゲットの定義が 4 ファイルに分散して追えなくなる。

**`tests/unit/` と `tests/integration/` が例外である理由**: `structural-coverage` スキルが
単体テストのバイナリを `<build>/tests/unit/` 直下の `*_test` という名前で探す。この配置は
スキルの探索規則が決めるものであり、`tests/CMakeLists.txt` から
`add_subdirectory(unit)` で委譲しないと成立しない（[architecture.md](architecture.md) A-16）。
統合テストのバイナリを同じ場所へ出すと、単体テストからは到達しない分岐が測定上は
覆われたことになってしまうため、`tests/integration/CMakeLists.txt` を分けて
`<build>/tests/integration/` へ出す。どちらも「ターゲットが 1 ディレクトリに収まっている」
ケースであり、定義が分散する問題は起きない。

**ソースファイルの列挙に `file(GLOB)` を使わない**。ファイルを追加しても再構成が走らず、
ビルドが通ってしまう。ソースは明示的に列挙する。

**`src/device/` と `src/common/` に `.clang-tidy` を置く理由**: POSIX の `::open` / `::ioctl`（`src/device/`）と
`syslog(3)`（`src/common/`）は可変長引数として宣言されており、`cppcoreguidelines-pro-type-vararg` がこれらの呼び出しを警告する。
`WarningsAsErrors: '*'` と ADR A-9（`// NOLINT` 禁止）により、抑制する手段は
ディレクトリ単位の設定しかない。同ファイルは `InheritParentConfig: true` と
当該チェックの無効化だけを書き、ルートの設定には触れない
（`src/udf/` や `src/dump/` では検査が生きたままになる）。
**可変長引数の関数を呼んでよいのは `posix_system_calls.cpp` と `SyslogSink` の書き手だけ**であり、
これは機械で強制できないため設定ファイル自身のコメントに書き、レビュー観点として残す。

本書が定めるのは**どこに置くか**までである。各ファイルで**何を外しているか**の一覧は
[architecture.md](architecture.md)「ディレクトリ単位の無効化」にある。

---

## 命名規則

> 型・関数・変数など**識別子**の命名規約は [development-guidelines.md](development-guidelines.md)
> が定める。本書はファイルとディレクトリの名前のみを扱う。

### ディレクトリ名

- **レイヤーディレクトリ**: レイヤー名の短縮形、snake_case、単数形
  （`fuse/` `fs/` `udf/` `block/` `device/` `common/` `dump/` `format/` `umount/`）
- 一般的なガイドは複数形を推奨するが、本プロジェクトは**レイヤー名をそのまま使う**。
  `fs/` に対して `fss/` のようなディレクトリ名を作らない
- **機能ディレクトリ**（`tests/integration/` 配下など）: snake_case（`dump/`）

### ファイル名

- ヘッダ / 実装: `snake_case.hpp` / `snake_case.cpp`。拡張子は `.hpp` / `.cpp` に統一し、
  `.h` / `.cc` / `.cxx` を使わない
- テスト: `<対象>_test.cpp`（観点で分けたものは `<対象>_<観点>_test.cpp`）
- CMake モジュール: `PascalCase.cmake`（CMake 組み込みモジュールの慣習に合わせる）
- スクリプト: `snake_case.sh`

---

## クラスとファイルの対応

機能設計書が定義したクラスの配置先。新規クラスを追加するときは、この表に行を足す。

### src/common/ ・ include/rurifs/common/

| ファイル | 内容 |
|---------|------|
| `checksum.hpp` / `.cpp` | `Crc32c` / `crc32c()` / `crc64()`（ホスト側ジャーナルの検査値） |
| `types.hpp` / `.cpp` | `Lba` `Ino` `LogicalBlockAddress` `PhysicalExtent` `FileExtent` `EntityId` `Timestamp` `RawExtendedAttribute` `ExtendedAttributeSpaces` などの基本型 |
| `result.hpp` / `.cpp` | `Result<T>` / `Result<void>`。`.cpp` は右辺値修飾オーバーロードが呼べないことと `Error` のムーブ構築が `noexcept` であることを表明する `static_assert`、およびその検証用コンセプトだけを持ち、関数を持たない |
| `error.hpp` / `.cpp` | `ErrorCode` / `Error` |
| `parse_failure.hpp` / `.cpp` | `ParseFailure` / `ParseFailureLog` / `FailureAction` |
| `logger.hpp` / `.cpp` | `Logger` / `Sink` 階層 |
| `statistics.hpp` / `.cpp` | `Statistics` / `StatisticsView` |
| `file_mode.hpp` / `.cpp` | `inode_mode_of()`（File Type と Permissions から `st_mode` を組み立てる） / `udf_permissions_of()`（`st_mode` から Permissions を組み立てる） |
| `version.hpp` / `.cpp` | `kVersion`（`--version` で出す版の文字列） |
| `mount_table.hpp` / `.cpp` | `MountEntry` / `parse_mount_table()` / `read_mount_table()` / `mount_at()`（今のマウントの一覧） |
| `unmount_report.hpp` / `.cpp` | `UnmountOutcome` / `message_of()` / `new_mount_source()` / `unmount_endpoint_name()`（アンマウントの結果の文と、取り付け元・接続口の名前） |
| `socket_calls.hpp` / `posix_socket_calls.cpp` | `SocketCalls`（UNIX ソケットの操作の抽象） / `PosixSocketCalls` / `ScopedFd` / `PeerProcess` |

### src/device/ ・ include/rurifs/device/

| ファイル | 内容 |
|---------|------|
| `optical_device.hpp` / `.cpp` | `OpticalDevice`（抽象インターフェース） / `CommandOutcome` / `DeviceCapabilities` と、SCSI の多バイト整数を読み書きする関数 |
| `scsi_optical_device.hpp` / `.cpp` | `ioctl(SG_IO)` による実ドライブ実装 |
| `device_opener.hpp` / `.cpp` | `DeviceOpener`（抽象） / `ScsiDeviceOpener` と、`make_device_opener()` の宣言 |
| `make_device_opener.cpp` | `make_device_opener()` のテスト用でない定義（`ScsiDeviceOpener` を返す）。どのライブラリにも入れず、テスト用でない 3 つの実行バイナリにだけリンクする |
| `device_io_lock.hpp` / `.cpp` | `DeviceIoLock` / `DeviceSession` |
| `unit_attention_budget.hpp` / `.cpp` | `UnitAttentionBudget` |
| `ready_waiter.hpp` / `.cpp` | `ReadyWaiter` / `WaitClock`（レディ待ち。F-17） |
| `system_calls.hpp` / `posix_system_calls.cpp` | `SystemCalls`（`open` / `close` / `ioctl` / `stat` の抽象）と POSIX 実装。テストから差し替える |
| `file_calls.hpp` | `FileCalls` / `PosixFileCalls` / `FileStatus`（ホストのファイル操作の抽象。POSIX 実装は `posix_system_calls.cpp` に置く） |
| `media_info.hpp` / `.cpp` | `MediaInfo` / `MediaType` / `DiscStatus` と、その文字列化。Current Profile の対応表もここが持つ |
| `media_probe.hpp` / `.cpp` | `identify_media` / `identify_profile` / `count_free_blocks`（ドライブにメディアの情報と空きを問い合わせる非メンバ関数） |
| `medium_watch.hpp` / `.cpp` | `MediumWatch`（イジェクト抑止の状態とメディア交換の検出） |
| `recovered_blocks.hpp` / `.cpp` | `RecoveredBlocks` / `RecoveredBlock`（異常終了のときにメタデータの上書きの途中だった ECC ブロックの中身を、ディスクに書くまで持つ） |
| `cached_writes.hpp` / `.cpp` | `CachedWrites`（記録されたことを確かめていない書き込みの状態） |
| `sense_data.hpp` / `.cpp` | `SenseData` |

### src/virtual_disc/ ・ include/rurifs/virtual_disc/

ライブラリ `rurifs_virtual_disc`。ユニット・統合テストの実行バイナリと、テスト用のプログラムがリンクする。テスト用でないプログラムはリンクしない（[architecture.md](architecture.md) A-25）。

| ファイル | 内容 |
|---------|------|
| `image_optical_device.hpp` / `.cpp` | 仮想ディスクイメージ実装。エラー注入 (F-06) と、記録・物理フォーマットの模擬を持つ |
| `image_buffer.hpp` / `.cpp` | `ImageBuffer`（仮想ディスクのイメージの入れ物。匿名の `mmap` で確保する） |
| `drive_write_buffer.hpp` / `.cpp` | `DriveWriteBuffer` / `BufferedExtent`（仮想ディスクが模擬するドライブの内蔵バッファ） |
| `drive_formatter.hpp` / `.cpp` | `DriveFormatter` / `FormatPoll`（仮想ディスクが模擬する物理フォーマットの進み方） |
| `media_state_file.hpp` / `.cpp` | 仮想ディスクの状態のファイルの書式（`format_media_state()` / `parse_media_state()`） |
| `image_file.hpp` / `.cpp` | 仮想ディスクのイメージファイルを読む・開く・記録を書き戻す（`load_image_file()` / `open_image_device()` / `ImageFileWriter`） |
| `image_device_opener.hpp` / `.cpp` | `ImageDeviceOpener`（仮想ディスクのイメージファイルを開く `DeviceOpener`） |
| `make_device_opener.cpp` | `make_device_opener()` のテスト用の定義（`ImageDeviceOpener` を返す） |

### src/block/ ・ include/rurifs/block/

| ファイル | 内容 |
|---------|------|
| `block_cache.hpp` / `.cpp` | `BlockCache` |
| `block_read_outcome.hpp` | `BlockReadOutcome`（ヘッダのみ。実装を持たない） |
| `chunk.hpp` / `.cpp` | `Chunk` / `ChunkSize` / `TransferUnit` |
| `metadata_prefetcher.hpp` / `.cpp` | `MetadataPrefetcher` / `ChunkStore` |
| `read_order.hpp` / `.cpp` | `ReadOrder` / `ReadOrder::Turn` |
| `recorded_range_map.hpp` / `.cpp` | `RecordedRangeMap` / `RecordedTrack` |
| `retrying_block_reader.hpp` / `.cpp` | `RetryingBlockReader` |

### src/udf/ ・ include/rurifs/udf/

| ファイル | 内容 |
|---------|------|
| `volume_probe.hpp` / `.cpp` | `VolumeProbe` / `VolumeLayout` / `VolumeAcceptance` |
| `descriptor.hpp` / `.cpp` | `DescriptorFactory` / `Descriptor` 階層 / `DescriptorTag` |
| `descriptor_writer.hpp` / `.cpp` | `DescriptorWriter`（ボリューム構造とファイル構造の descriptor を値からバイト列へ書き出す） |
| `disc_layout.hpp` / `.cpp` | `DiscLayout` / `compute_disc_layout()` / `data_start_block_of()`（BD-R / BD-RE の配置の計算） |
| `format_image.hpp` / `.cpp` | `FormatRegion` / `FormatIdentity` / `build_format_regions()`（論理フォーマットで記録するバイト列の組み立て） |
| `logical_formatter.hpp` / `.cpp` | `LogicalFormatter`（論理フォーマットの記録） |
| `byte_reader.hpp` / `.cpp` | `ByteReader` |
| `partition_mapper.hpp` / `.cpp` | `PartitionMapper` / `MetadataPartition` |
| `directory_tree_builder.hpp` / `.cpp` | `DirectoryTreeBuilder` |
| `allocation_descriptor_reader.hpp` / `.cpp` | `AllocationDescriptorReader` / `IcbEntry` |
| `icb_reader.hpp` / `.cpp` | `read_icb_descriptor()` / `icb_fields_of()`（File Entry / Extended File Entry の共通の読み出し）、`to_time_point()`（日時の UTC への変換） |
| `extended_attribute.hpp` / `.cpp` | `ExtendedAttributeParser`（Extended Attributes Space のバイト列を属性の列へ解く） |
| `extended_attribute_reader.hpp` / `.cpp` | `ExtendedAttributeReader`（2 つの Extended Attributes Space を読む） |
| `xattr_mapper.hpp` / `.cpp` | `XattrMapper`（`RawExtendedAttribute` を `XattrEntry` へ写す） |
| `xattr_space.hpp` / `.cpp` | `with_xattr()` / `new_xattr_spaces()` / `encode_xattr_attribute()` / `stamp_attribute_header()` / `attribute_icb_entry()` / `AttributePiece`（Extended Attributes Space の組み直しと Extended Attribute ICB の Extended File Entry） |
| `free_space.hpp` / `.cpp` | `FreeSpaceMap` / `FreeSpace` / `FreeSpaceSpan` / `GapUsage` / `PartialEccBlock` / `BlockBits` / `take_blocks()` / `write_once_free_space_of()` / `metadata_last_lba_of()` / `first_free_run()` / `rewrite_runs()`（partition の空き領域を ECC ブロック単位で割り当てる） |
| `block_placer.hpp` / `.cpp` | `BlockPlacer` / `FreshRanges` / `FreshSource` / `PlacementSpace` / `PlacedSpot` / `EccBatch` / `write_order()`（使っている ECC ブロックの空いたブロックから新しいメタデータの置き場所を選び、全体が空いた ECC ブロックをどこから使うかを決める） |
| `track_space.hpp` / `.cpp` | `TrackSpace` / `TrackRun` / `TrackRole`（BD-R のトラックごとの NWA と空きを持ち、追記の書き先を返してトラックを分割する） |
| `block_set.hpp` / `.cpp` | `BlockRange` / `BlockSet`（partition の中のブロックの集合） |
| `reclaim_candidates.hpp` / `.cpp` | `BlockCandidates` / `CandidateSet` / `RecordedBitmap` / `BitmapChange` / `ReferenceFilter`（空きに戻す候補） |
| `overwrite_observer.hpp` | `OverwriteObserver` / `EccImage`（ヘッダのみ。メタデータの上書きをホスト側ジャーナルへ知らせる） |
| `journal_key.hpp` / `.cpp` | `MetadataEntries` / `metadata_entries_of()` と、識別鍵を作る・符号化する・探す・読む関数（`JournalKey` の型は `common/types.hpp`） |
| `metadata_committer.hpp` / `.cpp` | `MetadataCommitter` / `CommitRequest` / `CommitTargets` / `DataArea` / `commit_targets_of()` / `write_once_targets_of()` / `bitmap_areas_of()`（メタデータの変更を BD-R / BD-RE へ記録する） |
| `metadata_reads.hpp` / `.cpp` | `MetadataReads`（記録の前に読むメタデータを、位置の順にまとめて読む） |
| `free_space_reader.hpp` / `.cpp` | `FreeSpaceReader`（Unallocated Space Bitmap と Metadata Bitmap File を読む） |
| `format_support.hpp` / `.cpp` | `FormatSupport` / `classify_format()`（F-04 の対応範囲の判定）、`WriteSupport` / `classify_write_support()`（`-o ro` でないマウントで、rurifs が記録できるかの判定） |
| `pathname.hpp` / `.cpp` | `decode_pathname()`（Path Component の列を `/` 区切りの経路へ復元する） |
| `crc_ccitt.hpp` / `.cpp` | `crc_ccitt` |
| `osta_compressed_unicode.hpp` / `.cpp` | `OstaCompressedUnicode` |
| `tree_build_pipeline.hpp` / `.cpp` | `TreeBuildPipeline` / `TreeBuildConfig` / `TreeBuildStage` / `TreeBuildFailure` / `TreeBuildWiring` / `TreeStartAcceptance`（`MountLifecycle`と`DumpCli`が共有するツリー構築の部品の組み立てと、読むセッションを選ぶ検査） |

### src/fs/ ・ include/rurifs/fs/

| ファイル | 内容 |
|---------|------|
| `file_system.hpp` / `.cpp` | `FileSystem` / `Segment` / `DirSpan` / `FsStat` |
| `metadata_tree.hpp` / `.cpp` | `MetadataTree` / `Node` / `InodeAttr` / `DirEntry` / `DirectoryName` / `FileContent` / `Snapshot` / `SnapshotSource` |
| `inode_allocator.hpp` | `InodeAllocator`（ヘッダのみ。`.cpp` を持たない） |
| `request_context.hpp` | `RequestContext`（ヘッダのみ。要求元の資格情報とログの受け渡し） |
| `xattr_view.hpp` / `.cpp` | `XattrView` / `collect_xattrs()` |
| `xattr_editor.hpp` / `.cpp` | `XattrEditor` / `XattrSetMode` / `attribute_room()`（`setxattr`・`removexattr`を RAM 上のバージョンに反映する） |
| `posix_acl.hpp` / `.cpp` | `AclEntry` と、POSIX ACL の xattr の値を解き許可ビットと対応させる関数 |
| `attr_policy.hpp` / `.cpp` | `AttrPolicy` |
| `read_ahead.hpp` / `.cpp` | `ReadAhead` / `ReadAheadRange` |
| `dirty_layer.hpp` / `.cpp` | `DirtyLayer`（書き込んだ内容を、ディスクへ書き出すまで RAM に持つ dirty 層） |
| `tree_writer.hpp` / `.cpp` | `TreeWriter` / `EditGuard` / `Recording` / `NamespaceChange` / `EntryEdit` / `RecordOutcome` / `UnrecordedLoad`（メタデータツリーの公開済みのバージョンのうち、まだ記録していない変更を記録する。編集のロック） |
| `space_account.hpp` / `.cpp` | `SpaceAccount` / `PlacedReservation`（使える空きを、メモリの上の値だけで数える） |
| `flusher.hpp` / `.cpp` | `Flusher`（dirty 層の内容をディスクへ書き出す） |
| `flush_plan.hpp` / `.cpp` | `FlushTrigger` / `SpaceNeed` / `FlushRange` / `PlannedRange` / `DataPlacement` / `TailSlot` / `FilePlan` / `EccDemand` と、書き出す範囲とエクステントの列を決める関数 |
| `flush_failures.hpp` / `.cpp` | `FlushFailures`（書き出しに失敗した後に、書き直す・待つ・断るを決める状態） |
| `commit_load.hpp` / `.cpp` | `CommitLoad` / `WriteLimits` / `CommitWrites` / `changed_list_blocks()`（選んだ変更を 1 回で記録するときの `WRITE(12)` の数を数える） |
| `flush_selection.hpp` / `.cpp` | 書き出しの契機・眠る期限・書くファイル・記録する `NamespaceChange` を、写した状態から決める関数 |
| `attr_change.hpp` | `AttrChange` / `FallocateMode`（`FileEditor` とホスト側ジャーナルのレコードが使う） |
| `file_editor.hpp` / `.cpp` | `FileEditor`（`setattr` と `fallocate(2)` を RAM 上のバージョンと dirty 層に反映する） |
| `extent_edit.hpp` / `.cpp` | `ByteRange` と、エクステントの列を編集し、調べる関数 |
| `namespace_editor.hpp` / `.cpp` | `NamespaceEditor` / `NewOwner` / `RenameMode`（名前空間の操作を RAM 上のバージョンに反映する） |
| `journal_format.hpp` / `.cpp` | ジャーナルのレコードの値型と、`.seg` との変換。`EncodedRecord`（ファイルに書く 1 件を、部分の並びで持つ） |
| `disc_state.hpp` / `.cpp` | `DiscStateSource` と、ディスクの照合の状態を取る・差し替える・比べる関数 |
| `journal_store.hpp` / `.cpp` | `JournalStore`（ジャーナルのファイルの作成・読み書き・削除） |
| `journal_sink.hpp` | `JournalSink`（ヘッダのみ） |
| `journal.hpp` / `.cpp` | `Journal` / `KeyRecorder` |
| `journal_recovery.hpp` / `.cpp` | `RecoveryResult` / `recover_journal()` |
| `replay_selection.hpp` / `.cpp` | `select_replayed()` / `ReplacedParts`（ジャーナルから戻すレコードと、後のレコードで無くなる部分） |
| `journal_replayer.hpp` / `.cpp` | `JournalReplayer` / `ReplayOutcome` |
| `unrecorded_check.hpp` / `.cpp` | `refers_to_unrecorded()` / `find_files_referencing_unrecorded()` / `report_files_referencing_unrecorded()` / `UnrecordedFiles`（記録済み範囲の外を指すファイルの判定と、マウント時の一括検証。F-19） |

### src/fuse/ ・ include/rurifs/fuse/

| ファイル | 内容 |
|---------|------|
| `main.cpp` | `rurifs` の `main`。`fuse_lowlevel_ops` に登録する関数（`on_xxx`）・`operations()`・`LibfuseReplySink`・セッション駆動ロジック（ヘッダなし。`fuse_req_t` を実体化するコードはここに閉じる） |
| `fuse_adapter.hpp` / `.cpp` | `FuseAdapter`（`do_xxx` ハンドラの本体）/ `ReplySink`（抽象）/ `Caller` / `parse_cap_sys_admin()` / `negotiate_want()` / `configure_connection()` |
| `errno_map.hpp` / `.cpp` | `ErrorCode` → errno のマッピング。**`ErrorCode` から errno への変換を書いてよい唯一の場所**（デバイスレイヤー・共通基盤の `PosixSocketCalls`・`rurifs-umount` 専用コードが `<errno.h>` に依存する理由は対象外。architecture.md「errno への変換責務」節を参照） |
| `mount_options.hpp` / `.cpp` | `MountOptions`（`-o` の解析・既定値・`--help`・`--version`・`build_fuse_args()`） |
| `mount_lifecycle.hpp` / `.cpp` | `MountLifecycle` / `FileSystemHandle` / `MountState` / `KernelCacheNotifier` |
| `mount_diagnostics.hpp` / `.cpp` | `describe_mount_failure()`（マウント失敗時の stderr メッセージ。F-14） |
| `unmount_endpoint.hpp` / `.cpp` | `UnmountEndpoint` / `open_unmount_endpoint()` / `unmount_outcome_of()`（アンマウントの結果を `rurifs-umount` へ知らせる接続口） |
| `mount_journal.hpp` / `.cpp` | `PreparedJournal` / `JournalAttempt` / `recover_leftover_journal()` / `settle_journal()` / `has_journal_to_apply()` / `warn_leftover_journal()` / `attach_journal_to()` / `start_journal()` / `journal_not_applied()` / `disc_not_recovered()`（残っていたジャーナルを当て、続けて使うジャーナルを決めて始める） |

### src/dump/ ・ include/rurifs/dump/

| ファイル | 内容 |
|---------|------|
| `main.cpp` | `rurifs-dump` の `main`。`DumpCli` を呼ぶだけの薄いラッパー（ヘッダなし） |
| `dump_cli.hpp` / `.cpp` | `DumpCli` / `ParsedCommand` |
| `reporter.hpp` / `.cpp` | `Reporter`（抽象） / `DumpOptions` / `DumpResult` / `CapacityStats` / `Section` / `Format` |
| `text_reporter.hpp` / `.cpp` | `TextReporter` |
| `json_reporter.hpp` / `.cpp` | `JsonReporter` |
| `json_writer.hpp` / `.cpp` | `JsonWriter` |
| `descriptor_layout.hpp` / `.cpp` | `annotate_block()`（`--hexdump --annotate` が、ブロックの中の descriptor をフィールドごとに解釈する） |
| `journal_report.hpp` / `.cpp` | `report_journal()`（`--journal=` のレコードの一覧の出力） |
| `capacity.hpp` / `.cpp` | `compute_capacity()`（BD-R の容量の消費を、ツリーと記録済み範囲から求める） |
| `tree_view.hpp` / `.cpp` | `TreeView` / `build_tree_view()`（`MetadataTree` を表示用ツリーへ写す） / `build_xattr_target()` / `build_xattr_dump()` |

### src/format/ ・ include/rurifs/format/

| ファイル | 内容 |
|---------|------|
| `main.cpp` | `rurifs-format` の `main`。`FormatCli` を呼ぶだけの薄いラッパー（ヘッダなし） |
| `format_cli.hpp` / `.cpp` | `FormatCli` / `FormatOptions` / `ParsedFormatCommand` |
| `disc_formatter.hpp` / `.cpp` | `DiscFormatter`（判定と段階の実行） |
| `format_progress.hpp` / `.cpp` | `FormatProgress`（段階と進捗の表示） |

### src/umount/ ・ include/rurifs/umount/

| ファイル | 内容 |
|---------|------|
| `main.cpp` | `rurifs-umount` の `main`。`UmountCli` を呼ぶだけの薄いラッパー（ヘッダなし） |
| `umount_cli.hpp` / `.cpp` | `UmountCli` / `ParsedUmountCommand` |
| `umount_calls.hpp` / `posix_umount_calls.cpp` | `UmountCalls`（アンマウントに使うシステムコールの抽象） / `PosixUmountCalls` |

---

## スケーリング戦略

### 新しいクラスを追加するとき

クラスは本書から生まれない。**[functional-design.md](functional-design.md) が定義したクラスを、本書が配置する**という順序を守る。

1. [functional-design.md](functional-design.md) にそのクラスの責務とインターフェースを定義する。
   **ここに載っていないクラスを実装から作り始めない**
2. どのレイヤーに属するかを [architecture.md](architecture.md) の責務表で決める。
   既存レイヤーのどれにも収まらない場合は、配置を決める前に同書のレイヤー構成を見直す
3. `include/rurifs/<layer>/` と `src/<layer>/` に同名のファイルを作る
4. `tests/unit/<layer>/` に `<対象>_test.cpp` を作る
5. `src/CMakeLists.txt` と `tests/CMakeLists.txt` のソース列挙に追加する
6. 本書の「クラスとファイルの対応」に行を足す

手順 1・2 は「何を作るか」の決定であり、`/add-feature` の設計フェーズに属する。
手順 3 以降が本書の管轄である。

### ディレクトリが膨らんだとき

1 ディレクトリのファイル数が 10 を超え、かつ独立してテストできるまとまりがあれば、
レイヤー内にサブディレクトリを作る。レイヤーそのものを分割しない
（レイヤー構成の変更は [architecture.md](architecture.md) の改訂を伴う）。

```
src/udf/
├── volume_probe.cpp
└── descriptor/            # descriptor の種類が増えた場合のサブディレクトリ
    ├── file_entry.cpp
    └── extended_file_entry.cpp
```

サブディレクトリを作っても名前空間は `rurifs` のままとし、階層を深くしない。
ディレクトリは物理的な整理であり、名前空間はそれを写さない（前述「ディレクトリと名前空間の対応」）。

これは純粋に物理的な整理であり、クラスの責務もレイヤーも変わらないため、
[functional-design.md](functional-design.md) と [architecture.md](architecture.md) の改訂を伴わない。
本書の「クラスとファイルの対応」のパスだけを更新する。

**上記とは別に、`.clang-tidy` の抑制範囲を局所化する目的でサブディレクトリを作る場合がある。**
ファイル数が10を超えていなくても、ディレクトリ単位でしか指定できない `.clang-tidy` の抑制
（[architecture.md](architecture.md)「ディレクトリ単位の無効化」が定める唯一の緩和手段）を
1ファイルだけに閉じ込めたい場合が該当する。このケースは上記の物理的な整理とは異なり、
**[functional-design.md](functional-design.md) と [architecture.md](architecture.md) の
改訂を伴う**。前者にはその読み替え・処理がなぜ安全かという設計意図を、後者には
`.clang-tidy` の抑制表に新しいディレクトリの行を追加する。判断基準は「なぜ切り出すか」
であり、ファイル数の多寡ではない。
