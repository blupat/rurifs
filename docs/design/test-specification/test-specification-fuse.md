# テスト仕様書: FUSE レイヤー

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
FUSE レイヤーに属する対象クラスのユニットテストの観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## to_errno

TU-50。`ErrorCode` を errno へ写す非メンバ関数（`fuse/errno_map.hpp`。`ErrnoMap`という
クラスは存在しない）。A-3（errno への変換を FUSE レイヤーに閉じる）を
受け、本プロジェクトでは `ErrorCode` から errno への変換を書いてよい唯一のファイルと
している。
`switch` に `default` を書かないため、`ErrorCode` を追加すると本関数がコンパイルエラーに
なる。表は `functional-design-error-handling.md`「エラーの分類と errno へのマッピング」
「マウント失敗時の分類」、`functional-design-device.md`「ScsiOpticalDevice」の「開くときのエラー」の3箇所の対応をすべて集約する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-50-01 | `kDeviceIo` | `to_errno()` を呼ぶ | `EIO` を返す |
| TU-50-03 | `kMediaChanged` | 同上 | `EIO` を返す |
| TU-50-04 | `kUnsupportedDevice` | 同上 | `EIO` を返す |
| TU-50-05 | `kNotFound` | 同上 | `ENOENT` を返す |
| TU-50-06 | `kNotDirectory` | 同上 | `ENOTDIR` を返す |
| TU-50-07 | `kNoXattr` | 同上 | `ENODATA` を返す |
| TU-50-08 | `kBufferTooSmall` | 同上 | `ERANGE` を返す |
| TU-50-09 | `kBrokenSymlink` | 同上 | `EIO` を返す |
| TU-50-10 | `kNoDataAtOffset` | 同上 | `ENXIO` を返す |
| TU-50-11 | `kPermissionDenied` | 同上 | `EPERM` を返す |
| TU-50-12 | `kReadOnly` | 同上 | `EROFS` を返す |
| TU-50-13 | `kIcbCycleDetected` | 同上 | `EIO` を返す |
| TU-50-14 | `kTruncatedDescriptor` | 同上 | `EIO` を返す（破損した descriptor） |
| TU-50-15 | `kBadTagChecksum` | 同上 | `EIO` を返す |
| TU-50-16 | `kBadTagCrc` | 同上 | `EIO` を返す |
| TU-50-17 | `kTagLocationMismatch` | 同上 | `EIO` を返す |
| TU-50-18 | `kUnknownDescriptor` | 同上 | `EIO` を返す |
| TU-50-19 | `kUnsupportedFormat` | 同上 | `EIO` を返す |
| TU-50-20 | `kUnsupportedFileType` | 同上 | `EIO` を返す |
| TU-50-21 | `kUnsupportedPathComponent` | 同上 | `EIO` を返す |
| TU-50-22 | `kCorruptExtentList` | 同上 | `EIO` を返す |
| TU-50-23 | `kIsDirectory` | 同上 | `EISDIR` を返す |
| TU-50-24 | `kNameTooLong` | 同上 | `ENAMETOOLONG` を返す |
| TU-50-25 | `kDeviceBusy` | 同上 | `EBUSY` を返す |
| TU-50-26 | `kDevicePermission` | 同上 | `EACCES` を返す |
| TU-50-27 | `kDeviceNotFound` | 同上 | `ENOENT` を返す |
| TU-50-28 | `kNoMedium` | 同上 | `ENOMEDIUM` を返す |
| TU-50-29 | `kTrayOpen` | 同上 | `ENOMEDIUM` を返す |
| TU-50-30 | `kReadyTimeout` | 同上 | `ETIMEDOUT` を返す |
| TU-50-31 | `kUnitAttentionExhausted` | 同上 | `EIO` を返す |
| TU-50-32 | `kInvalidOption` | 同上 | `EINVAL` を返す |
| TU-50-34 | `kInvalidTimestamp` | 同上 | `EIO` を返す |
| TU-50-33 | 列挙の範囲外の値（`static_cast<ErrorCode>(0xFFFFU)`） | 同上 | `EIO` を返す（`switch` に `default` を持たないための到達点。`common/error.cpp` の `to_string()` と同じ形） |
| TU-50-35 | `kNotBlockDevice` | `to_errno()` を呼ぶ | `ENOTBLK` を返す |
| TU-50-36 | `kInvalidUniqueId` | 同上 | `EIO` を返す |
| TU-50-37 | `kNoSpace` | 同上 | `ENOSPC` を返す |
| TU-50-38 | `kNotSupported` | 同上 | `EOPNOTSUPP` を返す |
| TU-50-39 | `kExists` | `to_errno()` | `EEXIST` |
| TU-50-40 | `kNotEmpty` | 同上 | `ENOTEMPTY` |
| TU-50-41 | `kTooManyLinks` | 同上 | `EMLINK` |
| TU-50-42 | `kTooBig` | `to_errno()` | `E2BIG` |
| TU-50-43 | `kHostIo` | `to_errno()` | `EIO` |
| TU-50-45 | `kJournalNotApplied` | `to_errno()` | `EIO` |
| TU-50-46 | `kDiscNotRecovered` | `to_errno()` | `EIO` |

> **番号 TU-50-44 は欠番とし、再利用しない。**どこからも返していない`ErrorCode::kJournalMismatch`を削除した（照合が一致しないときは`Error`を返さず、ジャーナルを`.rejected-`に名前を変えて残す）。

> **番号 TU-50-02 は欠番とし、再利用しない。**`ErrorCode::kCopyProtected` を削除した。ASC 6Fh を特別に扱うのをやめた（functional-design-device.md「SenseData」）。

## MountOptions

TU-51。`-o key=value` と FUSE 標準オプションを解析し、既定値を与える。
不正な値はマウント前に拒否する。`-o default_permissions` の常時付与は `MountOptions`
にフィールドを持たない（値を選ぶ余地が無いため）。付与は `build_fuse_args()` が行う（TU-51-67）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-51-01 | オプション無指定、`<device> <mountpoint>` のみ | `parse()` を呼ぶ | 全フィールドが既定値になる（`cache_size==256M`、`attr_timeout_sec==1.0`、`ready_timeout_sec==90` 等） |
| TU-51-03 | `-o uid=1000` | `parse()` を呼ぶ | `force_uid == 1000` |
| TU-51-04 | `-o uid=root`（`getpwnam(3)` で解決できる名前） | `parse()` を呼ぶ | `force_uid == 0` |
| TU-51-05 | `-o uid=nonexistent-user`（解決できない名前） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-06 | `-o gid=1000` | `parse()` を呼ぶ | `force_gid == 1000` |
| TU-51-07 | `-o gid=root`（`getgrnam(3)` で解決できる名前） | `parse()` を呼ぶ | `force_gid == 0` |
| TU-51-08 | `-o gid=nonexistent-group` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-09 | `-o umask=022` | `attr_policy()` を呼ぶ | `file_mask == 022` かつ `dir_mask == 022`（`fmask`/`dmask` 未指定時は `umask` を使う） |
| TU-51-10 | `-o umask=022,fmask=077` | `attr_policy()` を呼ぶ | `file_mask == 077`（`fmask` が `umask` より優先） |
| TU-51-11 | `-o umask=022,dmask=077` | `attr_policy()` を呼ぶ | `dir_mask == 077`（`dmask` が `umask` より優先） |
| TU-51-12 | `-o umask=089`（8 と 9 は 8 進の桁として不正） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-13 | `-o umask=1000`（桁は正しいが値が `0777` を超える） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-14 | `-o fmask=0777`（境界値） | `parse()` を呼ぶ | 受理される |
| TU-51-15 | `-o cache_size=512M` | `parse()` を呼ぶ | `cache_size == 512 * 1024 * 1024` |
| TU-51-16 | `-o cache_size=32768K` | `parse()` を呼ぶ | `cache_size == 32 * 1024 * 1024` |
| TU-51-17 | `-o cache_size=33554432`（接尾辞なし） | `parse()` を呼ぶ | `cache_size == 33554432` |
| TU-51-18 | `-o metadata_read_chunk=4M`（廃止したオプション） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-22 | `-o ready_timeout=30` | `parse()` を呼ぶ | `ready_timeout_sec == 30` |
| TU-51-25 | `-o attr_timeout=2.5` | `parse()` を呼ぶ | `attr_timeout_sec == 2.5` |
| TU-51-26 | `-o entry_timeout=3.5` | `parse()` を呼ぶ | `entry_timeout_sec == 3.5` |
| TU-51-29 | `-o log_level=error` | `parse()` を呼ぶ | `log_level == LogLevel::kError` |
| TU-51-30 | `-o log_level=warn` | `parse()` を呼ぶ | `log_level == LogLevel::kWarn` |
| TU-51-31 | `-o log_level=debug` | `parse()` を呼ぶ | `log_level == LogLevel::kDebug` |
| TU-51-32 | `-o log_level=trace` | `parse()` を呼ぶ | `log_level == LogLevel::kTrace` |
| TU-51-33 | `-o log_level=bogus` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-34 | `-o allow_other` | `parse()` を呼ぶ | `allow_other == true` |
| TU-51-35 | `-o ro` | `parse()` を呼ぶ | 受理され、エラーにならない |
| TU-51-36 | `-o load_medium` | `parse()` を呼ぶ | `load_medium == true` |
| TU-51-37 | `-o eject_on_unmount` | `parse()` を呼ぶ | `eject_on_unmount == true` |
| TU-51-39 | `-o no_such_option=1` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-40 | `-o cache_size`（`=` を伴わない） | `parse()` を呼ぶ | `kInvalidOption` を返す（値が要る） |
| TU-51-41 | `-f` | `parse()` を呼ぶ | `foreground == true` |
| TU-51-42 | `-d` | `parse()` を呼ぶ | `foreground == true`、`debug == true`、`log_level == LogLevel::kTrace` |
| TU-51-43 | `-s` | `parse()` を呼ぶ | `single_threaded == true` |
| TU-51-47 | `-o` の直後に引数が無い | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-48 | `-oro,allow_other`（連結形式） | `parse()` を呼ぶ | `allow_other == true`（`ro` はエラーにならない） |
| TU-51-49 | `--bogus`（未知の長いオプション） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-50 | デバイスパスのみでマウント先を指定しない | `parse()` を呼ぶ | `kInvalidOption` を返す（引数不足） |
| TU-51-51 | 位置引数を 3 つ指定 | `parse()` を呼ぶ | `kInvalidOption` を返す（引数過多） |
| TU-51-52 | `uid=`/`gid=` 未指定 | `attr_policy()` を呼ぶ | `fallback_uid`/`fallback_gid` が `geteuid()`/`getegid()` の値になる |
| TU-51-53 | 引数なし | `help_text()` を呼ぶ | 全オプションが記載されている |
| TU-51-54 | `-o cache_size=32768k`（小文字 k） | `parse()` を呼ぶ | `cache_size == 32 * 1024 * 1024` |
| TU-51-55 | `-o cache_size=32m`（小文字 m） | `parse()` を呼ぶ | `cache_size == 32*1024*1024` |
| TU-51-56 | `-o cache_size=1G`（大文字 G） | `parse()` を呼ぶ | `cache_size == 1024*1024*1024` |
| TU-51-57 | `-o cache_size=1g`（小文字 g） | `parse()` を呼ぶ | `cache_size == 1024*1024*1024` |
| TU-51-58 | `-o cache_size=`（値が空） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-59 | `-o cache_size=abc`（数値でない） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-60 | `-o cache_size=12a`（末尾に余分な文字） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-61 | `-o ready_timeout=12abc`（末尾に余分な文字） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-62 | `-o attr_timeout=notanumber`（数値でない） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-63 | `-o fmask=xyz`（8進数として解釈できない） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-64 | `-o log_level=info` | `parse()` を呼ぶ | `log_level == LogLevel::kInfo` |
| TU-51-65 | `-o allow_other,,ro`（連続するコンマ） | `parse()` を呼ぶ | 空トークンは読み飛ばされ、`allow_other == true` |
| TU-51-66 | `-o attr_timeout=1.5xyz`（末尾に余分な文字） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-67 | `allow_other=false` | `is_writable` が偽の `build_fuse_args()` を呼ぶ | `default_permissions`・`fsname=<取り付け元>`・`ro` を含む `-o` 引数になる（読み書きできるマウントでなければ `ro` を付ける。F-01） |
| TU-51-68 | `allow_other=true` | `is_writable` が偽の `build_fuse_args()` を呼ぶ | TU-51-67 に加えて `allow_other` を含む |
| TU-51-69 | `single_threaded=true` | `build_fuse_args()` を呼ぶ | `-s` を含まない（libfuse の `fuse_session_new()` は `-s` を受け付けず、シングルスレッドの実行は呼び出し側が選ぶ） |
| TU-51-70 | `debug=true` | `build_fuse_args()` を呼ぶ | `-d` を含む |
| TU-51-71 | `-s`・`-d`・`-o allow_other` をすべて指定 | `build_fuse_args()` の結果を libfuse の `fuse_session_new()` に渡す | セッションが作られる（`nullptr` でない）。libfuse が受け付けない引数を渡すとマウントできないため（F-01） |
| TU-51-72 | `-o cache_size=` に `1K`・`33554431`（32 MiB − 1）・`48M` / `32M`・`64M` | `parse()` を呼ぶ | 前の 3 つは `kInvalidOption`、後の 2 つは受理される（32 MiB 以上の 32 MiB の整数倍だけを受け付ける） |
| TU-51-73 | `--help` / `-h` だけ（デバイス・マウントポイントなし） | `parse()` を呼ぶ | 成功し、ヘルプの要求が立ち、版の要求は立たない |
| TU-51-74 | `--version` / `-V` だけ | `parse()` を呼ぶ | 成功し、版の要求が立つ |
| TU-51-75 | `--help -o cache_size=64M /dev/sr0 /mnt/bd` | `parse()` を呼ぶ | 成功し、ヘルプの要求が立つ（ほかの正しいオプションと一緒でもよい） |
| TU-51-76 | `--version -o bogus=1` | `parse()` を呼ぶ | `kInvalidOption` を返す（誤ったオプションは版の要求より先にエラーになる） |
| TU-51-77 | 引数なし | `help_text()` を呼ぶ | `-h, --help`・`-V, --version` の行と、使い方の 2 行目を含み、`--image` を含まない |
| TU-51-78 | 引数なし | `version_text()` を呼ぶ | `rurifs <CMake の版>` の 1 行 |
| TU-51-79 | `--help a b c`（位置引数が多すぎる） | `parse()` を呼ぶ | `kInvalidOption` を返す（ヘルプの要求があっても、多すぎる位置引数は誤り） |
| TU-51-80 | `-o rw /dev/sr0 /mnt/bd` | `parse()` を呼ぶ | 成功し、`access` が `kReadWrite` |
| TU-51-81 | `-o rw,ro /dev/sr0 /mnt/bd` | `parse()` を呼ぶ | 成功し、`access` が `kReadOnly`（後に書いた `ro` を採る） |
| TU-51-82 | `-o ro -o rw /dev/sr0 /mnt/bd` | `parse()` を呼ぶ | 成功し、`access` が `kReadWrite`（後に書いた `rw` を採る） |
| TU-51-83 | 引数なし | `is_writable` が真の `build_fuse_args()` を呼ぶ | `-o` の値が `default_permissions` と `fsname=<取り付け元>` だけで、`ro` を含まない |
| TU-51-84 | 引数なし | `help_text()` を呼ぶ | `-o rw` の行を含む |
| TU-51-85 | `/dev/sr0 /mnt/bd` | `parse()` を呼ぶ | 成功し、`access` が `kDefault` |
| TU-51-87 | 引数なし | `help_text()` を呼ぶ | `-o rw` の説明に、`fsync(2)` がディスクへの記録を待たず、ホストのジャーナルを同期する旨を含む |
| TU-51-88 | 引数なし | `help_text()` を呼ぶ | 終了ステータス 2 の説明に、アンマウントの書き出しの失敗を含む |
| TU-51-89 | `-o dirty_limit=128K` | `parse()` を呼ぶ | `dirty_limit == 131072` |
| TU-51-90 | `-o flush_interval=60` | `parse()` を呼ぶ | `flush_interval_sec == 60` |
| TU-51-91 | `-o dirty_limit=100K` | `parse()` を呼ぶ | `kInvalidOption`（64 KiB の倍数でない） |
| TU-51-92 | `-o dirty_limit=0` | `parse()` を呼ぶ | `kInvalidOption`（64 KiB より小さい） |
| TU-51-93 | `-o flush_interval=0` | `parse()` を呼ぶ | `kInvalidOption` |
| TU-51-94 | 引数なし | `help_text()` を呼ぶ | `dirty_limit` と `flush_interval` の行を含む |
| TU-51-95 | `-o verify_data` | `parse()` を呼ぶ | `verify_data == true` |
| TU-51-96 | 引数なし | `help_text()` を呼ぶ | `verify_data` の行を含む |
| TU-51-97 | `-o journal_dir=/var/tmp/j` | `parse()` を呼ぶ | `journal_dir == "/var/tmp/j"` |
| TU-51-98 | `-o journal_limit=1G` | `parse()` を呼ぶ | `journal_limit == 1073741824` |
| TU-51-99 | `-o journal_limit=32M` | `parse()` を呼ぶ | `kInvalidOption` |
| TU-51-100 | `-o journal_limit=64M` | `parse()` を呼ぶ | `journal_limit == 67108864` |
| TU-51-101 | `XDG_STATE_HOME=/state`、オプションなし | `parse()` を呼ぶ | `journal_dir == "/state/rurifs"`、`journal_limit`は 2 GiB |
| TU-51-102 | `XDG_STATE_HOME`が空、`HOME=/home/u` | `parse()` を呼ぶ | `journal_dir == "/home/u/.local/state/rurifs"` |
| TU-51-103 | `XDG_STATE_HOME`も`HOME`も無い | `parse()` を呼ぶ | `journal_dir`が空 |
| TU-51-104 | 引数なし | `help_text()` を呼ぶ | `journal_dir`・`journal_limit`の行と、`-o rw`の説明に、ジャーナルが平文でユーザーデータを持つこと、ビット単位の複製を見分けられないこと、使用中の領域のその場の書き換えを検出できないことを含む |
| TU-51-105 | `-o journal_dir=state/./j` | `parse()` を呼ぶ | `journal_dir`が作業ディレクトリから数えた絶対パス（`<作業ディレクトリ>/state/j`） |
| TU-51-106 | `XDG_STATE_HOME`が無く、`HOME`が空 | `parse()` を呼ぶ | `journal_dir`が空 |
| TU-51-107 | `-o recovery=partial` | `parse()` を呼ぶ | `recovers_partially` が真 |
| TU-51-108 | オプションなし | `parse()` を呼ぶ | `recovers_partially` が偽 |
| TU-51-109 | `-o recovery=full` | `parse()` を呼ぶ | `kInvalidOption` |
| TU-51-110 | 引数なし | `help_text()` を呼ぶ | `recovery=partial` の行を含む |
| TU-51-111 | 廃止した内部の上限のオプション（`read_retries`・`retry_backoff_ms`・`retry_backoff_max_ms`・`ua_retry_limit`・`max_ad_chain`・`max_extents_per_file`）を 1 つずつ `=1` で指定 | `parse()` を呼ぶ | どれも `kInvalidOption` を返す |
| TU-51-112 | 廃止した `-o ignore_unrecorded` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-113 | 引数なし | `help_text()` を呼ぶ | 「BD-R における容量消費」の節が、マウントオプションの一覧の後、終了ステータスの前にある |
| TU-51-114 | 引数なし | `help_text()` を呼ぶ | その節に、ファイルを書き換えても前の内容の場所が空きに戻らないことがある |
| TU-51-115 | 引数なし | `help_text()` を呼ぶ | その節に、ファイルの削除・縮小と穴あけで空きが戻らないことがある |
| TU-51-116 | 引数なし | `help_text()` を呼ぶ | その節に、64 KiB に満たない残りを後から使えないことがある |
| TU-51-117 | 引数なし | `help_text()` を呼ぶ | その節に、断片化したファイルを書き直しても元の場所が空きに戻らないことがある |
| TU-51-118 | 引数なし | `help_text()` を呼ぶ | その節に、ファイルを伸ばしてできた穴への書き込みが新しく容量を使うことがある |
| TU-51-119 | 引数なし | `help_text()` を呼ぶ | その節に、`fallocate(2)` が場所を予約しないことがある |
| TU-51-120 | 引数なし | `help_text()` を呼ぶ | `verify_data` の説明に、BD-R と BD-RE のそれぞれのベリファイの省き方がある |

> **番号 TU-51-38 は欠番とし、再利用しない。**`-o ignore_unrecorded` を削除した。未記録の範囲の読み出しは `EIO` にする。

> **番号 TU-51-02・TU-51-44・TU-51-45・TU-51-46 は欠番とし、再利用しない。**`--image` を削除した。利用者向けのプログラムは仮想ディスクイメージを開かない（PRD F-06。architecture.md A-25）。

> **番号 TU-51-19・TU-51-20・TU-51-21・TU-51-24・TU-51-27・TU-51-28 は欠番とし、再利用しない。**内部の上限を変えるオプションを廃止した。

> **番号 TU-51-23 は欠番とし、再利用しない。**`-o event_poll_ms` を削除した。rurifs は GESN を問い合わせない（functional-design-device.md「DeviceSession」の「メディア交換の検出」）。

## MountLifecycle

TU-52。マウントの起動順序をステートマシンとして保持する。`ScsiOpticalDevice::open()` の
`EACCES`/`EBUSY`/`ENOENT`/`ENOMEDIUM` 区別自体は TU-12-06〜TU-12-09 / TU-12-25 で
検証済みのため、ここでは呼び出しの伝播と、`VolumeProbe` 以降の配線だけを確認する。
仮想ディスクイメージを使う行は `ImageDeviceOpener` を、`FakeSystemCalls` を使う行は `FakeSystemCalls` を渡した `ScsiDeviceOpener` を `MountLifecycle` へ渡す。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-52-01 | `ImageDeviceOpener` を渡し、対応フォーマットの仮想ディスクイメージ | `startup()` を呼ぶ | `state() == kProbed` になり、`MetadataTree` が構築される |
| TU-52-02 | `ImageDeviceOpener` を渡し、非対応フォーマット（Metadata Partition を持たない）の仮想ディスクイメージ | `startup()` を呼ぶ | `kUnsupportedFormat` を返し、`detail` が非対応の理由（`to_string(FormatSupport)`）。`state()` は `kAcquired` のまま |
| TU-52-03 | `ImageDeviceOpener` を渡し、 VRS を持たない（UDF でない）イメージ | `startup()` を呼ぶ | `VolumeProbe::probe()` の失敗（`kUnsupportedFormat`）を返す |
| TU-52-04 | `FakeSystemCalls`（`open` が `errno=EACCES`）による実デバイス経路 | `startup()` を呼ぶ | `kDevicePermission` を返し、`state()` が `kInitial` のまま |
| TU-52-05 | `FakeSystemCalls`（`open` が `errno=EBUSY`） | `startup()` を呼ぶ | `kDeviceBusy` を返す |
| TU-52-06 | `startup()` が成功した後 | `shutdown()` を呼ぶ | `state() == kStopped` になる |
| TU-52-07 | `startup()` が成功した後 | `shutdown()` を呼び、ハンドルを破棄する | 開いたデバイスの `close_device()` が呼ばれる |
| TU-52-08 | `FakeSystemCalls`（`open` 成功、Disc Status が空でない、READ CAPACITY(10) だけ失敗）による実デバイス経路 | `startup()` を呼ぶ | `identify_media()` の失敗を伝播し、`state()` は `kAcquired` のまま |
| TU-52-09 | `ImageDeviceOpener` を渡し、Metadata File と Metadata Mirror File の両方の File Entry を Tag Checksum 破損させた仮想ディスクイメージ | `startup()` を呼ぶ | `resolve_metadata()` の失敗の `Error` を返す |
| TU-52-10 | `ImageDeviceOpener` を渡し、File Set Descriptor を持たない仮想ディスクイメージ（Metadata Partition は解決可能） | `startup()` を呼ぶ | `DirectoryTreeBuilder::build()` の失敗の `Error` を返す |
| TU-52-11 | `ImageDeviceOpener` を渡し、存在しないパス | `startup()` を呼ぶ | `load_image_file()` の失敗を伝播し、`state()` は `kInitial` のまま |
| TU-52-12 | `ImageDeviceOpener` を渡し、対応フォーマットの仮想ディスクイメージ（既定以外の総ブロック数） | `startup()` を呼ぶ | `FileSystemHandle::medium_blocks` が実際の媒体ブロック数と一致する（`kProbed` 経路） |
| TU-52-14 | `ImageDeviceOpener` を渡し、 Sparable Partition Map を持つ仮想ディスクイメージ | `startup()` を呼ぶ | `kUnsupportedFormat` を返す（Sparable Partition は非サポート。A-24） |
| TU-52-15 | 仮想ディスクイメージ（全域が記録済み） | `startup()` を呼ぶ | 一括検証の WARNING を出さない |
| TU-52-16 | `FakeSystemCalls`（Disc Status が空、READ CAPACITY(10) だけ失敗。未フォーマットの BD-RE の模擬）による実デバイス経路 | `startup()` を呼ぶ | `kUnsupportedFormat` を返し、`detail` が `blank medium` |
| TU-52-17 | `ImageDeviceOpener` を渡し、 Virtual Partition Map を持つ仮想ディスクイメージ | `startup()` を呼ぶ | `kUnsupportedFormat` を返す（Virtual Partition は非サポート。A-7） |
| TU-52-18 | 実デバイス経路で、媒体が BD-R SRM（Pseudo-Overwrite が current でない）で、READ TRACK INFORMATION だけが失敗する | ログを記録する `Logger` で `startup()` を呼ぶ | マウントは成功し、記録済み範囲を読めなかったことを示す WARNING の行が 1 行あり、`ParseFailureLog` に `RecordedRange` の記録が残る |
| TU-52-19 | TU-52-18 と同じで、ログの水準が WARNING を出さない | `startup()` を呼ぶ | マウントは成功し、`RecordedRange` の記録は残り、WARNING の行は無い |
| TU-52-20 | 実デバイス経路で、2 つのクローズドセッションを持ち（最後のセッション 2 を読む）、READ CAPACITY がセッション 1 の終わりを返す | `startup()` を呼ぶ | 成功し、`FileSystemHandle::medium_blocks` がセッション 2 の終わり |
| TU-52-21 | 実デバイス経路で、TEST UNIT READY が 2/3A/01 を返す | `startup()` を呼ぶ | `kNoMedium` を返し、GET CONFIGURATION と READ CAPACITY(10) を出さない（レディ待ちの失敗でメディア情報を問い合わせない）。`state()` は `kAcquired` |
| TU-52-22 | 実デバイス経路で、TEST UNIT READY が 2/3A/02 を返す（`load_medium` 無し） | `startup()` を呼ぶ | `kTrayOpen` を返す |
| TU-52-23 | 実デバイス経路で、発行した CDB を記録する `FakeSystemCalls` | `startup()` を呼ぶ | TEST UNIT READY の後、GET CONFIGURATION より前に PREVENT ALLOW MEDIUM REMOVAL（バイト 4 が 01h）を出す |
| TU-52-24 | 実デバイス経路で、PREVENT ALLOW MEDIUM REMOVAL が失敗する | `startup()` を呼ぶ | `kDeviceIo` を返し、GET CONFIGURATION を出さない |
| TU-52-25 | 実デバイス経路で `startup()` が成功した後 | `shutdown()` を呼ぶ | PREVENT ALLOW MEDIUM REMOVAL（バイト 4 が 00h）を出す |
| TU-52-26 | `startup()` が成功し、メディア交換を検出した後に `watch_medium()` を呼ぶ | `shutdown()` を呼ぶ | それまでにツリーの全 inode が `KernelCacheNotifier::invalidate_inode()` へ 1 回ずつ渡る |
| TU-52-27 | `startup()` が成功し、`watch_medium()` を呼ぶ。メディア交換は起きない | `shutdown()` を呼ぶ | `invalidate_inode()` は呼ばれない |
| TU-52-28 | `ImageDeviceOpener` を渡し、対応フォーマットの仮想ディスクイメージ | `startup()` を呼ぶ | 返したハンドルの `medium().is_watching()` が `true` |
| TU-52-29 | 実デバイス経路で PREVENT ALLOW MEDIUM REMOVAL に毎回 6/2A/01 を返す | `startup()` を呼ぶ | `kUnitAttentionExhausted` を返し、PREVENT ALLOW MEDIUM REMOVAL を 9 回出す（`DeviceIoLock::Config` の既定の上限 8） |
| TU-52-30 | 実デバイス経路で `-o eject_on_unmount` を指定して `startup()` が成功した後 | `shutdown()` を呼ぶ | 最後の 2 本が ALLOW（バイト 4 が 00h）、`START STOP UNIT`（バイト 4 が 02h）の順 |
| TU-52-31 | 同上、`START STOP UNIT` が失敗する | `shutdown()` を呼ぶ | 戻って `state()` が `kStopped` になり、WARNING を 1 行出す |
| TU-52-32 | TU-52-31 と同じで、`Logger` の水準が ERROR | `shutdown()` を呼ぶ | `START STOP UNIT` を 1 本出し、WARNING を出さない |
| TU-52-33 | 実デバイス経路で `-o eject_on_unmount` を指定して `startup()` が成功した後、PREVENT ALLOW MEDIUM REMOVAL が失敗する | `shutdown()` を呼ぶ | `START STOP UNIT` を出す |
| TU-52-34 | `FakeSystemCalls`（Current Profile が 0010h DVD-ROM）による実デバイス経路 | `startup()` を呼ぶ | `kUnsupportedFormat` を返し、`detail` が `not a Blu-ray disc` |
| TU-52-35 | Free Space Table の値が FFFFFFFFh のイメージと、Free Blocks を持つトラックを返す実デバイス経路 | `startup()` を呼ぶ | 成功し、`FileSystemHandle::drive_free_blocks` が全トラックの Free Blocks の和になる |
| TU-52-36 | 同上で、READ TRACK INFORMATION が失敗する | `startup()` を呼ぶ | 成功し、`drive_free_blocks` が 0 で、WARNING が 1 行出る |
| TU-52-37 | Free Space Table の値が既知のイメージと実デバイス経路 | `startup()` を呼ぶ | READ TRACK INFORMATION を出さず、`drive_free_blocks` が 0 |
| TU-52-38 | TU-52-36 と同じで、ログの水準が WARNING より上 | `startup()` を呼ぶ | 成功し、`drive_free_blocks` が 0 で、ログに何も出ない |
| TU-52-39 | `ImageDeviceOpener` を渡し、書式の誤った状態のファイルを隣に置いた仮想ディスクイメージ | `startup()` を呼ぶ | `kDeviceIo` を返し、`state()` が `kInitial` のまま（状態のファイルを読んで開く） |
| TU-52-40 | `ImageDeviceOpener` を渡し、書き込める BD-RE のイメージ（生成器の既定に、Access Type 4 と `with_space_bitmaps()` を加えたもの）、`access=kReadWrite` | `startup()` を呼ぶ | 成功し、`is_writable` が真 |
| TU-52-41 | TU-52-40 のイメージ、`access=kDefault` | `startup()` を呼ぶ | 成功し、`is_writable` が真 |
| TU-52-42 | TU-52-40 のイメージ、`access=kReadOnly` | `startup()` を呼ぶ | 成功し、`is_writable` が偽 |
| TU-52-43 | TU-52-40 のイメージを BD-R（SRM-POW）の状態のファイルで開く、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-44 | TU-52-43 と同じイメージ、`access=kDefault` | `startup()` を呼ぶ | 成功し、`is_writable` が偽 |
| TU-52-45 | TU-52-43 と同じイメージ、`access=kDefault` | `startup()` を呼ぶ | 記録できない理由の INFO が 1 行出る |
| TU-52-46 | 生成器の既定のイメージ（Access Type 1）、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-47 | TU-52-40 のイメージで、Logical Volume Descriptor（LVD）の Domain Flags に Soft Write-Protect、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-48 | TU-52-40 のイメージで、File Set Descriptor（FSD）の Domain Flags に Hard Write-Protect、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-49 | TU-52-40 のイメージで、子ディレクトリの File Entry の Descriptor Tag の Checksum を壊す（解析の失敗を記録する）、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-50 | TU-52-40 のイメージで、File Set Descriptor を置かない、`access=kReadWrite` | `startup()` を呼ぶ | `access=kReadOnly` のときと同じ `ErrorCode` を返す |
| TU-52-51 | Disc Status が空の BD-RE の状態のファイルを置いたイメージ、`access=kReadWrite` | `startup()` を呼ぶ | `access=kReadOnly` のときと同じ `ErrorCode` を返す |
| TU-52-52 | TU-52-40 のイメージ、`access=kReadWrite` | `startup()` を呼ぶ | `metadata_committer` と `tree_writer` がある |
| TU-52-53 | TU-52-40 のイメージ、`access=kReadOnly` | `startup()` を呼ぶ | `metadata_committer` と `tree_writer` が無い |
| TU-52-54 | TU-52-40 のイメージで、Unallocated Space Bitmap の Space Bitmap Descriptor の Descriptor Tag の Checksum を壊す、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-55 | TU-52-54 のイメージ、`access=kReadOnly` | `startup()` を呼ぶ | 成功し、解析の失敗の記録が無い（Unallocated Space Bitmap を読まない） |
| TU-52-56 | TU-52-40 のイメージで、System Stream Directory に Unique ID Mapping Data Stream を足す、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-57 | TU-52-40 のイメージで、ファイルの Extended File Entry に Stream Directory ICB を持たせる、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-58 | TU-52-40 のイメージで、ファイル 2 件の UniqueID を同じにする、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-59 | TU-52-40 のイメージで、Metadata File の Extended File Entry の Descriptor Tag の Checksum を壊す、`access=kReadWrite` | `startup()` を呼ぶ | 成功し、`is_writable` が真 |
| TU-52-60 | TU-52-59 のイメージで、Unallocated Space Bitmap の Descriptor Tag の Checksum も壊す、`access=kReadWrite` | `startup()` を呼ぶ | `kReadOnly` を返す |
| TU-52-61 | 読み書きできるマウント。エクステント数の上限を 1 にした `Flusher` で、`EXTERN.TXT` の離れた 2 か所に書いた（書き出すと上限を超える） | `shutdown()` に `Flusher` を渡す | `false` を返し（書き出しの失敗）、それでも `kStopped` へ進む |
| TU-52-67 | 記録できる BD-RE のイメージ。BD Write Feature が Current でないドライブ | 既定の指定で `startup()` を呼ぶ | 読み取り専用のマウントになり、理由（`the drive cannot write the disc`）が INFO に出る |
| TU-52-68 | 同上 | `-o rw` で `startup()` を呼ぶ | `kReadOnly` で失敗する |
| TU-52-69 | 記録できる BD-RE のイメージ。Real Time Streaming Feature の Current と SW がどちらも真のドライブ | `startup()` の後、`FileSystemHandle` の `MetadataCommitter` で 1 ECC ブロックを割り当てて `write_data()` を呼ぶ | Streaming の `WRITE(12)` が 1 件ある |
| TU-52-70 | 同上。`-o verify_data` | 同上 | Streaming の `WRITE(12)` が無い |
| TU-52-71 | 記録できる BD-RE のイメージ。Real Time Streaming Feature を持たないドライブ | 同上 | Streaming の `WRITE(12)` が無い |
| TU-52-72 | `TZ` が `JST-9` | `standard_utc_offset_minutes()` | 540 |
| TU-52-73 | `TZ` が `EST5EDT` | 同上 | −300（夏時間を含まない） |
| TU-52-74 | `can_vnr` が真のドライブ。BD-R。既定の指定 | `data_write_mode_of()` を呼ぶ | `kVnr` |
| TU-52-75 | 同上。`-o verify_data` | 同上 | `kVerified` |
| TU-52-76 | `can_stream` だけが真のドライブ。BD-R | 同上 | `kVerified` |
| TU-52-77 | `can_stream` が真のドライブ。BD-RE。既定の指定 | 同上 | `kStreaming` |
| TU-52-78 | `can_vnr` だけが真のドライブ。BD-RE | 同上 | `kVerified` |
| TU-52-79 | 物理フォーマットと論理フォーマットを終えた仮想 BD-R、指定なし | `startup()` を呼ぶ | 成功し、`is_writable` が真 |
| TU-52-80 | 同上、`access=kReadWrite` | `startup()` を呼ぶ | 成功し、`is_writable` が真 |
| TU-52-81 | 同上、指定なし | `startup()` を呼ぶ | `drive_free_blocks` が `MetadataCommitter::free_blocks()` と同じ値 |
| TU-52-82 | 同上で、READ TRACK INFORMATION が失敗する、指定なし | `startup()` を呼ぶ | 成功し、`is_writable` が偽 |
| TU-52-83 | TU-52-79 の前提で、`-o ro` を指定した | `startup()` を呼ぶ | 成功し、`is_writable` が偽 |
| TU-52-84 | TU-52-82 の前提で、ログの水準が WARNING より上 | `startup()` を呼ぶ | 成功し、解析の失敗が記録される |
| TU-52-85 | 識別鍵の無い記録できる BD-RE、`-o rw`、`journal_dir`は一時ディレクトリの下の無いパス | `startup()` を呼ぶ | ジャーナルは識別鍵を待つ状態で、残っていたジャーナルは無い。置き場所が作られ、中は空 |
| TU-52-86 | 同上で`journal_dir`が空 | `startup()` を呼ぶ | 読み書きできるマウントになり、ジャーナルは無い |
| TU-52-87 | 同上で`journal_dir`がファイル | `startup()` を呼ぶ | 読み書きできるマウントになり、ジャーナルは無い |
| TU-52-88 | 同上で`-o ro` | `startup()` を呼ぶ | ジャーナルは無く、置き場所を作らない |
| TU-52-89 | 識別鍵の無い BD-RE で、マウントから識別鍵を記録させ、書き込まれたデータを 1 つ書いたまま止めた（ジャーナルが残る） | `-o rw` で`startup()`を呼び、`start_journal()`を呼ぶ | 残っていたジャーナルがあり、当てるレコードが 1 つ。ジャーナルは使っている状態 |
| TU-52-90 | 同上（LVID は Open のまま） | `startup()`の後に、何も記録せずに LVID を閉じる | LVID が Close になる（残っていたジャーナルのマウントは Close の値を持つ） |
| TU-52-91 | 同上 | `-o ro` で`startup()`を呼ぶ | 残っているジャーナルの WARNING を出す |
| TU-52-92 | 同上で、別のマウントがそのジャーナルの`lock`を持つ | `-o rw` で`startup()`を呼ぶ | 読み書きできるマウントになり、ジャーナルは無い |
| TU-52-93 | 識別鍵のあるディスクで、置き場所に書き込めない（0500） | `-o rw` で`startup()`を呼び、`start_journal()`を呼ぶ | ジャーナルは使わない状態で、作れない旨の WARNING を出す |
| TU-52-94 | `journal_dir`がほかのユーザーの所有（`/`。root で実行するときは飛ばす） | `-o rw` で`startup()`を呼ぶ | `kPermissionDenied` |
| TU-52-95 | 識別鍵の形式の版が 2 のディスク | `-o rw` で`startup()`を呼ぶ | 読み書きできるマウントになり、ジャーナルは無い。読めない旨の WARNING を出す |
| TU-52-96 | 同上 | `-o ro` で`startup()`を呼ぶ | マウントでき、残っているジャーナルの WARNING を出さない |
| TU-52-97 | 識別鍵のあるディスクで、置き場所にそのジャーナルが無い | `-o ro` で`startup()`を呼ぶ | マウントでき、残っているジャーナルの WARNING を出さない |
| TU-52-98 | TU-52-89 と同じくジャーナルが残っていて、LVID が Close のディスク | `startup()`の後に、何も記録せずに LVID を閉じる | LVID を書かない |
| TU-52-99 | 識別鍵のある BD-RE。ファイルを作り、データを書き直し、別のファイルを消す記録 | 記録の何回目かの書き込みの前で止めることを、最後の書き込みまで 1 回ずつ変えて、`startup()`を呼び、アンマウントする | どこで止めても、使用中だがどこからも指されないブロックが残らず、解析の失敗が無い |
| TU-52-100 | Metadata File を伸ばす記録の、Metadata File の File Entry を、ジャーナルには書き、ディスクには書いていない | `startup()`の後に、もう一度 Metadata File を伸ばす記録をする | 記録したファイルがすべて読める |
| TU-52-101 | データを割り当てて Unallocated Space Bitmap を書いた後に止めた | `startup()`の後に、何も記録せずに LVID を閉じる | LVID の Free Space Table の値が、ディスクの Space Bitmap の空きの数と同じ |
| TU-52-102 | 空きに戻す候補が残り、LVID が Close のディスク | `startup()`を呼ぶ | Space Bitmap を書かない |
| TU-52-103 | 途中のメタデータの上書きのレコードがあり、その中身でも、ディスクの中身でもルートを読めない | `startup()`を呼ぶ | 読めない理由の`Error`を返し（`kJournalNotApplied`でない）、ジャーナルの名前を変えない |
| TU-52-104 | 途中のメタデータの上書きのレコードの中身ではルートを読めず、ディスクの中身では解析の失敗が 1 件ある | 指定なしで`startup()`を呼ぶ | `kDiscNotRecovered`。ジャーナルの名前を変えない |
| TU-52-105 | 空きに戻す候補と、途中のメタデータの上書きのレコードが残っている | `startup()`と`start_journal()`を呼ぶ | 読み書きできるマウントになり、`WRITE(12)`を 1 回も発行しない |
| TU-52-106 | 途中のレコードも候補も無いジャーナルが残っている | `startup()`を呼ぶ | ボリュームを 1 回だけ読む |
| TU-52-107 | TU-52-99 の記録を何回目かの書き込みの前で止め、その書き込みの ECC ブロックが、書くまで読めない | `startup()`を呼び、アンマウントする | どこで止めても、読み書きできるマウントになり、使用中だがどこからも指されないブロックが残らず、解析の失敗が無い |
| TU-52-108 | 記録の途中で止まり、Physical Partition と Metadata Partition の両方に、使用中だがどこからも指されないブロックがある。`startup()`の後のアンマウントの何回目かの書き込みの前で止めることを、最後の書き込みまで 1 回ずつ変えた | もう一度`startup()`を呼び、アンマウントする | どこで止めても、使用中だがどこからも指されないブロックが残らない |
| TU-52-109 | 空きに戻す候補が残り、ジャーナルのディレクトリにファイルを作れない（root で実行するときは飛ばす） | `startup()`を呼び、アンマウントする | ジャーナルは使わない状態で、候補のブロックがディスクの Space Bitmap で空きになる |
| TU-52-110 | 空きに戻す候補が残り、Metadata File の File Entry が壊れていて Metadata Mirror File を使う | `startup()`を呼ぶ | 読み書きできるマウントになる |
| TU-52-111 | 空きに戻す候補が残っている | `startup()`の後に、返した`PartitionMapper`で Metadata Partition のブロックを変換する | 変換できる |
| TU-52-113 | 途中のメタデータの上書きのレコードの中身では解析の失敗があり、ディスクの中身では記録できる | 指定なしで`startup()`を呼ぶ | `kJournalNotApplied`。ジャーナルの名前を変えない |
| TU-52-114 | 同上 | `recovers_partially`で`startup()`を呼び、アンマウントする | 読み書きできるマウントになり、`.rejected-`のジャーナルが残り、表の中身をディスクに書かない |
| TU-52-115 | 書き換えられていて、解析の失敗が 1 件あるディスク | 指定なしで`startup()`を呼ぶ | 読み取り専用でマウントでき、ジャーナルの名前を変えない |
| TU-52-116 | クローズドセッションが 2 つの BD-R で、置き場所に別の識別鍵のジャーナルがある | 指定なしで`startup()`を呼ぶ | マウントでき、`medium_blocks`が最後のセッションの終わり |
| TU-52-117 | 当てるジャーナルが残り、解析の失敗が 1 件あるディスク | 指定なしで`startup()`を呼ぶ | 理由と置き場所を含む`kDiscNotRecovered`。`WRITE(12)`を発行せず、置き場所を変えない |
| TU-52-118 | 同上 | `-o rw`で`startup()`を呼ぶ | `kDiscNotRecovered` |
| TU-52-119 | 同上 | `recovers_partially`で`startup()`を呼ぶ | `kDiscNotRecovered`。ジャーナルの名前を変えない |
| TU-52-120 | 同上 | `-o ro`で`startup()`を呼ぶ | マウントでき、残っているジャーナルの WARNING を出す |
| TU-52-121 | ディスクのログが壊れたジャーナルが残り、解析の失敗が 1 件あるディスク | 指定なしで`startup()`を呼ぶ | `kDiscNotRecovered` |
| TU-52-122 | 当てるジャーナルが残り、ドライブが書き込みに対応していない | 指定なしで`startup()`を呼ぶ | `kDiscNotRecovered` |
| TU-52-123 | 当てるジャーナルが残り、1 つのディレクトリが 2 つの名前から参照されるディスク | 指定なしで`startup()`を呼ぶ | 読み書きできるマウントになり、`second_names`に 2 つ目の名前がある |
| TU-52-124 | 書き換えられていて、1 つのディレクトリが 2 つの名前から参照されるディスク | 指定なしで`startup()`を呼ぶ | 読み取り専用でマウントでき、ジャーナルの名前を変えない |
| TU-52-125 | 別のマウントがジャーナルを使っていて、解析の失敗が 1 件あるディスク | 指定なしで`startup()`を呼ぶ | 読み取り専用でマウントできる |
| TU-52-126 | 当てるジャーナルが残り、解析の失敗が 1 件あるディスク。ボリュームを読む前の照合では、識別鍵を読めない | 指定なしで`startup()`を呼ぶ | `kDiscNotRecovered` |

> **番号 TU-52-65・TU-52-66 は欠番とし、再利用しない。**`FileSystemHandle::max_extents` を削除した。

> **番号 TU-52-112 は欠番とし、再利用しない。** マウント中に Space Bitmap を書かなくなった。書けないときは TU-83-368・TU-86-226 が確かめる。

> **番号 TU-52-13 は欠番とし、再利用しない。**非対応フォーマットではマウントが失敗し、`FileSystemHandle::medium_blocks` を確かめる対象が無くなった。

## mount_journal（`mount_journal.cpp`）

TU-113。マウントで残っていたジャーナルを当て、使うジャーナルを決めて始める関数。仮想ディスクをマウントしてすぐに止め、ジャーナルを残して確かめる。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-113-01 | 置き場所にジャーナルが無い | `recover_leftover_journal()` | 値なし。コマンドを発行しない |
| TU-113-02 | 置き場所にジャーナルがあり、ボリュームの無いディスク | 同上 | ジャーナルも失敗も無い |
| TU-113-03 | 置き場所にジャーナルがあり、Metadata Partition の無いディスク | 同上 | 同上 |
| TU-113-04 | Metadata File の File Entry を読めない | 同上 | Mirror の識別鍵のジャーナルを当てる |
| TU-113-05 | Metadata File と Mirror の File Entry を読めない | 同上 | ジャーナルも失敗も無い |
| TU-113-06 | 別の識別鍵のジャーナルだけがある | 同上 | ジャーナルは無い |
| TU-113-07 | 途中のメタデータの上書きのレコードが 1 つある | 同上 | 復旧した中身の表にその ECC ブロックがある |
| TU-113-08 | 置き場所がほかのユーザーの所有 | 同上 | 失敗が`kPermissionDenied` |
| TU-113-09 | 誰でも書ける置き場所で、許可を変えられない | 同上 | 失敗が`kJournalNotApplied` |
| TU-113-10 | BD-R | 同上 | 続けて使うディスクの状態に、記録済みのブロックの数がある |
| TU-113-11 | BD-R で、トラックを読めない | 同上 | 失敗が`kJournalNotApplied` |
| TU-113-12 | ディスクのログが壊れている | `startup()` | `kJournalNotApplied`。置き場所を変えず、ディスクに書かない |
| TU-113-13 | 同上 | `recovers_partially`で`startup()`と`start_journal()` | WARNING を出し、`.rejected-`に残し、新しいジャーナルを使う |
| TU-113-14 | 同上で、名前を変えられない（root で実行するときは飛ばす） | 同上 | `kJournalNotApplied` |
| TU-113-15 | 置き場所がほかのユーザーの所有 | `recovers_partially`で`settle_journal()` | `kPermissionDenied`。名前を変えない |
| TU-113-16 | 書き換えられたディスク | `startup()`と`start_journal()` | `.rejected-`に残し、新しいジャーナルを使う |
| TU-113-17 | 同上で、名前を変えられない（root で実行するときは飛ばす） | `startup()` | 読み書きできるマウントになり、ジャーナルは無く、WARNING を出す |
| TU-113-18 | 残っているジャーナルを照合していない | `settle_journal()` | `kJournalNotApplied` |
| TU-113-19 | 戻せなかったレコードが 1 つ | `start_journal()` | 理由にそのレコードと置き場所を含む`kJournalNotApplied`。ジャーナルのファイルを増やさない |
| TU-113-20 | 同上 | `recovers_partially`で`start_journal()` | `.rejected-`に残し、続けて使う |
| TU-113-21 | 同上で、`.rejected-`を作れない（root で実行するときは飛ばす） | 同上 | `kJournalNotApplied` |
| TU-113-22 | 途中で戻すのをやめた | 同上 | ジャーナルは停止している |
| TU-113-23 | 識別鍵が無い | `start_journal()` | 成功し、ジャーナルを作らない |
| TU-113-24 | 誰でも書ける置き場所で、許可を変えられず、ジャーナルを開いていない | `recovers_partially`で`settle_journal()` | `.rejected-`に残し、新しいジャーナルを用意する |
| TU-113-25 | 変更を戻しても 2 つ目の名前が残った | `start_journal()` | 置き場所を含む`kDiscNotRecovered`。置き場所を変えない |
| TU-113-26 | 同上 | `recovers_partially`で`start_journal()` | 同上 |
| TU-113-27 | 途中のメタデータの上書きのレコードが 1 つある | `recover_leftover_journal()` | 続けて使うジャーナルに、復旧した中身を残さない |

## UnmountEndpoint

TU-122。`rurifs-umount` へアンマウントの結果を知らせる接続口。失敗させる行のほかは、本物のソケット（`PosixSocketCalls`）でつなぐ。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-122-01 | 開いた接続口につないだ | `stop_accepting()`・`set_outcome()` の後に壊す | つないだ側が `message_of()` の文を受ける |
| TU-122-02 | 同上 | `stop_accepting()` の後、`set_outcome()` をせずに壊す | つないだ側の受信が 0 以下（文が届かない） |
| TU-122-03 | 開いた接続口で `stop_accepting()` した | つなぐ | つながらない |
| TU-122-04 | 名前を付けられない | `open()` | `kHostIo` |
| TU-122-05 | ソケットを作れない | `open()` | `kHostIo` |
| TU-122-06 | 待ち受けられない | `open()` | `kHostIo` |
| TU-122-07 | 開いていない | `stop_accepting()` | 何も呼ばない |
| TU-122-08 | 接続口を開けない | `open_unmount_endpoint()` | WARNING が 1 行出る |
| TU-122-09 | TU-122-08 と同じで、ログの水準が ERROR | `open_unmount_endpoint()` | 何も出ない |
| TU-122-10 | 接続口を開ける | `open_unmount_endpoint()` | その取り付け元の接続口につなげて、ログに何も出ない |
| TU-122-11 | セッションループが 0、メディア交換なし、書き出しに成功 | `unmount_outcome_of()` | `kSucceeded` |
| TU-122-12 | セッションループがシグナルの番号 | 同上 | `kSucceeded` |
| TU-122-13 | セッションループが負の値 | 同上 | `kSessionFailed` |
| TU-122-14 | メディア交換を検出した | 同上 | `kMediumChanged` |
| TU-122-15 | 開いた接続口に 2 つつないだ | `stop_accepting()`・`set_outcome()` の後に壊す | 両方が文を受ける |
| TU-122-16 | 書き出しに失敗し、ほかの 2 つも起きた | `unmount_outcome_of()` | `kNotFlushed` |

## parse_cap_sys_admin

TU-53。`/proc/<pid>/status` 形式のテキストから `CapEff:` 行を読み、
`CAP_SYS_ADMIN`（bit 21）が立っているかを判定する。`fuse_req_ctx()` が
capability を含まないため、この判定を別に行う (F-15)。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-53-01 | `CapEff:\t0000000000200000\n` を含むストリーム（bit 21 が立っている） | `parse_cap_sys_admin()` を呼ぶ | `true` を返す |
| TU-53-02 | `CapEff:\t0000000000000000\n` を含むストリーム | 同上 | `false` を返す |
| TU-53-03 | `CapEff:` 行が無いストリーム | 同上 | `false` を返す（安全側） |
| TU-53-04 | 空のストリーム | 同上 | `false` を返す |
| TU-53-05 | `CapEff:\tffffffffffffffff\n`（全ビット） | 同上 | `true` を返す |
| TU-53-06 | `CapEff:\tnothex\n`（16進数として解釈できない値） | 同上 | `false` を返す |
| TU-53-07 | 呼び出し元プロセス自身の pid | `has_cap_sys_admin(getpid())` を呼ぶ | クラッシュせずに戻る（`/proc` に依存するため値そのものは検証しない。パース本体は TU-53-01〜06 で検証済み） |
| TU-53-08 | 存在しない pid（`-1`） | `has_cap_sys_admin(-1)` を呼ぶ | `false` を返す |

## FuseAdapter

TU-54。`fuse_req_t` を要する経路（`ReplySink`・`main.cpp` の `on_` で始まる関数と `main`）は対象外とし、
`FakeReplySink` を注入し、`fuse_req_t` を実体化せずに検証する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-54-01 | 存在する子（`file.txt`） | `do_lookup()` を呼ぶ | 子の ino を含む `fuse_entry_param` を応答する |
| TU-54-02 | 存在しない子名 | `do_lookup()` を呼ぶ | `kNotFound` を応答する |
| TU-54-03 | 存在する ino | `do_getattr()` を呼ぶ | ノードの属性と `attr_timeout_sec` を応答する |
| TU-54-04 | 存在しない ino | `do_getattr()` を呼ぶ | `kNotFound` を応答する |
| TU-54-05 | シンボリックリンクの ino | `do_readlink()` を呼ぶ | リンク先の文字列を応答する |
| TU-54-06 | 通常ファイルの ino | `do_readlink()` を呼ぶ | エラーを応答する |
| TU-54-07 | 書き出しを持たない `FuseAdapter`（読み取り専用のマウント）。`fuse_file_info.flags = O_WRONLY` | `do_open()` を呼ぶ | `FileSystem` を呼ぶ前に `kReadOnly` を応答する |
| TU-54-08 | `fuse_file_info.flags = O_RDONLY`、存在する ino | `do_open()` を呼ぶ | 成功を応答する |
| TU-54-09 | `fuse_file_info.flags = O_RDONLY`、存在しない ino | `do_open()` を呼ぶ | `kNotFound` を応答する |
| TU-54-10 | immediate allocation のファイル | `do_read()` を呼ぶ | embedded data を応答する |
| TU-54-11 | 存在しない ino | `do_read()` を呼ぶ | `kNotFound` を応答する |
| TU-54-12 | ディレクトリの ino | `do_opendir()` の後 `do_readdir()` を呼ぶ | `opendir()` が保持した `Snapshot` を使って列挙する |
| TU-54-13 | 2 子を持つディレクトリ | `do_readdirplus()` を呼ぶ | 各エントリの属性が `do_getattr()` と同じ `AttrPolicy` 経路で埋まる |
| TU-54-14 | 存在しない ino | `do_readdir()` を呼ぶ | `kNotFound` を応答する |
| TU-54-15 | バッファサイズ 1 バイト | `do_readdir()` を呼ぶ | 最初のエントリで打ち切り、空バッファを応答する |
| TU-54-16 | 存在しない ino | `do_readdirplus()` を呼ぶ | `kNotFound` を応答する |
| TU-54-17 | バッファサイズ 1 バイト | `do_readdirplus()` を呼ぶ | 最初のエントリで打ち切り、空バッファを応答する |
| TU-54-18 | 子の ino がノード表に無い（壊れた FID） | `do_readdirplus()` を呼ぶ | その子を読み飛ばし、列挙全体は失敗しない |
| TU-54-19 | 任意のツリー | `do_statfs()` を呼ぶ | `struct statvfs` を応答する |
| TU-54-20 | Extended Attribute を持たないノード | `user.foo` を指定して `do_getxattr()` を呼ぶ | `kNoXattr` を応答する |
| TU-54-21 | Extended Attribute を持たないノード、`size=0` | `do_listxattr()` を呼ぶ | `xattr_size(0)` を応答する |
| TU-54-22 | 存在しない ino | `do_listxattr()` を呼ぶ | `kNotFound` を応答する |
| TU-54-23 | `user.foo` を持つノード、`size` が名前一覧より大きい | `do_listxattr()` を呼ぶ | `"user.foo\0"` を応答する |
| TU-54-24 | `user.foo` を持つノード、`size=1`（名前一覧より小さい） | `do_listxattr()` を呼ぶ | `kBufferTooSmall` を応答する |
| TU-54-25 | 存在しない ino | `do_getxattr()` を呼ぶ | `kNotFound` を応答する |
| TU-54-26 | `user.foo` を持つノード、値が収まる大きさ | `do_getxattr()` を呼ぶ | 値のバイト列を応答する |
| TU-54-27 | `user.foo` を持つノード、`size=0` | `do_getxattr()` を呼ぶ | 必要バイト数を応答する |
| TU-54-28 | 未知の名前、`size=0` | `do_getxattr()` を呼ぶ | `kNoXattr` を応答する |
| TU-54-29 | データ上に既に居る位置 | `do_lseek()` を呼ぶ（`SEEK_DATA`） | 渡したオフセットをそのまま応答する |
| TU-54-30 | 存在しない ino | `do_lseek()` を呼ぶ | `kNotFound` を応答する |
| TU-54-31 | 任意 | `do_forget()` を呼ぶ | `none` を応答する |
| TU-54-32 | 書き出しを持たない `FuseAdapter`（読み取り専用のマウント） | `do_flush()` を呼ぶ | 成功（`errno=0`）を応答する |
| TU-54-33 | 任意 | `do_release()` を呼ぶ | 成功（`errno=0`）を応答する |
| TU-54-34 | 書き出しを持たない `FuseAdapter`（読み取り専用のマウント） | `do_fsync()` を呼ぶ | 成功（`errno=0`）を応答する |
| TU-54-35 | 任意 | `reply_readonly()` を呼ぶ | `kReadOnly` を応答する |
| TU-54-36 | ディレクトリを子に持つディレクトリ | `do_readdir()` を呼ぶ | ディレクトリの子を含めて列挙する（`d_type` の出し分けの True 側） |
| TU-54-37 | ファイルの末尾より前の位置 | `do_lseek()` を呼ぶ（`SEEK_HOLE`） | ファイルサイズを応答する |
| TU-54-38 | `capable` の全ビットが立っている | `negotiate_want()` を呼ぶ | `want` が要求ビット集合と一致する |
| TU-54-39 | `capable` が一部のビットしか立っていない | `negotiate_want()` を呼ぶ | `want` が `capable` の範囲を超えない |
| TU-54-40 | `capable == 0` | `negotiate_want()` を呼ぶ | `want == 0` |
| TU-54-41 | `FakeReplySink::open()` が非0を返す | `do_opendir()` を呼ぶ | 確保した `Snapshot` を解放し、`releasedir` を待たない |
| TU-54-42 | ローカルで組み立てた `fuse_conn_info` | `configure_connection()` を呼ぶ | `conn.want` が `negotiate_want()` と同じ期待ビット集合になり、`conn.max_write == kEccBlockSize` になる |
| TU-54-43 | `conn.want` に `negotiate_want()` の要求集合に含まれないビット（`FUSE_CAP_POSIX_LOCKS`）を事前に立てた `fuse_conn_info` | `configure_connection()` を呼ぶ | 事前に立てたビットが残ったまま、期待ビット集合が OR で追加される（`|=` を `=` に退行させると落ちる） |
| TU-54-44 | `FakeReplySink::open()` が成功を返す | `do_opendir()` の後 `do_releasedir()` を呼ぶ | `do_opendir()` の直後に `Snapshot` の参照カウント（`use_count()`）が 1 増え、`do_releasedir()` の後に元の値へ戻る |
| TU-54-45 | 更新日時が 1970-01-01 UTC の 0.5 秒前、アクセス日時が 2026-09-26 09:10:19.013285 UTC のノード | `do_getattr()` を呼ぶ | `st_mtim` が `tv_sec == -1`・`tv_nsec == 500000000`、`st_atim` が `tv_sec == 1790413819`・`tv_nsec == 13285000` になる（秒未満が常に 0 以上 10^9 未満で渡る） |
| TU-54-46 | 読み取り専用で開けるファイル | `do_open()` の後 `do_release()` を呼ぶ | `do_open()` がファイルハンドルに先読みの状態を持たせ、`do_release()` が解放する（ASan でリークが無い） |
| TU-54-47 | `FakeReplySink::open()` が失敗を返す | `do_open()` を呼ぶ | 確保した先読みの状態をその場で解放し、ファイルハンドルを 0 に戻す |
| TU-54-48 | 開いたファイルを先頭から順に読む | `do_read()` を 2 回呼ぶ | 2 回目の応答の後、続く 256 KiB（最初の先読み量）の ECC ブロックがキャッシュへ先読みされている |
| TU-54-49 | 媒体の外を指すエクステントを持つファイル | `do_read()` を呼ぶ | `EIO` を応答し、`FuseAdapter` に渡した `Logger` に ERROR のログが 1 件出る |
| TU-54-50 | 読み出しエラーを注入したブロックを指すエクステントを持つファイル | `do_read()` を呼ぶ | `EIO` を応答し、`FuseAdapter` に渡した `Logger` に、そのブロックの LBA を含む ERROR のログが 1 件出る |
| TU-54-51 | メディア交換を検出した `DeviceIoLock` の上の `FileSystem` | `do_lookup`・`do_getattr`・`do_readlink`・`do_open`・`do_read`・`do_opendir`・`do_readdir`・`do_readdirplus`・`do_getxattr`・`do_listxattr`・`do_lseek` を呼ぶ | どれも `EIO` を応答する |
| TU-54-52 | 同上 | `do_statfs`・`do_release`・`do_releasedir`・`do_forget`・`do_flush`・`do_fsync` を呼ぶ | それぞれメディア交換の前と同じ応答を返す |
| TU-54-53 | `capable` に要求する capability のビットをすべて立てた `fuse_conn_info` | `do_init()` を呼ぶ | INFO の行が 1 行出て、要求した capability のマクロ名をすべて含む |
| TU-54-54 | `capable` から `FUSE_CAP_ASYNC_READ` だけを落とした `fuse_conn_info` | `do_init()` を呼ぶ | `FUSE_CAP_ASYNC_READ` が行の `not supported:` の後にあり、`FUSE_CAP_EXPORT_SUPPORT` がその前にある |
| TU-54-55 | `capable == 0` の `fuse_conn_info` | `do_init()` を呼ぶ | INFO の行が 1 行出る |
| TU-54-56 | ログレベルが WARN の `Logger` を渡した `FuseAdapter` | `do_init()` を呼ぶ | 行が出ない |
| TU-54-57 | 書き出しを持つ `FuseAdapter`。`flags = O_RDWR` | `do_open()` を呼ぶ | 成功を応答する |
| TU-54-58 | 書き出しを持つ `FuseAdapter`。`flags = O_WRONLY \| O_TRUNC` | `do_open()` を呼ぶ | `kReadOnly` を応答する（切り詰めは受け付けない） |
| TU-54-59 | 書き出しを持つ `FuseAdapter` | ファイルの位置 0 に 100 バイトで `do_write()` を呼ぶ | 100 を書き込みの応答で返し、`FileSystem::read_file()` で書いた内容が読める |
| TU-54-60 | 書き出しを持たない `FuseAdapter`（読み取り専用のマウント） | `do_write()` を呼ぶ | `kReadOnly` を応答する |
| TU-54-61 | 書き出しを持つ `FuseAdapter` | 負の位置で `do_write()` を呼ぶ | `EINVAL` を応答する |
| TU-54-62 | 書き出しを持つ `FuseAdapter` | ディレクトリの ino へ `do_write()` を呼ぶ | `kIsDirectory` の errno を応答する |
| TU-54-63 | 書き出しを持つ `FuseAdapter`。メディア交換を検出した後 | `do_write()` を呼ぶ | `EIO` を応答し、dirty 層に載せない |
| TU-54-64 | 書き出しを持つ `FuseAdapter`。書いた後 | `do_fsync()` を呼ぶ | 0 を応答し、ディスクへの書き込み（`WRITE(12)`）を発行しない |
| TU-54-67 | 書き出しを持つ `FuseAdapter`。`flush_interval` 1 秒。`WRITE(12)` が失敗するエラー注入をして書き、`flush_interval` の後の書き出しが失敗した（エラー状態が立っている） | `do_flush()` を呼ぶ | `EIO` を応答する |
| TU-54-68 | TU-54-67 と同じくエラー状態が立っている | `do_fsync()` を呼ぶ | `EIO` を応答する |
| TU-54-69 | 書き出しを持つ `FuseAdapter`。エラー状態が立っていない | `do_flush()` を呼ぶ | 0 を応答する |
| TU-54-70 | 書き出しを持つ `FuseAdapter`。`dirty_limit` 64 KiB。60 KiB を書いた。書き出しのスレッドは動いていない | 60 KiB で `do_write()` を呼ぶ | 応答せずに抜け、データは dirty 層に載る（総量 120 KiB） |
| TU-54-71 | 書き出しを持つ `FuseAdapter`。`dirty_limit` 128 KiB。書き出しのスレッドを起こした | ファイルの先頭から 64 KiB で `do_write()` を呼ぶ | `fsync(2)` をしなくても書き出される（`on_written()` の知らせ） |
| TU-54-72 | 書き出しを持つ `FuseAdapter`。`dirty_limit` 64 KiB。60 KiB を書いた。書き出しのスレッドを起こしていない | 60 KiB で `do_write()` を呼び、続けて `do_read()` を呼ぶ | `do_write()` は応答せずに抜け、`do_read()` は応答される。書き出しのスレッドを起こすと write の応答（60 KiB）が届く |
| TU-54-74 | 書き出しを持つ `FuseAdapter` | サイズを 300 にする `do_setattr()` | 変えた属性（サイズ 300）で応答する |
| TU-54-75 | 書き出しを持たない `FuseAdapter` | `do_setattr()` | `EROFS` |
| TU-54-76 | 書き出しを持つ `FuseAdapter` | ディレクトリのサイズを変える `do_setattr()` | `EISDIR`（編集の失敗を errno で返す） |
| TU-54-77 | 書き出しを持つ `FuseAdapter` | 負のサイズの `do_setattr()` | `EINVAL` |
| TU-54-78 | 書き出しを持つ `FuseAdapter` | モード 0 で 4096 バイトの `do_fallocate()` | 0 で応答し、サイズが 4096 |
| TU-54-79 | 書き出しを持たない `FuseAdapter` | `do_fallocate()` | `EROFS` |
| TU-54-80 | 書き出しを持つ `FuseAdapter` | 負のオフセットと、長さ 0 の `do_fallocate()` | どちらも `EINVAL` |
| TU-54-81 | 書き出しを持つ `FuseAdapter` | `FALLOC_FL_UNSHARE_RANGE` の `do_fallocate()` | `EOPNOTSUPP` |
| TU-54-82 | なし | カーネルの fallocate のモード（0・`KEEP_SIZE`・`PUNCH_HOLE` と `KEEP_SIZE`・`ZERO_RANGE`・`ZERO_RANGE` と `KEEP_SIZE`）を `fallocate_mode_of()` に渡す | それぞれに対応する `FallocateMode` |
| TU-54-83 | なし | `UNSHARE_RANGE` と、`KEEP_SIZE` の無い `PUNCH_HOLE` を `fallocate_mode_of()` に渡す | `kUnsupported` |
| TU-54-84 | 全項目を持つ `stat` | 全項目のフラグと、フラグなしで `attr_change_of()` を呼ぶ | 前者は全項目（日時はマイクロ秒に切り捨て）を持ち、後者はどれも持たない |
| TU-54-85 | なし | `ATIME_NOW`・`MTIME_NOW` で `attr_change_of()` を呼ぶ | 2 つの日時が渡した今の時刻 |
| TU-54-86 | 書き出しを持つ `FuseAdapter`。メディアの交換を検出した | `do_setattr()` | `EIO`（`kMediaChanged`） |
| TU-54-87 | 同上 | `do_fallocate()` | `EIO`（`kMediaChanged`） |
| TU-54-88 | 書き出しの間隔 1 秒で動いている `FuseAdapter` | 所有者を変える `do_setattr()` | 間隔の後に記録していない編集が無くなる（書き出しのスレッドに編集を知らせる） |
| TU-54-89 | `conn.want` に `FUSE_CAP_ATOMIC_O_TRUNC`（libfuse の既定値）を立てた `fuse_conn_info` | `configure_connection()` を呼ぶ | `FUSE_CAP_ATOMIC_O_TRUNC` が下りる（カーネルが切り詰めを `setattr` で送る） |
| TU-54-90 | なし | `COLLAPSE_RANGE` と `INSERT_RANGE` を `fallocate_mode_of()` に渡す | `kUnsupported` |
| TU-54-91 | `flush_interval` 0 の書き出しの間に編集で書いた範囲を捨て、書き直しが `Turn` を待っている `FuseAdapter` | 同じファイルのサイズを変える `do_setattr()` | 応答せずに抜け、書き直しの後に変えた属性で応答する |
| TU-54-92 | 同上 | 同じファイルの `do_fallocate()` | 応答せずに抜け、書き直しの後に 0 で応答する |
| TU-54-93 | 同上 | 同じファイルの許可を変える `do_setattr()` | その場で応答する |
| TU-54-94 | 読み取り専用のマウント（`NamespaceEditor` が無い） | 名前空間を変える `do_` のそれぞれを呼ぶ | どれも `EROFS` |
| TU-54-95 | 読み書きできるマウント | `do_create()` | `create` の応答で、属性が作ったファイルで、`fh` が 0 でない |
| TU-54-96 | 同上 | `do_mkdir()`・`do_symlink()`・`do_link()` | `entry` の応答で、属性がそれぞれのノード |
| TU-54-97 | 同上 | `do_unlink()`・`do_rmdir()`・`do_rename()` | 0 の応答 |
| TU-54-98 | 同上 | 既にある名前へ `do_create()` | `EEXIST` |
| TU-54-99 | 同上 | `RENAME_EXCHANGE` で `do_rename()` | `EINVAL` |
| TU-54-100 | 同上 | `RENAME_NOREPLACE` で既にある名前へ | `EEXIST` |
| TU-54-101 | 同上 | file を `do_open()` してから `do_unlink()`、`do_read()`・`do_write()` | 読み書きできる |
| TU-54-102 | 前提 TU-54-101 の後 | `do_release()` | ノードが木に無い |
| TU-54-103 | `sink_.open()` が失敗する | file を `do_open()` してから `do_unlink()` | ノードが木に無い（開いている数を戻す） |
| TU-54-104 | 読み書きできるマウント | `do_mkdir()` の後に記録していない編集 | 書き出しに親の編集が知らされている（`on_edited`） |
| TU-54-105 | メディアが交換された | `do_create()` | `EIO`（`kMediaChanged`） |
| TU-54-106 | 読み書きできるマウント | 無いノードを `do_open()` | `ENOENT` |
| TU-54-107 | 同上 | 既にある名前へ `do_mkdir()` | `EEXIST` |
| TU-54-108 | `sink_.create()` が失敗する | `do_create()` の後に、作ったファイルを `do_unlink()` | 作ったノードが木に無い（開いている数を戻す） |
| TU-54-109 | `conn.want` に `FUSE_CAP_SPLICE_READ`（libfuse の既定値）を立て、`capable` の全ビットが立った `fuse_conn_info` | `configure_connection()` を呼ぶ | `FUSE_CAP_SPLICE_READ` が下りる（要求を `read()` で受け取る） |
| TU-54-110 | 読み書きできるマウント | `do_setxattr()` で `user.a` | 0 で応答し、`user.a` を持つノードが公開される |
| TU-54-111 | `user.a` を持つ | `XATTR_CREATE` で `do_setxattr()` | `EEXIST` |
| TU-54-112 | `user.a` を持たない | `XATTR_REPLACE` で `do_setxattr()` | `ENODATA` |
| TU-54-113 | `user.a` を持つ | `do_removexattr()` | 0 で応答する |
| TU-54-114 | 読み取り専用のマウント | `do_setxattr()` | `EROFS` |
| TU-54-115 | 読み取り専用のマウント | `do_removexattr()` | `EROFS` |
| TU-54-116 | メディアが交換された | `do_setxattr()` | `EIO` |
| TU-54-117 | メディアが交換された | `do_removexattr()` | `EIO` |
| TU-54-118 | 識別鍵を待つジャーナルをつないだ書き込みできるマウント | `do_write()` | ジャーナルが使っている状態になる（識別鍵を記録した） |
| TU-54-119 | 同上 | `do_unlink()` | 同上 |
| TU-54-120 | 同上 | `do_setattr()`で mode を変える | 同上 |
| TU-54-121 | 同上 | `do_fallocate()` | 同上 |
| TU-54-122 | 同上 | `do_setxattr()` | 同上 |
| TU-54-123 | 同上 | `do_removexattr()` | 同上 |
| TU-54-124 | 同上 | `do_getattr()` | ジャーナルは識別鍵を待ったまま |
| TU-54-125 | 使っているジャーナルに書き込んだ | `do_fsync()` | 0 で応え、ジャーナルを同期する |
| TU-54-126 | 存在しない ino、負の位置 | `do_lseek()` を呼ぶ | `kNoDataAtOffset` を応答する（`FileSystem::lseek()` の結果である `kNotFound` にならない） |
| TU-54-127 | メディア交換を検出した後、負の位置 | `do_lseek()` を呼ぶ | `EIO`（`kMediaChanged`）を応答する |
| TU-54-128 | 記録していない削除があり、使える空きに入らない | `do_write()` | `ENOSPC` を応答し、空きのための書き出しが削除を記録する |
| TU-54-129 | 同上 | `do_mkdir()` | 同上 |
| TU-54-130 | 同上 | `do_create()` | 同上 |
| TU-54-131 | 同上 | `do_setattr()` で伸ばす | 同上 |
| TU-54-132 | 同上 | `do_fallocate()` | 同上 |
| TU-54-133 | 同上 | `do_setxattr()` | 同上 |
| TU-54-134 | 読み書きできるマウント | 通常のファイルで `do_mknod()` | `entry` の応答で、属性が作った通常のファイル |
| TU-54-135 | 同上 | デバイスファイル・FIFO・ソケットで `do_mknod()` | どれも `EROFS` で、名前ができない |
| TU-54-136 | 同上 | 既にある名前へ `do_mknod()` | `EEXIST` |
| TU-54-137 | メディアが交換された | `do_mknod()` | `EIO`（`kMediaChanged`） |
| TU-54-138 | 読み書きできるマウント | `do_mknod()` の後に記録していない編集 | 書き出しに親の編集が知らされている（`on_edited`） |
| TU-54-139 | 通常ファイルの ino | `"."` で `do_lookup()` を呼ぶ | そのファイルの ino を含む `fuse_entry_param` を応答する |
| TU-54-140 | ルートの下のディレクトリの ino | `".."` で `do_lookup()` を呼ぶ | ルートの ino を含む `fuse_entry_param` を応答する |
| TU-54-141 | 書き出しに続けて 2 回失敗し、変更する操作を断っている | `do_write()` を呼ぶ | `EIO` を応答し、dirty 層に載せない |
| TU-54-142 | 同上 | `do_create()` を呼ぶ | `EIO` を応答し、木に足さない |
| TU-54-143 | 同上 | `do_setattr()` を呼ぶ | `EIO` を応答し、属性を変えない |
| TU-54-144 | 同上 | `do_fallocate()` を呼ぶ | `EIO` を応答する |
| TU-54-145 | 同上 | `do_setxattr()` を呼ぶ | `EIO` を応答する |
| TU-54-146 | 同上 | `do_removexattr()` を呼ぶ | `EIO` を応答する |
| TU-54-147 | 同上 | `do_read()` を呼ぶ | 書いた中身を応答する |
| TU-54-148 | 応答を保留した `do_write()` がある | 書き出しが続けて 2 回失敗する | 保留した要求に `EIO` を応答する |
| TU-54-149 | 1 回失敗し、書き直しが成功した | `do_flush()` を呼ぶ | 0 を応答する |

## describe_mount_failure（`mount_diagnostics.cpp` 内）

TU-55。マウント失敗時の `stderr` メッセージを組み立てる（F-14）。`ErrorCode` を
`to_string()` の実値のまま出す。文字列全体の完全一致ではなく、`to_string(code)`
の値が含まれることを確かめる形にする（`detail` の文言変更でテストが落ちないため）。
`guidance_for()`（内部の `ErrorCode` → 案内文のマッピング）は、案内文を持つ
`ErrorCode` について案内文が空でないことを確認する。案内文の文面と、案内文どうしが同じか
異なるかは確かめなくともよい（メッセージはベストエフォート。functional-design-error-handling.md
「マウント失敗時の分類」）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-55-01 | `kDevicePermission` の `Error` | `describe_mount_failure()` を呼ぶ | `device_permission` を含む文字列を返す |
| TU-55-02 | `kDeviceBusy` の `Error` | 同上 | `device_busy` を含む文字列を返す |
| TU-55-03 | `kDeviceNotFound` の `Error` | 同上 | `device_not_found` を含む文字列を返す |
| TU-55-04 | 上記3つ | 同上 | 互いに異なる文字列になる |
| TU-55-05 | `kDeviceNotFound` の `Error` | `describe_mount_failure()` を呼ぶ | 2行目に空でない案内文を含む |
| TU-55-06 | `kDevicePermission` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-07 | `kDeviceBusy` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-08 | `kNoMedium` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-09 | `kTrayOpen` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-10 | `kReadyTimeout` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-11 | `kUnsupportedDevice` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-14 | マウント失敗に届かない残り15種の `ErrorCode`（`kInvalidOption` を含む） | 同上 | 2行目が無い（案内文が空） |
| TU-55-15 | 列挙にない値（`static_cast<ErrorCode>(0xFFFF)`） | 同上 | 2行目が無い（案内文が空） |
| TU-55-17 | `kUnitAttentionExhausted` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-18 | `kDeviceIo` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-19 | `kUnsupportedFormat` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-20 | `kTruncatedDescriptor`・`kBadTagChecksum`・`kBadTagCrc`・`kTagLocationMismatch`・`kUnknownDescriptor`・`kCorruptExtentList` の `Error` | 同上 | 6 種とも 2行目に空でない案内文を含む |
| TU-55-21 | `kNoMedium` の `Error` | 同上 | 2行目が `load_medium` を含まない（`-o load_medium` はトレイが開いているときにしか働かない） |
| TU-55-22 | `kNotBlockDevice` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-23 | `kUnsupportedFormat` の `Error` | 同上 | 2行目が `rurifs-dump` を含まない |
| TU-55-24 | `kTruncatedDescriptor`・`kBadTagChecksum`・`kBadTagCrc`・`kTagLocationMismatch`・`kUnknownDescriptor`・`kCorruptExtentList` の `Error` | 同上 | 6 種とも 2行目が `rurifs-dump` を含まない |
| TU-55-25 | `kReadOnly` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-26 | `kHostIo` | `describe_mount_failure()` を呼ぶ | 案内の行を付けない |
| TU-55-27 | `kJournalNotApplied` | `describe_mount_failure()` を呼ぶ | 案内に `-o ro` と `-o recovery=partial` を含む |
| TU-55-28 | `kDiscNotRecovered` | `describe_mount_failure()` を呼ぶ | 案内に `-o ro` を含み、`recovery=partial` を含まない |

> **番号 TU-55-13 は欠番とし、再利用しない。**案内文どうしが異なることは文面に依存し、メッセージをベストエフォートとしたため確かめない（functional-design-error-handling.md「マウント失敗時の分類」）。

> **番号 TU-55-16 は欠番とし、再利用しない。**`ErrorCode::kCopyProtected` を削除した。ASC 6Fh を特別に扱うのをやめた（functional-design-device.md「SenseData」）。

> **番号 TU-55-12 は欠番とし、再利用しない。** `kInvalidOption` はオプション解析失敗
> （`MountOptions::parse()`）でのみ生成され、`main.cpp` が `describe_mount_failure()`
> を通さずに `detail` と `--help` 全文を出す別経路で処理される。マウント失敗の
> 案内文を確認する本テストの対象ではないと判明したため、`kInvalidOption` の
> 案内非空確認テストを削除した。過去のコミットと作業記録に残る ID が別のテストを
> 指すことになるのを避ける。

