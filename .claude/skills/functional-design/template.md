# 機能設計書 (Functional Design Document)

## 分割方針

現時点では分割していない（理由: 本文が約[行数]行で、検討の目安である
1000行に達していないため）。

[本節は必ず記載し、省略しないこと。
ドキュメントをサブドキュメントへ分割した場合は、採用した分割規則を記載する。分割していない場合も、「分割していない」旨を明記する。
なお、目安の行数は分割を検討し始める基準であり、行数に達していても独立した見出しブロックとして切り出せない場合は、無理に分割しない。]

## システム構成図

本図は**責務のかたまりとレイヤーの積み重なり**を示す。
1 つのブロックが 1 つのクラスに対応するとは限らない。
型としての構造(所有関係・インターフェースの実現・どのクラスがどの型を持つか)は
「コンポーネント設計」のクラス図で示す。

> `Cli` / `Service` / `Repository` はレイヤーの役割を示す仮の名前。実際のドメインに合わせて `TaskService` / `TaskRepository` のように具体名にリネームする。

```mermaid
flowchart TB
    subgraph app["実行バイナリ"]
        Main["[アプリ名]<br/>[役割]"]
    end

    subgraph cli["CLIレイヤー"]
        Cli["入力の受付<br/>[責務の要約]"]
    end

    subgraph service["サービスレイヤー"]
        Service["[責務名]<br/>[責務の要約]"]
    end

    subgraph data["データレイヤー"]
        Repository["[責務名]<br/>[責務の要約]"]
    end

    subgraph common["共通基盤"]
        Common["ログ・エラー型"]
    end

    Main --> Cli
    Cli --> Service
    Service --> Repository

    cli -.-> common
    service -.-> common
    data -.-> common
```

### 責務ブロックと実装クラスの対応

> 図のブロックは責務の単位、下表の右列は型の単位。1 対 1 とは限らないため、両者の対応を明示する。

| 責務ブロック | 実装クラス |
|-------------|-----------|
| [責務ブロック1] | `[Class1]` / `[Class2]` |
| [責務ブロック2] | `[Class3]` |

### レイヤー間の規則

> 「なぜこの層構造なのか」を、破ってはいけない規則として書く。根拠には PRD の要件 ID を書き、
> 実装時に規則だけを見て判断できるようにする。

| 規則 | 根拠 |
|------|------|
| **[上位レイヤー]は[下位レイヤー]を直接呼ばない**。必ず[中間レイヤー]を経由する | [F-XX / 理由] |
| 下位レイヤーは上位レイヤーのヘッダを include しない | 依存の一方向性 |
| 共通基盤は全レイヤーから参照してよいが、**共通基盤から上位レイヤーを呼ばない** | [ロック階層 / 循環依存の回避] |

## 技術スタック

> プロジェクト全体の技術選定は `docs/design/architecture.md` を参照。ここでは今回の機能で新規に追加する技術・ライブラリのみ記載する。

| 分類 | 技術 | 選定理由 |
|------|------|----------|
| 言語 | C++20 | [理由] |
| ビルド | CMake 3.20+ | [理由] |
| テスト | Google Test | [理由] |
| シリアライズ | [nlohmann/json 等] | [理由] |

## データモデル定義

### エンティティ: [エンティティ名]

```cpp
using [EntityName]Id = std::string;  // 型エイリアスでIDの意味を明確化

enum class [StatusEnum] { k[Value1], k[Value2] };

struct [EntityName] {
    [EntityName]Id id;                       // UUID
    [type] [field1];                         // [説明]
    std::optional<[type]> [field2];          // オプション、[説明]
    std::chrono::system_clock::time_point createdAt;
    std::chrono::system_clock::time_point updatedAt;
};
```

**制約**:
- [制約1]
- [制約2]

### ER図

```mermaid
erDiagram
    ENTITY1 {
        string id PK
        string field1
        datetime createdAt
    }
    ENTITY2 {
        string id PK
        string entity1Id FK
        string field1
    }

    ENTITY1 ||--o{ ENTITY2 : has
```

## コンポーネント設計

本章は次の構成をとる。

1. **クラス図（全体構造）**: クラス名と関連のみ。レイヤーをまたぐ依存の全体像を把握するためのもの
2. **レイヤーごとの節**: `---` で区切られた 1 つの領域に、そのレイヤーのクラス図（属性・操作つき）と、
   そのレイヤーに属するクラスの詳細（責務・インターフェース・依存関係）をまとめる。
   図と説明を往復せずに、1 つの層を読み切れるようにするための構成である

### クラス図（全体構造）

> **属性・操作は省略し、クラスとレイヤーの関係のみを示す。**
> 各クラスの内部構造は各レイヤーの節の「クラス図」に記載する。

```mermaid
classDiagram
    namespace CLIレイヤー {
        class Cli
    }

    namespace サービスレイヤー {
        class Service
        class Helper
    }

    namespace データレイヤー {
        class Repository {
            <<interface>>
        }
        class FileRepository
    }

    namespace 共通基盤 {
        class Logger
    }

    Cli --> Service
    Service *-- Helper
    Service --> Repository
    FileRepository ..|> Repository
```

**図の読み方**:

- 本図は**全クラスと全関連を省略なく収録する**。クラスがどのレイヤーに属し、どの関連が存在するかは本図が基準となる
- 次のクラスは、同一レイヤー内の別クラスに所有される実装細部である。**レイヤー間の依存を追うときは読み飛ばしてよい**:
  `[Class1]` / `[Class2]`
- 共通基盤(`Logger` 等)は全レイヤーから参照されるため、**各レイヤーから共通基盤への関連線は引かない**

**関連の種類の読み方**:

| 記法 | 意味 | 本設計での例 |
|------|------|-------------|
| `*--` | コンポジション(所有し、生存期間を共にする) | `Service *-- Helper` |
| `o--` | 集約(参照を保持するが所有しない) | `[例]` |
| `-->` | 参照・利用(メンバとして参照を保持する) | `Cli --> Service` |
| `..>` | 一時的な依存(戻り値・引数・局所変数としてのみ現れる) | `[例]` |
| `..\|>` | インターフェースの実現 | `FileRepository ..\|> Repository` |

---

### [レイヤー名1]

#### クラス図

> **属性・操作を省略せずに記載する。** 全体構造図と違い、この図だけで実装に必要な
> メンバとシグネチャが分かる粒度にする。

```mermaid
classDiagram
    class Service {
        -Repository& repo_
        -Helper helper_
        -Logger& log_
        +method1(params) ReturnType
        -method2(params) ReturnType
        +staticMethod()$ ReturnType
    }

    class Helper {
        +method1(params) ReturnType
    }

    class StatusEnum {
        <<enumeration>>
        kValue1
        kValue2
    }

    Service *-- Helper
    Service ..> StatusEnum
```

> `$` はスタティックメンバを表す。

#### [クラス名1]

**説明**: [このクラスが何をするかを1〜3文で。コード側にはこの説明を書かない
（development-guidelines.md「コメント規約」参照）。ここが唯一の置き場所]

**責務**:
- [責務1]
- [責務2]

**インターフェース**:
```cpp
class [ComponentName] {
public:
    [ReturnType] [method1]([params]);
    [ReturnType] [method2]([params]);

private:
    [Dependency]& dep_;
};
```

**メソッド一覧**（公開メソッドごとに記載。コード側の`@param`/`@return`/
`@throws`に代わるもの）:

| メソッド | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `method1` | [param1: 何を渡すか] | [戻り値が表すもの] | [どの例外またはエラー値がいつ返るか（種別は「エラーハンドリング」の表を参照）。失敗しないなら「-」] |
| `method2` | ... | ... | ... |

**依存関係**: `[依存先1]` / `[依存先2]`

**設計上の要点**:
- [設計判断とその理由。要件 ID (F-XX) を添える]
- [代替案を採らなかった理由]

#### [クラス名2]

（同じ構成を、このレイヤーに属するクラスの数だけ繰り返す）

---

### [レイヤー名2]

#### クラス図

（同上）

#### [クラス名3]

（同上）

---

## 主要フロー（シーケンス図）

### [ユースケース1]

```mermaid
sequenceDiagram
    actor User
    participant Cli
    participant Service
    participant Repository

    User->>Cli: [action]
    activate Cli
    Cli->>Service: [method]
    activate Service
    Service->>Repository: [method]
    activate Repository
    Repository-->>Service: [response]
    deactivate Repository
    Service-->>Cli: [response]
    deactivate Service
    Cli-->>User: [result]
    deactivate Cli
```

**フロー説明**:
1. [ステップ1]
2. [ステップ2]
3. [ステップ3]

## 状態遷移図（該当する場合）

> 画面を持つ製品では画面遷移、持たない製品では**長命な資源（セッション・接続・マウント・デバイス占有など）が
> 取りうる状態と遷移**を記載する。画面が無いプロダクトでこの章を「画面遷移図」と題さないこと。

### [対象の名前]のライフサイクル

```mermaid
stateDiagram-v2
    [*] --> State1
    State1 --> State2 : [遷移条件]
    State1 --> [*] : [失敗条件] → [終了時の振る舞い]
    State2 --> State3 : [遷移条件]
    State3 --> [*] : [終了処理]

    note right of State3
        [その状態での振る舞いの補足]
    end note
```

## API設計（該当する場合）

### HTTP API の場合（Crow / Drogon 等使用時）

#### [エンドポイント1]

```
POST /api/[resource]
```

**リクエスト**:
```json
{
  "[field]": "[value]"
}
```

**レスポンス**:
```json
{
  "id": "uuid",
  "[field]": "[value]"
}
```

**エラーレスポンス**:
- 400 Bad Request: [条件]
- 404 Not Found: [条件]
- 500 Internal Server Error: [条件]

### ライブラリ公開 API の場合

```cpp
// include/[module]/[class].hpp
namespace [ns] {

class [ClassName] {
public:
    [ReturnType] [method1]([params]);
    [[nodiscard]] [ReturnType] [method2]([params]) const;
};

} // namespace [ns]
```

## アルゴリズム設計（該当する場合）

### [アルゴリズム名]

**目的**: [説明]

**計算ロジック**:

#### ステップ1: [ステップ名]
- [詳細説明]
- 計算式: `[式]`
- スコア範囲: 0-100点

#### ステップ2: [ステップ名]
- [詳細説明]
- 計算式: `[式]`
- スコア範囲: 0-100点

#### ステップ3: 総合スコア計算
- 加重平均: `総合スコア = (ステップ1 × 重み1) + (ステップ2 × 重み2)`
- 重み配分:
  - ステップ1: [%]
  - ステップ2: [%]

#### ステップ4: 分類
- [分類1]: スコア >= [閾値]
- [分類2]: [閾値] <= スコア < [閾値]
- [分類3]: スコア < [閾値]

**実装例**:
```cpp
[ReturnType] [algorithmName]([params]) {
    const int score1 = [calculation];
    const int score2 = [calculation];
    const double totalScore = score1 * weight1 + score2 * weight2;

    if (totalScore >= threshold1) return [分類1];
    if (totalScore >= threshold2) return [分類2];
    return [分類3];
}
```

## UI設計（該当する場合）

### テーブル表示

**表示項目**:
| 項目 | 説明 | フォーマット |
|------|------|-------------|
| [項目1] | [説明] | [フォーマット] |
| [項目2] | [説明] | [フォーマット] |

### カラーコーディング

**ステータスの色分け**:
- [色1]: [ステータス1]（例: 緑 = 完了）
- [色2]: [ステータス2]（例: 黄 = 進行中）
- [色3]: [ステータス3]（例: 白 = 未着手）

**優先度の色分け**（該当する場合）:
- [色1]: [優先度1]（例: 赤 = 高）
- [色2]: [優先度2]（例: 黄 = 中）
- [色3]: [優先度3]（例: 青 = 低）

### インタラクティブモード（該当する場合）

**操作フロー**:
1. [操作1]
2. [操作2]
3. [操作3]

## ファイル構造（該当する場合）

**データ保存形式**:
```
[directory]/
├── [file1].json    # [説明]
└── [file2].json    # [説明]
```

**ファイル内容例**:
```json
{
  "[field]": "[value]"
}
```

**C++ シリアライズ方針**:
- 使用ライブラリ: [nlohmann/json 等]
- `enum class` ↔ 文字列変換: [変換関数名]
- `std::chrono::time_point` ↔ ISO 8601 変換: [変換関数名]

## パフォーマンス最適化

> プロジェクト全体のパフォーマンス要件（数値目標・プロファイリング手法）は `docs/design/architecture.md` を参照。ここでは今回の機能固有の最適化観点のみ記載する。

- [最適化1]: [説明]
- [最適化2]: [説明]

## セキュリティ考慮事項

> データ保護の一般原則は `docs/design/architecture.md` を参照。ここでは今回の機能固有のリスクと対策のみ記載する。

- [考慮事項1]: [対策]
- [考慮事項2]: [対策]

## エラーハンドリング

### エラーの分類

> 通知手段（例外か、`Result` のようなエラー値か）は `docs/design/development-guidelines.md` の
> 選択に従う。例外なら例外クラス、エラー値ならその種別（列挙子など）を「通知手段」列に書く。
> 「メソッド一覧」の「失敗時」欄はこの表の種別を参照する。

| エラー種別 | 通知手段 | ユーザーへの表示 |
|-----------|-----------|-----------------|
| [種別1] | [`std::invalid_argument` / `Error::kValidation` 等] | [メッセージ] |
| [種別2] | [`std::runtime_error` / `Error::kIo` 等] | [メッセージ] |
| [種別3（ドメイン固有）] | [`NotFoundError`（`std::runtime_error` 派生）/ `Error::kNotFound` 等] | [メッセージ] |

## テスト戦略

### ユニットテスト（Google Test）
- [対象クラス / 関数1]
- [対象クラス / 関数2]

### 統合テスト
- [シナリオ1]
- [シナリオ2]

### E2Eテスト
- [シナリオ1]
- [シナリオ2]
