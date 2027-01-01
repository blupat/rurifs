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
        +write(req, count: size_t) void
        +create(req, entry: fuse_entry_param, info: fuse_file_info) int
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
        -Flusher* flusher_
        -Journal* journal_
        +set_journal(journal: Journal*) void
        -FileEditor* editor_
        -NamespaceEditor* namespaces_
        -XattrEditor* xattr_editor_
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
        +do_write(req, ino: Ino, data: span~const byte~, off) void
        +do_flush(req) void
        +do_release(req, ino: Ino, info) void
        +do_create(req, parent: Ino, name, mode, info: fuse_file_info&, caller: Caller) void
        +do_mknod(req, parent: Ino, name, mode, caller: Caller) void
        +do_mkdir(req, parent: Ino, name, mode, caller: Caller) void
        +do_symlink(req, target, parent: Ino, name, caller: Caller) void
        +do_link(req, ino: Ino, parent: Ino, name) void
        +do_unlink(req, parent: Ino, name) void
        +do_rmdir(req, parent: Ino, name) void
        +do_rename(req, parent: Ino, name, new_parent: Ino, new_name, flags) void
        +do_fsync(req, ino: Ino) void
        +do_setattr(req, ino: Ino, attr: stat, to_set: int) void
        +do_fallocate(req, ino: Ino, mode: int, offset, length) void
        +do_setxattr(req, ino: Ino, name, value: span~const byte~, flags: int) void
        +do_removexattr(req, ino: Ino, name) void
        +do_init(conn: fuse_conn_info&) void
        +reply_readonly(req) void
        -find_or_reply(req, snap: Snapshot, ino: Ino) Node*
        -reply_if_medium_changed(req) bool
        -reply_if_change_refused(req) bool
        -prepare_for_change() void
        -build_context(caller: Caller) RequestContext
        -log_read_failure(ino: Ino, offset: uint64, error: Error) void
        -is_openable(req, ino: Ino) bool
        -reply_if_not_writable(req) bool
        -reply_error(req, error: Error) void
        -reply_entry(req, result: Result~InodeAttr~, parent: Ino) void
        -reply_done(req, result: Result~void~, parent: Ino, new_parent: Ino) void
        -reply_xattr_edit(req, ino: Ino, result: Result~void~) void
        -to_entry_param(attr: InodeAttr) fuse_entry_param
        -to_stat(attr: InodeAttr)$ stat
    }

    class Caller {
        +uint32 uid
        +uint32 gid
        +bool has_cap_sys_admin
        +uint32 umask
    }

    note for FuseAdapter "to_errno(code) は\nErrnoMapというクラスのメンバではなく\nfuse/errno_map.hppの非メンバ関数"

    class MountOptions {
        +path device_path
        +path mountpoint
        +bool help_requested
        +bool version_requested
        +bool foreground
        +bool debug
        +bool single_threaded
        +bool allow_other
        +AccessMode access
        +LogLevel log_level
        +size_t cache_size
        +uint32 ready_timeout_sec
        +bool load_medium
        +bool eject_on_unmount
        +double attr_timeout_sec
        +double entry_timeout_sec
        +bool verify_data
        +size_t dirty_limit
        +uint32 flush_interval_sec
        +string journal_dir
        +size_t journal_limit
        +bool recovers_partially
        +optional~uint32~ force_uid
        +optional~uint32~ force_gid
        +uint32 umask
        +optional~uint32~ fmask
        +optional~uint32~ dmask
        +parse(argc: int, argv: char**)$ Result~MountOptions~
        +help_text()$ string_view
        +version_text()$ string
        +attr_policy() AttrPolicy
        +build_fuse_args(is_writable: bool, source: string_view) vector~string~
    }

    class MountLifecycle {
        -DeviceOpener& opener_
        -atomic~MountState~ state_
        -jthread watcher_
        +startup(opts: MountOptions, stats: Statistics, log: Logger, failures: ParseFailureLog) Result~FileSystemHandle~
        +watch_medium(handle: FileSystemHandle&, notifier: KernelCacheNotifier&) void
        +shutdown(handle: FileSystemHandle&, opts: MountOptions, logger: Logger&, flusher: Flusher*) bool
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
        +bool is_writable
        +unique_ptr~MetadataCommitter~ metadata_committer
        +unique_ptr~TreeWriter~ tree_writer
        +unique_ptr~FileCalls~ file_calls
        +unique_ptr~JournalStore~ journal_store
        +unique_ptr~Journal~ journal
        +vector~Sequenced~ChangeRecord~~ replay
        +optional~JournalKey~ journal_key
        +bool continues_journal
        +uint64 next_sequence
        +vector~DirectoryName~ second_names
    }

    class UnmountEndpoint {
        -SocketCalls& calls_
        -optional~ScopedFd~ listener_
        -vector~ScopedFd~ waiters_
        -optional~UnmountOutcome~ outcome_
        +open(source: string_view) Result~void~
        +stop_accepting() void
        +set_outcome(outcome: UnmountOutcome) void
    }

    class SocketCalls {
        <<interface>>
    }

    UnmountEndpoint --> SocketCalls
    UnmountEndpoint *-- ScopedFd
    LibfuseReplySink ..|> ReplySink
    FuseAdapter --> ReplySink
    FuseAdapter ..> Caller
    FuseAdapter --> MountOptions
    MountLifecycle --> DeviceOpener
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
読み取らずそのまま`sink_`へ渡す（`do_write`は、`req`を受け口に入れて`Flusher`へ渡す）。分岐は`FileSystem`/`XattrView`/`to_errno()`側
（M3-aで構造カバレッジ済み）に委ねる。`ReplySink`は`fuse_reply_*`を抽象化し、
本番は`LibfuseReplySink`（`main.cpp`）が実際のlibfuse関数を呼び、テストは
呼び出しを記録するだけの実装を注入して`fuse_req_t`を一切実体化せずに検証する。

**責務**:
- FUSE 要求の引数を取り出し、`FileSystem` / `XattrView` の呼び出しへ変換して
  `ReplySink` へ応答を渡す（`req` は不透明なまま転送するだけで中身を読まない）
- 読み書きできるマウントでは、既存のファイルへの `write` を dirty 層に載せる（F-25・F-26）。ライトバックスロットリングと書き出しの契機は `Flusher` に任せる
- 読み書きできるマウントでは、`setattr` と `fallocate` を `FileEditor` に渡し、編集したことを `Flusher::on_edited()` で知らせる（F-31）
- 読み書きできるマウントでは、`setxattr`・`removexattr` を `XattrEditor` に渡し、編集したことを `Flusher::on_edited()` で知らせる（F-28・F-29）
- 読み書きできるマウントでは、`create`・`mknod`（通常のファイル）・`mkdir`・`symlink`・`link`・`unlink`・`rmdir`・`rename` を `NamespaceEditor` に渡し、親ディレクトリを `Flusher::on_edited()` で知らせる（F-32）。開いているファイルの数を `open`・`create` と `release` で `NamespaceEditor` に知らせる
- **`mknod` でのデバイスファイル・FIFO・ソケットの作成と、読み取り専用のマウントの `write`・`setattr`・`fallocate`・`setxattr`・`removexattr` と名前空間の操作** に対して `reply_readonly()` を返し、`EROFS` とする (F-01)

**`fuse_req_t` の実体化制約**: `fuse_req_userdata()` / `fuse_req_ctx()` は
実体の無い `fuse_req_t`（ユニットテストが合成したポインタ）を渡すと
セグメンテーション違反になる（実測で確認済み）。そのため、これらを呼ぶコード
（`fuse_lowlevel_ops` に登録して要求を `FuseAdapter` のメソッドへ渡す `on_xxx`、`operations()`、実際に
`fuse_reply_*` を呼ぶ `LibfuseReplySink`、`main()` のセッション駆動ロジック）は
すべて `src/fuse/main.cpp` に置き、構造カバレッジの計測対象
（`rurifs_fuse` ライブラリ）から外す。`FuseAdapter::do_xxx()` は `on_xxx` から
呼ばれる、ユニットテストで検証可能な本体である。

**インターフェース**:
```cpp
// 呼び出し元の資格情報。fuse_req_ctx() から main.cpp 側が組み立てる。
struct Caller {
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    bool has_cap_sys_admin = false;
    std::uint32_t umask = 0;  // 要求元の umask（作るものの許可に当てる）
};

// fuse_conn_info::capable のうち、rurifs が要求する capability だけを返す。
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
    // flusher・editor・namespaces・xattrs は読み書きできるマウントのときだけ渡す（読み取り専用なら nullptr）
    FuseAdapter(FileSystem& filesystem, const MountOptions& opts, Logger& log,
                Statistics& statistics, ReplySink& sink, Flusher* flusher,
                FileEditor* editor, NamespaceEditor* namespaces, XattrEditor* xattrs) noexcept;

    FuseAdapter(const FuseAdapter&) = delete;
    FuseAdapter& operator=(const FuseAdapter&) = delete;

    void set_journal(Journal* journal) noexcept;   // F-30。セッションを作る前に入れる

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
    void do_write(fuse_req_t req, Ino ino, std::span<const std::byte> data, off_t off);
    void do_flush(fuse_req_t req) const;
    void do_release(fuse_req_t req, Ino ino, const fuse_file_info& info);
    void do_create(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                   fuse_file_info& info, const Caller& caller);
    void do_mknod(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                  const Caller& caller);
    void do_mkdir(fuse_req_t req, Ino parent, std::string_view name, mode_t mode,
                  const Caller& caller);
    void do_symlink(fuse_req_t req, std::string_view target, Ino parent, std::string_view name,
                    const Caller& caller);
    void do_link(fuse_req_t req, Ino ino, Ino parent, std::string_view name);
    void do_unlink(fuse_req_t req, Ino parent, std::string_view name);
    void do_rmdir(fuse_req_t req, Ino parent, std::string_view name);
    void do_rename(fuse_req_t req, Ino parent, std::string_view name, Ino new_parent,
                   std::string_view new_name, unsigned int flags);
    void do_fsync(fuse_req_t req, Ino ino) const;
    void do_setattr(fuse_req_t req, Ino ino, const struct stat& attr, int to_set);
    void do_fallocate(fuse_req_t req, Ino ino, int mode, off_t offset, off_t length);
    void do_setxattr(fuse_req_t req, Ino ino, std::string_view name,
                     std::span<const std::byte> value, int flags);
    void do_removexattr(fuse_req_t req, Ino ino, std::string_view name);
    void do_init(fuse_conn_info& conn);

    void reply_readonly(fuse_req_t req) const;

private:
    [[nodiscard]] const Node* find_or_reply(fuse_req_t req, const Snapshot& snap, Ino ino);
    [[nodiscard]] bool reply_if_medium_changed(fuse_req_t req);
    [[nodiscard]] bool reply_if_change_refused(fuse_req_t req);
    [[nodiscard]] fuse_entry_param to_entry_param(const InodeAttr& attr) const noexcept;
    [[nodiscard]] static struct stat to_stat(const InodeAttr& attr) noexcept;
    // do_getxattr/do_listxattr が Caller から RequestContext を組み立てる
    [[nodiscard]] RequestContext build_context(const Caller& caller) const noexcept;
    void log_read_failure(Ino ino, std::uint64_t offset, const Error& error);
    [[nodiscard]] bool is_openable(fuse_req_t req, Ino ino);
    [[nodiscard]] bool reply_if_not_writable(fuse_req_t req);
    void prepare_for_change() const;
  void reply_error(fuse_req_t req, const Error& error);
  void reply_entry(fuse_req_t req, const Result<InodeAttr>& result, Ino parent);
    void reply_done(fuse_req_t req, const Result<void>& result, Ino parent, Ino new_parent);
    void reply_xattr_edit(fuse_req_t req, Ino ino, const Result<void>& result);

    FileSystem&        fs_;
    const MountOptions& opts_;
    Logger&            log_;
    Statistics&        statistics_;
    ReplySink&         sink_;
    AttrPolicy         attr_policy_;
    Flusher*           flusher_;   // 読み取り専用のマウントでは nullptr
    Journal*           journal_ = nullptr;   // ジャーナルを使わないマウントでは nullptr
    FileEditor*        editor_;    // 読み取り専用のマウントでは nullptr
    NamespaceEditor*   namespaces_; // 読み取り専用のマウントでは nullptr
    XattrEditor*       xattr_editor_; // 読み取り専用のマウントでは nullptr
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
| `FuseAdapter()`（コンストラクタ） | `public` | `fs`/`opts`/`log`/`statistics`/`sink`: 下位レイヤーと応答先。`flusher`: 書き出し。`editor`: 属性と領域の編集。`namespaces`: 名前空間の操作。`xattrs`: xattr の編集（4 つとも読み取り専用のマウントでは`nullptr`。`editor`・`namespaces`・`xattrs`は`flusher`と一緒に渡す） | - | - |
| `do_create` | `public` | `req`: 要求。`parent`/`name`: 作る名前。`mode`: 許可（`FUSE_CAP_DONT_MASK`ではカーネルが umask を当てない）。`info`: ファイルハンドルの書き込み先。`caller`: 要求元の uid・gid・umask（`NewOwner`に入れる） | なし（`void`）。`reply_if_not_writable()`の後に`NamespaceEditor::create()`し、`on_edited(parent)`し、`do_open`と同じく`ReadAhead`を`info.fh`に入れて`sink_.create()`で応答する。`sink_.create()`が非 0 なら`ReadAhead`を解放し、`release()`で開いている数を戻す | `create()`の`Error`を`reply_error()`で応答する |
| `do_setxattr` | `public` | `req`: 要求。`ino`: 対象。`name`/`value`: 名前と値。`flags`: `setxattr(2)`のフラグ | なし（`void`）。`xattr_editor_`が無ければ`reply_readonly()`で`EROFS`。メディアが交換されているか、変更する操作を断っていれば`EIO`（`reply_if_change_refused()`）。`XATTR_CREATE`は`kCreate`、`XATTR_REPLACE`は`kReplace`、どちらも無ければ`kAny`で`XattrEditor::set()`し、成功なら`on_edited(ino)`して 0 で応答する。記録は待たない | `set()`の`Error`を errno で応答する |
| `do_removexattr` | `public` | `req`: 要求。`ino`: 対象。`name`: 名前 | なし（`void`）。`do_setxattr`と同じく`XattrEditor::remove()`する | `remove()`の`Error`を errno で応答する |
| `do_mknod` | `public` | `req`: 要求。`parent`/`name`: 作る名前。`mode`: 種類と許可。`caller`: `do_create`と同じ | なし（`void`）。`mode`の種類が通常のファイルでなければ`reply_readonly()`で`EROFS`。通常のファイルなら、`reply_if_not_writable()`の後に`NamespaceEditor::make_file()`し、`reply_entry()`で応答する | `NamespaceEditor`の`Error`を`reply_error()`で応答する |
| `do_mkdir` / `do_symlink` / `do_link` | `public` | `req`: 要求。`parent`/`name`: 作る名前。`mode`/`target`/`ino`: 許可・リンク先・対象。`caller`: 同上 | なし（`void`）。`reply_if_not_writable()`の後に`make_directory()`・`make_symlink()`・`link()`し、`reply_entry()`で応答する | 同上 |
| `do_unlink` / `do_rmdir` | `public` | `req`: 要求。`parent`/`name`: 消す名前 | なし（`void`）。`reply_if_not_writable()`の後に`unlink()`・`remove_directory()`し、`reply_done()`で応答する | 同上 |
| `do_rename` | `public` | `req`: 要求。`parent`/`name`: 移動元。`new_parent`/`new_name`: 移動先。`flags`: libfuse の`rename`のフラグ | なし（`void`）。`reply_if_not_writable()`の後に、`flags`が 0 なら`kReplace`、`RENAME_NOREPLACE`だけなら`kNoReplace`で`NamespaceEditor::rename()`し、`reply_done()`で応答する | ほかのフラグ（`RENAME_EXCHANGE`・`RENAME_WHITEOUT`を含む）は`EINVAL`。`rename()`の`Error`を errno で応答する |
| `is_openable` | `private` | `req`: 要求。`ino`: 開くファイル | 開けるか。読み取り専用のマウントでは`find_or_reply()`でノードを確かめ、読み書きできるマウントでは`NamespaceEditor::open()`で開いている数を増やす（ノードを確かめる）。開けなければ errno で応答して`false` | - |
| `reply_if_not_writable` | `private` | `req`: 要求 | `namespaces_`が無ければ`reply_readonly()`で`EROFS`、メディアが交換されているか、変更する操作を断っていれば`reply_if_change_refused()`で応答して`true`。どちらでもなければ`prepare_for_change()`して`false` | - |
| `prepare_for_change` | `private` | なし | なし（`void`）。`journal_`があれば`Journal::prepare_for_change()`を呼ぶ。`do_write`・`do_setattr`・`do_fallocate`・`do_setxattr`・`do_removexattr`と名前空間の操作が、変更を処理する前に呼ぶ | 失敗しない |
| `set_journal` | `public` | `journal`: ジャーナル | なし。`main()`がセッションを作る前に入れる | 失敗しない |
| `reply_error` | `private` | `req`: 要求。`error`: 変更する操作の失敗 | なし（`void`）。`kNoSpace`なら`Flusher::on_refused()`で書き出しのスレッドに知らせてから、errno で応答する。変更するハンドラだけが呼ぶ | - |
| `reply_entry` | `private` | `req`: 要求。`result`: 作ったか対象の属性。`parent`: 名前を足した親 | なし（`void`）。成功なら`on_edited(parent)`して`sink_.entry()`で応答し、失敗なら`reply_error()`で応答する | - |
| `reply_xattr_edit` | `private` | `req`: 要求。`ino`: 対象。`result`: `XattrEditor`の結果 | なし（`void`）。成功なら`on_edited(ino)`して 0 で応答し、失敗なら`reply_error()`で応答する | - |
| `reply_done` | `private` | `req`: 要求。`result`: 操作の結果。`parent`/`new_parent`: 変えた親（同じでもよい） | なし（`void`）。成功なら両方の親に`on_edited()`して 0 で応答し、失敗なら`reply_error()`で応答する | - |
| `do_release` | `public` | `req`: 要求。`ino`: 閉じるファイル。`info`: ファイルハンドル | なし（`void`）。`ReadAhead`を解放し、`namespaces_`があれば`release(ino)`し、木から除いたら`on_edited(ino)`して、0 で応答する | 失敗しない |
| `do_xxx`（`do_init`・`do_write`・`do_flush`・`do_fsync`・`do_setattr`・`do_fallocate`・`do_setxattr`・`do_removexattr`・`do_release`・`do_lseek`と名前空間の操作を除く 13 メソッド） | `public` | 上記の共通の説明を参照 | 上記の共通の説明を参照 | 上記の共通の説明を参照 |
| `do_lseek` | `public` | `req`: 要求。`ino`: 対象。`off`: 探し始める位置。`whence`: `SEEK_DATA`か`SEEK_HOLE`。`info`: 使わない | なし（`void`）。メディアが交換されていれば`EIO`。`off`を符号なしの数に変えて`fs_.lseek()`に渡し、見つけた位置を`sink_.lseek()`で応答する | `off`が負なら、`fs_.lseek()`を呼ばずに`kNoDataAtOffset`の errno（`ENXIO`）で応答する。`fs_.lseek()`の失敗を`to_errno()`で写して`sink_.err()` |
| `do_write` | `public` | `req`: 要求。`ino`: 書く対象。`data`: 書く内容。`off`: 書く位置 | なし（`void`）。`flusher_`が無ければ`reply_readonly()`で`EROFS`。メディアが交換されているか、変更する操作を断っていれば`EIO`（`reply_if_change_refused()`）。`fs_.write_file()`で dirty 層に載せ、`flusher_->on_written()`で知らせてから、書いたバイト数を返す`WriteReply`を`flusher_->reply_when_admitted()`に渡して抜ける。応答はその場か、ライトバックスロットリングの間は書き出しのスレッドが後で返す（書き出せなければ断る）（functional-design-fs.md「Flusher」の「応答待ちの列」）。待たない | `write_file()`の失敗を`reply_error()`で応答する。`off`が負なら`EINVAL` |
| `do_flush` | `public` | `req`: 要求（`close(2)`ごとに来る） | なし（`void`）。`flusher_`がエラー状態（`has_failed()`）なら`EIO`、そうでなければ 0 を`sink_.err()`で応答する。ディスク I/O を発行せず、書き出しを待たない (F-25) | 失敗しない |
| `do_fsync` | `public` | `req`: 要求。`ino`: 対象（`fsyncdir`ではディレクトリ。使わない） | なし（`void`）。`flusher_`がエラー状態なら`EIO`、そうでなければ、`journal_`があれば`Journal::sync()`で変更のログを同期してから、ディスク I/O を発行せずに 0 を応答する (F-25 / F-30)。読み取り専用のマウントでは 0。待たない | 失敗しない |
| `do_setattr` | `public` | `req`: 要求。`ino`: 対象。`attr`/`to_set`: libfuse の`setattr`の引数 | なし（`void`）。`editor_`が無ければ`reply_readonly()`で`EROFS`。メディアが交換されているか、変更する操作を断っていれば`EIO`（`reply_if_change_refused()`）。`attr_change_of()`（今の時刻を渡す）で変える項目にし、`editor_->set_attributes()`で編集して、`flusher_->on_edited()`で知らせてから、変えた後の属性を返す`AttrReply`で応答する。サイズを変えるなら`AttrReply`を`flusher_->reply_to_edit()`に渡して抜け、応答はその場か、書き出しのスレッドが後で返す（functional-design-fs.md「Flusher」の「応答待ちの列」）。ほかはその場で応答する。記録は待たない | サイズが負なら`EINVAL`。`set_attributes()`の失敗を`reply_error()`で応答する |
| `do_fallocate` | `public` | `req`: 要求。`ino`: 対象。`mode`/`offset`/`length`: libfuse の`fallocate`の引数 | なし（`void`）。`editor_`が無ければ`EROFS`。メディアが交換されているか、変更する操作を断っていれば`EIO`（`reply_if_change_refused()`）。`fallocate_mode_of()`で写したモードで`editor_->allocate()`し、`flusher_->on_edited()`で知らせてから、0 を返す`ErrnoReply`を`flusher_->reply_to_edit()`に渡して抜ける | `offset`が負か`length`が 0 以下なら`EINVAL`。`allocate()`の失敗を`reply_error()`で応答する（対応しないモードは`EOPNOTSUPP`） |
| `do_init` | `public` | `conn`: 接続の設定 | なし（`void`）。`configure_connection()`を呼んでから、要求する capability をカーネルが対応しているかの INFO の行を出す。INFO が無効なら行を組み立てない | 失敗しない |
| `reply_readonly` | `public` | `req`: 書き込み系ハンドラが受けた要求 | なし（`void`）。`sink_.err(req, EROFS)`を呼ぶ | - |
| `find_or_reply` | `private` | `req`: 要求。`snap`: バージョン。`ino`: 探す対象 | 見つかった`Node*`。見つからなければ`sink_.err()`を呼んで`nullptr` | - |
| `reply_if_medium_changed` | `private` | `req`: 要求 | `fs_.medium_changed()`が真なら`kMediaChanged`の errno（`EIO`）で応答して`true`。偽なら何もせず`false`。内容を返すハンドラ（`do_lookup`・`do_getattr`・`do_readlink`・`do_open`・`do_read`・`do_opendir`・`do_readdir`・`do_readdirplus`・`do_getxattr`・`do_listxattr`・`do_lseek`）が先頭で呼ぶ（`do_open`は書き込みのフラグを`EROFS`にした後）。変更する操作のハンドラは`reply_if_change_refused()`を通して呼ぶ。メディアが交換された後に、RAM 上のツリーとキャッシュから前のディスクの内容を返さないためである (F-10)。`do_statfs`と、資源を手放すだけのハンドラは呼ばない | 失敗しない |
| `reply_if_change_refused` | `private` | `req`: 変更する操作の要求（読み書きできるマウント） | `reply_if_medium_changed()`が真か、`Flusher::refuses_changes()`が真なら、`EIO`で応答して`true`。どちらでもなければ`false`。`do_write`・`do_setattr`・`do_fallocate`・`do_setxattr`・`do_removexattr`と名前空間の操作のハンドラ（`reply_if_not_writable()`）が、`EROFS`の判定の後、`prepare_for_change()`の前に呼ぶ。書き出せない変更を、メモリに載せないためである | 失敗しない |
| `to_entry_param` | `private` | `attr`: 変換元の属性 | `fuse_entry_param`（`entry`応答の材料） | 失敗しない |
| `to_stat` | `private static` | `attr`: 変換元の属性 | `struct stat`（`attr`応答の材料） | 失敗しない |
| `log_read_failure` | `private` | `ino`/`offset`: 読もうとしたファイルと位置。`error`: `read_file()`の失敗 | なし（`void`）。`do_read`が`EIO`を応答するときに呼ばれ、ファイル・位置・エラーの種類・LBA（`error`が持つときだけ）・詳細を ERROR で出す。`EIO`だけでは読めなかった場所をアプリケーションから知る手段が無いためである | 失敗しない |
| `build_context` | `private` | `caller`: 資格情報 | `attr_policy_`/`statistics_`/`log_`への参照を束ねた`RequestContext` | 失敗しない |
| `parse_cap_sys_admin`（非メンバ関数） | `public` | `status`: `/proc/<pid>/status`相当の内容 | `CAP_SYS_ADMIN`（bit 21）の有無 | `CapEff:`行が無い・解析できない場合は`false`（安全側） |
| `has_cap_sys_admin`（非メンバ関数） | `public` | `pid`: 対象プロセスID | `/proc/<pid>/status`を読んで判定した結果 | この関数自体はテストしない（実プロセスの`/proc`に依存するため） |
| `negotiate_want`（非メンバ関数） | `public` | `capable`: `fuse_conn_info::capable`（カーネルが対応する機能） | rurifsが要求するcapability（`kRequestedCapabilities`の全ビット）のうちカーネルが対応するものだけ（AND） | 失敗しない |
| `configure_connection`（非メンバ関数） | `public` | `conn`: 設定対象の`fuse_conn_info` | なし（`void`）。`conn->want`へ`negotiate_want()`の結果をORで足し、`FUSE_CAP_ATOMIC_O_TRUNC`（libfuse の既定値）を下ろし（`O_TRUNC`の切り詰めを`setattr`で受けるため）、`FUSE_CAP_SPLICE_READ`（libfuse の既定値）も下ろし（要求の前後関係を TSan が見られるようにするため）、`conn->max_write`を64 KiBに設定する。`conn->max_read`は上書きしない | 失敗しない |
| `fallocate_mode_of`（非メンバ関数） | `public` | `mode`: `fallocate(2)`のモードのビット | `FallocateMode`。0 は`kReserve`、`KEEP_SIZE`は`kReserveKeepSize`、`PUNCH_HOLE`と`KEEP_SIZE`は`kPunchHole`、`ZERO_RANGE`は`kZeroRange`、`ZERO_RANGE`と`KEEP_SIZE`は`kZeroRangeKeepSize`。ほかの組み合わせ（`COLLAPSE_RANGE`、`INSERT_RANGE`、`UNSHARE_RANGE`、`KEEP_SIZE`の無い`PUNCH_HOLE`を含む）は`kUnsupported` | 失敗しない |
| `attr_change_of`（非メンバ関数） | `public` | `attr`/`to_set`: libfuse の`setattr`の引数。`now`: 今の時刻 | `AttrChange`。`to_set`のビットが立つ項目（サイズ・モード・uid・gid・アクセス日時・更新日時）だけを入れる。`ATIME_NOW`・`MTIME_NOW`なら`now`、そうでなければ`attr`の日時をマイクロ秒に切り捨てる | 失敗しない |
| `file_time_of` | `-`（匿名名前空間） | `value`: `timespec` | マイクロ秒に切り捨てた`FileTime` | 失敗しない |
| `describe_capabilities` | `-`（匿名名前空間） | `capable`: `fuse_conn_info::capable`（カーネルが対応する機能） | `kRequestedCapabilities`の名前を、`capable`にビットがあるもの（カーネルが対応している）と無いもの（対応していない）に分けて並べた 1 行 | 失敗しない |
| `to_handle` | `-`（匿名名前空間） | `snapshot`: `do_opendir`が確保した`Snapshot` | `fuse_file_info::fh`（64 ビット）へ収める値。`std::bit_cast`で写す（`reinterpret_cast`を使わない理由は開発ガイドライン「オンディスク構造の解析」と同じ） | 失敗しない |
| `snapshot_of` | `-`（匿名名前空間） | `info`: `to_handle`の値を`fh`に持つ`fuse_file_info` | その`Snapshot` | 失敗しない |
| `to_timespec` | `-`（匿名名前空間） | `point`: 日時 | `struct timespec`。1970 年より前は`tv_nsec`が 0 以上になるよう秒を 1 つ繰り下げる | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `fs_` | `private` | 呼び出し先の`FileSystem` |
| `flusher_` | `private` | 書き出し。読み書きできるマウントのときだけ持つ |
| `journal_` | `private` | ジャーナル。ジャーナルを使うマウントのときだけ持つ |
| `editor_` | `private` | 属性・サイズ・領域の編集。読み書きできるマウントのときだけ持つ |
| `namespaces_` | `private` | 名前空間の操作。読み書きできるマウントのときだけ持つ |
| `xattr_editor_` | `private` | xattr の編集。読み書きできるマウントのときだけ持つ |
| `opts_` | `private` | マウントオプション。`attr_timeout_sec`・`entry_timeout_sec`を、属性と名前の応答に付ける |
| `log_` | `private` | ログ出力先 |
| `statistics_` | `private` | KPI実測用カウンタ |
| `sink_` | `private` | 応答先。本番は`LibfuseReplySink`、テストは記録だけの実装 |
| `attr_policy_` | `private` | `opts_.attr_policy()`から構築した属性ポリシー |
| `kRequestedCapabilities` | `-`（匿名名前空間の定数） | rurifs が要求する capability のビットと libfuse のマクロ名の組（`RequestedCapability`）の表。`negotiate_want()`と`describe_capabilities()`はこの表だけを見る |

**`ReplySink::open()`・`create()` が `int` を返す理由**:

`ReplySink` の宣言は `fuse_adapter.hpp`、すなわち `FuseAdapter` 自身が管理する
ヘッダにある。`main.cpp` の `LibfuseReplySink` はこの抽象クラスを継承して実装
するだけであり、オーバーライドのシグネチャは基底クラスの宣言に強制されるため、
**どのメソッドを `void` にしどれを `int` にするかを `LibfuseReplySink` 側で選ぶ
余地は無い**。この判断は、資源の所有権を知っている `FuseAdapter` 側だけが下せる。

実体の `fuse_reply_*` は、`fuse_reply_none` を除いていずれも `int` を返し、
応答の送信に失敗しうる（`fuse_lowlevel.h` の宣言コメント "Possible requests: ..."
の直後に "zero for success, -errno for failure to send reply" と明記されている。
`fuse_reply_none` だけが `void` である理由は下表を参照）。だが失敗しても
`FuseAdapter` 側に解放すべき資源が残るハンドラは `open`/`opendir`/`create` だけである。
`open`/`opendir` は同じ `fuse_reply_open()` を共有するため `ReplySink::open()` も1つに
まとまっている（下表参照）。`create` は `fuse_reply_create()` の成否で、確保した `ReadAhead` と開いている数を戻す。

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

この2つの図の違いが、「`open()`・`create()` だけ戻り値を見る意味がある」ことの根拠である。
`readlink` 側は、`fuse_reply_readlink()` が失敗してもカーネル側で何が起きるかは同じ
（答えが届かず、①の `readlink(2)` がいずれエラーで完了する）が、**rurifs 側には
その結果を知って何かする必要のある資源が無い**。`open` 側だけ、`fuse_reply_open()`
の成否を知れば、その場で `Snapshot` を解放できる。

`ReplySink` の12メソッドが対応する実際の libfuse 関数とハンドラの対応:

| メソッド | 対応する libfuse 関数 | 使うハンドラ（libfuse 上の定義） | rurifs での実際の呼び出し元 |
|---|---|---|---|
| `err` | `fuse_reply_err` | 任意のハンドラの失敗応答、および「成功だが返すデータが無い」応答 | 全ハンドラの異常系。`do_flush`/`do_release`/`do_fsync`/`do_unlink`/`do_rmdir`/`do_rename`/`do_setxattr`/`do_removexattr`/`reply_readonly` は成功時もこれで応答する。`do_write`の成功は`write`で応答する（`errnum=0` が成功を表す） |
| `entry` | `fuse_reply_entry` | `lookup`/`mknod`/`mkdir`/`symlink`/`link`（名前→inode の対応を返す） | `do_lookup`・`do_mknod`・`do_mkdir`・`do_symlink`・`do_link`（`reply_entry()`） |
| `attr` | `fuse_reply_attr` | `getattr`/`setattr`（既知の inode の属性値を返す） | `do_getattr`・`do_setattr` |
| `readlink` | `fuse_reply_readlink` | `readlink` | `do_readlink` |
| `open` | `fuse_reply_open` | `open`・`opendir`（ファイル/ディレクトリハンドルの確立を認める） | `do_open`・`do_opendir`。この2つが同じメソッドを共有する理由は libfuse 側が同じ関数を使うため |
| `buf` | `fuse_reply_buf` | `read`/`readdir`/`getxattr`/`listxattr`（生バイト列を返す） | `do_read`/`do_readdir`/`do_readdirplus`/`do_getxattr`/`do_listxattr` |
| `statfs` | `fuse_reply_statfs` | `statfs` | `do_statfs` |
| `xattr_size` | `fuse_reply_xattr` | `getxattr`/`listxattr`（バッファ長 0 の問い合わせに、必要バイト数だけ返す） | `do_getxattr`/`do_listxattr` の size=0 分岐 |
| `lseek` | `fuse_reply_lseek` | `lseek`（`SEEK_DATA`/`SEEK_HOLE` の解決結果を返す） | `do_lseek` |
| `write` | `fuse_reply_write` | `write`/`write_buf`（書いたバイト数を返す） | `do_write` |
| `create` | `fuse_reply_create` | `create`（作ったファイルの属性とファイルハンドルを返す）。戻り値は`fuse_reply_create`の戻り値で、非 0 ならカーネルはハンドルを受け取っておらず`release`を呼ばない | `do_create` |
| `none` | `fuse_reply_none` | `forget`/`forget_multi`/`retrieve_reply`（カーネルは応答を待たない一方通行の通知） | `do_forget`。`fuse_reply_none` は libfuse 自身の宣言が `void`（`int` ではない）ため、`ReplySink::none()` を将来も `int` にする理由が無い |

**依存関係**: `FileSystem` / `XattrView` / `MountOptions` / `Logger` / `Statistics` / `ReplySink` / `Flusher` / `FileEditor` / `NamespaceEditor` / `XattrEditor`

> `ErrorCode` → errno の変換 (`to_errno()`) は `FuseAdapter` のメンバではなく、
> `include/rurifs/fuse/errno_map.hpp` / `src/fuse/errno_map.cpp` に独立して置く。
> A-3（errno への変換を FUSE レイヤーに閉じる）を受けて、この変換を書いてよい
> 唯一の場所をファイル単位で区切って守るためである。
> `FuseAdapter` はこれを呼ぶだけである。

> 以下の設計上の要点は `on_xxx` という名前で記述しているが、これは
> `src/fuse/main.cpp` の、`fuse_lowlevel_ops` に登録する関数の名前である。各 `on_xxx` は
> `fuse_req_userdata()`/`fuse_req_ctx()` で `FuseAdapter`/`Caller` を取り出し、
> 対応する `FuseAdapter::do_xxx()` へ委譲するだけの 1〜2 行のコードであり、
> ここで説明する分岐・判定のロジックはすべて `do_xxx()` 側にある。

**設計上の要点**:
- **ファイルを変更する操作（`write`・`setattr`・`fallocate`・名前空間の操作・`setxattr`・`removexattr`）は、最初に`Journal::prepare_for_change()`を呼ぶ**。識別鍵の無いディスクで識別鍵を記録している間は、ここで待つ。読み出しは呼ばない（functional-design-journal.md「識別鍵の無いディスク」）。`do_fsync()`は、`flusher_`がエラー状態でなければ`Journal::sync()`の後に 0 を返す。`fsync(2)`はジャーナルの変更のログを同期し、光ディスクへの記録は待たない
- `on_open` は、読み取り専用のマウントでは `fi->flags` に `O_WRONLY` / `O_RDWR` / `O_TRUNC` / `O_CREAT` が含まれていれば
  即座に `EROFS` (F-01)。読み書きできるマウントでは `O_WRONLY` / `O_RDWR` を受け付け、`O_TRUNC` は `EROFS` を返す（`configure_connection()` が `FUSE_CAP_ATOMIC_O_TRUNC` を下ろすので、カーネルは `O_TRUNC` を渡さず、切り詰めを `setattr` で送る）
  （`O_CREAT` はカーネルが `create` へ回すので届かない）。読み取り専用のマウントでは `fi->keep_cache` は **`1` に固定する**。マウント中はディスク
  内容もツリーも変化しないという不変条件がある限り、無効化してよい理由が発生せず、
  `1` 以外の値には意味が無い。この不変条件が崩れる唯一の経路はメディア交換であり、
  そこでの対処は `MountLifecycle` の待ち受けによる `fuse_lowlevel_notify_inval_inode()` の
  明示的な発行（「MountLifecycle」）であって、このビットの値を利用者の指定で下げることではない
  （`attr_timeout`/`entry_timeout` とは性質が異なる。あちらは往復コストと鮮度の
  トレードオフを利用者が選べる連続値であり、実際に `-o` オプションとして提供する）
- `on_fsync` / `on_fsyncdir` は `do_fsync()` に任せる。書き出しを待たずディスク I/O を発行しない（遅延耐久性。PRD F-25）
- `on_write` / `on_write_buf` は `do_write()` に任せる。`on_write_buf` は `fuse_buf_copy()` で連続したバッファへ写してから渡す。
  1 回の書き込みは 1 回の `write_file()` で dirty 層に載せ、一部だけが見える状態を作らない (F-26)。
  `FUSE_CAP_WRITEBACK_CACHE` は要求しない。書き込みのたびに rurifs を通し、dirty 層を唯一の正とするためである
- 書き込みと、サイズ・領域の編集の応答は、`Flusher` が保留して後で返すことがある。応答の返し方は、`PendingReply`（`write(2)` は `ThrottledReply`）を実装した匿名名前空間のクラスが受け持つ（fs レイヤーは libfuse を知らない）。

  | クラス | 持つもの | `complete()` |
  |---|---|---|
  | `WriteReply` | `ReplySink&`・`req`・書いたバイト数 | `sink.write(req, 書いたバイト数)`。データは載せた後に渡すので、書き出しが失敗しても成功を返す。失敗はエラー状態として以降の`fsync(2)`・`close(2)`が返す。`refuse()`は`sink.err(req, EIO)` |
  | `ErrnoReply` | `ReplySink&`・`req` | `sink.err(req, 0)`。`fallocate`に使う |
  | `AttrReply` | `ReplySink&`・`req`・変えた後の属性・`attr_timeout` | `sink.attr(req, 属性, attr_timeout)` |

  受け口は応答せずに捨てられることがある（アンマウントで列に残ったとき）。デストラクタは応答しない
- 読み書きできるマウントでも `fi->keep_cache` は 1 とし、書き込みの後に `notify_inval_*` を送らない。書き込みはすべてカーネルを通って rurifs に届くので、書いたプロセスと別のプロセスにも、新しい内容とサイズがすぐ見えるためである
- `to_timespec()`（匿名名前空間）は、日時の秒未満（`tv_nsec`）を常に 0 以上 10^9 未満にする (F-02)。
  FUSE は秒未満を符号なしの欄で運ぶため、1970 年より前の日時で負の秒未満を渡すと別の値に置き換わる。
  秒は 0 方向へ切り捨てて取り出し、秒未満が負のときだけ 1 秒繰り下げる。`std::chrono::floor` で
  取り出さないのは、時点の型が表せる下限から 1 秒未満の値で、秒を元の単位へ戻す計算が溢れるためである
- `struct stat` の `st_blksize` には **65536 (ECC ブロック長)** を返す (F-31)。
  `statfs(2)` の `f_bsize` / `f_frsize` (2048) とは意味が異なる値であり、
  前者は「アプリケーションが揃えるべき I/O 単位」、後者は「割り当ての単位」である
- **`on_lseek` は F-01 の「ハンドラ未実装禁止」規定の例外にあたるが、P0 で実装する** (F-02)。
  `SEEK_HOLE` / `SEEK_DATA` 以外の `whence` はカーネルが処理するため到達しない。
  負の位置は `do_lseek()` が断る。`FileSystem::lseek` は位置を符号なしで受けるので、負かどうかを判定できないためである。
  それ以外は `FileSystem::lseek` を呼び、`fuse_reply_lseek` で応答する。**ディスク I/O を発行しない**
- **`on_lseek` は `read` と異なり `BlockCache` を一切呼ばない**。
  dirty の区間と、ノードの `FileExtent` 列だけを見て解決する
- 初期化時に `FUSE_CAP_EXPORT_SUPPORT` を要求し、`lookup` の `"."`（そのもの自身）と `".."`（親ディレクトリ）に応答する (F-09)。NFS で共有したとき、カーネルは、忘れた inode を inode 番号からこの 2 つで問い合わせ直す（前提。応答しないと、クライアントの操作が失敗しうる）
- ハンドラは**スナップショットハンドルをリクエストのスコープでのみ保持**し、
  `Node` への生ポインタをスコープ外へ持ち出さない (F-20)。
  例外は `opendir` / `releasedir` で、こちらは意図的にスコープを跨がせる(後述)

**ハンドラ登録の網羅性 (F-01)**:

`fuse_lowlevel_ops` の 44 メンバは、PRD F-01 の対応表に従って
「実装する」か「意図的に登録しない」かのいずれかに分類済みである。
`make_operations()` は実装するものを 1 つずつ代入し、**登録しないものは名前をコメントに並べる**。
登録漏れと意図的な未登録が区別できない状態を作らないためである。登録しない理由は次の表に書く。

| 登録しないハンドラ | 未登録時のカーネルの挙動 |
|--------------------|--------------------------|
| `access` | `-o default_permissions` により、`st_mode` / `st_uid` / `st_gid` と POSIX ACL（`FUSE_CAP_POSIX_ACL`）で判定 |
| `getlk` / `setlk` / `flock` | ローカルロックとして処理 |
| `bmap` | `FIBMAP` が `ENOSYS`。ブロックデバイス上の FS 向けの機能であり該当しない |
| `ioctl` | `ENOTTY` |
| `poll` | 該当するファイル種別を持たない |
| `retrieve_reply` | `fuse_lowlevel_notify_retrieve()` を呼ばないため到達しない |
| `copy_file_range` | 通常の読み書きによるコピーに切り替える。書き込みできるマウントの中で `cp` を行い、成功して内容が一致することを確かめた |

**`on_init` (F-01)**:

`on_init()`（`main.cpp`）は userdata の `FuseAdapter` の `do_init()` を呼ぶだけであり、
判定・分岐はすべて `fuse_adapter.cpp`（測定対象）にある。

- `negotiate_want()` は `conn->capable` と要求ビットの **AND** を返す。
  `configure_connection()` はこれを `conn->want` へ **OR で足す**
  （`capable` を確認せずに `want` を立てない。`=` で代入すると、libfuse が
  `init()` 呼び出し前に入れた既定値を消してしまう）
- 要求するのは `FUSE_CAP_EXPORT_SUPPORT` / `FUSE_CAP_READDIRPLUS` /
  `FUSE_CAP_READDIRPLUS_AUTO` / `FUSE_CAP_PARALLEL_DIROPS` / `FUSE_CAP_ASYNC_READ` /
  `FUSE_CAP_POSIX_ACL` / `FUSE_CAP_DONT_MASK`
- `FUSE_CAP_POSIX_ACL` (F-29) は読み取り専用のマウントでも要求する。カーネルが ACL を`getxattr`で引いてアクセスを判定し、ACL と許可ビットの同期と作るときの継承はファイルシステムが行う（`XattrEditor`・`FileEditor`・`NamespaceEditor`）。
  `FUSE_CAP_DONT_MASK` を要求し、作るものの umask は`NamespaceEditor`が当てる（親が Default ACL を持てば umask を当てないため）
- `configure_connection()` は `FUSE_CAP_SPLICE_READ` を下ろす。libfuse は `write_buf` を登録すると既定で立て、
  立っていれば要求を `splice()` で受け取る。`splice()` は TSan から見えないので、カーネルが守る要求の順番
  （`readdir` の応答の後の `releasedir` など）が TSan に見えず、誤った報告が出る。`read()` で受け取らせて見えるようにする
- `FUSE_CAP_WRITEBACK_CACHE` (F-25) は要求しない
- `configure_connection()` は `conn->max_write` を **64 KiB** に設定する
  (F-08 の ECC ブロック単位)。`conn->max_read` は**設定しない**。
  `fuse_session_new()` 自身もこの値を独立に管理しており、`on_init()` 側で
  上書きすると `"init() and fuse_session_new() requested different maximum
  read size"` でマウント自体が失敗する（実マウントでの動作確認時に判明・修正した）
- `do_init()` は、要求する capability を `capable` で判定し、カーネルが対応しているものと対応していないものを
  INFO で 1 行出す (F-12)。名前は libfuse のマクロ名で書き、対応していないものは `not supported:` の後に並べる。
  `want` に立てたものを接続で使うかは libfuse が決め、`init` から戻った後に組み立てる応答を rurifs は知らないため、
  使うことが決まったとは書かない

**`on_destroy`**:

- 何もしない。後始末は、セッションループが終わった後に `main()` が `MountLifecycle::shutdown()` で行い、その順序はこのハンドラに書かない (F-10 / F-18)
- 最後の書き出しは `shutdown()` の中で `Flusher::finish()` が行う (F-25)。このハンドラでは行わない

**`on_forget` / `on_forget_multi`**:

- 両方を登録し、`nlookup` を保持せず即座に `fuse_reply_none()` を呼ぶ
- メタデータツリーはマウント中ずっと生存し (F-08)、inode 番号は File Entry の UniqueID から決まる (F-09)。
  カーネルが参照を落としても解放すべき資源が無いため成立する
- **開いたまま削除したファイルも `nlookup` を要しない** (F-32)。`NamespaceEditor` が開いている数を数えて、最後の `release` でノードを木から除く。除くまでは、名前では引けないが、`lookup` の `"."` では返る。
  除いた後は、カーネルの参照（lookup count）が残っていても、`"."` を含む inode 番号を指定した要求に `kNotFound` で答える

**`on_flush` / `on_release`**:

- `on_flush` は `close(2)` ごとに呼ばれるため、ここでディスク I/O を発行しない
- `on_release` はファイルハンドルの資源（先読みの状態 `ReadAhead`）を解放する。読み書きできるマウントでは開いている数を 1 減らし、開いたまま削除したファイルの最後の `release` ならノードを木から除く（`NamespaceEditor::release()`）。ディスク I/O は発行しない
- 読み書きできるマウントでは、`on_flush` は **書き出しの完了を待たずに、検出済みのエラーだけを返す**（`do_flush()`。F-25）

**名前空間の操作（`on_create`・`on_mknod`・`on_mkdir`・`on_symlink`・`on_link`・`on_unlink`・`on_rmdir`・`on_rename`）**:

- 読み書きできるマウントでは `NamespaceEditor` に渡し、RAM 上のバージョンを公開してから応答する。ディスクへは書き出しのスレッドが後で記録する (F-25)
- カーネルの名前と属性のキャッシュを `fuse_lowlevel_notify_inval_entry()`・`fuse_lowlevel_notify_inval_inode()` で無効化しない。どの操作もカーネルから来た要求であり、rurifs が要求の外で名前を変えることは無い（最後の `release` で除くノードは、どの名前からも指されない）。
  別のプロセスが操作の直後に新しい名前と属性を見ることは TE-08-01 で確かめる
- `on_mknod` は通常のファイルだけを作る。デバイスファイル・FIFO・ソケットは、読み書きできるマウントでも `EROFS` (F-32 で P2 またはスコープ外)

**`on_open` / `on_read`（先読み）**:

- `on_open` は開いたファイルごとに先読みの状態（`ReadAhead`）を確保し、`fi->fh` に格納して `on_release` まで生存させる。
  `sink_.open()` が非 0 を返した場合は、`on_opendir` と同じくその場で解放し、`fi->fh` を 0 に戻す。読み書きできるマウントでは、`NamespaceEditor::release()` で開いている数も戻す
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
  読み書きできるマウントでは、列挙の途中で別の要求がツリーの新しいバージョンを公開しうるためである
- `fi->cache_readdir` も `keep_cache` と同じ理由で **`1` に固定する**
  （前述「設計上の要点」の `keep_cache` を参照。読み取り専用のマウントではツリーが変わらず、
  読み書きできるマウントではディレクトリを変える操作がすべてカーネルを通って rurifs に届くため）
- `sink_.open()` が非 0 を返した場合（カーネルが応答を受け取れなかった場合）、
  `on_releasedir` は二度と呼ばれない。この場合は `do_opendir()` がその場で
  確保済みのスナップショットハンドルを解放する（詳細は前述
  「`ReplySink::open()`・`create()` が `int` を返す理由」を参照）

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
    // open と create だけ戻り値を使う。理由は「ReplySink::open()・create() が int を返す理由」を参照
    [[nodiscard]] virtual int open(fuse_req_t req, const fuse_file_info& info) = 0;
    virtual void buf(fuse_req_t req, std::span<const char> data) = 0;
    virtual void statfs(fuse_req_t req, const struct statvfs& stat) = 0;
    virtual void xattr_size(fuse_req_t req, std::size_t count) = 0;
    virtual void lseek(fuse_req_t req, off_t offset) = 0;
    virtual void write(fuse_req_t req, std::size_t count) = 0;
    [[nodiscard]] virtual int create(fuse_req_t req, const fuse_entry_param& entry,
                                     const fuse_file_info& info) = 0;
    virtual void none(fuse_req_t req) = 0;
};
```

**メソッド一覧**: 12メソッドが対応する実際のlibfuse関数・ハンドラ・呼び出し元は
「FuseAdapter」節の対応表（`ReplySink`の12メソッドが対応する実際のlibfuse関数と
ハンドラの対応）を参照。ここでは共通のアクセスのみ記す。

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `~ReplySink()`（デストラクタ） | `public virtual` | なし | なし | - |
| `err`/`entry`/`attr`/`readlink`/`buf`/`statfs`/`xattr_size`/`lseek`/`write`/`none` | `public pure virtual` | ハンドラごとの応答データ | なし（`void`） | 実装依存 |
| `open` | `public pure virtual` | `req`/`info`: 応答データ | 応答の送信結果（`fuse_reply_open`の戻り値をそのまま返す） | 実装依存。**戻り値を呼び出し側が見るメソッドの 1 つ**（もう 1 つは`create`。後述） |
| `create` | `public pure virtual` | `req`/`entry`/`info`: 応答データ | 応答の送信結果（`fuse_reply_create`の戻り値をそのまま返す） | 実装依存 |

**依存関係**: なし（抽象のみ）。実装は`LibfuseReplySink`（`main.cpp`）

**設計上の要点**:
- **`open()`と`create()`だけ戻り値を使う**。理由は「FuseAdapter」節の「`ReplySink::open()`・`create()` が `int` を返す理由」を参照
- 宣言は`fuse_adapter.hpp`（`FuseAdapter`自身が管理するヘッダ）に置く。実装
  （`LibfuseReplySink`）側にどのメソッドを`void`/`int`にするかを選ぶ余地は無い
- **ワーカーのほかに、書き出しのスレッドからも呼ばれる**（`write`・`err`・`attr`。functional-design-fs.md「Flusher」の「応答待ちの列」）。
  `LibfuseReplySink`は`fuse_reply_*`を呼ぶだけで状態を持たず、libfuse の応答関数は処理関数を抜けた後に別のスレッドから呼んでよい。
  `main()`は`LibfuseReplySink`を`Flusher`より前に作り、書き出しのスレッドより長く生かす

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
  void write(fuse_req_t req, std::size_t count) override;
  [[nodiscard]] int create(fuse_req_t req, const fuse_entry_param& entry,
                           const fuse_file_info& info) override;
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
| `write` | `public override` | `ReplySink::write`と同じ | なし（`void`）。`fuse_reply_write`を呼ぶ | 失敗しない（`fuse_reply_write`の戻り値は見ない） |
| `create` | `public override` | `ReplySink::create`と同じ | `fuse_reply_create`の戻り値 | 失敗しない |
| `none` | `public override` | `ReplySink::none`と同じ | なし（`void`）。`fuse_reply_none`を呼ぶ | 失敗しない（`fuse_reply_none`の戻り値は見ない） |

**フィールド一覧**: なし（データメンバを持たない）

**依存関係**: libfuse

## 非メンバ関数: main.cpp の `on_` で始まる関数と main

**説明**: libfuse に渡す関数表（`fuse_lowlevel_ops`）と、その表に登録する関数（`on_`で始まる関数。
`on_destroy`を除き、受け取った要求を`FuseAdapter`の対応するメソッドへ渡す）、`rurifs`の`main`。`src/fuse/main.cpp`の匿名名前空間に置く（`main`を除く）。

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
| `on_release` | `-`（匿名名前空間） | libfuse の`release`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_release()`に`req, ino, *info`を渡す | 失敗しない（応答は`FuseAdapter`が返す） |
| `on_fsync` | `-`（匿名名前空間） | libfuse の`fsync`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_fsync()`に`req, ino`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_fsyncdir` | `-`（匿名名前空間） | libfuse の`fsyncdir`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_fsync()`に`req, ino`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_setattr` | `-`（匿名名前空間） | libfuse の`setattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_setattr()`に`req, ino, *attr, to_set`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_mknod` | `-`（匿名名前空間） | libfuse の`mknod`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_mknod()`に、デバイス番号のほかの引数を渡す（`creator_of()`の`Caller`を渡す） | 失敗しない（応答は`FuseAdapter`が返す） |
| `on_mkdir` | `-`（匿名名前空間） | libfuse の`mkdir`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_mkdir()`に引数を渡す（`creator_of()`の`Caller`を渡す） | 失敗しない（応答は`FuseAdapter`が返す） |
| `on_unlink` | `-`（匿名名前空間） | libfuse の`unlink`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_unlink()`に引数を渡す | 失敗しない（応答は`FuseAdapter`が返す） |
| `on_rmdir` | `-`（匿名名前空間） | libfuse の`rmdir`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_rmdir()`に引数を渡す | 失敗しない（応答は`FuseAdapter`が返す） |
| `on_symlink` | `-`（匿名名前空間） | libfuse の`symlink`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_symlink()`に引数を渡す（`creator_of()`の`Caller`を渡す） | 失敗しない（応答は`FuseAdapter`が返す） |
| `on_rename` | `-`（匿名名前空間） | libfuse の`rename`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_rename()`に引数を渡す | 失敗しない（応答は`FuseAdapter`が返す） |
| `on_link` | `-`（匿名名前空間） | libfuse の`link`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_link()`に引数を渡す | 失敗しない（応答は`FuseAdapter`が返す） |
| `on_create` | `-`（匿名名前空間） | libfuse の`create`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_create()`に引数を渡す（`creator_of()`の`Caller`を渡す） | 失敗しない（応答は`FuseAdapter`が返す） |
| `creator_of` | `-`（匿名名前空間） | `req`: 要求 | `fuse_req_ctx()`の uid・gid・umask を入れた`Caller`（`has_cap_sys_admin`は偽。作るものの持ち主に使い、`/proc`を読まない）。`on_create`・`on_mknod`・`on_mkdir`・`on_symlink`が使う | 失敗しない |
| `on_write` | `-`（匿名名前空間） | libfuse の`write`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_write()`に`req, ino`、`buf`と`size`のバイト列、`off`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_write_buf` | `-`（匿名名前空間） | libfuse の`write_buf`ハンドラの引数 | なし（`void`）。`fuse_buf_copy()`で連続したバッファへ写し、`FuseAdapter::do_write()`に渡す。写せなければ`EIO`を応答する | `fuse_buf_copy()`が負を返せば、自ら`EIO`を応答する。それ以外の応答は`FuseAdapter`が行う |
| `on_setxattr` | `-`（匿名名前空間） | libfuse の`setxattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_setxattr()`に`req, ino, name`、`value`と`size`のバイト列、`flags`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_removexattr` | `-`（匿名名前空間） | libfuse の`removexattr`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_removexattr()`に`req, ino, name`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_fallocate` | `-`（匿名名前空間） | libfuse の`fallocate`ハンドラの引数 | なし（`void`）。`FuseAdapter::do_fallocate()`に`req, ino, mode, offset, length`を渡す | 失敗しない（応答は`FuseAdapter`が行う） |
| `on_init` | `-`（匿名名前空間） | `userdata`: `FuseAdapter`。`conn`: 接続の設定 | なし（`void`）。`FuseAdapter::do_init()`に`*conn`を渡す | 失敗しない |
| `on_destroy` | `-`（匿名名前空間） | `userdata`: 使わない | なし（`void`） | 失敗しない |
| `adapter_of` | `-`（匿名名前空間） | `req`: 要求 | `fuse_req_userdata()`が返す`FuseAdapter` | 失敗しない |
| `caller_of` | `-`（匿名名前空間） | `req`: 要求 | `fuse_req_ctx()`の uid・gid と、pid から`has_cap_sys_admin()`で求めた可否を持つ`Caller` | 失敗しない |
| `make_operations` | `-`（匿名名前空間） | なし | `on_`で始まる関数を登録した`fuse_lowlevel_ops`。`access`/`getlk`/`setlk`/`bmap`/`ioctl`/`poll`/`retrieve_reply`/`flock`/`copy_file_range`は載せない（「FuseAdapter」節「ハンドラ登録の網羅性」） | 失敗しない |
| `operations` | `-`（匿名名前空間） | なし | `make_operations`で 1 回だけ作った表 | 失敗しない |
| `mount_with_signal_handlers` | `-`（匿名名前空間） | `session`: 作ったセッション。`mountpoint`: マウントポイント | 設置とマウントが成功したか。`fuse_set_signal_handlers()`を呼んでから`fuse_session_mount()`を呼ぶ | どちらかの失敗で理由を標準エラー出力へ出して`false`。マウントの失敗ではハンドラを外してから返す |
| `start_watcher_with_signals_blocked` | `-`（匿名名前空間） | `lifecycle`/`handle`/`notifier`: `watch_medium()`へ渡すもの | なし（`void`）。SIGHUP・SIGINT・SIGTERM を`pthread_sigmask()`で止めてから`lifecycle.watch_medium(handle, notifier)`で待ち受けのスレッドを起こし（新しいスレッドは止めたマスクを受け継ぐ）、main のスレッドのマスクを元に戻す（下の「シグナルの扱い」） | 失敗しない |
| `attach_journal` | `-`（匿名名前空間） | `handle`: ハンドル。`dirty`/`flusher`/`namespaces`/`xattrs`/`adapter`: つなぐ部品 | なし（`void`）。下の「ジャーナルの組み立て」のとおりつなぐ | 失敗しない |
| `replay_journal` | `-`（匿名名前空間） | `handle`: ハンドル。`filesystem`/`files`/`namespaces`/`xattrs`/`flusher`/`space`/`logger`: 戻す先 | `JournalReplayer::replay()`の結果（`handle.replay`が空なら何も戻さず、`handle.second_names`を`ReplayOutcome::second_names`に入れた結果）。`handle.replay`を空にする | 失敗しない |
| `print_requested_text` | `-`（匿名名前空間） | `opts`: マウントオプション | `--help`か`--version`があれば、その文を標準出力に出して真 | 失敗しない |
| `set_up_journal` | `-`（匿名名前空間） | `handle`/`filesystem`/`dirty`/`flusher`/`files`/`namespaces`/`xattrs`/`space`/`adapter`/`opts`/`logger`: 部品（読み取り専用のマウントでは書き出しと編集の部品が無い） | なし（`Result<void>`）。書き出しとジャーナルがあれば`attach_journal()`・`replay_journal()`・`start_journal()`を順に呼ぶ | `start_journal()`の`Error`（`main()`が`describe_mount_failure()`を出して`kMountExitFailure`で終わる） |
| `remove_journal` | `-`（匿名名前空間） | `is_flushed`: `shutdown()`が書き出しに成功したか。`journal`: ジャーナル（無ければ`nullptr`）。`logger`: 出力先 | なし（`void`）。書き出しに成功していてジャーナルがあれば`Journal::finish_clean()`し、失敗なら WARNING | 失敗しない |
| `start_flusher_with_signals_blocked` | `-`（匿名名前空間） | `flusher`: 起こす`Flusher` | なし（`void`）。`start_watcher_with_signals_blocked()`と同じく、SIGHUP・SIGINT・SIGTERM を止めてから`flusher.start()`で書き出しのスレッドを起こし、main のスレッドのマスクを元に戻す | 失敗しない |
| `unmount_after_closing_replies` | `-`（匿名名前空間） | `session`: 終えるセッション。`flusher`: 書き出し（読み取り専用のマウントでは`nullptr`） | なし（`void`）。`flusher`があれば`close_replies()`で書き出しのスレッドからの応答を止めてから、`fuse_session_unmount()`を呼ぶ。接続を切った後に応答を送らないためである（functional-design-fs.md「Flusher」の「応答待ちの列」） | 失敗しない |
| `block_session_signals` | `-`（匿名名前空間） | なし | なし（`void`）。呼んだスレッドで SIGHUP・SIGINT・SIGTERM を止める。`main()`が、シグナルハンドラを外す前に呼ぶ（下の「シグナルの扱い」） | 失敗しない |
| `main` | - | `argc`/`argv`: コマンドライン引数 | 終了コード。オプションを解析し（誤りなら理由と`--help`の全文を標準エラー出力へ出して`kMountExitFailure`、ヘルプか版の要求ならそれを出して`kMountExitSuccess`）、syslog を開き、`PosixSystemCalls`と`make_device_opener(calls)`（functional-design-device.md「DeviceOpener / ScsiDeviceOpener / make_device_opener」）で作った開き方を`MountLifecycle`へ渡して`startup()`で組み立て、`DirtyLayer`・`FileSystem`と、読み書きできるマウントなら`Flusher`と`FileEditor`と`NamespaceEditor`と`XattrEditor`を作り、`FuseAdapter`を（この 4 つを渡して。読み取り専用のマウントではどれも`nullptr`）作って FUSE セッションを動かす。`Flusher`のスレッドは`fuse_daemonize()`の後に`start()`で起こす（fork の後に残るのは呼んだスレッドだけのため。development-guidelines.md「並行性」）。セッションを作った後に`mount_with_signal_handlers()`でシグナルハンドラを設置してマウントし（下の「シグナルの扱い」）、`fuse_daemonize()`の後に`open_unmount_endpoint()`で、その取り付け元の接続口を開き（「UnmountEndpoint」）、`LibfuseKernelCacheNotifier`（`fuse_lowlevel_notify_inval_inode(session, ino, 0, 0)`を呼ぶ`KernelCacheNotifier`の実装）を作って`start_watcher_with_signals_blocked()`で待ち受けのスレッドを起こし、セッションループが終わったら、`UnmountEndpoint::stop_accepting()`で接続口を閉じ、`unmount_after_closing_replies()`で書き出しのスレッドからの応答を止めてから接続を切り、`shutdown(handle, opts, logger, flusher)`と`remove_journal()`を呼び、`block_session_signals()`の後に`fuse_remove_signal_handlers()`でシグナルハンドラを外してからセッションを壊し、`unmount_outcome_of()`の結果を`UnmountEndpoint::set_outcome()`に渡す。結果は、`main()`を抜けてハンドルが壊れた後に送られる | 組み立て・セッションの作成・シグナルハンドラの設置・マウントに失敗すれば`kMountExitFailure`（組み立ての失敗は`describe_mount_failure()`で出す）。セッションループが失敗（負の値）で終わるか、`shutdown()`の前にメディア交換を検出していれば（`MediumWatch::has_changed()`）、または`shutdown()`が書き出しの失敗を返せば（`unmount_outcome_of()`が`kSucceeded`でなければ）`kMountExitFatal`（PRD F-25「アンマウント時のフラッシュ失敗を無言で成功させない」） |

**依存関係**: `FuseAdapter` / `MountOptions` / `MountLifecycle` / `make_device_opener` / `FileSystem` / `DirtyLayer` / `Flusher` / `FileEditor` / `NamespaceEditor` / `XattrEditor` / `BlockCache` / `RetryingBlockReader` / `ReadOrder` / `Journal` / `JournalReplayer` / `PosixFileCalls` / `UnmountEndpoint` / `PosixSocketCalls` / libfuse

**使える空きの組み立て**: 読み書きできるマウントでは、`main()`は`DirtyLayer`・`SnapshotSource`・`MetadataCommitter`から`SpaceAccount`を作り、`FileSystem::set_space()`で論理層に、コンストラクタで`Flusher`・`FileEditor`・`NamespaceEditor`・`XattrEditor`に渡す。`set_up_journal()`より前に渡すので、ジャーナルから戻す操作も、普段の操作と同じく空きを判定する（functional-design-fs.md「SpaceAccount」）。

**ジャーナルの組み立て**: 読み書きできるマウントで`FileSystemHandle::journal`があれば、`main()`は`attach_journal()`で`DirtyLayer::set_journal()`・`NamespaceEditor`と`XattrEditor`の`set_journal()`・`Flusher::set_journal()`・`Journal::set_key_recorder(Flusher)`・`FuseAdapter::set_journal()`をつなぐ（`MetadataCommitter`には`MountLifecycle::startup()`がつないでいる）。FUSE のセッションを作る前に、`replay_journal()`が`replay`を RAM に戻し、その結果を受けて`start_journal()`（「mount_journal」）がジャーナルを始める。戻す前に始めないのは、戻せずにマウントを失敗させるときに、ジャーナルを変えないためである。`MountLifecycle::shutdown()`が書き出しに成功したら（戻り値が真）`remove_journal()`が`Journal::finish_clean()`を呼び、消せなければ WARNING を出す（functional-design-journal.md「当て方」「ホストに置くファイル」）

**シグナルの扱い**:

- シグナルハンドラは自前で書かず、libfuse の `fuse_set_signal_handlers()` を使う。扱うシグナルはこの関数が決める。
  自前で書かないのは、シグナルハンドラの中で呼べる関数が限られ、ロックの取得やドライブの操作をしてはならないためである。
  rurifs はハンドラの関数を書かない（空の関数も書かない）。呼ばれるのは libfuse の中の関数で、`fuse_session_exit()` で
  セッションを終わらせる印を付けるだけである。後始末は、セッションループを抜けた後の `main()` の普通の処理で行う
- **SIGTERM・SIGINT・SIGHUP**: セッションループを抜け（ループはシグナルの番号を返す）、`fusermount3 -u` で止めたときと同じく
  `UnmountEndpoint::stop_accepting()` → `Flusher::close_replies()`（読み書きできるマウント）→ `fuse_session_unmount()` → `shutdown()`（書き出し → 待ち受けの停止 → ALLOW → `eject_on_unmount` なら排出）→
  `remove_journal()` → `block_session_signals()` → `fuse_remove_signal_handlers()` → `fuse_session_destroy()` と進む。終了コードは `fusermount3 -u` で止めたときと同じ
  （メディア交換を検出していなければ 0）
- **ハンドラを外す前に 3 つを止める**（`block_session_signals()`）。外した後の 3 つは既定の動作（プロセスを終わらせる）に戻る。
  `rurifs-umount` は、アンマウントの後に SIGTERM を送る。記録するものが無いと後始末はすぐ終わるので、外した後に届くと、
  記録が終わっているのに異常終了になるためである。止めた後に届いたものは、処理されないままプロセスが終わる
- 次の場合は上の経路に入らない。起動時に親から無視を受け継いだシグナル（ジョブ制御の無いシェルの `&` での SIGINT、
  `nohup` での SIGHUP）は、`fuse_set_signal_handlers()` がハンドラを設置せず無視のままである（`nohup` で起動すると、
  SIGHUP は捕まえるシグナルに入らず、送っても動き続けた）。ハンドラを設置する前（プロセスの起動から
  `mount_with_signal_handlers()` を呼ぶまで。`startup()` とセッションの作成の最中を含む）に受けたシグナルは、
  既定の動作でプロセスを終わらせる。このときマウントはまだ無い
- SIGPIPE は `fuse_set_signal_handlers()` が設定し、受けてもプロセスは終わらず、セッションも続く
- それ以外のシグナルは rurifs が扱いを設定せず、OS の既定の動作のままである。既定でプロセスを終わらせるシグナル
  （ハンドラを設置できない SIGKILL を含む）では、マウントの解除も `shutdown()` も行われない
- libfuse が作る要求のスレッド（ワーカー）は SIGHUP・SIGINT・SIGTERM を止めている（マウントしたデーモンの
  `/proc/<pid>/task/<tid>/status` の `SigBlk` で確かめた）。rurifs が起こすスレッドも 3 つを止めた状態で起こし（`start_watcher_with_signals_blocked()`・`start_flusher_with_signals_blocked()`）、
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
enum class AccessMode : std::uint8_t {
    kDefault,    // 指定なし。記録できれば読み書き、できなければ読み取り専用
    kReadWrite,  // -o rw。記録できなければマウントを失敗させる
    kReadOnly,   // -o ro。記録できるかを判定しない
};

struct MountOptions {
    std::string                  device_path;
    std::string                  mountpoint;

    bool help_requested = false;     // -h / --help
    bool version_requested = false;  // -V / --version

    bool foreground = false;
    bool debug = false;
    bool single_threaded = false;
    bool allow_other = false;
    AccessMode access = AccessMode::kDefault;  // -o rw で kReadWrite、-o ro で kReadOnly。後に書いたほうが残る

    LogLevel      log_level = LogLevel::kInfo;
    std::size_t   cache_size = std::size_t{256} * 1024 * 1024;
    std::uint32_t ready_timeout_sec = 90;
    bool          load_medium = false;
    bool          eject_on_unmount = false;
    double        attr_timeout_sec = 1.0;
    double        entry_timeout_sec = 1.0;
    std::size_t   dirty_limit = std::size_t{256} * 1024 * 1024;
    std::uint32_t flush_interval_sec = 300;
    bool          verify_data = false;
    std::string   journal_dir;                                      // F-30。空なら置き場所が無い
    std::size_t   journal_limit = std::size_t{2} * 1024 * 1024 * 1024;
    bool          recovers_partially = false;   // recovery=partial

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
    [[nodiscard]] std::vector<std::string> build_fuse_args(bool is_writable,
                                                           std::string_view source) const;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `parse` | `public static` | `argc`/`argv`: コマンドライン引数 | 解析結果（`MountOptions`）。`-h`/`--help`・`-V`/`--version`があれば`help_requested`/`version_requested`を立て、デバイスとマウントポイントを求めない（多すぎる位置引数は誤りのまま） | 誤りがあれば`kInvalidOption`（`detail`に理由を入れる）。`cache_size`が 32 MiB 以上の 32 MiB の整数倍でないこと（`validate_cache_size`）、`dirty_limit`が 64 KiB 以上の 64 KiB の整数倍でないこと・`flush_interval`が 0 であること（`validate_flush_options`）、`journal_limit`が 64 MiB 未満であること（`validate_journal_limit`）も誤りとする。`journal_dir`が空なら`default_journal_dir()`を入れ、`absolute_dir()`で絶対パスにする。ヘルプか版の要求があっても、ほかのオプションの誤りはエラーにする |
| `help_text` | `public static` | なし | 受け付ける全オプションを網羅した使用法の文字列 | 失敗しない |
| `version_text` | `public static` | なし | `rurifs <版>`の 1 行。版は CMake の`project()`の`VERSION`（`kVersion`） | 失敗しない |
| `attr_policy` | `public` | なし | 組み立てた`AttrPolicy`。`fallback_uid`/`fallback_gid`には`geteuid()`/`getegid()`を用いる | 失敗しない |
| `build_fuse_args` | `public` | `is_writable`: 読み書きできるマウントにするか（`FileSystemHandle::is_writable`）。`source`: 取り付け元（`new_mount_source()`） | libfuseへ渡す起動引数。`-o default_permissions`と`fsname=<source>`は常に付与し、`is_writable`が偽なら`ro`も付与する。`allow_other`/`debug`は指定に応じて足す。`single_threaded`は足さない（`fuse_session_new()`は`-s`を受け付けず、シングルスレッドのセッションループは`main.cpp`が`single_threaded`を見て選ぶ） | 失敗しない |
| `apply_argument` | `-`（匿名名前空間） | `state`: 解析中の`MountOptions`と位置引数。`args`: 引数の列。`index`: 見ている位置（値を取るオプションでは値の分だけ進める） | なし（`Result<void>`）。`apply_request`が受けなければ`-f`/`-d`（`-f`と`log_level=trace`を含む）/`-s`/`-o`（続く引数か、`-o`に続けた文字列を`apply_o_group`へ）を反映し、`-`で始まらなければ位置引数として積む | 値が無い・未知のオプションなら`kInvalidOption`。`apply_o_group`の失敗はその`Error` |
| `apply_request` | `-`（匿名名前空間） | `opts`: 書き込み先。`current`: 引数 | `-h`/`--help`、`-V`/`--version`なら対応する要求を立てて`true` | 失敗しない |
| `apply_o_group` | `-`（匿名名前空間） | `opts`: 書き込み先。`group`: `-o`の値（`,`区切り） | なし（`Result<void>`）。空でない項目を順に`apply_suboption`へ渡す | 最初に失敗した項目の`Error` |
| `apply_suboption` | `-`（匿名名前空間） | `opts`: 書き込み先。`token`: `key`か`key=value` | なし（`Result<void>`）。`apply_flag`が受けなければ値付きとして`apply_value_option`へ渡す | `apply_flag`が受けない`key`に値が無ければ`kInvalidOption`。`apply_value_option`の失敗はその`Error` |
| `apply_flag` | `-`（匿名名前空間） | `opts`: 書き込み先。`key`: 名前 | 値を取らないオプション（`allow_other`/`ro`/`rw`/`load_medium`/`eject_on_unmount`/`verify_data`）なら反映して`true`。`ro`は`access`を`kReadOnly`に、`rw`は`kReadWrite`にする | 失敗しない |
| `apply_value_option` | `-`（匿名名前空間） | `opts`: 書き込み先。`key`/`value`: 名前と値 | なし（`Result<void>`）。`try_apply_uint32`・`try_apply_size`・`try_apply_double`・`try_apply_optional_mask`の順に試し、どれも受けなければ`apply_remaining_value_option`へ渡す | 受けた関数の失敗、または`apply_remaining_value_option`の失敗 |
| `try_apply_uint32` | `-`（匿名名前空間） | `opts`/`key`/`value`: 同上。`outcome`: 解析の結果の書き込み先 | `key`が 32 ビット整数のオプションの表（`ready_timeout`等）にあれば、値を`parse_decimal`で解析して欄へ書き、`true`。無ければ`false` | 解析に失敗すれば欄を変えず、`outcome`にその`Error`を書いて`true` |
| `try_apply_size` | `-`（匿名名前空間） | 同上 | `key`が大きさのオプションの表（`cache_size`・`dirty_limit`・`journal_limit`）にあれば、値を`parse_byte_size`で解析して欄へ書き、`true`。無ければ`false` | 同上 |
| `try_apply_double` | `-`（匿名名前空間） | 同上 | `key`が小数のオプションの表（`attr_timeout`・`entry_timeout`）にあれば、値を`parse_double`で解析して欄へ書き、`true`。無ければ`false` | 同上 |
| `try_apply_optional_mask` | `-`（匿名名前空間） | 同上 | `key`がマスクのオプションの表（`fmask`・`dmask`）にあれば、値を`parse_octal_mask`で解析して欄へ書き、`true`。無ければ`false` | 同上 |
| `apply_remaining_value_option` | `-`（匿名名前空間） | `opts`/`key`/`value`: 同上 | なし（`Result<void>`）。`log_level`・`journal_dir`・`recovery`・`umask`・`uid`・`gid`を反映する | 値を解析できない、または未知の`key`なら`kInvalidOption` |
| `apply_recovery_option` | `-`（匿名名前空間） | `opts`/`value`: 同上 | なし（`Result<void>`）。`partial`なら`recovers_partially`を真にする | ほかの値なら`kInvalidOption` |
| `finish` | `-`（匿名名前空間） | `state`: 解析を終えた状態 | なし（`Result<void>`）。位置引数をデバイスとマウントポイントとして書く。ヘルプか版の要求があれば位置引数を求めない | 位置引数が多すぎる、または要求が無いのに足りなければ`kInvalidOption` |
| `validate_cache_size` | `-`（匿名名前空間） | `bytes`: `cache_size` | なし（`Result<void>`） | 32 MiB 以上の 32 MiB の整数倍でなければ`kInvalidOption` |
| `validate_journal_limit` | `-`（匿名名前空間） | `bytes`: `journal_limit` | なし（`Result<void>`） | 64 MiB 未満なら`kInvalidOption` |
| `absolute_dir` | `-`（匿名名前空間） | `path`: パス | 作業ディレクトリから数えた絶対パス（`.`などを除く）。空なら空。デーモンになると作業ディレクトリが`/`に変わるため、起動したときに直す | 失敗しない（作業ディレクトリを求められなければ空） |
| `default_journal_dir` | `-`（匿名名前空間） | なし | `XDG_STATE_HOME`が空でなければ`$XDG_STATE_HOME/rurifs`、そうでなく`HOME`が空でなければ`$HOME/.local/state/rurifs`、どちらも無ければ空 | 失敗しない |
| `validate_flush_options` | `-`（匿名名前空間） | `opts`: 解析した値 | なし（`Result<void>`）。`parse()`が`cache_size`の確認の後に呼ぶ | `dirty_limit`が 64 KiB 以上の 64 KiB の整数倍でない、または`flush_interval_sec`が 0 なら`kInvalidOption` |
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
| `mountpoint` | マウント先ディレクトリ |
| `help_requested` | `-h`/`--help`の指定 |
| `version_requested` | `-V`/`--version`の指定 |
| `foreground` | フォアグラウンド実行か |
| `debug` | libfuseのデバッグ出力を有効にするか |
| `single_threaded` | 単一スレッドで動作させるか |
| `allow_other` | 他ユーザーからのアクセスを許すか |
| `access` | マウントのしかたの指定。`kDefault`（指定なし）・`kReadWrite`（`-o rw`）・`kReadOnly`（`-o ro`）。`startup()`が記録できるかを判定するか、記録できないときに失敗させるかを決める（「MountLifecycle」の「読み書きできるマウント」） |
| `log_level` | ログの出力レベル |
| `cache_size` | `BlockCache`の上限バイト数。ツリー構築中に`MetadataPrefetcher`が持つメタデータの上限にも使う（`TreeBuildConfig::metadata_cache_bytes`） |
| `ready_timeout_sec` | レディ待ちの全体のタイムアウト（秒）。`ReadyWaiter::Config::ready_timeout`へ渡す |
| `load_medium` | レディ待ちでトレイが開いていたら閉じるか。`ReadyWaiter::Config::load_medium`へ渡す |
| `eject_on_unmount` | アンマウント時にイジェクトするか。`shutdown()`が読む |
| `attr_timeout_sec` | `fuse_entry_param`/属性応答のキャッシュ有効期間 |
| `entry_timeout_sec` | 同上、エントリキャッシュ |
| `dirty_limit` | dirty の総量の上限（バイト）。`Flusher::Config::dirty_limit`へ渡す（PRD F-25） |
| `flush_interval_sec` | 最も古い dirty データがこの秒数たったら書き出す。`Flusher::Config::flush_interval`へ渡す（PRD F-25） |
| `journal_dir` / `journal_limit` | ホスト側ジャーナルの置き場所と、置き場所全体の上限（PRD F-30）。`MountLifecycle`が`JournalStore`へ渡す |
| `recovers_partially` | `recovery=partial`があれば真。残っていたジャーナルを当てられなくても、戻せる分だけを戻して読み書きできるマウントにする（PRD F-30。functional-design-journal.md「当てられないとき」） |
| `verify_data` | ファイルデータを書き込み後ベリファイを省かずに記録するか（PRD F-36）。省く記録は、BD-R は VNR (Verify Not Required)、BD-RE は Streaming。`MountLifecycle::startup()`が`MetadataCommitter`の`DataWriteMode`を決めるのに読む |
| `force_uid` | 全ファイルのuidを強制する値。`nullopt`なら強制しない |
| `force_gid` | 同上、gid |
| `umask` | 許可マスクの既定値 |
| `fmask` | 通常ファイル向けマスク。未指定なら`umask` |
| `dmask` | ディレクトリ向けマスク。未指定なら`umask` |

**依存関係**: なし(値型)。FUSE レイヤーから下位レイヤーへは**値として渡す**

**設計上の要点**:
- **`journal_dir`・`journal_limit`**: ホスト側ジャーナルの置き場所と、置き場所全体の上限（functional-design-journal.md「ホストに置くファイル」「上限」）。`journal_dir`の既定は`$XDG_STATE_HOME/rurifs`、`XDG_STATE_HOME`が無ければ`$HOME/.local/state/rurifs`で、解析のときに決める。どちらも無ければ空で、読み書きできるマウントではジャーナルを使わない動作で続ける（WARNING）。`journal_limit`は 64 MiB 以上（満たさなければ`kInvalidOption`）、既定 2 GiB
- `-o default_permissions` は**利用者の指定にかかわらず常に付与**して libfuse へ渡す (F-21)。
  `access` ハンドラを実装しないため、これを外すとアクセス判定が消える。
  この付与は `MountOptions::build_fuse_args()` の実装として行う
- `-o ro` は **読み書きできるマウントでなければ付与**する (F-01)。カーネルに
  読み取り専用を伝えることで `/proc/mounts` のオプションに `ro` が現れる。
  書き込み系ハンドラが個別に `EROFS` を返す実装 (F-01 の別要件) とは役割が
  重複しない。前者はカーネルの `mount(2)` の時点で弾く経路、後者はそれを
  経由しない書き込み試行に対する追加の防御であり、両方が要る
- `-o uid=` / `-o gid=` は数値と名前の双方を受け付け、名前は `getpwnam(3)` /
  `getgrnam(3)` で解決する。解決失敗は**マウント前**のエラーとする
- `-o umask` / `-o fmask` / `-o dmask` は 8 進数として解析し、`0777` を超える値を拒否する。
  `fmask` / `dmask` が未指定なら `umask` の値を用いる
- `dirty_limit` は 64 KiB 以上の 64 KiB の整数倍、`flush_interval` は 1 以上に限る。ECC ブロック 1 つ分も dirty を持てない上限では、書き出しを待たない書き込みができないためである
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

[[nodiscard]] std::int16_t standard_utc_offset_minutes();

[[nodiscard]] DataWriteMode data_write_mode_of(const MountOptions& opts, const WriteFeatures& drive,
                                               MediaType media);

class MountLifecycle {
public:
    explicit MountLifecycle(DeviceOpener& opener) noexcept;

    MountLifecycle(const MountLifecycle&) = delete;
    MountLifecycle& operator=(const MountLifecycle&) = delete;

    [[nodiscard]] Result<FileSystemHandle> startup(const MountOptions& opts, Statistics& statistics,
                                                   Logger& logger, ParseFailureLog& failures);
    void watch_medium(FileSystemHandle& handle, KernelCacheNotifier& notifier);
    [[nodiscard]] bool shutdown(FileSystemHandle& handle, const MountOptions& opts, Logger& logger,
                                Flusher* flusher);

    [[nodiscard]] MountState state() const noexcept;      // アトミックに読める

private:
    DeviceOpener&            opener_;
    std::atomic<MountState>  state_{MountState::kInitial};
    std::jthread             watcher_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `MountLifecycle()`（コンストラクタ） | `public explicit` | `opener`: 対象を開く`DeviceOpener` | - | - |
| `startup` | `public` | `opts`: マウントオプション。`statistics`/`logger`: 組み立てに使う部品。返した`FileSystemHandle`が参照を持ち続けるため、呼び出し側はハンドルより長く残す。`failures`: 解析の失敗の記録先 | `opener_`で対象を開き、レディ待ちの後にイジェクトを抑止し（記録済み範囲を読めなければ`failures`へ`RecordedRange`として記録し、WARNING を出して続ける）、対応フォーマットのボリュームから`MetadataTree`を構築した`FileSystemHandle`。読み書きできるマウントで`TrackSpace`があれば`TrackSpace::free_blocks()`を、そうでなく`has_unknown_free_space()`が真ならドライブから得た空きを、`drive_free_blocks`に入れる（得られなければ WARNING を出して 0） | 対象を開けない、ドライブが Ready にならない（`ReadyWaiter::wait()`の`Error`）、イジェクトを抑止できない（`prevent_medium_removal()`の`Error`）、メディア情報を得られない、`VolumeProbe::probe()`が失敗する（その`Error`。最後以外の候補は探索かツリーの起点の読み出しに失敗すると飛ばすため、最後の候補の探索に失敗したときだけ）、`classify_format()`が`kSupported`以外（`kUnsupportedFormat`。`detail`は`to_string(FormatSupport)`の理由）、ツリーを構築できない（その原因の`Error`）のいずれかで`Error`。`opts.access`が`kReadOnly`でなければ、ツリーの構築の後に`query_write_features()`でドライブに問い合わせ、`refusal_of()`で`FileSystemHandle::is_writable`を決め、記録できなければ`settle_unwritable()`の失敗を返す（「読み書きできるマウント」）。読み書きできるなら、残っていたジャーナルを当てられない・置き場所を使えないときの`settle_journal()`の`Error`も返す。デバイスを開いた後の失敗では`state()`は`kAcquired`のまま (F-04)。抑止の後に失敗しても ALLOW は送らない。デバイスの破棄で fd が閉じられ、カーネルが抑止を外すためである |
| `watch_medium` | `public` | `handle`: `startup()`が返したハンドル。`notifier`: キャッシュを捨てさせる先 | なし（`void`）。`watcher_`を`invalidate_on_change`で起こす | 失敗しない |
| `shutdown` | `public` | `handle`: `startup()`が返したハンドル。`opts`: `eject_on_unmount`を読む。`logger`: 排出の失敗の WARNING の出し先。`flusher`: 書き出し（読み取り専用のマウントでは`nullptr`） | 書き出しに成功したか（`flusher`が無ければ`true`）。最初に`flusher->finish()`で全 dirty データを書き出す（失敗しても先へ進む）。次に`watcher_`に停止を求めて終わるのを待ち、`begin_session("release")`で`allow_medium_removal()`を出し、`opts.eject_on_unmount`なら同じセッションで続けて`eject_medium()`を出してから、セッションを閉じて`kStopped`へ遷移する（F-18）。ALLOW の失敗は見ない（デバイスの破棄で fd が閉じられ、カーネルも抑止を外す）。書き出しが失敗しても ALLOW と排出へ進む。プロセスが終われば dirty データは失われ、抑止を残しても取り戻せないためである（PRD F-18 の順序 1、F-25）。排出は ALLOW の成否によらず試し、失敗は WARNING を出すだけにする。仮想ディスクかどうか・メディア交換を検出したかで手順を分けない（交換を検出した後の排出はドライブへ送られずに`kMediaChanged`になり、WARNING になる）。開いたデバイスの解放は`FileSystemHandle`の破棄が行う | 失敗しない |
| `state` | `public` | なし | 現在の`MountState`（アトミックに読める） | 失敗しない |
| `KernelCacheNotifier::invalidate_inode` | `public pure virtual` | `ino`: キャッシュを捨てさせる inode | なし（`void`）。本番は`main.cpp`の`LibfuseKernelCacheNotifier`が`fuse_lowlevel_notify_inval_inode(session, ino, 0, 0)`を呼ぶ | 失敗しない（libfuse の戻り値は見ない） |
| `identify_ready_media` | `-`（匿名名前空間） | `lock`: デバイスI/Oロック。`waiter`: レディ待ち。`logger`: WARNING記録先 | `begin_session("ready")`で開いた 1 つのセッションで`waiter.wait()`・`prevent_medium_removal()`・`identify_media(session, logger)`を続けて呼んだ結果。返る前にセッションを閉じる | `wait()`か`prevent_medium_removal()`の失敗はその`Error`を返し、後を呼ばない |
| `invalidate_on_change` | `-`（匿名名前空間） | `token`: `watcher_`の停止トークン。`medium`: `lock->medium()`。`source`: ツリー。`notifier`: キャッシュを捨てさせる先 | なし（`void`）。`medium.wait_for_change(token)`が`true`なら、`source.acquire().inodes()`の全 inode を`notifier.invalidate_inode()`へ渡す。デバイス I/O ロックを持たないスレッドで呼ぶ（要求のスレッドから呼ばない理由は functional-design.md「メディア交換の検出」。ロックを保持したまま通知の関数を呼ばないことは development-guidelines.md「並行性」） | 失敗しない |
| `report_unread_recorded_range` | `-`（匿名名前空間） | `error`: 記録済み範囲を読めなかった失敗。`logger`/`failures`: 出力先と記録先 | なし（`void`）。`RecordedRange`・`kContinued`の記録を積み、WARNING の水準が有効なら記録済み範囲無しで続けることを出す | 失敗しない |
| `read_volume` | `-`（匿名名前空間） | `lock`/`range`/`statistics`/`logger`: 部品。`media`: 媒体。`opts`: マウントオプション。`config`: 部品の設定。`failures`: 記録先。`view`: 残っていたジャーナルの使い方（`RecoveryView`。指されているブロックを知らせる`filter`（空きに戻す候補が無ければ`nullptr`）と、変更を当てるか） | `VolumeProbe::probe()`で受け入れたボリュームと、`build_tree()`の結果と、`query_write_features()`の値と、`load_track_space()`のトラックと、`refusal_of()`の理由と、変更を当てるときの`second_names()`（`ReadVolume`）。読み書きできないと決めたら、空き領域とトラックは持たない | `probe()`の失敗、`classify_format()`が`kSupported`以外（`kUnsupportedFormat`）、`build_tree()`の`Error` |
| `read_with_journal` | `-`（匿名名前空間） | `read_volume`と同じ | 残っていたジャーナルを当てて読んだボリュームと、続けて使うジャーナルと、どこからも指されていない候補（`RecoveredVolume`）。`recover_leftover_journal()`の後に`read_volume()`を呼び、記録できるなら`settle_journal()`で使うジャーナルを決める。復旧した中身の表を使って記録できないか読めなければ、表を空にし、`failures`を読む前の記録に戻して、変更を当てないものとしてもう一度`read_volume()`を呼ぶ。記録できなければ`settle_unwritable()`を呼び、ジャーナルは持たない | `read_volume()`・`settle_journal()`・`settle_unwritable()`の`Error` |
| `applies_changes` | `-`（匿名名前空間） | `attempt`: 照合の結果 | 残っていたジャーナルの変更を当てるか。照合が合い、当てられない理由が無く、別のマウントが使っていないとき真 | 失敗しない |
| `settle_unwritable` | `-`（匿名名前空間） | `attempt`: 照合の結果。`volume`: 記録できないと決まったボリューム。`opts`/`lock`/`logger`: 部品 | なし（`Result<void>`）。`-o ro`なら何もしない。`kDefault`なら、理由を INFO に出す | `has_journal_to_apply()`が真なら`disc_not_recovered()`。そうでなく`kReadWrite`なら、記録できない理由（`kReadOnly`） |
| `is_writable` | `-`（匿名名前空間） | `read`: `read_volume()`の結果 | 読めて、記録できると決まったか | 失敗しない |
| `discard_recovered_blocks` | `-`（匿名名前空間） | `lock`: デバイスI/Oロック | 復旧した中身の表に入っているものがあれば、空にして真 | 失敗しない |
| `build_tree` | `-`（匿名名前空間） | `lock`/`range`/`statistics`/`logger`: 部品。`layout`: 受け入れたボリューム。`config`: 部品の設定。`failures`: 記録先。`reads_file_set`: FSD の Domain Identifier と空き領域を読むか（`opts.access`が`kReadOnly`でないとき真）。`filter`: `read_volume`と同じ。読む間だけ`PartitionMapper::set_reference_filter()`で付け、返す前に外す | `TreeBuildPipeline`で組み立てた`DirectoryTreeBuilder`で構築したツリーと、その`PartitionMapper`と、File Set Descriptor（FSD）の Domain Identifier と、空き領域と、`second_names()`（`BuiltTree`）。`reads_file_set`が真のときだけ、`build()`の前に`read_file_set()`で Domain Identifier を、`build()`の後に`read_free_space()`で空き領域を読み、`has_unique_id_mapping()`と`has_named_streams()`と`PartitionMapper::is_using_mirror()`で`TreeWriteFacts`を作る。読めなかった空き領域は`failures`に記録されるので、`check_writable()`が記録できないと判定する。偽ならどちらも読まず、`-o ro`のマウントの I/O を増やさない | 部品を組み立てられない・FSD を読めない・ツリーを構築できなければその`Error` |
| `standard_utc_offset_minutes` | `public`（非メンバ） | なし | `tzset()`の後の`timezone`（UTC から西への秒）から求めた、rurifs プロセスのタイムゾーンの標準時の UTC からの差（分）。夏時間を含まない。`tzset()`は環境変数`TZ`を読み、無ければ`/etc/localtime`を使う（PRD F-31「日時の記録」） | 失敗しない |
| `writer_targets` | `-`（匿名名前空間） | `volume`: 読んだボリューム。`media`: 媒体 | 書き直す構造の位置。トラックがあれば`write_once_targets_of()`、無く空き領域があれば`commit_targets_of()`の結果。データの範囲の先頭は`data_start_block_of()`で求める | トラックも空き領域も無ければ値なし |
| `make_writer` | `-`（匿名名前空間） | `volume`: 読んだボリューム（空き領域とトラックを移し出す）。`targets`: `writer_targets()`の結果。`source`: バージョンの保持者。`lock`/`logger`: 部品。`data_write_mode`: ファイルデータの書き方（`data_write_mode_of()`） | `targets`があれば、それと空き領域と`data_write_mode`と`standard_utc_offset_minutes()`から作った`MetadataCommitter`（トラックがあれば追記型）と、それと LVID の Next UniqueID から作った`TreeWriter`。無ければ、どちらも持たない。`startup()`は、`MetadataCommitter`を作れたときだけ`FileSystemHandle::is_writable`を真にする | 失敗しない |
| `load_track_space` | `-`（匿名名前空間） | `lock`: デバイスI/Oロック。`media`: 媒体。`free_space`: 読んだ空き領域。`logger`: WARNING の出し先。`failures`: 記録先 | `media.has_pseudo_overwrite`が真で`free_space`があれば、`begin_session("track-space")`で開いたセッションの`TrackSpace::load(session, free_space->metadata_last_lba)`の結果。そうでなければ空。返る前にセッションを閉じる | 失敗しない（`load`が失敗すれば`TrackInformation`・`kContinued`で`failures`へ記録し、WARNING の水準が有効なら理由を出して、空を返す。記録があるので`check_writable()`が記録できないと判定する） |
| `has_named_streams` | `-`（匿名名前空間） | `tree`: 構築したツリー | Named Stream を持つノード（`Node::has_named_streams()`）が 1 つでもあれば`true` | 失敗しない |
| `check_writable` | `-`（匿名名前空間） | `layout`/`media`: 受け入れたボリュームと媒体。`file_set_domain`: FSD の Domain Identifier。`tree_facts`: ツリーを読んで分かった材料（`TreeWriteFacts`）。`drive`: ドライブに問い合わせた`WriteFeatures`。`failures`: 記録した解析の失敗。`pending_names`: 変更を当て終えてから判定する 2 つ目の名前の数 | なし（`Result<void>`） | `classify_write_support()`が`kWritable`でなければ、理由を`detail`に入れた`kReadOnly`。`kWritable`でも`failures.total()`が、`tree_facts.is_using_mirror`が真なら 1、偽なら 0 に`pending_names`を足した数と違えば`kReadOnly` |
| `refusal_of` | `-`（匿名名前空間） | `opts`: マウントオプション。ほかは`check_writable()`へ渡すもの | 記録できない理由。記録できるか、`opts.access`が`kReadOnly`なら空 | 失敗しない |
| `query_write_features` | `-`（匿名名前空間） | `opts`: マウントオプション。`lock`: デバイスI/Oロック。`logger`: WARNING の出し先 | `opts.access`が`kReadOnly`なら、ドライブに問い合わせずに`WriteFeatures{}`。そうでなければ`begin_session("write-features")`で開いたセッションで`identify_write_features()`を呼んだ値。返る前にセッションを閉じる | 失敗しない（問い合わせの失敗の扱いは`identify_write_features()`） |
| `data_write_mode_of` | `public`（非メンバ） | `opts`: マウントオプション。`drive`: ドライブに問い合わせた`WriteFeatures`。`media`: 媒体の種別 | `opts.verify_data`が偽で、`media`が BD-R かつ`drive.can_vnr`が真なら`DataWriteMode::kVnr`、`media`が BD-RE かつ`drive.can_stream`が真なら`kStreaming`、そうでなければ`kVerified`（PRD F-36）。BD-R は`can_stream`が真でも Streaming にしない（BD-R のベリファイの省略は VNR で行うため） | 失敗しない |
| `query_drive_free_blocks` | `-`（匿名名前空間） | `lock`: デバイスI/Oロック。`partitions`: 構築したツリーの`PartitionMapper`。`logger`: WARNING の出し先 | `has_unknown_free_space(partitions.entries())`が偽なら、ドライブに問い合わせずに 0。あれば`begin_session("free-blocks")`で開いたセッションで`count_free_blocks()`を呼んだ値。返る前にセッションを閉じる | 失敗しない（`count_free_blocks()`が失敗すれば、WARNING の水準が有効なら失敗の理由を添えた WARNING を出し、0 を返す） |
| `eject_or_warn` | `-`（匿名名前空間） | `session`: `release` のセッション。`logger`: WARNING の出し先 | なし（`void`）。`session.eject_medium()` を出し、失敗して WARNING の水準が有効なら、失敗の理由（`to_string(code)`）を添えた WARNING を出す | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `opener_` | `private` | 対象を開く`DeviceOpener`。利用者向けのプログラムでは実ドライブを開く`ScsiDeviceOpener` |
| `state_` | `private` | 現在の状態。`std::atomic`のため`state()`をロック無しで呼べる |
| `watcher_` | `private` | メディア交換を待つスレッド。`watch_medium()`が起こし、`shutdown()`が止める |

**依存関係**: `DeviceOpener` / `MountOptions` / `Statistics` / `Logger` / `ParseFailureLog` /
`ReadyWaiter` / `SteadyWaitClock`（`startup`の中でのみ） / `FileSystemHandle`（`startup`の戻り値） / `MediumWatch` / `KernelCacheNotifier` / `Flusher`（`shutdown`の引数）

**`startup()` の流れ**:
1. `opener_.open(device_path, /*exclusive=*/true)` を呼ぶ（失敗はここで
   `Result::Error` として即座に返す。`state()` は `kInitial` のまま）
2. `state_` を `kAcquired` へ進め、`DeviceIoLock` を既定の構成で構築する
3. 無名名前空間の関数 `identify_ready_media()` が、1 つの `DeviceSession` で `ReadyWaiter::wait()`
   （[functional-design-device.md](functional-design-device.md)「ReadyWaiter」。`ready_timeout_sec`・`load_medium` を渡す。
   時計は `SteadyWaitClock`）・`prevent_medium_removal()`（イジェクト抑止。F-10）・`identify_media(session, logger)` を
   続けて呼ぶ（失敗はここで `Result::Error` として返す）。抑止はレディ待ちの後に置く。レディ待ちの最中に返る 6/28/00 を、
   メディア交換として扱わずに出し直すためである（functional-design-device.md「DeviceSession」の「メディア交換の検出」）。
   仮想ディスクのときも同じ経路を通る（`ImageOpticalDevice` の TEST UNIT READY と PREVENT ALLOW は GOOD を返す）。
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
   4 と、5 の記録できるかの判定までを、無名名前空間の関数 `read_volume()` が行う。
   `-o ro` でなければ、その前に `recover_leftover_journal()`（「mount_journal」）で残ったジャーナルを照合し、途中のメタデータの上書きのレコードの中身を復旧した中身の表に入れる。
   空きに戻す候補があれば、候補を持つ `ReferenceFilter` を付けて `read_volume()` を呼ぶ。
   表を使って読んだものが記録できないか、読めなければ、表を空にし、`failures` を読む前の記録に戻して、もう一度 `read_volume()` を呼ぶ。
   変更を当てるときは、2 つ以上の名前から参照されるディレクトリの記録を保留し、その名前を `FileSystemHandle::second_names` に入れる。`main()` が変更を戻した後に `start_journal()` が判定する。
   記録できなければ `settle_unwritable()` が、当てるジャーナルが残っていればマウントを失敗させる。
   ここまでを `read_with_journal()` が行う
5. `classify_format() == kSupported` なら無名名前空間の関数 `build_tree()` が
   `TreeBuildPipeline`（[functional-design-udf-tree.md](functional-design-udf-tree.md)
   「TreeBuildPipeline」。`DumpCli::collect_file_tree()` と共有する組み立て）を自分のスタックに置き、
   `TreeBuildConfig`（`metadata_cache_bytes` は `cache_size`）で構築して `wire()` を呼び、組み立てた
   `DirectoryTreeBuilder` の `build()` を呼ぶ。成功すれば、マウント時の一括検証
   （`find_files_referencing_unrecorded()` と `report_files_referencing_unrecorded()`。
   [functional-design-fs.md](functional-design-fs.md)「unrecorded_check」）を行い、`lock->medium().start_watching()` で
   メディアが無いセンスを交換として扱い始めて、`kProbed` へ遷移する。ここで始めるのは、マウントの途中でメディアが無いと
   分かったときに、交換ではなく`kNoMedium`などの理由で失敗させるためである。6/28 は抑止の時点から検出する。
   `wire()` が失敗した場合は `TreeBuildFailure::error` を、
   `build()` が失敗した場合はその `Error` を返す。ツリーを構築した後、一括検証の前に
   `query_write_features()` でドライブが今のディスクへ書けるかと Streaming・VNR の `WRITE(12)` を受け付けるかを問い合わせ（`-o ro` なら問い合わせない）、
   `load_track_space()` で SRM+POW の BD-R のトラックを読み、
   `refusal_of()` で読み書きできるマウントにするかを決める。
   読み書きできるマウントにするときだけ、`make_writer()` が `build_tree()` の読んだ空き領域と `load_track_space()` のトラックと `data_write_mode_of()`（`opts`・ドライブの問い合わせ・媒体の種別）の書き方から `MetadataCommitter` と
   `TreeWriter` を作り、`FileSystemHandle` へ運ぶ。
   一括検証の後、`start_watching()` の前に空きを得る。読み書きできるマウントで `TrackSpace` があればその `free_blocks()` を使う。
   そうでなければ `query_drive_free_blocks()` を呼び、`has_unknown_free_space()` が真なら、
   空きをドライブから得て `FileSystemHandle::drive_free_blocks` へ運ぶ。`main.cpp` はこの値を `FileSystem` の
   構築に渡す（functional-design-fs.md「FileSystem」の設計上の要点）。問い合わせに失敗してもマウントは止めない。
   空きはファイルの読み出しに関係しないためである
6. 返した `Error` は `main.cpp` が `describe_mount_failure()` で表示する (F-04)
7. `main.cpp` は `FileSystemHandle::is_writable` と `new_mount_source()` の取り付け元を `build_fuse_args()` へ渡して FUSE のセッションを作り、その後に `watch_medium()` を呼ぶ。読み書きできるマウントなら、`fuse_daemonize()` の後に `Flusher::start()` で書き出しのスレッドを起こす。`shutdown()` は `Flusher::finish()` で書き出し、待ち受けを止め、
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
| 残っていたジャーナルを当てられず、`-o recovery=partial` が無い（functional-design-journal.md「当てられないとき」） | 当てないまま書くと、残っていた変更を失う (F-30) |
| 当てるジャーナルが残っていて、復旧しても記録できない（`-o ro` を除く。`-o recovery=partial` でも同じ） | 読み取り専用でマウントすると、残っていた変更が戻っていないことに利用者が気づけない (F-30) |
| 読み書きできるマウントで、ジャーナルの置き場所がほかのユーザーの所有である | ジャーナルを消されたり置き換えられたりしうる (F-30) |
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

**読み書きできるマウント**:

マウントのしかたは、指定（`MountOptions::access`）と、rurifs が記録できるかで決める。読み書きできるマウントでは、`write`・`setattr`・`fallocate`・`setxattr`・`removexattr` と、名前空間の操作（F-32）を受け付ける。
デバイスファイル・FIFO・ソケットの作成（`mknod`）には `EROFS` を返す（「FuseAdapter」）。

| 指定 | 記録できるディスク | 記録できないディスク |
|---|---|---|
| なし（`kDefault`） | 読み書きできるマウント | 理由を INFO に出し、読み取り専用のマウントにする |
| `-o rw`（`kReadWrite`） | 読み書きできるマウント | 理由を`detail`に入れた`kReadOnly`でマウントを失敗させる |
| `-o ro`（`kReadOnly`） | 読み取り専用のマウント。記録できるかを判定しない | 同じ |

記録できないディスクに当てるジャーナルが残っていれば、`-o ro` のほかは`kDiscNotRecovered`でマウントを失敗させる（functional-design-journal.md「当てられないとき」）。

指定なしで記録できないディスクを読み取り専用にするのは、BD-ROM など記録できないディスクを、`-o ro` を付けずに読めるようにするためである。
上の「マウントできない条件」の表に当たるディスク（未フォーマット・非対応の形式など）は、どの指定でも同じ`Error`でマウントを失敗させる。

次のどれかに当たるディスクは記録できない（`check_writable()`）。

| 記録できない条件 | 理由 |
|---|---|
| BD-R で、Disc Status が Finalized（`kFinalizedDisc`） | Finalize された BD-R には追記できない。BD-RE では見ない（functional-design-udf.md「classify_format (F-04) / classify_write_support」） |
| BD-RE でも、SRM+POW の BD-R（`MediaInfo::has_pseudo_overwrite`）でもない（`kUnsupportedWriteMedium`） | rurifs が記録する媒体はこの 2 つである。POW 機能の問い合わせに失敗した BD-R SRM と RRM は記録できないとする |
| ドライブの BD Write Feature が Current でない（`kDriveCannotWrite`。問い合わせに失敗したときを含む） | ドライブがそのディスクへ書けない。読み出し専用のドライブにも、BD-RE の Current Profile を返すものがある |
| LVD か FSD の Domain Flags に Hard Write-Protect か Soft Write-Protect が立っている（`kWriteProtected`） | UDF は、どちらかに立っていればファイルセットを書き込み禁止として扱う |
| LVID が無い。または Integrity Type が Close でなく、rurifs が Open にしたもの（LVID の Implementation Identifier が`*rurifs`）でもない（`kIntegrityNotClosed`） | UDF は、空き領域の構造が正しいことを LVID が Close のときだけ保証する。食い違ったまま書くと、使っているブロックを空きとして割り当てうる。rurifs はマウントの最初の記録で LVID を Open にし、アンマウントで Close にする。異常終了すると Open のまま残るが、rurifs の記録の順序では、参照されているブロックが Space Bitmap の上で必ず使用中になっている（functional-design-disc-layout.md「記録が進んだときの扱い」→「BD-RE」）ので、記録を続けられる。BD-R は空き領域をディスクに記録せずドライブから得るので、Open のまま残っても割り当てを誤らない |
| Minimum UDF Write Revision が、BD-RE は 2.50、BD-R は 2.60 を超える（`kNewerWriteRevision`） | rurifs が記録する版より新しい構造を正しく変えられない |
| LVID の Number of Partitions が partition map の数より少ないか、Implementation Use が 46 バイトより短い（`kIntegrityNotUpdatable`） | マウントの最初の記録とアンマウントで LVID の Implementation Use を書き直し、アンマウントでは Free Space Table も書き直すので、それらの欄を持たない LVID は書き直せず、書き出しがすべて失敗する |
| BD-RE で、Access Type が 4 でない partition がある・Physical Partition に Unallocated Space Bitmap が無いか Unallocated Space Table がある・Metadata Partition に Metadata Bitmap File が無い（`kNotOverwritable`・`kNoUnallocatedSpaceBitmap`・`kNoMetadataBitmap`） | rurifs が空き領域の管理に使う構造（Unallocated Space Bitmap と Metadata Bitmap File）を持たない。作ったソフトでは分けない |
| BD-R で、Access Type が 0 でない partition がある・Unallocated Space Bitmap か Unallocated Space Table か Metadata Bitmap File がある（`kNotOverwritable`・`kUnmaintainedSpaceStructure`） | rurifs は BD-R の空きをドライブのトラックから得て、これらを更新しない。持つディスクに記録すると、古い内容のまま残る。作ったソフトでは分けない |
| Metadata Partition Map の Duplicate Metadata Flag が立っている（`kDuplicatedMetadata`） | Metadata Mirror File が別の複製を持つ。rurifs は、Metadata File と Mirror が同じ領域を指す配置にだけ記録する |
| System Stream Directory に Unique ID Mapping Data Stream がある（`kUniqueIdMapping`） | このストリームは UniqueID から File Entry の位置を引く表で、File Entry を書き直すと古くなる。rurifs は保守しない |
| Named Stream を持つファイル・ディレクトリがある（`kNamedStreams`） | Stream Directory は親を指す File Identifier Descriptor で持ち主の File Entry の位置を持ち、File Entry を書き直すと古くなる。rurifs は Named Stream を解釈しない |
| マウントの途中で、Mirror File へ切り替えた記録（`PartitionMapper::resolve_metadata()`が 1 件だけ入れる）のほかに解析の失敗を記録した（`ParseFailureLog::total()` が、`TreeWriteFacts::is_using_mirror` が真なら 1、偽なら 0 と違う。ジャーナルの変更を当てるマウントでは、2 つ以上の名前から参照されるディレクトリの記録を数えず、変更を戻した後に `start_journal()` が判定する。記録する条件は functional-design-error-handling.md「解析の失敗の記録」） | 空き領域を読めなければ、使っているブロックを空きとして割り当てうる。RAM 上のツリーはディスクの一部を飛ばしている。飛ばしたエントリを持つディレクトリを書き戻すと、飛ばした内容をディスクから消しうる。破損の種類ごとに選ばず、1 件でもあれば記録できないとする。Mirror File へ切り替えた記録を除くのは、Mirror File の対応に無い領域に使っている File Entry があれば、ツリーの構築でそこを読めず別の失敗が記録されるので、切り替えだけなら書き戻して消えるものは無い。読めなかった Metadata File の Extended File Entry は、最初の記録で Mirror File から作り直す（functional-design-udf-tree.md「MetadataCommitter」） |

```mermaid
flowchart TD
    Start([rurifs 起動]) --> Opt{マウントオプションを<br/>解析できたか}
    Opt -- いいえ --> E0[["エラー"]]
    Opt -- はい --> Open{対象を開けたか}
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
    Walk --> RO{-o ro か}
    RO -- はい --> Free
    RO -- いいえ --> ReadFree[Unallocated Space Bitmap・Metadata Bitmap File（Access Type 0 なら読まず追記型の空き領域にする）・System Stream Directory を読む<br/>読めなければ解析の失敗として記録する<br/>ドライブに BD Write Feature と Real Time Streaming Feature を問い合わせる]
    ReadFree --> Tracks[SRM+POW の BD-R ならトラックを読む<br/>読めなければ解析の失敗として記録する]
    Tracks --> Writable{記録できるか<br/>classify_write_support（ドライブが書けるかを含む）・<br/>Mirror File へ切り替えた記録を除いた解析の失敗の有無<br/>（変更を当てるなら、2 つ以上の名前から参照されるディレクトリは後で判定する）}
    Writable -- はい --> Free
    Writable -- いいえ --> Left{当てるジャーナルが<br/>残っているか}
    Left -- はい --> E11[["エラー: kDiscNotRecovered"]]
    Left -- いいえ --> RW{-o rw か}
    RW -- はい --> E10[["エラー: kReadOnly"]]
    RW -- いいえ --> Info[理由を INFO に出し、読み取り専用にする] --> Free[読み書きできる BD-R は TrackSpace の空きを使う<br/>それ以外は Metadata Partition 以外に空きが不明な partition があれば<br/>ドライブのトラックの Free Blocks を足して空きを得る<br/>失敗は WARNING を出して空きを 0 として続ける]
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

    Probed --> Stopped : fusermount3 -u・rurifs-umount / SIGTERM・SIGINT・SIGHUP → shutdown()（書き出し → 待ち受けの停止 → ALLOW → eject_on_unmount なら排出）

    Stopped --> [*] : FileSystemHandle の破棄で close
```

**メディア交換の後**: `Probed` のまま、`MediumWatch::has_changed()` が真になる。内容を返す要求は `EIO` になり
（`FuseAdapter`）、デバイスへのコマンドも送られない（`DeviceSession`）。マウント自体は生存し、
アンマウントは正常に完了する。

## UnmountEndpoint

**説明**: `rurifs-umount`が記録の結果を受け取るための接続口（F-37）。マウントごとに 1 つ開く。コマンドの側は [functional-design-umount.md](functional-design-umount.md) にある。

**責務**: つながった相手を受け、後始末がすべて終わった後に結果を送る。

**インターフェース**:
```cpp
class UnmountEndpoint {
 public:
  explicit UnmountEndpoint(SocketCalls& calls) noexcept;
  ~UnmountEndpoint();
  UnmountEndpoint(const UnmountEndpoint&) = delete;
  UnmountEndpoint& operator=(const UnmountEndpoint&) = delete;

  [[nodiscard]] Result<void> open(std::string_view source);
  void stop_accepting();
  void set_outcome(UnmountOutcome outcome) noexcept;

 private:
  SocketCalls& calls_;
  std::optional<ScopedFd> listener_;
  std::vector<ScopedFd> waiters_;
  std::optional<UnmountOutcome> outcome_;
};

void open_unmount_endpoint(UnmountEndpoint& endpoint, std::string_view source, Logger& logger);

[[nodiscard]] UnmountOutcome unmount_outcome_of(int loop_result, bool has_medium_changed,
                                                bool is_flushed) noexcept;
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `UnmountEndpoint()`（コンストラクタ） | `public explicit` | `calls`: 呼ぶシステムコール | - | - |
| `~UnmountEndpoint()` | `public` | なし | `outcome_`があれば、受けた接続のすべてへ`message_of()`の文を送る。その後に閉じる | 送れなくても無視する（相手が待つのをやめている） |
| `open` | `public` | `source`: 自分のマウントの取り付け元 | なし（`Result<void>`）。ソケットを作り、`unmount_endpoint_name()`の名前を付け、待ち受ける | 作れない・名前を付けられない・待ち受けられないなら`kHostIo` |
| `stop_accepting` | `public` | なし | なし（`void`）。待っている接続をすべて受け、接続口を閉じる。開いていなければ何もしない | 失敗しない |
| `set_outcome` | `public` | `outcome`: アンマウントの結果 | なし（`void`）。送るのはデストラクタ | 失敗しない |
| `open_unmount_endpoint` | `public`（非メンバ） | `endpoint`: 接続口。`source`: 自分のマウントの取り付け元。`logger`: 出力先 | なし（`void`）。`open()`する | 開けなければ WARNING を出す。マウントは続ける。読み書きには影響せず、`rurifs-umount`が使えないだけのためである |
| `unmount_outcome_of` | `public`（非メンバ） | `loop_result`: セッションループの戻り値。`has_medium_changed`: メディア交換を検出したか。`is_flushed`: 書き出しに成功したか | 書き出しの失敗なら`kNotFlushed`、メディア交換なら`kMediumChanged`、`loop_result`が負なら`kSessionFailed`、どれでもなければ`kSucceeded`。重なれば、先に書いたものを返す | 失敗しない |
| `host_failure` | `-`（匿名名前空間） | `detail`: 説明 | `kHostIo`の`Error` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `calls_` | `private` | 呼ぶシステムコール |
| `listener_` | `private` | 待ち受けるソケット。開いている間だけ持つ |
| `waiters_` | `private` | 受けた接続。結果を待っている |
| `outcome_` | `private` | 送る結果。決まるまで無い |

**依存関係**: `SocketCalls` / `ScopedFd` / `unmount_report`（共通基盤） / `Logger`

**設計上の要点**:
- **スレッドを作らない**。つなぐ側は受け入れを待たずに進めるので、接続はセッションループの間は待たせておき、ループを抜けた後に`main()`がまとめて受ける。受ける前に rurifs が落ちれば、つないだ側の受信が失敗する
- **結果は、ドライブとジャーナルを放した後に送る**。受け取った利用者がすぐにディスクを取り出すか、マウントし直せるようにするためである。`main()`は`UnmountEndpoint`を`FileSystemHandle`より前に宣言し、局所変数が宣言と逆の順に壊れることを使う
- **接続口は、セッションループを抜けた直後に閉じる**。マウントはもう無いので、後から来る相手はいないためである
- **接続口の名前は、マウントの取り付け元から作る**。取り付け元は`new_mount_source()`でマウントごとに作り、`build_fuse_args()`で`fsname`として渡すので、`/proc/self/mountinfo`から`rurifs-umount`にも見える。`df`や`findmnt`の取り付け元の欄にも、この名前が出る
- **待ち受けは`fuse_daemonize()`の後に始める**。相手に見えるプロセスは`listen_on()`を呼んだものなので、fork の前に始めると、終わった親のプロセスが見えるためである
- つないだ者のユーザーを調べず、誰にでも結果を送る。送るのは結果の文だけで、ディスクの内容を含まないためである

## mount_journal（`mount_journal.hpp`）

**説明**: マウントで、残っていたジャーナルを当て、続けて使うジャーナルを決めて始める関数（functional-design-journal.md「当て方」）。`MountLifecycle::startup()`と`main()`が呼ぶ。

**インターフェース**:
```cpp
// 置き場所を用意したジャーナルと、残っていたものを当てた結果
struct PreparedJournal {
  std::unique_ptr<FileCalls> calls;
  std::unique_ptr<JournalStore> store;
  std::optional<JournalKey> key;
  RecoveryResult recovered;
};

// ボリュームを読む前に行った照合の結果
struct JournalAttempt {
  std::optional<PreparedJournal> journal;   // 残っていたジャーナルを開いたとき
  std::optional<MetadataEntries> entries;   // partition の参照番号を使う
  std::optional<Error> failure;             // 当てられない理由
  bool is_used_elsewhere = false;           // 別のマウントが使っている
};

[[nodiscard]] JournalAttempt recover_leftover_journal(std::unique_ptr<FileCalls> calls,
                                                      DeviceIoLock& lock, const MediaInfo& media,
                                                      const RecordedRangeMap& range,
                                                      const MountOptions& opts, Logger& logger);
[[nodiscard]] Result<std::optional<PreparedJournal>> settle_journal(
    JournalAttempt attempt, DeviceIoLock& lock, const MountOptions& opts,
    const VolumeLayout& layout, bool is_using_mirror, Logger& logger);
[[nodiscard]] bool has_journal_to_apply(const JournalAttempt& attempt, const MountOptions& opts,
                                        DeviceIoLock& lock, const VolumeLayout& layout,
                                        bool is_using_mirror, Logger& logger);
void warn_leftover_journal(const MountOptions& opts, DeviceIoLock& lock, const VolumeLayout& layout,
                           bool is_using_mirror, Logger& logger);
void attach_journal_to(FileSystemHandle& handle, PreparedJournal prepared,
                       const BlockCandidates& unreferenced, std::uint32_t integrity_type,
                       Logger& logger);
[[nodiscard]] Result<void> start_journal(FileSystemHandle& handle, const ReplayOutcome& replayed,
                                         const MountOptions& opts, Logger& logger);
[[nodiscard]] Error journal_not_applied(const std::string& directory, const std::string& reason);
[[nodiscard]] Error disc_not_recovered(const std::string& directory, const std::string& reason);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `recover_leftover_journal` | `public` | `calls`: ホストのファイル操作。`lock`: デバイスI/Oロック。`media`/`range`: 媒体と記録済み範囲。`opts`: マウントオプション。`logger`: 出力先 | `journal_dir`が空か、置き場所にジャーナルが 1 つも無ければ空の結果。あれば、ボリューム構造だけを読み（`probe_structures()`）、識別鍵を読み（`leftover_key()`）、その識別鍵のジャーナルがあれば、置き場所を確かめ（`prepare_root()`）、BD-R では記録済みのブロックの数を問い合わせて、`recover_journal()`を呼ぶ。当てるなら、`images`を復旧した中身の表へ移す（`JournalAttempt`には残らない）。ジャーナルの名前も中身も変えない | 失敗は`failure`に入れる（置き場所がほかのユーザーの所有なら`kPermissionDenied`、ほかは`kJournalNotApplied`）。別のマウントが使っていれば`is_used_elsewhere`を真にする |
| `settle_journal` | `public` | `attempt`: 照合の結果。`layout`/`is_using_mirror`: 読んだボリューム。ほかは同上。記録できると決まった後に呼ぶ | 続けて使うジャーナル。当てたジャーナルがあればそれ。当てられず、`opts.recovers_partially`なら、理由を WARNING に出し、`JournalStore::reject()`して`prepare_new_journal()`。ディスクが書き換えられていたら`reject()`して`prepare_new_journal()`（名前を変えられなければ WARNING を出して値なし）。別のマウントが使っていれば WARNING を出して値なし。残っていなければ`prepare_new_journal()` | 当てられず`opts.recovers_partially`が偽なら、その理由。真でも`reject()`できなければ`kJournalNotApplied`。`prepare_new_journal()`の`Error` |
| `has_journal_to_apply` | `public` | `attempt`: 照合の結果。ほかは同上 | 当てるジャーナルが残っているか。照合したジャーナルがあれば、拒んだものと別のマウントが使っているもののほかは真（当てられないものを含む）。無ければ`has_leftover_journal()` | 失敗しない |
| `warn_leftover_journal` | `public` | `opts`/`lock`/`layout`/`is_using_mirror`/`logger`: 同上 | なし（`void`）。読み書きできないマウントで、`has_leftover_journal()`が真なら WARNING を出す | 失敗しない |
| `attach_journal_to` | `public` | `handle`: 組み立て中のハンドル（`MetadataCommitter`と`TreeWriter`を持つ）。`prepared`: `settle_journal()`の結果。`unreferenced`: どこからも指されていない候補。`integrity_type`: 読んだ LVID の種類。`logger`: 出力先 | なし（`void`）。`Journal`を作り（ディスクの状態は、当てたものがあれば`disc_state`、無ければ`capture_disc_state()`）、`MetadataCommitter::set_observer()`でつなぎ、`handle`の`file_calls`・`journal_store`・`journal`・`replay`・`journal_key`・`continues_journal`・`next_sequence`を入れる。残っていたジャーナルがあって LVID が Open なら、`MetadataCommitter::reclaim()`で候補を空きに戻し、その後に`expect_close(TreeWriter::integrity_values())`を呼ぶ（Close に入れる空きの数を、空きに戻した後の空き領域から求めるため。functional-design-journal.md「LVID を閉じる」） | 失敗しない |
| `start_journal` | `public` | `handle`: ハンドル。`replayed`: 変更を戻した結果。`opts`/`logger`: 同上。変更を戻し終えてから呼ぶ | なし（`Result<void>`）。`replayed.second_names`が残っていれば、`opts.recovers_partially`でも失敗する。識別鍵が無ければ何もしない。戻せなかったレコードがあれば、`JournalStore::keep_copy()`で残す。`Journal::start()`で始め、失敗したら WARNING を出してジャーナルを使わない動作で続ける。途中で戻すのをやめていれば`Journal::stop_after_partial_replay()`を呼ぶ | 戻せなかったレコードがあり、`opts.recovers_partially`が偽か、`keep_copy()`が失敗したら`kJournalNotApplied`。`replayed.second_names`が残っていれば`kDiscNotRecovered` |
| `journal_not_applied` | `public` | `directory`: ジャーナルの置き場所。`reason`: 理由 | 2 つを`detail`に入れた`kJournalNotApplied`の`Error` | 失敗しない |
| `disc_not_recovered` | `public` | 同上 | 2 つを`detail`に入れた`kDiscNotRecovered`の`Error` | 失敗しない |
| `has_leftover_journal` | `-`（匿名名前空間） | `opts`/`lock`/`layout`/`is_using_mirror`/`logger`: 同上 | 読んだ側の File Entry の識別鍵を読めて、そのジャーナルが置き場所に残っているか | 失敗しない（読めなければ偽） |
| `recover_into_table` | `-`（匿名名前空間） | `journal`/`key`: 残っているジャーナル。`directory`: 置き場所。`session`/`media`/`entries`/`logger`: 同上 | `recover_journal()`の結果。その`images`を復旧した中身の表へ移し、結果には残さない | 置き場所を使えない・記録済みのブロックの数を得られない・`recover_journal()`の失敗 |
| `journal_at` | `-`（匿名名前空間） | `calls`/`opts`/`logger`: 同上 | `JournalStore`を作った`PreparedJournal`。ホストには触らない | 失敗しない |
| `set_aside` | `-`（匿名名前空間） | `journal`: 当てられなかったジャーナル。`failure`: 理由。`directory`: 置き場所 | なし（`Result<void>`）。`JournalStore::reject()`で名前を変え、理由と新しい名前を WARNING に出す | 名前を変えられなければ`kJournalNotApplied` |
| `probe_structures` | `-`（匿名名前空間） | `lock`/`media`/`range`: 同上 | 何でも受け入れる`VolumeAcceptance`（`AcceptAnyVolume`）で`VolumeProbe::probe()`した`VolumeLayout`。ログと解析の失敗は捨てる（後の読み込みがもう一度出す） | `probe()`の`Error` |
| `leftover_key` | `-`（匿名名前空間） | `session`: 読むセッション。`entries`: File Entry の位置 | Metadata File の識別鍵。読めなければ Mirror の識別鍵 | どちらも読めなければ値なし |
| `recorded_blocks_of` | `-`（匿名名前空間） | `session`: 問い合わせるセッション。`media`: 媒体。`entries`: File Entry の位置 | SRM+POW の BD-R なら`TrackSpace::load()`の`recorded_blocks()`。ほかは値なし | `load()`の`Error` |
| `prepare_new_journal` | `-`（匿名名前空間） | `lock`/`opts`/`layout`/`is_using_mirror`/`logger`: 同上 | 置き場所と識別鍵を用意したジャーナル（識別鍵が無ければ`key`が無い）。`journal_dir`が空・識別鍵を読めない・置き場所を使えないときは WARNING を出して値なし | 置き場所がほかのユーザーの所有（`kPermissionDenied`）。照合していないジャーナルが残っていれば`kJournalNotApplied` |

**依存関係**: `JournalStore` / `Journal` / `recover_journal()` / `ReplayOutcome`（ファイルシステムレイヤー） / `VolumeProbe` / `journal_key` / `MetadataCommitter` / `TrackSpace`（UDF レイヤー） / `DeviceIoLock` / `MountOptions` / `Logger` / `FileSystemHandle`

**設計上の要点**:
- **ジャーナルの名前を変えるのは、記録できると決まった後だけである**（`settle_journal()`）。読み取り専用のマウントでは、ジャーナルを変えないためである（PRD F-30）
- **変更を戻し終えてから`Journal::start()`する**（`start_journal()`）。戻せずにマウントを失敗させるときに、ジャーナルの中身も変えないためである
- **2 つ目の名前が残っているかを、ほかの理由より先に見る**（`start_journal()`）。残っていれば`-o recovery=partial`でも記録できないので、それを案内する`kJournalNotApplied`を返さないためである
- 置き場所にジャーナルが 1 つも無ければ、ボリューム構造を先に読まない。正常にアンマウントしたディスクのマウントの時間を変えないためである

## 非メンバ関数: describe_mount_failure (`fuse/mount_diagnostics.hpp`)

**説明**: マウントの組み立て（`MountLifecycle::startup()`と、`main()`の`set_up_journal()`）が返した`Error`を、利用者向けの診断
メッセージへ変換する。`main.cpp`が起動失敗時の標準エラー出力に使う。

```cpp
[[nodiscard]] std::string describe_mount_failure(const Error& error);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `describe_mount_failure` | `public`（非メンバ関数） | `error`: マウントの組み立てが返した`Error` | 利用者向けの診断メッセージ。`guidance_for`の案内がある種別では、案内を加えた 2 行になる | 全域関数であり失敗しない |
| `guidance_for` | `-`（匿名名前空間） | `code`: 失敗の種別 | `functional-design-error-handling.md`「マウント失敗時の分類」の表にある種別なら、その案内の 1 行。それ以外と列挙に無い値は空文字列 | 失敗しない |

**依存関係**: `Error`（`functional-design-error-handling.md`）

**設計上の要点**:
- **残っていたジャーナルの照合は、ボリュームを読む前に行う**。メタデータの上書きの途中で止まった場所はディスクから読めないことがあり、復旧した中身の表を入れてからでないと、記録できるかを正しく判定できないためである（functional-design-journal.md「当て方」）。置き場所にジャーナルが 1 つも無ければ、先に読むボリューム構造の分の I/O を省く
- **当てずに読むと記録できるディスクが、当てて読むと記録できないときは、当てられないとする**（`kJournalNotApplied`）。当てないまま書くと、残っていた変更を失うためである
- `guidance_for`の`switch`に`default`を書かない。`ErrorCode`を足したときに、ここへの反映漏れをコンパイラの警告で検知するためである（`to_errno`と同じ書き方）
- `kInvalidOption`は案内を持たない。オプション解析の失敗は`main.cpp`が`describe_mount_failure`を通さずに`detail`と`--help`の全文を出すためである

---

