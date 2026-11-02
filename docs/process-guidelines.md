# スペック駆動開発プロセスガイドライン

このドキュメントは、C++開発向けのスペック駆動開発のプロセスガイドラインです。

---

## 概要

このドキュメントは、**スペック駆動開発**に基づいて C++20 プロジェクトを進めるためのプロセスガイドラインです。Claude Code と連携することで、ドキュメント作成から実装・検証までを一貫したフローで進められます。

### 技術スタック

| 要素 | 採用技術 |
|------|---------|
| 言語 | C++20 |
| コンパイラ | clang-20 (LLVM 20) |
| ビルド | CMake 3.20+ / Ninja（CMakePresets.json で構成を管理） |
| テスト | Google Test |
| コード品質 | clang-format / clang-tidy |
| 実行環境 | devcontainer |

### スペック駆動開発とは

「何を作るか」を先にドキュメントで定義してから実装するアプローチです。

```
ドキュメント作成 → 作業計画 → 文書の更新 → 実装 → 検証 → 文書の確認
```

### ドキュメントの種類

| 種類 | 場所 | 役割 | ライフサイクル |
|------|------|------|--------------|
| 要求定義書 | `docs/prd/` | ユーザーの要求 | ユーザーが文面を承認したときだけ変える |
| 開発計画書・課題管理表 | `docs/plan/` | どの順で作るか（マイルストーン・状態・残っている作業）と、決まっていないこと | 開発計画書は初回の作成のときだけユーザーが承認し、その後の修正と進捗の記録は AI が反映して報告する。課題管理表は、未決と判断したら行を足し、決まったら行を消す |
| 設計文書 | `docs/design/` | 要求をどう作るか | 変更に合わせて更新する |
| 作業ドキュメント | `.steering/` | 今回の作業計画・タスクリスト | 作業ごとに新規作成 |

`docs/` 直下に置くのは、プロセスの生成物ではない説明文書だけです。

設計文書が肥大化した場合、その一部を**サブドキュメント**として切り出せます。サブドキュメントは親文書の `## サブドキュメント` 表で宣言され、親文書と同じ名前のサブディレクトリに置かれ、親と一体の設計文書として扱われます（詳細は `CLAUDE.md`）。

`/setup-project` は各ドキュメントの承認を求める際に**参照したファイルの一覧を提示する**ので、読み漏らしがあればその場で指摘してください。

> `ideas/` は仕様書ではなく、AI との議論内容や実装方針をまとめた一時的なブレインストーミングスペースです。`/add-feature` や `/update-docs` の引数として渡すことで、実装・ドキュメント更新のインプットとして活用されます。

### 開発フロー

> **注記**: devcontainer には Mermaid プレビューにも対応した [Markdown Preview Enhanced](https://marketplace.visualstudio.com/items?itemName=shd101wyy.markdown-preview-enhanced) が自動インストールされます。`Ctrl+Shift+V`（macOS: `Cmd+Shift+V`）でプレビューを開くと以下のフロー図が可視化されます。

```mermaid
flowchart TD
    Start([開始])

    subgraph setup["開発環境セットアップ"]
        direction TB
        s1[リポジトリクローン]
        s2[プロジェクト名を修正]
        s3[devcontainer 起動]
        s4["Claude Code 起動<br/>サインイン・workspace 信頼"]
        s1 --> s2 --> s3 --> s4
    end

    subgraph kickoff["プロジェクト立ち上げ"]
        direction TB
        k1[AI と課題・ターゲット・主要機能・差別化・技術制約を議論]
        k2[ideas/ に initial-requirements.md を作成]
        k3["/setup-project<br/>要求定義書と設計文書を対話的に作成"]
        k1 --> k2 --> k3
    end

    subgraph mvp["MVP 機能開発"]
        direction TB
        m1[AI と実装方針・優先順位・技術アプローチ・リスクを議論]
        m2[ideas/ に &lt;日付&gt;-mvp-implementation.md を作成]
        m3["/add-feature ideas/&lt;日付&gt;-mvp-implementation.md"]
        m4[成果物レビュー]
        m1 --> m2 --> m3 --> m4
    end

    Decision{作業の種類は？}

    subgraph addfeat["機能追加・改善"]
        direction TB
        a1[AI と機能の目的・仕様・制約を議論]
        a2[ideas/ にアイデアメモを作成]
        a3["/add-feature ideas/&lt;日付&gt;-&lt;メモ&gt;.md"]
        a5[実装方針とフェーズ分割まで議論]
        a6[".steering/&lt;日付&gt;-&lt;機能名&gt;/ に計画を記録"]
        a7["/add-feature .steering/&lt;日付&gt;-&lt;機能名&gt;/ --phase"]
        a8{未完了のフェーズが残っている？}
        a4[成果物レビュー]
        a1 --> a2 --> a3 --> a4
        a1 --> a5 --> a6 --> a7 --> a8
        a8 -->|yes<br/>フェーズ結果を確認して再実行| a7
        a8 -->|no| a4
    end

    subgraph updatedocs["ドキュメント改善"]
        direction TB
        u1[AI と改善の目的・対象・内容を議論]
        u2[ideas/ にアイデアメモを作成]
        u3["/update-docs ideas/&lt;日付&gt;-&lt;メモ&gt;.md"]
        u4[成果物レビュー]
        u1 --> u2 --> u3 --> u4
    end

    Continue{続ける？}
    Stop([終了])

    Start --> setup --> kickoff --> mvp --> Decision
    Decision -->|機能追加・改善| addfeat --> Continue
    Decision -->|ドキュメント改善| updatedocs --> Continue
    Continue -->|yes| Decision
    Continue -->|no| Stop
```

---

## 開発の進め方

### 1. 開発環境セットアップ

#### 1.1. リポジトリのクローン

```bash
git clone <このテンプレートのURL> <プロジェクト名>
cd <プロジェクト名>
```

#### 1.2. プロジェクト名を修正する

テンプレート内の `claude-code-cpp-template` という名称を、以下の2ファイルでプロジェクト名に書き換えます。

**[.devcontainer/devcontainer.json](../.devcontainer/devcontainer.json)**

```json
{
  "name": "claude-code-cpp-template",
  "image": "mcr.microsoft.com/devcontainers/base:ubuntu-24.04",
  "workspaceFolder": "/workspaces/claude-code-cpp-template",
  ...
}
```

`name` と `workspaceFolder` の両方をプロジェクト名に書き換えます（例: `my-tool`、`/workspaces/my-tool`）。

> **注記**: `workspaceFolder` はクローン時のディレクトリ名（1.1 で指定した `<プロジェクト名>`）と一致させてください。一致していないと、コンテナ内でのパス解決がずれる場合があります。

**[CMakeLists.txt](../CMakeLists.txt)**

```cmake
project(claude-code-cpp-template VERSION 0.1.0 LANGUAGES CXX)  # TODO: プロジェクト名を変更してください
#        ↑ここをプロジェクト名に変更（例: my-tool）
```

#### 1.3. devcontainer の起動

**前提条件**

- Docker Desktop (macOS/Windows) または Docker Engine (Linux) がインストール・起動済みであること
- VS Code に [Dev Containers](https://marketplace.visualstudio.com/items?itemName=ms-vscode-remote.remote-containers) 拡張機能がインストール済みであること

> **注記**: [Claude Code](https://docs.anthropic.com/ja/docs/claude-code) はホスト側へのインストールは不要です。devcontainer 起動時に自動インストールされます（`ghcr.io/anthropics/devcontainer-features/claude-code:1.0`）。

VS Code で開き、「Reopen in Container」を選択してください。コンパイラ・CMake・Google Test・Claude Code などの開発環境が自動的に構築されます。

> **注記**: ThreadSanitizer 用の seccomp プロファイル `.devcontainer/seccomp-tsan.json` は
> リポジトリにコミット済みです。クローン後に生成し直す必要はありません。
> `.devcontainer/make-seccomp-profile.sh` を実行するのは、上流の Docker 既定プロファイルの
> 更新を取り込み直すときだけです（[ThreadSanitizer が動かないとき](#threadsanitizer-が動かないとき)）。

#### 1.4. Claude Code のサインイン・workspace 信頼

devcontainer 起動後、最初に一度ターミナルで Claude Code を起動し、サインインと workspace の信頼設定を行います。

```bash
claude
```

初回起動時は以下のプロンプトが表示されるので、画面の指示に従って進めてください。

- アカウントのサインイン（ブラウザでの認証）
- 現在の workspace を信頼するかどうかの確認（信頼する場合は "Yes, proceed" を選択）

> **ポイント**: この手順を先に済ませておくことで、以降の `/setup-project` などのコマンド実行時にサインインや信頼確認で作業が中断されなくなります。

### 2. プロジェクト立ち上げ

#### 2.1. AI との議論でアイデアを整理する

`/setup-project` の前に、作りたいものを AI と会話しながら `ideas/initial-requirements.md` にまとめます。正式な仕様書ではなく「思考の整理」が目的なので、箇条書きや断片的なアイデアで構いません。

**進め方の例:**

```
「○○というツールを作りたいと思っています。
まずアイデアを整理するので壁打ちに付き合ってください。」
```

AI が質問を投げかけながら議論をリードします。以下のような観点を掘り下げると、後の設計がスムーズになります。

| 観点 | 例 |
|------|----|
| 解決したい課題 | 今何に困っているか |
| ターゲットユーザー | 誰が使うか、どんな背景の人か |
| 主要機能の候補 | MVP に絶対必要なもの vs 後回しでいいもの |
| 差別化ポイント | 既存の方法と何が違うか |
| 技術的な制約 | パフォーマンス要件、対応 OS など |

#### 2.2. `initial-requirements.md` を作成する

議論がまとまったら AI に依頼して `initial-requirements.md` を作成します。

```
「これまでの議論をもとに initial-requirements.md を更新してください。」
```

`ideas/initial-requirements.md` に雛形が用意されています。AI との議論の内容をもとに、このファイルへ記録していきます。

作成後は `/review-docs` で内容を確認すると、実装前に判断が要る点を洗い出せます。

```
/review-docs ideas/initial-requirements.md
```

> **ポイント**: この段階では完璧を目指さなくてよいです。`/setup-project` で正式なドキュメントを作るときに、ここの内容が土台として活用されます。

#### 2.3. プロジェクトの初期化

Claude Code のチャットで次のコマンドを実行します。

```
/setup-project
```

対話形式で以下の要求定義書・開発計画書・設計文書が作成されます。要求定義書は `docs/prd/` に、開発計画書は `docs/plan/` に、設計文書は `docs/design/` に置かれます。

| ファイル | 内容 |
|---------|------|
| `product-requirements.md` | プロダクト要求定義書（PRD） |
| `development-plan.md` | 開発計画書。PRD と同じステップで、PRD の承認の後に承認する |
| `functional-design.md` | 機能設計書 |
| `architecture.md` | 技術仕様書 |
| `repository-structure.md` | リポジトリ構造定義書 |
| `development-guidelines.md` | 開発ガイドライン |
| `glossary.md` | ユビキタス言語定義 |

> **ポイント**: 各ドキュメントを1つずつ確認・承認しながら進めます。一括作成はしません。

### 3. MVP 機能開発

> MVP: Minimum Viable Product の略で、コンセプト検証や最小限の価値を提供するための最小実装です。

#### 3.1. 実装内容を AI と整理する

`/add-feature` を実行する前に、P0 機能の実装方針について AI と会話して整理します。

```
「PRD の P0 機能を実装したいです。
実装の優先順位や技術的なアプローチについて相談に乗ってください。」
```

AI と議論しながら、以下の観点を確認しておくと実装がスムーズになります。

| 観点 | 例 |
|------|----|
| P0 機能の範囲 | MVP に絶対必要なものとそうでないものの境界 |
| 実装の優先順位 | 機能間の依存関係・着手順序 |
| 技術的アプローチ | アルゴリズム選択・データ構造・外部ライブラリの要否 |
| テスト方針 | 正常系・異常系・境界値の考え方 |
| リスク | 実装が難しそうな部分、不明点 |

AI は議論の中で開発計画書を読み、必要なら計画書を直して、変えた内容を報告します。

#### 3.2. アイデアメモを作成する

議論がまとまったら AI に依頼してメモを作成します。

```
「今の議論をまとめて ideas/mvp-implementation.md に保存してください。」
```

ファイル名の本体（日付部分を除く名前）は任意ですが、`mvp-implementation.md` を
使うと次の手順の説明と対応が取りやすくなります。ファイルは
`ideas/[YYYYMMDD]-mvp-implementation.md` のように作成日を先頭に付けて保存されます。

作成後は `/review-docs` でアイデアメモを確認することで、実装前に判断が要る点を洗い出せます。

```
/review-docs ideas/<日付>-mvp-implementation.md
```

#### 3.3. MVP 初回実装

アイデアメモが固まったら、保存したメモのパスを渡して実装を依頼します。

```
/add-feature ideas/<日付>-mvp-implementation.md
```

このコマンドを実行すると、Claude Code が次の手順を自動的に進めます。

1. 要求定義書と設計文書から P0 機能の一覧を読み込む
2. `.steering/YYYYMMDD-mvp-implementation/` に作業ドキュメントを作成
3. P0 機能を順番に、計画 → 文書の更新 → 実装 → 検証の順で進める
4. サブエージェントを起動して実装の品質検証（ビルド・テスト・静的解析）を自動実行する
5. 別のサブエージェントを起動して、更新した文書の記述が実装と合っているかを確かめ、指摘があればその場で直す
6. 別のサブエージェントを起動して設計方針レビューを行う。指摘があれば `ideas/` にメモを保存する（指摘は検証済みの方針を既定として書く。覆す場合はメモを編集してから、メモの冒頭が示すコマンド（`/add-feature` または `/update-docs`）に渡す）

> **注記**: サブエージェントによる品質検証・設計方針レビューを含むため、完了まで数分かかる場合があります。

#### 3.4. 成果物レビュー

Claude Code のタスクが完了した後、生成された成果物（ドキュメント、プログラム）を利用者が確認します。

**確認観点**

- [ ] PRD で定義した P0 機能がすべて実装されているか
- [ ] `docs/design/` の設計文書が実装内容を反映して更新されているか
- [ ] `.steering/` の `tasklist.md` が全タスク完了になっているか（`--phase` を使う場合は 4.3 の「`--phase` を付けたときの進み方」を参照）
- [ ] `ideas/` に設計方針レビューの指摘メモが保存されていないか確認する。保存されていれば、そのメモを入力に、メモの冒頭が示すコマンド（コードを直すなら `/add-feature`、文書だけなら `/update-docs`）を実行する

### 4. 機能追加・改善

#### 4.1. 追加機能のアイデアを AI と整理する

`/add-feature` を実行する前に、追加したい機能について AI と会話してアイデアを整理します。

```
「ユーザーが検索結果をCSVに書き出せる機能を追加したいです。
どんな仕様が考えられますか？」
```

AI と議論しながら、機能の目的・仕様・制約を固めます。

> **ポイント**: 複数の機能候補がある場合もここで優先順位を整理しておくと、`/add-feature` 実行時にスコープがぶれません。

#### 4.2. アイデアメモを作成する

機能の目的・仕様・制約が固まったら `ideas/` にメモを作成します。

```
「今の議論をまとめて ideas/<機能名>.md に保存してください。」
```

ファイルは `ideas/[YYYYMMDD]-<機能名>.md` のように作成日を先頭に付けて保存されます。

作成後は `/review-docs` でアイデアメモを確認することで、実装前に判断が要る点を洗い出せます。

```
/review-docs ideas/<日付>-<機能名>.md
```

> この節は 4.3 の進め方 A に対応します。進め方 B では、議論の結果を `ideas/` ではなく `.steering/` の作業ドキュメントに直接まとめます。

#### 4.3. 実装

進め方は 2 つあります。作業計画を Claude Code が生成するか、議論の結果を先に確定させるかで選びます。

##### A. アイデアメモを渡す

アイデアが固まったら、保存したメモのパスを渡して実装を依頼します。機能名はメモのファイル名（日付プレフィックスを除く部分）から自動的に導出されます。

```
/add-feature ideas/<メモファイル名>.md
```

例:

```
/add-feature ideas/20250115-csv-export.md
/add-feature ideas/20250115-error-recovery.md
```

Claude Code が作業計画（`.steering/` の 3 ファイル）を生成し、そのまま実装まで進みます。

1 つのメモを `/update-docs` と `/add-feature`、または複数回の `/add-feature` に分けて実行する場合は、
`--name` で実行ごとに名前を付けます。名前を付けないと、どの実行もメモのファイル名から同じ名前になり、
2 回目以降のステアリングディレクトリには `-2`、`-3` … が付きます。

```
/update-docs ideas/20250115-csv-export.md
/add-feature ideas/20250115-csv-export.md --name csv-export-impl
```

##### B. 計画を確定させてから渡す

実施内容を詰めたうえで実装に移りたい場合に使います。作業計画を先に確定させ、そのディレクトリのパスを渡します。

1. 機能の目的・仕様・制約に加えて、実装方針とフェーズ分割まで AI と議論します。

2. 議論の結果を作業ドキュメントにまとめるよう依頼します。**`tasklist.md` は `## フェーズ` で始まる見出しでフェーズを区切ります。** この見出しが停止する境界になります。

```
「今の議論を .steering/<日付>-<機能名>/ の requirements.md・design.md・tasklist.md に
まとめてください。tasklist.md はフェーズごとに `## フェーズN: <名前>` の見出しで
区切ってください。」
```

3. 作成後は `/review-docs` で計画を確認できます。

```
/review-docs .steering/<日付>-<機能名>/tasklist.md
```

4. ディレクトリのパスを渡して実装を依頼します。

```
/add-feature .steering/<日付>-<機能名>/ --phase
```

Claude Code は作業計画を生成せず、渡された計画をそのまま使います。計画が実装に使える形になっていない場合は、理由を報告して停止します。

##### `--phase` を付けたときの進み方

`--phase` は A・B どちらの進め方でも使えます。付けると次の位置で停止します。

- A の進め方で、作業計画を立て終えた時点
- `tasklist.md` の `## フェーズ` 見出し 1 つ分のタスクを終えた時点
- B の進め方で、渡した計画に Claude Code が補足を加えた時点

停止したら結果を確認し、報告に示されたコマンド（ステアリングディレクトリのパスを渡す形）を実行すると次のフェーズに進みます。アイデアメモのパスを渡し直すと、新しいステアリングディレクトリで計画からやり直すため使いません。最終フェーズを終えた後は停止せず、実装検証・品質ゲート・文書の確認まで通しで実行します。

停止している間は `tasklist.md` に未完了タスクが残ります。これが `--phase` の正常な状態です。全タスクが完了しているかを確認するのは、最終フェーズまで進めた後です。

`--phase` を付けなければ、最後まで停止せずに実行します。ただし、計画を立てる途中で、手元で確かめられず実装の中身が決まらないこと（実機でしか分からない挙動、ユーザーの好みで決まる振る舞いなど）が見つかった場合は、`--phase` の有無にかかわらず停止し、決まらないことと選択肢を報告します。答えをアイデアメモに書いて同じコマンドを再度実行すると、計画からやり直します。

#### 4.4. 成果物レビュー

Claude Code のタスクが完了した後、生成された成果物（ドキュメント、プログラム）を利用者が確認します。

**確認観点**

- [ ] 追加した機能が意図通りに動作するか
- [ ] 既存機能が壊れていないか
- [ ] 設計文書に仕様変更が反映されているか
- [ ] `.steering/` の `tasklist.md` が全タスク完了になっているか（`--phase` を使う場合は 4.3 の「`--phase` を付けたときの進み方」を参照）
- [ ] `ideas/` に設計方針レビューの指摘メモが保存されていないか確認する。保存されていれば、そのメモを入力に、メモの冒頭が示すコマンド（コードを直すなら `/add-feature`、文書だけなら `/update-docs`）を実行する

### 5. ドキュメント改善

機能追加を伴わないドキュメントの見直し・修正・整備には `/update-docs` を使います。PRD の表現の見直し、用語の統一、設計変更の反映など、ドキュメントを対象とした作業に適しています。

アイデアメモがソースコードのコメントの変更も求めている場合（用語の統一をコメントにも反映する、コメントの WHY を設計書へ移すなど）は、`/update-docs` がコメントも直します。コメント以外（コードや文字列リテラル）は変えません。変わったのがコメントだけであることをスクリプトで確かめ、ビルド・テスト・clang-format・テスト追跡性を実行します。コードを変える必要がある場合は `/add-feature` を使います。

#### 5.1. 改善内容を AI と整理する

まず AI と会話して改善の目的・対象・内容を整理します。

```
「functional-design.md のフロー図が実装と乖離してきたので見直したいです。
どのように更新すればよいか相談に乗ってください。」
```

どこを改善すべきか明確でない場合は、先に `/review-docs` でドキュメントをレビューするとよいです。指摘事項を起点に AI との議論を深められます。

```
/review-docs docs/design/functional-design.md
```

#### 5.2. アイデアメモを作成する

改善の目的・対象・内容がまとまったら `ideas/` にメモを作成します。

```
「今の議論をまとめて ideas/<メモファイル名>.md に保存してください。」
```

ファイルは `ideas/[YYYYMMDD]-<メモファイル名>.md` のように作成日を先頭に付けて保存されます。

作成後は `/review-docs` でアイデアメモを確認することで、ドキュメント更新の適用前に判断が要る点を洗い出せます。

```
/review-docs ideas/<メモファイル名>.md
```

#### 5.3. 適用

保存したメモのパスを渡してドキュメントの更新を依頼します。

```
/update-docs ideas/<メモファイル名>.md
```

例:

```
/update-docs ideas/20250115-api-redesign.md
```

`/update-docs` は対象ドキュメントの更新に加え、サブエージェントによる文書の確認（更新した記述が実装・他の文書と合っているか、書き漏れが無いか）と、その指摘の修正まで自動で行います。コメントを直している途中でコードと設計書の食い違いに気づいた場合、コードは直さず `ideas/` に修正メモを保存します。そのメモを次の `/add-feature` に渡してください。

#### 5.4. 成果物レビュー

Claude Code のタスクが完了した後、更新されたドキュメントを利用者が確認します。

**確認観点**

- [ ] 変更内容がアイデアメモの意図を反映しているか
- [ ] `docs/design/` 内のドキュメント間で記述が矛盾していないか
- [ ] 用語が `docs/design/glossary.md` と統一されているか
- [ ] 図（Mermaid など）と本文の説明が一致しているか
- [ ] `.steering/` の `tasklist.md` が全タスク完了になっているか

---

## リファレンス

### リポジトリ構成

```
.
├── src/                        # ソースコード
├── include/                    # ヘッダーファイル
├── tests/                      # テストコード
├── docs/                       # ドキュメント
│   ├── process-guidelines.md   # プロセスガイドライン
│   ├── devcontainer-rebuild.md # devcontainer リビルド手順
│   ├── prd/                    # 要求定義書
│   ├── plan/                   # 開発計画書・課題管理表
│   └── design/                 # 設計文書
├── ideas/                      # 壁打ち・アイデアメモ（プロセスへの入力となる下書き）
├── scripts/                    # 品質ゲートの入口・開発環境の保守
├── cmake/                      # CMake モジュール（中身はプロジェクト固有）
├── unversioned/                # 外部から入手した参考資料（プロセス管理対象外・gitignore 対象）
├── .steering/                  # 作業単位の計画・タスクリスト（今回何をするか）
├── .claude/
│   ├── agents/                 # サブエージェント定義
│   └── skills/                 # スキル定義
├── .devcontainer/              # 開発環境設定
├── .clang-format               # フォーマット設定
├── .clang-tidy                 # 静的解析設定
├── .pre-commit-config.yaml     # コミット前チェック設定
├── CMakePresets.json           # ビルド構成（dev / release）
└── CMakeLists.txt
```

### テンプレートが配布する範囲

本書はプロジェクトテンプレート (`claude-code-cpp-template`) が配布します。
**どのファイルがテンプレート由来で、どれがプロジェクト固有かの正本はこの節です。**

| 配布する | 内容 |
|---------|------|
| `.claude/**` | スキル・エージェントの定義と、そのスクリプト |
| `.devcontainer/seccomp-tsan.json` / `.devcontainer/make-seccomp-profile.sh` | TSan 用 seccomp プロファイルと、その生成スクリプト |
| `.devcontainer/devcontainer.json` / `.devcontainer/setup.sh` | 骨格のみ。中身はプロジェクトごとに書き換わる（下表） |
| `.devcontainer/devcontainer-lock.json` | devcontainer feature の版を固定する |
| `.clang-format` / `.clang-tidy` / `tests/.clang-tidy` | フォーマットと静的解析の設定。`tests/.clang-tidy` は Google Test のマクロ由来の誤検出だけを外す |
| `.gitignore` / `.pre-commit-config.yaml` | 無視設定とコミット前チェック |
| `CLAUDE.md` | プロジェクトメモリ（プロセスの規則） |
| `CMakeLists.txt` / `src/CMakeLists.txt` / `tests/CMakeLists.txt` | 骨格のみ。中身はプロジェクトごとに書き換わる（下表） |
| `CMakePresets.json` | `dev` / `release` の 2 構成 |
| `cmake/.gitkeep` | 空のディレクトリだけ。中身は配布しない |
| `include/.gitkeep` / `.steering/.gitkeep` / `docs/prd/.gitkeep` / `docs/plan/.gitkeep` / `docs/design/.gitkeep` | 同上 |
| `scripts/**` | 品質ゲートの入口と開発環境の保守 |
| `docs/process-guidelines.md` | 本書 |
| `docs/devcontainer-rebuild.md` | `scripts/claude-*.sh` の手順 |
| `ideas/initial-requirements.md` | `/setup-project` の入力の雛形。骨格のみ（下表） |

| 配布しない | 理由 |
|-----------|------|
| `cmake/` の中身 | ターゲット名・警告方針・インクルードパスがプロジェクト固有 |
| `docs/design/` の中身 | `/setup-project` と `/add-feature` が生成する |
| `README.md` | プロジェクトの内容そのもの |
| `src/` / `include/` / `tests/` の中身（`src/CMakeLists.txt` `tests/CMakeLists.txt` `tests/.clang-tidy` を除く） | 同上 |
| `.steering/` の中身 / `unversioned/**` | 作業履歴とローカル資料 |

上の表で「骨格のみ」としたファイルは、テンプレートが最初の 1 つを配布したあと、
派生プロジェクトで中身が書き換わります。派生プロジェクト側のものを
そのままテンプレートへ戻すと、テンプレートが特定のプロジェクト専用になります。

| ファイル | 派生プロジェクトで書き換わる箇所 |
|---------|--------------------------------|
| `.devcontainer/devcontainer.json` | `name` / `workspaceFolder` / `runArgs` のデバイス指定など。TSan の seccomp を指す `"--security-opt", "seccomp=${localWorkspaceFolder}/.devcontainer/seccomp-tsan.json"` の 1 要素だけが共通 |
| `.devcontainer/setup.sh` | プロジェクトが必要とする追加パッケージ |
| `CMakeLists.txt` 3 件 | `project()` 名とターゲット定義のすべて |
| `ideas/initial-requirements.md` | 記入内容のすべて |

### ビルド・テスト

> **注記**: ビルドの前に `src/CMakeLists.txt` にターゲット定義を追加してください。`/add-feature` を実行すると自動的に生成されます。

**このドキュメントがコマンド一覧の正本です。** 手順を変えるときはここを直します。
`docs/design/` 配下の設計文書には、達成すべき基準（カバレッジ目標・
警告 0 件の維持など）を書き、コマンドは書きません。

#### 日常のビルドとテスト

```bash
# 構成（ジェネレータとコンパイラは CMakePresets.json で定義されます）
cmake --preset dev

# ビルド
cmake --build build

# テスト実行
ctest --test-dir build --output-on-failure

# フォーマット（整形を適用。--check を付けると確認のみ）
./scripts/format.sh
```

#### 出荷構成（release）でのビルドとテスト

`-O2 -DNDEBUG` が入ります。Debug 構成では現れない不具合を検出するために回します。

```bash
cmake --preset release
cmake --build build-release
ctest --test-dir build-release --output-on-failure
```

| 検出できるもの | 理由 |
|--------------|------|
| `assert` に依存した実装 | `NDEBUG` で `assert` が消えます。副作用を `assert` の中に書いていると、この構成でだけ実行されません |
| 最適化で顕在化する未定義動作 | 未初期化変数の読み出しや符号付き整数のオーバーフローは、最適化の有無で挙動が変わります |
| `-Werror` に触れる未使用変数 | `assert` の中でしか使わない変数は、`NDEBUG` の下で未使用になります |

`assert` に依存する死亡テストはこの構成で成立しません。テスト側で
`GTEST_SKIP()` を使って対処します（`ctest -E` での除外は使いません）。
詳細は `development-guidelines` スキルの
`guides/process.md`「出荷構成での実行」を参照してください。

#### 品質ゲート

```bash
# 静的解析（clang-tidy）
# clang-tidy をビルドに統合して build-tidy/ をビルドします。
# 解析対象は CMake のビルドグラフが決めるため、ソースファイルを列挙しません。
# 2 回目以降は変更のあった翻訳単位だけが解析されます。
# tests/ は Google Test マクロ由来の誤検知を tests/.clang-tidy で個別に抑制済み
./scripts/lint.sh

# 構造カバレッジ（5 ゲート）
# 計装ビルド build-coverage/ を作り、テストを実行して RC / BC / MC/DC・
# functions・計装漏れの 5 ゲートを判定します。
# 計装フラグは CMake の組み込み変数で直接渡すため、
# プロジェクト側の CMake コードによる対応を必要としません。
./scripts/coverage.sh

# sanitizer（ASan/UBSan と TSan）
# build-sanitize-asan/ と build-sanitize-tsan/ を作り、それぞれで ctest を実行します。
# 引数で asan / tsan に絞れます。
# 終了コード 2 は「環境の問題で TSan を実行できない」を意味します。
# 「データ競合が無かった」ではないため、0 と同じに扱わないでください。
./scripts/sanitize.sh

# テスト追跡性
# docs/design/ のテスト仕様書（親と全サブドキュメント）の表の ID と、tests/ のテストマクロ直前行の
# `// TU-01-02` 形式の ID を突き合わせ、ID の無いテスト・仕様書に無い ID・
# テストの無い行・重複定義を列挙します。
# 終了コード 1 は違反あり、2 は引数・入力の誤りです。
# ゲートを通すために仕様書の行を消してはいけません（行があってテストが無いのは未実装です）。
./scripts/traceability.sh
```

> `scripts/` 配下のスクリプトは入口であり、実体は
> `.claude/skills/*/scripts/` にあります。`scripts/` を削除した
> プロジェクトでは、実体を直接実行しても同じものが走ります。
>
> | 入口 | 実体 |
> |------|------|
> | `./scripts/lint.sh` | `.claude/skills/static-analysis/scripts/run_clang_tidy.sh` |
> | `./scripts/coverage.sh` | `.claude/skills/structural-coverage/scripts/run_coverage.sh` |
> | `./scripts/sanitize.sh` | `.claude/skills/sanitizers/scripts/run_sanitizers.sh` |
> | `./scripts/traceability.sh` | `.claude/skills/test-traceability/scripts/check_test_traceability.py` |

#### 開発環境の保守

devcontainer をリビルドする前後で Claude Code の状態を退避・復元するスクリプトが
`scripts/claude-backup.sh` / `scripts/claude-restore.sh` にあります。
手順は [devcontainer-rebuild.md](devcontainer-rebuild.md) を参照してください。

#### ThreadSanitizer が動かないとき

`run_sanitizers.sh` が終了コード 2 を返した場合、この環境は ASLR
(Address Space Layout Randomization、アドレス空間配置のランダム化) を
無効化できません。ThreadSanitizer はシャドウメモリを固定アドレスに置くため、
無効化できないと起動に失敗します。

devcontainer には、これを許可する seccomp (secure computing mode、
システムコールのフィルタリング機構) プロファイルを同梱しています。
`.devcontainer/devcontainer.json` の `runArgs` で指定しているため、
**コンテナをリビルドすれば反映されます**。

プロファイルを上流の最新版から作り直すときは次を実行します。

```bash
bash .devcontainer/make-seccomp-profile.sh
```

Docker が配布する既定プロファイルを取得し、`personality(2)` に
`ADDR_NO_RANDOMIZE` を渡す呼び出しを許可する規則を 1 件だけ加えたものを
`.devcontainer/seccomp-tsan.json` へ書き出します。
他のシステムコールのフィルタは既定のまま残ります。

### コミット前・push 前の自動チェック (pre-commit)

`git commit` と `git push` を実行すると、以下のチェックが自動実行されます。

| フック | 実行タイミング | 内容 | 所要時間 |
|--------|--------------|------|---------|
| `clang-format` | commit / push | コードフォーマットの確認（違反があると中断されます） | 1 秒未満 |
| `clang-tidy` | push のみ | 静的解析（`build-tidy/` のビルド。警告があると中断されます） | 変更量に比例 |

clang-tidy を push 時に回すのは、commit のたびに数分待つことにならないようにするためです。
変更のあった翻訳単位だけが解析されるため、通常は数秒から数十秒で終わります。

> **注記**: フックは devcontainer 起動時に自動インストールされます。手動でインストールする場合は `pre-commit install` を実行してください。
>
> **既存のクローンでは `pre-commit install` の再実行が必要です。** pre-push フックは
> 設定に追加しただけでは有効になりません。`.git/hooks/pre-push` が存在しない場合は
> 再実行してください。`default_install_hook_types` を設定してあるため、
> 引数なしの `pre-commit install` で両方のフックが入ります。

```bash
# 全ファイルに対してフックを手動実行する場合
pre-commit run --all-files

# push 前のフックだけを手動実行する場合
pre-commit run --hook-stage pre-push --all-files
```

### コマンドリファレンス

| コマンド | 用途 | 引数 |
|---------|------|------|
| `/setup-project` | 要求定義書と設計文書を対話的に作成 | なし |
| `/add-feature <メモパス\|ディレクトリパス> [--phase] [--name <名前>]` | 機能を実装 | アイデアメモのファイルパス（例: `ideas/20250115-csv-export.md`）、またはステアリングディレクトリのパス（例: `.steering/20250115-csv-export/`）。`--phase` を付けるとフェーズ境界で停止する。`--name` はメモと併せて使い、ステアリングディレクトリ名をメモのファイル名の代わりに `<名前>` にする |
| `/update-docs <メモパス> [--name <名前>]` | 設計文書（メモが求める場合はコードのコメントも）を更新 | アイデアメモのファイルパス（例: `ideas/20250115-api-redesign.md`）。`--name` は `/add-feature` と同じ |
| `/review-docs <ドキュメントパス>` | アイデアメモからは判断が要る点を、計画・設計文書からは実装と `docs/design/` に照らした事実誤り・矛盾・書き漏れ・冗長を洗い出す | レビュー対象のファイルパス（例: `ideas/20250115-csv-export.md`） |

### 用語定義

| 用語 | 定義 |
|---|---|
| **ステアリング** | イテレーション開始時に「何をするか・どう作るか」を定義する計画行為、およびその成果物（`.steering/` 配下のドキュメント群） |
| **イテレーション** | ステアリング〜実装〜テストを含む一作業サイクル全体の期間 |
