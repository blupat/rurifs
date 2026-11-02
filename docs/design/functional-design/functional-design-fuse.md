# 機能設計書: FUSE レイヤー

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
FUSE レイヤーのクラス図とクラス詳細（責務・インターフェース・依存関係・設計上の要点）を定める。

親文書との境界は次のとおり:

- **本書に書く**: FUSE レイヤーに属する各クラスの設計
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。横断的な話題
  （データモデル定義・アルゴリズム設計・エラーハンドリング）は
  `functional-design-data-model.md`・`functional-design-algorithms.md`・
  `functional-design-error-handling.md`にある

---

## クラス図

```mermaid
classDiagram
    class ReplySink {
        <<interface>>
        +err(req, errnum: int) void
        +entry(req, entry: fuse_entry_param) void
        +attr(req, attr: stat, timeout: double) void
        +readlink(req, target: string) void
        +open(req, info: fuse_file_info) int
        +buf(req, data: span~const char~) void
        +statfs(req, stat: statvfs) void
        +xattr_size(req, count: size_t) void
        +lseek(req, offset: off_t) void
        +none(req) void
    }

    class LibfuseReplySink {
        +err(req, errnum: int) void
        ...
    }

    class FuseAdapter {
        -FileSystem& fs_
        -MountOptions& opts_
        -Logger& log_
        -Statistics& statistics_
        -ReplySink& sink_
        -AttrPolicy attr_policy_
        +do_lookup(req, parent: Ino, name) void
        +do_getattr(req, ino: Ino) void
        +do_readlink(req, ino: Ino) void
        +do_open(req, ino: Ino, info: fuse_file_info&) void
        +do_read(req, ino: Ino, size, off, info) void
        +do_opendir(req, info: fuse_file_info&) void
        +do_releasedir(req, info) void
        +do_readdir(req, ino: Ino, size, cookie, info) void
        +do_readdirplus(req, ino: Ino, size, cookie, info) void
        +do_statfs(req) void
        +do_getxattr(req, ino: Ino, name, size, caller: Caller) void
        +do_listxattr(req, ino: Ino, size, caller: Caller) void
        +do_lseek(req, ino: Ino, off, whence, info) void
        +do_forget(req) void
        +do_flush(req) void
        +do_release(req, info) void
        +do_fsync(req) void
        +do_init(conn: fuse_conn_info&) void
        +reply_readonly(req) void
        -find_or_reply(req, snap: Snapshot, ino: Ino) Node*
        -reply_if_medium_changed(req) bool
        -to_entry_param(attr: InodeAttr) fuse_entry_param
        -to_stat(attr: InodeAttr)$ stat
    }

    class Caller {
        +uint32 uid
        +uint32 gid
        +bool has_cap_sys_admin
    }

    note for FuseAdapter "to_errno(code) は\nErrnoMapというクラスのメンバではなく\nfuse/errno_map.hppの非メンバ関数"

    class MountOptions {
        +path device_path
        +optional~path~ image_path
        +path mountpoint
        +bool help_requested
        +bool version_requested
        +bool foreground
        +bool debug
        +bool single_threaded
        +bool allow_other
        +LogLevel log_level
        +size_t cache_size
        +uint32 read_retries
        +uint32 retry_backoff_ms
        +uint32 retry_backoff_max_ms
        +uint32 ready_timeout_sec
        +bool load_medium
        +bool eject_on_unmount
        +uint32 ua_retry_limit
        +double attr_timeout_sec
        +double entry_timeout_sec
        +bool ignore_unrecorded
        +uint32 max_extents_per_file
        +uint32 max_ad_chain
        +optional~uint32~ force_uid
        +optional~uint32~ force_gid
        +uint32 umask
        +optional~uint32~ fmask
        +optional~uint32~ dmask
        +parse(argc: int, argv: char**)$ Result~MountOptions~
        +help_text()$ string_view
        +version_text()$ string
        +attr_policy() AttrPolicy
        +build_fuse_args() vector~string~
    }

    class MountLifecycle {
        -SystemCalls& calls_
        -atomic~MountState~ state_
        -jthread watcher_
        +startup(opts: MountOptions, stats: Statistics, log: Logger, failures: ParseFailureLog) Result~FileSystemHandle~
        +watch_medium(handle: FileSystemHandle&, notifier: KernelCacheNotifier&) void
        +shutdown(handle: FileSystemHandle&, opts: MountOptions, logger: Logger&) void
        +state() MountState
    }

    class KernelCacheNotifier {
        <<interface>>
        +invalidate_inode(ino: Ino) void
    }

    class MountState {
        <<enumeration>>
        kInitial
        kAcquired
        kProbed
        kStopped
    }

    class FileSystemHandle {
        +unique_ptr~OpticalDevice~ device
        +unique_ptr~DeviceIoLock~ lock
        +unique_ptr~SnapshotSource~ tree_source
        +PartitionMapper partitions
        +uint64 medium_blocks
        +uint64 drive_free_blocks
    }

    LibfuseReplySink ..|> ReplySink
    FuseAdapter --> ReplySink
    FuseAdapter ..> Caller
    FuseAdapter *-- MountOptions
    MountLifecycle ..> MountState
    MountLifecycle ..> MountOptions
    MountLifecycle ..> FileSystemHandle
    MountLifecycle ..> KernelCacheNotifier
```

> `$` はスタティックメンバ（インスタンス状態を持たない）を表す。
> `LibfuseReplySink`・`LibfuseKernelCacheNotifier`・libfuse の関数表（`fuse_lowlevel_ops`）に登録する関数
>（`on_` で始まる関数）・`operations()`・
> `main()` のセッション駆動ロジックは `src/fuse/main.cpp` に置き、本図には
> `on_` で始まる関数を個々には列挙しない（→後述「`fuse_req_t` の実体化制約」）。

## FuseAdapter

**説明**: FUSE要求を`FileSystem`/`XattrView`の呼び出しへ変換する。各`do_xxx`
メンバ（`do_init`を除く）は「引数の取り出し→呼び出し→`sink_`への応答」の直線コード（内容を返すハンドラは先頭でメディア交換を確かめる）であり、`req`を
読み取らずそのまま`sink_`へ渡す。分岐は`FileSystem`/`XattrView`/`to_errno()`側
（M3-aで構造カバレッジ済み）に委ねる。`ReplySink`は`fuse_reply_*`を抽象化し、
本番は`LibfuseReplySink`（`main.cpp`）が実際のlibfuse関数を呼び、テストは
呼び出しを記録するだけの実装を注入して`fuse_req_t`を一切実体化せずに検証する。

**責務**:
- FUSE 要求の引数を取り出し、`FileSystem` / `XattrView` の呼び出しへ変換して
  `ReplySink` へ応答を渡す（`req` は不透明なまま転送するだけで中身を読まない）
- **書き込み系ハンドラの全てに対して** `reply_readonly()` を返し、`EROFS` とする (F-01)

**`fuse_req_t` の実体化制約**: `fuse_req_userdata()` / `fuse_req_ctx()` は
実体の無い `fuse_req_t`（ユニットテストが合成したポインタ）を渡すと
セグメンテーション違反になる（実測で確認済み）。そのため、これらを呼ぶコード
（`fuse_lowlevel_ops` に登録して要求を `FuseAdapter` のメソッドへ渡す `on_xxx`、`operations()`、実際に
`fuse_reply_*` を呼ぶ `LibfuseReplySink`、`main()` のセッション駆動ロジック）は
すべて `src/fuse/main.cpp` に置き、構造カバレッジの計測対象
（`blurayfs_fuse` ライブラリ）から外す。`FuseAdapter::do_xxx()` は `on_xxx` から
呼ばれる、ユニットテストで検証可能な本体である。

**インターフェース**:
```cpp
// 呼び出し元の資格情報。fuse_req_ctx() から main.cpp 側が組み立てる。
struct Caller {
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    bool has_cap_sys_admin = false;
};

// fuse_conn_info::capable のうち、blurayfs が要求する capability だけを返す。
// fuse_req_t を扱わないため main.cpp に置く理由が無く、FuseAdapter 側
// （測定対象）に置く。conn->want へは |= で足す（libfuse が init() 呼び出し前に
// 既定値を入れているため。代入すると既定値を捨てる）。
[[nodiscard]] unsigned negotiate_want(unsigned capable) noexcept;

// /proc/<pid>/status の内容から CAP_SYS_ADMIN（bit 21）の有無を読む。
// CapEff: 行が無い・解析できない場合は false（安全側）を返す
[[nodiscard]] bool parse_cap_sys_admin(std::istream& status);

// has_cap_sys_admin を実際の /proc から求める。この関数自体はテストしない
// （実プロセスの /proc に依存するため）。パース本体 (parse_cap_sys_admin) を
// 分離してあるのはテストのためである
[[nodiscard]] bool has_cap_sys_admin(pid_t pid);

// do_init() が行う fuse_conn_info の設定をまとめる。conn->want の確定
// (negotiate_want()) と conn->max_write の設定を行う。conn->max_read は
// 独自に上書きしない（fuse_session_new() 側の既定値と食い違うとマウントが
// 失敗するため。実測で確認済み）。max_write はこの制約を受けない。
void configure_connection(fuse_conn_info& conn) noexcept;

class FuseAdapter {
public:
    FuseAdapter(FileSystem& fs, const MountOptions& opts, Logger& log,
                Statistics& statistics, ReplySink& sink) noexcept;

    FuseAdapter(const FuseAdapter&) = delete;
    FuseAdapter& operator=(const FuseAdapter&) = delete;

    void do_lookup(fuse_req_t req, Ino parent, std::string_view name);
    void do_getattr(fuse_req_t req, Ino ino);
    void do_readlink(fuse_req_t req, Ino ino);
    void do_open(fuse_req_t req, Ino ino, fuse_file_info& info);
    void do_read(fuse_req_t req, Ino ino, std::size_t size, off_t off,
                 const fuse_file_info& info);
    void do_opendir(fuse_req_t req, fuse_file_info& info);
    void do_releasedir(fuse_req_t req, const fuse_file_info& info);
    void do_readdir(fuse_req_t req, Ino ino, std::size_t size,
                    std::uint64_t cookie, const fuse_file_info& info);
    void do_readdirplus(fuse_req_t req, Ino ino, std::size_t size,
                        std::uint64_t cookie, const fuse_file_info& info);
    void do_statfs(fuse_req_t req);
    void do_getxattr(fuse_req_t req, Ino ino, std::string_view name,
                     std::size_t size, const Caller& caller);
    void do_listxattr(fuse_req_t req, Ino ino, std::size_t size, const Caller& caller);
    void do_lseek(fuse_req_t req, Ino ino, off_t off, int whence,
                  const fuse_file_info& info);
    void do_forget(fuse_req_t req) const;
    void do_flush(fuse_req_t req) const;
    void do_release(fuse_req_t req, const fuse_file_info& info);
    void do_fsync(fuse_req_t req) const;
    void do_init(fuse_conn_info& conn);

    // F-01: 書き込み系は個別に登録したうえで一律 EROFS を返す
    void reply_readonly(fuse_req_t req) const;

private:
    [[nodiscard]] const Node* find_or_reply(fuse_req_t req, const Snapshot& snap, Ino ino);
    [[nodiscard]] bool reply_if_medium_changed(fuse_req_t req);
    [[nodiscard]] fuse_entry_param to_entry_param(const InodeAttr& attr) const noexcept;
    [[nodiscard]] static struct stat to_stat(const InodeAttr& attr) noexcept;
    // do_getxattr/do_listxattr が Caller から RequestContext を組み立てる
    [[nodiscard]] RequestContext build_context(const Caller& caller) const noexcept;
    void log_read_failure(Ino ino, std::uint64_t offset, const Error& error);

    FileSystem&        fs_;
    const MountOptions& opts_;
    Logger&            log_;
    Statistics&        statistics_;
    ReplySink&         sink_;
    AttrPolicy         attr_policy_;
};
```

**メソッド一覧**:

`do_xxx`メンバは、対応する`FileSystem`/`XattrView`のメソッド1つを呼び、成功
すれば`sink_`へ応答を渡し、失敗すれば`ErrorCode`をerrnoへマッピングして`sink_.err()`
を呼ぶ（個々の引数・戻り値の意味は、呼び出し先である
[functional-design-fs.md](functional-design-fs.md)の`FileSystem`/`XattrView`の
メソッド一覧を参照。ここでは繰り返さない）。

| メソッド／関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `FuseAdapter()`（コンストラクタ） | `public` | `fs`/`opts`/`log`/`statistics`/`sink`: 下位レイヤーと応答先 | - | - |
| `do_xxx`（`do_init`を除く17メソッド） | `public` | 上記の共通の説明を参照 | 上記の共通の説明を参照 | 上記の共通の説明を参照 |
| `do_init` | `public` | `conn`: 接続の設定 | なし（`void`）。`configure_connection()`を呼んでから、要求する capability をカーネルが対応しているかの INFO の行を出す。INFO が無効なら行を組み立てない | 失敗しない |
| `reply_readonly` | `public` | `req`: 書き込み系ハンドラが受けた要求 | なし（`void`）。`sink_.err(req, EROFS)`を呼ぶ | - |
| `find_or_reply` | `private` | `req`: 要求。`snap`: 版。`ino`: 探す対象 | 見つかった`Node*`。見つからなければ`sink_.err()`を呼んで`nullptr` | - |
| `reply_if_medium_changed` | `private` | `req`: 要求 | `fs_.medium_changed()`が真なら`kMediaChanged`の errno（`EIO`）で応答して`true`。偽なら何もせず`false`。内容を返すハンドラ（`do_lookup`・`do_getattr`・`do_readlink`・`do_open`・`do_read`・`do_opendir`・`do_readdir`・`do_readdirplus`・`do_getxattr`・`do_listxattr`・`do_lseek`）が先頭で呼ぶ（`do_open`は書き込みのフラグを`EROFS`にした後）。メディアが交換された後に、RAM 上のツリーとキャッシュから前のディスクの内容を返さないためである (F-10)。`do_statfs`と、資源を手放すだけのハンドラは呼ばない | 失敗しない |
| `to_entry_param` | `private` | `attr`: 変換元の属性 | `fuse_entry_param`（`entry`応答の材料） | 失敗しない |
| `to_stat` | `private static` | `attr`: 変換元の属性 | `struct stat`（`attr`応答の材料） | 失敗しない |
| `log_read_failure` | `private` | `ino`/`offset`: 読もうとしたファイルと位置。`error`: `read_file()`の失敗 | なし（`void`）。`do_read`が`EIO`を応答するときに呼ばれ、ファイル・位置・エラーの種類・LBA（`error`が持つときだけ）・詳細を ERROR で出す。`EIO`だけでは読めなかった場所をアプリケーションから知る手段が無いためである | 失敗しない |
| `build_context` | `private` | `caller`: 資格情報 | `attr_policy_`/`statistics_`/`log_`への参照を束ねた`RequestContext` | 失敗しない |
| `parse_cap_sys_admin`（非メンバ関数） | `public` | `status`: `/proc/<pid>/status`相当の内容 | `CAP_SYS_ADMIN`（bit 21）の有無 | `CapEff:`行が無い・解析できない場合は`false`（安全側） |
| `has_cap_sys_admin`（非メンバ関数） | `public` | `pid`: 対象プロセスID | `/proc/<pid>/status`を読んで判定した結果 | この関数自体はテストしない（実プロセスの`/proc`に依存するため） |
| `negotiate_want`（非メンバ関数） | `public` | `capable`: `fuse_conn_info::capable`（カーネルが対応する機能） | blurayfsが要求するcapability（`kRequestedCapabilities`の全ビット）のうちカーネルが対応するものだけ（AND） | 失敗しない |
| `configure_connection`（非メンバ関数） | `public` | `conn`: 設定対象の`fuse_conn_info` | なし（`void`）。`conn->want`へ`negotiate_want()`の結果をORで足し、`conn->max_write`を64 KiBに設定する。`conn->max_read`は上書きしない | 失敗しない |
| `describe_capabilities` | `-`（匿名名前空間） | `capable`: `fuse_conn_info::capable`（カーネルが対応する機能） | `kRequestedCapabilities`の名前を、`capable`にビットがあるもの（カーネルが対応している）と無いもの（対応していない）に分けて並べた 1 行 | 失敗しない |
| `to_handle` | `-`（匿名名前空間） | `snapshot`: `do_open`/`do_opendir`が確保した`Snapshot` | `fuse_file_info::fh`（64 ビット）へ収める値。`std::bit_cast`で写す（`reinterpret_cast`を使わない理由は開発ガイドライン「オンディスク構造の解析」と同じ） | 失敗しない |
| `snapshot_of` | `-`（匿名名前空間） | `info`: `to_handle`の値を`fh`に持つ`fuse_file_info` | その`Snapshot` | 失敗しない |
| `to_timespec` | `-`（匿名名前空間） | `point`: 日時 | `struct timespec`。1970 年より前は`tv_nsec`が 0 以上になるよう秒を 1 つ繰り下げる | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `fs_` | `private` | 呼び出し先の`FileSystem` |
| `opts_` | `private` | マウントオプション。`keep_cache`等の判定に使う |
| `log_` | `private` | ログ出力先 |
| `statistics_` | `private` | KPI実測用カウンタ |
| `sink_` | `private` | 応答先。本番は`LibfuseReplySink`、テストは記録だけの実装 |
| `attr_policy_` | `private` | `opts_.attr_policy()`から構築した属性ポリシー |
| `kRequestedCapabilities` | `-`（匿名名前空間の定数） | blurayfs が要求する capability のビットと libfuse のマクロ名の組（`RequestedCapability`）の表。`negotiate_want()`と`describe_capabilities()`はこの表だけを見る |

**`ReplySink::open()` だけ `int` を返す理由**:

`ReplySink` の宣言は `fuse_adapter.hpp`、すなわち `FuseAdapter` 自身が管理する
ヘッダにある。`main.cpp` の `LibfuseReplySink` はこの抽象クラスを継承して実装
するだけであり、オーバーライドのシグネチャは基底クラスの宣言に強制されるため、
**どのメソッドを `void` にしどれを `int` にするかを `LibfuseReplySink` 側で選ぶ
余地は無い**。この判断は、資源の所有権を知っている `FuseAdapter` 側だけが下せる。

実体の `fuse_reply_*` は、`fuse_reply_none` を除いていずれも `int` を返し、
応答の送信に失敗しうる（`fuse_lowlevel.h` の宣言コメント "Possible requests: ..."
の直後に "zero for success, -errno for failure to send reply" と明記されている。
`fuse_reply_none` だけが `void` である理由は下表を参照）。だが失敗しても
`FuseAdapter` 側に解放すべき資源が残るハンドラは `open`/`opendir` だけである。
両者は同じ `fuse_reply_open()` を共有するため `ReplySink::open()` も1つに
まとまっている（下表参照）。

大半のハンドラ（`readlink` を例にする）は、確保する資源が無いか、確保しても
ローカル変数なので、応答の成否によらず関数を抜けた時点で後始末が終わる。

```mermaid
sequenceDiagram
    actor App as 呼び出し元プロセス (例: ls)
    participant KFuse as カーネル (FUSE モジュール)
    participant Main as on_readlink (main.cpp)
    participant Adapter as FuseAdapter::do_readlink
    participant FS as FileSystem
    participant Sink as LibfuseReplySink<br/>(ReplySink の実装そのもの。別の実体ではない)

    App->>KFuse: ① readlink(2) を呼ぶ（保留される）
    KFuse->>Main: ② 問い合わせ（ここで on_readlink が動く）
    Main->>Adapter: do_readlink(req, ino)
    Adapter->>FS: readlink(snap, ino)
    FS-->>Adapter: Result<string_view>
    alt 成功
        Adapter->>Sink: readlink(req, target)
        activate Sink
        Sink->>KFuse: ③ fuse_reply_readlink(req, target)<br/>②への答えを届ける（内部の届け方は未検証）
        KFuse-->>Sink: 戻り値(int): 届いたか否か
        Note over Sink: ReplySink::readlink() は void 宣言のため、<br/>この戻り値をここで捨てる
        deactivate Sink
        KFuse-->>App: ④ readlink(2) が完了する（保留解除）
    else 失敗
        Adapter->>Sink: err(req, errno)
        Sink->>KFuse: fuse_reply_err(req, errno)
        KFuse-->>App: readlink(2) がエラーで完了する
    end
    Note over Adapter: 確保した資源は無い。<br/>③が届こうが届くまいが、<br/>do_readlink() 側でやることは無い。
```

`opendir`/`releasedir` はこの前提が崩れる。後始末（`Snapshot` の解放）が
**`do_opendir()` の中では完結せず、将来カーネルが `releasedir` を呼んでくれることに
委ねられている**。その `releasedir` が呼ばれるかどうかは、`fuse_reply_open()` が
実際にカーネルへ届いたかどうかに懸かっている。

```mermaid
sequenceDiagram
    actor App as 呼び出し元プロセス
    participant KFuse as カーネル (FUSE モジュール)
    participant Main as on_opendir (main.cpp)
    participant Adapter as FuseAdapter::do_opendir
    participant Sink as LibfuseReplySink<br/>(ReplySink の実装そのもの)

    App->>KFuse: opendir 相当の呼び出し（保留される）
    KFuse->>Main: 問い合わせ
    Main->>Adapter: do_opendir(req, info)
    Adapter->>Adapter: Snapshot をヒープに確保<br/>info.fh = ポインタ
    Adapter->>Sink: open(req, info)
    activate Sink
    Sink->>KFuse: fuse_reply_open(req, info)<br/>fh を含む答えを届ける（内部の届け方は未検証）
    KFuse-->>Sink: 戻り値(int): 届いたか否か
    Note over Sink: ReplySink::open() は int 宣言のため、<br/>do_opendir() がこの戻り値を見て判断する
    deactivate Sink

    alt fuse_reply_open() が正常に届いた場合
        KFuse->>KFuse: fh を保持する
        KFuse-->>App: 呼び出しが完了する
        Note over KFuse: 後で readdir → releasedir を呼ぶ
        KFuse->>Main: releasedir(fh)
        Main->>Adapter: do_releasedir(req, info)
        Adapter->>Adapter: unique_ptr で受け直して解放
    else fuse_reply_open() が届かなかった場合（要求が割り込まれた等。-ENOENT）
        KFuse-->>App: 呼び出しがエラーで完了する（または既に中断済み）
        Note over KFuse: fh を受け取っていないため<br/>releasedir を二度と呼ばない
        Note over Adapter: 戻り値が非 0 のため、<br/>ここで確保済み Snapshot を解放する（unique_ptr のスコープを抜ける）
    end
```

この2つの図の違いが、「`open()` だけ戻り値を見る意味がある」ことの根拠である。
`readlink` 側は、`fuse_reply_readlink()` が失敗してもカーネル側で何が起きるかは同じ
（答えが届かず、①の `readlink(2)` がいずれエラーで完了する）が、**blurayfs 側には
その結果を知って何かする必要のある資源が無い**。`open` 側だけ、`fuse_reply_open()`
の成否を知れば、その場で `Snapshot` を解放できる。

`ReplySink` の10メソッドが対応する実際の libfuse 関数とハンドラの対応:

| メソッド | 対応する libfuse 関数 | 使うハンドラ（libfuse 上の定義） | blurayfs での実際の呼び出し元 |
|---|---|---|---|
| `err` | `fuse_reply_err` | 任意のハンドラの失敗応答、および「成功だが返すデータが無い」応答 | 全ハンドラの異常系。`do_flush`/`do_release`/`do_fsync`/`reply_readonly` は成功時もこれで応答する（`errnum=0` が成功を表す） |
| `entry` | `fuse_reply_entry` | `lookup`/`mknod`/`mkdir`/`symlink`/`link`（名前→inode の対応を返す） | `do_lookup` のみ。書き込み系4つは blurayfs では EROFS 応答に差し替えているため使わない |
| `attr` | `fuse_reply_attr` | `getattr`/`setattr`（既知の inode の属性値を返す） | `do_getattr` のみ（`setattr` は EROFS） |
| `readlink` | `fuse_reply_readlink` | `readlink` | `do_readlink` |
| `open` | `fuse_reply_open` | `open`・`opendir`（ファイル/ディレクトリハンドルの確立を認める） | `do_open`・`do_opendir`。この2つが同じメソッドを共有する理由は libfuse 側が同じ関数を使うため |
| `buf` | `fuse_reply_buf` | `read`/`readdir`/`getxattr`/`listxattr`（生バイト列を返す） | `do_read`/`do_readdir`/`do_readdirplus`/`do_getxattr`/`do_listxattr` |
| `statfs` | `fuse_reply_statfs` | `statfs` | `do_statfs` |
| `xattr_size` | `fuse_reply_xattr` | `getxattr`/`listxattr`（バッファ長 0 の問い合わせに、必要バイト数だけ返す） | `do_getxattr`/`do_listxattr` の size=0 分岐 |
| `lseek` | `fuse_reply_lseek` | `lseek`（`SEEK_DATA`/`SEEK_HOLE` の解決結果を返す） | `do_lseek` |
| `none` | `fuse_reply_none` | `forget`/`forget_multi`/`retrieve_reply`（カーネルは応答を待たない一方通行の通知） | `do_forget`。`fuse_reply_none` は libfuse 自身の宣言が `void`（`int` ではない）ため、`ReplySink::none()` を将来も `int` にする理由が無い |

**依存関係**: `FileSystem` / `XattrView` / `MountOptions` / `Logger` / `Statistics` / `ReplySink`

> `ErrorCode` → errno の変換 (`to_errno()`) は `FuseAdapter` のメンバではなく、
> `include/blurayfs/fuse/errno_map.hpp` / `src/fuse/errno_map.cpp` に独立して置く。
> A-3（errno への変換を FUSE レイヤーに閉じる）を受けて、この変換を書いてよい
> 唯一の場所をファイル単位で区切って守るためである。
> `FuseAdapter` はこれを呼ぶだけである。

> 以下の設計上の要点は `on_xxx` という名前で記述しているが、これは
> `src/fuse/main.cpp` の、`fuse_lowlevel_ops` に登録する関数の名前である。各 `on_xxx` は
> `fuse_req_userdata()`/`fuse_req_ctx()` で `FuseAdapter`/`Caller` を取り出し、
> 対応する `FuseAdapter::do_xxx()` へ委譲するだけの 1〜2 行のコードであり、
> ここで説明する分岐・判定のロジックはすべて `do_xxx()` 側にある。

**設計上の要点**:
- `on_open` は `fi->flags` に `O_WRONLY` / `O_RDWR` / `O_TRUNC` / `O_CREAT` が含まれていれば
  即座に `EROFS` (F-01)。`fi->keep_cache` は **`1` に固定する**。マウント中はディスク
  内容もツリーも変化しないという不変条件がある限り、無効化してよい理由が発生せず、
  `1` 以外の値には意味が無い。この不変条件が崩れる唯一の経路はメディア交換であり、
  そこでの対処は `MountLifecycle` の待ち受けによる `fuse_lowlevel_notify_inval_inode()` の
  明示的な発行（「MountLifecycle」）であって、このビットの値を利用者の指定で下げることではない
  （`attr_timeout`/`entry_timeout` とは性質が異なる。あちらは往復コストと鮮度の
  トレードオフを利用者が選べる連続値であり、実際に `-o` オプションとして提供する）
- `on_fsync` / `on_fsyncdir` は `fuse_reply_err(req, 0)` (F-01)
- `to_timespec()`（匿名名前空間）は、日時の秒未満（`tv_nsec`）を常に 0 以上 10^9 未満にする (F-02)。
  FUSE は秒未満を符号なしの欄で運ぶため、1970 年より前の日時で負の秒未満を渡すと別の値に置き換わる。
  秒は 0 方向へ切り捨てて取り出し、秒未満が負のときだけ 1 秒繰り下げる。`std::chrono::floor` で
  取り出さないのは、時点の型が表せる下限から 1 秒未満の値で、秒を元の単位へ戻す計算が溢れるためである
- `struct stat` の `st_blksize` には **65536 (ECC ブロック長)** を返す (F-31)。
  `statfs(2)` の `f_bsize` / `f_frsize` (2048) とは意味が異なる値であり、
  前者は「アプリケーションが揃えるべき I/O 単位」、後者は「割り当ての単位」である
- **`on_lseek` は F-01 の「ハンドラ未実装禁止」規定の例外にあたるが、P0 で実装する** (F-02)。
  `SEEK_HOLE` / `SEEK_DATA` 以外の `whence` はカーネルが処理するため到達しない。
  `FileSystem::lseek` を呼び、`fuse_reply_lseek` で応答する。
  `ENXIO` / `EINVAL` は `fuse_reply_err` で返す。**ディスク I/O を発行しない**
- **`on_lseek` は `read` と異なり `BlockCache` を一切呼ばない**。
  スナップショット上の `FileExtent` 列を走査するだけで解決する
- 初期化時に `FUSE_CAP_EXPORT_SUPPORT` を要求し、`lookup(parent, "..")` に応答する (F-09)
- ハンドラは**スナップショットハンドルをリクエストのスコープでのみ保持**し、
  `Node` への生ポインタをスコープ外へ持ち出さない (F-20)。
  例外は `opendir` / `releasedir` で、こちらは意図的にスコープを跨がせる(後述)

**ハンドラ登録の網羅性 (F-01)**:

`fuse_lowlevel_ops` の 44 メンバは、PRD F-01 の対応表に従って
「実装する」か「意図的に登録しない」かのいずれかに分類済みである。
`operations()` の初期化子には**分類の根拠をコメントとして併記**し、
登録漏れと意図的な未登録が区別できない状態を作らない。

| 登録しないハンドラ | 未登録時のカーネルの挙動 |
|--------------------|--------------------------|
| `access` | `-o default_permissions` により `st_mode` / `st_uid` / `st_gid` で判定 |
| `getlk` / `setlk` / `flock` | ローカルロックとして処理 |
| `bmap` | `FIBMAP` が `ENOSYS`。ブロックデバイス上の FS 向けの機能であり該当しない |
| `ioctl` | `ENOTTY` |
| `poll` | 該当するファイル種別を持たない |
| `retrieve_reply` | `fuse_lowlevel_notify_retrieve()` を呼ばないため到達しない |

**`on_init` (F-01)**:

`on_init()`（`main.cpp`）は userdata の `FuseAdapter` の `do_init()` を呼ぶだけであり、
判定・分岐はすべて `fuse_adapter.cpp`（測定対象）にある。

- `negotiate_want()` は `conn->capable` と要求ビットの **AND** を返す。
  `configure_connection()` はこれを `conn->want` へ **OR で足す**
  （`capable` を確認せずに `want` を立てない。`=` で代入すると、libfuse が
  `init()` 呼び出し前に入れた既定値を消してしまう）
- 要求するのは `FUSE_CAP_EXPORT_SUPPORT` / `FUSE_CAP_READDIRPLUS` /
  `FUSE_CAP_READDIRPLUS_AUTO` / `FUSE_CAP_PARALLEL_DIROPS` / `FUSE_CAP_ASYNC_READ` /
  `FUSE_CAP_SPLICE_READ` / `FUSE_CAP_SPLICE_WRITE` / `FUSE_CAP_SPLICE_MOVE`
- `FUSE_CAP_POSIX_ACL` (F-29) と `FUSE_CAP_WRITEBACK_CACHE` (F-25) は **P0 では要求しない**
- `configure_connection()` は `conn->max_write` を **64 KiB** に設定する
  (F-08 の ECC ブロック単位)。`conn->max_read` は**設定しない**。
  `fuse_session_new()` 自身もこの値を独立に管理しており、`on_init()` 側で
  上書きすると `"init() and fuse_session_new() requested different maximum
  read size"` でマウント自体が失敗する（実マウントでの動作確認時に判明・修正した）
- `do_init()` は、要求する capability を `capable` で判定し、カーネルが対応しているものと対応していないものを
  INFO で 1 行出す (F-12)。名前は libfuse のマクロ名で書き、対応していないものは `not supported:` の後に並べる。
  `want` に立てたものを接続で使うかは libfuse が決め、`init` から戻った後に組み立てる応答を blurayfs は知らないため、
  使うことが決まったとは書かない

**`on_destroy`**:

- 何もしない。後始末は、セッションループが終わった後に `main()` が `MountLifecycle::shutdown()` で行い、その順序はこのハンドラに書かない (F-10 / F-18)
- P1 では `shutdown()` の内部で最終フラッシュが走る (F-25)。**ハンドラ側の変更を要さない**

**`on_forget` / `on_forget_multi`**:

- 両方を登録し、`nlookup` を保持せず即座に `fuse_reply_none()` を呼ぶ
- メタデータツリーはマウント中ずっと生存し (F-08)、inode 番号は ICB 位置から
  決定的に定まる (F-09)。カーネルが参照を落としても解放すべき資源が無いため成立する
- **P1 で「削除済みだが `open` 中の inode」を導入する場合、この前提が崩れる** (F-32)。
  参照カウントを後から追加できるよう、両ハンドラは最初から登録しておく

**`on_flush` / `on_release`**:

- `on_flush` は `fuse_reply_err(req, 0)`。`close(2)` ごとに呼ばれるため、ここでディスク I/O を発行しない
- `on_release` はファイルハンドルの資源（先読みの状態 `ReadAhead`）だけを解放する
- P1 では `on_flush` が **書き戻しの完了を待たずに、検出済みのエラーだけを返す** (F-25)

**`on_open` / `on_read`（先読み）**:

- `on_open` は開いたファイルごとに先読みの状態（`ReadAhead`）を確保し、`fi->fh` に格納して `on_release` まで生存させる。
  `sink_.open()` が非 0 を返した場合は、`on_opendir` と同じくその場で解放し、`fi->fh` を 0 に戻す
- `on_read` は `FileSystem::begin_read()` で `Turn` を取り、`read_file()` が成功したら**応答の前に** `fi->fh` の状態から
  先読みの範囲（`ReadAhead::on_read()`）を決める。応答した後で `FileSystem::read_ahead()` にその範囲だけを渡す。
  応答を先読みで遅らせないためである。`fi->fh` に応答の前にしか触れないのは、応答した時点でカーネルから見て READ は終わっており、
  利用者がすぐ `close(2)` すると別のスレッドの `on_release` が状態を解放しうるためである。
  `Turn` は先読みが終わるまで保持するため、先読みの途中に別の要求の READ が割り込まない
- 状態を開いたファイルごとに持つため、同じファイルを複数のプロセスが別々の位置から読んでも判定が混ざらない。
  **NFS 経由（F-09）では先読みが働かない**。nfsd は読み出しのたびに短時間だけファイルを開くことがあり、そのたびに状態が初期化される

**`on_opendir` / `on_releasedir`**:

- `on_opendir` でスナップショットハンドルを確保し、**`fi->fh` に格納して
  `on_releasedir` まで生存させる**。`readdir` / `readdirplus` は `fi->fh` の
  スナップショットを参照し、自前で `acquire_snapshot()` を呼ばない
- これにより 1 回の `readdir` ループ全体が単一バージョンを見る (F-20)。
  P0 ではバージョンが 1 つしか無いため実質的な費用は無いが、P1 で必須になる
- `fi->cache_readdir` も `keep_cache` と同じ理由で **`1` に固定する**
  （前述「設計上の要点」の `keep_cache` を参照。マウント中は不変というのが理由であり、
  ディレクトリの列挙結果についても同じ不変条件が成り立つ）
- `sink_.open()` が非 0 を返した場合（カーネルが応答を受け取れなかった場合）、
  `on_releasedir` は二度と呼ばれない。この場合は `do_opendir()` がその場で
  確保済みのスナップショットハンドルを解放する（詳細は前述
  「`ReplySink::open()` だけ `int` を返す理由」を参照）

**`on_readdirplus`**:

- `readdir` と同じ列挙結果に `InodeAttr` を付加する。属性は RAM 上にあるため
  ディスク I/O を伴わない (F-08)
- `fuse_add_direntry_plus()` が要求する `fuse_entry_param` の `ino` / `generation` は
  `lookup` と同一の値を用いる (F-09)
- **属性は `AttrPolicy::apply()` を通す** (F-21)。`getattr` と異なる値を返さない

## ReplySink

**説明**: 実際の libfuse 呼び出しを抽象化する。本番は`LibfuseReplySink`（`main.cpp`）が
実装し、実際の`fuse_reply_*`を呼ぶ。テストは呼び出しを記録するだけの実装を注入し、
`fuse_req_t`を一切実体化せずに`FuseAdapter`を検証する。

**責務**: `fuse_reply_*`系のlibfuse呼び出しを抽象化し、`FuseAdapter`をテスト可能にする。

```cpp
class ReplySink {
public:
    virtual ~ReplySink() = default;

    virtual void err(fuse_req_t req, int errnum) = 0;
    virtual void entry(fuse_req_t req, const fuse_entry_param& entry) = 0;
    virtual void attr(fuse_req_t req, const struct stat& attr, double timeout) = 0;
    virtual void readlink(fuse_req_t req, const std::string& target) = 0;
    // open だけ戻り値を使う。理由は「ReplySink::open() だけ int を返す理由」を参照
    [[nodiscard]] virtual int open(fuse_req_t req, const fuse_file_info& info) = 0;
    virtual void buf(fuse_req_t req, std::span<const char> data) = 0;
    virtual void statfs(fuse_req_t req, const struct statvfs& stat) = 0;
    virtual void xattr_size(fuse_req_t req, std::size_t count) = 0;
    virtual void lseek(fuse_req_t req, off_t offset) = 0;
    virtual void none(fuse_req_t req) = 0;
};
```

**メソッド一覧**: 10メソッドが対応する実際のlibfuse関数・ハンドラ・呼び出し元は
「FuseAdapter」節の対応表（`ReplySink`の10メソッドが対応する実際のlibfuse関数と
ハンドラの対応）を参照。ここでは共通のアクセスのみ記す。

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~ReplySink()`（デストラクタ） | `public virtual` | なし | なし | - |
| `err`/`entry`/`attr`/`readlink`/`buf`/`statfs`/`xattr_size`/`lseek`/`none` | `public pure virtual` | ハンドラごとの応答データ | なし（`void`） | 実装依存 |
| `open` | `public pure virtual` | `req`/`info`: 応答データ | 応答の送信結果（`fuse_reply_open`の戻り値をそのまま返す） | 実装依存。**戻り値を呼び出し側が見る唯一のメソッド**（後述） |

**依存関係**: なし（抽象のみ）。実装は`LibfuseReplySink`（`main.cpp`）

**設計上の要点**:
- **`open()`だけ戻り値を使う**。理由は「FuseAdapter」節の「`ReplySink::open()` だけ
  `int` を返す理由」を参照
- 宣言は`fuse_adapter.hpp`（`FuseAdapter`自身が管理するヘッダ）に置く。実装
  （`LibfuseReplySink`）側にどのメソッドを`void`/`int`にするかを選ぶ余地は無い

## LibfuseReplySink

**説明**: `ReplySink`の本番の実装。`src/fuse/main.cpp`に置く（「FuseAdapter」節の
「`fuse_req_t` の実体化制約」）。

**責務**: `ReplySink`の各メソッドを、同じ名前の`fuse_reply_*`の呼び出しへ写す。

**インターフェース**:
```cpp
class LibfuseReplySink final : public ReplySink {
 public:
  void err(fuse_req_t req, int errnum) override;
  void entry(fuse_req_t req, const fuse_entry_param& entry) override;
  void attr(fuse_req_t req, const struct stat& attr, double timeout) override;
  void readlink(fuse_req_t req, const std::string& target) override;
  int open(fuse_req_t req, const fuse_file_info& info) override;
  void buf(fuse_req_t req, std::span<const char> data) override;
  void statfs(fuse_req_t req, const struct statvfs& stat) override;
  void xattr_size(fuse_req_t req, std::size_t count) override;
  void lseek(fuse_req_t req, off_t offset) override;
  void none(fuse_req_t req) override;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `err` | `public override` | `ReplySink::err`と同じ | なし（`void`）。`fuse_reply_err`を呼ぶ | 失敗しない（`fuse_reply_err`の戻り値は見ない） |
| `entry` | `public override` | `ReplySink::entry`と同じ | なし（`void`）。`fuse_reply_entry`を呼ぶ | 失敗しない（`fuse_reply_entry`の戻り値は見ない） |
| `attr` | `public override` | `ReplySink::attr`と同じ | なし（`void`）。`fuse_reply_attr`を呼ぶ | 失敗しない（`fuse_reply_attr`の戻り値は見ない） |
| `readlink` | `public override` | `ReplySink::readlink`と同じ | なし（`void`）。`fuse_reply_readlink`を呼ぶ | 失敗しない（`fuse_reply_readlink`の戻り値は見ない） |
| `open` | `public override` | `ReplySink::open`と同じ | `fuse_reply_open`を呼び、その戻り値を返す | 失敗しない（送信の失敗は戻り値で返す） |
| `buf` | `public override` | `ReplySink::buf`と同じ | なし（`void`）。`fuse_reply_buf`を呼ぶ | 失敗しない（`fuse_reply_buf`の戻り値は見ない） |
| `statfs` | `public override` | `ReplySink::statfs`と同じ | なし（`void`）。`fuse_reply_statfs`を呼ぶ | 失敗しない（`fuse_reply_statfs`の戻り値は見ない） |
| `xattr_size` | `public override` | `ReplySink::xattr_size`と同じ | なし（`void`）。`fuse_reply_xattr`を呼ぶ | 失敗しない（`fuse_reply_xattr`の戻り値は見ない） |
| `lseek` | `public override` | `ReplySink::lseek`と同じ | なし（`void`）。`fuse_reply_lseek`を呼ぶ | 失敗しない（`fuse_reply_lseek`の戻り値は見ない） |
| `none` | `public override` | `ReplySink::none`と同じ | なし（`void`）。`fuse_reply_none`を呼ぶ | 失敗しない（`fuse_reply_none`の戻り値は見ない） |

**フィールド一覧**: なし（データメンバを持たない）

**依存関係**: libfuse

## 非メンバ関数: main.cpp の `on_` で始まる関数と main

**説明**: libfuse に渡す関数表（`fuse_lowlevel_ops`）と、その表に登録する関数（`on_`で始まる関数。
`on_destroy`を除き、受け取った要求を`FuseAdapter`の対応するメソッドへ渡す）、`blurayfs`の`main`。`src/fuse/main.cpp`の匿名名前空間に置く（`main`を除く）。

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `on_lookup` | `-`（匿名名前空間） | libfuse の`lookup`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_lookup()`に`req, parent, name`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_getattr` | `-`（匿名名前空間） | libfuse の`getattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_getattr()`に`req, ino`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_readlink` | `-`（匿名名前空間） | libfuse の`readlink`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_readlink()`に`req, ino`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_open` | `-`（匿名名前空間） | libfuse の`open`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_open()`に`req, ino, *info`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_read` | `-`（匿名名前空間） | libfuse の`read`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_read()`に`req, ino, size, off, *info`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_opendir` | `-`（匿名名前空間） | libfuse の`opendir`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_opendir()`に`req, *info`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_releasedir` | `-`（匿名名前空間） | libfuse の`releasedir`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_releasedir()`に`req, *info`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_readdir` | `-`（匿名名前空間） | libfuse の`readdir`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_readdir()`に`req, ino, size, static_cast<std::uint64_t>(off), *info`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_readdirplus` | `-`（匿名名前空間） | libfuse の`readdirplus`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_readdirplus()`に`req, ino, size, static_cast<std::uint64_t>(off), *info`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_statfs` | `-`（匿名名前空間） | libfuse の`statfs`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_statfs()`に`req`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_getxattr` | `-`（匿名名前空間） | libfuse の`getxattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_getxattr()`に`req, ino, name, size, caller_of(req)`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_listxattr` | `-`（匿名名前空間） | libfuse の`listxattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_listxattr()`に`req, ino, size, caller_of(req)`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_lseek` | `-`（匿名名前空間） | libfuse の`lseek`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_lseek()`に`req, ino, off, whence, *info`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_forget` | `-`（匿名名前空間） | libfuse の`forget`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_forget()`に`req`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_forget_multi` | `-`（匿名名前空間） | libfuse の`forget_multi`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_forget()`に`req`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_flush` | `-`（匿名名前空間） | libfuse の`flush`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_flush()`に`req`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_release` | `-`（匿名名前空間） | libfuse の`release`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_release()`に`req, *info`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_fsync` | `-`（匿名名前空間） | libfuse の`fsync`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_fsync()`に`req`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_fsyncdir` | `-`（匿名名前空間） | libfuse の`fsyncdir`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_fsync()`に`req`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_setattr` | `-`（匿名名前空間） | libfuse の`setattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_mknod` | `-`（匿名名前空間） | libfuse の`mknod`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_mkdir` | `-`（匿名名前空間） | libfuse の`mkdir`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_unlink` | `-`（匿名名前空間） | libfuse の`unlink`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_rmdir` | `-`（匿名名前空間） | libfuse の`rmdir`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_symlink` | `-`（匿名名前空間） | libfuse の`symlink`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_rename` | `-`（匿名名前空間） | libfuse の`rename`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_link` | `-`（匿名名前空間） | libfuse の`link`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_create` | `-`（匿名名前空間） | libfuse の`create`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_write` | `-`（匿名名前空間） | libfuse の`write`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_write_buf` | `-`（匿名名前空間） | libfuse の`write_buf`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_setxattr` | `-`（匿名名前空間） | libfuse の`setxattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_removexattr` | `-`（匿名名前空間） | libfuse の`removexattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_fallocate` | `-`（匿名名前空間） | libfuse の`fallocate`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_copy_file_range` | `-`（匿名名前空間） | libfuse の`copy_file_range`ハンドラの引数 | なし（`void`）。`FuseAdapter::reply_readonly()`を呼び、`EROFS`を応答させる (F-01) | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_init` | `-`（匿名名前空間） | `userdata`: `FuseAdapter`。`conn`: 接続の設定 | なし（`void`）。`FuseAdapter::do_init()`に`*conn`を渡す | 失敗しない |
| `on_destroy` | `-`（匿名名前空間） | `userdata`: 使わない | なし（`void`） | 失敗しない |
| `adapter_of` | `-`（匿名名前空間） | `req`: 要求 | `fuse_req_userdata()`が返す`FuseAdapter` | 失敗しない |
| `caller_of` | `-`（匿名名前空間） | `req`: 要求 | `fuse_req_ctx()`の uid・gid と、pid から`has_cap_sys_admin()`で求めた可否を持つ`Caller` | 失敗しない |
| `make_operations` | `-`（匿名名前空間） | なし | `on_`で始まる関数を登録した`fuse_lowlevel_ops`。`access`/`getlk`/`setlk`/`bmap`/`ioctl`/`poll`/`retrieve_reply`/`flock`は載せない（「FuseAdapter」節「ハンドラ登録の網羅性」） | 失敗しない |
| `operations` | `-`（匿名名前空間） | なし | `make_operations`で 1 回だけ作った表 | 失敗しない |
| `mount_with_signal_handlers` | `-`（匿名名前空間） | `session`: 作ったセッション。`mountpoint`: マウントポイント | 設置とマウントが成功したか。`fuse_set_signal_handlers()`を呼んでから`fuse_session_mount()`を呼ぶ | どちらかの失敗で理由を標準エラー出力へ出して`false`。マウントの失敗ではハンドラを外してから返す |
| `start_watcher_with_signals_blocked` | `-`（匿名名前空間） | `lifecycle`/`handle`/`notifier`: `watch_medium()`へ渡すもの | なし（`void`）。SIGHUP・SIGINT・SIGTERM を`pthread_sigmask()`で止めてから`lifecycle.watch_medium(handle, notifier)`で待ち受けのスレッドを起こし（新しいスレッドは止めたマスクを受け継ぐ）、main のスレッドのマスクを元に戻す（下の「シグナルの扱い」） | 失敗しない |
| `main` | - | `argc`/`argv`: コマンドライン引数 | 終了コード。オプションを解析し（誤りなら理由と`--help`の全文を標準エラー出力へ出して`kMountExitFailure`、ヘルプか版の要求ならそれを出して`kMountExitSuccess`）、syslog を開いてから`MountLifecycle::startup()`で組み立て、`FileSystem`と`FuseAdapter`を作って FUSE セッションを動かす。セッションを作った後に`mount_with_signal_handlers()`でシグナルハンドラを設置してマウントし（下の「シグナルの扱い」）、`LibfuseKernelCacheNotifier`（`fuse_lowlevel_notify_inval_inode(session, ino, 0, 0)`を呼ぶ`KernelCacheNotifier`の実装）を作って`start_watcher_with_signals_blocked()`で待ち受けのスレッドを起こし、セッションループが終わったら`shutdown(handle, opts, logger)`を呼び、`fuse_remove_signal_handlers()`でシグナルハンドラを外してからセッションを壊す | 組み立て・セッションの作成・シグナルハンドラの設置・マウントに失敗すれば`kMountExitFailure`（組み立ての失敗は`describe_mount_failure()`で出す）。セッションループが失敗（負の値）で終わるか、`shutdown()`の前にメディア交換を検出していれば（`MediumWatch::has_changed()`）`kMountExitFatal` |

**依存関係**: `FuseAdapter` / `MountOptions` / `MountLifecycle` / `FileSystem` / `BlockCache` / `RetryingBlockReader` / `ReadOrder` / libfuse

**シグナルの扱い**:

- シグナルハンドラは自前で書かず、libfuse の `fuse_set_signal_handlers()` を使う。扱うシグナルはこの関数が決める。
  自前で書かないのは、シグナルハンドラの中で呼べる関数が限られ、ロックの取得やドライブの操作をしてはならないためである。
  blurayfs はハンドラの関数を書かない（空の関数も書かない）。呼ばれるのは libfuse の中の関数で、`fuse_session_exit()` で
  セッションを終わらせる印を付けるだけである。後始末は、セッションループを抜けた後の `main()` の普通の処理で行う
- **SIGTERM・SIGINT・SIGHUP**: セッションループを抜け（ループはシグナルの番号を返す）、`fusermount3 -u` で止めたときと同じく
  `fuse_session_unmount()` → `shutdown()`（待ち受けの停止 → ALLOW → `eject_on_unmount` なら排出）→
  `fuse_remove_signal_handlers()` → `fuse_session_destroy()` と進む。終了コードは `fusermount3 -u` で止めたときと同じ
  （メディア交換を検出していなければ 0）
- 次の場合は上の経路に入らない。起動時に親から無視を受け継いだシグナル（ジョブ制御の無いシェルの `&` での SIGINT、
  `nohup` での SIGHUP）は、`fuse_set_signal_handlers()` がハンドラを設置せず無視のままである（`nohup` で起動すると、
  SIGHUP は捕まえるシグナルに入らず、送っても動き続けた）。ハンドラを設置する前（プロセスの起動から
  `mount_with_signal_handlers()` を呼ぶまで。`startup()` とセッションの作成の最中を含む）に受けたシグナルは、
  既定の動作でプロセスを終わらせる。このときマウントはまだ無い
- SIGPIPE は `fuse_set_signal_handlers()` が設定し、受けてもプロセスは終わらず、セッションも続く
- それ以外のシグナルは blurayfs が扱いを設定せず、OS の既定の動作のままである。既定でプロセスを終わらせるシグナル
  （ハンドラを設置できない SIGKILL を含む）では、マウントの解除も `shutdown()` も行われない
- libfuse が作る要求のスレッド（ワーカー）は SIGHUP・SIGINT・SIGTERM を止めている（マウントしたデーモンの
  `/proc/<pid>/task/<tid>/status` の `SigBlk` で確かめた）。blurayfs が起こすスレッドも 3 つを止めた状態で起こし（`start_watcher_with_signals_blocked()`）、
  ハンドラが main のスレッドでだけ動くようにする。止めていないスレッドでハンドラが動くと、libfuse のハンドラは
  セッションに終わりの印を付けるだけで待っているスレッドを起こさないため、次の FUSE 要求が来るまでセッションループを
  抜けず、その要求は失敗する（待ち受けのスレッドだけへ `tgkill` で SIGTERM を送ると、13 秒経ってもデーモンは終わらず、
  次の `ls` が `ECONNABORTED` で失敗した）。`-s` でも同じである（`-s` で動かしたデーモンでも、待ち受けのスレッドは 3 つを止めていた）

シグナルを受けて終わるまでの流れは、[functional-design.md](../functional-design.md)「スレッドの関係」の図に示す。

## 非メンバ関数: to_errno (`fuse/errno_map.hpp`)

**説明**: `ErrorCode`をerrnoへ変換する非メンバ関数（`FuseAdapter`のメンバではない）。
A-3（errnoへの変換をFUSEレイヤーに閉じる）を受けて、この変換を書いてよい唯一の
場所をファイル単位で区切って守るためである。`FuseAdapter`はこれを呼ぶだけである。

```cpp
[[nodiscard]] int to_errno(ErrorCode code) noexcept;
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `to_errno` | `public`（非メンバ関数） | `code`: 変換したい`ErrorCode` | 対応するerrno値 | 全域関数であり失敗しない |

**依存関係**: `ErrorCode`（`functional-design-error-handling.md`）

## MountOptions

**説明**: `-o`の解析・既定値・`--help`・`--version`を担う値型。FUSEレイヤーから下位レイヤーへは
値として渡し、libfuseの型を持たない。不正な値はマウント前に拒否し、マウント
成立後に設定不備が発覚する状態を作らない。

**責務**:
- マウントオプション (`-o key=value`) と FUSE 標準オプションを解析し、既定値を与える
- **不正な値をマウント前に拒否する**。マウント成立後に設定不備が発覚する状態を作らない
- `--help` の本文を保持し、既定値の記載と実装を 1 箇所に揃える。`--version` の文字列も持つ
- 自身の値から、`fuse_session_new()` へ渡す起動引数（`-o` の再構成）を組み立てる。
  `parse()` が libfuse の CLI 形式を読み解く（一方向）のに対し、こちらは
  **逆方向**（自身の値から libfuse の CLI 引数を再構成する）の責務であり、
  `MountOptions` は libfuse の CLI 形式を双方向に扱う

**インターフェース**:
```cpp
struct MountOptions {
    std::string                  device_path;
    std::optional<std::string>   image_path;
    std::string                  mountpoint;

    bool help_requested = false;     // -h / --help
    bool version_requested = false;  // -V / --version

    bool foreground = false;
    bool debug = false;
    bool single_threaded = false;
    bool allow_other = false;

    LogLevel      log_level = LogLevel::kInfo;
    std::size_t   cache_size = std::size_t{256} * 1024 * 1024;
    std::uint32_t read_retries = 3;
    std::uint32_t retry_backoff_ms = 100;
    std::uint32_t retry_backoff_max_ms = 2000;
    std::uint32_t ready_timeout_sec = 90;
    bool          load_medium = false;
    bool          eject_on_unmount = false;
    std::uint32_t ua_retry_limit = 8;
    double        attr_timeout_sec = 1.0;
    double        entry_timeout_sec = 1.0;
    bool          ignore_unrecorded = false;
    std::uint32_t max_extents_per_file = 65536;
    std::uint32_t max_ad_chain = 1024;

    std::optional<std::uint32_t> force_uid;
    std::optional<std::uint32_t> force_gid;
    std::uint32_t                umask = 0;
    std::optional<std::uint32_t> fmask;
    std::optional<std::uint32_t> dmask;

    [[nodiscard]] static Result<MountOptions> parse(int argc, const char* const* argv);
    static std::string_view     help_text();
    [[nodiscard]] static std::string version_text();

    // F-21。uid= / gid= の名前解決と umask / fmask / dmask の既定値解決は
    // ここで済ませ、以降の層は数値だけを見る。
    [[nodiscard]] AttrPolicy attr_policy() const;

    // 自身の値から、fuse_session_new() へ渡す起動引数（-o の再構成）を組み立てる。
    // -o default_permissions の常時付与 (F-21) は、この責務の一部として実装する。
    // MountOptions::parse() が libfuse の CLI 形式を読み解く（逆方向）のと対称の
    // 責務であり、main.cpp 側には置かない。
    [[nodiscard]] std::vector<std::string> build_fuse_args() const;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `parse` | `public static` | `argc`/`argv`: コマンドライン引数 | 解析結果（`MountOptions`）。`-h`/`--help`・`-V`/`--version`があれば`help_requested`/`version_requested`を立て、デバイスとマウントポイントを求めない（多すぎる位置引数は誤りのまま） | 誤りがあれば`kInvalidOption`（`detail`に理由を入れる）。`cache_size`が 32 MiB 以上の 32 MiB の整数倍でないことも誤りとする。ヘルプか版の要求があっても、ほかのオプションの誤りはエラーにする |
| `help_text` | `public static` | なし | 受け付ける全オプションを網羅した使用法の文字列 | 失敗しない |
| `version_text` | `public static` | なし | `blurayfs <版>`の 1 行。版は CMake の`project()`の`VERSION`（`kVersion`） | 失敗しない |
| `attr_policy` | `public` | なし | 組み立てた`AttrPolicy`。`fallback_uid`/`fallback_gid`には`geteuid()`/`getegid()`を用いる | 失敗しない |
| `build_fuse_args` | `public` | なし | libfuseへ渡す起動引数。`-o default_permissions,ro`は常に付与し、`allow_other`/`debug`は指定に応じて足す。`single_threaded`は足さない（`fuse_session_new()`は`-s`を受け付けず、シングルスレッドのセッションループは`main.cpp`が`single_threaded`を見て選ぶ） | 失敗しない |
| `apply_argument` | `-`（匿名名前空間） | `state`: 解析中の`MountOptions`と位置引数。`args`: 引数の列。`index`: 見ている位置（値を取るオプションでは値の分だけ進める） | なし（`Result<void>`）。`apply_request`が受けなければ`-f`/`-d`（`-f`と`log_level=trace`を含む）/`-s`/`--image`/`-o`（続く引数か、`-o`に続けた文字列を`apply_o_group`へ）を反映し、`-`で始まらなければ位置引数として積む | 値が無い・`--image`が 2 回・未知のオプションなら`kInvalidOption`。`apply_o_group`の失敗はその`Error` |
| `apply_request` | `-`（匿名名前空間） | `opts`: 書き込み先。`current`: 引数 | `-h`/`--help`、`-V`/`--version`なら対応する要求を立てて`true` | 失敗しない |
| `apply_o_group` | `-`（匿名名前空間） | `opts`: 書き込み先。`group`: `-o`の値（`,`区切り） | なし（`Result<void>`）。空でない項目を順に`apply_suboption`へ渡す | 最初に失敗した項目の`Error` |
| `apply_suboption` | `-`（匿名名前空間） | `opts`: 書き込み先。`token`: `key`か`key=value` | なし（`Result<void>`）。`apply_flag`が受けなければ値付きとして`apply_value_option`へ渡す | `apply_flag`が受けない`key`に値が無ければ`kInvalidOption`。`apply_value_option`の失敗はその`Error` |
| `apply_flag` | `-`（匿名名前空間） | `opts`: 書き込み先。`key`: 名前 | 値を取らないオプション（`allow_other`/`ro`/`load_medium`/`eject_on_unmount`/`ignore_unrecorded`）なら反映して`true`。`ro`は常に読み取り専用のため何も変えない | 失敗しない |
| `apply_value_option` | `-`（匿名名前空間） | `opts`: 書き込み先。`key`/`value`: 名前と値 | なし（`Result<void>`）。`try_apply_uint32`・`try_apply_size`・`try_apply_double`・`try_apply_optional_mask`の順に試し、どれも受けなければ`apply_remaining_value_option`へ渡す | 受けた関数の失敗、または`apply_remaining_value_option`の失敗 |
| `try_apply_uint32` | `-`（匿名名前空間） | `opts`/`key`/`value`: 同上。`outcome`: 解析の結果の書き込み先 | `key`が 32 ビット整数のオプションの表（`read_retries`等）にあれば、値を`parse_decimal`で解析して欄へ書き、`true`。無ければ`false` | 解析に失敗すれば欄を変えず、`outcome`にその`Error`を書いて`true` |
| `try_apply_size` | `-`（匿名名前空間） | 同上 | `key`が大きさのオプションの表（`cache_size`）にあれば、値を`parse_byte_size`で解析して欄へ書き、`true`。無ければ`false` | 同上 |
| `try_apply_double` | `-`（匿名名前空間） | 同上 | `key`が小数のオプションの表（`attr_timeout`・`entry_timeout`）にあれば、値を`parse_double`で解析して欄へ書き、`true`。無ければ`false` | 同上 |
| `try_apply_optional_mask` | `-`（匿名名前空間） | 同上 | `key`がマスクのオプションの表（`fmask`・`dmask`）にあれば、値を`parse_octal_mask`で解析して欄へ書き、`true`。無ければ`false` | 同上 |
| `apply_remaining_value_option` | `-`（匿名名前空間） | `opts`/`key`/`value`: 同上 | なし（`Result<void>`）。`log_level`・`umask`・`uid`・`gid`を反映する | 値を解析できない、または未知の`key`なら`kInvalidOption` |
| `finish` | `-`（匿名名前空間） | `state`: 解析を終えた状態 | なし（`Result<void>`）。位置引数を、`--image`があればマウントポイント、無ければデバイスとマウントポイントとして書く。ヘルプか版の要求があれば位置引数を求めない | 位置引数が多すぎる、または要求が無いのに足りなければ`kInvalidOption` |
| `validate_cache_size` | `-`（匿名名前空間） | `bytes`: `cache_size` | なし（`Result<void>`） | 32 MiB 以上の 32 MiB の整数倍でなければ`kInvalidOption` |
| `parse_decimal<T>` | `-`（匿名名前空間） | `text`: 文字列 | 全体を 10 進の整数（`T`）として読んだ値 | 数として読めない、または読み残しがあれば`kInvalidOption` |
| `parse_double` | `-`（匿名名前空間） | `text`: 文字列 | 全体を小数として読んだ値 | 同上 |
| `parse_byte_size` | `-`（匿名名前空間） | `text`: 末尾に`K`/`M`/`G`（大文字小文字を問わない）を付けてよい 10 進数 | バイト数 | 空、または数として読めなければ`kInvalidOption` |
| `parse_octal_mask` | `-`（匿名名前空間） | `text`: 8 進数 | マスクの値 | 8 進数として読めない、または 0777 を超えれば`kInvalidOption` |
| `resolve_uid` | `-`（匿名名前空間） | `text`: 数かユーザー名 | 10 進の数ならその値、それ以外は`getpwnam`で引いた uid | ユーザーが見つからなければ`kInvalidOption` |
| `resolve_gid` | `-`（匿名名前空間） | `text`: 数かグループ名 | 10 進の数ならその値、それ以外は`getgrnam`で引いた gid | グループが見つからなければ`kInvalidOption` |
| `parse_log_level` | `-`（匿名名前空間） | `text`: `error`/`warn`/`info`/`debug`/`trace` | 対応する`LogLevel` | それ以外は`kInvalidOption` |
| `invalid_option` | `-`（匿名名前空間） | `detail`: 理由 | `kInvalidOption`の`Error` | 失敗しない |

**フィールド一覧**（全て`public`）:

| フィールド | 意味 |
|---|---|
| `device_path` | 対象デバイスノードのパス |
| `image_path` | `--image`指定時のイメージファイルのパス |
| `mountpoint` | マウント先ディレクトリ |
| `help_requested` | `-h`/`--help`の指定 |
| `version_requested` | `-V`/`--version`の指定 |
| `foreground` | フォアグラウンド実行か |
| `debug` | libfuseのデバッグ出力を有効にするか |
| `single_threaded` | 単一スレッドで動作させるか |
| `allow_other` | 他ユーザーからのアクセスを許すか |
| `log_level` | ログの出力レベル |
| `cache_size` | `BlockCache`の上限バイト数。ツリー構築中に`MetadataPrefetcher`が持つメタデータの上限にも使う（`TreeBuildConfig::metadata_cache_bytes`） |
| `read_retries` | 読み出し失敗時の再試行上限 |
| `retry_backoff_ms` | 再試行の初期バックオフ |
| `retry_backoff_max_ms` | 再試行のバックオフ上限 |
| `ready_timeout_sec` | レディ待ちの全体のタイムアウト（秒）。`ReadyWaiter::Config::ready_timeout`へ渡す |
| `load_medium` | レディ待ちでトレイが開いていたら閉じるか。`ReadyWaiter::Config::load_medium`へ渡す |
| `eject_on_unmount` | アンマウント時にイジェクトするか。`shutdown()`が読む |
| `ua_retry_limit` | `UnitAttentionBudget`の上限 |
| `attr_timeout_sec` | `fuse_entry_param`/属性応答のキャッシュ有効期間 |
| `entry_timeout_sec` | 同上、エントリキャッシュ |
| `ignore_unrecorded` | 未記録領域の扱いに関する指定 |
| `max_extents_per_file` | 1ファイルあたりのエクステント数上限 |
| `max_ad_chain` | AED連鎖の上限 |
| `force_uid` | 全ファイルのuidを強制する値。`nullopt`なら強制しない |
| `force_gid` | 同上、gid |
| `umask` | 許可マスクの既定値 |
| `fmask` | 通常ファイル向けマスク。未指定なら`umask` |
| `dmask` | ディレクトリ向けマスク。未指定なら`umask` |

**依存関係**: なし(値型)。FUSE レイヤーから下位レイヤーへは**値として渡す**

**設計上の要点**:
- `-o default_permissions` は**利用者の指定にかかわらず常に付与**して libfuse へ渡す (F-21)。
  `access` ハンドラを実装しないため、これを外すとアクセス判定が消える。
  この付与は `MountOptions::build_fuse_args()` の実装として行う
- `-o ro` も**利用者の指定にかかわらず常に付与**する (F-01)。カーネルに
  読み取り専用を伝えることで `/proc/mounts` のオプションに `ro` が現れる。
  書き込み系ハンドラが個別に `EROFS` を返す実装 (F-01 の別要件) とは役割が
  重複しない。前者はカーネルの `mount(2)` の時点で弾く経路、後者はそれを
  経由しない書き込み試行に対する追加の防御であり、両方が要る
- `-o uid=` / `-o gid=` は数値と名前の双方を受け付け、名前は `getpwnam(3)` /
  `getgrnam(3)` で解決する。解決失敗は**マウント前**のエラーとする
- `-o umask` / `-o fmask` / `-o dmask` は 8 進数として解析し、`0777` を超える値を拒否する。
  `fmask` / `dmask` が未指定なら `umask` の値を用いる
- `cache_size` は 32 MiB 以上の 32 MiB の整数倍に限る。下限は、開いたファイルごとの先読みの窓の上限
  （`ReadAhead::kMaxWindow`、4 MiB）に、同時に読むプロセス数（並行 E2E の 8）を掛けた量である。
  これより小さいと、先読みしたブロックが使われる前に捨てられる。32 MiB の整数倍はメタデータのチャンク（1 MiB）と
  ECC ブロックの整数倍でもあり、ユーザーデータのキャッシュとツリー構築中のメタデータのキャッシュのどちらも単位の個数で割り切れる。
  先読みの窓の上限かチャンクの大きさを変えるときは、この値も見直す

## MountLifecycle

**説明**: マウントの起動・停止の順序を保持する。`FileSystemHandle`は`device`と`lock`を保持し続け、マウント時に
使った`DeviceIoLock`を読み出し要求でもそのまま使う（F-20）。マウントが成り立った後のメディア交換は
`DeviceSession`が検出して`MediumWatch`に残す（functional-design-device.md「DeviceSession」）。本クラスはそれを
別のスレッドで待ち、カーネルのキャッシュを捨てさせる。無効になったことを`MountState`の状態としては持たない。
書く側（`DeviceSession`）がデバイスレイヤーにあり、FUSE レイヤーの状態を書けないためである。

**責務**: マウントの起動・停止の順序を単一のステートマシンとして保持し、メディア交換を待ってカーネルのキャッシュを捨てさせる。

```cpp
enum class MountState : std::uint8_t {
    kInitial,   // 何も取得していない
    kAcquired,  // デバイスまたはイメージを開いた直後
    kProbed,    // VolumeLayout 確定・ツリー構築成功
    kStopped,
};

// startup() が返す、マウント1回分の生存を束ねるハンドル（前掲のクラス図を参照）。
struct FileSystemHandle;

// メディア交換を検出したときに、カーネルのキャッシュを捨てさせる先
class KernelCacheNotifier {
public:
    virtual ~KernelCacheNotifier() = default;

    virtual void invalidate_inode(Ino ino) = 0;
};

class MountLifecycle {
public:
    explicit MountLifecycle(SystemCalls& calls) noexcept;

    MountLifecycle(const MountLifecycle&) = delete;
    MountLifecycle& operator=(const MountLifecycle&) = delete;

    [[nodiscard]] Result<FileSystemHandle> startup(const MountOptions& opts, Statistics& statistics,
                                                   Logger& logger, ParseFailureLog& failures);
    void watch_medium(FileSystemHandle& handle, KernelCacheNotifier& notifier);
    void shutdown(FileSystemHandle& handle, const MountOptions& opts, Logger& logger);

    [[nodiscard]] MountState state() const noexcept;      // アトミックに読める

private:
    SystemCalls&             calls_;
    std::atomic<MountState>  state_{MountState::kInitial};
    std::jthread             watcher_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `MountLifecycle()`（コンストラクタ） | `public explicit` | `calls`: システムコールを仲介するシーム | - | - |
| `startup` | `public` | `opts`: マウントオプション。`statistics`/`logger`/`failures`: 組み立てに使う部品 | デバイス/イメージを開き、レディ待ちの後にイジェクトを抑止し（記録済み範囲を読めなければ`failures`へ`RecordedRange`として記録し、WARNING を出して続ける）、対応フォーマットのボリュームから`MetadataTree`を構築した`FileSystemHandle`。`has_unknown_free_space()`が真なら、ドライブから得た空きを`drive_free_blocks`に入れる（得られなければ WARNING を出して 0） | デバイス/イメージを開けない、ドライブが Ready にならない（`ReadyWaiter::wait()`の`Error`）、イジェクトを抑止できない（`prevent_medium_removal()`の`Error`）、メディア情報を得られない、`VolumeProbe::probe()`が失敗する（その`Error`。最後以外の候補は探索かツリーの起点の読み出しに失敗すると飛ばすため、最後の候補の探索に失敗したときだけ）、`classify_format()`が`kSupported`以外（`kUnsupportedFormat`。`detail`は`to_string(FormatSupport)`の理由）、ツリーを構築できない（その原因の`Error`）のいずれかで`Error`。デバイスを開いた後の失敗では`state()`は`kAcquired`のまま (F-04)。抑止の後に失敗しても ALLOW は送らない。デバイスの破棄で fd が閉じられ、カーネルが抑止を外すためである |
| `watch_medium` | `public` | `handle`: `startup()`が返したハンドル。`notifier`: キャッシュを捨てさせる先 | なし（`void`）。`watcher_`を`invalidate_on_change`で起こす | 失敗しない |
| `shutdown` | `public` | `handle`: `startup()`が返したハンドル。`opts`: `eject_on_unmount`を読む。`logger`: 排出の失敗の WARNING の出し先 | なし（`void`）。`watcher_`に停止を求めて終わるのを待ち、`begin_session("release")`で`allow_medium_removal()`を出し、`opts.eject_on_unmount`なら同じセッションで続けて`eject_medium()`を出してから、セッションを閉じて`kStopped`へ遷移する（F-18）。ALLOW の失敗は見ない（デバイスの破棄で fd が閉じられ、カーネルも抑止を外す）。排出は ALLOW の成否によらず試し、失敗は WARNING を出すだけにする。仮想ディスクかどうか・メディア交換を検出したかで手順を分けない（交換を検出した後の排出はドライブへ送られずに`kMediaChanged`になり、WARNING になる）。開いたデバイスの解放は`FileSystemHandle`の破棄が行う | 失敗しない |
| `state` | `public` | なし | 現在の`MountState`（アトミックに読める） | 失敗しない |
| `KernelCacheNotifier::invalidate_inode` | `public pure virtual` | `ino`: キャッシュを捨てさせる inode | なし（`void`）。本番は`main.cpp`の`LibfuseKernelCacheNotifier`が`fuse_lowlevel_notify_inval_inode(session, ino, 0, 0)`を呼ぶ | 失敗しない（libfuse の戻り値は見ない） |
| `open_target` | `-`（匿名名前空間） | `opts`: マウントオプション。`calls`: システムコールのシーム | `--image`があればイメージファイルを読み込んだ`ImageOpticalDevice`、無ければ`device_path`を排他で開いた`ScsiOpticalDevice` | 読み込めない・開けなければその`Error` |
| `identify_ready_media` | `-`（匿名名前空間） | `lock`: デバイスI/Oロック。`waiter`: レディ待ち。`logger`: WARNING記録先 | `begin_session("ready")`で開いた 1 つのセッションで`waiter.wait()`・`prevent_medium_removal()`・`identify_media(session, logger)`を続けて呼んだ結果。返る前にセッションを閉じる | `wait()`か`prevent_medium_removal()`の失敗はその`Error`を返し、後を呼ばない |
| `invalidate_on_change` | `-`（匿名名前空間） | `token`: `watcher_`の停止トークン。`medium`: `lock->medium()`。`source`: ツリー。`notifier`: キャッシュを捨てさせる先 | なし（`void`）。`medium.wait_for_change(token)`が`true`なら、`source.acquire().inodes()`の全 inode を`notifier.invalidate_inode()`へ渡す。デバイス I/O ロックを持たないスレッドで呼ぶ（要求のスレッドから呼ばない理由は functional-design.md「メディア交換の検出」。ロックを保持したまま通知の関数を呼ばないことは development-guidelines.md「並行性」） | 失敗しない |
| `report_unread_recorded_range` | `-`（匿名名前空間） | `error`: 記録済み範囲を読めなかった失敗。`logger`/`failures`: 出力先と記録先 | なし（`void`）。`RecordedRange`・`kContinued`の記録を積み、WARNING の水準が有効なら記録済み範囲無しで続けることを出す | 失敗しない |
| `build_tree` | `-`（匿名名前空間） | `lock`/`range`/`statistics`/`logger`: 部品。`layout`: 受け入れたボリューム。`config`: 部品の設定。`failures`: 記録先 | `TreeBuildPipeline`で組み立てた`DirectoryTreeBuilder`で構築したツリーと、その`PartitionMapper`（`BuiltTree`） | 部品を組み立てられない・ツリーを構築できなければその`Error` |
| `query_drive_free_blocks` | `-`（匿名名前空間） | `lock`: デバイスI/Oロック。`partitions`: 構築したツリーの`PartitionMapper`。`logger`: WARNING の出し先 | `has_unknown_free_space(partitions.entries())`が偽なら、ドライブに問い合わせずに 0。あれば`begin_session("free-blocks")`で開いたセッションで`count_free_blocks()`を呼んだ値。返る前にセッションを閉じる | 失敗しない（`count_free_blocks()`が失敗すれば、WARNING の水準が有効なら失敗の理由を添えた WARNING を出し、0 を返す） |
| `eject_or_warn` | `-`（匿名名前空間） | `session`: `release` のセッション。`logger`: WARNING の出し先 | なし（`void`）。`session.eject_medium()` を出し、失敗して WARNING の水準が有効なら、失敗の理由（`to_string(code)`）を添えた WARNING を出す | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `calls_` | `private` | `ScsiOpticalDevice::open()`等へ渡すシステムコールのシーム |
| `state_` | `private` | 現在の状態。`std::atomic`のため`state()`をロック無しで呼べる |
| `watcher_` | `private` | メディア交換を待つスレッド。`watch_medium()`が起こし、`shutdown()`が止める |

**依存関係**: `SystemCalls` / `MountOptions` / `Statistics` / `Logger` / `ParseFailureLog` /
`ReadyWaiter` / `SteadyWaitClock`（`startup`の中でのみ） / `FileSystemHandle`（`startup`の戻り値） / `MediumWatch` / `KernelCacheNotifier`

**`startup()` の流れ**:
1. `--image` ならファイルを読み込んで `ImageOpticalDevice` を、実デバイスなら
   `ScsiOpticalDevice::open(path, /*exclusive=*/true)` を呼ぶ（失敗はここで
   `Result::Error` として即座に返す。`state()` は `kInitial` のまま）
2. `state_` を `kAcquired` へ進め、`ua_retry_limit` を `DeviceIoLock::Config::unit_attention_retry_limit` へ渡して `DeviceIoLock` を構築する
3. 無名名前空間の関数 `identify_ready_media()` が、1 つの `DeviceSession` で `ReadyWaiter::wait()`
   （[functional-design-device.md](functional-design-device.md)「ReadyWaiter」。`ready_timeout_sec`・`load_medium` を渡す。
   時計は `SteadyWaitClock`）・`prevent_medium_removal()`（イジェクト抑止。F-10）・`identify_media(session, logger)` を
   続けて呼ぶ（失敗はここで `Result::Error` として返す）。抑止はレディ待ちの後に置く。レディ待ちの最中に返る 6/28/00 を、
   メディア交換として扱わずに出し直すためである（functional-design-device.md「DeviceSession」の「メディア交換の検出」）。
   `--image` のときも同じ経路を通る（`ImageOpticalDevice` の TEST UNIT READY と PREVENT ALLOW は GOOD を返す）。
   ここで得た `MediaInfo::total_blocks` と、4 の `probe()` が選んだセッションの終わりの
   うち大きい方が `FileSystemHandle::medium_blocks` へ運ばれる。`main.cpp` はこの値を
   `BlockCache::Config::medium_blocks` の構築に使う。総ブロック数より後ろのセッションを
   選んだとき、そのブロックを `BlockCache` が範囲外として拒まないようにするためである
4. `RecordedRangeMap::refresh()` → `VolumeProbe::probe()` → `classify_format()`。
   `probe()` には `TreeStartAcceptance`（[functional-design-udf-tree.md](functional-design-udf-tree.md)
   「TreeStartAcceptance」）を渡し、最新の候補セッションのツリーの起点を読めなければ前の候補へ移らせる。
   `build_tree()` と同じ `TreeBuildConfig` を使う。
   `probe()` が失敗すればその `Error` を、`classify_format()` が `kSupported` 以外なら
   理由付きの `kUnsupportedFormat` を返す
5. `classify_format() == kSupported` なら無名名前空間の関数 `build_tree()` が
   `TreeBuildPipeline`（[functional-design-udf-tree.md](functional-design-udf-tree.md)
   「TreeBuildPipeline」。`DumpCli::collect_file_tree()` と共有する組み立て）を自分のスタックに置き、
   `MountOptions` 由来の `TreeBuildConfig` で構築して `wire()` を呼び、組み立てた
   `DirectoryTreeBuilder` の `build()` を呼ぶ。成功すれば、マウント時の一括検証
   （`find_files_referencing_unrecorded()` と `report_files_referencing_unrecorded()`。
   [functional-design-fs.md](functional-design-fs.md)「unrecorded_check」）を行い、`lock->medium().start_watching()` で
   メディアが無いセンスを交換として扱い始めて、`kProbed` へ遷移する。ここで始めるのは、マウントの途中でメディアが無いと
   分かったときに、交換ではなく`kNoMedium`などの理由で失敗させるためである。6/28 は抑止の時点から検出する。
   `wire()` が失敗した場合は `TreeBuildFailure::error` を、
   `build()` が失敗した場合はその `Error` を返す。
   一括検証の後、`start_watching()` の前に `query_drive_free_blocks()` を呼び、`has_unknown_free_space()` が真なら、
   空きをドライブから得て `FileSystemHandle::drive_free_blocks` へ運ぶ。`main.cpp` はこの値を `FileSystem` の
   構築に渡す（functional-design-fs.md「FileSystem」の設計上の要点）。問い合わせに失敗してもマウントは止めない。
   空きはファイルの読み出しに関係しないためである
6. 返した `Error` は `main.cpp` が `describe_mount_failure()` で表示する (F-04)
7. `main.cpp` は FUSE のセッションを作った後に `watch_medium()` を呼ぶ。`shutdown()` は待ち受けを止め、
   ALLOW を出し、`eject_on_unmount` なら排出して `kStopped` へ進める。実際のデバイス解放は `FileSystemHandle` の解体（`unique_ptr` の破棄）が行う

**マウントの成否**:

壊れたディスクでも、次の表の条件に当たらない限りマウントを失敗させない (F-04)。
表に無い破損は、記録して WARNING を出し、読める範囲を見せる。

| マウントできない条件 | マウントできない理由 |
|---|---|
| デバイス・イメージを開けない、ドライブの最大転送量を得られない | 読む手段が無い |
| ドライブが Ready にならない（メディアが無い・トレイが開いている・レディ待ちのタイムアウト・`START STOP UNIT` の失敗など。[functional-design-device.md](functional-design-device.md)「ReadyWaiter」） | 読む手段が無い |
| イジェクトを抑止できない（PREVENT ALLOW MEDIUM REMOVAL の失敗） | マウント中にメディアを取り出されうる (F-10) |
| 媒体を識別できない（READ CAPACITY が失敗し、Disc Status が空と分からない） | 読む範囲が決まらない |
| Blu-ray 以外の媒体（`is_unsupported_media()`） | 形式の非対応 (F-04) |
| ブランク・未フォーマット（Disc Status が空） | 形式の非対応 (F-04) |
| どの候補のセッションも使えない。最後以外の候補は探索（VRS の読み出し・NSR02/NSR03・AVDP・VDS（PVD と LVD）・Partition Descriptor）に失敗したか、対応形式でツリーの起点（下の「最後の候補のセッションでも」の行）を読めなかった。最後の候補は探索に失敗する | 使えるボリュームが無い |
| 選んだボリュームが非対応形式（Domain Identifier が OSTA のものでない、Virtual Partition か Sparable Partition がある、Metadata Partition が無い） | 形式の非対応 (F-04)。前のセッションへは移らない |
| 転送単位を ECC ブロック以上にできない | ドライブの非対応。どのセッションでも同じ |
| 最後の候補のセッションでも、ツリーの起点（Metadata Partition・File Set Descriptor・ルートディレクトリの File Entry）のいずれかを読めない。Metadata File も Metadata Mirror File も読めないときは、Metadata Partition を読めない。ルートディレクトリの File Entry の File Type がマッピングの表に無いときは、その File Entry を読めない | 見せられるファイルが無い |
| FUSE のセッションを作れない、マウントポイントにマウントできない | マウントの手段が無い |

次の場合はマウントを止めない。

- 最新以外の候補のセッションへ移った場合。移る前の候補を飛ばした理由を WARNING と `ParseFailureLog`（`kSkipped`）に残す
- ルート以下のエントリが壊れている。そのエントリを記録して飛ばす。ルートの File Identifier Descriptor がすべて壊れていれば
  空のルートを見せる（壊れた記録は残るため、正しく空のボリュームと区別できる）
- 種類の分からない Type 2 Partition Map がある。そこを参照するエントリだけを記録して飛ばす。ツリーの起点が参照していれば上の表の条件に当たる
- LVID・記録済み範囲を読めない、Metadata File を読めず Mirror File を読める
- VDS の descriptor を読めない。Main VDS に PVD・LVD か、Partition Map が指す Partition Descriptor が無ければ Reserve VDS へ切り替え、Reserve VDS にも揃わなければ上の表の条件に当たる
- 2 つ目以降の AVDP は試さない。AVDP が指すのはボリュームに記録された 1 組の Main・Reserve VDS であり、
  どの AVDP からも同じ VDS を読むためである

```mermaid
flowchart TD
    Start([blurayfs 起動]) --> Opt{マウントオプションを<br/>解析できたか}
    Opt -- いいえ --> E0[["エラー"]]
    Opt -- はい --> Open{デバイスを開けたか<br/>--image ならイメージを読めたか}
    Open -- いいえ --> E1[["エラー"]]
    Open -- はい --> MaxTx{ドライブの最大転送量を<br/>取得できたか}
    MaxTx -- いいえ --> E1
    MaxTx -- はい --> Ready{ドライブが Ready になったか<br/>必要ならスピンアップ・トレイを閉じる}
    Ready -- いいえ --> E1
    Ready -- はい --> Prevent{イジェクトを抑止できたか}
    Prevent -- いいえ --> E1
    Prevent -- はい --> Media[媒体を識別する<br/>GET CONFIGURATION・READ DISC INFORMATION の失敗は<br/>WARNING を出して続ける]
    Media --> Cap{READ CAPACITY が成功したか}
    Cap -- はい --> Range
    Cap -- いいえ --> CapBlank{Disc Status が空か}
    CapBlank -- いいえ --> E2[["エラー"]]
    CapBlank -- はい --> Range[記録済み範囲を調べる<br/>失敗は WARNING を出して続ける]
    Range --> Foreign{Blu-ray 以外の媒体か}
    Foreign -- はい --> E9[["エラー: not a Blu-ray disc"]]
    Foreign -- いいえ --> Blank{Disc Status が空か}
    Blank -- はい --> E3[["エラー: blank medium"]]
    Blank -- いいえ --> Pick[候補のセッションを並べる<br/>クローズドセッションを後ろから。無ければ全セッションを後ろから<br/>セッションが分からなければ媒体全体を 1 つの候補とする]
    Pick --> Probe{VRS・NSR・AVDP・VDS・<br/>Partition Descriptor を読めたか}
    Probe -- いいえ --> Last{最後の候補か}
    Probe -- はい --> LastOk{最後の候補か}
    LastOk -- はい --> Fmt
    LastOk -- いいえ --> Supported{対応形式か}
    Supported -- いいえ --> Fmt
    Supported -- はい --> Start2{ツリーの起点を読めるか<br/>転送単位を作れないときは読めたとみなす}
    Start2 -- はい --> Fmt
    Start2 -- いいえ --> Skip[飛ばした理由を WARNING と記録に残す]
    Last -- いいえ --> Skip
    Skip --> Probe
    Last -- はい --> E4[["エラー: 最後の候補の失敗理由"]]
    Fmt{対応形式か<br/>Domain・Virtual・Sparable・<br/>Metadata Partition の有無の順に判定}
    Fmt -- いいえ --> E5[["エラー: 非対応形式"]]
    Fmt -- はい --> TU{転送単位を<br/>ECC ブロック以上にできるか}
    TU -- いいえ --> E6[["エラー"]]
    TU -- はい --> Payload{Metadata Partition Map の<br/>下敷きの Partition Map があるか}
    Payload -- いいえ --> E7[["エラー"]]
    Payload -- はい --> MF{Metadata File を読めるか}
    MF -- はい --> FSD
    MF -- いいえ --> Mirror{Metadata Mirror File を<br/>読めるか}
    Mirror -- いいえ --> E7
    Mirror -- はい --> MirrorWarn[Mirror File へ切り替えたことを WARNING に出す]
    MirrorWarn --> FSD{File Set Descriptor を読めるか}
    FSD -- いいえ --> E7
    FSD -- はい --> Root{ルートディレクトリの<br/>File Entry を読めるか}
    Root -- いいえ --> E7
    Root -- はい --> Walk[ルート以下をたどる<br/>壊れたエントリは記録して WARNING を出し、飛ばして続ける]
    Walk --> Free[Metadata Partition 以外に空きが不明な partition があれば<br/>ドライブのトラックの Free Blocks を足して空きを得る<br/>失敗は WARNING を出して空きを 0 として続ける]
    Free --> Fuse{FUSE のセッションを作り<br/>マウントポイントにマウントできたか}
    Fuse -- いいえ --> E8[["エラー"]]
    Fuse -- はい --> OK([マウント成功])
```

**状態遷移**: 上記が実装済みの実際の遷移である。

### マウントのライフサイクル状態遷移

`open(2)` 失敗時の errno の区別は functional-design-device.md「ScsiOpticalDevice」の「開くときのエラー」を参照。

```mermaid
stateDiagram-v2
    [*] --> Initial
    Initial --> Acquired : O_EXCL open 成功 (F-10)
    Initial --> [*] : open(2) の失敗 → 診断メッセージ付きで失敗 (F-14)

    Acquired --> Probed : レディ待ち (F-17) → イジェクト抑止 (F-10) → Metadata Partition を検出 (F-02) → ツリー構築完了
    Acquired --> [*] : メディア無し / トレイ開放 / レディ待ちのタイムアウト / 抑止の失敗 / 非対応フォーマット / ツリー構築の失敗 (F-04 / F-17)

    Probed --> Stopped : fusermount3 -u / SIGTERM・SIGINT・SIGHUP → shutdown()（待ち受けの停止 → ALLOW → eject_on_unmount なら排出）

    Stopped --> [*] : FileSystemHandle の破棄で close
```

**メディア交換の後**: `Probed` のまま、`MediumWatch::has_changed()` が真になる。内容を返す要求は `EIO` になり
（`FuseAdapter`）、デバイスへのコマンドも送られない（`DeviceSession`）。マウント自体は生存し、
アンマウントは正常に完了する。

## 非メンバ関数: describe_mount_failure (`fuse/mount_diagnostics.hpp`)

**説明**: `MountLifecycle::startup()`が返した`Error`を、利用者向けの1行の診断
メッセージへ変換する。`main.cpp`が起動失敗時の標準エラー出力に使う。

```cpp
[[nodiscard]] std::string describe_mount_failure(const Error& error);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `describe_mount_failure` | `public`（非メンバ関数） | `error`: `startup()`が返した`Error` | 利用者向けの診断メッセージ（1行） | 全域関数であり失敗しない |
| `guidance_for` | `-`（匿名名前空間） | `code`: 失敗の種別 | `functional-design-error-handling.md`「マウント失敗時の分類」の表にある種別なら、その案内の 1 行。それ以外と列挙に無い値は空文字列 | 失敗しない |

**依存関係**: `Error`（`functional-design-error-handling.md`）

**設計上の要点**:
- `guidance_for`の`switch`に`default`を書かない。`ErrorCode`を足したときに、ここへの反映漏れをコンパイラの警告で検知するためである（`to_errno`と同じ書き方）
- `kInvalidOption`は案内を持たない。オプション解析の失敗は`main.cpp`が`describe_mount_failure`を通さずに`detail`と`--help`の全文を出すためである

---

