---
name: sanitizers
description: ASan/UBSan と TSan によるテスト実行を行うスキル。sanitizer のフラグを CMake の組み込み変数 (CMAKE_CXX_FLAGS / CMAKE_EXE_LINKER_FLAGS) で直接渡すため、プロジェクト側の CMake コードによる対応を必要としない。TSan の実行前に ASLR を無効化できるかを判定し、できない環境では「データ競合が無い」ではなく「検証できていない」として終了コード 2 で報告する。メモリ安全性・データ競合の検証にのみ使用。
allowed-tools: Bash, Edit, Write
---

# Sanitizer 実行スキル

ASan/UBSan（AddressSanitizer / UndefinedBehaviorSanitizer）と
TSan（ThreadSanitizer）でテストを実行するスキルです。

## このスキルが行うこと

sanitizer ごとに別のビルドツリーを構成し、ビルドして `ctest` を実行します。
ASan と TSan は同時に有効化できないため、構成を分けます。

| ビルドディレクトリ | sanitizer | 検出対象 |
|------------------|-----------|---------|
| `build-sanitize-asan/` | `-fsanitize=address,undefined` | メモリ安全性違反、未定義動作 |
| `build-sanitize-tsan/` | `-fsanitize=thread` | データ競合 |

TSan の実行前に、**ASLR（Address Space Layout Randomization、
アドレス空間配置のランダム化）を無効化できるか**を判定します。

## 実行手順

1. 同梱のスクリプトを実行する。

   ```
   Bash('.claude/skills/sanitizers/scripts/run_sanitizers.sh')
   ```

   引数で対象を絞れる。

   ```
   Bash('.claude/skills/sanitizers/scripts/run_sanitizers.sh asan')
   Bash('.claude/skills/sanitizers/scripts/run_sanitizers.sh tsan')
   ```

2. 終了コードで判断する。

   | 終了コード | 意味 | 対処 |
   |-----------|------|------|
   | 0 | すべてのテストが通った | なし |
   | 1 | sanitizer が問題を検出した、またはビルド・テストが失敗した | 出力の sanitizer レポートを読み、コードを修正する |
   | 2 | 環境の問題で TSan を実行できない | 下記「TSan が実行できない環境」を参照 |

**終了コード 2 を 0 と同じに扱わない。** 2 は「データ競合が無かった」ではなく
「データ競合を調べられなかった」を意味する。

## TSan が実行できない環境

### 何が起きているか

TSan は自身のシャドウメモリを固定アドレスに置く。そのため共有ライブラリと
メインスレッドのスタックが特定の領域（x86-64 では `0x7e8000000000` 以上）に
配置されている必要がある。ASLR のエントロピーが TSan の想定（30 bit）を
超える環境では、条件を満たさない配置になることが多い。

LLVM 18.1 以降の TSan は、`personality(ADDR_NO_RANDOMIZE)` で ASLR を
無効化して自身を再実行することで回避する。コンテナの
seccomp（secure computing mode、システムコールのフィルタリング機構）が
このシステムコールを拒否すると、回避が働かず起動時に異常終了する。

### 判定方法

```bash
setarch "$(uname -m)" -R /bin/true
```

`setarch -R` は TSan のランタイムと同じ `personality(ADDR_NO_RANDOMIZE)` を
発行してからコマンドを exec する。拒否される環境では
`failed to set personality to ...: Operation not permitted` を出して失敗する。

`/proc/sys/kernel/randomize_va_space` は見ない。これはホストの ASLR 設定であり、
コンテナが `personality` を発行できるかとは別の話である。

### 対処

`personality(ADDR_NO_RANDOMIZE)` を許可する seccomp プロファイル
`.devcontainer/seccomp-tsan.json` をコンテナへ適用する。適用は
`.devcontainer/devcontainer.json` の `runArgs` に次の 1 要素を加えて行う。
**適用にはコンテナのリビルドが必要**である。

```json
"--security-opt", "seccomp=${localWorkspaceFolder}/.devcontainer/seccomp-tsan.json"
```

プロファイルは `bash .devcontainer/make-seccomp-profile.sh` で生成する。
Docker の既定プロファイルへ規則を 1 件だけ追加したものであり、
他のシステムコールのフィルタは既定のまま残る。

> `--security-opt seccomp=unconfined` は使わない。すべてのシステムコールの
> フィルタが外れる。ホストの `vm.mmap_rnd_bits` を下げる方法も採らない。
> 影響がコンテナの外へ及ぶ。

## プロジェクトごとの調整

構成は環境変数で上書きする。**スクリプトを書き換えない。**

| 環境変数 | 既定値 | 用途 |
|---------|-------|------|
| `SANITIZER_CXX_COMPILER` | `clang++-20` | C++ コンパイラ |
| `SANITIZER_C_COMPILER` | 未設定 | **設定したときだけ** C 側も構成する |

`project()` に `C` を含まないプロジェクトへ `CMAKE_C_COMPILER` を渡すと
CMake が「指定された変数が使われていない」と警告するため、既定では渡さない。

## この方式を採る理由

### プロジェクト固有のオプションに頼らない

`-DENABLE_TSAN=ON` のようなプロジェクト固有のオプションで制御すると、
そのオプションを定義していないプロジェクトへ渡したときに CMake は
「Manually-specified variables were not used」の警告を出すだけで
**終了コード 0 で成功する**。sanitizer 無しのビルドができあがり、
テストは通るが何も検証していない状態になる。

`CMAKE_CXX_FLAGS` と `CMAKE_EXE_LINKER_FLAGS` は CMake の組み込み変数であり、
プロジェクト側の CMake コードによる対応を必要としない。
テンプレート由来のプロジェクトでもそのまま動く。

### CMakePresets.json に sanitizer の構成を書かない

理由は 2 つある。

第 1 に、プリセットにも同じ構成を書くと、構成のレシピがプリセットと
このスクリプトの 2 か所に分かれる。片方だけが更新されたとき、
同じ名前の構成が経路によって別のものを指す。

第 2 に、プリセット経由の実行（`ctest --preset tsan`）はこのスクリプトを通らない。
TSan の実行前に行う ASLR の事前条件判定が飛ばされ、TSan が起動に失敗しても
その結果が「データ競合が無かった」として扱われる。

### UBSan に `-fno-sanitize-recover=all` を付ける

UBSan は既定では違反を報告して実行を継続する。テストは緑のまま通過するため、
違反があっても失敗として現れない。最初の違反で異常終了させる。

### `CMAKE_BUILD_TYPE=Debug` を固定する

`-DNDEBUG` が入らず `assert` が有効なまま実行される。
事前条件違反が無効化されない状態で sanitizer を通す。

## 実行する場所を 1 つにする

このスクリプトは sanitizer を起動する場所である。
ほかに入口を設ける場合は、このスクリプトを呼ぶ。

sanitizer のコマンドラインを新たに書き足さない。書き足すと、ASLR の
事前条件チェックを通らない経路ができる。その経路では TSan の失敗が
「データ競合が無かった」として扱われる。
