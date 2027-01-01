# 機能設計書: `rurifs` の CLI

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
FUSE デーモン **`rurifs`** の CLI（受け付けるオプション・終了ステータス・
マウント失敗時のメッセージ形式）を定める。

親文書との境界は次のとおり:

- **本書に書く**: 利用者から見える`rurifs`のコマンドラインの外部仕様
- **[functional-design-fuse.md](functional-design-fuse.md)に残す**:
  オプションを解析・適用するクラス（`MountOptions`など）の設計

---

## API 設計

### CLI: `rurifs`

```
rurifs [FUSE オプション] [-o <マウントオプション>] <device> <mountpoint>
rurifs -h | --help | -V | --version
```

**rurifs が受け付ける FUSE のオプション**:

`MountOptions::parse()` が自前で解析し、この表と次の「rurifs 固有オプション」の表に無いオプションは
オプションの誤り（`kInvalidOption`）とする（`-o auto_unmount` など libfuse が持つものも含む）。
libfuse へ渡す引数は `MountOptions::build_fuse_args()` が組み立てる。
`-o ro` も `-o rw` も無ければ、rurifs が記録できるディスクは読み書きできるマウントに、記録できないディスクは読み取り専用のマウントになる。
ただし、記録できないディスクに当てるジャーナルが残っていれば、マウントを失敗させる（functional-design-journal.md「当てられないとき」）。

| オプション | 意味 |
|-----------|------|
| `-h` / `--help` | 使用法を stdout に出して終わる (F-34) |
| `-V` / `--version` | `rurifs <版>` を stdout に出して終わる (F-34)。`--help` と両方あれば `--help` を出す |
| `-f` | フォアグラウンド実行。ログ出力先が stderr へ切り替わる (F-12) |
| `-d` | デバッグ。`-f` を含み、`log_level=trace` 相当となる |
| `-s` | シングルスレッドセッションループ(既定はマルチスレッド) (F-20) |
| `-o allow_other` | 他ユーザーからのアクセスを許可 (F-09) |
| `-o ro` | 読み取り専用でマウントする。記録できるかを判定しない。`-o rw` と両方あれば後に書いたほうを採る (F-01) |
| `-o rw` | 読み書きできるマウントを要求する。rurifs が記録できないディスクではマウントを失敗させる（[functional-design-fuse.md](functional-design-fuse.md)「MountLifecycle」の「読み書きできるマウント」）。書き込みの操作は、`write`・`setattr`・`fallocate`・`setxattr`・`removexattr` と、名前空間の操作（F-32）を受け付ける。デバイスファイル・FIFO・ソケットの作成（`mknod`）には `EROFS` を返す。`--help` のこのオプションの説明に、`fsync(2)` はメディアへの記録を待たずホストのジャーナルを同期すること、ジャーナルがユーザーデータを平文で含むこと、ジャーナルを当てる先の判定がビット単位の複製を見分けられないこと、照合で検出できない書き換え（BD-RE で使用中の領域をその場で書き換えるなど）があることを書く (F-25 / F-30) |

**rurifs 固有オプション**:

| オプション | 型 | 既定値 | 要件 |
|-----------|----|--------|------|
| `log_level=<level>` | `error`\|`warn`\|`info`\|`debug`\|`trace` | `info` | F-12 |
| `cache_size=<size>` | サイズ(`K`/`M`/`G` 接尾辞可) | `256M` | F-08 / F-19。ユーザーデータのキャッシュと、ツリー構築中に持つメタデータの上限。32 MiB 以上の 32 MiB の整数倍に限り、満たさなければオプションの誤り（`kInvalidOption`）とする |
| `ready_timeout=<sec>` | 整数 | `90` | F-17。レディ待ちの全体のタイムアウト |
| `load_medium` | フラグ | 無効 | F-17。レディ待ちでトレイが開いていたら閉じる |
| `eject_on_unmount` | フラグ | 無効 | F-18 |
| `attr_timeout=<sec>` | 実数 | `1.0` | F-20。カーネルキャッシュの属性有効期間 |
| `entry_timeout=<sec>` | 実数 | `1.0` | F-20。同 エントリ有効期間 |
| `dirty_limit=<size>` | サイズ(`K`/`M`/`G` 接尾辞可) | `256M` | F-25。載せた結果 dirty の総量がこれを超えた `write(2)` は、データを dirty 層に載せたうえで、総量がこれ以下に戻るまで完了しない（先に完了を待たせた `write(2)` が残る間に来た `write(2)` も、その後に完了する）。書き出しに失敗して総量を減らせないときは、`EIO` で完了する。64 KiB 以上の 64 KiB の整数倍 |
| `flush_interval=<sec>` | 整数 | `300` | F-25。最も古い dirty データがこの秒数たったら書き出す。1 以上 |
| `journal_dir=<パス>` | パス | `$XDG_STATE_HOME/rurifs`（`XDG_STATE_HOME`が無ければ`$HOME/.local/state/rurifs`） | F-30。ホスト側ジャーナルの置き場所。相対パスは起動したときの作業ディレクトリから数える。読み書きできるマウントで、無ければ`0700`で作り、実行ユーザーの所有でグループかほかのユーザーに書き込みの許可があれば`0700`に変え、ほかのユーザーの所有ならマウントを失敗させる |
| `journal_limit=<size>` | サイズ(`K`/`M`/`G` 接尾辞可) | `2G` | F-30。置き場所全体の大きさの上限。超えたら使っていないジャーナルを古い順に消し、使っているジャーナルだけで超えたら追記をやめる。64 MiB 以上 |
| `recovery=partial` | 値は `partial` だけ | 無効 | F-30。残っているジャーナルを当てられないとき、マウントを失敗させずに、戻せる変更だけを戻して読み書きできるマウントにする。戻せなかった操作をログに出し、使ったジャーナルを`.rejected-<日時>`の名前で残す（functional-design-journal.md「当てられないとき」）。当てられないときのほかは、付けても動作は変わらない。復旧しても記録できないディスクでは、付けてもマウントを失敗させる |
| `verify_data` | フラグ | 無効 | F-36。ファイルデータを、ドライブの書き込み後ベリファイを省かずに記録する。無効のときは、ドライブが対応していれば（BD-R は VNR (Verify Not Required)、BD-RE は Streaming）、ファイルデータをベリファイを省いて記録する。メタデータは常にベリファイを省かずに記録する。`--help` のこのオプションの説明に、BD-R と BD-RE のそれぞれの省き方を書く |
| `uid=<n\|名前>` | 整数またはユーザー名 | ディスクの値 | F-21。全ファイルの `st_uid` を上書きする |
| `gid=<n\|名前>` | 整数またはグループ名 | ディスクの値 | F-21。全ファイルの `st_gid` を上書きする |
| `umask=<8進>` | 8 進数 | `0000` | F-21。ファイルとディレクトリの双方から権限ビットを落とす |
| `fmask=<8進>` | 8 進数 | `umask` の値 | F-21。ファイルにのみ適用し `umask` より優先する |
| `dmask=<8進>` | 8 進数 | `umask` の値 | F-21。ディレクトリにのみ適用し `umask` より優先する |

`--help` は、オプションの一覧の後に「BD-R における容量消費」の独立した節を持ち、次のことを書く (F-31)。

- ファイルを書き換えても、前の内容の場所は空きに戻らない
- ファイルの削除・縮小と、`fallocate(2)` で穴を開けることでは、空きは戻らない
- 記録は 64 KiB 単位で、その単位の残りは後から使えない
- 断片化したファイルを書き直してまとめても、元の場所は空きに戻らない
- ファイルを伸ばしてできた穴に書くと、新しく容量を使う
- `fallocate(2)` は空きを調べるだけで、場所を予約しない

> **`attr_timeout` / `entry_timeout` を 1.0 秒にする理由**: 書き込みの内容とサイズはカーネルを通るので、
> 書いたプロセスと別のプロセスにもすぐ見える。一方、書き出しで変わる `st_blocks` はカーネルを通らずに変わるので、
> `attr_timeout` の間は古い値が見える。この間を短く保つため、大きな値にしない。

**終了ステータス**:

| 値 | 意味 |
|----|------|
| 0 | 正常にアンマウントされた。`-h`/`--help`・`-V`/`--version` で表示して終えた場合も 0 |
| 1 | マウントに失敗した(デバイス・権限・メディア・オプション不正) |
| 2 | マウント中に致命的なエラーが発生した(無効化状態のままアンマウントされた)、またはアンマウントの書き出しに失敗した（F-25） |

記録の終わりまで待って結果を端末に出すアンマウントは、`rurifs-umount` で行う（[functional-design-umount.md](functional-design-umount.md)）。

**マウント失敗時のメッセージ形式** (`describe_mount_failure()`、F-14):

```
rurifs: <ErrorCode>: <detail>
rurifs: <案内>          ← 案内が定義されている ErrorCode のときだけ出る
```

1行目は常に出力し、`ErrorCode` の実値 (`to_string()`) と詳細説明を含む。
2行目は`functional-design-error-handling.md`「マウント失敗時の分類」の
「案内の要旨」列に対応する
英語1行の案内であり、案内の定義が無い `ErrorCode` では出力しない。

この形式に従わない例外が3つある。いずれも `ErrorCode` を持たず、
`describe_mount_failure()` を通らない。

1. **オプション解析の失敗**。`-o` のキー・値が不正なとき
   （`ErrorCode::kInvalidOption`、`MountOptions::parse()` が生成）は、
   `MountLifecycle::startup()` が呼ばれる前の段階で失敗するため、
   上記の形式にもこの `describe_mount_failure()` にも従わない。
   `main.cpp` が `detail` の1行と `MountOptions::help_text()` の全文を出す。
2. **`fuse_session_new()` の失敗**。`rurifs` が渡す
   FUSE引数は `MountOptions::build_fuse_args()` が組み立てる常に有効な
   固定パターンのみであり、現在の実装ではこの分岐が利用者の操作では
   実質到達しない（メモリ不足など `rurifs` の外側の要因でのみ起こりうる）。
   到達した場合、`main.cpp` は `"rurifs: failed to create the FUSE session"`
   の1行のみを出す。
3. **`fuse_session_mount()` の失敗**。`-o allow_other` を
   `/etc/fuse.conf` の `user_allow_other` 未設定で使った場合が代表例で、
   原因は `fusermount3`（libfuse）が自分の名前で出力する。`main.cpp` は
   `"rurifs: failed to mount at <mountpoint>"` の1行のみを出し、原因は含めない。
