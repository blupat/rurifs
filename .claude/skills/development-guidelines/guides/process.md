# プロセスガイド (Process Guide)

## 基本原則

### 1. 具体例を豊富に含める

抽象的なルールだけでなく、具体的なコード例を提示します。

**悪い例**:
```
変数名は分かりやすくすること
```

**良い例**:
```cpp
// ✅ 良い例: 役割が明確
UserAuthService user_auth(config);
TaskRepository task_repo(db);

// ❌ 悪い例: 曖昧
auto auth = get();
auto repo = Repository();
```

### 2. 理由を説明する

「なぜそうするのか」を明確にします。

**例**:
```
## エラーを無視しない

理由: エラーを無視すると、問題の原因究明が困難になります。
予期されるエラーは適切に処理し、予期しないエラーは上位に伝播させて
ログに記録できるようにします。
```

### 3. 測定可能な基準を設定

曖昧な表現を避け、具体的な数値を示します。

**悪い例**:
```
コードカバレッジは高く保つこと
```

**良い例**:
```
構造カバレッジ目標 (structural-coverage スキルで計測):
- 計測対象の全ファイルで RC・BC・MC/DC 100%（単体テストのみで計測）
- 到達不能な箇所は .structural-coverage-config.yaml に下限値付きで文書化する
```

## Git運用ルール

### ブランチ戦略（Git Flow採用）

**Git Flowとは**:
Vincent Driessenが提唱した、機能開発・リリース・ホットフィックスを体系的に管理するブランチモデル。明確な役割分担により、チーム開発での並行作業と安定したリリースを実現します。

**ブランチ構成**:
```
main (本番環境)
└── develop (開発・統合環境)
    ├── feature/* (新機能開発)
    ├── fix/* (バグ修正)
    └── release/* (リリース準備)※必要に応じて
```

**運用ルール**:
- **main**: 本番リリース済みの安定版コードのみを保持。タグでバージョン管理
- **develop**: 次期リリースに向けた最新の開発コードを統合。
- **feature/\*、fix/\***: developから分岐し、作業完了後にPRでdevelopへマージ
- **直接コミット禁止**: すべてのブランチでPRレビューを必須とし、コード品質を担保
- **マージ方針**: feature→develop は squash merge、develop→main は merge commit を推奨

**Git Flowのメリット**:
- ブランチの役割が明確で、複数人での並行開発がしやすい
- 本番環境(main)が常にクリーンな状態に保たれる
- 緊急対応時はhotfixブランチで迅速に対応可能（必要に応じて導入）

### コミットメッセージの規約

**Conventional Commitsを推奨**:

```
<type>(<scope>): <subject>

<body>

<footer>
```

**Type一覧**:
```
feat: 新機能 (minor version up)
fix: バグ修正 (patch version up)
docs: ドキュメント
style: フォーマット (コードの動作に影響なし)
refactor: リファクタリング
perf: パフォーマンス改善
test: テスト追加・修正
build: ビルドシステム
chore: その他 (依存関係更新など)

BREAKING CHANGE: 破壊的変更 (major version up)
```

**良いコミットメッセージの例**:

```
feat(task): 優先度設定機能を追加

ユーザーがタスクに優先度(高/中/低)を設定できるようになりました。

実装内容:
- Taskモデルにpriorityフィールド追加
- CLI に --priority オプション追加
- 優先度によるソート機能実装

破壊的変更:
- Task型の構造が変更されました
- 既存のタスクデータはマイグレーションが必要です

Closes #123
BREAKING CHANGE: Task型にpriority必須フィールド追加
```

### プルリクエストのテンプレート

**効果的なPRテンプレート**:

```markdown
## 変更の種類
- [ ] 新機能 (feat)
- [ ] バグ修正 (fix)
- [ ] リファクタリング (refactor)
- [ ] ドキュメント (docs)
- [ ] その他 (chore)

## 変更内容
### 何を変更したか
[簡潔な説明]

### なぜ変更したか
[背景・理由]

### どのように変更したか
- [変更点1]
- [変更点2]

## テスト
### 実施したテスト
- [ ] ユニットテスト追加
- [ ] 統合テスト追加
- [ ] 手動テスト実施

### テスト結果
[テスト結果の説明]

## 関連Issue
Closes #[番号]
Refs #[番号]

## レビューポイント
[レビュアーに特に見てほしい点]
```

## テスト戦略

### テストピラミッド

```
       /\
      /E2E\       少 (遅い、高コスト)
     /------\
    / 統合   \     中
   /----------\
  / ユニット   \   多 (速い、低コスト)
 /--------------\
```

**目標比率**:
- ユニットテスト: 70%
- 統合テスト: 20%
- E2Eテスト: 10%

### テストの書き方

**Given-When-Then パターン (Google Test)**:

```cpp
TEST(TaskServiceTest, CreateWithValidData) {
  // Given
  TaskService service;
  CreateTaskOptions options{"テスト", "", 1};

  // When
  const auto task = service.create(options);

  // Then
  EXPECT_FALSE(task.id.empty());
  EXPECT_EQ(task.title, "テスト");
}

TEST(TaskServiceTest, CreateWithEmptyTitleThrows) {
  // Given
  TaskService service;
  CreateTaskOptions options{"", "", 0};

  // When / Then
  EXPECT_THROW(service.create(options), ValidationError);
}
```

### カバレッジ目標

**目標値**（structural-coverage スキルのゲートと同じ）:
- 計測対象（既定は `src/` と `include/`）の全ファイルで、RC・BC・MC/DC がいずれも 100%
- 単体テスト（`tests/unit/`）の実行結果のみで計測する
- 到達不能な判定・リージョンは、調査結果とともに `.structural-coverage-config.yaml` に
  ファイル単位で下限値を文書化する。全体の閾値を下げる設定は無い

### 出荷構成での実行

Debug 構成だけでテストを回していると、出荷する構成でしか現れない不具合を
検出できない。Release 構成 (`-O2 -DNDEBUG`) でもテストを実行する。

| 検出できるもの | 理由 |
|--------------|------|
| `assert` に依存した実装 | `NDEBUG` で `assert` が消える。副作用を `assert` の中に書いていると、Release 構成でだけ実行されない |
| 最適化で顕在化する未定義動作 | 未初期化変数の読み出し、strict aliasing 違反、符号付き整数のオーバーフローは、最適化の有無で挙動が変わる |
| `-Werror` に触れる未使用変数 | `assert` の中でしか使わない変数は、`NDEBUG` の下で未使用になる |

**死亡テストはこの構成で成立しない。** `assert` が消えるため、事前条件違反を
与えてもプロセスは異常終了せず、`EXPECT_DEATH` が失敗する。

対処は**テスト側で行う**。`ctest -E 'DeathTest'` のようにコマンド側で除外しない。
除外をコマンドに書くと、次の 2 つが起きる。

1. 手順を書いた文書とテストコードの 2 か所に、除外する対象の定義が分かれる
2. スイート名の命名規約が守られていることに依存する。規約から外れた名前の
   死亡テストが 1 つ追加されると、除外されないまま失敗する

テスト側での対処は
[implementation.md「`assert` に依存するテスト」](implementation.md) を参照。

## コードレビュープロセス

### レビューの目的

1. **品質保証**: バグの早期発見
2. **知識共有**: チーム全体でコードベースを理解
3. **学習機会**: ベストプラクティスの共有

### 効果的なレビューのポイント

**レビュアー向け**:

1. **建設的なフィードバック**
```markdown
## ❌ 悪い例
このコードはダメです。

## ✅ 良い例
この実装だと O(n²) の時間計算量になります。
Map を使うと O(n) に改善できます:

```cpp
std::unordered_map<TaskId, Task> task_map;
for (const auto& t : tasks) task_map.emplace(t.id, t);
std::vector<Task> result;
for (const auto& id : ids) result.push_back(task_map.at(id));
```
```

2. **優先度の明示**
```markdown
[必須] セキュリティ: パスワードがログに出力されています
[推奨] パフォーマンス: ループ内でのDB呼び出しを避けましょう
[提案] 可読性: この関数名をもっと明確にできませんか？
[質問] この処理の意図を教えてください
```

3. **ポジティブなフィードバックも**
```markdown
✨ この実装は分かりやすいですね！
👍 エッジケースがしっかり考慮されています
💡 このパターンは他でも使えそうです
```

**レビュイー向け**:

1. **セルフレビューを実施**
   - PR作成前に自分でコードを見直す
   - 説明が必要な箇所にコメントを追加

2. **小さなPRを心がける**
   - 1PR = 1機能
   - 変更ファイル数: 10ファイル以内を推奨
   - 変更行数: 300行以内を推奨

3. **説明を丁寧に**
   - なぜこの実装にしたか
   - 検討した代替案
   - 特に見てほしいポイント

### レビュー時間の目安

- 小規模PR (100行以下): 15分
- 中規模PR (100-300行): 30分
- 大規模PR (300行以上): 1時間以上

**原則**: 大規模PRは避け、分割する

## 自動化の推進（該当する場合）

### 品質チェックの自動化

**自動化項目と採用ツール**:

1. **ビルド**
   - **CMake 3.24+**
     - クロスプラットフォームなビルドシステム
     - `CMAKE_EXPORT_COMPILE_COMMANDS=ON` で `compile_commands.json` を生成
     - 設定ファイル: `CMakeLists.txt`

2. **テスト実行**
   - **Google Test (gtest)**
     - C++ のデファクトスタンダードなテストフレームワーク
     - CTest を通じて `ctest --test-dir build` で実行
     - フィクスチャ・パラメータ化テストに対応

3. **静的解析**
   - **clang-tidy** (LLVM-20)
     - バグパターン・非推奨 API・コーディング規約違反を検出
     - `compile_commands.json` を使用して正確な解析
     - 設定ファイル: `.clang-tidy`
     - **外部ライブラリの警告を除外するため、必ず `HeaderFilterRegex` をプロジェクトのディレクトリに限定すること**
       ```yaml
       # .clang-tidy
       HeaderFilterRegex: ".*/(?:src|include|tests)/.*"
       ```
       これにより `gtest` や `gmock` などの外部ライブラリのヘッダー由来の警告が抑制され、
       プロジェクト固有のコードのみが検査対象となる

4. **コードフォーマット**
   - **clang-format** (LLVM-20)
     - コードスタイルを自動整形
     - 設定ファイル: `.clang-format`

5. **カバレッジ計測**
   - **llvm-cov**
     - `structural-coverage` スキルの `run_coverage.sh` が計装ビルドを作る
     - `llvm-cov` でカバレッジ計測

**実装方法**:

1. **Pre-commit フック**
```bash
# .git/hooks/pre-commit
#!/bin/bash
set -e

CHANGED_FILES=$(git diff --cached --name-only | grep -E '\.(cpp|hpp)$' || true)

if [ -n "$CHANGED_FILES" ]; then
  # フォーマット確認
  clang-format --dry-run --Werror $CHANGED_FILES || {
    echo "clang-format エラー: clang-format -i <file> で修正してください"
    exit 1
  }

  # 静的解析
  clang-tidy $CHANGED_FILES -p build/ || {
    echo "clang-tidy エラーを修正してください"
    exit 1
  }
fi

# ビルドとテスト
cmake --build build --target all
ctest --test-dir build --output-on-failure
```

  - **導入効果**:
    - コミット前にフォーマット違反を検出し、レビューでの議論を削減
    - clang-tidy による静的解析で実行時バグを早期発見

  - **この構成を選んだ理由**:
    - C++20 + CMake + LLVM ツールチェーンとして最も整合性が高い構成
    - `compile_commands.json` により clang-tidy が正確にインクルードパスを解決できる
    - devcontainer 環境に既に LLVM-20 がインストール済みで追加コストがない

2. **llvm-cov計装ビルド**

計装フラグは CMake の組み込み変数で構成時に直接渡す。`CMakeLists.txt` 側に
カバレッジ用のオプションは置かない。

```bash
# 計装ビルド(通常ビルドとは別ディレクトリ)
cmake -B build-coverage -S . -G Ninja \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fprofile-instr-generate -fcoverage-mapping -fcoverage-mcdc -fprofile-update=atomic -O0 -g" \
  -DCMAKE_EXE_LINKER_FLAGS="-fprofile-instr-generate -fcoverage-mapping"
cmake --build build-coverage
```

**`CMakeLists.txt` に `option(ENABLE_COVERAGE ...)` を置いてそれで切り替える方式は
採らない。** そのオプションを持たないプロジェクトへ `-DENABLE_COVERAGE=ON` を渡しても、
CMake は「Manually-specified variables were not used」の警告を出すだけで終了コード 0 で
成功する。計装されていないビルドができあがるが、失敗として現れないため、
カバレッジが測れていないことに気づけない。組み込み変数で渡せばプロジェクト側の
CMake コードによる対応が要らず、この失敗の余地がなくなる。

この手順は `structural-coverage` スキルの `run_coverage.sh` が実装している。
手で叩く必要はなく、スキル経由で実行する。

## チェックリスト

- [ ] ブランチ戦略が決まっている
- [ ] コミットメッセージ規約が明確である
- [ ] PRテンプレートが用意されている
- [ ] テストの種類とカバレッジ目標が設定されている
- [ ] コードレビュープロセスが定義されている
