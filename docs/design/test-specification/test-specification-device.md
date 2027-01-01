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
| TU-07-12 | Response Code が 71h（Deferred Error）の固定形式センスバッファ | `parse_sense()` を呼ぶ | `sense_key` が取り出される |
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
| TU-07-26 | `SK=2, ASC=04h, ASCQ=04h` | `is_format_in_progress()` | `true` |
| TU-07-27 | `SK=0, ASC=04h, ASCQ=04h` | 同上 | `false` |
| TU-07-28 | `SK=2, ASC=3Ah, ASCQ=04h` | 同上 | `false` |
| TU-07-29 | `SK=2, ASC=04h, ASCQ=01h` | 同上 | `false` |
| TU-07-30 | 18 バイトの固定形式センスで SKSV が 1、byte 16-17 が 8000h | `parse_progress_indication()` | `0x8000` |
| TU-07-31 | 同上で SKSV が 0 | 同上 | `std::nullopt` |
| TU-07-32 | 17 バイトのセンス | 同上 | `std::nullopt` |
| TU-07-33 | `SK=3, ASC=31h` と `SK=2, ASC=3Ah` | `is_medium_format_corrupted()` | 前者は `true`、後者は `false` |
| TU-07-34 | Response Code が 70h の固定形式センスバッファ | `parse_sense()` を呼ぶ | `is_deferred` が偽 |
| TU-07-35 | Response Code が 71h の固定形式センスバッファ | `parse_sense()` を呼ぶ | `is_deferred` が真 |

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
| TU-09-08 | 任意のイメージ | 未対応オペコード (`0xA8`) を実行 | CHECK CONDITION、SK=5 / ASC=20h |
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

書き込みの観点で使う「BD-RE のイメージ」は Current Profile 0043h のもの、「BD-R のイメージ」は Current Profile 0041h で、トラック 1 つ（開始 0、NWA 0 が有効、LRA は無効）と、LBA 0 からの未記録を Blank Check で宣言したものを指す。

「BD-R（POW）のイメージ」は、トラックの大きさを 128 にした BD-R のイメージで POW 機能を current にし、LBA 0〜31 を WRITE(12) で記録したもの（NWA 32）を指す（TU-09-176 以降）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-09-65 | BD-RE のイメージ | LBA 0 から 1 ECC ブロック分（32 ブロック）を WRITE(12) で書き、READ(10) で読む | SYNCHRONIZE CACHE を待たずに、書いた内容が読める（ECC ブロック分が揃った） |
| TU-09-66 | BD-RE のイメージ | LBA 0 に 1 ブロックを WRITE(12) で書き、SYNCHRONIZE CACHE の前に READ(10) で読む | 書く前の内容が返る（記録していない） |
| TU-09-67 | 同上 | SYNCHRONIZE CACHE の後に、LBA 0〜31 を READ(10) で読む | LBA 0 が書いた内容になり、LBA 1〜31 は書く前の内容のまま |
| TU-09-68 | BD-RE のイメージ | LBA 0 に 1 ブロックを書き、続けて LBA 64 に 1 ブロックを書いた後、SYNCHRONIZE CACHE を出さずに LBA 0 を読む | LBA 0 が書いた内容になる（連続しない位置への書き込みで記録された） |
| TU-09-69 | BD-R のイメージ | NWA（LBA 0）に 1 ブロックを書き、READ TRACK INFORMATION を実行する | NWA が 1 になり、LRA_V は立たない |
| TU-09-70 | 同上 | 続けて SYNCHRONIZE CACHE を実行し、READ TRACK INFORMATION を実行する | LRA が 31、LRA_V が立ち、NWA が 32 になる |
| TU-09-71 | 同上 | SYNCHRONIZE CACHE の後に LBA 0〜31 を READ(10) で読む | LBA 0 が書いた内容、LBA 1〜31 がゼロになる（部分 ECC ブロックのゼロ埋め） |
| TU-09-72 | BD-R のイメージ | NWA に 1 ブロックを書き、SYNCHRONIZE CACHE の前に LBA 0 を READ(10) で読む | CHECK CONDITION、SK=8 / ASC=00h（記録していないデータを返さない） |
| TU-09-73 | BD-R のイメージ | NWA に 16 ブロック、続けて 16 ブロックを書き、READ TRACK INFORMATION を実行する | SYNCHRONIZE CACHE を待たずに LRA が 31、LRA_V が立つ（ECC ブロック分が揃った） |
| TU-09-74 | BD-R のイメージ | NWA でない LBA 32 に WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h |
| TU-09-75 | BD-R SRM のプロファイルで `tracks` を宣言していないイメージ | LBA 0 に WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h（追記できるトラックが無い） |
| TU-09-76 | BD-R のイメージで、トラックの大きさを 32 ブロックにしたもの | NWA から 33 ブロックを WRITE(12) で書く | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h（トラックの境界をまたぐ） |
| TU-09-77 | Current Profile 0040h（BD-ROM）のイメージ | WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=30h / ASCQ=05h |
| TU-09-78 | 8 ブロックのイメージ | LBA 7 から 2 ブロックを WRITE(12) で書く | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=00h（範囲外） |
| TU-09-79 | 転送元バッファが転送長より小さい | WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=24h |
| TU-09-80 | 長さ 11 の WRITE(12) の CDB | `execute()` を呼ぶ | CHECK CONDITION、SK=5 / ASC=24h |
| TU-09-81 | 長さ 9 の SYNCHRONIZE CACHE の CDB | `execute()` を呼ぶ | CHECK CONDITION、SK=5 / ASC=24h |
| TU-09-82 | 書き込みを受けていないイメージ | SYNCHRONIZE CACHE を実行する | GOOD |
| TU-09-83 | 任意のイメージ | 転送長 0 の WRITE(12) を実行する | GOOD |
| TU-09-84 | `InjectionRule{opcode=AAh, lba=5}` | LBA 5 に WRITE(12) を実行する | 注入が発火する（WRITE(12) の LBA で照合する） |
| TU-09-85 | 同上の BD-RE のイメージ | LBA 5 に 1 ECC ブロック分を書いて注入で失敗した後、SYNCHRONIZE CACHE を実行して LBA 5 を読む | 書く前の内容が返る（失敗した書き込みは記録されない） |
| TU-09-86 | `InjectionRule{opcode=35h}` | SYNCHRONIZE CACHE を実行する | 注入が発火する |
| TU-09-87 | BD-R のイメージ | NWA に 1 ブロックを書き、SYNCHRONIZE CACHE の後に LBA 0 を READ(10) で読む | 書いた内容が返る（未記録の開始位置が記録した範囲の後ろへ進む） |
| TU-09-88 | BD-R のイメージで、トラックの NWA_V を立てていないもの | NWA と同じ LBA 0 に WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h（有効な NWA が無い） |
| TU-09-89 | BD-R のイメージで、トラックを 2 つ（開始 0 と 32、大きさ 32、NWA はそれぞれの開始）宣言したもの | 2 番目のトラックの NWA に 1 ブロックを書き、SYNCHRONIZE CACHE の後に両方のトラックの READ TRACK INFORMATION を実行する | 2 番目のトラックだけ LRA が 63 で有効になり、1 番目は LRA_V が立たない |
| TU-09-90 | 同上 | 1 番目のトラックの NWA に 1 ブロックを書き、SYNCHRONIZE CACHE の後に両方のトラックの READ TRACK INFORMATION を実行する | 1 番目のトラックだけ LRA が 31 で有効になり、2 番目は LRA_V が立たない |
| TU-09-91 | TU-09-90 と同じ | 1 番目のトラックに 32 ブロックを書いた後、2 番目のトラックの NWA（32）に 1 ブロックの WRITE(12) を実行する | GOOD（埋まったトラックは NWA を持たない） |
| TU-09-92 | TU-09-90 と同じ | 1 番目のトラックに 1 ブロックを書いて SYNCHRONIZE CACHE の後、1 番目のトラックの READ TRACK INFORMATION を実行する | NWA_V が立たない（ゼロ埋めで NWA がトラックの終わりに達した） |
| TU-09-93 | トラックごとに未記録を判定する BD-R のイメージで、トラックを 2 つ（開始 0 と 32、大きさ 32、NWA はそれぞれの開始）宣言したもの | 2 番目のトラックの NWA に 1 ブロックを書いて SYNCHRONIZE CACHE の後、LBA 32 を READ(10) で読む | 書いた内容が返る |
| TU-09-94 | トラックごとに未記録を判定するイメージで、NWA が有効で 0、LRA が無効なトラック（開始 0、大きさ 32） | LBA 0 を READ(10) で読む | Blank Check（NWA から後ろは未記録） |
| TU-09-95 | 同じ判定で、NWA が有効で 4、LRA が無効なトラック（開始 0、大きさ 32） | LBA 3 を READ(10) で読む | GOOD（NWA より前は記録済み） |
| TU-09-96 | 同じ判定で、LRA が有効で 3 のトラック（開始 0、大きさ 32） | LBA 4 を READ(10) で読む | Blank Check（LRA の後ろは未記録） |
| TU-09-97 | TU-09-96 と同じ | LBA 3 を READ(10) で読む | GOOD |
| TU-09-98 | 同じ判定で、NWA も LRA も無効なトラック（開始 0、大きさ 32） | LBA 0 を READ(10) で読む | GOOD（トラック全域が記録済み） |
| TU-09-99 | 同じ判定で、64 ブロックのイメージにトラックを 1 つ（開始 0、大きさ 32、NWA が有効で 0）宣言したもの | LBA 40 を READ(10) で読む | GOOD（どのトラックにも入らない位置は記録済み） |
| TU-09-100 | 同じ判定で未記録をゼロとして読むイメージに、トラックを 2 つ（開始 0 で LRA が有効で 0、開始 32 で NWA も LRA も無効、大きさはどちらも 32）宣言したもの | LBA 31 から 2 ブロックを READ(10) で読む | LBA 31 はゼロ、LBA 32 はイメージの内容が返る（未記録の後ろの記録済みのブロックを返す） |
| TU-09-101 | `RecordSink` を付けた BD-R のイメージ | LBA 0 に 1 ブロックを書いて SYNCHRONIZE CACHE を実行する | `RecordSink` が開始 0・32 ブロック（ゼロで埋めた分を含む）の範囲と、LRA が 31 のトラックを持つ状態を受け取る |
| TU-09-102 | 失敗を返す `RecordSink` を付けた BD-R のイメージ | LBA 0 に 32 ブロックを WRITE(12) で書く | CHECK CONDITION、SK=3 / ASC=0Ch / ASCQ=00h（WRITE ERROR） |
| TU-09-103 | 失敗を返す `RecordSink` を付けた BD-R のイメージに 1 ブロックを書いたもの | SYNCHRONIZE CACHE を実行する | CHECK CONDITION、SK=3 / ASC=0Ch / ASCQ=00h |
| TU-09-104 | トラックごとに未記録を判定する 64 ブロックのイメージに、トラックを 1 つ（開始 32、大きさ 32、NWA が有効で 32）宣言したもの | LBA 0 を READ(10) で読む | GOOD（最初のトラックより前の位置は記録済み） |
| TU-09-105 | `RecordSink` を付けた 128 ブロックの BD-R のイメージで、トラックを 2 つ（開始 0 と 64、大きさ 64、NWA はそれぞれの開始）宣言したもの | LBA 0 から 40 ブロックを WRITE(12) で書く | `RecordSink` が受け取る状態の 1 番目のトラックの NWA が 32 で有効（内蔵バッファに残る範囲の開始位置）。2 番目のトラックは NWA が 64 のまま |
| TU-09-106 | TU-09-105 と同じ | 同じ手順の後、1 番目のトラックの READ TRACK INFORMATION を実行する | NWA が 40（メモリの中の NWA は受け付けた分まで進む） |
| TU-09-107 | TU-09-105 と同じ | LBA 0 に 10 ブロックを書いた後、LBA 64 に 40 ブロックを WRITE(12) で書く（2 つの範囲を続けて記録する） | 1 つ目の記録で `RecordSink` が受け取る状態の 2 番目のトラックの NWA が 64 で有効（同じコマンドでまだ記録していない範囲の開始位置） |
| TU-09-108 | `RecordSink` を付けた 64 ブロックの BD-RE のイメージで、トラックを 1 つ（開始 0、大きさ 64、NWA が無効で 0、LRA が有効で 63）宣言したもの | LBA 0 から 40 ブロックを WRITE(12) で書く | `RecordSink` が受け取る状態のトラックの NWA_V が立たず、NWA が 0（BD-RE の書き込みはトラックの状態を変えない） |
| TU-09-109 | 物理フォーマットしていない BD-RE のイメージ | READ FORMAT CAPACITIES を実行する | Descriptor Type 01b、Number of Blocks がイメージの大きさ |
| TU-09-110 | 既定のイメージ | 同上 | Descriptor Type 10b |
| TU-09-111 | 物理フォーマットしていない BD-RE のイメージ | FORMAT UNIT（Immed 1）の後に TEST UNIT READY を実行する | FORMAT UNIT は GOOD、TEST UNIT READY は 2/04/04 |
| TU-09-112 | `format_polls` 2 で TU-09-111 と同じ | FORMAT UNIT の後に REQUEST SENSE を 2 回実行する | どちらも 2/04/04 で SKSV が 1、進捗が 0 と 8000h |
| TU-09-113 | TU-09-111 と同じ | FORMAT UNIT の後に GET CONFIGURATION を実行する | GOOD |
| TU-09-114 | `format_polls` 2 で TU-09-111 と同じ | FORMAT UNIT の後に REQUEST SENSE を 3 回実行し、READ FORMAT CAPACITIES を実行する | 3 回目は 0/00/00 で SKSV が 0、READ FORMAT CAPACITIES は Descriptor Type 10b |
| TU-09-115 | 物理フォーマットしていない BD-R のイメージ（トラックを宣言しない） | フォーマットを終えた後、READ DISC INFORMATION と READ TRACK INFORMATION（トラック 1）を実行する | Disc Status が 01b、トラック 1 が開始 0・大きさがイメージ全体・NWA 0 で有効 |
| TU-09-116 | `format_failure` に 3/31/01 を与えた TU-09-111 と同じイメージ | フォーマットの残りを REQUEST SENSE で消化する | 最後の REQUEST SENSE が 3/31/01 を返し、READ FORMAT CAPACITIES は Descriptor Type 01b のまま |
| TU-09-117 | 既定のイメージ | REQUEST SENSE を実行する | 0/00/00、SKSV が 0 |
| TU-09-118 | 物理フォーマットしていない BD-RE のイメージ | 5 バイトの CDB で FORMAT UNIT を実行する | 5/24/00 |
| TU-09-119 | 同上 | byte 1 が 01h（FmtData 0）の CDB で FORMAT UNIT を実行する | 5/24/00 |
| TU-09-120 | 同上 | 11 バイトのパラメータリストで FORMAT UNIT を実行する | 5/24/00 |
| TU-09-121 | 同上 | Immed 0 のパラメータリストで FORMAT UNIT を実行する | 5/26/00 |
| TU-09-122 | 同上 | Format Descriptor Length 4 のパラメータリストで FORMAT UNIT を実行する | 5/26/00 |
| TU-09-123 | 同上 | Format Type 01h のパラメータリストで FORMAT UNIT を実行する | 5/26/00 |
| TU-09-124 | BD-ROM のイメージ | FORMAT UNIT を実行する | 5/30/05 |
| TU-09-125 | 物理フォーマット済みの BD-R のイメージ | FORMAT UNIT を実行する | 5/30/06 |
| TU-09-126 | 物理フォーマットしていない BD-RE のイメージ | READ(10) を実行する | 5/30/10 |
| TU-09-127 | 同上 | WRITE(12) を実行する | 5/30/10 |
| TU-09-128 | `RecordSink` を付けた物理フォーマットしていない BD-RE のイメージ | フォーマットを終える | `RecordSink` が空の範囲と、Disc Status が Finalized の状態を受け取る |
| TU-09-129 | 失敗を返す `RecordSink` を付けた TU-09-128 と同じイメージ | フォーマットを終える | 最後の REQUEST SENSE が 3/0C/00 |
| TU-09-130 | 既定のイメージ | 5 バイトの CDB で REQUEST SENSE を実行する | 5/24/00 |
| TU-09-131 | 同上 | 転送先が 17 バイトで Allocation Length 18 の REQUEST SENSE を実行する | 5/24/00 |
| TU-09-132 | 同上 | Allocation Length に足りない転送先で READ FORMAT CAPACITIES を実行する | 5/24/00 |
| TU-09-133 | 物理フォーマットしていない BD-R で Disc Status が Empty、トラックを 1 つ（開始 0、大きさ 32、NWA 0 で有効）宣言したもの | フォーマットを終えた後、READ TRACK INFORMATION（トラック 1）を実行する | トラック 1 の大きさがイメージ全体（64） |
| TU-09-134 | BD-R で、Disc Status が Incomplete のもの | FORMAT UNIT を実行する | 5/30/06 |
| TU-09-135 | `pow_feature`を持たない BD-R で、Disc Status が Incomplete、State of Last Session が 01b、トラックが session 1 の 1 本のもの | READ FORMAT CAPACITIES を実行する | Descriptor Type 11b |
| TU-09-136 | 同上で、Disc Status が Finalized、State of Last Session が 11b のもの | 同上 | Descriptor Type 10b（最後のセッションがクローズドセッション） |
| TU-09-137 | 同上で、Disc Status が Incomplete、State of Last Session が 01b、トラックが session 1 と session 2 の 2 本のもの | 同上 | Descriptor Type 10b（最後でないセッションはクローズドセッション） |
| TU-09-138 | 物理フォーマットしていない BD-R で、Disc Status が Empty のもの | 同上 | Descriptor Type 01b |
| TU-09-139 | `pow_feature`が偽の BD-R で、Disc Status が Incomplete、State of Last Session が 01b、トラックが session 1 の 1 本のもの | READ FORMAT CAPACITIES を実行する | Descriptor Type 11b |
| TU-09-140 | 同上で`pow_feature`が真のもの | 同上 | Descriptor Type 10b（SRM+POW） |
| TU-09-141 | 物理フォーマットしていない BD-R で、Disc Status が Empty のもの | フォーマットを終えた後、GET CONFIGURATION（RT = 10b、POW 機能）を実行する | POW 機能の Feature Descriptor が Current 1 |
| TU-09-142 | 物理フォーマットしていない BD-RE で、State of Last Session が 00b のもの | フォーマットを終えた後、READ DISC INFORMATION を実行する | Disc Status が Finalized、State of Last Session が Complete |
| TU-09-143 | 128 ブロックの 1 トラックの BD-R | LBA 64 で RESERVE TRACK | 2 トラックになり、後ろのトラックの NWA が 64。状態が `RecordSink` に渡る |
| TU-09-144 | 32 ブロック記録した 128 ブロックのトラック | LBA 64 で RESERVE TRACK | Free Blocks が前 32、後ろ 64 |
| TU-09-145 | 128 ブロックの BD-R | LBA 128 で RESERVE TRACK | ILLEGAL REQUEST / LOGICAL BLOCK ADDRESS OUT OF RANGE |
| TU-09-146 | 128 ブロックの BD-R | LBA 33 で RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-147 | 閉じたトラック | LBA 64 で RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-148 | NWA が 96 のトラック | LBA 64 で RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-149 | LBA 64 から始まるトラックを持つ BD-R | LBA 64 で RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-150 | 100 ブロックのトラック | LBA 96 で RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB（32 ブロック未満のトラックを作らない） |
| TU-09-151 | BD-RE | RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-152 | ARSV が 0 の CDB | RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-153 | 失敗する `RecordSink` | RESERVE TRACK | 書き込みエラー |
| TU-09-154 | RESERVE TRACK で作ったトラック | その NWA へ WRITE(12) | 成功する |
| TU-09-155 | 短い CDB | RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-156 | トラックを持たない BD-R | RESERVE TRACK | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-157 | BD-R のイメージ（トラック 1 つ、開始 0、大きさ 64） | NWA に 1 ブロックを書き、SYNCHRONIZE CACHE の後に READ TRACK INFORMATION を実行する | Free Blocks が 32（トラックの終わり 64 − NWA 32） |
| TU-09-158 | 同上 | 64 ブロックを書いた後に READ TRACK INFORMATION を実行する | Free Blocks が 0 |
| TU-09-159 | `bd_write_feature` を宣言しない、Disc Status が Finalized の BD-RE | GET CONFIGURATION（RT = 10b・0041h） | Feature Code 0041h・Current 1 の Feature Descriptor が返る |
| TU-09-160 | `bd_write_feature` が偽の BD-RE | 同上 | Current 0 の Feature Descriptor が返る |
| TU-09-161 | `bd_write_feature` を宣言しない、Disc Status が Empty の BD-RE | 同上 | Current 0 |
| TU-09-162 | `bd_write_feature` を宣言しない、Disc Status が Incomplete の BD-R SRM | 同上 | Current 0 |
| TU-09-163 | `real_time_streaming` の Current と SW がどちらも真 | GET CONFIGURATION（RT = 10b・0107h） | Feature Code 0107h・Current 1 で、4 バイト目の bit 0 が 1 |
| TU-09-164 | `real_time_streaming` を宣言しない | 同上 | Feature Header だけが返る |
| TU-09-165 | `real_time_streaming` の Current と SW がどちらも真の BD-RE | Streaming を 1 にした WRITE(12) を LBA 32 に実行する | GOOD。`streamed_writes()` が 32 だけを持つ |
| TU-09-166 | `real_time_streaming` を宣言しない BD-RE | 同上 | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-167 | `real_time_streaming` の Current が偽の BD-RE | 同上 | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-168 | `real_time_streaming` の SW が偽の BD-RE | 同上 | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-169 | `real_time_streaming` の Current と SW がどちらも真の BD-RE | Streaming と FUA を 1 にした WRITE(12) を実行する | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-170 | 同上 | Streaming を 0 にした WRITE(12) を実行する | GOOD。`streamed_writes()` が空 |
| TU-09-171 | `real_time_streaming` の Current が真で SW が偽 | GET CONFIGURATION（RT = 10b・0107h） | Feature Code 0107h・Current 1 で、4 バイト目の bit 0 が 0 |
| TU-09-172 | 大きさだけを渡して作った 64 ブロックの `ImageOpticalDevice` | READ CAPACITY と、LBA 0 の READ(10) を実行する | 最終 LBA が 63 で、読んだ内容がすべてゼロ |
| TU-09-174 | `write_delay` 20 ms の、物理フォーマットした BD-RE の `ImageOpticalDevice` | `WRITE(12)` を実行する | 20 ms 以上かかって GOOD |
| TU-09-175 | 同上 | `SYNCHRONIZE CACHE` を実行する | 20 ms 以上かかって GOOD |
| TU-09-176 | BD-R（POW）のイメージ | LBA 0 の 1 ブロックを上書きし、SYNCHRONIZE CACHE の後に LBA 0〜31 を READ(10) で読む | LBA 0 が上書きした内容、LBA 1〜31 が前の内容のまま |
| TU-09-177 | 同上 | 上書きの後に READ TRACK INFORMATION を実行する | NWA が 64、LRA が 63、Free Blocks が 64（上書きの前は NWA 32・Free Blocks 96） |
| TU-09-178 | 同上 | 上書きの後、上書きの前の NWA（LBA 32）へ 1 ブロックを WRITE(12) で書き、READ TRACK INFORMATION を実行する | GOOD。NWA が 96（記録済みの位置への上書きとして受け付けた） |
| TU-09-179 | 同上 | LBA 0 の 1 ブロックを上書きし、LBA 32〜63 を READ(10) で読む | LBA 32 が上書きした内容、LBA 33〜63 が前の内容（上書きしたクラスタのコピー） |
| TU-09-180 | BD-R（POW）のイメージで、続けて LBA 32 に 1 ブロックを追記して SYNCHRONIZE CACHE をしていないもの | LBA 0 の 1 ブロックを上書きし、SYNCHRONIZE CACHE の後に READ TRACK INFORMATION を実行し、LBA 32〜95 を READ(10) で読む | NWA が 96。LBA 32 が追記した内容、LBA 33〜63 がゼロ、LBA 64 が上書きした内容、LBA 65〜95 が前の内容 |
| TU-09-181 | BD-R（POW）のイメージ | LBA 31〜32（記録済みと未記録にまたがる）に WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h |
| TU-09-182 | BD-R のイメージで、POW 機能が current でなく、LBA 0〜31 を記録済みにしたもの | LBA 0 に WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h |
| TU-09-183 | BD-R（POW）のイメージで、トラックが LBA 0〜31 だけで、LBA 0〜127 が記録済みのもの | LBA 64 に WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h（範囲の先頭を含むトラックが無い） |
| TU-09-184 | BD-R（POW）のイメージで、トラックの NWA_V を立てず、LBA 0〜31 を記録済みにしたもの | LBA 0 に WRITE(12) を実行する | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h（コピーを置ける開いたトラックが無い） |
| TU-09-185 | BD-R（POW）のイメージで、トラックの大きさが 64、LBA 0〜63 が記録済み、NWA が 32 のもの | LBA 0〜63 の 64 ブロックを WRITE(12) で上書きする | CHECK CONDITION、SK=5 / ASC=21h / ASCQ=02h（開いたトラックの空きがコピーの数に足りない） |
| TU-09-186 | 同 TU-09-176 のイメージに `RecordSink` を付けたもの | LBA 0 の 1 ブロックを上書きする | `RecordSink` が最後に受け取った範囲が LBA 32 からの 32 ブロック（コピー）で、そのときの状態の NWA が 64 |
| TU-09-187 | 同 TU-09-176 のイメージに、記録を失敗させる `RecordSink` を付けたもの | 上書きの範囲・コピー・溜まった追記の端数のそれぞれの記録で `RecordSink` がそれぞれ 1 回だけ失敗するようにして、LBA 0 の 1 ブロックを上書きする（3 つの手順で確かめる。端数の手順では、`RecordSink` を付ける前に LBA 32 へ 1 ブロック追記しておく） | CHECK CONDITION、SK=3 / ASC=0Ch |
| TU-09-188 | 同 TU-09-176 のイメージに `RecordSink` を付けたもの | LBA 0 の 1 ブロックを上書きする | `RecordSink` が最初に受け取った範囲が LBA 0 からの 1 ブロック（上書きした範囲） |
| TU-09-189 | `bd_write_feature` と `bd_write_svnr` がどちらも真の BD-R | GET CONFIGURATION（RT = 10b・0041h） | Feature Code 0041h・Current 1 で、4 バイト目の bit 0 が 1 |
| TU-09-190 | `bd_write_feature` が真で `bd_write_svnr` が偽の BD-R | 同上 | 4 バイト目の bit 0 が 0 |
| TU-09-191 | `bd_write_feature` と `bd_write_svnr` がどちらも真の BD-R | VNR (Verify Not Required) を 1 にした WRITE(12) を LBA 0 に実行する | GOOD。`vnr_writes()` が 0 だけを持ち、`streamed_writes()` が空 |
| TU-09-192 | `bd_write_svnr` が偽の BD-R | 同上 | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-193 | `bd_write_svnr` が真で `bd_write_feature` が偽の BD-R | 同上 | ILLEGAL REQUEST / INVALID FIELD IN CDB |
| TU-09-194 | `bd_write_feature` と `bd_write_svnr` がどちらも真の BD-R | VNR を 0 にした WRITE(12) を LBA 0 に実行する | GOOD。`vnr_writes()` が空 |
| TU-09-195 | `bd_write_feature` を宣言しない、Disc Status が Incomplete で、POW でフォーマットした BD-R（POW 機能が current） | GET CONFIGURATION（RT = 10b・0041h） | Feature Code 0041h・Current 1 の Feature Descriptor が返る |
| TU-09-196 | `bd_write_feature` を宣言せず POW 機能を current にした、Disc Status が Incomplete でランダム記録の BD-R（プロファイル 0042h） | GET CONFIGURATION（RT = 10b・0041h） | Current 0 の Feature Descriptor が返る |
| TU-09-197 | BD-R（POW）のイメージで、トラックが LBA 0〜95 と 96〜159 の 2 本、LBA 0〜63 が記録済み（1 本目の NWA 64） | LBA 0〜63 の 64 ブロックを上書きし、READ TRACK INFORMATION を実行する | 1 本目の NWA_V が 0、2 本目の NWA が 128（1 つ目のコピーで 1 本目が埋まり、2 つ目のコピーは次の開いたトラックへ記録した） |
| TU-09-198 | BD-R（POW）のイメージで、トラックが LBA 0〜63・64〜95・96〜159 の 3 本、LBA 0〜31 と 64〜95 が記録済み（2 本目は埋まって閉じている） | LBA 64 の 1 ブロックを上書きし、READ TRACK INFORMATION を実行する | 3 本目の NWA が 128、1 本目の NWA が 32 のまま（閉じたトラックのコピーは後ろの最初の開いたトラックへ記録する） |
| TU-09-199 | BD-R（POW）のイメージで、トラックが LBA 0〜95 と 96〜127 の 2 本、LBA 0〜31 と 96〜127 が記録済み（2 本目は埋まって閉じている） | LBA 96 の 1 ブロックを上書きし、READ TRACK INFORMATION を実行する | 1 本目の NWA が 64 で NWA_V が 1（後ろに開いたトラックが無いので先頭の開いたトラックへ記録する） |
| TU-09-200 | 32 ブロック記録した 128 ブロックのトラック | LBA 32（NWA）で RESERVE TRACK | 前のトラックの NWA_V が 0（記録済みの部分だけのトラックは閉じる） |
| TU-09-201 | 同上 | LBA 32 で RESERVE TRACK し、LBA 32 へ WRITE(12) を実行する | GOOD（後ろのトラックへの追記として受け付ける） |

止める回数（`kill_after_writes`）の観点（TU-09-202〜205）。`raise_signal` は、渡されたシグナルを覚えて戻る関数に差し替える。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-09-202 | BD-RE のイメージ、止める回数 2 | 1 ブロックの WRITE(12) を 2 回実行する | `raise_signal` に `SIGKILL` が 1 回渡る |
| TU-09-203 | 同上 | 1 ブロックの WRITE(12) を 1 回実行する | `raise_signal` が呼ばれない |
| TU-09-204 | `RecordSink` を付けた BD-RE のイメージ、止める回数 1 | LBA 0 に 1 ブロックを WRITE(12) で書く（ドライブのバッファに残る） | `RecordSink` が開始 0・1 ブロックの範囲を受け取った後に、`raise_signal` が呼ばれる |
| TU-09-205 | 同上 | LBA 0 に 32 ブロックを WRITE(12) で書く（ドライブのバッファに残らない） | `RecordSink` が範囲を 1 回だけ受け取った後に、`raise_signal` が呼ばれる |

書き込みを失わせる注入（`InjectionRule::loses_write`）の観点（TU-09-206〜210）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-09-206 | BD-RE のイメージ、`WRITE(12)` を 1 回失わせる規則 | LBA 0 に 1 ブロックを書き、SYNCHRONIZE CACHE の後に読む | WRITE(12) は GOOD で、読んだ内容は書く前のまま |
| TU-09-207 | 同上。`sense` は Deferred Error の 3/0C/00 | WRITE(12) の次に TEST UNIT READY を実行する | CHECK CONDITION で、`sense` が返る |
| TU-09-208 | 同上。`reported_by` は SYNCHRONIZE CACHE | WRITE(12) の次に TEST UNIT READY を実行する | GOOD |
| TU-09-209 | TU-09-207 と同じ | WRITE(12) の次に TEST UNIT READY を 2 回実行する | 2 回目が GOOD |
| TU-09-210 | BD-R のイメージ、`WRITE(12)` を 1 回失わせる規則 | NWA に 32 ブロックを書き、続けて READ TRACK INFORMATION を 2 回実行する | 2 回目の NWA が書く前のまま |
| TU-09-211 | BD-RE のイメージ。`kill_after_writes` 3、失う ECC ブロックの番号が奇数の指定。ECC ブロック 1 に書いて SYNCHRONIZE CACHE した | ECC ブロック 2〜3 を 1 回の`WRITE(12)`で書き、続けて ECC ブロック 5 に書く | 止まるときに、ECC ブロック 3 と 5 が書く前の中身に戻り、1 と 2 は書いた中身のまま |

Finalize した BD-R の BD Write Feature の観点（TU-09-212〜213）。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-09-212 | TU-09-195 の BD-R で、Disc Status が Finalized | GET CONFIGURATION（RT = 10b・0041h） | Current 0 の Feature Descriptor が返る |
| TU-09-213 | TU-09-212 の BD-R で、`bd_write_feature` が真 | 同上 | Current 1 の Feature Descriptor が返る（宣言した値のまま） |

> **番号 TU-09-38〜47 は欠番とし、再利用しない。**層数の取得と READ DISC STRUCTURE の発行を削除した（functional-design-device.md「MediaInfo / identify_media」）。

## ImageBuffer

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|---|---|---|
| TU-90-01 | 既定構築した `ImageBuffer` | `size()`・`bytes()` を呼ぶ | 0 と、空の `std::span` |
| TU-90-02 | 大きさ 0 で作った `ImageBuffer` | `size()` を呼ぶ | 0 |
| TU-90-03 | 8,192 バイトで作った `ImageBuffer` | 全バイトを読む | 大きさが 8,192 で、すべてゼロ |
| TU-90-04 | 同上 | 先頭と末尾のバイトに書いて読み直す | 書いた値が読める |
| TU-90-05 | メモリより大きい大きさ（2^60 バイト）で作った `ImageBuffer` | `size()` を呼ぶ | 0（確保できなければ空） |
| TU-90-06 | 先頭に書き込んだ 8,192 バイトの `ImageBuffer` | 別の `ImageBuffer` へムーブして作る | ムーブ先が同じ大きさと内容を持つ |

## DriveWriteBuffer

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-67-01 | 空のバッファ | LBA 0 から 31 ブロック分を `accept()` する | 範囲を返さない（ECC ブロック分が揃っていない） |
| TU-67-02 | LBA 0 から 31 ブロックを溜めたバッファ | LBA 31 に 2 ブロックを `accept()` する | 開始 0・32 ブロックの範囲を 1 つ返し、LBA 32 の 1 ブロックを残す |
| TU-67-03 | 空のバッファ | LBA 0 から 70 ブロックを `accept()` する | 開始 0・64 ブロックの範囲を 1 つ返す（揃った ECC ブロックをまとめて返す） |
| TU-67-04 | LBA 0 に 1 ブロックを溜めたバッファ | LBA 64 に 1 ブロックを `accept()` する | 開始 0・1 ブロックの範囲を返す（連続しない書き込みで追い出す） |
| TU-67-05 | LBA 0 に 1 ブロックを溜めたバッファ | LBA 64 に 32 ブロックを `accept()` する | 開始 0・1 ブロックと、開始 64・32 ブロックの 2 つの範囲をこの順に返す |
| TU-67-06 | 空のバッファ | LBA 20 から 12 ブロックを `accept()` する | 開始 20・12 ブロックの範囲を返す（ECC ブロックの途中から境界まで） |
| TU-67-07 | LBA 32 に 1 ブロックを溜めたバッファ | `drain()` を呼ぶ | 開始 32・1 ブロックの範囲を返す |
| TU-67-08 | 空のバッファ | `drain()` を呼ぶ | `std::nullopt` を返す |
| TU-67-09 | `drain()` した後のバッファ | LBA 100 に 1 ブロックを `accept()` し、`drain()` を呼ぶ | 範囲は開始 100・1 ブロック（前の開始位置を引き継がない） |
| TU-67-10 | LBA 32 に 1 ブロックを溜めたバッファ | `pending_start()` を呼ぶ | 32 |
| TU-67-11 | 空のバッファ | `pending_start()` を呼ぶ | `std::nullopt` |

## DriveFormatter

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-70-01 | 新しい `DriveFormatter` | `in_progress()`・`poll()` | `false`、`kIdle` |
| TU-70-02 | `start(2, nullopt)` の後 | `in_progress()` | `true` |
| TU-70-03 | 同上 | `poll()` を 3 回呼ぶ | `kInProgress`（進捗 0）、`kInProgress`（進捗 8000h）、`kCompleted`。その後 `in_progress()` は `false` |
| TU-70-04 | `start(1, 3/31/01)` の後 | `poll()` を 2 回呼ぶ | `kInProgress`、`kFailed`（`failure` が 3/31/01） |
| TU-70-05 | `start(0, nullopt)` の後 | `poll()` | `kCompleted` |

## 状態のファイル（media_state_file）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-68-01 | すべての欄に既定でない値を入れ、値の無い欄も値を持たせ、トラックを 2 つ持つ状態 | `format_media_state()` の結果を `parse_media_state()` で読む | 元の状態と同じになる |
| TU-68-02 | 値の無い欄がすべて `std::nullopt` で、トラックを持たない状態 | 同上 | 元の状態と同じになる |
| TU-68-03 | `format_media_state()` の結果の行の間に空行と `#` で始まる行を挟んだもの | `parse_media_state()` を呼ぶ | 挟む前と同じ状態になる |
| TU-68-04 | 1 行目の版が 2 のもの | `parse_media_state()` を呼ぶ | `kDeviceIo` |
| TU-68-05 | 2 つのキーの順を入れ替えたもの | 同上 | `kDeviceIo` |
| TU-68-06 | 途中で終わるもの（`last_session_state` の行まで） | 同上 | `kDeviceIo` |
| TU-68-07 | 数値の欄が数でないもの | 同上 | `kDeviceIo` |
| TU-68-08 | `current_profile` が 65536（欄の型に入らない） | 同上 | `kDeviceIo` |
| TU-68-09 | 真偽値の欄が 2 | 同上 | `kDeviceIo` |
| TU-68-10 | `unrecorded_read` が知らない語 | 同上 | `kDeviceIo` |
| TU-68-11 | `track` 行の値が 7 個 | 同上 | `kDeviceIo` |
| TU-68-12 | `track` 行の値に数でないものがある | 同上 | `kDeviceIo` |
| TU-68-13 | `track` 行の後に知らないキーの行があるもの | 同上 | `kDeviceIo` |
| TU-68-14 | イメージのパス `a/disc.img` | `media_state_path()` を呼ぶ | `a/disc.img.media` |
| TU-68-15 | `track` 行の session が 65536（欄の型に入らない） | `parse_media_state()` を呼ぶ | `kDeviceIo` |
| TU-68-16 | `track` 行の NWA_V が 2 | 同上 | `kDeviceIo` |
| TU-68-17 | `track` 行の LRA_V が 2 | 同上 | `kDeviceIo` |
| TU-68-18 | 空の文字列 | 同上 | `kDeviceIo` |
| TU-68-19 | 値の無いことのある数値の欄（`capacity_blocks`）が数でも `-` でもない | 同上 | `kDeviceIo` |
| TU-68-20 | 値の無いことのある真偽値の欄（`pow_feature`）が 2 | 同上 | `kDeviceIo` |
| TU-68-21 | 数の後ろに余分な文字が続く値（8 ビットの`disc_status`の`1x`、16 ビットの`current_profile`の`65x`、64 ビットの`track_start`の`0x`） | 同上 | どれも`kDeviceIo`（欄の型ごとに数の読み取りが別にあるため、型ごとに確かめる） |

## load_image_file / open_image_device / ImageFileWriter

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-09-21 | 実在するイメージファイル | `load_image_file()` を呼ぶ | ファイル全体がバイト列として読める |
| TU-09-22 | 存在しないパス | `load_image_file()` を呼ぶ | `kDeviceNotFound` を返す |
| TU-09-23 | ディレクトリのパス | `load_image_file()` を呼ぶ | `kDeviceIo` を返す |
| TU-09-24 | 読み取り権限のない通常ファイル | `load_image_file()` を呼ぶ | `kDeviceIo` を返す（root で実行した場合はスキップする） |
| TU-09-173 | 大きさがメモリより大きい疎なイメージファイル（2^43 バイト） | `load_image_file()` を呼ぶ | `kDeviceIo` を返す（イメージの入れ物を確保できない。`vm.overcommit_memory` が 1 の環境では確保できてしまうのでスキップする） |
| TU-69-01 | 状態のファイルの無いイメージファイル | 読み取り専用で `open_image_device()` を呼び、READ DISC INFORMATION を実行する | 既定の状態（Disc Status が 2）が返る |
| TU-69-02 | Disc Status を 1 とした状態のファイルを持つイメージファイル | 同上 | Disc Status が 1 |
| TU-69-03 | 存在しないイメージファイル | `open_image_device()` を呼ぶ | `kDeviceNotFound` |
| TU-69-04 | 書式の誤った状態のファイルを持つイメージファイル | 同上 | `kDeviceIo` |
| TU-69-05 | 状態のファイルの位置にディレクトリがあるイメージファイル | 同上 | `kDeviceIo` |
| TU-69-06 | トラックごとに未記録を判定する BD-R（トラック 1 つ、開始 0、大きさ 64、NWA が有効で 0）の状態のファイルを持つ 64 ブロックのイメージファイル | 書き込みで開いて LBA 0 に 1 ブロックを書き、SYNCHRONIZE CACHE の後に読み取り専用で開き直して LBA 0 を READ(10) で読む | 書いた内容が返る |
| TU-69-07 | TU-69-06 と同じ | 同じ手順の後、開き直した仮想ディスクで READ TRACK INFORMATION を実行する | LRA が 31 で有効、NWA が 32 で有効（記録した ECC ブロックの後ろ） |
| TU-69-08 | TU-69-06 と同じ | 同じ手順の後、開き直した仮想ディスクで LBA 32 を READ(10) で読む | Blank Check（記録していない位置は未記録のまま） |
| TU-69-09 | TU-69-06 と同じ | 読み取り専用で開いて LBA 0 に 1 ブロックを書き、SYNCHRONIZE CACHE を実行する | イメージファイルと状態のファイルの内容が変わらない |
| TU-69-10 | 状態のファイルの無い BD-RE のイメージファイル（BD-RE が既定のプロファイル） | 書き込みで開いて LBA 0 に 1 ブロックを書き、SYNCHRONIZE CACHE を実行する | 状態のファイルができる |
| TU-69-11 | 存在しないイメージのパスを渡した `ImageFileWriter` | `recorded()` を呼ぶ | `kDeviceIo` |
| TU-69-12 | 状態のファイルの位置にディレクトリがある `ImageFileWriter` | `recorded()` を呼ぶ | `kDeviceIo` |
| TU-69-13 | 一時ファイルの位置にディレクトリがある `ImageFileWriter` | `recorded()` を呼ぶ | `kDeviceIo` |
| TU-69-14 | TU-69-06 と同じ | 書き込みで開いて LBA 0 に 40 ブロックを WRITE(12) で書き、SYNCHRONIZE CACHE をせずに閉じてから開き直し、READ TRACK INFORMATION を実行する | NWA が 32 で有効、LRA が 31 で有効 |

## ImageDeviceOpener / make_device_opener（テスト用の定義）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-79-01 | 状態のファイルの無い BD-RE のイメージファイル | `ImageDeviceOpener::open()` を呼び、READ CAPACITY を実行する | 開けて、最終 LBA がイメージの大きさから 1 を引いた値になる |
| TU-79-02 | 存在しないイメージファイル | `ImageDeviceOpener::open()` を呼ぶ | `kDeviceNotFound` を返す |
| TU-79-03 | 状態のファイルの無い BD-RE のイメージファイル | `ImageDeviceOpener::open()` で開いたデバイスで LBA 0 に 1 ブロックを WRITE(12) で書き、SYNCHRONIZE CACHE を実行する | 書いた内容がイメージファイルへ書き戻される（書き込みで開く） |
| TU-79-04 | 状態のファイルの無い BD-RE のイメージファイル | `make_device_opener()` が返した開き方で `open()` を呼ぶ | 開ける（テスト用の定義は仮想ディスクを開く） |
| TU-79-05 | `ImageDeviceOpener` を記録の待ち時間 20 ms で作った。状態のファイルの無い BD-RE のイメージファイル | `open()` で開いたデバイスで `WRITE(12)` を実行する | 20 ms 以上かかって GOOD |
| TU-79-06 | 環境変数 `RURIFS_TEST_WRITE_DELAY_MS` が `20`。状態のファイルの無い BD-RE のイメージファイル | `make_device_opener()` が返した開き方で開いたデバイスで `WRITE(12)` を実行する | 20 ms 以上かかって GOOD |
| TU-79-07 | 環境変数 `RURIFS_TEST_WRITE_DELAY_MS` が数で始まらない（`abc`）。状態のファイルの無い BD-RE のイメージファイル | `make_device_opener()` が返した開き方で開いたデバイスで `WRITE(12)` を実行する | 開け、`WRITE(12)` が GOOD（待ち時間 0 として扱う） |
| TU-79-08 | 環境変数 `RURIFS_TEST_WRITE_DELAY_MS` が数の後ろに文字を持つ（`1000x`）。同上 | 同上 | 開け、`WRITE(12)` が 1,000 ms より短く GOOD（待ち時間 0 として扱う） |
| TU-79-09 | BD-RE のイメージファイル。止めるまでの `WRITE(12)` の回数 1 | 開いたデバイスで LBA 0 に `WRITE(12)` を実行する | プロセスが SIGKILL で止まり、書いた内容がイメージファイルに残る |
| TU-79-10 | 同上で回数 2 | `WRITE(12)` を 1 回実行する | GOOD で、止まらない |
| TU-79-11 | 同上で、失敗させる `WRITE(12)` の開始 LBA 0 | LBA 0 に `WRITE(12)` を 2 回実行する | どちらも CHECK CONDITION |
| TU-79-12 | 環境変数 `RURIFS_TEST_KILL_AFTER_WRITES` が `1` | `make_device_opener()` が返した開き方で開いたデバイスで `WRITE(12)` を実行する | プロセスが SIGKILL で止まる |
| TU-79-13 | 環境変数 `RURIFS_TEST_FAIL_WRITE_LBA` が `0` | 同上 | CHECK CONDITION |
| TU-79-14 | 環境変数 `RURIFS_TEST_FAIL_WRITE_LBA` が `0`、`RURIFS_TEST_FAIL_WRITE_COUNT` が `1` | 同上で `WRITE(12)` を 2 回実行する | 1 回目は CHECK CONDITION、2 回目は GOOD |
| TU-79-15 | 環境変数 `RURIFS_TEST_FAIL_WRITE_LBA` が `0`、`RURIFS_TEST_FAIL_WRITE_COUNT` が 32 ビットを超える（`4294967296`） | 同上で `WRITE(12)` を 2 回実行する | どちらも CHECK CONDITION（回数を指定しないものとして扱う） |
| TU-79-16 | 環境変数 `RURIFS_TEST_LOSE_UNSYNCED` が `odd`・`even`・それ以外 | `make_device_opener()` が返した開き方で開き、同期していない `WRITE(12)` の後に止める | `odd` は奇数、`even` は偶数の番号の ECC ブロックが書く前の中身に戻り、それ以外は戻らない |
| TU-79-17 | 環境変数 `RURIFS_TEST_LOSE_UNSYNCED` が `odd`・`even`・ほかの文字列。止める指定は無い | 同上で `WRITE(12)` を実行する | GOOD |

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
| TU-10-56 | 抑止した後、READ(10) に 6/29/00 を毎回注入し、発行した CDB を記録するデバイス | `read10()` を呼ぶ | `kUnitAttentionExhausted` を返す。READ(10) を 9 回、PREVENT を 8 回出す（`DeviceIoLock::Config` の既定の上限 8） |
| TU-10-57 | 抑止したが監視していない、READ(10) に 6/28/00 を 1 回だけ注入したデバイス | `read10()` を呼ぶ | `kMediaChanged` を返し、READ(10) を出し直さない。`has_changed()` が `true` になる |
| TU-10-58 | 抑止した後、READ(10) と PREVENT ALLOW に 6/29/00 を 1 回ずつ注入し、発行した CDB を記録するデバイス | `read10()` を呼ぶ | 成功し、PREVENT を 2 回だけ出す（6/29/00 を受けた PREVENT の出し直しの前に送り直さない） |
| TU-10-59 | 発行した CDB を記録するバックエンド | `eject_medium()` を呼ぶ | 6 バイトの CDB でオペコード 1Bh、Immed（バイト 1 の bit 0）が 0、バイト 4 が 02h（Start=0、LoEj=1、Power Conditions=0） |
| TU-10-60 | 同上、`Config{timeout = 30 s, start_stop_unit_timeout = 120 s}` | `eject_medium()` を呼ぶ | 30 s をバックエンドへ渡す |
| TU-10-61 | 仮想ディスクを包み、発行した CDB を記録するデバイス | `eject_medium()` を呼ぶ | 成功し、仮想ディスクへ届いた CDB のバイト 4 が 02h |
| TU-10-62 | `START STOP UNIT` にエラーを注入したデバイス | `eject_medium()` を呼ぶ | `kDeviceIo` を返す |
| TU-10-63 | 発行した CDB を記録するバックエンド | `write12(10, 2 ブロックのデータ)` を呼ぶ | 12 バイトの CDB でオペコード AAh、バイト 2〜5 が 10、バイト 6〜9 が 2、バイト 10 が 0。転送方向がデバイスへ、渡したデータがそのまま届く |
| TU-10-64 | セッション | Logical Block Size の整数倍でない大きさのデータで `write12()` を呼ぶ | `kDeviceIo` を返し、`commands_issued` が増えない |
| TU-10-65 | `max_transfer_blocks = 1` のデバイス | 2 ブロックのデータで `write12()` を呼ぶ | `kDeviceIo` を返し、`commands_issued` が増えない |
| TU-10-66 | BD-RE のイメージ | `write12()` を呼ぶ | 成功し、`commands_issued` が 1 増える |
| TU-10-67 | WRITE(12) に MEDIUM ERROR を注入したデバイス | `write12()` を呼ぶ | `kDeviceIo` を返し、`sense` が `Error` に保持される |
| TU-10-68 | 発行した CDB を記録するバックエンド | `synchronize_cache()` を呼ぶ | 10 バイトの CDB でオペコード 35h、バイト 1（Immed）が 0、LBA と Number of Blocks が 0。転送が無い |
| TU-10-69 | SYNCHRONIZE CACHE にエラーを注入したデバイス | `synchronize_cache()` を呼ぶ | `kDeviceIo` を返す |
| TU-10-70 | BD-R のイメージ | NWA に `write12()` で 1 ブロックを書き、`synchronize_cache()` の後に `read_track_information(1)` を呼ぶ | LRA が 31 で有効になっている |
| TU-10-71 | 送ったパラメータを書き留める偽のデバイス | `format_unit()` を呼ぶ | CDB が `04 11 00 00 00 00`、パラメータリストが 12 バイトで Immed 1・Format Descriptor Length 8・Format Type 00h・Sub-type 00b |
| TU-10-72 | 2/04/04・SKSV 1・進捗 4000h のセンスを返す偽のデバイス | `request_sense()` を呼ぶ | CDB が `03 00 00 00 12 00`、`sense` が 2/04/04、`progress` が `0x4000` |
| TU-10-73 | 固定形式でない応答（Response Code 72h）を返す偽のデバイス | 同上 | `kDeviceIo` |
| TU-10-74 | Descriptor Type 01b の応答を返す偽のデバイス | `read_format_capacities()` を呼ぶ | `kUnformatted` |
| TU-10-75 | Descriptor Type 00b の応答を返す偽のデバイス | 同上 | `kDeviceIo` |
| TU-10-76 | FORMAT UNIT を失敗させる偽のデバイス | `format_unit()` を呼ぶ | その失敗を返す |
| TU-10-77 | REQUEST SENSE を失敗させる偽のデバイス | `request_sense()` を呼ぶ | その失敗を返す |
| TU-10-78 | READ FORMAT CAPACITIES を失敗させる偽のデバイス | `read_format_capacities()` を呼ぶ | その失敗を返す |
| TU-10-79 | 未フォーマットの仮想 BD-RE | `format_unit()` の後、`request_sense()` が `is_format_in_progress()` でなくなるまで呼び、`read_format_capacities()` を呼ぶ | 進捗が 1 回以上返り、最後に `kFormatted` |
| TU-10-80 | LBA 12345h | `reserve_track()` を呼ぶ | RESERVE TRACK の CDB（53h、ARSV 1、Reservation LBA 12345h）を発行する |
| TU-10-81 | RESERVE TRACK が失敗するデバイス | `reserve_track()` を呼ぶ | `kDeviceIo` |
| TU-10-82 | CDB を記録するデバイス | `read10_from_medium(0, 1, out)` を呼ぶ | READ(10) の CDB のバイト 1 が 08h（FUA） |
| TU-10-83 | CDB を記録するデバイス | `read10(0, 1, out)` を呼ぶ | READ(10) の CDB のバイト 1 が 00h |
| TU-10-84 | 発行した CDB を記録するバックエンド | `write12_streaming(10, 2 ブロックのデータ)` を呼ぶ | 12 バイトの CDB でオペコード AAh、バイト 1 が 0（FUA 0）、バイト 2〜5 が 10、バイト 6〜9 が 2、バイト 10 が 80h（Streaming）。渡したデータがそのまま届く |
| TU-10-85 | `real_time_streaming` の Current と SW がどちらも真のイメージ | `can_stream_write()` を呼ぶ | `true` を返す |
| TU-10-86 | GET CONFIGURATION に MEDIUM ERROR を注入したデバイス | `can_stream_write()` を呼ぶ | `kDeviceIo` を返す |
| TU-10-87 | 渡したタイムアウトを記録するバックエンド、既定の`Config` | `test_unit_ready()` を呼ぶ | 120 s をバックエンドへ渡す |
| TU-10-88 | 発行した CDB を記録するバックエンド | `write12_vnr(10, 2 ブロックのデータ)` を呼ぶ | 12 バイトの CDB でオペコード AAh、バイト 1 が 0（FUA 0）、バイト 2〜5 が 10、バイト 6〜9 が 2、バイト 10 が 40h（VNR） |
| TU-10-89 | `bd_write_feature` と `bd_write_svnr` がどちらも真の BD-R のイメージ | `can_vnr_write()` を呼ぶ | `true` を返す |
| TU-10-90 | GET CONFIGURATION に MEDIUM ERROR を注入したデバイス | `can_vnr_write()` を呼ぶ | `kDeviceIo` を返す |
| TU-10-91 | LBA 32 の ECC ブロックが復旧した中身の表にある | LBA 32 から 1 ブロックを `read10()` | 表の中身を返し、`READ(10)` を発行しない |
| TU-10-92 | 同上 | LBA 30 から 36 ブロックを `read10()` | 前の 2 ブロックと後の 2 ブロックはディスクの中身、間は表の中身。返すバイト数は 36 ブロック分 |
| TU-10-93 | 同上 | LBA 32 から 1 ブロックを `read10_from_medium()` | ディスクの中身を返す |
| TU-10-94 | LBA 32 の ECC ブロックが表にあり、LBA 64 を読めない | LBA 32 から 33 ブロックを `read10()` | `Error` |
| TU-10-95 | 復旧した中身の表が空 | 出力の領域が足りない `read10_from_medium()` | `Error` |
| TU-10-96 | 書いた後の READ(10) が Deferred Error を 1 回返す | `read10()` を呼ぶ | 成功 |
| TU-10-97 | TU-10-96 の後 | `synchronize_cache()` を呼ぶ | `kDeviceIo` |
| TU-10-98 | TU-10-97 の後 | `synchronize_cache()` をもう一度呼ぶ | 成功 |
| TU-10-99 | 書いた後の SYNCHRONIZE CACHE が Deferred Error を 1 回返す | `synchronize_cache()` を呼ぶ | `kDeviceIo` |
| TU-10-100 | 何も書かず、READ(10) が Deferred Error を 1 回返す | `read10()` を呼ぶ | `Error` |
| TU-10-101 | 書いた後の READ(10) が Deferred Error を返し続ける | `read10()` を呼ぶ | READ(10) を 5 回出し、`Error` |
| TU-10-102 | 書いた後の READ(10) が 6/29/00 を 1 回返す | `read10()` の後に `synchronize_cache()` を呼ぶ | `synchronize_cache()` が `kDeviceIo` |
| TU-10-103 | 書いた後の SYNCHRONIZE CACHE が、応答コード 70h のエラーを 1 回返す | `synchronize_cache()` を 2 回呼ぶ | 2 回目が成功 |
| TU-10-104 | 書いた後の READ(10) が、応答コード 70h・Sense Key 1h を返す | `read10()` を呼ぶ | `Error` |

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
| TU-12-21 | `DataBuffer::Direction::kToDevice` | `execute()` を呼ぶ | `SG_DXFER_TO_DEV` になる（組み立てのみ検証） |
| TU-12-22 | 17 バイトの CDB | `execute()` を呼ぶ | `kDeviceIo` を返す（`SG_IO` が受け付ける CDB は 16 バイトまで） |
| TU-12-23 | `BLKSECTGET` が失敗したデバイス | `open()` を呼ぶ | 失敗し、`close_device()` が呼ばれて fd が残らない |
| TU-12-24 | 範囲外の値を `DataBuffer::Direction` へキャスト | `execute()` を呼ぶ | `SG_DXFER_NONE` として扱う（転送しない） |
| TU-12-25 | `open` が `-1` / `errno=ENOMEDIUM` | `open()` を呼ぶ | `kNoMedium` を返す |
| TU-12-26 | `stat_mode` が文字デバイスのモードを書く | `open()` を呼ぶ | `kNotBlockDevice` を返し、`open_device()` を呼ばない |
| TU-12-27 | `stat_mode` が `-1` / `errno=ENOENT` | `open()` を呼ぶ | `kDeviceNotFound` を返し、`open_device()` を呼ばない |
| TU-12-28 | 既定の `FakeSystemCalls` | `open()` を呼ぶ | `open_device()` に渡すフラグに `O_RDWR` と `O_NONBLOCK` が入る |

## ScsiDeviceOpener

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-78-01 | ブロックデバイスノードを開ける `FakeSystemCalls` | `exclusive` を真で `open()` を呼ぶ | `OpticalDevice` を返し、`open(2)` のフラグに `O_EXCL` が付く |
| TU-78-02 | 同上 | `exclusive` を偽で `open()` を呼ぶ | `open(2)` のフラグに `O_EXCL` が付かない |
| TU-78-03 | `stat(2)` が通常ファイルを返す `FakeSystemCalls` | `open()` を呼ぶ | `kNotBlockDevice` を返す |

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
| TU-24-51 | Capacity List Length 8、Number of Blocks 00BA7300h（12219136）、Descriptor Type 01b の応答 | `parse_format_capacity()` | `kUnformatted`、`blocks` が 12219136 |
| TU-24-52 | 同上で Descriptor Type 10b | 同上 | `kFormatted` |
| TU-24-53 | 同上で Descriptor Type 11b | 同上 | `kUnknownCapacity` |
| TU-24-54 | 同上で Descriptor Type 00b | 同上 | `kDeviceIo` |
| TU-24-55 | 11 バイトの応答 | 同上 | `kDeviceIo` |
| TU-24-56 | Capacity List Length 0 の 12 バイトの応答 | 同上 | `kDeviceIo` |
| TU-24-57 | Feature Code 0107h・Current 1・4 バイト目 01h の応答 | `parse_stream_writing()` | `true` |
| TU-24-58 | 同上で 4 バイト目 00h（SW 0） | 同上 | `false` |
| TU-24-59 | 同上で Current 0・4 バイト目 01h | 同上 | `false` |
| TU-24-60 | Feature Header だけの応答 | 同上 | `false` |
| TU-24-61 | Feature Code 0041h の Feature Descriptor を持つ応答 | 同上 | `false` |
| TU-24-62 | Feature Header と、4 バイト目を持たない Feature Descriptor（全体で 12 バイト） | 同上 | `false` |
| TU-24-63 | 7 バイトの応答 | 同上 | `kDeviceIo` |
| TU-24-64 | Feature Code 0041h・Current 1・4 バイト目 01h の応答 | `parse_vnr_writing()` | `true` |
| TU-24-65 | 同上で 4 バイト目 00h（SVNR 0） | 同上 | `false` |
| TU-24-66 | 同上で Current 0・4 バイト目 01h | 同上 | `false` |
| TU-24-67 | Feature Code 0107h の Feature Descriptor を持つ応答 | 同上 | `false` |
| TU-24-68 | Feature Header と、4 バイト目を持たない Feature Descriptor（全体で 12 バイト） | 同上 | `false` |
| TU-24-69 | 7 バイトの応答 | 同上 | `kDeviceIo` |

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
| TU-25-19 | BD-RE のデバイス | `identify_profile()` を呼ぶ | 種別が入り、READ CAPACITY を発行しない |
| TU-25-20 | 物理フォーマットした BD-RE のイメージで、`real_time_streaming` の Current と SW がどちらも真 | `identify_write_features()` を呼ぶ | `can_write` と `can_stream` がどちらも真 |
| TU-25-21 | `bd_write_feature` が偽の BD-RE のイメージ | 同上 | `can_write` が偽 |
| TU-25-22 | `real_time_streaming` を宣言しない BD-RE のイメージ | 同上 | `can_stream` が偽 |
| TU-25-23 | 最初の GET CONFIGURATION に MEDIUM ERROR を注入したデバイス | 同上 | `can_write` が偽で、WARNING が 1 件出る |
| TU-25-24 | 2 回目の GET CONFIGURATION に MEDIUM ERROR を注入した、`real_time_streaming` の Current と SW がどちらも真のイメージ | 同上 | `can_write` が真、`can_stream` が偽で、WARNING が 1 件出る |
| TU-25-25 | `bd_write_feature` と `bd_write_svnr` がどちらも真の BD-R のイメージ | `identify_write_features()` を呼ぶ | `can_vnr` が真 |
| TU-25-26 | `bd_write_feature` が真で `bd_write_svnr` が偽の BD-R のイメージ | 同上 | `can_vnr` が偽 |
| TU-25-27 | 3 回目の GET CONFIGURATION に MEDIUM ERROR を注入した、`bd_write_feature` と `bd_write_svnr` がどちらも真の BD-R のイメージ | 同上 | `can_write` が真、`can_vnr` が偽で、WARNING が 1 件出る |
| TU-25-28 | BD-R SRM で POW 機能が current のデバイス | `identify_media()` を呼ぶ | `has_pseudo_overwrite` が `true` になる |
| TU-25-29 | BD-R SRM で、POW 機能の問い合わせに失敗するデバイス | 同上 | `has_pseudo_overwrite` が `false` になる |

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

## PosixFileCalls（`posix_system_calls.cpp`）

TU-99。一時ディレクトリで、各メソッドが対応するシステムコールの結果を返すことを確かめる。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-99-01 | 一時ディレクトリ | `open_file()`（追記）・`write_some()`・`data_sync()`・`close_file()` の後に `open_file()`（読み出し）・`read_some()` | 書いた 3 バイトを読める |
| TU-99-02 | 許可 `0600` で 5 バイトを書いたファイル | `status()` | 許可 `0600`、所有者が `current_uid()`、大きさ 5、更新時刻が正 |
| TU-99-03 | 無いパス | `status()` | `-1`、`last_errno()` が `ENOENT` |
| TU-99-04 | 一時ディレクトリ | `make_directory()`・`change_mode()`・`status()`・`remove_directory()` | 許可が変わり、ディレクトリと分かり、消える |
| TU-99-05 | ファイル | `rename_path()`・`remove_file()` | 元の名前が無くなり、新しい名前も消える |
| TU-99-06 | ファイル `x` を持つディレクトリ | `open_directory()`・`next_entry()` を `nullptr` まで・`close_directory()` | 名前に `x` がある |
| TU-99-07 | 同じファイルを 2 回開いた | 1 つ目で `lock_file(LOCK_EX \| LOCK_NB)`、2 つ目で同じ | 1 つ目は 0、2 つ目は `-1` で `EWOULDBLOCK` |
| TU-99-08 | 16 バイトの領域 | `get_random()` | 16 |
| TU-99-09 | 許可 `0600` で 1 バイトを書いたファイル | `link_path()`・`status()` | 新しい名前でも読め、`links` が 2 |

## RecoveredBlocks

TU-112。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-112-01 | 空の表 | `empty()`・`in_order()` を呼ぶ | 空 |
| TU-112-02 | LBA 64、LBA 32 の順に入れた | `in_order()` を呼ぶ | 入れた順 |
| TU-112-03 | LBA 64、LBA 32 の順に入れた | LBA 64 に別の中身を入れる | LBA 64 は後の中身で、順は LBA 32 の後ろ |
| TU-112-04 | LBA 32・64・96 を入れた | LBA 64 から 32 ブロックを `forget()` | LBA 32 と 96 だけが残る |
| TU-112-05 | LBA 32 を入れた | `clear()` を呼ぶ | 空 |
| TU-112-06 | LBA 32 を入れた | LBA 34 から 36 までを `part_at()` | 中身の 3・4 ブロック目 |
| TU-112-07 | LBA 32 を入れた | LBA 60 から 70 までを `part_at()` | ECC ブロックの終わりまでの 4 ブロック |
| TU-112-08 | LBA 32 を入れた | LBA 64 からを `part_at()` | 空 |
| TU-112-09 | LBA 96、LBA 64 を入れた | LBA 32 から 200 までの `next_from()` | 64 |
| TU-112-10 | LBA 32 を入れた | LBA 64 から 80 までの `next_from()` | 80 |

## CachedWrites

TU-114。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-114-01 | 何も書いていない | `lose()` を呼ぶ | 偽 |
| TU-114-02 | `add()` を呼んだ | `lose()` を呼ぶ | 真 |
| TU-114-03 | `add()`・`lose()` を呼んだ | `settle()` を呼ぶ | 真 |
| TU-114-04 | TU-114-03 の後 | `settle()` をもう一度呼ぶ | 偽 |
| TU-114-05 | `add()` を呼んだ | `settle()` を呼ぶ | 偽 |
| TU-114-06 | `add()`・`settle()` を呼んだ | `lose()` を呼ぶ | 偽 |
