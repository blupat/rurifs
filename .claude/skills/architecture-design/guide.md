# アーキテクチャ設計ガイド

## 基本原則

### 1. 技術選定には理由を明記

**悪い例**:
```
- C++20
- CMake
```

**良い例**:
```
- C++20
  - concepts / ranges / coroutines などの新機能により、型安全かつ表現力の高いコードが書ける
  - 標準ライブラリの充実により、外部依存を最小限に抑えられる

- CMake 3.20+
  - target_* 系コマンドによるモダンなターゲットベースのビルド管理が可能
  - FetchContent により外部ライブラリをソースレベルで管理できる
  - クロスプラットフォームビルドに対応している

- clang (llvm-20)
  - clang-tidy / clang-format との親和性が高く、静的解析と整形を統一できる
  - sanitizer (ASan / UBSan) との組み合わせでメモリ安全性の検証が容易
```

### 2. レイヤー分離の原則

各レイヤーの責務を明確にし、依存関係を一方向に保ちます:

```
UI → Service → Domain → Infrastructure (OK)
UI ← Service (NG)
UI → Infrastructure (NG)
```

ヘッダで依存を宣言し、前方宣言を積極的に使って循環依存を防ぎます。

### 3. 測定可能な要件

すべてのパフォーマンス要件は測定可能な形で記述します。

### 4. 技術的根拠の置き場所

**同じ技術的根拠（外部資料の引用・数値・条件式・規範）を、複数の設計文書に
書かない。** 1 箇所を正本と決め、他の文書からは節見出しの名前で参照する。

複数箇所に同じ内容があると、1 箇所を直しても残りが古いまま残る。この食い違いは、
文書を通読しても見つからない（離れた 2 箇所を同時に突き合わせられないため）。
見つかるのは `grep` を実行したときだけで、たいていは次のレビューまで残る。

正本をどこに置くかは、その根拠が支えている決定がどの文書にあるかで決める。
技術選定の理由はアーキテクチャ設計書が正本になる。機能ごとの挙動の根拠は
機能設計書側に置く。

## レイヤードアーキテクチャの設計

### 各レイヤーの責務

**UIレイヤー (CLI / TUI)**:
```cpp
// 責務: ユーザー入力の受付とバリデーション
class Cli {
public:
    // OK: サービスレイヤーを呼び出す
    void addTask(std::string_view title) {
        auto task = taskService_.create(title);
        std::cout << "Created: " << task.id() << '\n';
    }

private:
    TaskService& taskService_;
    // NG: リポジトリを直接保持する
    // TaskRepository& repo_; ← ❌
};
```

**サービスレイヤー**:
```cpp
// 責務: ビジネスロジックの実装
class TaskService {
public:
    Task create(std::string_view title) {
        auto task = Task{title, estimatePriority(title)};
        repo_.save(task);
        return task;
    }

private:
    TaskRepository& repo_;
    Priority estimatePriority(std::string_view title);
};
```

**データレイヤー (Repository)**:
```cpp
// 責務: データの永続化
class TaskRepository {
public:
    void save(const Task& task);
    std::optional<Task> findById(TaskId id) const;
};
```

## ヘッダ / 実装の分離

インターフェースと実装を分離し、ビルド時間を最小化します:

```
include/
  task_service.hpp   ← 公開API（依存するのはこちら）
src/
  task_service.cpp   ← 実装詳細
```

抽象インターフェースは純粋仮想関数または Concept で表現します:

```cpp
// Concept による抽象化 (C++20)
template<typename R>
concept TaskRepo = requires(R r, const Task& t) {
    { r.save(t) } -> std::same_as<void>;
    { r.findById(TaskId{}) } -> std::same_as<std::optional<Task>>;
};
```

## パフォーマンス要件の設定

### 具体的な数値目標

```
コマンド実行時間: 100ms以内（平均的なPC環境で）
└─ 測定方法: /usr/bin/time -v または std::chrono で計測
└─ 測定環境: CPU Core i5相当、メモリ8GB、SSD

データ処理: 10万件まで1秒以内
└─ 測定方法: Google Benchmark で計測
└─ 許容範囲: 1万件で100ms、10万件で1秒
```

### プロファイリング手法

```bash
# perf によるサンプリング
perf record ./app && perf report

# valgrind / callgrind
valgrind --tool=callgrind ./app

# sanitizer (ビルド時に有効化)
cmake -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined" ..
```

## セキュリティ設計

### データ保護の3原則

1. **最小権限の原則**
```bash
# ファイルパーミッション
chmod 600 ~/.myapp/config.json  # 所有者のみ読み書き
```

2. **入力検証**
```cpp
void validateTitle(std::string_view title) {
    if (title.empty()) {
        throw std::invalid_argument("タイトルは必須です");
    }
    if (title.size() > 200) {
        throw std::invalid_argument("タイトルは200文字以内です");
    }
}
```

3. **機密情報の管理**
```bash
# 環境変数で管理
export MYAPP_API_KEY="xxxxx"  # コード内にハードコードしない
```

```cpp
// getenv 経由で取得し、コードに埋め込まない
const char* apiKey = std::getenv("MYAPP_API_KEY");
if (!apiKey) {
    throw std::runtime_error("MYAPP_API_KEY が設定されていません");
}
```

## スケーラビリティ設計

### データ増加への対応

**想定データ量**: [例: 10万件のレコード]

**対策**:
- データのページネーション (limit/offset)
- 古いデータのアーカイブ
- インデックス最適化 (SQLite インデックス等)

```cpp
// アーカイブ機能の例
class ArchiveService {
public:
    void archiveCompleted(std::chrono::system_clock::time_point olderThan) {
        auto tasks = repo_.findCompletedBefore(olderThan);
        archiveRepo_.saveAll(tasks);
        repo_.deleteMany(tasks | std::views::transform(&Task::id));
    }
};
```

## 依存関係管理

### CMake による管理方針

```cmake
# FetchContent: ソースから取り込む（バージョン固定）
include(FetchContent)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.14.0   # バージョンを必ず固定する
)
FetchContent_MakeAvailable(googletest)

# find_package: システムインストール済みライブラリ
find_package(nlohmann_json 3.11 REQUIRED)
target_link_libraries(myapp PRIVATE nlohmann_json::nlohmann_json)
```

**方針**:
- バージョンは必ずタグまたはコミットハッシュで固定する
- 本番依存とテスト依存を CMake ターゲットで分離する
- システム提供ライブラリは `find_package` を優先し、FetchContent は補助的に使う

## チェックリスト

- [ ] すべての技術選定に理由が記載されている
- [ ] レイヤードアーキテクチャが明確に定義されている
- [ ] ヘッダ / 実装の分離方針が明確である
- [ ] パフォーマンス要件が測定可能である
- [ ] セキュリティ考慮事項が記載されている
- [ ] スケーラビリティが考慮されている
- [ ] バックアップ / 復元戦略が定義されている
- [ ] 依存関係管理のポリシーが明確である (CMakeLists.txt)
- [ ] 技術的根拠が複数の設計文書に重複していない（同じ内容を `grep` で引いて 1 箇所か確認する）
- [ ] テスト戦略が定義されている (Google Test)
- [ ] 静的解析設定が定義されている (clang-tidy / clang-format)
