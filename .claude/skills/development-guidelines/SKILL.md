---
name: development-guidelines
description: チーム全体で統一された開発プロセスとコーディング規約を確立するための包括的なガイドとテンプレート。C++20 / CMake / Google Test / clang-tidy / clang-format を前提。開発ガイドライン作成時、コード実装時に使用する。
allowed-tools: Read, Write, Edit
---

# 開発ガイドラインスキル

チーム開発に必要な2つの要素をカバーします:
1. 実装時のコーディング規約 ([guides/implementation.md](guides/implementation.md)) — C++20, 命名規則, RAII, スマートポインタ, Google Test
2. 開発プロセスの標準化 ([guides/process.md](guides/process.md)) — CMake ビルド, clang-tidy, clang-format

## 前提条件

開発ガイドライン作成を開始する前に、以下を確認してください:

### 推奨ドキュメント

**`docs/prd/` と `docs/design/` 配下の既存ドキュメントをすべて読んでください。**
特に本書が土台とするのはアーキテクチャ設計書 (`architecture.md`、技術スタックの確認) と
リポジトリ構造 (`repository-structure.md`、ディレクトリ構造の確認) です。

開発ガイドラインは、プロジェクトの技術スタックとディレクトリ構造に
基づいた具体的なコーディング規約と開発プロセスを定義します。

## 既存ドキュメントの優先順位

**重要**: `docs/design/development-guidelines.md` に既存の開発ガイドラインがある場合、
以下の優先順位に従ってください:

1. **既存の開発ガイドライン (`docs/design/development-guidelines.md`)** - 最優先
   - プロジェクト固有の規約とプロセスが記載されている
   - このスキルのガイドより優先する

2. **このスキルのガイド** - 参考資料
   - ./guides/implementation.md: 汎用的なコーディング規約
   - ./guides/process.md: 汎用的な開発プロセス
   - C++ Core Guidelines (Stroustrup / Sutter) — 規約の根拠・詳細ルールの参照元
   - 既存ガイドラインがない場合、または補足として使用

**新規作成時**: このスキルのガイドとテンプレートを参照
**更新時**: 既存ガイドラインの構造と内容を維持しながら更新

## 出力先

作成した開発ガイドラインは以下に保存してください:

```
docs/design/development-guidelines.md
```

## クイックリファレンス

### コード実装時
コード実装時のルールと規約: ./guides/implementation.md

含まれる内容:
- C++20 命名規則 (snake_case/PascalCase/kConstantName)
- const 正確性・auto の使い方
- RAII・スマートポインタによるメモリ管理
- 関数設計・エラーハンドリング (例外またはエラー値の選択)
- モダン C++20 機能 (Concepts, Ranges, structured bindings)
- コメント規約・セキュリティ・パフォーマンス
- Google Test によるテストコード実装

### 開発プロセスの参照／策定時
Git運用、テスト戦略、コードレビュー: ./guides/process.md

含まれる内容:
- 基本原則（具体例の重要性、理由説明）
- Git運用ルール（Git Flow ブランチ戦略）
- コミットメッセージとPRプロセス
- テスト戦略（ピラミッドとカバレッジ、llvm-cov）
- コードレビューのプロセス
- 品質自動化 (CMake + clang-tidy + clang-format)

### C++ Core Guidelines 参照時
規約の根拠・詳細ルールの確認: C++ Core Guidelines (Stroustrup / Sutter)

主なセクション:
- Philosophy (P), Interfaces (I), Functions (F), Classes (C)
- Resource management (R), Error handling (E), Constants (Con)
- Templates (T), Concurrency (CP), Performance (Per)
- Source files (SF), Standard Library (SL)

### テンプレート
開発ガイドライン作成時: ./template.md


## 使用シーン別ガイド

### 新規開発時
1. ./guides/implementation.md で命名規則・コーディング規約を確認
2. ./guides/process.md でブランチ戦略・PR処理を確認
3. テストを先に書く（TDD）

### コードレビュー時
- ./guides/process.md の「コードレビュープロセス」を参照
- ./guides/implementation.md で規約違反がないか確認
- 規約の根拠を確認したい場合は C++ Core Guidelines (Stroustrup / Sutter) を参照

### テスト設計時
- ./guides/process.md の「テスト戦略」（ピラミッド、カバレッジ）
- ./guides/implementation.md の「テストコード」（実装パターン）

### リリース準備時
- ./guides/process.md の「Git運用ルール」（main へのマージ方針）
- コミットメッセージが Conventional Commits に従っているか確認

## チェックリスト

- [ ] C++20 コーディング規約が具体例付きで定義されている
- [ ] 命名規則が明確である (snake_case/PascalCase/kConstantName)
- [ ] RAII・スマートポインタのメモリ管理方針が定義されている
- [ ] エラーハンドリングの通知手段 (例外またはエラー値) が選択され、方針が定義されている
- [ ] ブランチ戦略が決まっている（Git Flow推奨）
- [ ] コミットメッセージ規約が明確である
- [ ] PRテンプレートが用意されている
- [ ] テストの種類とカバレッジ目標が設定されている (Google Test / structural-coverage スキルのゲートと一致)
- [ ] テスト ID コメントの形が定義されている (test-traceability スキルのゲートと一致)
- [ ] コードレビュープロセスが定義されている
