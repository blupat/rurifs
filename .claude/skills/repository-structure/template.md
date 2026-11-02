# リポジトリ構造定義書 (Repository Structure Document)

## プロジェクト構造

```
project-root/
├── include/               # 公開ヘッダ (外部公開 API)
│   ├── [module1]/         # [説明]
│   └── [module2]/         # [説明]
├── src/                   # 実装ファイルと非公開ヘッダ
│   ├── [layer1]/          # [説明]
│   ├── [layer2]/          # [説明]
│   └── [layer3]/          # [説明]
├── tests/                 # テストコード (Google Test)
│   ├── unit/              # ユニットテスト
│   ├── integration/       # 統合テスト
│   └── e2e/               # E2Eテスト
├── docs/                  # プロジェクトドキュメント
├── cmake/                 # CMake モジュール (プロジェクト固有)
├── scripts/               # 品質ゲートの入口・開発環境の保守
├── CMakeLists.txt         # ビルド定義
├── .clang-format          # コードフォーマット設定
└── .clang-tidy            # 静的解析設定
```

## ディレクトリ詳細

### include/ (公開ヘッダディレクトリ)

外部に公開する API ヘッダを配置します。

#### [モジュール1]

**役割**: [説明]

**配置ファイル**:
- [ファイルパターン1]: [説明]
- [ファイルパターン2]: [説明]

**命名規則**:
- ファイル名: `snake_case.hpp`
- クラス名: `PascalCase`

**例**:
```
include/[module1]/
├── [example_class].hpp
└── [example_interface].hpp
```

### src/ (実装ファイルディレクトリ)

#### [ディレクトリ1]

**役割**: [説明]

**配置ファイル**:
- [ファイルパターン1]: [説明]
- [ファイルパターン2]: [説明]

**命名規則**:
- ファイル名: `snake_case.cpp`

**依存関係**:
- 依存可能: [ディレクトリ名]
- 依存禁止: [ディレクトリ名]

**例**:
```
src/[layer1]/
├── [example_class].cpp
└── [example_impl].cpp
```

#### [ディレクトリ2]

**役割**: [説明]

**配置ファイル**:
- [ファイルパターン1]: [説明]

**命名規則**:
- ファイル名: `snake_case.cpp`

**依存関係**:
- 依存可能: [ディレクトリ名]
- 依存禁止: [ディレクトリ名]

### tests/ (テストディレクトリ)

#### unit/

**役割**: ユニットテストの配置

**構造**:
```
tests/unit/
└── [layer]/               # src/ と同じ構造
    └── [filename]_test.cpp
```

**命名規則**:
- パターン: `[テスト対象ファイル名]_test.cpp`
- 例: `task_manager.cpp` → `task_manager_test.cpp`

#### integration/

**役割**: 統合テストの配置

**構造**:
```
tests/integration/
└── [feature]/             # 機能単位でディレクトリ分割
    └── [scenario]_test.cpp
```

#### e2e/

**役割**: E2Eテストの配置

**構造**:
```
tests/e2e/
└── [user_scenario]/       # ユーザーシナリオ単位
    └── [flow]_test.cpp
```

### cmake/ (CMake モジュールディレクトリ - 該当する場合)

**配置ファイル**:
- CMake 共通設定モジュール
- Find モジュール

**例**:
```
cmake/
├── CompilerOptions.cmake
└── FindLibfoo.cmake
```

### scripts/ (スクリプトディレクトリ)

**配置ファイル**:
- 品質ゲートの入口 (`format.sh` `lint.sh` `coverage.sh` `sanitize.sh`)
- 開発環境の保守スクリプト

**規則**: 入口は `.claude/skills/*/scripts/` を呼ぶだけにとどめ、ロジックを持たせない。
手順の説明は `docs/process-guidelines.md` が所有し、本書は一覧を持つ。

## ファイル配置規則

### ソースファイル

| ファイル種別 | 配置先 | 命名規則 | 例 |
|------------|--------|---------|-----|
| 公開ヘッダ | include/[module]/ | snake_case.hpp | task_manager.hpp |
| 実装ファイル | src/[layer]/ | snake_case.cpp | task_manager.cpp |
| 非公開ヘッダ | src/[layer]/ | snake_case.hpp | internal_helper.hpp |

### テストファイル

| テスト種別 | 配置先 | 命名規則 | 例 |
|-----------|--------|---------|-----|
| ユニットテスト | tests/unit/ | [対象]_test.cpp | task_manager_test.cpp |
| 統合テスト | tests/integration/ | [機能]_test.cpp | task_crud_test.cpp |
| E2Eテスト | tests/e2e/ | [シナリオ]_test.cpp | user_workflow_test.cpp |

### 設定ファイル

| ファイル種別 | 配置先 | 命名規則 |
|------------|--------|---------|
| ビルド定義 | プロジェクトルート | CMakeLists.txt |
| CMake モジュール | cmake/ | PascalCase.cmake |
| コードフォーマット | プロジェクトルート | .clang-format |
| 静的解析 | プロジェクトルート | .clang-tidy |

## 命名規則

### ディレクトリ名

- **レイヤーディレクトリ**: 複数形、snake_case
  - 例: `services/`, `repositories/`, `commands/`
- **機能ディレクトリ**: snake_case
  - 例: `task_management/`, `user_authentication/`

### ファイル名

- **ヘッダ / 実装**: snake_case
  - 例: `task_manager.hpp`, `task_manager.cpp`
- **テストファイル**: `[対象]_test.cpp`
  - 例: `task_manager_test.cpp`

## スケーリング戦略

### 機能の追加

新しい機能を追加する際の配置方針:

1. **小規模機能**: 既存ディレクトリに配置
2. **中規模機能**: レイヤー内にサブディレクトリを作成
3. **大規模機能**: 独立したモジュールとして分離

**例**:
```
src/
├── services/
│   ├── task_manager.cpp             # 既存機能
│   └── task_management/             # 中規模機能の分離
│       ├── task_manager.cpp
│       ├── subtask_manager.cpp
│       └── task_category_manager.cpp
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

## 除外設定

### .gitignore

プロジェクトで除外すべきファイル:
- `build/`
- `*.o`, `*.a`, `*.so`
- `.cache/`
- `*.log`
- `.DS_Store`
- `coverage_html/`
- `coverage.info`

### .clang-tidy / .clang-format 除外

ツールで除外すべきファイル:
- `build/`
