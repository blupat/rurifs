# 機能設計書: `rurifs-umount`

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、記録の終わりまで待つアンマウントのコマンド `rurifs-umount`（F-37）のコマンドラインとクラスを定める。

親文書との境界は次のとおり:

- **本書に書く**: `rurifs-umount` のコマンドライン・流れと、そのコマンドにしか現れないクラス
- **[functional-design-fuse.md](functional-design-fuse.md)「UnmountEndpoint」にある**: `rurifs` の側の接続口
- **[functional-design-common.md](functional-design-common.md)にある**: 両方が使う部品（`mount_table`・`unmount_report`・`SocketCalls`・`ScopedFd`）

## コマンドライン

```
rurifs-umount <mountpoint>
rurifs-umount -h | --help | -V | --version
```

| オプション | 意味 |
|---|---|
| `-h` / `--help` | 使い方を標準出力へ出す |
| `-V` / `--version` | 版を標準出力へ出す |

| 終了ステータス | 意味 |
|---|---|
| 0 | アンマウントし、記録がすべて終わった。または `--help`・`--version` |
| 1 | アンマウントしていない。引数の誤り、rurifs のマウントでない、rurifs につなげない、使用中など |
| 2 | アンマウントしたが、記録に失敗したか、記録の成功を確かめられない。同じマウントが別の場所に残っている場合を含む |

待っていることと成功は標準出力へ、失敗の理由は標準エラー出力へ出す。文面は英語で、ベストエフォートとする。

## 流れ

```mermaid
sequenceDiagram
    actor User as 利用者
    participant C as rurifs-umount
    participant F as fusermount3
    participant D as rurifs (main のスレッド)
    Note over D: マウントの後に接続口を開いてある
    User->>C: rurifs-umount ~/bd
    C->>C: マウントの一覧から ~/bd の取り付け元とユーザーを得る
    C->>D: 接続口につなぐ
    C->>C: 相手のユーザーを確かめ、相手のプロセスの pidfd を開く
    C->>F: fusermount3 -u ~/bd
    alt 外せない
        F-->>C: 失敗（理由は fusermount3 が表示する）
        C-->>User: 1。マウントは残る
    else 外れた
        C->>C: マウントの一覧を読み直す
        alt 同じマウントが別の場所にある
            C-->>User: 場所を表示して 2。SIGTERM は送らない
        else 無い
            C->>User: 待っていることを表示する
            C->>D: SIGTERM
            D->>D: セッションループを抜け、つながった相手を受けて接続口を閉じる
            D->>D: 書き出し・ALLOW・ジャーナルの削除の後、ドライブを放す
            D-->>C: 結果の文
            C-->>User: 成功なら 0、失敗なら理由を表示して 2
        end
    end
```

- **アンマウントの前につなぐ**。外れた後は、マウントの一覧から取り付け元を引けないためである
- **SIGTERM は、アンマウントが成功した後にだけ送る**。使用中で外せないときに送ると、使っている人がいるのに rurifs が終わるためである。送るのは、カーネルがアンマウントを rurifs に知らせるのが遅れても、記録を始めさせるためである。NFS で共有した後のアンマウントでは、マウントが外れてからプロセスが終わるまで 6 分以上かかったことがある
- **同じマウントが別の場所に残っていれば（bind マウント）送らない**。残りの場所を外すまで rurifs は動き続けるので、記録の成功を確かめられないとして 2 で終わる。残りの場所も、それぞれ `rurifs-umount` で外す
- **ほかのマウント名前空間（コンテナなど）だけに残っている場所は分からず、SIGTERM を送る**。NFS で共有した後の遅れと見分けられないためである。記録は行われるので内容は失われないが、その場所からは使えなくなる。`--help` に書く
- **待つ時間に上限を設けない**。記録にかかる時間は dirty の量とドライブで決まり、rurifs が途中で落ちれば接続が切れて分かるためである。待つのをやめても（Ctrl-C）、rurifs は記録を続ける

## クラス図

```mermaid
classDiagram
    class UmountCli {
        -SocketCalls& sockets_
        -UmountCalls& calls_
        +parse(argc: int, argv: char**)$ Result~ParsedUmountCommand~
        +write_usage(out: ostream)$ void
        +write_version(out: ostream)$ void
        +run(mountpoint: string, out: ostream, err: ostream) int
        -find_mount(path: string) Result~MountEntry~
        -connect_to(mount: MountEntry) Result~ScopedFd~
        -open_peer(connection: ScopedFd, mount: MountEntry) Result~ScopedFd~
        -is_mounted_elsewhere(mount: MountEntry, err: ostream) bool
        -wait_for_outcome(connection: ScopedFd, out: ostream, err: ostream) int
    }
    class ParsedUmountCommand {
        +string mountpoint
        +bool help_requested
        +bool version_requested
    }
    class UmountCalls {
        <<interface>>
        +canonical_path(path: string) Result~string~
        +mount_table() vector~MountEntry~
        +unmount(mountpoint: string) Result~void~
        +open_process(pid: int) int
        +ask_to_finish(process_fd: int) void
    }
    class PosixUmountCalls {
        -string program_
    }
    class SocketCalls {
        <<interface>>
    }
    class ScopedFd
    class MountEntry

    UmountCli --> SocketCalls
    UmountCli --> UmountCalls
    UmountCli ..> ParsedUmountCommand
    UmountCli ..> ScopedFd
    UmountCli ..> MountEntry
    UmountCalls ..> MountEntry
    PosixUmountCalls ..|> UmountCalls
```

## UmountCli

**説明**: `rurifs-umount`のフロントエンド。引数を解析し、「流れ」のとおりにアンマウントして結果を待つ。光ディスクにも下位のレイヤーにも触らないので、構成の起点ではない。

**責務**: 指定したマウントの rurifs を見つけ、アンマウントし、記録の結果を終了ステータスと表示で伝える。

**インターフェース**:
```cpp
inline constexpr int kUmountExitSuccess = 0;
inline constexpr int kUmountExitNotUnmounted = 1;
inline constexpr int kUmountExitUnconfirmed = 2;

struct ParsedUmountCommand {
  std::string mountpoint;
  bool help_requested = false;
  bool version_requested = false;
};

class UmountCli {
 public:
  static constexpr int kConnectAttempts = 20;

  UmountCli(SocketCalls& sockets, UmountCalls& calls) noexcept;

  [[nodiscard]] static Result<ParsedUmountCommand> parse(int argc, const char* const* argv);
  static void write_usage(std::ostream& out);
  static void write_version(std::ostream& out);

  [[nodiscard]] int run(const std::string& mountpoint, std::ostream& out, std::ostream& err);

 private:
  [[nodiscard]] Result<MountEntry> find_mount(const std::string& path);
  [[nodiscard]] Result<ScopedFd> connect_to(const MountEntry& mount);
  [[nodiscard]] Result<ScopedFd> open_peer(const ScopedFd& connection, const MountEntry& mount);
  [[nodiscard]] bool is_mounted_elsewhere(const MountEntry& mount, std::ostream& err);
  [[nodiscard]] int wait_for_outcome(const ScopedFd& connection, std::ostream& out,
                                     std::ostream& err);

  SocketCalls& sockets_;
  UmountCalls& calls_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `UmountCli()`（コンストラクタ） | `public` | `sockets`/`calls`: 呼ぶシステムコール | - | - |
| `parse` | `public static` | `argc`/`argv`: コマンドライン | 解析の結果。`--help`・`--version`があれば、そこで解析を終える | 未知のオプション、マウント先が無い、2 つ以上なら`kInvalidOption` |
| `write_usage` / `write_version` | `public static` | `out`: 出力先 | なし（`void`） | 失敗しない |
| `run` | `public` | `mountpoint`: 利用者が指定したマウント先。`out`/`err`: 出力先 | 終了ステータス。「流れ」のとおりに行う。`ask_to_finish()`の成否は見ない。既に終わっていれば結果が届き、送れなくても、rurifs はカーネルからの知らせで終わるためである | 理由を`err`へ書き、アンマウントの前なら`kUmountExitNotUnmounted`、後なら`kUmountExitUnconfirmed` |
| `find_mount` | `private` | `path`: 利用者が指定したマウント先 | 絶対パスにして`mount_at()`で探したマウント | パスを解決できない、マウントされていない、`user_id`が無い（FUSE でない）なら`kNotFound` |
| `connect_to` | `private` | `mount`: 対象 | 接続口（`unmount_endpoint_name()`）につないだソケット。`ECONNREFUSED`なら、`kConnectAttempts`回まで`wait_briefly()`をはさんでつなぎ直す。rurifs は、マウントが見えるようになった後に接続口を開くためである | ソケットを作れない、つなげないなら`kHostIo`（`fusermount3 -u`を使う案内を付ける） |
| `open_peer` | `private` | `connection`: つないだソケット。`mount`: 対象 | 相手のプロセスの pidfd。相手のユーザーが`mount.user_id`と同じことを確かめてから開く。接続口の名前は、ほかのユーザーのプロセスも付けられるためである | 相手を調べられない・開けないなら`kHostIo`、ユーザーが違えば`kPermissionDenied` |
| `is_mounted_elsewhere` | `private` | `mount`: 外したマウント。`err`: 出力先 | マウントの一覧に同じ取り付け元が残っていれば、その場所をすべて`err`へ書いて真 | 失敗しない |
| `wait_for_outcome` | `private` | `connection`: つないだソケット。`out`/`err`: 出力先 | 受けた文が`message_of(UnmountOutcome::kSucceeded)`なら`kUmountExitSuccess` | ほかの文ならそれを、受け取れなければ成功を確かめられなかったことを`err`へ書いて`kUmountExitUnconfirmed` |
| `failure` | `-`（匿名名前空間） | `code`/`detail`: 種別と説明 | `Error` | 失敗しない |
| `report` | `-`（匿名名前空間） | `err`: 出力先。`error`: 失敗 | なし（`void`）。コマンドの名前を付けて`detail`を 1 行で書く | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `ParsedUmountCommand::mountpoint` / `help_requested` / `version_requested` | `public` | 解析の結果 |
| `kConnectAttempts` | `public` | つなぐ回数の上限。`wait_briefly()`の 50 ミリ秒と合わせて約 1 秒 |
| `sockets_` / `calls_` | `private` | コンストラクタで受けた依存 |
| `kMessageBytes` | `-`（匿名名前空間） | 結果の文を受けるバッファの大きさ。256 |

**依存関係**: `SocketCalls` / `UmountCalls` / `ScopedFd` / `MountEntry` / `unmount_report`

## UmountCalls

**説明**: `rurifs-umount`だけが使うシステムコールの抽象と、その実装。テストが、外せないとき・別の場所に残っているときなどを作れるようにする。

**インターフェース**:
```cpp
class UmountCalls {
 public:
  UmountCalls() = default;
  UmountCalls(const UmountCalls&) = delete;
  UmountCalls& operator=(const UmountCalls&) = delete;
  virtual ~UmountCalls() = default;

  [[nodiscard]] virtual Result<std::string> canonical_path(const std::string& path) = 0;
  [[nodiscard]] virtual std::vector<MountEntry> mount_table() = 0;
  [[nodiscard]] virtual Result<void> unmount(const std::string& mountpoint) = 0;
  [[nodiscard]] virtual int open_process(int pid) = 0;
  virtual void ask_to_finish(int process_fd) = 0;
};

class PosixUmountCalls final : public UmountCalls {
 public:
  explicit PosixUmountCalls(std::string program = "fusermount3");

  [[nodiscard]] Result<std::string> canonical_path(const std::string& path) override;
  [[nodiscard]] std::vector<MountEntry> mount_table() override;
  [[nodiscard]] Result<void> unmount(const std::string& mountpoint) override;
  [[nodiscard]] int open_process(int pid) override;
  void ask_to_finish(int process_fd) override;

 private:
  std::string program_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `PosixUmountCalls()`（コンストラクタ） | `public explicit` | `program`: アンマウントに使うプログラム。テストが差し替える | - | - |
| `canonical_path` | `public` | `path`: パス | シンボリックリンクと`.`を除いた絶対パス（`realpath(3)`） | `kNotFound` |
| `mount_table` | `public` | なし | `read_mount_table()`の結果 | 失敗しない（読めなければ空） |
| `unmount` | `public` | `mountpoint`: 絶対パス | なし（`Result<void>`）。SIGCHLD の扱いを既定に戻してから、`program_`を`-u`とパスを付けて`posix_spawnp(3)`で起こし、終わりを待つ。標準エラー出力は受け継ぐので、外せない理由はプログラムが自分で表示する | 起こせない、0 以外で終わった、シグナルで終わったなら`kHostIo` |
| `open_process` | `public` | `pid`: プロセス | pidfd（`pidfd_open(2)`） | 負の値 |
| `ask_to_finish` | `public` | `process_fd`: pidfd | なし（`void`）。SIGTERM を送る（`pidfd_send_signal(2)`） | 失敗を返さない |
| `failure` | `-`（匿名名前空間） | `code`/`detail`: 種別と説明 | `Error` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `program_` | `private` | アンマウントに使うプログラム |

**依存関係**: `MountEntry`

**設計上の要点**:
- pid ではなく pidfd で SIGTERM を送る。rurifs が先に終わり、番号が別のプロセスに使われたときに、そのプロセスへ送らないためである
- `unmount()`が SIGCHLD の扱いを既定に戻すのは、無視を親のプロセスから受け継いでいると、`waitpid(2)`が終わり方を返さず、失敗を見落とすためである
- pidfd は`ScopedFd`で持つ。閉じるのは`SocketCalls::close_fd()`である

## 非メンバ関数: main.cpp

`main`は引数を`UmountCli::parse()`へ渡す。失敗すれば理由と`write_usage()`を標準エラー出力へ出して`kUmountExitNotUnmounted`、`--help`・`--version`ならそれを標準出力へ出して`kUmountExitSuccess`を返す。それ以外は、`PosixSocketCalls`と`PosixUmountCalls`を作って`UmountCli::run()`を呼び、その戻り値を返す。
