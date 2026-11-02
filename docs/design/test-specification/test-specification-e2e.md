# テスト仕様書: E2E テスト

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
E2E テスト（`tests/e2e/`）の観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## E2Eテスト

`tests/e2e/`。実際に`blurayfs`バイナリをプロセスとして起動し、外部から観測できる
挙動（マウント・ファイル操作・アンマウント・並行アクセス）を検証する。
`fuse_device_available()`が`false`の場合、対象テストは`GTEST_SKIP()`する
（`/dev/fuse`が使えない環境向け。`ctest`の集計上は`Passed`にしか見えないため、
スキップの事実を確認したい場合は`ctest -V`でテストバイナリの`[ SKIPPED ]`
出力を見る）。起動失敗系（TE-02）は`fuse_session_mount()`到達前に失敗するため
このチェックを行わない。

**共通前提（`MountedImage`を使う全テスト）**: `MountedImage`がデーモンの終了を待つとき（`unmount()`または`stop_with_signal()`の 1 回目）に、
デーモンの終了コードを検査し、`ASAN_OPTIONS`/`UBSAN_OPTIONS`/`TSAN_OPTIONS`の
`log_path`出力（sanitizer有効ビルドのみ）に検出報告が無いかを検査する
（`check_sanitizer_result()`、`tests/support/e2e/sanitizer_check.cpp`）。
異常があれば個々のテストの成否によらず`ADD_FAILURE()`で失敗になる
（`product-requirements.md`「E2Eテストにおけるsanitizer適用条件」）。

### mount_and_read_test.cpp（TE-01）

解決可能な Metadata Partition を持つ仮想ディスクイメージ（`.cache/e2e-images/`に
キャッシュ）をマウントし、基本操作を検証する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TE-01-01 | マウント済みイメージ | ルートディレクトリを列挙する | `FILE.TXT`/`DIR`が見える |
| TE-01-02 | 同上 | `FILE.TXT`を読み出す | 内容が原本と一致する |
| TE-01-03 | 同上 | `FILE.TXT`を別ファイルへコピーする | コピー先の内容が原本と一致する |
| TE-01-04 | 同上 | ツリー全体を再帰列挙する | 全エントリが見つかる |
| TE-01-05 | 同上 | `FILE.TXT`のSHA-256を計算する | 期待値と一致する |
| TE-01-06 | マウント済み | `fusermount3 -u`でアンマウントする | デーモンが終了コード0で終わる |
| TE-01-07 | マウント済み | `/proc/mounts`を確認する | オプションに`ro`が含まれる |
| TE-01-08 | マウント済み | `FILE.TXT`を`O_WRONLY`で開く | オープン時点で失敗し、`errno`が`EROFS`になる |
| TE-01-09 | マウント済み | `unlink(FILE.TXT)`を試みる | 失敗し、`errno`が`EROFS`になる |
| TE-01-10 | マウント済み（`EXTERN.TXT`は immediate allocation ではなく、Partition Reference Number 0 を指す long_ad の外部エクステント。`BlockCache`経由で読む） | `EXTERN.TXT`を読み出す | 内容が原本と一致する（`BlockCache::read_block()`が実際の媒体ブロック数で正しく境界判定されることの確認。TE-01-02/05が検証する`FILE.TXT`はimmediate allocation のためこの経路を通らない） |
| TE-01-12 | マウント済み | デーモンへ SIGTERM を送る | デーモンが終了コード 0 で終わり、マウントポイントがマウントされていない |
| TE-01-13 | マウント済み | デーモンの各スレッドのシグナルのマスク（`/proc/<pid>/task/<tid>/status` の `SigBlk`）を読む | main のスレッド（TID がデーモンの PID と同じもの）以外のすべてのスレッドが、SIGHUP・SIGINT・SIGTERM を止めている |

> **番号 TE-01-11 は欠番とし、再利用しない。**Sparing Table による読み替えを削除した（A-24）。

### startup_failure_test.cpp（TE-02）

`fuse_session_mount()`到達前に失敗する経路。`/dev/fuse`を必要としない。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TE-02-01 | 存在しないイメージファイルパスを`--image`に指定して起動する | 終了ステータスとstderrを検査する | 終了コード1、`kDeviceNotFound`相当のメッセージを含む |
| TE-02-02 | 空ファイル（0バイト）を`--image`に指定して起動する | 同上 | 終了コード1、`describe_mount_failure()`が空イメージに対して実際に出す文字列と一致する |

### concurrent_read_test.cpp（TE-03）

F-20の受け入れ条件（既定8プロセス）を検証する。`./scripts/sanitize.sh tsan`で
実行しThreadSanitizer警告0件であることを確認する。

イメージは`with_large_tree(18, 2)`（ルート直下に18ディレクトリ、各ディレクトリに
18個の、中身を Physical Partition に持つ非空のファイル。324ファイル・19ディレクトリ）で作る。FUSEの
`keep_cache = 1`（`src/fuse/fuse_adapter.cpp`）により、**同一ファイルへの
2回目以降の読み出しはカーネルのページキャッシュで完結しデーモンへ届かない**。
そのため、各プロセスに異なるファイルを読ませて実際のREAD要求を発生させる。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TE-03-01 | マウント済みイメージ、8プロセスを`fork()`する | 各プロセスが異なるファイル（`root/"0"/"<i+1>"`）を読み、続けて全プロセスが同じ1ファイル（`root/"0"/"0"`）も読む | 全プロセスが両方の読み出しで期待どおりの内容（既知のSHA-256）を得る（後半は「同一ブロックへの並行要求の集約」(F-20) にも触れる） |
| TE-03-02 | 同上 | 半数がツリー全体を`recursive_directory_iterator`で再帰列挙し（`readdir`経路の並行化）、半数が共有ファイルを読む | 全プロセスが正常終了しクラッシュしない |

### d1_memory_test.cpp（TE-04）

メタデータ常駐メモリの KPI（ファイル 1 件あたり 2 KiB 以内。`architecture.md`
「リソース使用量」）に対する実測値を記録する。GTestの`ASSERT`では閾値そのものを
判定しない。実測値を記録することが目的であり、閾値超過時の対応を採るかどうかは
設計フェーズの判断事項のため。
木が実際に構築されたことだけは`ASSERT`で検査する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TE-04-01 | 18分岐×4階層(104,976ファイル・6,175ディレクトリ)のキャッシュイメージと、最小構成のbaselineイメージ | 両イメージをマウントし、マウント後のRSS差分からイメージ自体のバイト数の差分を差し引いた値を、ファイル数・ノード数でそれぞれ割る | 木が完全に構築されている（`recursive_directory_iterator`の件数が期待ノード数と一致）ことを`ASSERT_EQ`で確認したうえで、実測値（バイト/ファイル・バイト/ノード）を標準出力へ記録する（閾値では判定しない） |
