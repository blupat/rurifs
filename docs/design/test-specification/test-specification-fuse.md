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

> **番号 TU-50-02 は欠番とし、再利用しない。**`ErrorCode::kCopyProtected` を削除した。ASC 6Fh を特別に扱うのをやめた（functional-design-device.md「SenseData」）。

## MountOptions

TU-51。`-o key=value` と FUSE 標準オプションを解析し、既定値を与える。
不正な値はマウント前に拒否する。`-o default_permissions` の常時付与は `MountOptions`
にフィールドを持たない（値を選ぶ余地が無いため）。付与は `build_fuse_args()` が行う（TU-51-67）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-51-01 | オプション無指定、`<device> <mountpoint>` のみ | `parse()` を呼ぶ | 全フィールドが既定値になる（`cache_size==256M`、`attr_timeout_sec==1.0`、`ready_timeout_sec==90` 等） |
| TU-51-02 | `--image <path>` とデバイスパスの位置引数を同時指定 | `parse()` を呼ぶ | `kInvalidOption` を返す（引数過多） |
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
| TU-51-19 | `-o read_retries=5` | `parse()` を呼ぶ | `read_retries == 5` |
| TU-51-20 | `-o retry_backoff_ms=200` | `parse()` を呼ぶ | `retry_backoff_ms == 200` |
| TU-51-21 | `-o retry_backoff_max_ms=3000` | `parse()` を呼ぶ | `retry_backoff_max_ms == 3000` |
| TU-51-22 | `-o ready_timeout=30` | `parse()` を呼ぶ | `ready_timeout_sec == 30` |
| TU-51-24 | `-o ua_retry_limit=4` | `parse()` を呼ぶ | `ua_retry_limit == 4` |
| TU-51-25 | `-o attr_timeout=2.5` | `parse()` を呼ぶ | `attr_timeout_sec == 2.5` |
| TU-51-26 | `-o entry_timeout=3.5` | `parse()` を呼ぶ | `entry_timeout_sec == 3.5` |
| TU-51-27 | `-o max_extents_per_file=100` | `parse()` を呼ぶ | `max_extents_per_file == 100` |
| TU-51-28 | `-o max_ad_chain=10` | `parse()` を呼ぶ | `max_ad_chain == 10` |
| TU-51-29 | `-o log_level=error` | `parse()` を呼ぶ | `log_level == LogLevel::kError` |
| TU-51-30 | `-o log_level=warn` | `parse()` を呼ぶ | `log_level == LogLevel::kWarn` |
| TU-51-31 | `-o log_level=debug` | `parse()` を呼ぶ | `log_level == LogLevel::kDebug` |
| TU-51-32 | `-o log_level=trace` | `parse()` を呼ぶ | `log_level == LogLevel::kTrace` |
| TU-51-33 | `-o log_level=bogus` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-34 | `-o allow_other` | `parse()` を呼ぶ | `allow_other == true` |
| TU-51-35 | `-o ro` | `parse()` を呼ぶ | 受理され、エラーにならない |
| TU-51-36 | `-o load_medium` | `parse()` を呼ぶ | `load_medium == true` |
| TU-51-37 | `-o eject_on_unmount` | `parse()` を呼ぶ | `eject_on_unmount == true` |
| TU-51-38 | `-o ignore_unrecorded` | `parse()` を呼ぶ | `ignore_unrecorded == true` |
| TU-51-39 | `-o no_such_option=1` | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-40 | `-o cache_size`（`=` を伴わない） | `parse()` を呼ぶ | `kInvalidOption` を返す（値が要る） |
| TU-51-41 | `-f` | `parse()` を呼ぶ | `foreground == true` |
| TU-51-42 | `-d` | `parse()` を呼ぶ | `foreground == true`、`debug == true`、`log_level == LogLevel::kTrace` |
| TU-51-43 | `-s` | `parse()` を呼ぶ | `single_threaded == true` |
| TU-51-44 | `--image <path> <mountpoint>` | `parse()` を呼ぶ | `image_path` が設定され `device_path` が空になる |
| TU-51-45 | `--image` を 2 回指定 | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-46 | `--image` の直後に引数が無い | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-47 | `-o` の直後に引数が無い | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-48 | `-oro,allow_other`（連結形式） | `parse()` を呼ぶ | `allow_other == true`（`ro` はエラーにならない） |
| TU-51-49 | `--bogus`（未知の長いオプション） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-50 | デバイスパスのみでマウント先を指定しない | `parse()` を呼ぶ | `kInvalidOption` を返す（引数不足） |
| TU-51-51 | 位置引数を 3 つ指定（`--image` なし） | `parse()` を呼ぶ | `kInvalidOption` を返す（引数過多） |
| TU-51-52 | `uid=`/`gid=` 未指定 | `attr_policy()` を呼ぶ | `fallback_uid`/`fallback_gid` が `geteuid()`/`getegid()` の値になる |
| TU-51-53 | 引数なし | `help_text()` を呼ぶ | 全オプションが記載されている |
| TU-51-54 | `-o cache_size=32768k`（小文字 k） | `parse()` を呼ぶ | `cache_size == 32 * 1024 * 1024` |
| TU-51-55 | `-o cache_size=32m`（小文字 m） | `parse()` を呼ぶ | `cache_size == 32*1024*1024` |
| TU-51-56 | `-o cache_size=1G`（大文字 G） | `parse()` を呼ぶ | `cache_size == 1024*1024*1024` |
| TU-51-57 | `-o cache_size=1g`（小文字 g） | `parse()` を呼ぶ | `cache_size == 1024*1024*1024` |
| TU-51-58 | `-o cache_size=`（値が空） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-59 | `-o cache_size=abc`（数値でない） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-60 | `-o cache_size=12a`（末尾に余分な文字） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-61 | `-o read_retries=12abc`（末尾に余分な文字） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-62 | `-o attr_timeout=notanumber`（数値でない） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-63 | `-o fmask=xyz`（8進数として解釈できない） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-64 | `-o log_level=info` | `parse()` を呼ぶ | `log_level == LogLevel::kInfo` |
| TU-51-65 | `-o allow_other,,ro`（連続するコンマ） | `parse()` を呼ぶ | 空トークンは読み飛ばされ、`allow_other == true` |
| TU-51-66 | `-o attr_timeout=1.5xyz`（末尾に余分な文字） | `parse()` を呼ぶ | `kInvalidOption` を返す |
| TU-51-67 | `allow_other=false` | `build_fuse_args()` を呼ぶ | `default_permissions,ro` を含む `-o` 引数になる（`ro` は常に付与する。F-01） |
| TU-51-68 | `allow_other=true` | `build_fuse_args()` を呼ぶ | `default_permissions,ro,allow_other` を含む |
| TU-51-69 | `single_threaded=true` | `build_fuse_args()` を呼ぶ | `-s` を含まない（libfuse の `fuse_session_new()` は `-s` を受け付けず、シングルスレッドの実行は呼び出し側が選ぶ） |
| TU-51-70 | `debug=true` | `build_fuse_args()` を呼ぶ | `-d` を含む |
| TU-51-71 | `-s`・`-d`・`-o allow_other` をすべて指定 | `build_fuse_args()` の結果を libfuse の `fuse_session_new()` に渡す | セッションが作られる（`nullptr` でない）。libfuse が受け付けない引数を渡すとマウントできないため（F-01） |
| TU-51-72 | `-o cache_size=` に `1K`・`33554431`（32 MiB − 1）・`48M` / `32M`・`64M` | `parse()` を呼ぶ | 前の 3 つは `kInvalidOption`、後の 2 つは受理される（32 MiB 以上の 32 MiB の整数倍だけを受け付ける） |
| TU-51-73 | `--help` / `-h` だけ（デバイス・マウントポイントなし） | `parse()` を呼ぶ | 成功し、ヘルプの要求が立ち、版の要求は立たない |
| TU-51-74 | `--version` / `-V` だけ | `parse()` を呼ぶ | 成功し、版の要求が立つ |
| TU-51-75 | `--help -o cache_size=64M /dev/sr0 /mnt/bd` | `parse()` を呼ぶ | 成功し、ヘルプの要求が立つ（ほかの正しいオプションと一緒でもよい） |
| TU-51-76 | `--version -o bogus=1` | `parse()` を呼ぶ | `kInvalidOption` を返す（誤ったオプションは版の要求より先にエラーになる） |
| TU-51-77 | 引数なし | `help_text()` を呼ぶ | `-h, --help`・`-V, --version`・`--image <path>` の行と、使い方の 2 行目を含む |
| TU-51-78 | 引数なし | `version_text()` を呼ぶ | `blurayfs <CMake の版>` の 1 行 |
| TU-51-79 | `--help a b c`（位置引数が多すぎる） | `parse()` を呼ぶ | `kInvalidOption` を返す（ヘルプの要求があっても、多すぎる位置引数は誤り） |

> **番号 TU-51-23 は欠番とし、再利用しない。**`-o event_poll_ms` を削除した。blurayfs は GESN を問い合わせない（functional-design-device.md「DeviceSession」の「メディア交換の検出」）。

## MountLifecycle

TU-52。マウントの起動順序をステートマシンとして保持する。`ScsiOpticalDevice::open()` の
`EACCES`/`EBUSY`/`ENOENT`/`ENOMEDIUM` 区別自体は TU-12-06〜TU-12-09 / TU-12-25 で
検証済みのため、ここでは呼び出しの伝播と、`VolumeProbe` 以降の配線だけを確認する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-52-01 | `--image` で対応フォーマットの仮想ディスクイメージ | `startup()` を呼ぶ | `state() == kProbed` になり、`MetadataTree` が構築される |
| TU-52-02 | `--image` で非対応フォーマット（Metadata Partition を持たない）の仮想ディスクイメージ | `startup()` を呼ぶ | `kUnsupportedFormat` を返し、`detail` が非対応の理由（`to_string(FormatSupport)`）。`state()` は `kAcquired` のまま |
| TU-52-03 | `--image` で VRS を持たない（UDF でない）イメージ | `startup()` を呼ぶ | `VolumeProbe::probe()` の失敗（`kUnsupportedFormat`）を返す |
| TU-52-04 | `FakeSystemCalls`（`open` が `errno=EACCES`）による実デバイス経路 | `startup()` を呼ぶ | `kDevicePermission` を返し、`state()` が `kInitial` のまま |
| TU-52-05 | `FakeSystemCalls`（`open` が `errno=EBUSY`） | `startup()` を呼ぶ | `kDeviceBusy` を返す |
| TU-52-06 | `startup()` が成功した後 | `shutdown()` を呼ぶ | `state() == kStopped` になる |
| TU-52-07 | `startup()` が成功した後 | `shutdown()` を呼び、ハンドルを破棄する | 開いたデバイスの `close_device()` が呼ばれる |
| TU-52-08 | `FakeSystemCalls`（`open` 成功、Disc Status が空でない、READ CAPACITY(10) だけ失敗）による実デバイス経路 | `startup()` を呼ぶ | `identify_media()` の失敗を伝播し、`state()` は `kAcquired` のまま |
| TU-52-09 | `--image` で、Metadata File と Metadata Mirror File の両方の File Entry を Tag Checksum 破損させた仮想ディスクイメージ | `startup()` を呼ぶ | `resolve_metadata()` の失敗の `Error` を返す |
| TU-52-10 | `--image` で、File Set Descriptor を持たない仮想ディスクイメージ（Metadata Partition は解決可能） | `startup()` を呼ぶ | `DirectoryTreeBuilder::build()` の失敗の `Error` を返す |
| TU-52-11 | `--image` で存在しないパス | `startup()` を呼ぶ | `load_image_file()` の失敗を伝播し、`state()` は `kInitial` のまま |
| TU-52-12 | `--image` で対応フォーマットの仮想ディスクイメージ（既定以外の総ブロック数） | `startup()` を呼ぶ | `FileSystemHandle::medium_blocks` が実際の媒体ブロック数と一致する（`kProbed` 経路） |
| TU-52-14 | `--image` で Sparable Partition Map を持つ仮想ディスクイメージ | `startup()` を呼ぶ | `kUnsupportedFormat` を返す（Sparable Partition は非サポート。A-24） |
| TU-52-15 | 仮想ディスクイメージ（全域が記録済み） | `startup()` を呼ぶ | 一括検証の WARNING を出さない |
| TU-52-16 | `FakeSystemCalls`（Disc Status が空、READ CAPACITY(10) だけ失敗。未フォーマットの BD-RE の模擬）による実デバイス経路 | `startup()` を呼ぶ | `kUnsupportedFormat` を返し、`detail` が `blank medium` |
| TU-52-17 | `--image` で Virtual Partition Map を持つ仮想ディスクイメージ | `startup()` を呼ぶ | `kUnsupportedFormat` を返す（Virtual Partition は非サポート。A-7） |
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
| TU-52-28 | `--image` で対応フォーマットの仮想ディスクイメージ | `startup()` を呼ぶ | 返したハンドルの `medium().is_watching()` が `true` |
| TU-52-29 | 実デバイス経路で `ua_retry_limit = 1`、PREVENT ALLOW MEDIUM REMOVAL に毎回 6/2A/01 を返す | `startup()` を呼ぶ | `kUnitAttentionExhausted` を返し、PREVENT ALLOW MEDIUM REMOVAL を 2 回出す |
| TU-52-30 | 実デバイス経路で `-o eject_on_unmount` を指定して `startup()` が成功した後 | `shutdown()` を呼ぶ | 最後の 2 本が ALLOW（バイト 4 が 00h）、`START STOP UNIT`（バイト 4 が 02h）の順 |
| TU-52-31 | 同上、`START STOP UNIT` が失敗する | `shutdown()` を呼ぶ | 戻って `state()` が `kStopped` になり、WARNING を 1 行出す |
| TU-52-32 | TU-52-31 と同じで、`Logger` の水準が ERROR | `shutdown()` を呼ぶ | `START STOP UNIT` を 1 本出し、WARNING を出さない |
| TU-52-33 | 実デバイス経路で `-o eject_on_unmount` を指定して `startup()` が成功した後、PREVENT ALLOW MEDIUM REMOVAL が失敗する | `shutdown()` を呼ぶ | `START STOP UNIT` を出す |
| TU-52-34 | `FakeSystemCalls`（Current Profile が 0010h DVD-ROM）による実デバイス経路 | `startup()` を呼ぶ | `kUnsupportedFormat` を返し、`detail` が `not a Blu-ray disc` |
| TU-52-35 | Free Space Table の値が FFFFFFFFh のイメージと、Free Blocks を持つトラックを返す実デバイス経路 | `startup()` を呼ぶ | 成功し、`FileSystemHandle::drive_free_blocks` が全トラックの Free Blocks の和になる |
| TU-52-36 | 同上で、READ TRACK INFORMATION が失敗する | `startup()` を呼ぶ | 成功し、`drive_free_blocks` が 0 で、WARNING が 1 行出る |
| TU-52-37 | Free Space Table の値が既知のイメージと実デバイス経路 | `startup()` を呼ぶ | READ TRACK INFORMATION を出さず、`drive_free_blocks` が 0 |
| TU-52-38 | TU-52-36 と同じで、ログの水準が WARNING より上 | `startup()` を呼ぶ | 成功し、`drive_free_blocks` が 0 で、ログに何も出ない |

> **番号 TU-52-13 は欠番とし、再利用しない。**非対応フォーマットではマウントが失敗し、`FileSystemHandle::medium_blocks` を確かめる対象が無くなった。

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
| TU-54-07 | `fuse_file_info.flags = O_WRONLY` | `do_open()` を呼ぶ | `FileSystem` を呼ぶ前に `kReadOnly` を応答する |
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
| TU-54-20 | Extended Attribute を持たないノード | `do_getxattr()` を呼ぶ | `kNoXattr` を応答する |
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
| TU-54-32 | 任意 | `do_flush()` を呼ぶ | 成功（`errno=0`）を応答する |
| TU-54-33 | 任意 | `do_release()` を呼ぶ | 成功（`errno=0`）を応答する |
| TU-54-34 | 任意 | `do_fsync()` を呼ぶ | 成功（`errno=0`）を応答する |
| TU-54-35 | 任意 | `reply_readonly()` を呼ぶ | `kReadOnly` を応答する |
| TU-54-36 | ディレクトリを子に持つディレクトリ | `do_readdir()` を呼ぶ | ディレクトリの子を含めて列挙する（`d_type` の出し分けの True 側） |
| TU-54-37 | ファイルの末尾より前の位置 | `do_lseek()` を呼ぶ（`SEEK_HOLE`） | ファイルサイズを応答する |
| TU-54-38 | `capable` の全ビットが立っている | `negotiate_want()` を呼ぶ | `want` が要求ビット集合と一致する |
| TU-54-39 | `capable` が一部のビットしか立っていない | `negotiate_want()` を呼ぶ | `want` が `capable` の範囲を超えない |
| TU-54-40 | `capable == 0` | `negotiate_want()` を呼ぶ | `want == 0` |
| TU-54-41 | `FakeReplySink::open()` が非0を返す | `do_opendir()` を呼ぶ | 確保した `Snapshot` を解放し、`releasedir` を待たない |
| TU-54-42 | ローカルで組み立てた `fuse_conn_info` | `configure_connection()` を呼ぶ | `conn.want` が `negotiate_want()` と同じ期待ビット集合になり、`conn.max_write == kEccBlockSize` になる |
| TU-54-43 | `conn.want` に `negotiate_want()` の要求集合に含まれないビット（`FUSE_CAP_ATOMIC_O_TRUNC`）を事前に立てた `fuse_conn_info` | `configure_connection()` を呼ぶ | 事前に立てたビットが残ったまま、期待ビット集合が OR で追加される（`|=` を `=` に退行させると落ちる） |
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
| TU-54-54 | `capable` から `FUSE_CAP_SPLICE_MOVE` だけを落とした `fuse_conn_info` | `do_init()` を呼ぶ | `FUSE_CAP_SPLICE_MOVE` が行の `not supported:` の後にあり、`FUSE_CAP_EXPORT_SUPPORT` がその前にある |
| TU-54-55 | `capable == 0` の `fuse_conn_info` | `do_init()` を呼ぶ | INFO の行が 1 行出る |
| TU-54-56 | ログレベルが WARN の `Logger` を渡した `FuseAdapter` | `do_init()` を呼ぶ | 行が出ない |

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
| TU-55-14 | マウント失敗に届かない残り16種の `ErrorCode`（`kInvalidOption` を含む） | 同上 | 2行目が無い（案内文が空） |
| TU-55-15 | 列挙にない値（`static_cast<ErrorCode>(0xFFFF)`） | 同上 | 2行目が無い（案内文が空） |
| TU-55-17 | `kUnitAttentionExhausted` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-18 | `kDeviceIo` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-19 | `kUnsupportedFormat` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-20 | `kTruncatedDescriptor`・`kBadTagChecksum`・`kBadTagCrc`・`kTagLocationMismatch`・`kUnknownDescriptor`・`kCorruptExtentList` の `Error` | 同上 | 6 種とも 2行目に空でない案内文を含む |
| TU-55-21 | `kNoMedium` の `Error` | 同上 | 2行目が `load_medium` を含まない（`-o load_medium` はトレイが開いているときにしか働かない） |
| TU-55-22 | `kNotBlockDevice` の `Error` | 同上 | 2行目に空でない案内文を含む |
| TU-55-23 | `kUnsupportedFormat` の `Error` | 同上 | 2行目が `blurayfs-dump` を含まない |
| TU-55-24 | `kTruncatedDescriptor`・`kBadTagChecksum`・`kBadTagCrc`・`kTagLocationMismatch`・`kUnknownDescriptor`・`kCorruptExtentList` の `Error` | 同上 | 6 種とも 2行目が `blurayfs-dump` を含まない |

> **番号 TU-55-13 は欠番とし、再利用しない。**案内文どうしが異なることは文面に依存し、メッセージをベストエフォートとしたため確かめない（functional-design-error-handling.md「マウント失敗時の分類」）。

> **番号 TU-55-16 は欠番とし、再利用しない。**`ErrorCode::kCopyProtected` を削除した。ASC 6Fh を特別に扱うのをやめた（functional-design-device.md「SenseData」）。

> **番号 TU-55-12 は欠番とし、再利用しない。** `kInvalidOption` はオプション解析失敗
> （`MountOptions::parse()`）でのみ生成され、`main.cpp` が `describe_mount_failure()`
> を通さずに `detail` と `--help` 全文を出す別経路で処理される。マウント失敗の
> 案内文を確認する本テストの対象ではないと判明したため、`kInvalidOption` の
> 案内非空確認テストを削除した。過去のコミットと作業記録に残る ID が別のテストを
> 指すことになるのを避ける。

