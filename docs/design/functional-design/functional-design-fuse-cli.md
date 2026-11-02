# 機能設計書: `blurayfs` の CLI

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
FUSE デーモン **`blurayfs`** の CLI（受け付けるオプション・終了ステータス・
マウント失敗時のメッセージ形式）を定める。

親文書との境界は次のとおり:

- **本書に書く**: 利用者から見える`blurayfs`のコマンドラインの外部仕様
- **[functional-design-fuse.md](functional-design-fuse.md)に残す**:
  オプションを解析・適用するクラス（`MountOptions`など）の設計

---

## API 設計

### CLI: `blurayfs`

```
blurayfs [FUSE オプション] [-o <マウントオプション>] <device|--image <path>> <mountpoint>
blurayfs -h | --help | -V | --version
```

**blurayfs が受け付ける FUSE のオプション**:

`MountOptions::parse()` が自前で解析し、この表と次の「blurayfs 固有オプション」の表に無いオプションは
オプションの誤り（`kInvalidOption`）とする（`-o auto_unmount` など libfuse が持つものも含む）。
libfuse へ渡す引数は `MountOptions::build_fuse_args()` が組み立てる。

| オプション | 意味 |
|-----------|------|
| `-h` / `--help` | 使用法を stdout に出して終わる (F-34) |
| `-V` / `--version` | `blurayfs <版>` を stdout に出して終わる (F-34)。`--help` と両方あれば `--help` を出す |
| `-f` | フォアグラウンド実行。ログ出力先が stderr へ切り替わる (F-12) |
| `-d` | デバッグ。`-f` を含み、`log_level=trace` 相当となる |
| `-s` | シングルスレッドセッションループ(既定はマルチスレッド) (F-20) |
| `-o allow_other` | 他ユーザーからのアクセスを許可 (F-09) |
| `-o ro` | 読み取り専用。**指定の有無にかかわらず常に有効** (F-01) |

**blurayfs 固有オプション**:

| オプション | 型 | 既定値 | 要件 |
|-----------|----|--------|------|
| `--image <path>` | パス | — | 仮想ディスクイメージをマウントする。`<device>` と排他 (F-06) |
| `log_level=<level>` | `error`\|`warn`\|`info`\|`debug`\|`trace` | `info` | F-12 |
| `cache_size=<size>` | サイズ(`K`/`M`/`G` 接尾辞可) | `256M` | F-08 / F-19。ユーザーデータのキャッシュと、ツリー構築中に持つメタデータの上限。32 MiB 以上の 32 MiB の整数倍に限り、満たさなければオプションの誤り（`kInvalidOption`）とする |
| `read_retries=<n>` | 整数 | `3` | F-13。暫定値（課題管理表 I-5） |
| `retry_backoff_ms=<ms>` | 整数 | `100` | F-13。初回待機時間。暫定値（課題管理表 I-5） |
| `retry_backoff_max_ms=<ms>` | 整数 | `2000` | F-13。指数バックオフの上限。暫定値（課題管理表 I-5） |
| `ready_timeout=<sec>` | 整数 | `90` | F-17。レディ待ちの全体のタイムアウト |
| `load_medium` | フラグ | 無効 | F-17。レディ待ちでトレイが開いていたら閉じる |
| `eject_on_unmount` | フラグ | 無効 | F-18 |
| `ua_retry_limit=<n>` | 整数 | `8` | F-10。UNIT ATTENTION 再実行の上限 |
| `attr_timeout=<sec>` | 実数 | `1.0` | F-20。カーネルキャッシュの属性有効期間 |
| `entry_timeout=<sec>` | 実数 | `1.0` | F-20。同 エントリ有効期間 |
| `ignore_unrecorded` | フラグ | 無効 | F-02。種別 0 の AD が記録済み範囲外を指す場合、`EIO` ではなくゼロ埋めとして継続する。**構造的な破損を隠すため、サルベージ用途に限る** |
| `max_extents_per_file=<n>` | 整数 | `65536` | F-02 / F-25。上限超過時は当該範囲を `EIO` とする |
| `max_ad_chain=<n>` | 整数 | `1024` | F-02。AED 連鎖長の上限 |
| `uid=<n\|名前>` | 整数またはユーザー名 | ディスクの値 | F-21。全ファイルの `st_uid` を上書きする |
| `gid=<n\|名前>` | 整数またはグループ名 | ディスクの値 | F-21。全ファイルの `st_gid` を上書きする |
| `umask=<8進>` | 8 進数 | `0000` | F-21。ファイルとディレクトリの双方から権限ビットを落とす |
| `fmask=<8進>` | 8 進数 | `umask` の値 | F-21。ファイルにのみ適用し `umask` より優先する |
| `dmask=<8進>` | 8 進数 | `umask` の値 | F-21。ディレクトリにのみ適用し `umask` より優先する |

> **暫定値の扱い**: `read_retries` / `retry_backoff_ms` / `retry_backoff_max_ms` の
> 既定値は暫定値である（課題管理表 I-5）。F-13 は P0 の時点で既定値のドキュメント化を
> 要求するため、本書で値を定めて `--help` に記載している。値を変えるときは
> 本書と `--help` を同時に更新する。

> **`attr_timeout` / `entry_timeout` を無限大にしない理由**: F-20 の構造的制約。
> P0 ではディスク内容が変化しないため無限大でも正しいが、P1 で無効化通知が
> 必要になったときに設定経路ごと作り直すことを避ける。

**終了ステータス**:

| 値 | 意味 |
|----|------|
| 0 | 正常にアンマウントされた。`-h`/`--help`・`-V`/`--version` で表示して終えた場合も 0 |
| 1 | マウントに失敗した(デバイス・権限・メディア・オプション不正) |
| 2 | マウント中に致命的なエラーが発生した(無効化状態のままアンマウントされた) |

**マウント失敗時のメッセージ形式** (`describe_mount_failure()`、F-14):

```
blurayfs: <ErrorCode>: <detail>
blurayfs: <案内>          ← 案内が定義されている ErrorCode のときだけ出る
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
2. **`fuse_session_new()` の失敗**。`blurayfs` が渡す
   FUSE引数は `MountOptions::build_fuse_args()` が組み立てる常に有効な
   固定パターンのみであり、現在の実装ではこの分岐が利用者の操作では
   実質到達しない（メモリ不足など `blurayfs` の外側の要因でのみ起こりうる）。
   到達した場合、`main.cpp` は `"blurayfs: failed to create the FUSE session"`
   の1行のみを出す。
3. **`fuse_session_mount()` の失敗**。`-o allow_other` を
   `/etc/fuse.conf` の `user_allow_other` 未設定で使った場合が代表例で、
   原因は `fusermount3`（libfuse）が自分の名前で出力する。`main.cpp` は
   `"blurayfs: failed to mount at <mountpoint>"` の1行のみを出し、原因は含めない。
