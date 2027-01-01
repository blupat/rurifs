# テスト仕様書: rurifs-umount

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、`rurifs-umount`に属する対象クラスのユニットテストの観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## UmountCli

TU-123。`run()` の行は、ソケット（`SocketCalls`）とアンマウント（`UmountCalls`）をスタブに差し替えて確かめる。前提に書かないことは、すべて成功する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-123-01 | マウント先 1 つ | `parse()` を呼ぶ | `mountpoint` がその値 |
| TU-123-02 | `-h` と `--help` | `parse()` を呼ぶ | `help_requested` が真 |
| TU-123-03 | `-V` と `--version` | `parse()` を呼ぶ | `version_requested` が真 |
| TU-123-04 | 引数なし | `parse()` を呼ぶ | `kInvalidOption` |
| TU-123-05 | 未知のオプション | `parse()` を呼ぶ | `kInvalidOption` |
| TU-123-06 | マウント先 2 つ | `parse()` を呼ぶ | `kInvalidOption` |
| TU-123-07 | なし | `write_usage()` を呼ぶ | 3 つの終了ステータスの説明がある |
| TU-123-08 | 成功の文が届く | `run()` を呼ぶ | `kUmountExitSuccess` |
| TU-123-09 | 書き出しの失敗の文が届く | `run()` を呼ぶ | `kUmountExitUnconfirmed` で、その文を `err` へ書く |
| TU-123-10 | 結果が届かずに接続が切れる（受信が 0 を返す・失敗する） | `run()` を呼ぶ | `kUmountExitUnconfirmed` で、理由を `err` へ書く |
| TU-123-11 | `unmount()` が失敗する | `run()` を呼ぶ | `kUmountExitNotUnmounted` で、SIGTERM を送らない |
| TU-123-12 | アンマウントの後の一覧に、同じ取り付け元のマウントが別の場所に 2 つある | `run()` を呼ぶ | `kUmountExitUnconfirmed` で、2 つの場所を `err` へ書く |
| TU-123-13 | パスを解決できない | `run()` を呼ぶ | `kUmountExitNotUnmounted` で、アンマウントしない |
| TU-123-14 | 一覧にその場所が無い | `run()` を呼ぶ | 同上 |
| TU-123-15 | `user_id` の無いマウント | `run()` を呼ぶ | 同上 |
| TU-123-16 | 1 回目につなぐと `ECONNREFUSED`、2 回目はつながる | `run()` を呼ぶ | `kUmountExitSuccess` |
| TU-123-17 | いつも `ECONNREFUSED` | `run()` を呼ぶ | `kConnectAttempts` 回つないで `kUmountExitNotUnmounted`。アンマウントしない |
| TU-123-18 | つなぐと `EACCES` | `run()` を呼ぶ | 1 回だけつないで `kUmountExitNotUnmounted` |
| TU-123-19 | ソケットを作れない | `run()` を呼ぶ | `kUmountExitNotUnmounted` |
| TU-123-20 | 相手を調べられない | `run()` を呼ぶ | `kUmountExitNotUnmounted` で、アンマウントしない |
| TU-123-21 | 相手のユーザーが、マウントの `user_id` と違う | `run()` を呼ぶ | 同上 |
| TU-123-22 | 相手の pidfd を開けない | `run()` を呼ぶ | 同上 |
| TU-123-23 | 成功の文が届く | `run()` を呼ぶ | 結果を待つ前に、待っていることを `out` へ書く |
| TU-123-25 | アンマウントの後の一覧に、別の取り付け元のマウントがある | `run()` を呼ぶ | `kUmountExitSuccess` |
| TU-123-26 | `argc` が 0 | `parse()` を呼ぶ | `kInvalidOption` |
| TU-123-27 | なし | `write_version()` を呼ぶ | `rurifs-umount` と版がある |
| TU-123-28 | 成功の文が届く | `run()` を呼ぶ | `unmount()` の後に 1 回だけ、相手の pidfd へSIGTERM を送る |
| TU-123-29 | TU-123-12 と同じ | `run()` を呼ぶ | SIGTERM を送らない |
| TU-123-30 | `unmount()` が、プログラムを起こせない理由で失敗する | `run()` を呼ぶ | その理由を `err` へ書く |
| TU-123-24 | 成功の文が届く | `run()` を呼ぶ | 開いた記述子をすべて閉じる |

## PosixUmountCalls

TU-124。本物のシステムコールを呼ぶ。アンマウントのプログラムは、終わり方の決まったプログラムに差し替える。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-124-01 | シンボリックリンクと `.` を含むパス | `canonical_path()` を呼ぶ | 実体の絶対パス |
| TU-124-02 | 無いパス | `canonical_path()` を呼ぶ | `kNotFound` |
| TU-124-03 | 0 で終わるプログラム | `unmount()` を呼ぶ | 成功 |
| TU-124-04 | 無いプログラム | `unmount()` を呼ぶ | `kHostIo` で、`detail` にプログラムの名前がある |
| TU-124-05 | シグナルで終わるプログラム | `unmount()` を呼ぶ | `kHostIo` |
| TU-124-06 | 動いている子プロセス | `open_process()` と `ask_to_finish()` を呼ぶ | 子プロセスが SIGTERM で終わる |
| TU-124-07 | 無いプロセス | `open_process()` を呼ぶ | 負の値 |
| TU-124-08 | なし | `mount_table()` を呼ぶ | ルート（`/`）のマウントがある |
| TU-124-09 | 1 で終わるプログラム | `unmount()` を呼ぶ | `kHostIo` |
| TU-124-10 | 引数を書き出すプログラム | `unmount()` を呼ぶ | 引数が `-u` とパス |
| TU-124-11 | SIGCHLD を無視した状態で、1 で終わるプログラム | `unmount()` を呼ぶ | 失敗 |
