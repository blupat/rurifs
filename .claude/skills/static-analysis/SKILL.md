---
name: static-analysis
description: clang-tidy をビルドに統合して実行する静的解析スキル。CMAKE_CXX_CLANG_TIDY を指定した専用ビルドツリーを構成し、各翻訳単位のコンパイルと同時に clang-tidy を起動する。解析対象はソースファイルの列挙ではなく CMake のビルドグラフが決めるため、どの .cpp からもインクルードされないヘッダも解析される。C・C++ のどちらのプロジェクトでも使える。コードを変更した後の静的解析にのみ使用。
allowed-tools: Bash, Edit, Write
---

# 静的解析スキル

`.clang-tidy` の設定に違反する記述が 1 件もないことを、**ビルドを通じて**検証するスキルです。

## このスキルが行うこと

`CMAKE_CXX_CLANG_TIDY` を指定した専用のビルドツリー（既定 `build-tidy/`）を構成し、
ビルドします。CMake はこの変数を指定すると、各翻訳単位のコンパイル前に
clang-tidy を起動します。`.clang-tidy` の `WarningsAsErrors` に該当する診断が出ると
clang-tidy が非 0 で終了し、**その翻訳単位のビルドが失敗**します。

## 実行手順

1. 同梱のスクリプトを実行する。

   ```
   Bash('.claude/skills/static-analysis/scripts/run_clang_tidy.sh')
   ```

2. 終了コードが 0 なら合格。非 0 なら出力に `error:` を含む行が出ているので、
   その指摘を修正して再実行する。

ビルドディレクトリを変えたい場合は第 1 引数で渡す。

```
Bash('.claude/skills/static-analysis/scripts/run_clang_tidy.sh build-tidy-2')
```

## プロジェクトごとの調整

構成は環境変数で上書きする。**スクリプトを書き換えない。**

| 環境変数 | 既定値 | 用途 |
|---------|-------|------|
| `TIDY_CXX_COMPILER` | `clang++-20` | C++ コンパイラ |
| `TIDY_CXX_BINARY` | `clang-tidy-20` | C++ 用の clang-tidy |
| `TIDY_C_COMPILER` | 未設定 | **設定したときだけ** C 側も解析する |
| `TIDY_C_BINARY` | `TIDY_CXX_BINARY` と同じ | C 用の clang-tidy |
| `TIDY_BUILD_TYPE` | `Debug` | `CMAKE_BUILD_TYPE` |

C を含むプロジェクトでは `TIDY_C_COMPILER` を設定する。設定すると
`CMAKE_C_COMPILER` と `CMAKE_C_CLANG_TIDY` の両方が渡り、C の翻訳単位も解析される。

```
Bash('TIDY_C_COMPILER=clang-20 .claude/skills/static-analysis/scripts/run_clang_tidy.sh')
```

`project()` に `C` を含まないプロジェクトへ `CMAKE_C_COMPILER` を渡すと
CMake が「指定された変数が使われていない」と警告するため、既定では渡さない。

## この方式を採る理由

### 解析対象をソースファイルの列挙で決めない

`find src include -name '*.cpp'` のような列挙で clang-tidy に渡す方式では、
**どの `.cpp` からもインクルードされないヘッダが一度も解析されない**。
また、列挙の範囲を書いた場所が複数あると、経路ごとに解析対象が食い違う。

ビルド統合では対象を CMake のビルドグラフが決めるため、
リポジトリのどこにも解析対象を列挙する記述が残らない。

### 解析時間が変更量に比例する

ninja が依存関係を追うため、変更の影響を受ける翻訳単位だけが再解析される。
変更がなければ何も起きない（1 秒未満で終わる）。
一括実行では毎回すべての翻訳単位を解析するため、変更量にかかわらず同じ時間がかかる。

### 専用のビルドツリーを使う

日常のビルド用ツリー（`build/`）に `CMAKE_CXX_CLANG_TIDY` を付けない。
コンパイル自体が遅くなり、ビルドとテストの実行時間に影響するためである。
また既にビルド済みのツリーへ後から付けても、ビルド済みの翻訳単位は
再コンパイルされず、解析されないまま残る。

### CMakePresets.json に解析用の構成を書かない

構成は `-D` で直接指定する。プリセットにも同じ構成を書くと、構成のレシピが
プリセットとこのスクリプトの 2 か所に分かれる。片方だけが更新されたとき、
同じ名前の構成が経路によって別のものを指す。

`CMAKE_CXX_CLANG_TIDY` は CMake の組み込み変数であり、
プロジェクト側の CMake コードによる対応を必要としない。
プロジェクト固有のオプション（`-DENABLE_TIDY=ON` の類）に頼ると、
そのオプションを持たないプロジェクトでは CMake が
「Manually-specified variables were not used」の警告を出すだけで終了コード 0 を返し、
clang-tidy が起動しないビルドが合格扱いになる。

## 違反が出たときの対処

### 原則: コードを直す

指摘は `.clang-tidy` が有効にしたチェックの結果である。まずコードを直す。

### 抑制が避けられない場合

**`// NOLINT` を書かない。**抑制はディレクトリ単位の `.clang-tidy` で行う。
どこで何を外しているかが 1 か所に集まり、後から一覧できるためである。

```yaml
# src/device/.clang-tidy
InheritParentConfig: true
Checks: >
  -cppcoreguidelines-pro-type-vararg
```

- `InheritParentConfig: true` を必ず指定する。ルートの設定を打ち消さないため
- 外すチェックごとに、**なぜ外すのかを同ファイルのコメントに書く**
- 設定を読む人が他の文書を開かずに理由へ辿り着けるようにする

> `// NOLINT` の可否や抑制の方針をプロジェクトの決定として持っている場合は、
> `docs/design/` 配下の設計文書の記述に従う。

### ヘッダに出た指摘をどの `.clang-tidy` が制御するか

**適用される `.clang-tidy` は、指摘が出たヘッダの位置ではなく、
コンパイル中の翻訳単位（`.cpp`）の位置で決まる。**

同じヘッダでも、`src/` の `.cpp` から読まれたときと `tests/` の `.cpp` から
読まれたときで、有効なチェックが変わる。あるヘッダの指摘を消したいときに
ヘッダの隣へ `.clang-tidy` を置いても効かないのはこのためである。
実測で確認済み（`tests/.clang-tidy` が外しているチェックは、
`tests/` の `.cpp` 経由でヘッダを読んだときには報告されない）。

## 実行する場所を 1 つにする

このスクリプトは clang-tidy を起動する唯一の場所である。
ほかに入口を設ける場合は、このスクリプトを呼ぶ。

clang-tidy のコマンドラインを新たに書き足さない。書き足すと解析対象の定義が
再び複数箇所に分かれる。
