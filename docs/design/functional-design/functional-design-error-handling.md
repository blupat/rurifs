# 機能設計書: エラーハンドリング

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
複数レイヤーにまたがるエラー型の定義とエラー処理方針（内部エラー型・
エラーの分類と errno へのマッピング・マウント失敗時の分類・エラー処理の原則）を定める。

親文書との境界は次のとおり:

- **本書に書く**: `Result<T>`/`Error`/`ErrorCode` の定義、errno へのマッピング、
  エラー処理に関する横断的な原則
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。各レイヤーのクラス
  詳細は各レイヤーのサブドキュメントへ、データモデル定義は
  `functional-design-data-model.md`、アルゴリズム設計は
  `functional-design-algorithms.md`にある

---

## エラーハンドリング

### 内部エラー型

**説明**: `Result<T>`は`std::expected<T, Error>`の部分集合。`and_then`/`transform`/
`value_or`は意図的に持たない（分岐を暗黙化すると、どの分岐が網羅されたかを構造
カバレッジから読み取れなくなるため）。`SenseData`（SCSIのセンスデータ）は
deviceレイヤーのヘッダをcommonから参照できないため、値だけを本節（`error.hpp`）に
置く。プレディケート関数（`is_unit_attention`等）はdeviceレイヤーが提供する
（[functional-design-device.md](functional-design-device.md)「SenseData」参照）。

```cpp
enum class ErrorCode : std::uint16_t {
    // デバイス層
    kDeviceBusy, kDevicePermission, kDeviceNotFound, kNoMedium, kTrayOpen,
    kReadyTimeout, kMediaChanged, kDeviceIo, kUnitAttentionExhausted,
    kUnsupportedDevice,                      // A-11。ドライブの制約では読み出せない
    kNotBlockDevice,                         // A-12。ブロックデバイスノードでないパスを開こうとした
    // UDF 層
    kTruncatedDescriptor, kBadTagChecksum, kBadTagCrc, kTagLocationMismatch,
    kUnknownDescriptor, kUnsupportedFormat, kUnsupportedFileType,
    kUnsupportedPathComponent, kCorruptExtentList, kIcbCycleDetected,
    kBrokenSymlink,                          // F-02。Path Component 列を復元できなかった
    kInvalidTimestamp,                       // F-02。日時の TimeZone・欄が規格の範囲外。ParseFailureLog にだけ現れる
    kInvalidUniqueId,                        // F-09。UniqueID が規則に合わない、Next UniqueID が既存の値以下。ParseFailureLog にだけ現れる
    // ファイルシステム層
    kNotFound, kNotDirectory, kIsDirectory, kNoXattr, kBufferTooSmall,
    kNoDataAtOffset,                         // F-02。lseek(2) の探索先が無い
    kNameTooLong, kPermissionDenied, kReadOnly,
    kNoSpace,                                // F-25 / F-27。記録する領域が無い、または 1 ファイルのエクステント数が上限に達した
    kNotSupported,                           // F-31。対応しない操作の指定（fallocate の UNSHARE_RANGE など）
    kExists,                                 // F-32。作る名前が既にある
    kNotEmpty,                               // F-32。子を持つディレクトリを消す・上書きする
    kTooManyLinks,                           // F-32。File Link Count が上限（65535）を超える
    kTooBig,                                 // F-28。xattr が上限（名前・値・1 ファイルの大きさ・1 つの空間の属性の数）を超える
    // ホスト側ジャーナル（F-30）
    kHostIo,                                 // ホストの操作の失敗（ジャーナルのファイル操作と lock、アンマウントの接続口・プロセスの操作）
    kJournalNotApplied,                      // 残っていたジャーナルを当てられない。マウントを失敗させる
    kDiscNotRecovered,                       // 当てるジャーナルが残っていて、復旧しても記録できない。マウントを失敗させる
    // 設定と、書き出す値の誤り（収まらない文字列、不正な UTF-8 など）
    kInvalidOption,
};

struct Error {
    ErrorCode                code;
    std::optional<SenseData> sense;      // SCSI 由来のとき
    std::optional<Lba>       lba;        // 位置が特定できるとき
    std::string              detail;     // 利用者向けの補足 (英語。ログへ流れる)
};

// 共通基盤に置く。std::expected<T, Error> のうち本プロジェクトが使う操作のみを持つ
template <typename T>
class [[nodiscard]] Result {
public:
    using value_type = T;

    Result(T value);                                   // 値からの暗黙変換
    Result(Error error);                               // return Error{...} を許すため暗黙

    [[nodiscard]] explicit operator bool() const noexcept;   // if (!r) で分岐する
    [[nodiscard]] bool has_value() const noexcept;

    // 取り出しは全域関数。どちらの状態に対しても戻り値が決まる
    [[nodiscard]] const T*     value_or_null() const& noexcept;
    [[nodiscard]] T*           value_or_null() & noexcept;
    [[nodiscard]] const Error* error_if_failed() const& noexcept;

    // 一時オブジェクトに対しては呼べない
    [[nodiscard]] const T*     value_or_null() && = delete;
    [[nodiscard]] const T*     value_or_null() const&& = delete;
    [[nodiscard]] const Error* error_if_failed() && = delete;
    [[nodiscard]] const Error* error_if_failed() const&& = delete;

private:
    std::variant<T, Error> storage_;
};

template <>
class [[nodiscard]] Result<void> {   // 成否のみを返す操作用
public:
    Result() noexcept;                                 // 成功
    Result(Error error);
    [[nodiscard]] explicit operator bool() const noexcept;
    [[nodiscard]] bool has_value() const noexcept;
    [[nodiscard]] const Error* error_if_failed() const& noexcept;
    [[nodiscard]] const Error* error_if_failed() && = delete;
    [[nodiscard]] const Error* error_if_failed() const&& = delete;

private:
    std::variant<std::monostate, Error> storage_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `to_string(ErrorCode)`（非メンバ関数） | `public` | 変換したい列挙値 | 空でないASCII文字列。静的記憶域を持ち、JSONの`error`フィールドにもこの値を使う | 失敗しない |
| `Result<T>::Result(T)`（コンストラクタ） | `public` | `value`: 成功値 | 値を保持する`Result<T>`（暗黙変換） | - |
| `Result<T>::Result(Error)`（コンストラクタ） | `public` | `error`: 失敗 | エラーを保持する`Result<T>`（暗黙変換） | - |
| `Result<T>::operator bool` | `public explicit` | なし | `has_value()`と同じ | 失敗しない |
| `Result<T>::has_value` | `public` | なし | 値を保持していれば`true` | 失敗しない |
| `Result<T>::value_or_null`（`const&`/`&`修飾） | `public` | なし | 値を保持していればそれを指すポインタ、エラーを保持していれば`nullptr`。事前条件は無く、どちらの状態でも戻り値が決まる | 失敗しない（全域関数） |
| `Result<T>::error_if_failed`（`const&`修飾） | `public` | なし | エラーを保持していればそれを指すポインタ、値を保持していれば`nullptr` | 失敗しない（全域関数） |
| `Result<T>::value_or_null`/`error_if_failed`（右辺値修飾） | `public` | なし | `= delete`。一時オブジェクトに対しては呼べない | 呼び出し自体がコンパイルエラー |
| `Result<void>::Result()`（既定コンストラクタ） | `public noexcept` | なし | 成功を表す`Result<void>` | - |
| `Result<void>::Result(Error)`（コンストラクタ） | `public` | `error`: 失敗 | エラーを保持する`Result<void>`（暗黙変換） | - |
| `Result<void>::operator bool`/`has_value`/`error_if_failed` | `public` | `Result<T>`と同じ | `Result<T>`と同じ | `Result<T>`と同じ |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `Result<T>::storage_` | `private` | `T`または`Error`のいずれかを保持する`std::variant<T, Error>` |
| `Result<void>::storage_` | `private` | 成功（`std::monostate`）または`Error`のいずれかを保持する`std::variant<std::monostate, Error>` |
| `Error::code` | `public` | エラー種別 |
| `Error::sense` | `public` | SCSI由来のときのセンスデータ |
| `Error::lba` | `public` | 位置が特定できるときのLBA |
| `Error::detail` | `public` | 利用者向けの補足（英語。ログへ流れる） |

**依存関係**: `Error` / `SenseData`（`functional-design-device.md`）

**設計上の要点**:

- **`Error` からの変換を暗黙にする**。`return Error{ErrorCode::kBadTagCrc};` と書けることで、
  エラー経路が 1 行に収まり、認知的複雑度を押し上げない。値からの変換も暗黙とし、
  `return store;` のように成功値をそのまま返せるようにする
- **取り出したエラーを別の `Result<U>` へそのまま返せる**。
  `return *result.error_if_failed();`（`Result<std::size_t>` のエラーを
  `Result<ChunkStore>` として返す）は上記の暗黙変換で成立する。
  エラーの詰め替えコードを書かせない
- **クラスに `[[nodiscard]]` を付ける**。戻り値を捨てた時点でビルドエラーになり
  (`WarningsAsErrors: '*'`)、エラーの握り潰しをレビューの注意力に依存しない。
  意図的に捨てる場合は `static_cast<void>(...)` で明示する
- **`std::expected` のインターフェースの部分集合に留める**。`and_then` / `transform` /
  `value_or` は採用しない。モナド的な連結は分岐を暗黙化し、
  どの分岐が網羅されたかを構造カバレッジの結果から読み取りにくくする。
  将来 C++23 へ移行して `std::expected` に置き換える際、
  使っている操作が少ないほど差し替えが容易になる
- **右辺値修飾のオーバーロードを `= delete` で持つ**。宣言しないと `const&` 修飾の版が
  一時オブジェクトにも束縛され、その内部を指すポインタが文末で無効になる。
  この誤りに対して `-Wdangling` は警告を出さない（実測で確認）。
  `const&&` 版も要る。`&&` 修飾の非 const メンバは const 右辺値に束縛できず、
  宣言が無いと `const&` 修飾の版が選ばれてしまう。
  ムーブ専用型は `std::move(*result.value_or_null())` で取り出す
- **`Result<void>` も `std::variant` で持つ**。`std::optional<Error>` にしないのは、
  `Result<T>` と持ち方をそろえるためである。両者の `error_if_failed()` が
  同じ `std::get_if<1>` で書けて、片方だけ実装を誤ることがない
- **取り出し系に事前条件を持たせない**。`value_or_null()` と `error_if_failed()` は
  値・エラーのどちらを保持していても戻り値が決まる全域関数であり、呼び方を誤りようがない。
  検査しない取り出しが書けないため、`assert` も死亡テストも要らなくなる
  （[architecture.md](../architecture.md) A-22）
- **`std::variant` の候補はすべてムーブ構築が `noexcept` でなければならない**。
  そうでないと種別が変わる代入の途中の例外で `valueless_by_exception` になり、
  `value_or_null()` と `error_if_failed()` が両方 `nullptr` を返す。
  `static_assert` で条件を満たさない `T` を弾く

### エラーの分類と errno へのマッピング

**説明**: `int to_errno(ErrorCode code) noexcept`（`fuse/errno_map.hpp`）が
`ErrorCode`をerrnoへ写す。`ErrorCode`から errno への変換を書いてよい唯一の
ファイルは`errno_map.cpp`に限る（A-3。`ErrorCode`追加時のコンパイルエラー
検知を1箇所に集約するため、`switch`に`default`を置かない）。
**非メンバ関数一覧**: 引数は変換したい`ErrorCode`、戻り値はPOSIXのerrno値、全域関数であり
失敗しない（下表がその対応表そのものである）。

| 分類 | `ErrorCode` | errno | 利用者への表示(英語。言語ポリシー) |
|------|-------------|-------|----------------|
| 読み込み不能(リトライ後も失敗) | `kDeviceIo` | `EIO` | `read failed at LBA <n> (sense=<SK/ASC/ASCQ>)` |
| メディア交換・強制排出後のアクセス | `kMediaChanged` | `EIO` | `medium changed while mounted; remount required` |
| ドライブの制約では読み出せない (A-11) | `kUnsupportedDevice` | `EIO` | `the drive cannot transfer a whole ECC block in one command` |
| `UnitAttentionBudget` の再試行の上限を使い切った | `kUnitAttentionExhausted` | `EIO` | — |
| 他のプロセスがデバイスを占有している (F-10) | `kDeviceBusy` | `EBUSY` | — (要求の応答には出ない。マウントを失敗させる。案内は「マウント失敗時の分類」) |
| デバイスノードへの権限が無い (F-14) | `kDevicePermission` | `EACCES` | — (同上) |
| デバイスパスが存在しない | `kDeviceNotFound` | `ENOENT` | — (同上) |
| メディアが無い・トレイが開いている | `kNoMedium` / `kTrayOpen` | `ENOMEDIUM` | — (同上) |
| レディ待ちのタイムアウト (F-17) | `kReadyTimeout` | `ETIMEDOUT` | — (同上) |
| ブロックデバイスノードでないパス (A-12) | `kNotBlockDevice` | `ENOTBLK` | `<path> is not a block device` |
| 存在しないエントリ | `kNotFound` | `ENOENT` | — (通常の `lookup` 失敗) |
| ディレクトリでないものへの `readdir` | `kNotDirectory` | `ENOTDIR` | — |
| ディレクトリに対する、ファイル向けの操作 | `kIsDirectory` | `EISDIR` | — |
| 長すぎる名前 | `kNameTooLong` | `ENAMETOOLONG` | — |
| 存在しない xattr | `kNoXattr` | `ENODATA` | — |
| xattr のバッファ不足 | `kBufferTooSmall` | `ERANGE` | — |
| 復元できなかったシンボリックリンクの `readlink` | `kBrokenSymlink` | `EIO` | — (WARNING はマウント時のツリー構築で記録済み) |
| `lseek(SEEK_DATA / SEEK_HOLE)` の探索先が無い（負の位置を含む） | `kNoDataAtOffset` | `ENXIO` | — |
| `trusted.*` への非特権アクセス、`user.udf.*` への`setxattr`・`removexattr` | `kPermissionDenied` | `EPERM` | — |
| 読み取り専用のマウントへの変更、デバイスファイル・FIFO・ソケットの`mknod` | `kReadOnly` | `EROFS` | `mounted read-only` |
| 記録する領域が無い（Metadata File を伸ばせない、Metadata Bitmap が領域に収まらない、ファイルデータを割り当てられない など）、1 ファイルのエクステント数が上限に達した | `kNoSpace` | `ENOSPC` | `no space left on the disc` |
| 対応しない操作の指定（`FallocateMode::kUnsupported`になる`fallocate(2)`のモード。追記型の`MetadataCommitter`に`DeviceSession`なしの`allocate_data()`を呼んだ場合。`user.`・`security.`・`trusted.`と POSIX ACL の 2 つの名前のどれでもない`setxattr`） | `kNotSupported` | `EOPNOTSUPP` | — |
| 作る名前が既にある（`RENAME_NOREPLACE`の移動先を含む） | `kExists` | `EEXIST` | — |
| 子を持つディレクトリの`rmdir`・上書きの`rename` | `kNotEmpty` | `ENOTEMPTY` | — |
| File Link Count が上限（65535）を超える`link`・`mkdir`・`rename` | `kTooManyLinks` | `EMLINK` | — |
| xattr の名前が 255 バイト・値が 64 KiB を超える、1 ファイルの 2 つの Extended Attributes Space の大きさの合計（属性ごとの見出しとブロック境界への揃えを含む）が 256 KiB を超える、1 つの空間の属性の数が`ExtendedAttributeParser`の上限を超える`setxattr` | `kTooBig` | `E2BIG` | — |
| ホスト側ジャーナルのファイル操作、アンマウントの接続口（F-37）、`rurifs-umount` のソケット・プロセスの操作の失敗 | `kHostIo` | `EIO` | — (要求の応答には出ない。接続口を開けないときは WARNING を出してマウントを続ける。`rurifs-umount` は理由を出して終わる。ジャーナルでは、マウントで WARNING にしてジャーナルを使わない動作で続ける。ディスクが書き換えられていたときは`Error`にせず、ERROR を出してジャーナルを`.rejected-`に名前を変えて残す。functional-design-journal.md) |
| 残っていたジャーナルを当てられない | `kJournalNotApplied` | `EIO` | — (要求の応答には出ない。マウントを失敗させる。functional-design-journal.md「当てられないとき」) |
| 当てるジャーナルが残っていて、復旧しても記録できない | `kDiscNotRecovered` | `EIO` | — (要求の応答には出ない。マウントを失敗させる。functional-design-journal.md「当てられないとき」) |
| 破損した descriptor(当該エントリのみ) | `kBadTagCrc` 等 | `EIO` | WARNING をログへ。他のエントリには波及させない |
| ICB 参照の循環 | `kIcbCycleDetected` | `EIO` | WARNING をログへ。当該枝を切る |
| 日時の TimeZone・欄が規格の範囲外 | `kInvalidTimestamp` | `EIO` | — (`ParseFailureLog` にだけ記録し、`Error` として返らない。TimeZone は差 0、欄ははみ出した分を繰り上げて扱い、読み出しを続ける) |
| UniqueID が規則に合わない、Next UniqueID が既存の値以下（rurifs が Open のまま残した LVID を除く） | `kInvalidUniqueId` | `EIO` | — (`ParseFailureLog` にだけ記録し、`Error` として返らない。代わりの番号を振って読み出しを続ける) |
| マウントオプションの誤り | `kInvalidOption` | `EINVAL` | — (要求の応答には出ない。`main()`が理由と`--help`の全文を出して終わる) |

### マウント失敗時の分類(非機能要件「ユーザビリティ」)

**説明**: `std::string describe_mount_failure(const Error& error)`
（`fuse/mount_diagnostics.hpp`）がマウント失敗時のstderr向けメッセージを
組み立てる。1行目は`to_string(error.code)`をそのまま含め、原因への案内が
定義されている`ErrorCode`では2行目に英語1行の案内文を追記する。
**非メンバ関数一覧**: 引数は失敗を表す`Error`、戻り値は組み立てたメッセージ文字列、
全域関数であり失敗しない。

**メッセージの文面・詳しさはベストエフォートとし、要件にしない。**多少正確さを欠いてもよい。
文書は表示の文面を定めず、下表も、どの`ErrorCode`に案内を出すかと、案内の要旨だけを示す。

| 分類 | `ErrorCode` | 案内の要旨 |
|------|-------------|------------------------|
| デバイス不在 | `kDeviceNotFound` | デバイスパスの確認 |
| 権限不足 | `kDevicePermission` | デバイスノードの読み書き権限を持つグループへの所属 (F-14) |
| ブロックデバイスノードでない | `kNotBlockDevice` | `/dev/sr0` のようなブロックデバイスノードを指定する（sg 文字デバイスではない） (A-12) |
| 他プロセス・自動マウントによる占有 | `kDeviceBusy` | `findmnt`/`lsof` による特定手段と、自動マウントユニットの確認の案内 (F-10) |
| メディア不在 | `kNoMedium` | メディアの投入 |
| トレイ開放 | `kTrayOpen` | トレイを閉じる。`-o load_medium` の存在 |
| レディ待ちのタイムアウト | `kReadyTimeout` | 最後のセンスデータを確認する案内。`-o ready_timeout` の存在 |
| `-o rw` で、rurifs が記録できないディスク | `kReadOnly` | rurifs ではこのディスクに書き込めないこと、`-o rw` を付けなければ読めること |
| 非対応フォーマット | `kUnsupportedFormat` | ディスクが Blu-ray でない・ブランク・未フォーマット・UDF でない・対応しない構成であり、rurifs ではマウントできないことの案内 (F-04) |
| 残っていたジャーナルを当てられない | `kJournalNotApplied` | 読み取り専用でマウントする（`-o ro`）か、可能な限り復旧する（`-o recovery=partial`）案内 (F-30) |
| 当てるジャーナルが残っていて、復旧しても記録できない | `kDiscNotRecovered` | 読み取り専用でマウントする（`-o ro`）案内。`-o recovery=partial` を付けても記録できないので、案内しない (F-30) |
| ディスクの構造を読めない | `kTruncatedDescriptor` / `kBadTagChecksum` / `kBadTagCrc` / `kTagLocationMismatch` / `kUnknownDescriptor` / `kCorruptExtentList` | ファイルシステムの構造を読めなかったことの案内 (F-04) |
| 転送単位が ECC ブロックに満たない | `kUnsupportedDevice` | 別のドライブを使う案内 (A-11) |
| ユニットアテンション再試行の枯渇 | `kUnitAttentionExhausted` | 状態変化通知が続いたため、待って再試行するかメディアを入れ直す案内 |
| デバイス入出力エラー | `kDeviceIo` | SCSI通信エラー・内部の不変条件違反・仮想ディスクのイメージファイルのアクセス失敗など複数の原因を1つのコードに丸めているため、`detail`（1行目）を確認するよう促す。仮想ディスクはテスト用でないプログラムからは開けない入口であり、実デバイス経路と同じ精度で `errno` を分類する変更は行わない |

### 解析の失敗の記録

**説明**: マウントの途中でディスクの構造を解釈できなかった箇所は、`ParseFailureLog` に記録して飛ばし、走査を続ける（後述「エラー処理の原則」の 2）。
記録は `rurifs-dump` が表示し、マウントでは、Metadata Mirror File へ切り替えた記録のほかに 1 件でもあれば、そのディスクを記録できないとする。
ジャーナルの変更を当てるマウントでは、2 つ以上の名前から参照されるディレクトリの記録は、変更を当て終えてから判定する
（[functional-design-fuse.md](functional-design-fuse.md)「MountLifecycle」の「読み書きできるマウント」）。

マウントの `ParseFailureLog` に記録する条件は、次の表がすべてである。条件の細部は各部品の「メソッド一覧」の「失敗時」が持つ。

| 部品 | 記録する条件 |
|---|---|
| `VolumeProbe` | 最新以外の候補のセッションを飛ばした（探索に失敗した、ツリーの起点を読めない） |
| `VolumeProbe` | AVDP の候補のブロックを読めない |
| `VolumeProbe` | AVDP として解析できない候補がある（AVDP が 1 つも見つからなかったときだけ） |
| `VolumeProbe` | Main VDS に PVD・LVD・Partition Map が指す Partition Descriptor が揃わない（Reserve VDS へ切り替える） |
| `VolumeProbe` | Reserve VDS にも PVD・LVD が揃わない |
| `VolumeProbe` | VDS のブロックを読めない、VDS の descriptor を解析できない、VDS に未知の Tag Identifier の descriptor がある |
| `VolumeProbe` | LVID のブロックを読めない、LVID を解析できない、Integrity Sequence に LVID でない descriptor がある |
| `MountLifecycle` | 記録済み範囲（READ DISC INFORMATION・READ TRACK INFORMATION）を読めない |
| `MountLifecycle` | SRM+POW の BD-R で、`-o ro` でないマウントのとき、`TrackSpace` を読めない |
| `PartitionMapper` | Metadata File を読めず、Metadata Mirror File に切り替えた |
| `DirectoryTreeBuilder` | File Entry の File Type がマッピングの表に無い |
| `DirectoryTreeBuilder` | ディレクトリの循環、2 つ以上の名前から参照されるディレクトリ、ディレクトリ階層の深さの上限を超える |
| `DirectoryTreeBuilder` | File Identifier Descriptor の名前が空、`/` を含む、NUL を含む |
| `DirectoryTreeBuilder` | File Identifier Descriptor を解析できない、File Identifier Descriptor でない descriptor がある、長さがディレクトリの中身を超える |
| `DirectoryTreeBuilder` | シンボリックリンクの Path Component の列を復元できない、列の全体を読めない |
| `DirectoryTreeBuilder` | ディレクトリの中身のエクステントを物理ブロックへ写せない・読めない・記録されていない |
| `DirectoryTreeBuilder` | Metadata Partition にあるディレクトリ以外のファイルの中身が、short_ad で書かれている、または Metadata Partition が参照する partition と中身を置いてよい read-only の partition のどちらでもない partition を指す |
| `DirectoryTreeBuilder` | デバイスファイルに、使える Device Specification の Extended Attribute が無い |
| `DirectoryTreeBuilder` | File Times の Extended Attribute が生成日時の前で終わる |
| `DirectoryTreeBuilder` | 日時の TimeZone・欄が規格の範囲外 |
| `DirectoryTreeBuilder` | ルート以外の File Entry の UniqueID が 0・2^63 − 2 以上・ほかの File Entry と同じ、LVID の Next UniqueID が走査で見た UniqueID の最大値以下（LVID が Open で Implementation Identifier が `*rurifs` の場合を除く） |
| `DirectoryTreeBuilder` | System Stream Directory の ICB を物理ブロックへ写せない・読めない・解析できない・File Entry でも Extended File Entry でもない、内容を読み切れない、File Identifier Descriptor を解析できない（`-o ro` でないマウントだけが読む） |
| `DirectoryTreeBuilder` | ICB の位置を物理ブロックへ写せない、ICB を読めない・解析できない、File Entry でも Extended File Entry でもない |
| `AllocationDescriptorReader` | AED のエクステントが 1 論理ブロックを超える、AED の連鎖の長さの上限を超える、AED の連鎖が循環する |
| `AllocationDescriptorReader` | AED の位置を写せない、AED が記録されていない・読めない、タグの検証に失敗する、AED でない descriptor がある |
| `AllocationDescriptorReader` | Allocation Descriptor の列の末尾が途中で切れている、エクステント数の上限を超える、対応しない Allocation Descriptor の形式 |
| `AllocationDescriptorReader` | ファイル本体の、最後以外のエクステントの長さが論理ブロックの整数倍でない、ファイル本体のエクステントの長さの和が Information Length と合わない |
| `FreeSpaceReader` | Unallocated Space Bitmap の位置を物理ブロックへ写せない・読めない・記録されていない・解析できない、Space Bitmap Descriptor でない、ビット数が partition のブロック数より少ない |
| `FreeSpaceReader` | Metadata File か Metadata Bitmap File の ICB の位置を物理ブロックへ写せない・ICB を読めない・記録されていない・解析できない・File Entry でも Extended File Entry でもない、エクステントを物理ブロックへ写せない、Metadata Bitmap File に記録済みのエクステントが無い、Metadata Bitmap File を読めない・記録されていない・解析できない、Space Bitmap Descriptor でない、ビット数が Metadata File のブロック数より少ない |
| `ExtendedAttributeReader` | Extended Attribute のエクステントを写せない・読めない・記録されていない |
| `ExtendedAttributeReader` | 埋め込みの Extended Attributes Space か Extended Attribute ICB の領域が 1 ファイルの上限を超える、Extended Attribute ICB を読む上限の残りが無い |
| `ExtendedAttributeReader` | Extended Attribute ICB を写せない・読めない・解析できない、File Entry でも Extended File Entry でもない |
| `ExtendedAttributeParser` | Implementation Use の属性が固定部より短い、長さが属性を超える、ヘッダの Checksum が合わない |
| `ExtendedAttributeParser` | Alternate Permissions の属性が記録されている |
| `ExtendedAttributeParser` | 属性の長さで次の属性の位置が決まらない、属性の数の上限に達した |

`TreeStartAcceptance` が候補のセッションを確かめるときの失敗と、`XattrView`・`rurifs-dump` が xattr を写すときの失敗は、
マウントの `ParseFailureLog` に記録しない（前者は飛ばしたセッションを `VolumeProbe` が記録する）。

### エラー処理の原則

1. **FUSE ハンドラは必ず応答する**。`Result` のエラー分岐で `fuse_reply_err` を漏らさないよう、
   `FuseAdapter` の `do_*` が自分で応答し、共通の応答は `reply_error()`・`reply_done()`・`reply_entry()` などにまとめる
2. **1 つの descriptor の破損が全体を止めない** (F-04 / F-07 / F-11)。
   ツリー構築は `ParseFailureLog` へ失敗を積み、可能な限り継続する
3. **Blank Check は「エラー」でも「ゼロ」でもなく「未記録」という第三の結果である** (F-13)。
   `Result` のエラーとして扱わず、`BlockCache::BlockReadResult::unrecorded` として上位へ返す。
   **どう扱うかは呼び出し元の文脈が決める**
   - `MetadataPrefetcher` → ゼロ埋めして継続 (F-19)
   - `FileSystem`(種別 0 の AD が指す範囲) → `EIO` + ERROR (F-02)。ERROR にはファイルの inode 番号とオフセットを書く
   - いずれの場合も **F-13 のリトライ回数を消費しない**
   - `ExtentKind::kNotRecorded` / `kNotAllocated` は**この経路とは無関係**である。
     そもそも I/O を発行せずゼロを合成する
4. **UNIT ATTENTION は `DeviceSession` の内部で完結**する (F-10)。
   上位層は再実行を意識しない。
   **書いたものがあるときの Deferred Error も、返したコマンドを `DeviceSession` の内部で出し直す**。
   書いたものが失われたことは、次の `synchronize_cache()` の失敗として上位層へ返す（functional-design-device.md「DeviceSession」）
5. 例外は使用しない(`functional-design.md`「例外を使用しない方針」)
6. **利用者へ届く文字列はすべて英語**(PRD 言語ポリシー)。
   `Error::detail` / `--help` / マウント失敗メッセージが対象であり、
   本書および実装コードのコメントは日本語のままとする

---

