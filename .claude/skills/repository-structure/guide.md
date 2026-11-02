# リポジトリ構造定義書作成ガイド

## 基本原則

### 1. 役割の明確化

各ディレクトリは単一の明確な役割を持つべきです。

**悪い例**:
```
src/
├── stuff/           # 曖昧
├── misc/            # 雑多
└── utils/           # 汎用的すぎる
```

**良い例**:
```
src/
├── commands/        # CLI コマンド実装
├── services/        # ビジネスロジック
├── repositories/    # データ永続化
└── validators/      # 入力検証
```

### 2. レイヤー分離の徹底

アーキテクチャのレイヤー構造をディレクトリ構造に反映させます:

```
include/
├── ui/              # UIレイヤー (公開インターフェース)
├── services/        # サービスレイヤー
└── domain/          # ドメインレイヤー

src/
├── ui/              # UIレイヤー実装
│   └── commands/    # CLI コマンド
├── services/        # サービスレイヤー実装
└── repositories/    # データレイヤー実装
```

### 3. 技術要素ベースの分割(基本)

関連する技術要素ごとにディレクトリを分割します:

**基本構造**:
```
src/
├── commands/        # CLI コマンド
├── services/        # ビジネスロジック
├── repositories/    # データ永続化
└── domain/          # エンティティ・型定義
```

**レイヤー構造との対応**:
```
CLI/UIレイヤー      → commands/, ui/
サービスレイヤー    → services/
データレイヤー      → repositories/, storage/
ドメインレイヤー    → domain/
```

### 4. ヘッダ / 実装の分離

C++ では公開 API (ヘッダ) と実装ファイルを分離します:

```
include/             # 外部に公開するヘッダ (公開 API)
│   └── services/
│       └── task_manager.hpp
src/                 # 実装ファイルと非公開ヘッダ
│   └── services/
│       └── task_manager.cpp
```

**理由**:
- `include/` をインクルードパスに加えるだけで依存できる
- 実装の詳細を隠蔽できる
- ビルド時間の短縮 (プリコンパイルヘッダとの相性)

## ディレクトリ構造の設計

### ヘッダ / 実装の対応

```
# 悪い例: 全て src/ に混在
src/
├── task_manager.hpp
├── task_manager.cpp
├── file_storage.hpp
└── file_storage.cpp

# 良い例: 公開 API を include/ に分離
include/
├── services/
│   └── task_manager.hpp   # 公開インターフェース
└── domain/
    └── task.hpp            # 公開エンティティ
src/
├── services/
│   └── task_manager.cpp   # 実装
└── repositories/
    └── file_storage.cpp   # 非公開実装
```

### テストディレクトリの配置

**推奨構造 (Google Test)**:
```
project/
├── include/
│   └── services/
│       └── task_manager.hpp
├── src/
│   └── services/
│       └── task_manager.cpp
└── tests/
    ├── unit/
    │   └── services/
    │       └── task_manager_test.cpp
    ├── integration/
    └── e2e/
```

**理由**:
- テストコードが本番コードと分離
- CMake で `add_subdirectory(tests)` として独立管理できる
- テストタイプごとに整理可能

## 命名規則のベストプラクティス

### ディレクトリ名の原則

**1. 複数形を使う (レイヤーディレクトリ)**
```
✅ services/
✅ repositories/
✅ commands/

❌ service/
❌ repository/
❌ command/
```

理由: 複数のファイルを格納するため

**2. snake_case を使う**
```
✅ task_management/
✅ user_authentication/

❌ TaskManagement/
❌ userAuthentication/
❌ task-management/
```

理由: C++ のファイル名規則 (snake_case) と統一する

**3. 具体的な名前を使う**
```
✅ validators/       # 入力検証
✅ parsers/          # データ解析
✅ repositories/     # データ永続化

❌ utils/            # 汎用的すぎる
❌ helpers/          # 曖昧
❌ common/           # 意味不明
```

### ファイル名の原則

**1. ヘッダ / 実装: snake_case**
```
# ヘッダ
task_manager.hpp
file_storage.hpp

# 実装
task_manager.cpp
file_storage.cpp
```

**2. テストファイル: `[対象]_test.cpp`**
```
task_manager_test.cpp
file_storage_test.cpp
```

**3. CMake モジュール: PascalCase**
```
cmake/
├── CompilerOptions.cmake
└── FindLibfoo.cmake
```

## スケーリング戦略

### 推奨構造

**標準パターン**:
```
include/
├── domain/
│   ├── task.hpp
│   └── user.hpp
└── services/
    ├── task_manager.hpp
    └── user_manager.hpp

src/
├── commands/
│   └── task_command.cpp
├── services/
│   ├── task_manager.cpp
│   └── user_manager.cpp
├── domain/
│   ├── task.cpp
│   └── user.cpp
└── repositories/
    └── file_storage.cpp
```

**理由**:
- レイヤーごとに責務が明確
- CMake の `target_include_directories` でレイヤーを制御しやすい
- チーム開発で統一しやすい

### モジュール分離のタイミング

**分離を検討する兆候**:
1. ディレクトリ内のファイル数が10個以上
2. 関連する機能がまとまっている
3. 独立してテスト可能
4. 他の機能への依存が少ない

**分離の手順**:
```
# Before: 全て services/ に配置
src/services/
├── task_manager.cpp
├── task_validator.cpp
├── task_notifier.cpp
├── user_manager.cpp
└── user_auth.cpp

# After: 機能ごとにサブディレクトリ
src/services/
├── tasks/
│   ├── task_manager.cpp
│   ├── task_validator.cpp
│   └── task_notifier.cpp
└── users/
    ├── user_manager.cpp
    └── user_auth.cpp
```

### ファイルサイズの管理

**ファイル分割の目安**:
- 1ファイル: 300行以下を推奨
- 300-500行: リファクタリングを検討
- 500行以上: 分割を強く推奨

**分割方法**:
```
# 悪い例: 1ファイルに全機能
# task_manager.cpp (800行)

# 良い例: 責務ごとに分割
# task_manager.cpp (200行)        - CRUD操作
# task_validator.cpp (150行)      - バリデーション
# task_notifier.cpp (100行)       - 通知処理
```

## 特殊ディレクトリ

### .steering/ (ステアリングファイル)

**役割**: 特定の開発作業における「今回何をするか」を定義

**構造**:
```
.steering/
└── [YYYYMMDD]-[task-name]/
    ├── requirements.md      # 今回の作業の要求内容
    ├── design.md            # 変更内容の設計
    └── tasklist.md          # タスクリスト
```

**命名規則**: `20250115-add-task-priority` 形式

### .claude/ (Claude Code設定)

**役割**: Claude Code設定とカスタマイズ

**構造**:
```
.claude/
├── skills/                  # タスクモード別スキル
└── agents/                  # サブエージェント定義
```

### cmake/ (CMake モジュール)

**役割**: CMake 共通設定・Find モジュール

**構造**:
```
cmake/
├── CompilerOptions.cmake    # コンパイルオプション共通設定
└── FindLibfoo.cmake         # Find モジュール
```

`cmake/` の中身はプロジェクト固有である。ターゲット名・警告方針・
インクルードパスがプロジェクトごとに違うため、テンプレートは
このディレクトリを空（`.gitkeep` のみ）で配布する。

**clang-tidy・カバレッジ計装・sanitizer の設定をここに置かない。** これらは
`static-analysis` / `structural-coverage` / `sanitizers` スキルのスクリプトが
CMake の組み込み変数（`CMAKE_CXX_CLANG_TIDY` / `CMAKE_CXX_FLAGS` /
`CMAKE_EXE_LINKER_FLAGS`）で直接指定する。
プロジェクト側の CMake コードに置くと、そのモジュールを持たないプロジェクトへ
`-DENABLE_...=ON` を渡しても CMake は「指定された変数が使われていない」と
警告するだけで終了コード 0 になり、検査されないまま合格扱いになる。

## 特殊なケースの対応

### 共有コードの配置

**shared/ ディレクトリ**:
```
include/
└── shared/
    └── errors.hpp           # 共通例外クラス

src/
└── shared/
    └── uuid.cpp             # 複数レイヤーで使うユーティリティ
```

**ルール**:
- 本当に複数のレイヤーで使われるもののみ
- 単一レイヤーでしか使わないものは含めない

### 設定ファイルの管理（該当する場合）

```
config/
├── default.hpp              # デフォルト設定定数
└── app_config.cpp           # 設定読み込みロジック
```

### スクリプトの管理

```
scripts/
├── format.sh                # clang-format 一括整形
├── lint.sh                  # clang-tidy (static-analysis スキル)
├── coverage.sh              # 構造カバレッジ (structural-coverage スキル)
└── sanitize.sh              # sanitizer (sanitizers スキル)
```

`scripts/` には、人間と CI が叩く安定した入口だけを置く。
入口は `.claude/skills/*/scripts/` を呼ぶだけにとどめ、ロジックを持たせない。
ロジックをここに書くと、スキル側と 2 か所に分かれて食い違う。

開発プロセスそのものを動かすスクリプトは `.claude/` 配下に置き、`scripts/` には出さない。

## ドキュメント配置

### ドキュメントの種類と配置先

**プロジェクトルート**:
- `README.md`: プロジェクト概要・ビルド手順
- `CONTRIBUTING.md`: 貢献ガイド
- `LICENSE`: ライセンス

**docs/ ディレクトリ**:
- `prd/product-requirements.md`: PRD
- 以下は `design/` に置く
- `functional-design.md`: 機能設計書
- `architecture.md`: アーキテクチャ設計書
- `repository-structure.md`: 本ドキュメント
- `development-guidelines.md`: 開発ガイドライン
- `glossary.md`: 用語集

**ソースコード内**:
- `//`コメントのみ。実装を読んだだけでは分からない内部処理のWHYに限る。
  公開API（関数・クラスが何をするか）の説明は書かない。それは`functional-design.md`
  側に書く（development-guidelines.md「コメント規約」参照）

## チェックリスト

- [ ] 各ディレクトリの役割が明確に定義されている
- [ ] `include/` と `src/` でヘッダ / 実装が分離されている
- [ ] レイヤー構造がディレクトリに反映されている
- [ ] 命名規則が一貫している (複数形・snake_case)
- [ ] テストコードの配置方針が決まっている (`_test.cpp`)
- [ ] スケーリング戦略が考慮されている
- [ ] 共有コードの配置ルールが定義されている
- [ ] CMake モジュールの管理方法が決まっている
- [ ] ドキュメントの配置場所が明確である
