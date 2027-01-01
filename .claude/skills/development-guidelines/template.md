# 開発ガイドライン (Development Guidelines)

## コーディング規約

### 命名規則

#### 変数・関数 (snake_case)

```cpp
// ✅ 良い例
const auto user_profile = fetch_user_profile(user_id);
double calculate_total_price(const std::vector<CartItem>& items);

// ❌ 悪い例
const auto data = fetch();
double calc(const std::vector<CartItem>& v);
```

**原則**:
- 変数・関数: `snake_case`、名詞または動詞句
- メンバ変数: `snake_case_` (末尾アンダースコア)
- Boolean: `is_`, `has_`, `should_` で始める

#### クラス・構造体・列挙型 (PascalCase)

```cpp
// クラス・構造体: PascalCase
class TaskManager {};
struct UserProfile {};

// 列挙型: PascalCase + kValue
enum class TaskStatus { kTodo, kInProgress, kCompleted };
```

#### 定数 (kConstantName)

```cpp
// ✅ 良い例: constexpr + kPrefix
constexpr int kMaxRetryCount = 3;
constexpr std::size_t kMaxTitleLength = 200;

// ❌ 悪い例: マジックナンバー
for (int i = 0; i < 3; ++i) { ... }
```

#### ファイル名 (snake_case)

```
task_manager.hpp / task_manager.cpp
user_profile.hpp / user_profile.cpp
task_manager_test.cpp  (テストは _test サフィックス)
```

### コードフォーマット

**ツール**: clang-format (`.clang-format` で設定)

**インデント**: 2スペース

**行の長さ**: 最大 100 文字

**適用方法**:
```bash
# 単一ファイル整形
clang-format -i src/task_manager.cpp

# 全ファイル一括整形
find src include tests -name "*.cpp" -o -name "*.hpp" | xargs clang-format -i
```

### コメント規約

**「何をするか」の説明はコードに書かない**:
関数・クラスが何をするか（引数の意味・戻り値の意味・失敗時の扱い）は、
すべて機能設計書のクラス詳細（「説明」「メソッド一覧」。`functional-design.md`、
サブドキュメントへ分割済みなら該当するファイル）側に書く。コード側には一切書かない。
「短い説明はコードに残し、詳しい説明だけ機能設計書に移す」という程度による
線引きもしない。程度で線を引く基準は、書く人によって判断がブレる。

```cpp
// ✅ シグネチャだけを書く。何をするかは機能設計書を見れば分かる
int count_tasks(const std::vector<Task>& tasks,
                const TaskFilter& filter = {});

// ❌ Doxygen形式 (///) で何をするかを書く
/// タスクの合計数を計算する
///
/// @param tasks  計算対象のタスク配列
/// @param filter フィルター条件 (省略可)
/// @return       条件に一致するタスク数
/// @throws std::invalid_argument タスク配列が空の場合
int count_tasks(const std::vector<Task>& tasks,
                const TaskFilter& filter = {});
```

「何をするか」の説明がコードから無くなるため、`///`（Doxygenマーカー）を使う
理由も無くなる。コメントは常に`//`を使う。クラス宣言直前の説明文・ファイル
冒頭の`@file`/`@brief`ヘッダも同様に、コードには書かない。

**private メンバ・匿名名前空間のヘルパーの「何をするか」**: [機能設計書の
「メソッド一覧」が持つのは公開メソッドである。private メンバとヘルパーの
「何をするか」をどこに書くかを選ぶ。既定は「どこにも書かない（名前だけで分かる
粒度に保つ）」。内部構造まで機能設計書に書く場合は、機能設計書のクラス詳細に
追加する項目と、その理由をここに書く。どちらを選んでもコード側には書かない]

**インラインコメント**:
```cpp
// ✅ 良い例: なぜそうするかを説明
// キャッシュを無効化して最新データを強制取得 (Issue #42)
cache_.clear();

// ❌ 悪い例: コードの内容を繰り返すだけ
i++;  // i をインクリメント
```

**設計判断の技術的根拠をコメントに書かない**:
外部資料の引用・版番号・条件式は設計文書側に置き、コメントは要点と
参照先の節見出しにとどめる。同じ根拠がコメントと文書の 2 箇所にあると、
片方だけが更新されて食い違う。

```cpp
// ✅ 要点と参照先だけを書く
// 保存前にファイルをロックする（根拠: 「同時実行時の整合性」）
const FileLock lock(path);

// ❌ 根拠そのものをコメントに写す
// POSIX の fcntl(F_SETLK) は同一プロセス内の別 fd からのロックを ... （以下略）
```

### 外部システムの挙動を根拠として書くとき

**観測した範囲を超えて、いつでも成り立つと言い切らない。** そうした主張は、後から反証されるまで
誤りが残り、反証のたびに記述の修正が発生する。

設計文書には次の 2 つを文で書く。

- **観測手順**: 何を実行したか、どの一次資料のどこを読んだか（ファイル・関数）
- **観測結果**: 何が起きたか

**OS・カーネル・ライブラリの版は設計文書に書かない。** 版を書くと、その版が正しいか、
今の環境と同じかを確かめ直す往復が生じる。観測した環境の版は、その作業の
`.steering/` に記録する。

```
❌ 「{ライブラリ}は、Y をしない」
   （どの環境・どの使い方でもそうだと言い切っている）
✅ 「{何をしたか}と、Y は起きなかった（一次資料: {ファイル} の {関数}）」
   （試した範囲だけを書いている）
```

設計上どうしても一般則が必要な場合は、事実としてではなく**前提**として書き、
**その前提が崩れたときに壊れる箇所**を併記する。

観測記録は、より深く調べても反証されない。反証できるのは新しい観測だけである。
言い切る文は、条件の組み合わせの数だけ反証の余地を持つ。

### エラーハンドリング

**通知手段**: [例外 / `Result` のようなエラー値。どちらを採るかとその理由を書く。
既定は例外。エラー値を採る場合は、失敗しうる関数の戻り値を `[[nodiscard]]` 付きの
`Result` 型にする。機能設計書の「エラーの分類」「メソッド一覧」はここでの選択に従う]

**原則**:
- 予期されるエラー: 適切な例外クラス（またはエラー値の種別）を定義して通知する
- 予期しないエラー: 上位に伝播させる
- エラーを無視しない (`[[nodiscard]]` を活用)

**例**（例外を採った場合）:
```cpp
// カスタム例外クラス
class ValidationError : public std::runtime_error {
public:
  ValidationError(std::string_view field, std::string_view msg)
      : std::runtime_error(std::string(field) + ": " + std::string(msg)),
        field_(field) {}

  std::string_view field() const noexcept { return field_; }

private:
  std::string field_;
};

// エラーハンドリング
try {
  const auto task = task_service.create(data);
} catch (const ValidationError& e) {
  std::cerr << "検証エラー [" << e.field() << "]: " << e.what() << '\n';
} catch (const std::exception& e) {
  std::cerr << "予期しないエラー: " << e.what() << '\n';
  throw;  // 上位に伝播
}
```

## Git運用ルール

### ブランチ戦略

**ブランチ種別**:
- `main`: 本番環境にリリース可能な状態
- `develop`: 開発の最新状態
- `feature/[機能名]`: 新機能開発
- `fix/[修正内容]`: バグ修正
- `refactor/[対象]`: リファクタリング

**フロー**:
```
main
  └─ develop
      ├─ feature/task-priority
      ├─ feature/cli-interface
      └─ fix/validation-error
```

### コミットメッセージ規約

**フォーマット**:
```
<type>(<scope>): <subject>

<body>

<footer>
```

**Type**:
- `feat`: 新機能
- `fix`: バグ修正
- `docs`: ドキュメント
- `style`: コードフォーマット
- `refactor`: リファクタリング
- `perf`: パフォーマンス改善
- `test`: テスト追加・修正
- `build`: ビルドシステム (CMakeLists.txt 等)
- `chore`: その他

**例**:
```
feat(task): タスクの優先度設定機能を追加

ユーザーがタスクに優先度(高/中/低)を設定できるようになりました。
- Task 構造体に priority フィールドを追加
- CLI に --priority オプションを追加
- 優先度によるソート機能を実装

Closes #123
```

### プルリクエストプロセス

**作成前のチェック**:
- [ ] 全てのテストがパス (`ctest --test-dir build`)
- [ ] clang-tidy エラーがない
- [ ] clang-format 整形済み
- [ ] ビルドエラーがない (`cmake --build build`)
- [ ] 競合が解決されている

**PRテンプレート**:
```markdown
## 概要
[変更内容の簡潔な説明]

## 変更理由
[なぜこの変更が必要か]

## 変更内容
- [変更点1]
- [変更点2]

## テスト
- [ ] ユニットテスト追加 (Google Test)
- [ ] 手動テスト実施

## スクリーンショット(該当する場合)
[画像]

## 関連Issue
Closes #[Issue番号]
```

**レビュープロセス**:
1. セルフレビュー
2. レビュアーアサイン
3. レビューフィードバック対応
4. 承認後マージ

## テスト戦略

### テストの種類

#### ユニットテスト (Google Test)

**対象**: 個別のクラス・関数

**カバレッジ目標** (structural-coverage スキルで計測):
- 計測対象（既定は `src/` と `include/`）の全ファイルで、構造カバレッジ 3 クライテリア
  （RC・BC・MC/DC）がいずれも 100%。単体テストのみで計測する
- 到達不能な判定・リージョンがあるファイルは、調査結果とともに
  `.structural-coverage-config.yaml` に下限値を文書化する（例外はファイル単位。
  全体の閾値を下げる設定は無い）

**例**:
```cpp
TEST(TaskServiceTest, CreateWithValidData) {
  // Given
  TaskService service;
  CreateTaskOptions opts{"テストタスク", "説明", 1};

  // When
  const auto task = service.create(opts);

  // Then
  EXPECT_FALSE(task.id.empty());
  EXPECT_EQ(task.title, "テストタスク");
}

TEST(TaskServiceTest, CreateWithEmptyTitleThrows) {
  TaskService service;
  EXPECT_THROW(
    service.create({"", "", 0}),
    ValidationError);
}
```

#### 統合テスト

**対象**: 複数コンポーネントの連携

**例**:
```cpp
TEST(TaskCrudTest, CreateFindUpdateDelete) {
  TaskService service;

  // 作成
  const auto created = service.create({"テスト", "", 0});

  // 取得
  const auto found = service.find_by_id(created.id);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found->title, "テスト");

  // 更新
  service.update(created.id, {.title = "更新後"});
  EXPECT_EQ(service.find_by_id(created.id)->title, "更新後");

  // 削除
  service.remove(created.id);
  EXPECT_FALSE(service.find_by_id(created.id).has_value());
}
```

#### E2Eテスト

**対象**: ユーザーシナリオ全体

**例**:
```cpp
TEST(CliE2ETest, AddAndListTask) {
  std::ostringstream out;
  Cli cli(out);

  cli.run({"add", "新しいタスク"});
  EXPECT_THAT(out.str(), ::testing::HasSubstr("タスクを追加しました"));

  out.str("");
  cli.run({"list"});
  EXPECT_THAT(out.str(), ::testing::HasSubstr("新しいタスク"));
}
```

### テスト命名規則

**パターン**: `[テスト対象]_[条件]_[期待結果]` または Google Test の `TEST(Suite, Name)` 形式

**例**:
```cpp
// ✅ 良い例
TEST(TaskServiceTest, CreateWithEmptyTitle_ThrowsValidationError) {}
TEST(TaskServiceTest, FindById_ExistingId_ReturnsTask) {}
TEST(TaskServiceTest, Delete_NonExistentId_ThrowsNotFoundError) {}

// ❌ 悪い例
TEST(TaskServiceTest, Test1) {}
TEST(TaskServiceTest, Works) {}
```

### テスト ID コメント

各テストマクロ（`TEST` / `TEST_F` など）の直前行に、テスト仕様書の行の ID を
`// TU-01-02` の形で 1 つ書く。空行・装飾・説明を付けず、範囲表記にしない。
この形は `test-traceability` スキルのゲートが検査する。

```cpp
// ✅ 良い例
// TU-01-02
TEST(TaskServiceTest, FindById_ExistingId_ReturnsTask) {}

// ❌ 悪い例
// --- TU-01-02 〜 TU-01-05 ---
TEST(TaskServiceTest, FindById_ExistingId_ReturnsTask) {}
```

### テストダブル (依存関係の置き換え)

**原則**:
- 外部依存 (ファイルI/O、DB、ネットワーク) はインターフェース経由で差し替え可能にする
- Google Mock または手動スタブを使用
- ビジネスロジックは実際の実装でテストする

**例 (手動スタブ)**:
```cpp
// インターフェース定義
class ITaskRepository {
public:
  virtual ~ITaskRepository() = default;
  virtual void save(const Task& task) = 0;
  virtual std::optional<Task> find_by_id(const TaskId& id) const = 0;
};

// テスト用スタブ
class StubTaskRepository : public ITaskRepository {
public:
  void save(const Task& task) override { tasks_[task.id] = task; }
  std::optional<Task> find_by_id(const TaskId& id) const override {
    auto it = tasks_.find(id);
    return it != tasks_.end() ? std::optional{it->second} : std::nullopt;
  }

private:
  std::unordered_map<TaskId, Task> tasks_;
};

// サービスは実際の実装を使用
TEST(TaskServiceTest, CreateAndFind) {
  StubTaskRepository repo;
  TaskService service(repo);
  const auto task = service.create({"テスト", "", 0});
  EXPECT_TRUE(service.find_by_id(task.id).has_value());
}
```

## コードレビュー基準

### レビューポイント

**機能性**:
- [ ] 要件を満たしているか
- [ ] エッジケースが考慮されているか
- [ ] エラーハンドリングが適切か

**可読性**:
- [ ] 命名が明確か (snake_case/PascalCase/kConstantName)
- [ ] コメントが適切か (WHY を説明しているか)
- [ ] 複雑なロジックが説明されているか

**保守性**:
- [ ] 重複コードがないか
- [ ] 責務が明確に分離されているか
- [ ] 変更の影響範囲が限定的か

**パフォーマンス**:
- [ ] 不要なコピーがないか (const 参照 / ムーブ)
- [ ] 適切なデータ構造を使用しているか
- [ ] メモリリークの可能性がないか (RAII / スマートポインタ)

**セキュリティ**:
- [ ] 入力値の境界チェックがあるか
- [ ] 機密情報がハードコードされていないか
- [ ] バッファオーバーフローの可能性がないか

### レビューコメントの書き方

**建設的なフィードバック**:
```markdown
## ✅ 良い例
この実装だと O(n) の線形探索になっています。
unordered_map を使うと O(1) に改善できます:

## ❌ 悪い例
この書き方は良くないです。
```

**優先度の明示**:
- `[必須]`: 修正必須
- `[推奨]`: 修正推奨
- `[提案]`: 検討してほしい
- `[質問]`: 理解のための質問

## 開発環境セットアップ

### 必要なツール

| ツール | バージョン | インストール方法 |
|--------|-----------|-----------------|
| clang | llvm-20 | `apt-get install clang-20` |
| CMake | 3.24+ | `apt-get install cmake` |
| clang-tidy | llvm-20 | `apt-get install clang-tidy-20` |
| clang-format | llvm-20 | `apt-get install clang-format-20` |
| Google Test | 1.14.0 | CMake FetchContent または `apt-get install libgtest-dev` |

### セットアップ手順

```bash
# 1. リポジトリのクローン
git clone [URL]
cd [project-name]

# 2. ビルドディレクトリの作成と設定
cmake -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON

# 3. ビルド
cmake --build build

# 4. テスト実行
ctest --test-dir build --output-on-failure
```

### 推奨開発ツール

- **VS Code + clangd**: IntelliSense・補完・インレイヒント
- **VS Code + CMake Tools**: GUI でビルドターゲットを管理
- **clang-format on save**: 保存時に自動整形
