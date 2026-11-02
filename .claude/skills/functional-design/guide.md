# 機能設計書作成ガイド

このガイドは、プロダクト要求定義書(PRD)に基づいて機能設計書を作成するための実践的な指針を提供します。

## 機能設計書の目的

機能設計書は、PRDで定義された「何を作るか」を「どう実現するか」に落とし込むドキュメントです。

**主な内容**:
- システム構成図（責務のかたまりとレイヤーの積み重なり）
- データモデル
- コンポーネント設計（全体構造のクラス図 → レイヤーごとのクラス図とクラス詳細）
- アルゴリズム設計（該当する場合）
- UI設計
- エラーハンドリング

**図の役割分担**（混同しないこと）:

| 図 | 答える問い | 粒度 |
|----|-----------|------|
| システム構成図 | この製品はどんな責務のかたまりでできていて、どう積み重なっているか | 責務の単位（クラスと 1 対 1 とは限らない） |
| クラス図（全体構造） | どのクラスがどのレイヤーに属し、どのクラスと関連するか | クラスの単位。**属性・操作は省略** |
| レイヤークラス図 | そのレイヤーのクラスはどんなメンバ・シグネチャを持つか | クラスの単位。**属性・操作を省略しない** |

## 作成の基本フロー

### ステップ1: PRDの確認

機能設計書を作成する前に、必ずPRDを確認します。

```
Claude CodeにPRDから機能設計書を作成してもらう際のプロンプト例:

PRDの内容に基づいて機能設計書を作成してください。
特に優先度P0(MVP)の機能に焦点を当ててください。
```

### ステップ2: システム構成図の作成

#### 責務のかたまりとレイヤーの積み重なりを示す

システム構成図が答えるべき問いは「**この製品はどんな責務のかたまりでできていて、それがどう積み重なっているか**」です。Mermaid の `flowchart TB` で記述し、`subgraph` でレイヤーを表現します。

**このセクションで示さないもの**（後述のクラス図で示す）:
- クラス内部の構造（属性・操作・可視性）
- 型としての関係（所有・集約・インターフェースの実現）
- どのクラスがどの型をメンバとして持つか

**重要**: ノードは**責務の単位**であって、クラスの単位ではありません。1 つのブロックが複数のクラスで実装されることも、1 つのクラスが複数のブロックにまたがることもあります。この点は図の冒頭に明記してください。

**例**:
```mermaid
flowchart TB
    subgraph app["実行バイナリ"]
        Cli["myapp<br/>CLI 本体"]
        Report["myapp-report<br/>集計 CLI"]
    end

    subgraph service["サービスレイヤー"]
        TaskOps["タスク操作<br/>作成・更新・削除の整合性"]
        Priority["優先度推定<br/>スコア計算と分類"]
    end

    subgraph data["データレイヤー"]
        Store["永続化<br/>JSON の読み書き・排他制御"]
    end

    subgraph common["共通基盤"]
        Common["ログ・エラー型"]
    end

    Cli --> TaskOps
    Report --> Store
    TaskOps --> Priority
    TaskOps --> Store

    service -.-> common
    data -.-> common
```

**ポイント**:
- 責務や補足は `Cli["Cli<br/>引数解析・メイン制御"]` のように改行付きラベル（`<br/>`）で示す
- レイヤーのまとまりは `subgraph レイヤーID["レイヤー名"] ... end` でグルーピングする
- 実行バイナリが複数ある場合は `subgraph app["実行バイナリ"]` として先頭に置き、どのバイナリがどこまでの層を使うかを示す
- 外部ライブラリへの依存がある場合は `subgraph external["外部ライブラリ"] ... end` として別枠に分離する
- 依存関係は `-->`（実線）、全レイヤーから参照される共通基盤への線は `-.->`（点線）でレイヤー単位にまとめる

#### 「責務ブロックと実装クラスの対応」表を必ず添える

図のブロックが責務の単位である以上、それが**どのクラスとして実装されるか**を別途示さないと、図とコードが結びつきません。図の直後に対応表を置いてください。

```markdown
### 責務ブロックと実装クラスの対応

| 責務ブロック | 実装クラス |
|-------------|-----------|
| タスク操作 | `TaskService` |
| 優先度推定 | `PriorityEstimator` |
| 永続化 | `TaskRepository` / `JsonCodec` |
| ログ・エラー型 | `Logger` / `Sink` 階層 / `Result` / `Error` |
```

#### 「レイヤー間の規則」表を必ず添える

図は「現状こうなっている」を示すだけで、「**なぜそうなのか、何を破ってはいけないのか**」を伝えません。実装中に迷ったときに規則だけを見て判断できるよう、根拠つきで明文化してください。根拠には PRD の要件 ID を書きます。

```markdown
### レイヤー間の規則

| 規則 | 根拠 |
|------|------|
| **CLI レイヤーはデータレイヤーを直接呼ばない**。必ずサービスレイヤーを経由する | F-05 が入力検証とビジネスルールをサービス層に集約することを要求するため |
| 下位レイヤーは上位レイヤーのヘッダを include しない | 依存の一方向性 |
| 共通基盤は全レイヤーから参照してよいが、**共通基盤から上位レイヤーを呼ばない** | 循環依存の回避。`Logger` は最内 |
```

**書くべき規則の見つけ方**:
- PRD に「単体で動作する」「将来この層を差し替える」といった要件があれば、それは層の境界を固定する規則になる
- 排他制御・ロック順序がある場合、どの層が最内かは規則として書かないと守られない
- 「下位レイヤーが上位レイヤーの概念を解釈しない」という制約（例: キャッシュ層がファイル形式を知らない）は、書かないと容易に破られる

### ステップ3: データモデル定義

#### C++ struct / class で明確に

データモデルは C++ の struct または class で定義します。

**基本的な Task 型の例**:
```cpp
using TaskId = std::string;  // development-guidelines の型エイリアス方針に従う

enum class TaskStatus { kTodo, kInProgress, kCompleted };
enum class TaskPriority { kLow, kMedium, kHigh };

struct StatusChange {
    TaskStatus from;
    TaskStatus to;
    std::chrono::system_clock::time_point changedAt;
};

struct Task {
    TaskId id;                                // UUID v4
    std::string title;                       // 1-200文字
    std::optional<std::string> description;  // オプション
    TaskStatus status;
    TaskPriority priority;
    std::optional<TaskPriority> estimatedPriority;  // 自動推定された優先度
    std::optional<std::chrono::system_clock::time_point> dueDate;
    std::chrono::system_clock::time_point createdAt;
    std::chrono::system_clock::time_point updatedAt;
    std::vector<StatusChange> statusHistory;
};
```

**重要なポイント**:
- 各フィールドにコメントで説明を追加
- 制約（文字数、形式など）を明記
- オプションフィールドには `std::optional` を使用
- `enum class` で名前空間汚染を防ぐ

#### ER図の作成

複数のエンティティがある場合、ER図で関連を示します。

```mermaid
erDiagram
    TASK {
        string id PK
        string title
        string status
        datetime createdAt
    }
    SUBTASK {
        string id PK
        string taskId FK
        string title
    }
    TAG {
        string id PK
        string name
    }

    TASK ||--o{ SUBTASK : has
    TASK ||--o{ TAG : has
```

### ステップ4: コンポーネント設計

#### 章全体の構成

コンポーネント設計は**2 段階のクラス図 + レイヤー別のクラス詳細**で構成します。章の冒頭にこの構成を明記してください。

```markdown
## コンポーネント設計

本章は次の構成をとる。

1. **クラス図（全体構造）**: クラス名と関連のみ。レイヤーをまたぐ依存の全体像を把握するためのもの
2. **レイヤーごとの節**: `---` で区切られた 1 つの領域に、そのレイヤーのクラス図（属性・操作つき）と、
   そのレイヤーに属するクラスの詳細（責務・インターフェース・依存関係）をまとめる。
   図と説明を往復せずに、1 つの層を読み切れるようにするための構成である
```

**この構成を採る理由**: クラス数が増えると、1 枚のクラス図に属性・操作まで詰め込んだ図は
「全体を俯瞰する」用途にも「実装の詳細を引く」用途にも使えなくなります。**俯瞰用と実装用を
別の図に分離**し、実装用の図はその説明文と同じ場所に置く、というのが狙いです。

**この構成（1ファイル内の`---`区切り）は、機能設計書全体が1ファイルに収まる規模を
前提にしています。** 機能設計書自体が肥大化する場合は、後述「サブドキュメントへの
分割方針」に従い、例えば「4-2. レイヤーごとの節」「4-3. クラス詳細」の内容を
レイヤー単位でサブドキュメントへ分割してよい。書く内容（クラス図・説明・責務・
インターフェース・メソッド一覧・依存関係・設計上の要点）自体は変わらない。

#### 4-1. クラス図（全体構造）

**属性・操作を省略し、クラス名とレイヤーの関係だけ**を示します。目的はレイヤーをまたぐ依存の全体像の把握です。

```mermaid
classDiagram
    namespace CLIレイヤー {
        class Cli
        class OutputFormatter
    }

    namespace サービスレイヤー {
        class TaskService
        class PriorityEstimator
    }

    namespace データレイヤー {
        class TaskRepository {
            <<interface>>
        }
        class JsonTaskRepository
        class JsonCodec
    }

    namespace 共通基盤 {
        class Logger
    }

    Cli --> TaskService
    Cli *-- OutputFormatter
    TaskService *-- PriorityEstimator
    TaskService --> TaskRepository
    JsonTaskRepository ..|> TaskRepository
    JsonTaskRepository --> JsonCodec
```

**必ず添える 2 つの説明**:

1. **図の読み方** — 図の網羅性と、読み飛ばしてよいクラスを明示する

```markdown
**図の読み方**:

- 本図は**全クラスと全関連を省略なく収録する**。クラスがどのレイヤーに属し、どの関連が存在するかは本図が基準となる
- 次のクラスは、同一レイヤー内の別クラスに所有される実装細部である。**レイヤー間の依存を追うときは読み飛ばしてよい**:
  `OutputFormatter` / `JsonCodec`
- 共通基盤(`Logger` 等)は全レイヤーから参照されるため、**各レイヤーから共通基盤への関連線は引かない**。
  `Logger` に関連線が無いのはこのためである
```

「読み飛ばしてよいクラス」を挙げるのは、**網羅性（全クラスを載せる）と可読性（重要な依存だけ追いたい）を両立させる**ためです。載せない選択をすると図が基準として使えなくなるので、載せたうえで重み付けします。

2. **関連の種類の読み方** — 記法と本設計での実例を対応させる

```markdown
| 記法 | 意味 | 本設計での例 |
|------|------|-------------|
| `*--` | コンポジション(所有し、生存期間を共にする) | `TaskService *-- PriorityEstimator` |
| `o--` | 集約(参照を保持するが所有しない) | `Snapshot o-- MetadataTree` |
| `-->` | 参照・利用(メンバとして参照を保持する) | `Cli --> TaskService` |
| `..>` | 一時的な依存(戻り値・引数・局所変数としてのみ現れる) | `Factory ..> Product` |
| `..\|>` | インターフェースの実現 | `JsonTaskRepository ..\|> TaskRepository` |
```

凡例だけでなく**本設計での実例**を併記するのが要点です。抽象的な説明では、読み手が個々の矢印を判断できません。表内で `..|>` を書くときはパイプをエスケープ（`..\|>`）します。

#### 4-2. レイヤーごとの節

レイヤーを `###`、その中の「クラス図」と各クラスの詳細を `####` に置き、レイヤーの節どうしは `---` で区切ります。

```markdown
---

### サービスレイヤー

#### クラス図
（このレイヤーのクラス図。属性・操作つき）

#### TaskService
（説明 / 責務 / インターフェース / メソッド一覧 / 依存関係 / 設計上の要点）

#### PriorityEstimator
（同上）

---

### データレイヤー
...
```

**レイヤークラス図では属性・操作を省略しません。** この図だけで実装に必要なメンバとシグネチャが分かる粒度にします。

```mermaid
classDiagram
    class TaskService {
        -TaskRepository& repo_
        -PriorityEstimator estimator_
        -Logger& log_
        +create(title: string_view) Result~Task~
        +list(filter: FilterOptions) Result~vector~Task~~
        +update(id: TaskId, data: UpdateData) Result~Task~
        +remove(id: TaskId) Result~void~
        -validate(title: string_view)$ Result~void~
    }

    class PriorityEstimator {
        +estimate(task: Task) TaskPriority
        -deadlineScore(due: optional~time_point~)$ int
        -ageScore(created: time_point)$ int
    }

    class FilterOptions {
        +optional~TaskStatus~ status
        +optional~TaskPriority~ priority
    }

    TaskService *-- PriorityEstimator
    TaskService ..> FilterOptions
```

図の直後に、記法の補足があれば注記を添えます（例: `> `$` はスタティックメンバを表す。`）。

**ポイント**:
- 可視性は `-`（private）/ `+`（public）/ `#`（protected）で表現する
- 参照メンバ（`TaskRepository&` など）は `-->`、値として保持するメンバは `*--`、生存期間を共有しない集約は `o--`
- 継承・インターフェース実装は `--|>`（継承）/ `..|>`（実装）
- テンプレート型は Mermaid の構文上 `<>` が使えないため `vector~Task~` のように `~` で囲む。入れ子は `Result~vector~Task~~`
- `<<interface>>` / `<<enumeration>>` のステレオタイプでインターフェースと列挙型を明示する
- **そのレイヤーに属するクラスだけを描く**。他レイヤーのクラスは、関連の相手として名前が出るとしても定義を再掲しない（全体構造図が基準）

#### 4-3. クラス詳細（レイヤーごとの節の中に配置）

クラス詳細は独立した章にせず、**そのクラスが属するレイヤーの節の中**に置きます。各クラスは次の 6 項目で記述します。

````markdown
#### TaskService

**説明**: タスクの作成・更新・削除を受け付け、保存前に入力検証と優先度の自動推定を適用する。

**責務**:
- タスクの生成・更新・削除における不変条件を保証する
- 優先度の自動推定を適用する (F-07)

**インターフェース**:
```cpp
class TaskService {
public:
    TaskService(TaskRepository& repo, Logger& log);

    Result<Task> create(std::string_view title);
    [[nodiscard]] Result<std::vector<Task>> list(const FilterOptions& filter = {}) const;
    Result<Task> update(const TaskId& id, const UpdateData& data);
    Result<void> remove(const TaskId& id);

private:
    static Result<void> validate(std::string_view title);

    TaskRepository&   repo_;
    PriorityEstimator estimator_;
    Logger&           log_;
};
```

**メソッド一覧**:

| メソッド | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `create` | title: 1〜200 文字のタイトル | 保存済みの `Task`（優先度推定済み） | タイトルが範囲外なら検証エラー |
| `list` | filter: 絞り込み条件（省略時は全件） | 条件に一致する `Task` の一覧 | 保存先が読めなければ入出力エラー |
| `update` | id: 対象、data: 変更内容 | 更新後の `Task` | id が存在しなければ未検出エラー |
| `remove` | id: 対象 | - | id が存在しなければ未検出エラー |

**依存関係**: `TaskRepository` / `PriorityEstimator` / `Logger`

**設計上の要点**:
- `PriorityEstimator` は状態を持たないが、テストで差し替えられるよう値メンバとして保持する
- 検証失敗は例外ではなく `Result<void>` で返す（→ エラーハンドリング）
````

**6 項目それぞれの書き方**:

| 項目 | 書くこと | よくある失敗 |
|------|---------|-------------|
| **説明** | このクラスが「何をするか」を 1〜3 文で。コード側にはこの説明を書かない（development-guidelines の「コメント規約」）ため、ここが唯一の置き場所 | 責務欄と同じ内容を繰り返す。説明は「何をするか」、責務は「何を保証するか」で書き分ける |
| **責務** | このクラスが「何を保証するか」。関連する要件 ID (F-XX) を添える | メソッド名の羅列になる（インターフェース欄と重複する） |
| **インターフェース** | 実際に書けるレベルの C++ 宣言。メンバ変数も含める | シグネチャが曖昧で、引数の型が決まっていない |
| **メソッド一覧** | 公開メソッドごとに、引数の意味・戻り値の意味・失敗時の通知（どの例外またはエラー値がいつ返るか）。コード側の `@param` / `@return` / `@throws` に代わるもの | 戻り値が無い・失敗しないメソッドの欄を空にする（「書き忘れ」と区別できないため「-」と書く） |
| **依存関係** | 依存先クラスを `/` 区切りで列挙。依存が無ければ「なし」と書く | 空欄にする（「書き忘れ」と「依存が無い」が区別できない） |
| **設計上の要点** | **なぜその設計にしたか**。採らなかった代替案とその理由 | 省略する。ここが無いと、後から読んだ人が「もっと簡単にできる」と誤って壊す |

**設計上の要点**は最も価値が高く、最も省略されやすい項目です。次のようなことを書きます。

- ある判定を 1 箇所に集約した理由（散らばると片方だけ更新される事故が起きる、など）
- 値渡し／参照渡しの選択理由、所有権をどこに置いたかの理由
- 将来の拡張（P1 要件）のために今の構造に入れてある「余地」がどこか
- 仕様上まぎらわしい 2 つの値を、意図的に別々に計算している理由

### ステップ5: アルゴリズム設計（該当する場合）

複雑なロジック（例: 優先度自動推定）は詳細に設計します。

#### 優先度自動推定アルゴリズムの例

**目的**: タスクの期限、作成日時、ステータスから優先度を自動推定

**計算ロジック**:

##### ステップ1: 期限スコア計算（0-100点）
```
- 期限超過: 100点（最高）
- 期限まで0-3日: 90点
- 期限まで4-7日: 70点
- 期限まで8-14日: 50点
- 期限まで15日以上: 30点
- 期限設定なし: 20点
```

**計算式**:
```cpp
int calculateDeadlineScore(
    std::optional<std::chrono::system_clock::time_point> dueDate)
{
    if (!dueDate) return 20;

    const auto now = std::chrono::system_clock::now();
    const auto days = std::chrono::duration_cast<std::chrono::days>(
        *dueDate - now).count();

    if (days < 0)   return 100;
    if (days <= 3)  return 90;
    if (days <= 7)  return 70;
    if (days <= 14) return 50;
    return 30;
}
```

##### ステップ2: 経過時間スコア計算（0-100点）
```
- 作成から30日以上: 100点
- 作成から21-29日: 80点
- 作成から14-20日: 60点
- 作成から7-13日: 40点
- 作成から7日未満: 20点
```

**計算式**:
```cpp
int calculateAgeScore(std::chrono::system_clock::time_point createdAt) {
    const auto now = std::chrono::system_clock::now();
    const auto days = std::chrono::duration_cast<std::chrono::days>(
        now - createdAt).count();

    if (days >= 30) return 100;
    if (days >= 21) return 80;
    if (days >= 14) return 60;
    if (days >= 7)  return 40;
    return 20;
}
```

##### ステップ3: ステータススコア計算（0-100点）
```
- 進行中 (kInProgress): 100点
- 未着手 (kTodo): 50点
- 完了 (kCompleted): 0点
```

**計算式**:
```cpp
int calculateStatusScore(TaskStatus status) {
    switch (status) {
        case TaskStatus::kInProgress: return 100;
        case TaskStatus::kTodo:       return 50;
        case TaskStatus::kCompleted:  return 0;
    }
    return 0;
}
```

##### ステップ4: 総合スコアと優先度分類

**加重平均**:
```
総合スコア = (期限スコア × 50%) + (経過時間スコア × 20%) + (ステータススコア × 30%)
閾値: 70点以上 → High / 40-70点 → Medium / 40点未満 → Low
```

**完全な実装例**:
```cpp
class PriorityEstimator {
public:
    TaskPriority estimate(const Task& task) const {
        const double score =
            calculateDeadlineScore(task.dueDate) * 0.5 +
            calculateAgeScore(task.createdAt)    * 0.2 +
            calculateStatusScore(task.status)    * 0.3;

        if (score >= 70.0) return TaskPriority::kHigh;
        if (score >= 40.0) return TaskPriority::kMedium;
        return TaskPriority::kLow;
    }

private:
    int calculateDeadlineScore(...) const;
    int calculateAgeScore(...) const;
    int calculateStatusScore(TaskStatus status) const;
};
```

### ステップ6: 主要フロー（シーケンス図）

主要なユースケースをシーケンス図で表現します。

**タスク追加のフロー**:
```mermaid
sequenceDiagram
    actor User
    participant Cli
    participant TaskService
    participant PriorityEstimator
    participant TaskRepository

    User->>Cli: myapp add "タスク"
    activate Cli
    Cli->>Cli: 入力をバリデーション
    Cli->>TaskService: create(title)
    activate TaskService
    TaskService->>TaskService: Task オブジェクト作成
    TaskService->>PriorityEstimator: estimate(task)
    activate PriorityEstimator
    PriorityEstimator-->>TaskService: TaskPriority::kHigh
    deactivate PriorityEstimator
    TaskService->>TaskRepository: save(tasks)
    activate TaskRepository
    TaskRepository-->>TaskService: 成功
    deactivate TaskRepository
    TaskService-->>Cli: 作成された Task
    deactivate TaskService
    Cli-->>User: "タスクを作成しました (ID: xxx)"
    deactivate Cli
```

### ステップ7: UI設計（該当する場合）

CLIツールの場合、テーブル表示やカラーコーディングを定義します。

#### テーブル表示

```
┌──────────┬──────────────────┬────────────┬──────────┬───────────────┐
│ ID       │ タイトル          │ ステータス   │ 優先度    │ 期限           │
├──────────┼──────────────────┼────────────┼──────────┼───────────────┤
│ 7a5c6ff0 │ 牛乳を買って帰る   │ 未着手      │ 高       │ 2025-11-05    │
│          │                  │            │          │ (あと1日)      │
└──────────┴──────────────────┴────────────┴──────────┴───────────────┘
```

#### カラーコーディング

**ステータスの色分け**:
- 完了 (kCompleted): 緑
- 進行中 (kInProgress): 黄
- 未着手 (kTodo): 白

**優先度の色分け**:
- 高 (High): 赤
- 中 (Medium): 黄
- 低 (Low): 青

### ステップ8: ファイル構造（該当する場合）

データの保存形式を定義します。

**例: CLIツールのデータ保存**:
```
~/.myapp/
├── tasks.json      # タスクデータ
└── config.json     # 設定データ
```

**tasks.json の例**:
```json
{
  "tasks": [
    {
      "id": "7a5c6ff0-5f55-474e-baf7-ea13624d73a4",
      "title": "牛乳を買って帰る",
      "description": null,
      "status": "Todo",
      "priority": "High",
      "estimatedPriority": "Medium",
      "dueDate": "2025-11-05T00:00:00Z",
      "createdAt": "2025-11-04T10:00:00Z",
      "updatedAt": "2025-11-04T10:00:00Z",
      "statusHistory": [
        {
          "from": "Todo",
          "to": "InProgress",
          "changedAt": "2025-11-04T12:00:00Z"
        }
      ]
    }
  ]
}
```

**C++ 側のシリアライズ方針**:
- `nlohmann/json` や `rapidjson` 等を使用
- `enum class` ↔ 文字列の変換関数を明記
- `std::chrono::system_clock::time_point` ↔ ISO 8601 文字列の変換を定義

### ステップ9: エラーハンドリング

エラーの種類と処理方法を定義します。

**通知手段（例外か、`Result` のようなエラー値か）はプロジェクトの開発ガイドラインに
従います。** 機能設計書はその選択を前提に、エラー種別ごとの通知手段と表示を表にします。
「メソッド一覧」の「失敗時」欄は、この表の種別を参照する形で書きます。

以下は本ガイドの例（ステップ 4 の `TaskService`）と同じくエラー値を採用した場合です。
例外を採用する場合は「通知手段」列に例外クラス（`std::invalid_argument` /
`std::runtime_error` 派生の `NotFoundError` など）を書き、トップレベルでキャッチして
exit code に変換する箇所を同じように示します。

| エラー種別 | 通知手段 | ユーザーへの表示 |
|-----------|-----------|-----------------|
| 入力検証エラー | `Error::kValidation` | "タイトルは1-200文字で入力してください" |
| ファイル読み込みエラー | `Error::kIo` | "データファイルが読み込めません" |
| タスクが見つからない | `Error::kNotFound` | "タスクが見つかりません (ID: xxx)" |

エラー値はトップレベル（`Cli::run`）で表示と exit code に変換します。

```cpp
int Cli::run(int argc, char* argv[]) {
    const Result<void> result = dispatch(argc, argv);
    if (result) return EXIT_SUCCESS;

    std::cerr << "[Error] " << result.error().message() << '\n';
    return EXIT_FAILURE;
}
```

### ステップ10: その他のテンプレートセクション（該当する場合）

テンプレートには上記ステップに対応しない項目もあります。それぞれ以下の指針で記載してください。

- **技術スタック**: プロジェクト全体の技術選定は `architecture.md` に譲り、ここでは今回の機能で新規に追加するライブラリ・依存関係のみを記載する
- **状態遷移図**: 状態を持つ対象がある場合に、Mermaid の `stateDiagram-v2`（`[*] --> State` 記法）で記載する。対象は画面に限らない。GUI があれば画面遷移、CLI ならモード遷移やインタラクティブモード、常駐プロセスやデーモンなら**長命な資源（セッション・接続・マウント・デバイス占有など）のライフサイクル**が対象になる。**画面を持たないプロダクトでこの章を「画面遷移図」と題さないこと**。状態名・遷移条件・終了時の振る舞いを図中に書き、要件 ID を添える
- **API設計**: HTTP APIやライブラリ公開APIを追加する機能の場合のみ記載する。エンドポイント/関数シグネチャ・リクエスト/レスポンス例・エラーレスポンスを明記する
- **パフォーマンス最適化**: システム全体のパフォーマンス要件（数値目標・プロファイリング手法）は `architecture.md` に譲り、ここでは今回の機能固有の最適化観点（例: 特定アルゴリズムの計算量、キャッシュ戦略）のみを記載する
- **セキュリティ考慮事項**: データ保護の一般原則は `architecture.md` に譲り、ここでは今回の機能固有のリスクと対策（例: 入力値のサニタイズ、権限チェック）のみを記載する
- **テスト戦略**: `docs/design/test-specification.md` で詳細化するテストケースの方針（ユニット/統合/E2Eのどこに何を配置するか）を簡潔に記載する

## 技術的根拠の置き場所

**同じ技術的根拠（外部資料の引用・数値・条件式・規範）を、複数の設計文書に
書かない。** 1 箇所を正本と決め、他の文書からは節見出しの名前で参照する。

複数箇所に同じ内容があると、1 箇所を直しても残りが古いまま残る。この食い違いは、
文書を通読しても見つからない（離れた 2 箇所を同時に突き合わせられないため）。
見つかるのは `grep` を実行したときだけで、たいていは次のレビューまで残る。

正本をどこに置くかは、その根拠が支えている決定がどの文書にあるかで決める。
機能の挙動を決めている根拠は機能設計書が正本になる。技術選定そのものの理由は
アーキテクチャ設計書側に置く。

## サブドキュメントへの分割方針

機能設計書が肥大化した場合、一部をサブドキュメントへ切り出せる（CLAUDE.md
「サブドキュメント」）。**どこまでの粒度で切り出すか（レイヤー単位・ファイル
単位・横断的な話題単位など）は、プロジェクトの文書構造によって適切な答えが
変わるため、本書では決め打ちしない。**

### 切り出してよい範囲（プロジェクトによらない制約）

- 切り出せるのは、**既に完結した見出しブロック**（`##`/`###`/`####`の
  いずれか）に限る。見出しブロックの境界をまたいで内容を抜き出したり、
  複数の話題が混在する節の一部だけを切り出したりしない
- 切り出しは**既存の文章をそのまま移すだけ**とする。新しい文章を書き起こさない。
  ただし、移動によって指す先が変わる参照の表記を移動先に合わせる書き換えは
  「新しい文章」に当たらず、必須である
- 移した見出しブロックの見出しレベルは、移動先ファイルの構造に合わせて繰り上げてよい
  （例: レイヤー単位で切り出すと、そのファイルではレイヤーが文書全体になるため、
  `####` のクラス詳細を `##` に繰り上げる）。変えてよいのは見出しレベルだけで、
  クラス詳細の 6 項目と「クラス詳細をそのレイヤーの節の中に置く」構成は変えない
- 見出しブロックとして独立して存在しない内容（複数ファイル・複数話題に
  またがる記述の一部として埋め込まれている場合など）を、無理に単位を
  細かくして切り出そうとしない。切り出すと「移動」ではなく「新規の設計
  判断」になり、機械的にできる作業ではなくなる
- 配置は CLAUDE.md「サブドキュメント」の決まりに従う

### 分割方針の記録（プロジェクトごとに決める）

上記の制約を満たす範囲で、**どの粒度まで切り出すか・いつ切り出すかは、
機能設計書自身の「## 分割方針」節に記録する**（テンプレートに用意した節。
生成時点から常に存在させる）。この節には次を書く。

- 採用する粒度（例: レイヤー単位まで／レイヤー内の一部クラスまで／
  データモデル定義やアルゴリズム設計のような横断的な話題単位も対象にする、
  等）
- 切り出しを**検討し始める**トリガーとなる行数の目安（既定は**1000行**。
  プロジェクトの実情に応じて変えてよい）
- 上記の粒度を選んだ根拠（実測した行数・サイズなど）

**行数の目安は「検討を始める基準」であり、達したら機械的にその行で区切る
という意味ではない。** 実際に切り出せるかは前述「切り出してよい範囲」の
制約（既に完結した見出しブロックに限る）が優先する。目安を超えても、
切り出せる独立した見出しブロックが無ければ無理に分割せず、その旨を
理由とともに記録する。

**この節は生成時点から常に存在させ、分割していない間も省略しない。**
「現時点では分割していない（理由: ...）」も明記された状態の1つであり、
文書が育つにつれて実際の分割内容へ書き換えていく。節が「無い」状態を
作らないのは、「まだ小さいので検討していない」のか「検討すべき規模なのに
記録を怠った」のかを、節の有無だけでは区別できないためである。

**`## サブドキュメント`表とは異なる扱いにする。** サブドキュメント化の
要否確認は毎回の作業ごとに完結し、CLAUDE.mdの既存ルールに従って
`.steering/`側の作業ログへ「変更なし（理由）」を記録すれば足りる。
一方`## 分割方針`が表すのは文書自体の累積的な状態であり、後日の別作業
からも参照されるため、`## サブドキュメント`表と同じ「無ければ何もしない」
方式ではなく、常に文書自身へ明記する。

## 機能設計書のレビュー

### レビュー観点

Claude Codeにレビューを依頼します:

```
この機能設計書を評価してください。以下の観点で確認してください:

1. PRDの要件を満たしているか
2. データモデルは具体的か (C++ struct/class で定義されているか)
3. コンポーネントの責務は明確か
4. アルゴリズムは実装可能なレベルまで詳細化されているか
5. エラーハンドリングは網羅されているか
6. C++20 の機能 (std::optional, std::chrono, enum class 等) が適切に使われているか
```

### 構成に関するチェックリスト

- [ ] システム構成図に「責務ブロックと実装クラスの対応」表があるか
- [ ] システム構成図に「レイヤー間の規則」表があり、各規則に根拠（要件 ID）が書かれているか
- [ ] クラス図（全体構造）で属性・操作が省略されているか
- [ ] クラス図（全体構造）が**全クラス・全関連を収録**しているか。レイヤークラス図にだけ現れるクラスが無いか
- [ ] クラス図（全体構造）に「図の読み方」と「関連の種類の読み方」が添えられているか
- [ ] レイヤークラス図で属性・操作が**省略されていない**か
- [ ] レイヤークラス図が、そのレイヤーに属するクラスだけを描いているか
- [ ] クラス詳細が、そのクラスの属するレイヤーの節の中に配置されているか
- [ ] 各クラス詳細に「説明 / 責務 / インターフェース / メソッド一覧 / 依存関係 / 設計上の要点」の 6 項目が揃っているか
- [ ] 「メソッド一覧」が公開メソッドを全件持ち、失敗しないメソッドの「失敗時」欄が「-」になっているか
- [ ] 「依存関係」が空欄でなく、依存が無い場合は「なし」と明記されているか
- [ ] PRD の各要件 ID が、設計のどこかから参照されているか（要件 ID で grep して 0 件のものが無いか）
- [ ] 技術的根拠が複数の設計文書に重複していないか（同じ内容を `grep` で引いて 1 箇所か確認する）
- [ ] サブドキュメントへ移した見出しを、移動元のファイル名やアンカーで指す参照が残っていないか

## まとめ

機能設計書作成の成功のポイント:

1. **PRDとの整合性**: PRDで定義された要件を正確に反映
2. **Mermaid の活用**: 構成図・ER図・クラス図・シーケンス図で視覚的に表現
3. **図の役割を分離する**: 責務の図（システム構成図）、俯瞰用のクラス図（属性・操作なし）、実装用のクラス図（属性・操作あり）を混ぜない
4. **レイヤー単位で読み切れる構成**: レイヤークラス図とそのレイヤーのクラス詳細を同じ節にまとめ、図と説明を往復させない
5. **C++ struct / class 定義**: データモデルを明確に
6. **詳細なアルゴリズム設計**: 複雑なロジックは C++ コードレベルで具体化
7. **レイヤー分離と規則の明文化**: 責務だけでなく「破ってはいけない規則」とその根拠を書く
8. **設計上の要点を省略しない**: 「なぜその設計にしたか」が無いと、後から読んだ人が誤って壊す
9. **実装可能なレベル**: 開発者が迷わず実装できる詳細度
