# テスト仕様書: デバイスレイヤー

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
デバイスレイヤーに属する対象クラスのユニットテストの観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## SenseData

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-07-01 | `SK=6` | `is_unit_attention()` | `true`。他のプレディケート関数は `false` |
| TU-07-02 | `SK=2, ASC=3Ah` | `is_not_ready()` / `is_no_medium()` | 両方 `true` |
| TU-07-03 | `SK=2, ASC=04h` | `is_not_ready()` / `is_no_medium()` | `true` / `false`（ASC が異なる） |
| TU-07-04 | `SK=8` | `is_blank_check()` | `true` |
| TU-07-07 | `SK=0` | 全プレディケート関数 | すべて `false` |
| TU-07-08 | 固定形式センスバッファ（18 バイト） | `parse_sense()` を呼ぶ | `sense_key` / `asc` / `ascq` が取り出される |
| TU-07-12 | Response Code が 71h（遅延エラー）の固定形式センスバッファ | `parse_sense()` を呼ぶ | `sense_key` が取り出される |
| TU-07-13 | Response Code の Valid ビットと、Sense Key の欄の上位 4 ビットが立った固定形式センスバッファ | `parse_sense()` を呼ぶ | `sense_key` は下位 4 ビットの値になる |
| TU-07-09 | 長さ 14 バイト未満のセンスバッファ | `parse_sense()` を呼ぶ | `std::nullopt` を返す（ASC/ASCQ はオフセット 12/13 にあり、14 バイトなければ取り出せない） |
| TU-07-14 | 長さちょうど 14 バイトのセンスバッファ | `parse_sense()` を呼ぶ | `sense_key` と `asc` が取り出される |
| TU-07-10 | レスポンスコードが 70h/71h 以外のバッファ | `parse_sense()` を呼ぶ | `std::nullopt` を返す（descriptor 形式は M1 で解釈しない） |
| TU-07-15 | `SK=2, ASC=3Ah, ASCQ=02h` | `is_tray_open()` / `is_no_medium()` | 両方 `true` |
| TU-07-16 | `SK=2, ASC=3Ah, ASCQ=01h` | `is_tray_open()` | `false`（トレイは閉じている） |
| TU-07-17 | `SK=2` で `ASC/ASCQ` が `04h/00h` と `04h/02h` | `not_ready_reason()` | どちらも `kStartRequired` |
| TU-07-18 | `SK=2, ASC=04h, ASCQ=01h` | `not_ready_reason()` | `kBecomingReady` |
| TU-07-19 | `SK=2` で `04h/07h` と `3Eh/00h` | `not_ready_reason()` | どちらも `kBusy` |
| TU-07-20 | `SK=2` で `3Ah/00h` と `3Ah/01h` | `not_ready_reason()` | どちらも `kNoMedium` |
| TU-07-21 | `SK=2, ASC=3Ah, ASCQ=02h` | `not_ready_reason()` | `kTrayOpen` |
| TU-07-22 | `SK=2` で `04h/04h`・`04h/08h`・`3Eh/01h`・`30h/00h` | `not_ready_reason()` | すべて `kOther` |
| TU-07-23 | `SK=3, ASC=04h, ASCQ=01h`（NOT READY でない） | `not_ready_reason()` | `kOther` |
| TU-07-11 | `SK=3` で `ASC=11h` / `15h` / `31h`、`SK=4` で `ASC=11h` | `is_unreadable_block()` | `true` / `true` / `false` / `false`（特定のブロックが読めない失敗だけを真にする） |
| TU-07-24 | `SK=6, ASC=28h, ASCQ=00h` | `is_medium_change()` / `is_power_on_or_reset()` | `true` / `false` |
| TU-07-25 | `SK=6, ASC=29h, ASCQ=00h` | `is_power_on_or_reset()` / `is_medium_change()` | `true` / `false` |

> **番号 TU-07-05 / TU-07-06 は欠番とし、再利用しない。**ASC 6Fh を特別に扱うのをやめた（functional-design-device.md「SenseData」）。

## optical_device.hpp の値型

`OpticalDevice` は純粋仮想であり、それ自体には振る舞いがない。
ここで固定するのは、実装が共有する値型の既定値と方向の扱いである。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-23-01 | 既定構築した `CommandOutcome` | 各メンバを検査する | `status == 0`、`sense` が `std::nullopt`、`transferred == 0` |
| TU-23-02 | 既定構築した `DeviceCapabilities` / `Capacity` | 各メンバを検査する | すべて 0（上限を「不明」として扱えるようにする） |
| TU-23-03 | 既定構築した `DataBuffer` | 方向と領域を検査する | `direction == kNone`、`buffer` が空 |
| TU-23-04 | `DataBuffer{kFromDevice, span}` | 方向と領域を検査する | 方向が保持され、`buffer.size()` が渡した領域と一致する |

## UnitAttentionBudget

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-08-01 | `UnitAttentionBudget{3}` | `consume()` を 3 回呼ぶ | すべて `true` を返す |
| TU-08-02 | `UnitAttentionBudget{3}` | `consume()` を 4 回呼ぶ | 4 回目が `false` を返す |
| TU-08-03 | `UnitAttentionBudget{0}` | `consume()` を 1 回呼ぶ | `false` を返す（境界値） |
| TU-08-04 | 上限まで消費した後 | `reset()` してから `consume()` | `true` を返す |

## ImageOpticalDevice

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-09-01 | 8 ブロックのイメージ | TEST UNIT READY (`0x00`) を実行 | `status == 0`、`sense` が `std::nullopt` |
| TU-09-02 | 8 ブロックのイメージ | READ CAPACITY(10) (`0x25`) を実行 | 最終 LBA が 7、ブロック長が 2048 でビッグエンディアン 8 バイトに入る |
| TU-09-03 | 8 ブロックのイメージ | READ(10) で LBA 0 を 1 ブロック読む | 転送バイト数が 2048、内容がイメージ先頭と一致する |
| TU-09-04 | 8 ブロックのイメージ | READ(10) で LBA 6 を 2 ブロック読む | 成功し、2 ブロック分が読める（末尾ちょうど） |
| TU-09-05 | 8 ブロックのイメージ | READ(10) で LBA 7 を 2 ブロック読む | CHECK CONDITION、SK=5 / ASC=21h（範囲外） |
| TU-09-06 | 8 ブロックのイメージ | READ(10) で LBA 8 を 1 ブロック読む | CHECK CONDITION、SK=5 / ASC=21h |
| TU-09-07 | 8 ブロックのイメージ | READ(10) で 0 ブロック要求する | 成功し、転送バイト数が 0 |
| TU-09-08 | 任意のイメージ | 未対応オペコード (`0xAA`) を実行 | CHECK CONDITION、SK=5 / ASC=20h |
| TU-09-09 | READ(10) のオペコードで長さ 10 未満の CDB | `execute()` を呼ぶ | CHECK CONDITION、SK=5 / ASC=24h（CDB 不正） |
| TU-09-09a | 長さ 0 の CDB | `execute()` を呼ぶ | CHECK CONDITION、SK=5 / ASC=24h（オペコードを取り出せない） |
| TU-09-10 | `Config{max_transfer_blocks = 4}` | `capabilities()` を呼ぶ | `max_transfer_blocks == 4` |
| TU-09-11 | 既定の `Config` | `capabilities()` を呼ぶ | `max_transfer_blocks == 128`（HW-1） |
| TU-09-12 | `inject_read_error(3, SK=3/ASC=11h)` | LBA 3 を読む | CHECK CONDITION、注入したセンスが返る |
| TU-09-13 | 同上 | LBA 2 を読む | 注入は発火せず成功する |
| TU-09-14 | `InjectionRule{opcode=0x00}` | TEST UNIT READY を実行 | 注入が発火する（オペコード一致） |
| TU-09-15 | `InjectionRule{skip_count=2, fire_count=1}` | 同じ読み出しを 4 回行う | 1・2 回目成功、3 回目失敗、4 回目成功 |
| TU-09-16 | `InjectionRule{fire_count=0}` | 同じ読み出しを 3 回行う | 3 回とも失敗する（無制限） |
| TU-09-17 | `InjectionRule{opcode=nullopt, lba=nullopt}` | 任意のコマンドを実行 | 常に発火する |
| TU-09-55 | `InjectionRule{opcode=nullopt, lba=0}` | LBA を持たないコマンド（TEST UNIT READY）を実行 | 発火せず、GOOD を返す |
| TU-09-18 | 転送先バッファが要求ブロック数より小さい | READ(10) を実行 | CHECK CONDITION、SK=5 / ASC=24h（バッファ不足） |
| TU-09-19 | 長さ 0 のイメージ | READ CAPACITY(10) を実行 | CHECK CONDITION、SK=2 / ASC=3Ah（メディアなしとして扱う） |
| TU-09-20 | 転送先バッファが 8 バイト未満 | READ CAPACITY(10) を実行 | CHECK CONDITION、SK=5 / ASC=24h |
| TU-09-21 | 実在するイメージファイル | `load_image_file()` を呼ぶ | ファイル全体がバイト列として読める |
| TU-09-22 | 存在しないパス | `load_image_file()` を呼ぶ | `kDeviceNotFound` を返す |
| TU-09-23 | ディレクトリのパス | `load_image_file()` を呼ぶ | `kDeviceIo` を返す |
| TU-09-24 | 読み取り権限のない通常ファイル | `load_image_file()` を呼ぶ | `kDeviceIo` を返す（root で実行した場合はスキップする） |
| TU-09-25 | `MediaProfile{current_profile = 0x40}` | GET CONFIGURATION (`0x46`) を実行 | Feature Header の Current Profile が `0x40` になる |
| TU-09-26 | 同上、Allocation Length に 4 を指定 | GET CONFIGURATION を実行 | 転送バイト数が 4 に切り詰められる |
| TU-09-27 | `MediaProfile{disc_status = 1}` | READ DISC INFORMATION (`0x51`) を実行 | Disc Status のビットが 01b になる |
| TU-09-28 | `MediaProfile` に NWA / LRA と有効ビットを設定 | READ TRACK INFORMATION (`0x52`) を実行 | NWA / LRA と NWA_V / LRA_V が応答に入る |
| TU-09-29 | 未記録開始 LBA を設定し、応答種別を Blank Check にする | 未記録領域に掛かる READ(10) を実行 | CHECK CONDITION、SK=8 / ASC=00h |
| TU-09-30 | 同上、応答種別をゼロにする | 同じ READ(10) を実行 | 成功し、未記録部分がゼロで埋まる |
| TU-09-31 | 未記録開始 LBA を設定 | その直前までの READ(10) を実行 | 成功し、イメージの内容が読める（境界） |
| TU-09-32 | 同上 | 未記録領域だけを読む READ(10) を実行 | CHECK CONDITION、SK=8 / ASC=00h |
| TU-09-33 | 転送先バッファが 8 バイト未満 | GET CONFIGURATION を実行 | CHECK CONDITION、SK=5 / ASC=24h |
| TU-09-34 | 未記録開始 LBA より後ろで、イメージ末尾も超える範囲 | READ(10) を実行 | SK=5 / ASC=21h（範囲外の判定が先に立つ） |
| TU-09-35 | 転送先バッファが応答長より小さい | READ DISC INFORMATION を実行 | CHECK CONDITION、SK=5 / ASC=24h |
| TU-09-36 | 長さ 4 の CDB | READ TRACK INFORMATION を実行 | CHECK CONDITION、SK=5 / ASC=24h（アロケーション長が入らない） |
| TU-09-37 | 未記録領域をゼロで返す設定で、転送全体が未記録領域に入る READ(10) | `execute()` を呼ぶ | GOOD で返り、転送全体がゼロになる |
| TU-09-48 | POW 機能を宣言したイメージ | RT = 10b・Starting Feature Number 0038h の GET CONFIGURATION を実行する | Feature Header と POW 機能の Feature Descriptor（宣言どおりの Current）が返る |
| TU-09-49 | POW 機能を宣言していないイメージ | 同上 | Feature Header だけが返る |
| TU-09-50 | 複数のトラックを宣言したイメージ | READ DISC INFORMATION と、トラック番号ごとに READ TRACK INFORMATION を実行する | 最終トラック番号がトラック数になり、各トラックの開始位置・大きさ・NWA・LRA・有効ビット・セッション番号が宣言どおりに返る |
| TU-09-51 | POW 機能を宣言したイメージ | RT = 10b・Starting Feature Number が 0038h 以外の GET CONFIGURATION を実行する | Feature Header だけが返る |
| TU-09-52 | 複数のトラックを宣言したイメージ | トラック番号 0 と、トラック数を超える番号で READ TRACK INFORMATION を実行する | どちらも開始位置・大きさ 0、有効ビットが立たないトラックが返る |
| TU-09-53 | `MediaProfile{disc_status = 1, last_session_state = 1}` | READ DISC INFORMATION (`0x51`) を実行 | byte 2 の State of Last Session が 01b、Disc Status が 01b になる |
| TU-09-56 | 任意のイメージ | 6 バイトの `START STOP UNIT` (`0x1B`) を実行 | GOOD |
| TU-09-57 | 任意のイメージ | 長さ 5 の `START STOP UNIT` の CDB を実行 | CHECK CONDITION、SK=5 / ASC=24h |
| TU-09-63 | 任意のイメージ | LoEj=1・Start=0（バイト 4 が 02h）の `START STOP UNIT` を実行 | GOOD |
| TU-09-64 | `free_blocks` を宣言したトラックを持つイメージ | READ TRACK INFORMATION を実行する | 応答の Free Blocks が宣言どおりになる |
| TU-09-58 | `removable_medium_load = true` のイメージ | RT = 10b・Starting Feature Number 0003h の GET CONFIGURATION を実行する | Feature Header と、Feature Code 0003h で Load ビットが 1 の Feature Descriptor が返る |
| TU-09-59 | `removable_medium_load = false` のイメージ | 同上 | Feature Code 0003h で Load ビットが 0 の Feature Descriptor が返る |
| TU-09-60 | `removable_medium_load` を宣言していないイメージ | 同上 | Feature Header だけが返る |
| TU-09-54 | `capacity_blocks` をイメージより小さく宣言したイメージ | READ CAPACITY(10) と、宣言した総ブロック数より後ろの READ(10) を実行 | READ CAPACITY は宣言した総ブロック数 − 1 を返し、READ(10) はイメージの中身を返す |
| TU-09-61 | 任意のイメージ | 6 バイトの PREVENT ALLOW MEDIUM REMOVAL (`0x1E`) を実行 | GOOD |
| TU-09-62 | 任意のイメージ | 長さ 5 の PREVENT ALLOW MEDIUM REMOVAL の CDB を実行 | CHECK CONDITION、SK=5 / ASC=24h |

> **番号 TU-09-38〜47 は欠番とし、再利用しない。**層数の取得と READ DISC STRUCTURE の発行を削除した（functional-design-device.md「MediaInfo / identify_media」）。

## DeviceIoLock / DeviceSession

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-10-01 | `ImageOpticalDevice` を持つ `DeviceIoLock` | `begin_session("test")` を呼ぶ | セッションが得られ、生存中はロックが保持される |
| TU-10-02 | セッションを 2 つ、別スレッドから取得 | 1 つ目を破棄する | 2 つ目が取得でき、`LockWaitStats` の待ち時間が更新される |
| TU-10-03 | セッション | `test_unit_ready()` を呼ぶ | `Result<void>` が成功する |
| TU-10-04 | NOT READY を注入したデバイス | `test_unit_ready()` を呼ぶ | `kNoMedium` を返す |
| TU-10-05 | セッション | `read_capacity()` を呼ぶ | `last_lba` と `block_length` が返る |
| TU-10-06 | セッション | `read10(0, 1, out)` を呼ぶ | 2048 バイト読め、`commands_issued` が 1 増える |
| TU-10-07 | `max_transfer_blocks = 1` のデバイス | `read10(0, 2, out)` を呼ぶ | `kDeviceIo` を返し、`commands_issued` が増えない |
| TU-10-08 | `max_transfer_blocks = 128` のデバイス | `read10(0, 128, out)` を呼ぶ | 成功する（境界値） |
| TU-10-09 | 出力バッファがブロック数に対して小さい | `read10()` を呼ぶ | `kDeviceIo` を返し、I/O を発行しない |
| TU-10-10 | UNIT ATTENTION を 1 回だけ注入したデバイス | `read10()` を呼ぶ | 自動再実行され最終的に成功し、`commands_issued` が 2 になる |
| TU-10-11 | UNIT ATTENTION を無制限に注入したデバイス | `read10()` を呼ぶ | `kUnitAttentionExhausted` を返す |
| TU-10-12 | UNIT ATTENTION の後に成功したセッション | 続けて UNIT ATTENTION を注入する | 予算が `reset()` されているため再び再実行できる |
| TU-10-13 | MEDIUM ERROR を注入したデバイス | `read10()` を呼ぶ | `kDeviceIo` を返し、`sense` が `Error` に保持される |
| TU-10-15 | 成功した `read10()` | `Statistics::bytes_read` を検査する | 転送バイト数が加算されている |
| TU-10-17 | CHECK CONDITION をセンスなしで返すバックエンド | `read10()` を呼ぶ | `kDeviceIo` を返し、`sense` は保持されない（センスを取り出せないバックエンドを成功として扱わない） |
| TU-10-18 | READ CAPACITY(10) に成功を返すが転送長 0 のバックエンド | `read_capacity()` を呼ぶ | `kDeviceIo` を返す（ゼロ初期化バッファを容量 0 として通さない） |
| TU-10-19 | ログレベル `kTrace` の `Logger` | `begin_session("scan")` を呼ぶ | 用途名を含む TRACE ログが 1 行記録される |
| TU-10-20 | 既定のログレベル (`kInfo`) の `Logger` | `begin_session("scan")` を呼ぶ | ログは記録されない（整形前にレベルを判定する / F-12） |
| TU-10-21 | コマンドを発行できず `Error` を返すバックエンド | `test_unit_ready()` を呼ぶ | バックエンドの `Error` がそのまま返る |
| TU-10-22 | セッション | `get_configuration()` を呼ぶ | `current_profile` が返り、`commands_issued` が 1 増える |
| TU-10-23 | セッション | `read_disc_information()` を呼ぶ | `status` と `last_track` が返る |
| TU-10-24 | セッション | `read_track_information(1)` を呼ぶ | 開始 LBA / トラック長 / NWA / LRA が返る |
| TU-10-25 | 応答長が足りないバックエンド | `get_configuration()` を呼ぶ | `kDeviceIo` を返す |
| TU-10-26 | エラーを注入したデバイス | `read_disc_information()` を呼ぶ | `kDeviceIo` を返す |
| TU-10-27 | エラーを注入したデバイス | `read_track_information(1)` を呼ぶ | `kDeviceIo` を返す |
| TU-10-28 | UNIT ATTENTION を 1 回だけ注入したデバイス | `read10()` を呼ぶ | `unit_attention_retries` が 1 増え、`retries` は 0 のまま |
| TU-10-31 | POW 機能を current で宣言したイメージ | `get_feature_current(0x0038)` を呼ぶ | `true` が返り、`commands_issued` が 1 増える |
| TU-10-32 | エラーを注入したデバイス | `get_feature_current(0x0038)` を呼ぶ | `kDeviceIo` を返す |
| TU-10-33 | 発行した CDB を記録するバックエンド | `start_unit(false)` を呼ぶ | 6 バイトの CDB でオペコード 1Bh、Immed（バイト 1 の bit 0）が 0、バイト 4 が 01h（Start=1、LoEj=0、Power Conditions=0） |
| TU-10-34 | 同上 | `start_unit(true)` を呼ぶ | バイト 4 が 03h（Start=1、LoEj=1） |
| TU-10-35 | 同上、`Config{timeout = 30 s, start_stop_unit_timeout = 120 s}` | `start_unit(false)` と `test_unit_ready()` を呼ぶ | `start_unit()` は 120 s、`test_unit_ready()` は 30 s をバックエンドへ渡す |
| TU-10-36 | `START STOP UNIT` にエラーを注入したデバイス | `start_unit(false)` を呼ぶ | `kDeviceIo` を返す |
| TU-10-37 | `removable_medium_load = true` のイメージ | `can_load_medium()` を呼ぶ | `true` が返り、`commands_issued` が 1 増える |
| TU-10-38 | GET CONFIGURATION にエラーを注入したデバイス | `can_load_medium()` を呼ぶ | `kDeviceIo` を返す |
| TU-10-39 | TEST UNIT READY に `SK=2, ASC=3Ah, ASCQ=02h` を注入したデバイス | `test_unit_ready()` を呼ぶ | `kTrayOpen` を返す |
| TU-10-40 | 発行した CDB を記録するバックエンド | `prevent_medium_removal()` を呼ぶ | 6 バイトの CDB でオペコード 1Eh、バイト 4 が 01h。`medium().is_removal_prevented()` が `true` になる |
| TU-10-41 | 同上、抑止した後 | `allow_medium_removal()` を呼ぶ | バイト 4 が 00h の CDB を出し、`is_removal_prevented()` が `false` になる |
| TU-10-42 | PREVENT ALLOW にエラーを注入したデバイス | `prevent_medium_removal()` を呼ぶ | `kDeviceIo` を返し、`is_removal_prevented()` は `false` のまま |
| TU-10-43 | 抑止して監視を始めた後、READ(10) に 6/28/00 を 1 回だけ注入したデバイス | `read10()` を呼ぶ | `kMediaChanged` を返し、READ(10) を出し直さない。`medium().has_changed()` が `true` になる |
| TU-10-44 | 抑止していない、READ(10) に 6/28/00 を 1 回だけ注入したデバイス | `read10()` を呼ぶ | 出し直して成功し、`has_changed()` は `false` のまま（レディ待ちの 6/28/00 と同じ扱い） |
| TU-10-45 | メディア交換を検出した後 | `read10()` を呼ぶ | ドライブへ送らずに `kMediaChanged` を返す（`commands_issued` が増えない） |
| TU-10-46 | メディア交換を検出した後 | `allow_medium_removal()` を呼ぶ | ドライブへ送って成功する |
| TU-10-47 | 抑止して監視を始めた後、READ(10) に 2/3A/01 を注入したデバイス | `read10()` を呼ぶ | `kMediaChanged` を返し、`has_changed()` が `true` になる |
| TU-10-48 | 抑止したが監視していない、READ(10) に 2/3A/01 を注入したデバイス | `read10()` を呼ぶ | `kNoMedium` を返し、`has_changed()` は `false` のまま |
| TU-10-49 | 抑止した後、READ(10) に 6/29/00 を 1 回だけ注入し、発行した CDB を記録するデバイス | `read10()` を呼ぶ | PREVENT（バイト 4 が 01h）を出してから READ(10) を出し直して成功する |
| TU-10-50 | 抑止していない、READ(10) に 6/29/00 を 1 回だけ注入し、発行した CDB を記録するデバイス | `read10()` を呼ぶ | PREVENT を出さずに READ(10) を出し直して成功する |
| TU-10-51 | `ImageOpticalDevice` を持つ `DeviceIoLock` | `medium()` を 2 回呼ぶ | 同じ `MediumWatch` を返し、セッションが書いた抑止の状態が読める |
| TU-10-52 | 抑止して監視を始めた後、READ(10) に 6/2A/01 を 1 回だけ注入し、発行した CDB を記録するデバイス | `read10()` を呼ぶ | PREVENT を出さずに READ(10) を出し直して成功し、メディア交換を検出しない |
| TU-10-53 | 抑止して監視を始めた後、READ(10) に MEDIUM ERROR を注入したデバイス | `read10()` を呼ぶ | `kDeviceIo` を返し、メディア交換を検出しない |
| TU-10-54 | 抑止して監視を始めた後、READ(10) に 6/29/00 を、PREVENT ALLOW に 6/28/00 を 1 回ずつ注入したデバイス | `read10()` を呼ぶ | `kMediaChanged` を返し、`has_changed()` が `true` になる。READ(10) を出し直さない |
| TU-10-55 | PREVENT ALLOW にエラーを注入したデバイス | `allow_medium_removal()` を呼ぶ | `kDeviceIo` を返し、`is_removal_prevented()` は `false` になる |
| TU-10-56 | 抑止した後、READ(10) に 6/29/00 を毎回注入し、発行した CDB を記録するデバイス | `read10()` を呼ぶ | `kUnitAttentionExhausted` を返す。READ(10) を 5 回、PREVENT を 4 回出す（`DeviceIoLock::Config` の既定の上限 4） |
| TU-10-57 | 抑止したが監視していない、READ(10) に 6/28/00 を 1 回だけ注入したデバイス | `read10()` を呼ぶ | `kMediaChanged` を返し、READ(10) を出し直さない。`has_changed()` が `true` になる |
| TU-10-58 | 抑止した後、READ(10) と PREVENT ALLOW に 6/29/00 を 1 回ずつ注入し、発行した CDB を記録するデバイス | `read10()` を呼ぶ | 成功し、PREVENT を 2 回だけ出す（6/29/00 を受けた PREVENT の出し直しの前に送り直さない） |
| TU-10-59 | 発行した CDB を記録するバックエンド | `eject_medium()` を呼ぶ | 6 バイトの CDB でオペコード 1Bh、Immed（バイト 1 の bit 0）が 0、バイト 4 が 02h（Start=0、LoEj=1、Power Conditions=0） |
| TU-10-60 | 同上、`Config{timeout = 30 s, start_stop_unit_timeout = 120 s}` | `eject_medium()` を呼ぶ | 30 s をバックエンドへ渡す |
| TU-10-61 | 仮想ディスクを包み、発行した CDB を記録するデバイス | `eject_medium()` を呼ぶ | 成功し、仮想ディスクへ届いた CDB のバイト 4 が 02h |
| TU-10-62 | `START STOP UNIT` にエラーを注入したデバイス | `eject_medium()` を呼ぶ | `kDeviceIo` を返す |

> **番号 TU-10-14 は欠番とし、再利用しない。**ASC 6Fh を特別に扱うのをやめた（functional-design-device.md「SenseData」）。

> **番号 TU-10-29 / TU-10-30 は欠番とし、再利用しない。**層数の取得と READ DISC STRUCTURE の発行を削除した（functional-design-device.md「MediaInfo / identify_media」）。

> **番号 TU-10-16 は欠番とし、再利用しない。** 型の制約（コピー・ムーブ禁止）は
> `src/device/device_io_lock.cpp` の `static_assert` へ移した
> （[development-guidelines.md](../development-guidelines.md)「型の制約は `static_assert`
> で表明する」）。

## PosixSystemCalls

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-11-01 | `"/dev/null"`, `O_RDONLY` | `open_device()` を呼ぶ | 0 以上の fd を返す |
| TU-11-02 | TU-11-01 で得た fd | `close_device()` を呼ぶ | 0 を返す |
| TU-11-03 | 存在しないパス | `open_device()` を呼ぶ | `-1` を返し、`last_errno()` が `ENOENT` になる |
| TU-11-04 | `/dev/null` の fd | `sg_io()` を呼ぶ | `-1` を返す（`/dev/null` は SG デバイスではない） |
| TU-11-05 | `/dev/null` の fd | `block_sect_get()` を呼ぶ | `-1` を返す（`/dev/null` はブロックデバイスではない） |
| TU-11-06 | `"/dev/null"` | `stat_mode()` を呼ぶ | 0 を返し、文字デバイスのモードが書かれる |
| TU-11-07 | 存在しないパス | `stat_mode()` を呼ぶ | `-1` を返し、`last_errno()` が `ENOENT` になる |

## ScsiOpticalDevice

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-12-01 | `FakeSystemCalls`（`open` 成功 / `BLKSECTGET` が 512 を書く） | `open()` を呼ぶ | 成功し、`capabilities().max_transfer_blocks == 128`（512×512B ÷ 2048B） |
| TU-12-02 | `BLKSECTGET` が 0 を書く | `open()` を呼ぶ | `kDeviceIo` を返す（HW-2 / A-12） |
| TU-12-03 | `BLKSECTGET` が 3 を書く（2048 バイト未満） | `open()` を呼ぶ | `kDeviceIo` を返す（1 論理ブロックに満たない） |
| TU-12-04 | `BLKSECTGET` が 4 を書く | `open()` を呼ぶ | `max_transfer_blocks == 1`（境界値） |
| TU-12-05 | `BLKSECTGET` が `-1` を返す | `open()` を呼ぶ | `kDeviceIo` を返す |
| TU-12-06 | `open` が `-1` / `errno=ENOENT` | `open()` を呼ぶ | `kDeviceNotFound` を返す |
| TU-12-07 | `open` が `-1` / `errno=EACCES` | `open()` を呼ぶ | `kDevicePermission` を返す |
| TU-12-08 | `open` が `-1` / `errno=EBUSY` | `open()` を呼ぶ | `kDeviceBusy` を返す |
| TU-12-09 | `open` が `-1` / `errno=EIO`（その他） | `open()` を呼ぶ | `kDeviceIo` を返す |
| TU-12-10 | `exclusive = true` | `open()` を呼ぶ | `SystemCalls::open_device` に `O_EXCL` を含むフラグが渡る |
| TU-12-11 | `exclusive = false` | `open()` を呼ぶ | `O_EXCL` を含まないフラグが渡る |
| TU-12-12 | 正常な `SG_IO`（status=0） | `execute()` を呼ぶ | `status == 0`、`transferred` が要求長から残余を引いた値になる |
| TU-12-13 | `SG_IO` が CHECK CONDITION とセンスを返す | `execute()` を呼ぶ | `status == 2`、`sense` に SK/ASC/ASCQ が入る |
| TU-12-14 | `SG_IO` が `-1` を返す | `execute()` を呼ぶ | `kDeviceIo` を返す |
| TU-12-15 | `SG_IO` が `host_status != 0` を返す | `execute()` を呼ぶ | `kDeviceIo` を返す |
| TU-12-16 | `DataBuffer::Direction::kNone` | `execute()` を呼ぶ | `sg_io_hdr_t::dxfer_direction` が `SG_DXFER_NONE` になる |
| TU-12-17 | `DataBuffer::Direction::kFromDevice` | `execute()` を呼ぶ | `SG_DXFER_FROM_DEV` になり、バッファのアドレスと長さが渡る |
| TU-12-18 | 開いていないデバイス | `execute()` を呼ぶ | `kDeviceNotFound` を返す |
| TU-12-19 | 開いたデバイス | デストラクタを走らせる | `close_device()` が 1 回だけ呼ばれる |
| TU-12-20 | 開いていないデバイス | デストラクタを走らせる | `close_device()` が呼ばれない |
| TU-12-21 | `DataBuffer::Direction::kToDevice` | `execute()` を呼ぶ | `SG_DXFER_TO_DEV` になる（P1 で使う方向。現時点では組み立てのみ検証） |
| TU-12-22 | 17 バイトの CDB | `execute()` を呼ぶ | `kDeviceIo` を返す（`SG_IO` が受け付ける CDB は 16 バイトまで） |
| TU-12-23 | `BLKSECTGET` が失敗したデバイス | `open()` を呼ぶ | 失敗し、`close_device()` が呼ばれて fd が残らない |
| TU-12-24 | 範囲外の値を `DataBuffer::Direction` へキャスト | `execute()` を呼ぶ | `SG_DXFER_NONE` として扱う（転送しない） |
| TU-12-25 | `open` が `-1` / `errno=ENOMEDIUM` | `open()` を呼ぶ | `kNoMedium` を返す |
| TU-12-26 | `stat_mode` が文字デバイスのモードを書く | `open()` を呼ぶ | `kNotBlockDevice` を返し、`open_device()` を呼ばない |
| TU-12-27 | `stat_mode` が `-1` / `errno=ENOENT` | `open()` を呼ぶ | `kDeviceNotFound` を返し、`open_device()` を呼ばない |
| TU-12-28 | 既定の `FakeSystemCalls` | `open()` を呼ぶ | `open_device()` に渡すフラグに `O_RDWR` と `O_NONBLOCK` が入る |

## media_info.hpp の値型と MMC 応答の解釈

`MediaType` / `DiscStatus` / `MediaInfo` は M1 では `udf/volume_probe.hpp` にあった。
由来が MMC コマンドの応答であるため `device/media_info.hpp` へ移し、
応答の解釈も同じ場所の純関数として持つ。`DeviceSession` を介さずに全分岐を検証する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-24-01 | Current Profile が `0x40` の Feature Header | `parse_configuration()` を呼ぶ | `MediaType` が `kBdRom` になる |
| TU-24-02 | Current Profile が `0x41` | 同上 | `kBdR` になる（SRM） |
| TU-24-03 | Current Profile が `0x42` | 同上 | `kBdR` になる（RRM） |
| TU-24-04 | Current Profile が `0x43` | 同上 | `kBdRe` になる |
| TU-24-05 | Current Profile が `0x00` | 同上 | `kUnknown` になる |
| TU-24-06 | 8 バイトに満たない応答 | `parse_configuration()` を呼ぶ | `kDeviceIo` を返す |
| TU-24-07 | Disc Status が 00b | `parse_disc_information()` を呼ぶ | `kEmpty` になる |
| TU-24-08 | Disc Status が 01b | 同上 | `kIncomplete` になる |
| TU-24-09 | Disc Status が 10b | 同上 | `kFinalized` になる |
| TU-24-10 | Disc Status が 11b | 同上 | `kOther` になる |
| TU-24-11 | 最終トラック番号を持つ応答 | 同上 | `last_track` が読める |
| TU-24-12 | Disc Information の必須長に満たない応答 | 同上 | `kDeviceIo` を返す |
| TU-24-13 | NWA_V と LRA_V がともに 1 の応答 | `parse_track_information()` を呼ぶ | NWA / LRA の両方が有効になる |
| TU-24-14 | NWA_V が 0 の応答 | 同上 | `next_writable_valid` が `false` になる |
| TU-24-15 | LRA_V が 0 の応答 | 同上 | `last_recorded_valid` が `false` になる |
| TU-24-16 | 開始 LBA とトラック長を持つ応答 | 同上 | 両方が読める |
| TU-24-17 | Track Information の必須長に満たない応答 | 同上 | `kDeviceIo` を返す |
| TU-24-18 | `MediaType` / `DiscStatus` の全列挙値 | `to_string()` を呼ぶ | 各列挙値に対応する ASCII 文字列を返し、値どうしが重複しない |
| TU-24-19 | 範囲外の値を `MediaType` / `DiscStatus` へキャスト | `to_string()` を呼ぶ | 既定の文字列（`unknown` / `other`）を返す |
| TU-24-31 | `sequential_without_pow` が真の `MediaInfo` と、偽の `MediaInfo`（BD-R・BD-RE incomplete・BD-ROM） | `may_have_unrecorded_area()` を呼ぶ | 前者は `true`、後者はいずれも `false`（SRM-POW の BD-R だけが未記録の領域を持つ） |
| TU-24-32 | 機能コードが一致し Current が 1 の GET CONFIGURATION 応答（RT = 10b） | `parse_feature_current()` を呼ぶ | `true` を返す |
| TU-24-33 | 機能コードが一致し Current が 0 の応答 / Feature Header だけの応答 / 機能コードが異なる応答 | 同上 | いずれも `false` を返す |
| TU-24-34 | Feature Header に満たない応答 | 同上 | `kDeviceIo` を返す |
| TU-24-35 | セッション番号の LSB と MSB を持つ Track Information Block / MSB の位置（byte 33）に届かない 32 バイトの応答 | `parse_track_information()` を呼ぶ | 前者は `session` が両方を組み合わせた値、後者は LSB だけの値になる |
| TU-24-36 | State of Last Session が 11b の応答 / 00b・01b・10b の応答 | `parse_disc_information()` を呼ぶ | 前者は `last_session_complete` が `true`、後者はいずれも `false` |
| TU-24-37 | Feature Code 0003h で Load ビットが 1 の Feature Descriptor を持つ GET CONFIGURATION 応答 | `parse_removable_medium_load()` を呼ぶ | `true` |
| TU-24-38 | Feature Code 0003h で Load ビットが 0 の Feature Descriptor | 同上 | `false` |
| TU-24-39 | Feature Header だけの応答 | 同上 | `false` |
| TU-24-40 | Feature Code が 0003h でない Feature Descriptor | 同上 | `false` |
| TU-24-41 | Feature Code 0003h の Feature Descriptor が 4 バイト目の手前で切れた応答 | 同上 | `false` |
| TU-24-42 | Feature Header（8 バイト）に満たない応答 | 同上 | `kDeviceIo` |
| TU-24-43 | Current Profile が 0008h / 0009h / 000Ah | `media_type_of()` を呼ぶ | どれも `kCd` |
| TU-24-44 | Current Profile が MMC-6 Table 92 の DVD の各 Profile（0010h〜0018h、001Ah、001Bh、002Ah、002Bh） | 同上 | どれも `kDvd` |
| TU-24-45 | Current Profile が MMC-6 Table 92 の HD DVD の各 Profile（0050h〜0053h、0058h、005Ah） | 同上 | どれも `kHdDvd` |
| TU-24-46 | Current Profile が 0002h〜0005h | 同上 | どれも `kRemovableDisk` |
| TU-24-47 | Current Profile が 0001h・0020h・0044h・FFFFh | 同上 | どれも `kUnknown` |
| TU-24-48 | `kCd` / `kDvd` / `kHdDvd` / `kRemovableDisk` | `is_unsupported_media()` を呼ぶ | どれも `true` |
| TU-24-49 | `kBdRom` / `kBdR` / `kBdRe` / `kUnknown` | 同上 | どれも `false` |
| TU-24-50 | Free Blocks（16〜19 バイト目）を持つ Track Information Block | `parse_track_information()` を呼ぶ | `free_blocks` が読める |

> **番号 TU-24-20〜30 は欠番とし、再利用しない。**層数の取得と READ DISC STRUCTURE の発行を削除した（functional-design-device.md「MediaInfo / identify_media」）。

## identify_media

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-25-01 | 3 コマンドすべてに応答するデバイス | `identify_media()` を呼ぶ | 種別・状態・総ブロック数がそろった `MediaInfo` が返る |
| TU-25-02 | GET CONFIGURATION に失敗するデバイス | `identify_media()` を呼ぶ | 種別が `kUnknown` のまま成功し、WARNING ログが 1 行残る |
| TU-25-03 | READ DISC INFORMATION に失敗するデバイス | `identify_media()` を呼ぶ | 状態が `kOther` のまま成功し、WARNING ログが 1 行残る |
| TU-25-04 | Disc Status が空でなく、READ CAPACITY(10) に失敗するデバイス | `identify_media()` を呼ぶ | `kDeviceIo` を返す（総ブロック数なしでは走査位置を決められない） |
| TU-25-05 | 3 コマンドすべてに応答するデバイス | 呼び出し後に `commands_issued` を検査する | 3 になる（各コマンドを 1 回だけ発行し、READ DISC STRUCTURE を発行しない） |
| TU-25-07 | GET CONFIGURATION に失敗するデバイス、ログレベル `kError` | `identify_media()` を呼ぶ | 成功し、WARNING ログを出さない |
| TU-25-11 | BD-R SRM で POW 機能が current でないデバイス | `identify_media()` を呼ぶ | `sequential_without_pow` が `true` になる |
| TU-25-12 | BD-R SRM で POW 機能が current のデバイス / BD-RE のデバイス | `identify_media()` を呼ぶ | `sequential_without_pow` が `false` になる。BD-RE では POW 機能を問い合わせない（`commands_issued` が 3） |
| TU-25-13 | BD-R SRM で、POW 機能の問い合わせに失敗するデバイス | `identify_media()` を呼ぶ | 成功し、WARNING ログが 1 行残り、`sequential_without_pow` が `true` になる |
| TU-25-14 | Disc Status が空で、READ CAPACITY(10) に失敗するデバイス（未フォーマットの BD-RE の模擬） | `identify_media()` を呼ぶ | 成功し、`status` が `kEmpty`、`total_blocks` が 0 |
| TU-25-15 | 3 コマンドすべてに応答するデバイス | `DeviceIoLock` を渡して `identify_media()` を呼ぶ | セッションを渡す版と同じ `MediaInfo` が返り、ロックの取得が 1 回だけ記録される |
| TU-25-16 | Free Blocks を持つトラックを複数宣言したデバイス | `count_free_blocks()` を呼ぶ | 全トラックの Free Blocks の和を返す |
| TU-25-17 | READ DISC INFORMATION に失敗するデバイス | `count_free_blocks()` を呼ぶ | その `Error` を返す |
| TU-25-18 | READ TRACK INFORMATION に失敗するデバイス | `count_free_blocks()` を呼ぶ | その `Error` を返す |

> **番号 TU-25-06 / TU-25-08〜10 は欠番とし、再利用しない。**層数の取得と READ DISC STRUCTURE の発行を削除した（functional-design-device.md「MediaInfo / identify_media」）。

## MediumWatch

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-66-01 | 既定構築した `MediumWatch` | 状態を読む | `is_removal_prevented()` も `has_changed()` も `false` |
| TU-66-02 | 既定構築した `MediumWatch` | `set_removal_prevented(true)`、続けて `false` | `is_removal_prevented()` がそれぞれの値になる |
| TU-66-03 | `report_change()` の後 | `has_changed()` と `wait_for_change()` を呼ぶ | どちらも `true`（待たずに戻る） |
| TU-66-04 | 変化していない `MediumWatch` と、停止を求めた停止トークン | `wait_for_change()` を呼ぶ | `false` を返す |
| TU-66-05 | 別のスレッドが `wait_for_change()` で待っている | `report_change()` を呼ぶ | 待ちが `true` で戻る |
| TU-66-06 | 既定構築した `MediumWatch` | `start_watching()` を呼ぶ | `is_watching()` が `false` から `true` になる |

## ReadyWaiter

TU-65。レディ待ちの状態遷移（functional-design-device.md「ReadyWaiter」）を確かめる。
前提条件の「時計」は時刻を進められる偽の `WaitClock` で、待つたびに待った長さだけ時刻が進む。
`ready_timeout` は特に書かなければ 90 秒、`load_medium` は特に書かなければ無効。
「1 回目」「2 回目」は TEST UNIT READY の応答の順を指し、書いた回の後はすべて GOOD とする。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-65-01 | TEST UNIT READY が GOOD のデバイス | `wait()` を呼ぶ | 成功し、発行したコマンドは 1 つで、待たない |
| TU-65-02 | 1 回目 2/04/02 | `wait()` を呼ぶ | 成功し、`START STOP UNIT` を 1 回出す（コマンドは 3 つ）。待たない |
| TU-65-03 | 1 回目 2/04/00 | `wait()` を呼ぶ | 成功し、`START STOP UNIT` を 1 回出す |
| TU-65-04 | 1 回目 2/04/01 | `wait()` を呼ぶ | 成功し、`START STOP UNIT` を出さない。1 秒を 1 回待つ |
| TU-65-05 | 1 回目 2/04/07 | `wait()` を呼ぶ | 成功し、1 秒を 1 回待つ。`START STOP UNIT` を出さない |
| TU-65-06 | 1 回目 2/3E/00、2 回目 2/04/02 | `wait()` を呼ぶ | 成功し、`START STOP UNIT` を 1 回出す（出し直した後の応答で次を決める） |
| TU-65-07 | 1 回目 2/3A/00 | `wait()` を呼ぶ | `kNoMedium` を返す |
| TU-65-08 | 1 回目 2/3A/01 | `wait()` を呼ぶ | `kNoMedium` を返す |
| TU-65-09 | 1 回目 2/3A/02、`load_medium` 無効 | `wait()` を呼ぶ | `kTrayOpen` を返し、GET CONFIGURATION を出さない |
| TU-65-10 | 1 回目 2/3A/02、`load_medium` 有効、ドライブが Load ビットを持つ | `wait()` を呼ぶ | 成功し、GET CONFIGURATION と `START STOP UNIT` を 1 回ずつ出す |
| TU-65-11 | 1 回目 2/3A/02、`load_medium` 有効、Load ビットが 0 | `wait()` を呼ぶ | `kTrayOpen` を返し、`START STOP UNIT` を出さない |
| TU-65-12 | 1 回目 2/3A/02、`load_medium` 有効、Removable Medium Feature を持たないドライブ | `wait()` を呼ぶ | `kTrayOpen` を返す |
| TU-65-13 | 1 回目 2/3A/02、`load_medium` 有効、GET CONFIGURATION が失敗する | `wait()` を呼ぶ | `kDeviceIo` を返す |
| TU-65-14 | 1 回目 2/3A/02、`load_medium` 有効、Load ビットあり、`START STOP UNIT` が失敗する | `wait()` を呼ぶ | `kDeviceIo` を返す |
| TU-65-15 | TEST UNIT READY が常に 2/3A/02、`load_medium` 有効、Load ビットあり | `wait()` を呼ぶ | `kTrayOpen` を返す。`START STOP UNIT` は 1 回だけ |
| TU-65-16 | 1 回目 2/04/04 | `wait()` を呼ぶ | `kDeviceIo` を返す |
| TU-65-17 | 1 回目 2/04/08 | `wait()` を呼ぶ | `kDeviceIo` を返す |
| TU-65-18 | 1 回目が NOT READY 以外のセンス（SK=3 / ASC=11h） | `wait()` を呼ぶ | `kDeviceIo` を返し、そのセンスが `Error` に残る |
| TU-65-19 | 1 回目がセンスを伴わない失敗 | `wait()` を呼ぶ | `kDeviceIo` を返す |
| TU-65-20 | 1 回目 2/04/02、`START STOP UNIT` が失敗する | `wait()` を呼ぶ | `kDeviceIo` を返す |
| TU-65-21 | 1 回目 2/04/02、2 回目（待機）2/04/02 | `wait()` を呼ぶ | `kDeviceIo` を返す。`START STOP UNIT` は 1 回だけ |
| TU-65-22 | 1 回目 2/04/01、2 回目（待機）2/3A/01 | `wait()` を呼ぶ | `kNoMedium` を返す |
| TU-65-23 | 1 回目 2/04/01、2 回目（待機）2/3A/02 | `wait()` を呼ぶ | `kTrayOpen` を返す |
| TU-65-24 | 1 回目 2/04/01、2 回目（待機）2/04/04 | `wait()` を呼ぶ | `kDeviceIo` を返す |
| TU-65-25 | TEST UNIT READY が常に 2/04/01、`ready_timeout` 3 秒 | `wait()` を呼ぶ | `kReadyTimeout` を返す。1 秒の待ちを 3 回した後に失敗し、`sense` が 2/04/01、`detail` が `2/04/01` を含む |
| TU-65-26 | TEST UNIT READY が常に 2/04/07、`ready_timeout` 3 秒 | `wait()` を呼ぶ | `kReadyTimeout` を返す |
| TU-65-27 | 1 回目の応答を受けた時点で時計が `ready_timeout` を超えている。1 回目 2/3A/01 | `wait()` を呼ぶ | `kNoMedium` を返す（失敗が決まる応答ではタイムアウトにしない） |
| TU-65-28 | 同上の時計。1 回目 2/04/02 | `wait()` を呼ぶ | `kReadyTimeout` を返し、`START STOP UNIT` を出さない |
| TU-65-29 | 同上の時計。1 回目 2/3A/02、`load_medium` 有効 | `wait()` を呼ぶ | `kReadyTimeout` を返し、GET CONFIGURATION を出さない |
| TU-65-30 | 1 回目 2/04/02 で時計は超えていない。`START STOP UNIT` の間に時計が `ready_timeout` を超える | `wait()` を呼ぶ | 成功する（GOOD では時計を見ない） |
| TU-65-31 | TEST UNIT READY が常に 2/04/01、`ready_timeout` 1 秒、ERROR を記録する `Logger` | `wait()` を呼ぶ | ERROR の行が 1 行記録され、`2/04/01` を含む |
| TU-65-32 | `SteadyWaitClock` | `sleep_for(1 ms)` の前後で `now()` を読む | 後の時刻が前の時刻から 1 ms 以上進んでいる |
