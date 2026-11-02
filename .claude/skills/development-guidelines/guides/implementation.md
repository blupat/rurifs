# 実装ガイド (Implementation Guide) — C++20

## 命名規則

#### 変数 (snake_case)

```cpp
// ✅ 良い例
const auto user_profile = repository.find_by_id(user_id);
bool has_due_date = task.due_date.has_value();

// ❌ 悪い例 (省略・意味不明な名前)
const auto p = r.find(id);

// ❌ 悪い例 (camelCase を使っている)
const auto userProfile = repository.find_by_id(user_id);
bool hasDueDate = task.due_date.has_value();
```

**原則**:
- 変数: `snake_case`、名詞または動詞句
- メンバ変数: `snake_case_`（末尾アンダースコア）
- Boolean 変数: `is_`, `has_`, `should_` で始める

#### 関数・メソッド (snake_case)

```cpp
// ✅ 良い例 (独自メソッド・フリー関数)
double calculate_total_price(const std::vector<CartItem>& items);
std::optional<Task> find_by_id(const TaskId& id) const;
bool is_overdue() const;

// ✅ 良い例 (外部 API のオーバーライドは相手の命名に従う)
void SetUp() override;                       // Google Test
void TearDown() override;

// ❌ 悪い例 (camelCase を使っている)
double calculateTotalPrice(const std::vector<CartItem>& items);
std::optional<Task> findById(const TaskId& id) const;
bool isOverdue() const;
```

**原則**:
- 独自メソッド・フリー関数: `snake_case`、動詞句
- 外部ライブラリの仮想関数をオーバーライドする場合（Google Test の `SetUp` など）は、
  そのライブラリの命名に従う。自分で選べる名前ではないため

### クラス・構造体・列挙型 (PascalCase)

```cpp
// ✅ 良い例
class TaskManager {};
struct UserProfile {};
enum class TaskStatus { kTodo, kInProgress, kCompleted };

// ❌ 悪い例
class manager {};
struct iData {};   // ハンガリアン記法
```

### 定数 (kConstantName)

```cpp
// ✅ 良い例: constexpr + kPrefix
constexpr int kMaxRetryCount = 3;
constexpr double kDefaultTimeout = 5.0;
static constexpr std::size_t kMaxBufferSize = 4096;
```

### ファイル名 (snake_case)

```
task_manager.hpp / task_manager.cpp
user_profile.hpp / user_profile.cpp
example_test.cpp  (テストファイルは _test サフィックス)
```

---

## 型と const 正確性

### const を積極的に使う

```cpp
// ✅ 良い例: const で意図を明示
const std::string name = "Alice";
void printUser(const UserProfile& profile);  // 参照を変更しない

// ❌ 悪い例: 不必要なミュータビリティ
std::string name = "Alice";  // 変更しないのに const でない
void printUser(UserProfile profile);  // コピーが発生
```

### auto の使い方

```cpp
// ✅ 良い例: 型が文脈から明らか
auto it = task_map.find(id);
auto tasks = getAllTasks();  // 戻り値型が長い場合

// ❌ 悪い例: 型が不明瞭になる
auto x = compute();  // 何が返るか分からない
```

### 型エイリアスで可読性を向上

```cpp
// ✅ 良い例
using TaskId = std::string;
using TaskList = std::vector<Task>;

TaskList getTasksByUser(const UserId& user_id);
```

---

## メモリ管理 (RAII・スマートポインタ)

### unique_ptr: 単一所有権

```cpp
// ✅ 良い例: make_unique で安全に生成
auto task = std::make_unique<Task>(data);

// ❌ 悪い例: 生ポインタで手動管理
Task* task = new Task(data);
// delete を忘れるとリーク
```

### shared_ptr: 共有所有権

```cpp
// ✅ 良い例: 複数箇所から参照が必要な場合
auto config = std::make_shared<Config>(path);
auto service_a = ServiceA(config);
auto service_b = ServiceB(config);

// weak_ptr で循環参照を防ぐ
std::weak_ptr<Config> weak_config = config;
```

### コンテナは値で持つ

```cpp
// ✅ 良い例: std::vector が自動でメモリ管理
std::vector<Task> tasks;
tasks.emplace_back(data);
// デストラクタで自動解放

// ❌ 悪い例: 手動管理
Task* tasks = new Task[100];
delete[] tasks;
```

---

## 関数設計

### 単一責務の原則

```cpp
// ✅ 良い例: 単一の責務
double calculateTotal(const std::vector<CartItem>& items);
std::string formatPrice(double amount);

// ❌ 悪い例: 複数の責務
std::string calculateAndFormatPrice(const std::vector<CartItem>& items);
```

### 引数の渡し方

```cpp
// 入力: const 参照 (コピーを避ける)
void process(const std::string& name);

// 出力: 戻り値またはポインタ/参照引数
std::string transform(const std::string& input);

// 所有権の移動: ムーブ
void takeOwnership(std::unique_ptr<Task> task);

// 小さな POD 型: 値渡し
void setId(int id);
```

### 関数の長さ

- 目標: 20行以内
- 推奨: 50行以内
- 100行以上: リファクタリングを検討

### パラメータが多い場合は構造体でまとめる

```cpp
// ✅ 良い例: 設定構造体
struct CreateTaskOptions {
  std::string title;
  std::string description;
  int priority = 0;
  std::optional<std::chrono::system_clock::time_point> due_date;
};

Task createTask(const CreateTaskOptions& options);

// ❌ 悪い例: パラメータが多すぎる
Task createTask(const std::string& title,
                 const std::string& desc,
                 int priority,
                 bool has_due,
                 std::time_t due);
```

---

## エラーハンドリング

**通知手段は例外を既定とし、`Result` のようなエラー値を採ってもよい。**
どちらを採るかはプロジェクトの開発ガイドライン（テンプレートの「エラーハンドリング」）に
書く。以下は例外を採った場合の書き方である。エラー値を採る場合は、失敗しうる関数の
戻り値を `[[nodiscard]]` 付きの `Result` 型にし、呼び出し側で検査せずに捨てられない
ようにする。

### 例外で異常を通知

```cpp
// ✅ 良い例
double divide(double a, double b) {
  if (b == 0.0) {
    throw std::invalid_argument("Division by zero is not allowed");
  }
  return a / b;
}

// ❌ 悪い例: 無効な値でエラーを隠す
double divide(double a, double b) {
  if (b == 0.0) return 0.0;
  return a / b;
}
```

### カスタム例外クラス

```cpp
class ValidationError : public std::runtime_error {
public:
  ValidationError(const std::string& field, const std::string& message)
      : std::runtime_error(field + ": " + message), field_(field) {}

  const std::string& field() const { return field_; }

private:
  std::string field_;
};

class NotFoundError : public std::runtime_error {
public:
  explicit NotFoundError(const std::string& what)
      : std::runtime_error(what) {}
};
```

### noexcept の活用

```cpp
// ムーブ操作は noexcept にする (コンテナ最適化)
class Task {
public:
  Task(Task&&) noexcept = default;
  Task& operator=(Task&&) noexcept = default;
};

// 例外を投げないことが保証できる関数
int getId() const noexcept { return id_; }
```

---

## モダン C++20 機能

### Concepts でテンプレート制約を明確に

```cpp
// ✅ 良い例: concept で制約
template <std::integral T>
T clamp(T value, T min_val, T max_val) {
  return std::clamp(value, min_val, max_val);
}

// ❌ 悪い例: 制約なしテンプレート
template <typename T>
T clamp(T value, T min_val, T max_val);
```

### Ranges で読みやすいパイプライン

```cpp
// ✅ 良い例: ranges でフィルタ + 変換
auto high_priority = tasks
  | std::views::filter([](const Task& t) { return t.priority > 2; })
  | std::views::transform([](const Task& t) { return t.title; });

// ❌ 悪い例: 生ループ
std::vector<std::string> high_priority;
for (const auto& t : tasks) {
  if (t.priority > 2) high_priority.push_back(t.title);
}
```

### structured bindings

```cpp
// ✅ 良い例
auto [it, inserted] = task_map.emplace(id, task);
if (!inserted) { /* 既存キー */ }

auto [min_it, max_it] = std::minmax_element(tasks.begin(), tasks.end());
```

---

## パフォーマンス

### データ構造の選択

```cpp
// O(1) 検索が必要: unordered_map
std::unordered_map<TaskId, Task> task_map;
auto it = task_map.find(id);  // O(1)

// 順序が必要: map
std::map<TaskId, Task> sorted_map;

// O(n) 検索は避ける
auto it = std::find_if(tasks.begin(), tasks.end(),
  [&](const Task& t) { return t.id == id; });  // O(n) — 避ける
```

### 不要なコピーを避ける

```cpp
// ✅ const 参照で渡す
void log(const std::string& message);

// ✅ ムーブで所有権を移す
void store(std::vector<Task>&& tasks) {
  tasks_ = std::move(tasks);  // コピーなし
}

// ✅ emplace_back でその場構築
tasks.emplace_back(id, title, priority);  // push_back + コピーより速い
```

### マジックナンバーを排除

```cpp
// ✅ 良い例
constexpr int kMaxRetryCount = 3;
constexpr auto kRetryDelay = std::chrono::milliseconds(1000);

for (int i = 0; i < kMaxRetryCount; ++i) {
  if (tryConnect()) break;
  std::this_thread::sleep_for(kRetryDelay);
}

// ❌ 悪い例
for (int i = 0; i < 3; ++i) {
  if (tryConnect()) break;
  std::this_thread::sleep_for(std::chrono::milliseconds(1000));
}
```

---

## テストコード (Google Test)

### テストの構造 (Given-When-Then)

```cpp
TEST(TaskServiceTest, CreateTaskWithValidData) {
  // Given
  TaskService service;
  CreateTaskOptions options{"Test Task", "Description", 1};

  // When
  const auto task = service.create(options);

  // Then
  EXPECT_FALSE(task.id.empty());
  EXPECT_EQ(task.title, "Test Task");
}

TEST(DivideTest, DivideByZeroThrows) {
  // Given / When / Then
  EXPECT_THROW(divide(5.0, 0.0), std::invalid_argument);
}
```

### テストフィクスチャ

```cpp
class TaskServiceTest : public ::testing::Test {
protected:
  void SetUp() override {
    service_ = std::make_unique<TaskService>();
  }

  std::unique_ptr<TaskService> service_;
};

TEST_F(TaskServiceTest, InitialTaskListIsEmpty) {
  EXPECT_TRUE(service_->getAll().empty());
}
```

### `assert` に依存するテスト

`assert` で事前条件を表明し、それが破られたときの異常終了を Google Test の
死亡テストで確認している場合、Release 構成 (`-DNDEBUG`) では `assert` が消えるため
プロセスは異常終了せず、テストが失敗する。

フィクスチャの `SetUp()` で構成を判定してスキップする。

```cpp
class AssertDependentDeathTest : public ::testing::Test {
 protected:
  void SetUp() override {
#ifdef NDEBUG
    GTEST_SKIP() << "assert が無効な構成では事前条件違反で異常終了しない";
#endif
  }
};

TEST_F(AssertDependentDeathTest, DividingByZeroAborts) {
  EXPECT_DEATH(divide(1.0, 0.0), "");
}
```

`assert` に依存する死亡テストをこのフィクスチャの下に置く。

**`#ifdef` でテスト自体を囲まない。**囲むとテストが存在しなくなり、
実行結果からは「実行された」のか「存在しない」のかを区別できない。
`GTEST_SKIP()` ならスキップされたテスト名が結果一覧に出る。

```
[  PASSED  ] 1 test.
[  SKIPPED ] 1 test, listed below:
[  SKIPPED ] AssertDependentDeathTest.DividingByZeroAborts
```

**フィクスチャで行い、テスト本体の先頭に `GTEST_SKIP()` を書かない。**
本体に書くと、死亡テストを追加するたびに書き忘れる余地が残る。
フィクスチャなら、そのフィクスチャを使う時点で必ず適用される。

`ctest -E 'DeathTest'` のようにコマンド側で除外する方法は採らない
（理由は [process.md「出荷構成での実行」](process.md)）。

### パラメータ化テスト

```cpp
class DivideParamTest
    : public ::testing::TestWithParam<std::tuple<double, double, double>> {};

TEST_P(DivideParamTest, ReturnsCorrectResult) {
  auto [a, b, expected] = GetParam();
  EXPECT_DOUBLE_EQ(divide(a, b), expected);
}

INSTANTIATE_TEST_SUITE_P(
    DivideExamples, DivideParamTest,
    ::testing::Values(
        std::make_tuple(6.0, 3.0, 2.0),
        std::make_tuple(10.0, 2.0, 5.0)));
```

---

## コメント規約

### 「何をするか」はコードに書かない

関数・クラスが何をするか（引数の意味・戻り値の意味・失敗時の扱い）は、
機能設計書のクラス詳細（「説明」「メソッド一覧」）に書き、コードには書かない。
「短い説明はコードに残す」という程度による線引きもしない（書く人によって
判断がブレる）。Doxygen 形式（`///`、`@param`、`@return`、`@throws`、`@file`、
`@brief`）を使う理由も無くなるため、コメントは常に `//` を使う。

```cpp
// ✅ シグネチャだけを書く。何をするかは機能設計書の「メソッド一覧」を見れば分かる
int count_tasks(const std::vector<Task>& tasks, const TaskFilter& filter = {});

// ❌ Doxygen 形式で何をするかを書く
/// タスクの合計数を計算する
/// @param tasks  計算対象のタスク配列
/// @return       条件に一致するタスク数
int count_tasks(const std::vector<Task>& tasks, const TaskFilter& filter = {});
```

「メソッド一覧」が持つのは公開メソッドである。private メンバ・匿名名前空間の
ヘルパーの「何をするか」は、既定ではどこにも書かない（名前だけで分かる粒度に保つ）。
「コードに書かない」の対象からは外れないので、行き先が無いからといってコード側に
書いてよいことにはならない。内部構造まで機能設計書に書くプロジェクトは、
機能設計書側でクラス詳細の項目を追加し、その決定を開発ガイドラインに書く。

### 良いコメント (WHY を説明)

```cpp
// キャッシュを無効化して最新データを強制取得 (Issue #42)
cache_.clear();

// Kadane のアルゴリズム: 最大部分配列和を O(n) で計算
double max_so_far = arr[0];

// clang-tidy の警告を抑制: この比較は意図的
// NOLINTNEXTLINE(clang-diagnostic-float-equal)
if (value == 0.0) { ... }
```

### 悪いコメント (WHAT を繰り返す)

```cpp
// ❌ コードの内容を繰り返すだけ
i++;  // i をインクリメント

// ❌ コメントアウトされたコード (削除すべき)
// auto old_result = legacy_compute(x);
```

### 設計判断の技術的根拠は書かない

外部資料の引用・版番号・条件式といった設計判断の根拠は、設計文書側に置く。
コメントには要点と参照先の節見出しだけを書く。同じ根拠がコメントと文書の 2 箇所に
あると、片方だけが更新されて食い違う。

```cpp
// ✅ 要点と参照先だけを書く
// 保存前にファイルをロックする（根拠: 「同時実行時の整合性」）
const FileLock lock(path);

// ❌ 根拠そのものをコメントに写す
// POSIX の fcntl(F_SETLK) は同一プロセス内の別 fd からのロックを ... （以下略）
```

---

## チェックリスト

実装完了前に確認:

### コード品質
- [ ] 命名が明確で一貫している (変数・関数: snake_case / 型: PascalCase / 定数: kConstantName)
- [ ] 関数が単一の責務を持っている
- [ ] マジックナンバーがない (constexpr を使用)
- [ ] const が適切に使われている
- [ ] スマートポインタでメモリを管理している

### セキュリティ
- [ ] 入力値の境界チェックがある
- [ ] 機密情報がハードコードされていない
- [ ] バッファオーバーフローの可能性がない

### パフォーマンス
- [ ] 不要なコピーがない (const 参照 / ムーブ)
- [ ] 適切なデータ構造を使用している
- [ ] ループ内に不必要な重い処理がない

### テスト
- [ ] Google Test でユニットテストが書かれている
- [ ] 正常系・異常系・境界値がテストされている
- [ ] テストが `cmake --build build && ctest --test-dir build` でパスする

### ツール
- [ ] `clang-format` でフォーマット済み
- [ ] `clang-tidy` で静的解析エラーがない
- [ ] `cmake --build build` でビルドエラーがない
