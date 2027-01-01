# テスト仕様書: UDF レイヤー

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
UDF レイヤーに属する対象クラスのユニットテストの観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## ByteReader

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-13-01 | 8 バイトのバッファ | `u8()` / `le16()` / `le32()` を順に呼ぶ | リトルエンディアンとして正しく組み立てられ、読んだ分だけ位置が進む |
| TU-13-16 | 8 バイトのバッファ | `le64()` を呼ぶ | 8 バイトがリトルエンディアンとして正しく組み立てられ、残りが 0 になる |
| TU-13-02 | 空のバッファ | `u8()` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-13-03 | 1 バイトのバッファ | `le16()` を呼ぶ | `kTruncatedDescriptor` を返す（境界の 1 つ手前） |
| TU-13-04 | 2 バイトのバッファ | `le16()` を呼ぶ | 成功する（境界ちょうど） |
| TU-13-05 | 3 バイトのバッファ | `le32()` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-13-06 | 7 バイトのバッファ | `le64()` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-13-07 | 4 バイトのバッファ | `bytes(4)` を呼ぶ | 4 バイトの span を返し、`remaining() == 0` |
| TU-13-08 | 4 バイトのバッファ | `bytes(5)` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-13-09 | 4 バイトのバッファ | `bytes(0)` を呼ぶ | 空の span を返し、位置が動かない |
| TU-13-10 | 4 バイトのバッファ | `skip(2)` の後 `remaining()` | 2 を返す |
| TU-13-11 | 4 バイトのバッファ | `skip(5)` を呼ぶ | `kTruncatedDescriptor` を返し、位置が動かない |
| TU-13-12 | 4 バイトのバッファ | `seek(4)` を呼ぶ | 成功し、`remaining() == 0`（境界ちょうど） |
| TU-13-13 | 4 バイトのバッファ | `seek(5)` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-13-14 | 位置 3 のリーダ | `seek(0)` を呼ぶ | 成功し、先頭へ戻る |
| TU-13-15 | 0xFF で埋めた 8 バイト | `le64()` を呼ぶ | `0xFFFFFFFFFFFFFFFF` を返す（符号拡張しない） |

## crc_ccitt

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-14-01 | 空のバイト列 | `crc_ccitt()` を呼ぶ | 0 を返す |
| TU-14-02 | 既知ベクタ `"123456789"` | `crc_ccitt()` を呼ぶ | 規格が示す値と一致する |
| TU-14-03 | 1 バイト `0x00` | `crc_ccitt()` を呼ぶ | 0 を返す |
| TU-14-04 | 同じ内容の異なる長さの列 | 末尾に 1 バイト足す | 値が変化する（長さが結果に影響する） |
| TU-14-05 | 1 バイト `0x80` | `crc_ccitt()` を呼ぶ | `0x9188` を返す（表による実装が生成器のビット単位の実装と一致する） |

## OstaCompressedUnicode

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-15-01 | 圧縮 ID 8 の ASCII 文字列 | `decode_cs0()` を呼ぶ | 同じ ASCII 文字列を返す |
| TU-15-02 | 圧縮 ID 16 の UTF-16BE 文字列 | `decode_cs0()` を呼ぶ | UTF-8 へ変換される |
| TU-15-03 | 圧縮 ID 16 で奇数バイト長 | `decode_cs0()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-15-04 | 圧縮 ID 254 / 255 | `decode_cs0()` を呼ぶ | 空文字列を返す（規格が定める「空である一意な状態」。削除済みファイル識別子の書き換え規約に対応する） |
| TU-15-05 | 空のバイト列 | `decode_cs0()` を呼ぶ | 空文字列を返す |
| TU-15-06 | 圧縮 ID のみ 1 バイト | `decode_cs0()` を呼ぶ | 空文字列を返す |
| TU-15-07 | 圧縮 ID 16 でサロゲートペアを含む | `decode_cs0()` を呼ぶ | 4 バイトの UTF-8 へ変換される |
| TU-15-08 | 圧縮 ID 16 で単独の下位サロゲート | `decode_cs0()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-15-09 | dstring（末尾に長さバイトを持つ） | `decode_dstring()` を呼ぶ | 長さバイトに従って切り出される |
| TU-15-10 | dstring の長さバイトが領域長を超える | `decode_dstring()` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-15-11 | 圧縮 ID 16 で上位サロゲートが列の末尾にある | `decode_cs0()` を呼ぶ | `kUnsupportedFormat` を返す（対になる下位サロゲートがない） |
| TU-15-12 | 圧縮 ID 16 で上位サロゲートの次が非サロゲート | `decode_cs0()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-15-13 | 圧縮 ID 8 で `0x80` 以上のバイト | `decode_cs0()` を呼ぶ | 2 バイトの UTF-8 へ変換される (U+0080..U+00FF) |
| TU-15-14 | 空の領域（長さバイトすらない） | `decode_dstring()` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-15-15 | dstring の長さバイトが 0 | `decode_dstring()` を呼ぶ | 空文字列を返す |
| TU-15-16 | 254 / 255 以外の未知の圧縮 ID（0, 1, 7, 9, 15, 17） | `decode_cs0()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-15-17 | ASCII の文字列 | `encode_cs0()` を呼ぶ | 圧縮 ID 8 と同じバイト列 |
| TU-15-18 | U+00E9 | `encode_cs0()` を呼ぶ | 圧縮 ID 8 と E9h |
| TU-15-19 | U+3042 | `encode_cs0()` を呼ぶ | 圧縮 ID 16 と 30h 42h |
| TU-15-20 | U+1F600 | `encode_cs0()` を呼ぶ | 圧縮 ID 16 と D83Dh DE00h |
| TU-15-21 | 空の文字列 | `encode_cs0()` を呼ぶ | 空のバイト列 |
| TU-15-22 | 先頭が FFh | `encode_cs0()` を呼ぶ | `kInvalidOption` |
| TU-15-23 | E3h 81h で終わる | `encode_cs0()` を呼ぶ | `kInvalidOption` |
| TU-15-24 | E3h 41h 41h（後続バイトの誤り） | `encode_cs0()` を呼ぶ | `kInvalidOption` |
| TU-15-25 | C0h 80h（冗長な表現） | `encode_cs0()` を呼ぶ | `kInvalidOption` |
| TU-15-26 | EDh A0h 80h（サロゲートの範囲） | `encode_cs0()` を呼ぶ | `kInvalidOption` |
| TU-15-27 | F4h 90h 80h 80h（10FFFFh を超える） | `encode_cs0()` を呼ぶ | `kInvalidOption` |
| TU-15-28 | 収まる文字列 | `encode_dstring()` を呼ぶ | `decode_dstring()` で元の文字列に戻り、最後のバイトが CS0 の長さ |
| TU-15-29 | 空の文字列 | `encode_dstring()` を呼ぶ | 領域がすべて 0 |
| TU-15-30 | CS0 が領域の大きさと等しい文字列 | `encode_dstring()` を呼ぶ | `kInvalidOption` |
| TU-15-31 | 不正な UTF-8 | `encode_dstring()` を呼ぶ | `kInvalidOption` |
| TU-15-32 | CS0 が領域の大きさより 1 バイト小さい文字列 | `encode_dstring()` を呼ぶ | 成功し、最後のバイトが CS0 の長さ |
| TU-15-33 | CS0 が 255 バイトで、領域がそれより大きい文字列 | `encode_dstring()` を呼ぶ | 成功し、最後のバイトが 255 |
| TU-15-34 | CS0 が 256 バイトで、領域がそれより大きい文字列 | `encode_dstring()` を呼ぶ | `kInvalidOption` |
| TU-15-35 | U+FEFF | `encode_cs0()` を呼ぶ | `kInvalidOption` |
| TU-15-36 | U+FFFE | `encode_cs0()` を呼ぶ | `kInvalidOption` |

## DescriptorFactory / Descriptor 階層

### verify_tag

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-16-01 | 正しい Tag（Id=1、位置 288） | `parse(raw, 288)` を呼ぶ | `PrimaryVolumeDescriptor` が生成される |
| TU-16-02 | 15 バイトのバッファ | `parse()` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-16-03 | Tag Checksum を 1 増やした Tag | `parse()` を呼ぶ | `kBadTagChecksum` を返す |
| TU-16-04 | Descriptor CRC を 1 増やした Tag | `parse()` を呼ぶ | `kBadTagCrc` を返す |
| TU-16-05 | `descriptor_crc_length` が実長を超える Tag | `parse()` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-16-06 | `descriptor_crc_length == 0` の Tag | `parse()` を呼ぶ | CRC 検証を行わず成功する |
| TU-16-07 | Tag Location が期待値と異なる | `parse(raw, 999)` を呼ぶ | `kTagLocationMismatch` を返す |
| TU-16-08 | `descriptor_version` が 2 の Tag | `parse()` を呼ぶ | 成功する |
| TU-16-09 | `descriptor_version` が 3 の Tag | `parse()` を呼ぶ | 成功する |
| TU-16-10 | `descriptor_version` が 1 の Tag | `parse()` を呼ぶ | `kUnsupportedFormat` を返す |

### 具象 descriptor の生成

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-16-11 | Tag Id 1 (PVD) | `parse()` して `accept()` する | `volume_identifier` / `volume_set_identifier` / `implementation_id` が取り出せる |
| TU-16-12 | Tag Id 2 (AVDP) | `parse()` する | Main / Reserve VDS の位置と長さが取り出せる |
| TU-16-13 | Tag Id 3 (VDP) | `parse()` する | 次の Volume Descriptor Sequence の位置が取り出せる |
| TU-16-14 | Tag Id 4 (IUVD) | `parse()` する | Implementation Identifier が取り出せる |
| TU-16-15 | Tag Id 5 (PD) | `parse()` する | Partition Number・開始位置・長さが取り出せる |
| TU-16-16 | Tag Id 6 (LVD) | `parse()` する | Logical Volume Identifier・Logical Block Size・Partition Map 列・LVID の位置が取り出せる |
| TU-16-17 | Tag Id 7 (USD) | `parse()` する | 未割り付けエクステント数が取り出せる |
| TU-16-18 | Tag Id 8 (TD) | `parse()` する | `TerminatingDescriptor` が生成される |
| TU-16-19 | Tag Id 9 (LVID) | `parse()` する | 整合性種別・ファイル数・ディレクトリ数・次の一意 ID が取り出せる |
| TU-16-21 | Tag Id 0 | `parse()` する | `UnknownDescriptor` が生成される |
| TU-16-22 | 本体が途中で切れた PVD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-23 | Partition Map 数が実際のバイト長と矛盾する LVD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-24 | Partition Map 数が上限（既定 64）を超える LVD | `parse()` する | `kUnsupportedFormat` を返す |
| TU-16-25 | 各具象 descriptor | `DescriptorVisitor` を渡して `accept()` する | 対応する `visit()` が 1 回だけ呼ばれる |
| TU-16-26 | `descriptor_version` が 4 の Tag | `parse()` を呼ぶ | `kUnsupportedFormat` を返す（3rd edition より新しい） |
| TU-16-27 | Partition Map の Length が 2 未満の LVD | `parse()` する | `kUnsupportedFormat` を返す（次のマップへ進めないため） |
| TU-16-28 | Partition Map の Type が 2 の LVD | `parse()` する | `partition_type_id` が取り出せる |
| TU-16-29 | Partition Map の Type が 1 でも 2 でもない LVD | `parse()` する | Length の分だけ読み飛ばして成功する（判定は `VolumeProbe` の責務） |
| TU-16-30 | 割り付け descriptor 数が上限（既定 8192）を超える USD | `parse()` する | `kUnsupportedFormat` を返す |
| TU-16-31 | 割り付け descriptor の途中で切れた USD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-32 | partition 数が上限（既定 64）を超える LVID | `parse()` する | `kUnsupportedFormat` を返す |
| TU-16-33 | `length_of_implementation_use` が 46 未満の LVID | `parse()` する | 成功し、`has_implementation_use` が false になる |
| TU-16-34 | partition 数の表の途中で切れた LVID | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-35 | dstring の圧縮 ID が不正な PVD | `parse()` する | `kUnsupportedFormat` を返す（`OstaCompressedUnicode` の失敗が伝わる） |
| TU-16-36 | 本体が 24 バイトで切れた AVDP | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-37 | 本体が 24 バイトで切れた VDP | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-38 | 本体が 200 バイトで切れた IUVD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-39 | 本体が 200 バイトで切れた PD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-40 | 本体が 400 バイトで切れた LVD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-41 | 本体が 20 バイトで切れた USD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-42 | 本体が 76 バイトで切れた LVID | `parse()` する | `kTruncatedDescriptor` を返す（Length of Implementation Use が入らない） |
| TU-16-43 | `std::unique_ptr<DescriptorVisitor>` で保持した訪問者 | `accept()` 後に基底ポインタで破棄する | 派生の解体子が走る（基底の解体子が仮想である） |
| TU-16-44 | 本体が 44 バイトで切れた LVID | `parse()` する | `kTruncatedDescriptor` を返す（Next Unique Id の 8 バイト読みが失敗する） |
| TU-16-45 | Sparable Partition Map（Type 2、長さ 64）を含み、宣言された位置の配列が descriptor の末尾を越える LVD | `parse()` する | 成功し、Partition Type Identifier `*UDF Sparable Partition` と Partition Number が `PartitionMapRecord` に入る（固有欄を読まない） |

> **番号 TU-16-46〜49 は欠番とし、再利用しない。**`PartitionMapRecord` の Sparable 固有欄を
> 削除した（A-24）。

### Tag Id 256〜266（M2-b、File Set/ディレクトリツリー用の descriptor）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-16-50 | Tag Id 256 (FSD) | `parse()` する | File Set Number / Logical Volume Identifier / File Set Identifier / Root Directory ICB / Domain Identifier / 記録日時が取り出せる |
| TU-16-51 | 本体が 405 バイトで切れた FSD（Root Directory ICB の手前） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-52 | Tag Id 257 (FID)、L_FI=10・L_IU=0・Directory ビット付き | `parse()` する | File Version Number / File Characteristics / ICB / CS0 で復号した File Identifier が取り出せ、`is_directory()` が true・`is_deleted()`/`is_parent()` が false になる |
| TU-16-53 | 本体が 40 バイトで切れた FID（File Identifier の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-54 | Tag Id 258 (AED)、Length of Allocation Descriptors=8 | `parse()` する | Previous Allocation Extent Location と Allocation Descriptors（8 バイトの生データ）が取り出せる |
| TU-16-55 | 本体が 28 バイトで切れた AED（Allocation Descriptors の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-56 | Tag Id 259 (Indirect Entry) | `parse()` する | ICB Tag の File Type と Indirect ICB の位置が取り出せる |
| TU-16-57 | 本体が 40 バイトで切れた Indirect Entry（Indirect ICB の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-58 | Tag Id 260 (Terminal Entry) | `parse()` する | ICB Tag の File Type が取り出せる |
| TU-16-59 | 本体が 30 バイトで切れた Terminal Entry（ICB Tag の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-60 | Tag Id 261 (File Entry)、L_EA=0・L_AD=8 | `parse()` する | Information Length / Logical Blocks Recorded / Unique Id / Allocation Descriptors（生データ）が取り出せる |
| TU-16-61 | 本体が 180 バイトで切れた File Entry（Allocation Descriptors の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-62 | Tag Id 262 (EAHD) | `parse()` する | Implementation Attributes Location / Application Attributes Location が取り出せる |
| TU-16-63 | 本体が 22 バイトで切れた EAHD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-64 | Tag Id 263 (USE)、Length of Allocation Descriptors=8 | `parse()` する | ICB Tag と Allocation Descriptors（生データ）が取り出せる |
| TU-16-65 | 本体が 44 バイトで切れた USE（Allocation Descriptors の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-66 | Length of Allocation Descriptors が上限（既定 1MiB）を超える USE | `parse()` する | `kUnsupportedFormat` を返す |
| TU-16-67 | Tag Id 264 (SBD)、Number of Bytes=8 | `parse()` する | Number of Bits / Number of Bytes / Bitmap（生データ）が取り出せる |
| TU-16-68 | 本体が 28 バイトで切れた SBD（Bitmap の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-69 | Number of Bytes が上限（既定 8MiB）を超える SBD | `parse()` する | `kUnsupportedFormat` を返す |
| TU-16-70 | Tag Id 265 (PIE) | `parse()` する | Integrity Type と Implementation Identifier が取り出せる |
| TU-16-71 | 本体が 230 バイトで切れた PIE（Implementation Identifier の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-72 | Tag Id 266 (EFE)、L_EA=0・L_AD=8 | `parse()` する | Object Size / Creation Date and Time / Stream Directory ICB / Allocation Descriptors（生データ）が取り出せる |
| TU-16-73 | 本体が 220 バイトで切れた EFE（Allocation Descriptors の途中） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-74 | Tag Id 256（代表例）で Tag Checksum を 1 増やした Tag | `parse()` する | `kBadTagChecksum` を返す（Tag 256〜266 も TU-16-01..10 と同じ `verify_tag()` 経路を通ることの確認） |
| TU-16-75 | Tag Id 300（ECMA-167/UDF 未割当） | `parse()` する | `UnknownDescriptor` が生成され、`tag_identifier()` が 300 を返す |
| TU-16-76 | 固定長ヘッダの途中で尽きる FID（全長 30 バイト。Descriptor CRC Length を 0 にして CRC 検証は素通りさせる） | `parse()` する | `kTruncatedDescriptor` を返す（本体で尽きる TU-16-54 とは別の分岐） |
| TU-16-77 | CS0 の圧縮 ID が 254 の FID | `parse()` する | 解析に成功し、`file_identifier` が空文字列になる |
| TU-16-78 | 固定長ヘッダの途中で尽きる AED（全長 20 バイト） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-79 | 固定長ヘッダの途中で尽きる File Entry（全長 100 バイト） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-80 | 固定長ヘッダの途中で尽きる USE（全長 30 バイト） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-81 | 固定長ヘッダの途中で尽きる SBD（全長 20 バイト） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-82 | 固定長ヘッダの途中で尽きる EFE（全長 100 バイト） | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-83 | Metadata Partition Map の長さが 58 で、Flags（先頭から 58 バイト目）が収まらない LVD | `parse()` する | Metadata 固有の欄は既定値のままになる（宣言された長さの外は読まない） |
| TU-16-84 | Map Table Length が 64 だが descriptor 全体が 498 バイトしかない LVD | `parse()` する | `kTruncatedDescriptor` を返す |
| TU-16-85 | Tag 256〜266 の各 descriptor（最小構成） | `accept()` と `tag_identifier()` を呼ぶ | 対応する `DescriptorVisitor` のメソッドがそれぞれ 1 回だけ呼ばれ、`tag_identifier()` が Tag Id と一致する |
| TU-16-86 | CS0 の圧縮 ID が 99（8/16/254/255 のいずれでもない）の FID | `parse()` する | `kUnsupportedFormat` を返す |

### recover_record_length

`parse()` が本体解析で失敗しても、タグだけは検証できていた場合に、その descriptor の
記録長（4バイト境界へ切り上げ後）を取り出すための補助関数。`verify_tag()` は
private のままであり、この関数が内部で呼ぶ唯一の経路である。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-16-87 | CS0 の圧縮 ID が 99 の FID（タグは正しい） | `recover_record_length()` を呼ぶ | `16 + descriptor_crc_length` を4バイト境界へ切り上げた値を返す（`parse()` の成功経路が計算する `padded_length` と同じ値） |
| TU-16-88 | Tag Checksum を1増やした FID（タグ自体が不正） | `recover_record_length()` を呼ぶ | `std::nullopt` を返す |
| TU-16-89 | タグは正しいが Tag Id が FID 以外（Terminating Descriptor 等） | `recover_record_length()` を呼ぶ | `16 + descriptor_crc_length` を4バイト境界へ切り上げた値を返す（Tag Id によらずタグの検証結果だけで決まる） |
| TU-16-90 | Partition Contents Use に値を持つ PD | `parse()` を呼ぶ | `partition_contents_use` が 128 バイトで値が読める |
| TU-16-91 | LV Info の Implementation Identifier を持つ IUVD | `parse()` を呼ぶ | `lv_info_implementation_id` が読める |
| TU-16-92 | ICB の `long_ad` の Implementation Use に UDF Unique ID を持つ File Identifier Descriptor | `parse()` を呼ぶ | `icb_unique_id` が読める |
| TU-16-93 | Partition Contents Use の 0 バイト目に長さ 2048 の Unallocated Space Table、8 バイト目に長さ 4096 の Unallocated Space Bitmap の short_ad を持つ PD | `parse()` を呼ぶ | `unallocated_space_table_length` が 2048、`unallocated_space_bitmap_length` が 4096 |
| TU-16-94 | Partition Contents Use の 8 バイト目に、位置 7 の Unallocated Space Bitmap の short_ad を持つ PD | `parse()` を呼ぶ | `unallocated_space_bitmap_position` が 7 |

> **TU-16-20 を削除した。**Tag Id 261 (File Entry) は M2-b で `FileEntry` として
> 解析するようになり、「未対応の Tag Id が `UnknownDescriptor` になる」ことを
> Tag 261 で検証できなくなったためである。同じ検証は、どの descriptor にも割り当てられて
> いない Tag Id 300 を使う TU-16-75 が受け持つ。
> **番号 TU-16-20 は欠番とし、再利用しない。**過去のコミットと作業記録に残る ID が
> 別のテストを指すことになるのを避ける。

## DescriptorWriter

読み戻しは `DescriptorFactory::parse()` で行う。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-71-01 | `kNsr03` | `write_volume_structure()` を呼ぶ | 2048 バイトで、Structure Type 0、Standard Identifier "NSR03"、Structure Version 1 |
| TU-71-02 | 値を持つ PVD | 書き出して読み戻す | すべての値が一致する |
| TU-71-03 | 値を持つ PVD | 書き出す | Interchange Level 2、Maximum 3、Character Set List 1、Maximum 1、Flags 1、Descriptor Character Set と Explanatory Character Set が OSTA Compressed Unicode |
| TU-71-04 | Volume Identifier が 32 バイトの領域に収まらない PVD | 書き出す | `kInvalidOption` |
| TU-71-05 | 値を持つ AVDP | 書き出して読み戻す | すべての値が一致する |
| TU-71-06 | LV Info の Implementation Identifier を含む値を持つ IUVD | 書き出して読み戻す | すべての値が一致する |
| TU-71-07 | Logical Volume Identifier が収まらない IUVD | 書き出す | `kInvalidOption` |
| TU-71-08 | Partition Contents Use を含む値を持つ PD | 書き出して読み戻す | すべての値が一致する |
| TU-71-09 | Type 1 と Metadata Partition の Partition Map を持つ LVD | 書き出して読み戻す | すべての値が一致する |
| TU-71-10 | 同上で、`number_of_partition_maps`・`map_table_length`・各 Map の `length` が 0 | 書き出して読み戻す | Map の数 2、Map Table Length 70、Map の長さ 6 と 64 |
| TU-71-11 | `logical_block_size` が 2048 の LVD | 書き出す | File Set の `long_ad` の Extent Length が 2048 |
| TU-71-12 | Logical Volume Identifier が収まらない LVD | 書き出す | `kInvalidOption` |
| TU-71-13 | 2 個の extent を持ち、`number_of_allocation_descriptors` が 0 の USD | 書き出して読み戻す | 個数 2 で値が一致する |
| TU-71-14 | TD | 書き出して読み戻す | `TerminatingDescriptor` が返る |
| TU-71-15 | Implementation Use と 2 つの partition を持つ LVID | 書き出して読み戻す | すべての値が一致する |
| TU-71-16 | Implementation Use を持たない LVID | 書き出して読み戻す | `has_implementation_use` が偽 |
| TU-71-17 | Tag の Identifier が 0、Serial Number 5、Descriptor Version 0、Tag Location 257 の AVDP | 書き出して、位置 257 で読み戻す | Identifier は 2（AVDP）、Descriptor Version は 3、Serial Number と Tag Location が一致する |
| TU-71-18 | 253 個の extent を持つ USD | 書き出して読み戻す | 2048 バイトで、253 個読める |
| TU-71-19 | 200 バイトの `volume_set_identifier` を持つ PVD | 書き出す | `kInvalidOption` |
| TU-71-20 | Duplicate Flag が偽の Metadata Partition Map を持つ LVD | 書き出して読み戻す | `metadata_duplicate_flag` が偽 |
| TU-71-21 | `size_table` が `free_space_table` より少ない LVID | 書き出す | `kInvalidOption` |
| TU-71-22 | `size_table` が `free_space_table` より多い LVID | 書き出す | `kInvalidOption` |
| TU-71-23 | AVDP | 書き出す | Descriptor CRC Length が 496 |
| TU-71-24 | Type 1 と Metadata Partition の Partition Map を持つ LVD | 書き出す | Descriptor CRC Length が 494 |
| TU-71-25 | LVD | 書き出す | Descriptor Character Set が OSTA Compressed Unicode |
| TU-71-26 | IUVD | 書き出す | LVI Charset が OSTA Compressed Unicode |
| TU-71-27 | 254 個の extent を持つ USD | 書き出す | `kInvalidOption` |
| TU-71-28 | Type 1 の Partition Map を 65 個持つ LVD | 書き出す | `kInvalidOption` |
| TU-71-29 | 値を持つ File Set Descriptor | 書き出して読み戻す | すべての値が一致する |
| TU-71-30 | File Set Descriptor | 書き出す | Interchange Level 3、Maximum 3、Character Set List 1、Maximum 1 |
| TU-71-31 | File Set Descriptor | 書き出す | Logical Volume Identifier Character Set と File Set Character Set が OSTA Compressed Unicode |
| TU-71-32 | Logical Volume Identifier が収まらない File Set Descriptor | 書き出す | `kInvalidOption` |
| TU-71-33 | File Set Identifier が収まらない File Set Descriptor | 書き出す | `kInvalidOption` |
| TU-71-34 | File Set Descriptor | 書き出す | Root Directory ICB の Extent Length が 2048 |
| TU-71-35 | System Stream Directory ICB が (0, 0) の File Set Descriptor | 書き出す | System Stream Directory ICB の Extent Length が 0 |
| TU-71-36 | System Stream Directory ICB を持つ File Set Descriptor | 書き出す | System Stream Directory ICB の Extent Length が 2048 |
| TU-71-37 | 名前と UDF Unique ID を持つ File Identifier Descriptor | 書き出して読み戻す | すべての値が一致する |
| TU-71-38 | 名前が空の親の File Identifier Descriptor | 書き出す | 大きさが 40 バイト |
| TU-71-39 | CS0 が 4 バイトの名前を持つ File Identifier Descriptor | 書き出す | 大きさが 44 バイト（4 バイトの倍数へ切り上げる） |
| TU-71-40 | CS0 が 2 バイトの名前を持つ File Identifier Descriptor | 書き出す | 大きさが 40 バイト（切り上げない） |
| TU-71-41 | CS0 が 255 バイトの名前を持つ File Identifier Descriptor | 書き出して読み戻す | 名前が一致する |
| TU-71-42 | CS0 が 256 バイトの名前を持つ File Identifier Descriptor | 書き出す | `kInvalidOption` |
| TU-71-43 | 不正な UTF-8 の名前を持つ File Identifier Descriptor | 書き出す | `kInvalidOption` |
| TU-71-44 | CS0 が 2 バイトの名前を持つ File Identifier Descriptor | 書き出す | ICB の Extent Length が 2048 |
| TU-71-45 | 値と `short_ad` を持つ File Entry | 書き出して読み戻す | すべての値が一致する |
| TU-71-46 | Extended Attributes と Allocation Descriptors を持ち、長さのメンバ変数が 0 の File Entry | 書き出して読み戻す | 長さがそれぞれの大きさになる |
| TU-71-47 | Extended Attribute ICB が (0, 0) の File Entry | 書き出す | Extended Attribute ICB の Extent Length が 0 |
| TU-71-48 | Extended Attribute ICB を持つ File Entry | 書き出す | Extended Attribute ICB の Extent Length が 2048 |
| TU-71-49 | 1 論理ブロックちょうどの File Entry | 書き出して読み戻す | 埋め込みの内容が一致する |
| TU-71-50 | 1 論理ブロックを超える File Entry | 書き出す | `kInvalidOption` |
| TU-71-51 | 値と `short_ad` を持つ Extended File Entry | 書き出して読み戻す | すべての値が一致する |
| TU-71-52 | Extended Attributes と Allocation Descriptors を持ち、長さのメンバ変数が 0 の Extended File Entry | 書き出して読み戻す | 長さがそれぞれの大きさになる |
| TU-71-53 | Stream Directory ICB が (0, 0) の Extended File Entry | 書き出す | Stream Directory ICB の Extent Length が 0 |
| TU-71-54 | Stream Directory ICB を持つ Extended File Entry | 書き出す | Stream Directory ICB の Extent Length が 2048 |
| TU-71-55 | Extended Attribute ICB を持つ Extended File Entry | 書き出す | Extended Attribute ICB の Extent Length が 2048 |
| TU-71-56 | 1 論理ブロックちょうどの Extended File Entry | 書き出して読み戻す | 埋め込みの内容が一致する |
| TU-71-57 | 1 論理ブロックを超える Extended File Entry | 書き出す | `kInvalidOption` |
| TU-71-58 | ICB Flags が `short_ad` で、Allocation Descriptors が 8 の倍数でない File Entry | 書き出す | `kInvalidOption` |
| TU-71-59 | ICB Flags が `long_ad` で、Allocation Descriptors が 16 バイトの File Entry | 書き出して読み戻す | Allocation Descriptors が一致する |
| TU-71-60 | ICB Flags が `long_ad` で、Allocation Descriptors が 16 の倍数でない File Entry | 書き出す | `kInvalidOption` |
| TU-71-61 | ICB Flags が埋め込みで、内容の大きさが Information Length と異なる File Entry | 書き出す | `kInvalidOption` |
| TU-71-62 | ICB Flags が埋め込みで、内容の大きさが Information Length と等しい File Entry | 書き出して読み戻す | 内容が一致する |
| TU-71-63 | ICB Flags の Allocation Descriptor の種類が 2 の File Entry | 書き出す | `kInvalidOption` |
| TU-71-64 | 3 ビット、1 バイトのビットマップを持ち、`number_of_bytes` が 0 の Space Bitmap Descriptor | 書き出して読み戻す | Number of Bits 3、Number of Bytes 1、ビットマップが一致する |
| TU-71-65 | 3000 バイトのビットマップを持つ Space Bitmap Descriptor | 書き出す | 大きさが 4096 バイト（論理ブロックの倍数） |
| TU-71-66 | Space Bitmap Descriptor | 書き出す | Descriptor CRC Length が 8 |
| TU-71-67 | 70000 バイトのビットマップを持つ Space Bitmap Descriptor | 書き出して読み戻す | ビットマップが一致する |
| TU-71-68 | Number of Bits がビットマップの大きさと合わない Space Bitmap Descriptor | 書き出す | `kInvalidOption` |
| TU-71-69 | `kMaxBitmapBytes` を超えるビットマップを持つ Space Bitmap Descriptor | 書き出す | `kInvalidOption` |
| TU-71-70 | `kMaxBitmapBytes` ちょうどのビットマップを持つ Space Bitmap Descriptor | 書き出して読み戻す | 読み戻せる |
| TU-71-71 | Extent Length と位置 | `write_short_ad()` を呼ぶ | 8 バイトで、Extent Length と位置がその順に並ぶ |
| TU-71-72 | Extent Length と Logical Block Number と Partition Reference Number | `write_long_ad()` を呼ぶ | 16 バイトで、順に並び、Implementation Use が 0 |
| TU-71-73 | Allocation Descriptors が 16 バイトの File Entry | 書き出す | Descriptor CRC Length が 176 |
| TU-71-74 | Allocation Descriptors が 16 バイトの Extended File Entry | 書き出す | Descriptor CRC Length が 216 |
| TU-71-75 | File Version Number が 0 の File Identifier Descriptor | 書き出す | `kInvalidOption` |
| TU-71-76 | `kBea01` | `write_volume_structure()` を呼ぶ | Standard Identifier "BEA01" |
| TU-71-77 | `kTea01` | `write_volume_structure()` を呼ぶ | Standard Identifier "TEA01" |
| TU-71-78 | 127 バイトの `volume_set_identifier` を持つ PVD | 書き出す | `kInvalidOption` |
| TU-71-79 | 128 バイトで dstring でない `volume_set_identifier` を持つ PVD | 書き出す | `kInvalidOption` |
| TU-71-80 | Descriptor Version が 0 の File Identifier Descriptor | 書き出して読み戻す | Descriptor Version が 3 |
| TU-71-81 | Descriptor Version が 0 の Space Bitmap Descriptor | 書き出して読み戻す | Descriptor Version が 3 |
| TU-71-82 | partition を 65 個持つ LVID | 書き出す | `kInvalidOption` |
| TU-71-83 | Type 0 の Partition Map を持つ LVD | 書き出す | `kInvalidOption` |
| TU-71-84 | Sparable の識別子の Type 2 の Partition Map を持つ LVD | 書き出す | `kInvalidOption` |
| TU-71-85 | Root Directory ICB が (0, 0) の File Set Descriptor | 書き出す | `kInvalidOption` |
| TU-71-86 | ICB が (0, 0) の File Identifier Descriptor | 書き出す | `kInvalidOption` |
| TU-71-87 | 削除のビットを持つ File Identifier Descriptor | 書き出す | `kInvalidOption` |
| TU-71-88 | `short_ad` の合計が Information Length より小さい File Entry | 書き出す | `kInvalidOption` |
| TU-71-89 | `long_ad` の合計が Information Length より小さい File Entry | 書き出す | `kInvalidOption` |
| TU-71-90 | `short_ad` の合計が Information Length より大きい File Entry | 書き出して読み戻す | Information Length が一致する |
| TU-71-91 | Extent Type が 3 の `short_ad` を持つ File Entry | 書き出す | `kInvalidOption` |
| TU-71-92 | Logical Blocks Recorded が 0 でない埋め込みの File Entry | 書き出す | `kInvalidOption` |
| TU-71-93 | 名前が空で親でない File Identifier Descriptor | 書き出す | `kInvalidOption` |

## compute_disc_layout()

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-72-01 | 1 層の BD-R（12,219,392 ブロック） | `compute_disc_layout()` を呼ぶ | メタデータの範囲 25,600、ファイルデータの範囲 549,888、Partition の長さ 12,218,816、Access Type 0、UDF Revision 2.60 |
| TU-72-02 | 1 層の BD-R | `compute_disc_layout()` を呼ぶ | Metadata File 25,312、Mirror 25,344、最初の領域 25,376 から 32 ブロック、Metadata Bitmap なし |
| TU-72-03 | 1 層の BD-R | `compute_disc_layout()` を呼ぶ | `track_splits` が 25,600、549,888、C − 288 |
| TU-72-04 | 1 層の BD-RE（11,826,176 ブロック） | `compute_disc_layout()` を呼ぶ | `space_bitmap_blocks` 736、Metadata File 736、Bitmap 737、その Space Bitmap Descriptor 768、最初の領域 25,312 から 512 ブロック、Mirror は L − 32 |
| TU-72-05 | 1 層の BD-RE | `compute_disc_layout()` を呼ぶ | `track_splits` が空、Access Type 4、UDF Revision 2.50 |
| TU-72-10 | 550,241 ブロック | `compute_disc_layout()` を呼ぶ | `kInvalidOption` |
| TU-72-11 | 2^32 ブロック | `compute_disc_layout()` を呼ぶ | `kInvalidOption` |
| TU-72-12 | BD-ROM | `compute_disc_layout()` を呼ぶ | `kInvalidOption` |
| TU-72-13 | 550,240 ブロックの BD-RE | `compute_disc_layout()` を呼ぶ | 成功する |
| TU-72-14 | 550,208 ブロックの BD-RE | `compute_disc_layout()` を呼ぶ | `kInvalidOption` |
| TU-72-15 | 550,240 ブロックの BD-RE | `data_start_block_of()` を呼ぶ | 549,600 を返す |
| TU-72-16 | 1,024 ブロックの BD-RE | `data_start_block_of()` を呼ぶ | 0 を返す（配置を計算できない） |

## make_format_identity() / make_volume_set_identifier() / build_format_regions()

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-73-01 | 日時 12345678h、乱数がすべて ABh | `make_volume_set_identifier()` を呼ぶ | 128 バイトの dstring で、`12345678abababab`、`rurifs`、乱数 16 バイトの 16 進 |
| TU-73-02 | なし | `make_format_identity()` を 2 回呼ぶ | 乱数が異なる |
| TU-73-03 | なし | `make_format_identity()` を呼ぶ | Timestamp が UTC で、月が 1〜12 |
| TU-73-04 | BD-R | `build_format_regions()` を呼ぶ | 末尾、先頭、メタデータの順で、先頭と最後の領域が同期する |
| TU-73-05 | BD-RE | `build_format_regions()` を呼ぶ | 先頭のゼロ、Partition の中、末尾、ボリューム構造、Volume Recognition Sequence の順で、最初と最後の領域が同期する |
| TU-73-06 | BD-R | 組み立てた PVD を読む | Implementation Identifier が `*rurifs` で、Suffix が 4、5 |
| TU-73-07 | BD-RE | 組み立てた Partition Descriptor を読む | Access Type 4、Partition Header Descriptor が Unallocated Space Bitmap を指す |
| TU-73-08 | BD-RE | 組み立てた Unallocated Space Bitmap を読む | 管理領域と Metadata File の最初の領域と最後の 32 ブロックが割り当て済みで、それ以外が空き |
| TU-73-09 | BD-RE | 組み立てた Metadata Bitmap を読む | 512 ビットで、先頭の 2 ビットだけが使用中 |
| TU-73-10 | BD-R | 組み立てた USD を読む | extent が 0 個 |
| TU-73-11 | BD-RE | 組み立てた USD を読む | Partition の外の 7 個の extent |
| TU-73-12 | 70,000,000 ブロックの BD-RE | `build_format_regions()` を呼ぶ | `kInvalidOption`（ビットマップが `kMaxBitmapBytes` を超える） |
| TU-73-13 | BD-R | 組み立てた LVID を読む | Close、Free Space Table が 2 つとも FFFFFFFFh |
| TU-73-14 | BD-RE | 組み立てた LVID を読む | 空きが割り当て済みを除いた大きさと 510、ディレクトリ数 1 |
| TU-73-15 | BD-R | 組み立てた Metadata Mirror File の Extended File Entry を読む | File Type 251、`short_ad` が Metadata File の最初の領域を指す |
| TU-73-16 | BD-RE | 組み立てた Metadata Mirror File の Extended File Entry を読む | File Type 251、`short_ad` が Metadata File の最初の領域を指す |
| TU-73-17 | BD-RE | 組み立てた Metadata Bitmap File の Extended File Entry を読む | File Type 252、`short_ad` が Space Bitmap Descriptor を指し、Information Length 88 |
| TU-73-18 | 存在しない乱数のファイル | `make_format_identity()` を呼ぶ | `kDeviceIo` |
| TU-73-19 | 20 バイトに満たない乱数のファイル | `make_format_identity()` を呼ぶ | `kDeviceIo` |
| TU-73-20 | BD-R | 組み立てた LVID を読む | Minimum UDF Read Revision 2.50、Minimum / Maximum UDF Write Revision 2.60 |
| TU-73-21 | BD-RE | 組み立てた Metadata File・Mirror・Metadata Bitmap File の Extended File Entry を読む | File Link Count がすべて 0 |
| TU-73-22 | BD-R | 組み立てたルートの Extended File Entry を読む | File Link Count が 1 |
| TU-73-23 | 日時 12345678h の BD-R | 組み立てた LVD と File Set Descriptor を読む | Logical Volume Identifier がどちらも `RURIFS_12345678` |
| TU-73-24 | BD-R | 組み立てた AVDP を読む | Tag Serial Number が 0 |
| TU-73-25 | 日時 12345678h の BD-R | 組み立てた IUVD を読む | Logical Volume Identifier が `RURIFS_12345678` |
| TU-73-26 | BD-RE | 組み立てた LVID を読む | Minimum UDF Read Revision 2.50、Minimum / Maximum UDF Write Revision 2.50 |
| TU-73-27 | 識別鍵 0xCD… の BD-RE | 組み立てた Metadata File と Mirror の Extended File Entry を読む | どちらの Extended Attributes 欄にもその識別鍵 |
| TU-73-28 | 0 から 35 の 36 バイトの乱数のファイル | `make_format_identity()` | ボリューム集合識別子の乱数が先頭の 20 バイト、識別鍵が続く 16 バイト |
| TU-73-29 | BD-R | 組み立てたルートの Extended File Entry を読む | Permissions 欄が 7CA5h |

## LogicalFormatter

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-74-01 | 物理フォーマットした BD-R | `format()` の後にボリュームとツリーを読む | ルートは子を持たず、失敗の記録が無い |
| TU-74-02 | 物理フォーマットした BD-RE | `format()` の後にボリュームとツリーを読む | ルートは子を持たず、失敗の記録が無い |
| TU-74-03 | 物理フォーマットした BD-R | `format()` の後にトラックを読む | NWA が Track 1 は 288、Track 2 は先頭 + 96、Track 3 は先頭で、Track 4 は閉じている |
| TU-74-04 | 論理フォーマット済みの BD-RE | `format()` の後にボリュームとツリーを読む | ルートは子を持たず、失敗の記録が無い |
| TU-74-05 | LBA 0 の WRITE(12) が失敗する BD-R | `format()` の後にボリュームを読む | `format()` が失敗し、ボリュームを読めない |
| TU-74-06 | 2 回目の LBA 0 の WRITE(12) が失敗する BD-RE | `format()` の後にボリュームを読む | `format()` が失敗し、ボリュームを読めない |
| TU-74-07 | RESERVE TRACK が失敗するデバイス | `format()` を呼ぶ | 失敗を返す |
| TU-74-08 | READ CAPACITY が失敗するデバイス | `format()` を呼ぶ | 失敗を返す |
| TU-74-09 | SYNCHRONIZE CACHE が失敗するデバイス | `format()` を呼ぶ | 失敗を返す |
| TU-74-11 | イメージファイルの BD-R | `format()` の後に開き直す | ボリュームを読め、Track 2 の NWA が残っている |
| TU-74-12 | READ CAPACITY が 70,000,000 ブロックを返す BD-RE | `format()` を呼ぶ | `kInvalidOption` で、何も記録しない |
| TU-74-13 | LBA 128 の WRITE(12) が失敗する BD-R（Track 1 の途中） | `format()` の後にツリーを読む | `format()` が失敗し、ツリーを読めない |
| TU-74-14 | メタデータの範囲の先頭の WRITE(12) が失敗する BD-R | `format()` の後にツリーを読む | `format()` が失敗し、ツリーを読めない |
| TU-74-15 | 1 コマンドの上限が 60 ブロックのドライブ | `format()` を呼ぶ | すべての WRITE(12) の転送長が 32 の倍数 |
| TU-74-16 | 1 コマンドの上限が 16 ブロックのドライブ | `format()` を呼ぶ | `kUnsupportedDevice` で、何も記録しない |
| TU-74-17 | 1 コマンドの上限が 32 ブロックで、Track 2 の最後のクラスタの WRITE(12) が失敗する BD-R | `format()` の後にツリーを読む | `format()` が失敗し、ツリーを読めない |
| TU-74-18 | 最初の SYNCHRONIZE CACHE が失敗する BD-R | `format()` の後にツリーを読む | `format()` が失敗し、ツリーを読めない |
| TU-74-19 | 物理フォーマットした BD-R | `format()` の後にボリュームを読む | `has_unknown_free_space()` が真 |
| TU-74-20 | 総ブロック数が 550,208 の BD-RE | `format()` を呼ぶ | `kInvalidOption` で、何も記録しない |
| TU-74-21 | 最初の WRITE(12) が失われ、次のコマンドが Deferred Error を返す BD-RE | `format()` を呼ぶ | `kDeviceIo` |

## VolumeProbe

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-17-110 | READ(10) の転送量が 0 のデバイス | `probe()` を呼ぶ | `kDeviceIo` |
| TU-17-111 | Partition Descriptor の Access Type を 4 にし、Partition Header に Unallocated Space Bitmap だけを持つイメージ | `probe()` を呼ぶ | 各 `PartitionEntry` の `access_type` が 4、`has_unallocated_space_bitmap` が真、`has_unallocated_space_table` が偽 |
| TU-17-112 | Partition Header に Unallocated Space Table を持つイメージ | `probe()` を呼ぶ | 各 `PartitionEntry` の `has_unallocated_space_table` が真 |
| TU-17-113 | `with_space_bitmaps()` で Unallocated Space Bitmap を置いたイメージ | `probe()` を呼ぶ | Physical Partition の `PartitionEntry` の `unallocated_space_bitmap_block` が、Partition Header の Unallocated Space Bitmap の位置 |
| TU-17-01 | 標準的なイメージ（VRS + AVDP@256 + VDS） | `probe()` を呼ぶ | `VolumeLayout` が返り、`ParseFailureLog` が空 |
| TU-17-02 | VRS に `CD001` を含むイメージ（UDF Bridge） | `probe()` を呼ぶ | `CD001` を読み飛ばして `NSR03` を発見する |
| TU-17-03 | `BOOT2` / `CDW02` を含むイメージ | `probe()` を呼ぶ | 受理して走査を継続し、INFO ログに記録する |
| TU-17-04 | VRS の `NSR03` の手前に未知の識別子を含むイメージ | ログを記録する `Logger` で `probe()` を呼ぶ | 読み飛ばして成功し、未知の識別子・`NSR03`・`TEA01` を記録し、未知の識別子を示す INFO の行がある |
| TU-17-05 | `TEA01` で終わるイメージ | `probe()` を呼ぶ | `TEA01` を記録して走査を終える |
| TU-17-06 | `NSR02` のイメージ | `probe()` を呼ぶ | ECMA-167 2nd として受理される |
| TU-17-07 | VRS が存在しないイメージ | `probe()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-17-08 | AVDP が 256 のみにあるイメージ | `probe()` を呼ぶ | 256 で発見し、`anchors` の先頭が 256 になる |
| TU-17-09 | AVDP が N-256 のみにあるイメージ | `probe()` を呼ぶ | N-256 で発見する |
| TU-17-10 | AVDP が N のみにあるイメージ | `probe()` を呼ぶ | N で発見する |
| TU-17-11 | AVDP が 3 箇所すべてにあるイメージ | `probe()` を呼ぶ | 256 を主とし、3 箇所すべてを記録する |
| TU-17-12 | AVDP がどこにもないイメージ | `probe()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-17-13 | 256 の AVDP が CRC 破損したイメージ | `probe()` を呼ぶ | N-256 の AVDP で成功し、`ParseFailureLog` が空（他の候補で AVDP が見つかったため、解析できなかった候補を記録しない） |
| TU-17-14 | Main VDS が破損したイメージ | `probe()` を呼ぶ | Reserve VDS へフォールバックして成功し、失敗を記録する |
| TU-17-15 | Main / Reserve VDS がともに破損したイメージ | `probe()` を呼ぶ | `kUnsupportedFormat` を返し、失敗を記録する |
| TU-17-16 | VDS に未知 Tag Id の descriptor を含むイメージ | `probe()` を呼ぶ | 記録して走査を継続し、他の descriptor は解釈される |
| TU-17-17 | Type 1 Partition Map (Type 1) のイメージ | `probe()` を呼ぶ | `PartitionEntry::kind == kPhysical` |
| TU-17-18 | Sparable Partition Map (`*UDF Sparable Partition`) のイメージ | `probe()` を呼ぶ | 成功し、`kSparable` の partition が 1 件記録される（非対応の判定は `classify_format()` が行う。A-24） |
| TU-17-19 | Metadata Partition Map のイメージ | `probe()` を呼ぶ | `kMetadata` として記録される |
| TU-17-20 | Virtual Partition Map (`*UDF Virtual Partition`) のイメージ | `probe()` を呼ぶ | 成功し、`kVirtual` の partition が 1 件記録される（非対応の判定は `classify_format()` が行う。A-7） |
| TU-17-21 | 未知の Type 2 Partition Map のイメージ | `probe()` を呼ぶ | `kUnsupported` として列挙し、走査は継続する |
| TU-17-22 | PD が存在しないイメージ | `probe()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-17-23 | LVD が存在しないイメージ | `probe()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-17-24 | LVID を持つイメージ | `probe()` を呼ぶ | `integrity` にファイル数・ディレクトリ数が入る |
| TU-17-25 | LVID を持たないイメージ | `probe()` を呼ぶ | `integrity` が `std::nullopt` で成功する |
| TU-17-26 | 読み出しエラーを注入したデバイス（VRS 領域） | `probe()` を呼ぶ | `kDeviceIo` を返す |
| TU-17-27 | 読み出しエラーを注入したデバイス（VDS 領域） | `probe()` を呼ぶ | 記録して予備へフォールバックする |
| TU-17-28 | 末尾にだけ AVDP を持つイメージ | 総ブロック数を与えて `probe()` を呼ぶ | 総ブロック数が AVDP の候補 (N) の算出に使われる |
| TU-17-29 | 257 ブロック未満の媒体（AVDP は N のみ） | `probe()` を呼ぶ | ボリューム外の候補 (256 / N-256) を読まずに飛ばし、N で発見する |
| TU-17-30 | AVDP の候補 256 に読み出しエラーを注入したイメージ | `probe()` を呼ぶ | 記録して探索を継続し、N の AVDP で成功する |
| TU-17-31 | AVDP の候補が AVDP 以外の descriptor を持つイメージ | `probe()` を呼ぶ | 256 の AVDP で成功し、`ParseFailureLog` が空 |
| TU-17-32 | LVID の LBA に読み出しエラーを注入したイメージ | `probe()` を呼ぶ | 記録したうえで成功し、`integrity` が `std::nullopt` になる |
| TU-17-33 | LVID が CRC 破損したイメージ | `probe()` を呼ぶ | 記録したうえで成功し、`integrity` が `std::nullopt` になる |
| TU-17-34 | Integrity Sequence Extent が LVID 以外を指すイメージ | `probe()` を呼ぶ | 記録したうえで成功し、`integrity` が `std::nullopt` になる |
| TU-17-36 | ログレベルが `kError` のロガー | `BOOT2` を含むイメージで `probe()` を呼ぶ | INFO ログを出さずに成功する |
| TU-17-37 | `PartitionMapKind` の全列挙値 | `to_string()` を呼ぶ | 各列挙値に対応する ASCII 文字列を返す |
| TU-17-38 | 範囲外の値を `PartitionMapKind` へキャスト | `to_string()` を呼ぶ | 既定の文字列 `unsupported` を返す |
| TU-17-39 | AVDP が指す VDS の長さが descriptor の並びより短いイメージ | `probe()` を呼ぶ | 範囲の終わりで走査を打ち切り、そこまでの descriptor で成功する |
| TU-17-40 | Partition Map が VDS にない Partition Number を指すイメージ | `probe()` を呼ぶ | `kUnsupportedFormat` を返す（`no partition descriptor for the partition map`） |
| TU-17-41 | READ CAPACITY(10) が必ず失敗するデバイス | `probe()` を呼ぶ | 成功する（READ CAPACITY(10) を発行しない。発行は `identify_media` に一本化した） |
| TU-17-50 | 下敷きの Type 1 Partition Map と Metadata Partition Map（全欄を指定）を持つイメージ | `probe()` を呼ぶ | `metadata_payload` に値があり、Metadata/Metadata Mirror/Metadata Bitmap の各 ICB・Allocation Unit Size・Alignment Unit Size・Duplicate Metadata Flag が入力どおりになる |
| TU-17-51 | Metadata Bitmap File Location が `0xFFFFFFFF`（省略）の Metadata Partition Map を持つイメージ | `probe()` を呼ぶ | `metadata_payload->metadata_bitmap_file_icb` が `std::nullopt` になる |
| TU-17-52 | Metadata Partition Map を下敷きの Type 1 Partition Map より**前**に記録したイメージ | `probe()` を呼ぶ | 記録順に依らず下敷きを引けて `metadata_payload` に値が入り、各 ICB の Partition Reference Number が下敷きの Partition Reference Number 1 になる |
| TU-17-55 | Disc Status が空の `MediaInfo` | セッション 1 を指定して `probe()` を呼ぶ / 検査を渡して `probe()` を呼ぶ | どちらも READ(10) を 1 本も発行せずに `kUnsupportedFormat` を返す |
| TU-17-56 | 2 つのクローズドセッションを持つ SRM-POW のデバイス（各セッションの S+16 に VRS、S+256 に AVDP） | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | 最後のセッションを読み、`session` がセッション 2、`anchors` の先頭が S+256、`volume_recognition` の先頭が S+16 になる |
| TU-17-57 | 同上で、最後のセッションに VRS も AVDP も無いデバイス | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | 1 つ前のセッションへさかのぼり、セッション 1 のボリュームを返す。飛ばしたセッション 2 の失敗が `kSkipped` で 1 件記録される |
| TU-17-58 | 最後のクローズドセッションが N−256 と N（N はセッションの最終 LBA）にだけ AVDP を持つデバイス | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | そのセッションを読み、`anchors` が N−256 と N の順になる |
| TU-17-59 | セッション 1 がクローズ、最後のセッション 2 がオープンのデバイス（どちらのセッションにも読めるボリュームを置く） | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | クローズドセッションのセッション 1 を読む |
| TU-17-60 | セッションが 1 つだけで、それがオープンのデバイス（S+256 に AVDP） | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | オープンセッションを読み、`anchors` が S+256 だけになる |
| TU-17-61 | 同上で、AVDP が S+512 にだけあるデバイス | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | S+512 の AVDP を使う |
| TU-17-62 | 同上で、AVDP が S+256 と S+512 の両方にあるデバイス | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | `anchors` が S+256 だけになり、S+512 を記録しない |
| TU-17-63 | オープンセッションだけを持ち、セッションの中に記録が無いデバイス（S+16 と S+256 に読み出しエラーを注入） | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | 記録済み範囲の外を読まずに失敗し、注入したエラーが記録されない |
| TU-17-64 | 2 つのクローズドセッションを持つデバイス | セッション 1 を指定して `probe()` を呼ぶ | セッション 1 のボリュームを返す |
| TU-17-65 | セッション 1 がクローズ、セッション 2 がオープンのデバイス | セッション 2 を指定して `probe()` を呼ぶ | オープンのセッション 2 のボリュームを返す |
| TU-17-66 | 2 つのセッションを持つデバイス | セッション 3 を指定して `probe()` を呼ぶ | READ(10) を発行せずに `kNotFound` を返す |
| TU-17-67 | セッションの一覧を持たない媒体（BD-RE）の標準的なイメージ | セッション 1 を指定して `probe()` を呼ぶ / セッション 2 を指定して呼ぶ | 前者は今の探し方で成功し `session` が `std::nullopt`、後者は `kNotFound` を返す |
| TU-17-68 | 最後のクローズドセッションが READ CAPACITY の最終 LBA より後ろにあるデバイス | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | 総ブロック数で候補を捨てず、そのセッションを読む |
| TU-17-69 | 257 ブロック未満のクローズドセッション（AVDP は N のみ）と、その後ろに VRS だけを持ち AVDP の無いクローズドセッションを持ち、小さいセッションの S+256 と N−256 が前後のセッションの記録済み範囲に入るデバイス（S+256 と N−256 に読み出しエラーを注入） | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | 後ろのセッションからさかのぼり、小さいセッションの外の候補（S+256・N−256）を読まずに飛ばして N で発見する。注入したエラーは記録されない |
| TU-17-70 | クローズドセッションで、VRS が S+16 から記録済み範囲の終わりをまたいで続くデバイス（範囲の外の VRS の位置に読み出しエラーを注入） | そのセッションを指定して `probe()` を呼ぶ | 記録済み範囲の終わりで VRS の走査を止め（範囲の外を読まない）、`kUnsupportedFormat` を返す |
| TU-17-71 | オープンセッションだけを持ち、VRS までが記録済みで S+256 と S+512 が記録済み範囲の外にあるデバイス（S+256 と S+512 に読み出しエラーを注入） | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | AVDP の候補を読まずに `kUnsupportedFormat` を返し、注入したエラーが記録されない |
| TU-17-72 | 2 つのクローズドセッションを持つデバイスと、セッション 2 のボリュームを拒む検査 | 検査を渡して `probe()` を呼ぶ | セッション 1 のボリュームを返す。セッション 2 について検査の `Error` の `code`・`kSkipped`・`detail` にセッション番号を含む記録が 1 件残り、WARNING が出る |
| TU-17-73 | 同上のデバイスと、どのボリュームも受け入れる検査 | 検査を渡して `probe()` を呼ぶ | セッション 2 のボリュームを返し、検査は 1 回だけ呼ばれ、記録は残らない |
| TU-17-74 | 同上のデバイスと、どのボリュームも拒む検査 | 検査を渡して `probe()` を呼ぶ | 最後の候補のセッション 1 のボリュームを返し、検査はセッション 2 の 1 回だけ呼ばれる |
| TU-17-75 | セッションの一覧を持たない媒体の標準的なイメージと、どのボリュームも拒む検査 | 検査を渡して `probe()` を呼ぶ | ボリュームを返し、検査は呼ばれない |
| TU-17-76 | TU-17-72 と同じデバイスと検査で、ログの水準が WARNING を出さない | 検査を渡して `probe()` を呼ぶ | セッション 1 のボリュームを返し、飛ばした記録は残り、ログは出ない |
| TU-17-77 | TU-17-33 と同じ（LVID の CRC を壊したイメージ） | ログを記録する `Logger` でセッション 1 を指定して `probe()` を呼ぶ | 成功し `integrity` が `std::nullopt`、WARNING の行が 1 行ある |
| TU-17-78 | TU-17-77 と同じイメージで、ログの水準が WARNING を出さない | セッション 1 を指定して `probe()` を呼ぶ | 成功し、LVID の記録は残り、WARNING の行は無い |
| TU-17-79 | TU-17-14 と同じ（Main VDS の PVD の CRC を壊したイメージ） | ログを記録する `Logger` でセッション 1 を指定して `probe()` を呼ぶ | Reserve VDS へ切り替えて成功し、VDS を読めなかったことを示す WARNING の行が `VolumeDescriptorSequence` の記録と同じ数ある |
| TU-17-80 | TU-17-79 と同じイメージで、ログの水準が WARNING を出さない | セッション 1 を指定して `probe()` を呼ぶ | 成功し、VDS の記録は残り、WARNING の行は無い |
| TU-17-81 | 標準的なイメージ | ログを記録する `Logger` でセッション 1 を指定して `probe()` を呼ぶ | 成功し、WARNING の行が無い |
| TU-17-82 | TU-17-27 と同じ（Main VDS の先頭に読み出しエラーを注入） | ログを記録する `Logger` でセッション 1 を指定して `probe()` を呼ぶ | Reserve VDS へ切り替えて成功し、VDS を読めなかったことを示す WARNING の行が `VolumeDescriptorSequence` の記録と同じ数ある |
| TU-17-83 | Main VDS の Partition Descriptor の CRC を壊したイメージ（Reserve VDS は健全） | ログを記録する `Logger` でセッション 1 を指定して `probe()` を呼ぶ | Reserve VDS へ切り替えて成功し、`partitions` が 2 件、VDS を読めなかったことを示す WARNING の行が `VolumeDescriptorSequence` の記録と同じ数ある |
| TU-17-84 | 2 つのクローズドセッションを持つデバイスで、セッション 2 の S+16 に読み出しエラーを注入 | どのボリュームも受け入れる検査を渡して `probe()` を呼ぶ | セッション 1 のボリュームを返し、セッション 2 について `kDeviceIo`・`kSkipped` の記録が残る |
| TU-17-85 | どの候補にも AVDP が無く、候補の 1 つにだけ CRC の壊れた AVDP を置いたイメージ | セッション 1 を指定して `probe()` を呼ぶ | `kUnsupportedFormat` を返し、`ParseFailureLog` に `kBadTagCrc` の記録が残る |
| TU-17-86 | TU-17-13 と同じイメージで、ログの水準が DEBUG | ログを記録する `Logger` で `probe()` を呼ぶ | 成功し、解析できなかった 256 の候補を示す DEBUG の行が 1 つある |
| TU-17-87 | VRS の `NSR03` の手前に全ゼロのセクタを挟んだイメージ | `probe()` を呼ぶ | 成功し、`NSR03`・`TEA01` を記録し、全ゼロのセクタの LBA は記録しない |
| TU-17-88 | VRS を持たないイメージ | `probe()` を呼ぶ | `kUnsupportedFormat` を返し、この呼び出しで発行した READ(10) が基準 + 16 〜 基準 + 255 の 240 回である |
| TU-17-89 | 2 つのクローズドセッションを持つデバイスで、セッション 2 に VRS が無い | セッション 2 を指定して `probe()` を呼ぶ | `kUnsupportedFormat` を返し、この呼び出しで発行した READ(10) が S+16 〜 S+255 の 240 回である |
| TU-17-90 | `TEA01` を置かないイメージ | `probe()` を呼ぶ | 成功し、基準 + 32 の Main VDS の descriptor が既知でない識別子として記録され、その識別子の表示できないバイトは `\xNN` で表される。基準 + 256 以降の LBA は記録しない |
| TU-17-91 | 2 つ目のセッションが 257 ブロック未満で、N にだけ AVDP を持ち VRS を持たず、その後ろのセッションの S+16 に VRS があるデバイス | 2 つ目のセッションを指定して `probe()` を呼ぶ | `kUnsupportedFormat` を返し、この呼び出しで発行した READ(10) が S+16 〜 N の範囲の回数（184 回）である |
| TU-17-92 | VRS を持ち AVDP を持たないイメージ | `probe()` を呼んだ後に `last_attempt()` を呼ぶ | `probe()` は失敗し、`last_attempt()` は VRS の並びを持ち、段階は VRS だけが読めたことを示す |
| TU-17-93 | 標準的なイメージ | `probe()` を呼んだ後に `last_attempt()` を呼ぶ | `probe()` は成功し、`last_attempt()` の段階は VRS・AVDP・VDS・Partition Map のすべてが読めたことを示す |
| TU-17-94 | ブランクの媒体（Disc Status が空） | `probe()` を呼んだ後に `last_attempt()` を呼ぶ | `probe()` は失敗し、`last_attempt()` は段階がどれも読めていないことを示す |
| TU-17-95 | 媒体の種類が `kDvd` の `MediaInfo` と標準的なイメージ | セッション 1 を指定して `probe()` を呼ぶ / 検査を渡して `probe()` を呼ぶ | どちらも READ(10) を 1 本も発行せずに `kUnsupportedFormat` を返し、`detail` が `not a Blu-ray disc` |
| TU-17-96 | Free Space Table の値が FFFFFFFFh の Physical Partition | `has_unknown_free_space()` を呼ぶ | 真 |
| TU-17-97 | Free Space Table の値が FFFFFFFFh の partition が Metadata Partition だけ | `has_unknown_free_space()` を呼ぶ | 偽 |
| TU-17-98 | Free Space Table の値がどれも既知の partition | `has_unknown_free_space()` を呼ぶ | 偽 |
| TU-17-99 | Partition Descriptor が 2 つで、低い LBA に overwritable、高い LBA に read-only があり、範囲が重ならない。Metadata Partition Map は overwritable を指し、read-only を指す Partition Map がある | `find_read_only_partition()` を呼ぶ | read-only を指す Partition Map の Partition Reference Number を返す |
| TU-17-100 | 同上で、read-only を低い LBA に置き、先に記録する | 同上 | 同上 |
| TU-17-101 | Partition Descriptor が 1 つ | 同上 | `std::nullopt` |
| TU-17-102 | Partition Number の違う Partition Descriptor が 3 つ | 同上 | `std::nullopt` |
| TU-17-103 | TU-17-99 の 2 つに加え、overwritable と同じ Partition Number の Partition Descriptor がもう 1 つ記録されている | 同上 | read-only を指す Partition Map の Partition Reference Number を返す |
| TU-17-104 | 2 つとも overwritable | 同上 | `std::nullopt` |
| TU-17-105 | 2 つとも read-only | 同上 | `std::nullopt` |
| TU-17-106 | TU-17-99 で 2 つの範囲が重なる | 同上 | `std::nullopt` |
| TU-17-107 | TU-17-99 で Metadata Partition Map が read-only を指す | 同上 | `std::nullopt` |
| TU-17-108 | TU-17-99 で read-only を指す Partition Map が無い | 同上 | `std::nullopt` |
| TU-17-109 | 2 つ目の Partition Descriptor を read-only で置いた既定のイメージ | `probe()` を呼ぶ | Metadata Partition の `metadata_payload` の `read_only_partition` が、2 つ目の Partition Descriptor を指す Partition Map の Partition Reference Number（2）になる |
| TU-17-114 | 既定のイメージ（LVID の Implementation Use の Implementation Identifier が `*rurifs test`） | `probe()` を呼ぶ | `integrity->location` が LVID を置いた LBA で、`integrity->implementation_id` の識別子が `*rurifs test` |

> **TU-17-35 を削除した。**`probe()` が READ CAPACITY(10) を発行しなくなり、
> 「READ CAPACITY に失敗する」という状態が `VolumeProbe` の側に存在しなくなった。
> 同じ検証は TU-25-04（`identify_media` が `kDeviceIo` を返す）が受け持つ。
> **番号 TU-17-35 は欠番とし、再利用しない。**
>
> **番号 TU-17-42〜49 / TU-17-53 / TU-17-54 は欠番とし、再利用しない。**`VolumeProbe` が
> Sparing Table を読む処理を削除した（A-24）。
>
> **TU-17-37 / TU-17-38 から `MediaType` と `DiscStatus` を外した。**両列挙は
> `device/media_info.hpp` へ移したため、`to_string()` の検証は TU-24-18 / TU-24-19 が受け持つ。

## PartitionMapper / MetadataPartition

第一段階（構築時、I/O なし）では `kPhysical` のみを解決する。
`kMetadata` は第二段階の `resolve_metadata()` を呼ぶまで未解決のエラーになる
（TU-34-01〜TU-34-07）。

第二段階の `resolve_metadata()` は Metadata File の ICB を読み、その Allocation Descriptor の
列を物理 LBA 済みの範囲一覧へ解決して `MetadataPartition` を構築する
（TU-34-08〜TU-34-17）。Metadata File 側が解決できなかった場合、Duplicate
Metadata Flag によらず Metadata Mirror File 側の範囲一覧を主系として採用する。どちらを採ったかは構築時に決まるため、`MetadataPartition`
は 1 本の範囲一覧だけを保持する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-34-01 | `kPhysical` partition 1 件を持つ `PartitionMapper` | partition 内の論理アドレスで `to_physical()` を呼ぶ | `starting_location + logical_block_number` が返る |
| TU-34-02 | `kSparable` partition 1 件を持つ `PartitionMapper` | partition 内の論理アドレスで `to_physical()` を呼ぶ | `kUnsupportedFormat` エラーが返る（Sparable Partition は非サポート。A-24） |
| TU-34-03 | Partition Reference Number 0 のみを持つ `PartitionMapper` | Partition Reference Number 1 の論理アドレスで `to_physical()` を呼ぶ | エラーが返る |
| TU-34-04 | 長さ N ブロックの partition を持つ `PartitionMapper` | Logical Block Number N（範囲外）で `to_physical()` を呼ぶ | エラーが返る |
| TU-34-05 | `kVirtual` partition を持つ `PartitionMapper` | 当該 partition の論理アドレスで `to_physical()` を呼ぶ | `kUnsupportedFormat` エラーが返る |
| TU-34-06 | `kMetadata` partition を持つ `PartitionMapper`（`resolve_metadata()` 未呼び出し） | 当該 partition の論理アドレスで `to_physical()` を呼ぶ | `kUnsupportedFormat` エラーが返る |
| TU-34-07 | 複数 partition を渡して構築した `PartitionMapper` | `entries()` を呼ぶ | 構築時に渡した partition 一覧がそのまま返る |
| TU-34-08 | 健全な Metadata File を持つ `kMetadata` partition | `resolve_metadata()` 後に Metadata Partition の Logical Block Number 0 と 1 で `to_physical()` を呼ぶ | Metadata File のエクステントに対応する連続した物理 LBA が返る |
| TU-34-09 | Tag Checksum を破壊した Metadata File、健全な Metadata Mirror File、Duplicate Metadata Flag = 1 | `resolve_metadata()` を呼ぶ | 成功し、以降の `to_physical()` が Mirror File のエクステントを返す。`ParseFailureLog` に `FailureAction::kContinued` で 1 件記録される |
| TU-34-10 | 同上だが Duplicate Metadata Flag = 0 | `resolve_metadata()` を呼ぶ | 成功し、以降の `to_physical()` が Mirror File のエクステントを返す（Flag によらず Mirror File を使う） |
| TU-34-11 | Metadata File と Metadata Mirror File の双方の Tag Checksum を破壊、Duplicate Metadata Flag = 1 | `resolve_metadata()` を呼ぶ | Metadata File 側の元エラー（`kBadTagChecksum`）が返る |
| TU-34-12 | Metadata File ICB の位置に File Entry 以外の descriptor（AED）を置き、Metadata Mirror File の ICB の位置には何も記録しないイメージ | `resolve_metadata()` を呼ぶ | `kUnknownDescriptor` エラーが返る |
| TU-34-13 | `kMetadata` partition を持たない `PartitionMapper` | `resolve_metadata()` を呼ぶ | 何もせず成功し、Physical Partition の変換は従来どおり動く |
| TU-34-14 | `kMetadata` partition だが `metadata_payload` が `std::nullopt` | `resolve_metadata()` を呼ぶ | `kUnsupportedFormat` エラーが返る |
| TU-34-15 | 2 ブロック分の Metadata File | `resolve_metadata()` 後に Logical Block Number 2（範囲外）で `to_physical()` を呼ぶ | `kCorruptExtentList` エラーが返る |
| TU-34-16 | 2 件目のエクステントが未記録（type=1）の Metadata File | `resolve_metadata()` 後に当該ブロックで `to_physical()` を呼ぶ | `kCorruptExtentList` エラーが返る |
| TU-34-17 | AED への継続(type=3)が Metadata Partition 自身を指す Metadata File | `resolve_metadata()` を呼び、続けて `resolve_physical()` を Metadata Partition に対して呼ぶ | 継続位置は未解決として打ち切られ（自己参照は成立しない）、`resolve_physical()` は解決後も `kUnsupportedFormat` を返す |
| TU-34-18 | Partition Reference Number 0 のみを持つ `PartitionMapper` | Partition Reference Number 7 で `resolve_physical()` を呼ぶ | `kCorruptExtentList` エラーが返る（Metadata Partition の解決中に呼ばれる経路） |
| TU-34-19 | 列挙にない partition 種別（99）を持つ `PartitionEntry` | `to_physical()` を呼ぶ | `kUnsupportedFormat` エラーが返る（`switch` を抜けた先で失敗として扱う） |
| TU-34-20 | 存在しない Partition Reference Number を指す `metadata_file_icb` と `metadata_mirror_file_icb` | `resolve_metadata()` を呼ぶ | `kCorruptExtentList` エラーが返る |
| TU-34-21 | READ(10) をすべて MEDIUM ERROR で失敗させるデバイス | `resolve_metadata()` を呼ぶ | `kDeviceIo` エラーが返る |
| TU-34-22 | 記録済み終端（LBA 31）より後ろを指す `metadata_file_icb` と `metadata_mirror_file_icb` を持つ BD-R | `resolve_metadata()` を呼ぶ | `kCorruptExtentList` エラーが返る |
| TU-34-23 | Metadata File を Extended File Entry で記述したイメージ | `resolve_metadata()` 後に `to_physical()` を呼ぶ | File Entry の場合と同じ物理 LBA が返る（UDF 2.50 以降はどちらでもよい） |
| TU-34-24 | 存在しない Partition Reference Number を持つ long_ad のエクステントを含む Metadata File（Metadata Mirror File の ICB の位置には何も記録しない） | `resolve_metadata()` を呼ぶ | `kCorruptExtentList` エラーが返る（途中まで解決できた分も返さない） |
| TU-34-25 | 先頭の範囲が `file_offset = 2048` から始まる `MetadataPartition`（先頭が欠けた範囲一覧） | Logical Block Number 0 で `to_physical()` を呼ぶ | `kCorruptExtentList` エラーが返る |
| TU-34-26 | `kUnsupported` partition を持つ `PartitionMapper` | 当該 partition の論理アドレスで `to_physical()` を呼ぶ | `kUnsupportedFormat` エラーが返る |
| TU-34-27 | 2 件目のエクステントが未記録（type=1）で、1 件目の長さが論理ブロックの整数倍でない Metadata File | `resolve_metadata()` 後に `metadata_extents()` を呼ぶ | 記録済みの 1 件目だけを、長さを論理ブロック単位へ切り上げた物理範囲で返す |
| TU-34-28 | `kMetadata` partition を持たない / `resolve_metadata()` 前の `PartitionMapper` | `metadata_extents()` を呼ぶ | 空を返す |
| TU-34-29 | TU-34-09 と同じ（Metadata File が壊れ、Mirror File は健全） | ログを記録する `Logger` で `resolve_metadata()` を呼ぶ | WARNING の行が 1 行あり、Mirror File へ切り替えたことを示す |
| TU-34-30 | TU-34-08 と同じ（健全な Metadata File） | ログを記録する `Logger` で `resolve_metadata()` を呼ぶ | WARNING の行が無い |
| TU-34-31 | TU-34-09 と同じで、ログの水準が WARNING を出さない | `resolve_metadata()` を呼ぶ | 成功して Mirror File を使い、切り替えの記録は残り、ログは出ない |
| TU-34-32 | `kMetadata` partition を持たない `PartitionMapper` | `metadata_base_partition()` を呼ぶ | `std::nullopt` を返す |
| TU-34-33 | `kMetadata` partition だが `metadata_payload` が `std::nullopt` | `metadata_base_partition()` を呼ぶ | `std::nullopt` を返す |
| TU-34-34 | `metadata_file_icb` の Partition Reference Number が、どの partition の Partition Reference Number とも違う値（5）の `kMetadata` partition | `metadata_base_partition()` を呼ぶ | 5 を返す |
| TU-34-35 | `kMetadata` partition を持たない `PartitionMapper` | `metadata_read_only_partition()` を呼ぶ | `std::nullopt` を返す |
| TU-34-36 | `metadata_payload` の `read_only_partition` が 2 の `kMetadata` partition | `metadata_read_only_partition()` を呼ぶ | 2 を返す |
| TU-34-37 | 健全な Metadata File を持つイメージ | Metadata File の ICB の位置で `resolve_file_runs()` を呼ぶ | 区間が 1 つで、ファイル内の位置が 0、物理 LBA が Metadata File のエクステントの先頭 |
| TU-34-38 | TU-34-08 と同じ（健全な Metadata File） | `resolve_metadata()` の後に `is_using_mirror()` を呼ぶ | `false` |
| TU-34-39 | TU-34-09 と同じ（Metadata File が壊れ、Mirror File は健全） | 同上 | `true` |
| TU-34-40 | 2 つの離れた領域に分かれた Metadata File | 境目をまたぐ範囲で `physical_extents()` を呼ぶ | 境目で分かれた 2 つの物理範囲を、論理アドレスの順に返す |
| TU-34-41 | `kPhysical` partition | 複数ブロックの範囲で `physical_extents()` を呼ぶ | 1 つの物理範囲を返す |
| TU-34-42 | `kPhysical` partition | 終わりが partition の大きさを超える範囲で `physical_extents()` を呼ぶ | `kCorruptExtentList` を返す |
| TU-34-43 | Metadata Partition を解決し、`ReferenceFilter` を付けたもの | Metadata Partition のブロックを`to_physical()`で変換する | そのブロックが候補から除かれる |
| TU-34-44 | `kPhysical` partition。`ReferenceFilter` を付けたもの | `resolve_physical()`で変換する | そのブロックが候補から除かれる |
| TU-34-45 | 同上 | 3 ブロックの範囲で`mark_referenced()`を呼ぶ | 3 ブロックが候補から除かれる |
| TU-34-46 | 同上 | `ReferenceFilter`を外してから`resolve_physical()`で変換する | 候補が変わらない |

## AllocationDescriptorReader

`resolve()` は ICB (File Entry / Extended File Entry) 自体を読まない。呼び出し側
(`DirectoryTreeBuilder`、フェーズ4) が読み終えた後の `IcbEntry` を渡す。
`AllocationDescriptorReader` が読むのは Allocation Extent Descriptor (AED)
連鎖の継続ブロックのみである。打ち切りは `Resolved::truncated` で表し、
`Result` のエラーにはしない。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-35-01 | short_ad 1 件（Recorded） | `resolve()` を呼ぶ | 対応する `FileExtent` 1 件が返り、`truncated == false` |
| TU-35-02 | long_ad 1 件（Partition Reference Number を明示） | `resolve()` を呼ぶ | `FileExtent.location.partition_reference_number` が long_ad の値と一致する |
| TU-35-03 | short_ad 3 件（type=0/1/2 をそれぞれ 1 件ずつ） | `resolve()` を呼ぶ | `ExtentKind::kRecorded`/`kNotRecorded`/`kNotAllocated` にそれぞれ対応する |
| TU-35-04 | `icb_flags` の下位 3bit が 2（extended_ad、非サポート） | `resolve()` を呼ぶ | `truncated == true`、`ParseFailureLog` に 1 件記録される |
| TU-35-05 | 末尾に short_ad の 8 バイトに満たない残りバイトを持つAllocation Descriptor の列 | `resolve()` を呼ぶ | 手前までのエクステントは解決され、`truncated == true` |
| TU-35-06 | short_ad 1 件 + AED への継続(type=3) 1 件。AED 内に short_ad 1 件を持つ | `resolve()` を呼ぶ | 継続元・継続先の両方のエクステントが 1 つの `FileExtent` 列として解決される |
| TU-35-07 | 長さが 2048 バイトを超える継続(type=3)エントリ | `resolve()` を呼ぶ | 読み出しを行わず `truncated == true` になる |
| TU-35-08 | AED が別の AED へ継続し、`Limits::max_chain_length == 1` | `resolve()` を呼ぶ | 連鎖長上限超過で `truncated == true` |
| TU-35-09 | AED が自分自身へ継続する | `resolve()` を呼ぶ | `truncated == true`、記録された `ParseFailure.error` が `kIcbCycleDetected` |
| TU-35-10 | 存在しない Partition Reference Number を持つ継続(type=3)エントリ | `resolve()` を呼ぶ | `PartitionMapper::to_physical()` の失敗により `truncated == true` |
| TU-35-11 | 継続先 AED の読み出しで MEDIUM ERROR を返し続けるデバイス | `resolve()` を呼ぶ | `truncated == true` |
| TU-35-12 | Tag Checksum を破壊した AED | `resolve()` を呼ぶ | タグ検証失敗により `truncated == true` |
| TU-35-13 | short_ad 2 件、`Limits::max_extents_per_file == 1` | `resolve()` を呼ぶ | 1 件目のみ解決され `truncated == true` |
| TU-35-14 | 先頭（非最終）エクステントの長さが 2048 の倍数でない short_ad 列 | `resolve()` を呼ぶ | `truncated == false`。`ParseFailureLog` に `FailureAction::kContinued` の警告が記録される |
| TU-35-15 | 解決後の合計バイト長と異なる `information_length` を持つ `IcbEntry` | `resolve()` を呼ぶ | `truncated == false`。`ParseFailureLog` に `FailureAction::kContinued` の警告が記録される |
| TU-35-16 | 空のAllocation Descriptor の列 | `resolve()` を呼ぶ | エクステント 0 件、`truncated == false`、`covered_length == 0` |
| TU-35-17 | 記録済み終端（LBA 31）より後ろの LBA 40 を指す継続(type=3)エントリ | `resolve()` を呼ぶ | `truncated == true`、`FailureAction::kTruncated` が記録される |
| TU-35-18 | 継続先に AED 以外の descriptor（File Entry）を置いたイメージ | `resolve()` を呼ぶ | `truncated == true`、記録された `error` が `kUnknownDescriptor` |
| TU-35-19 | 打ち切りと警告の双方が起きるAllocation Descriptor の列。Logger のレベルを `kError` にし、パスは空文字列 | `resolve()` を呼ぶ | ログへは出さずに `ParseFailureLog` へ 2 件記録され、どちらも `path` を持たない |
| TU-35-20 | 打ち切りが起きるAllocation Descriptor の列。Logger は既定（WARNING 有効）、パスは空文字列 | `resolve()` を呼ぶ | WARNING を出力し（本文のパスは `(unknown)`）、記録側の `path` は値を持たない |
| TU-35-21 | Partition Reference Number 1 の ICB の long_ad 1 件が Partition Reference Number 0 を指す | `resolve()` を呼ぶ | エクステントの Partition Reference Number が 0 になる |
| TU-35-22 | `information_length` 6。長さ 6 の short_ad（種別 0）の後ろに、長さ 1 MiB の short_ad（種別 1） | `resolve()` を呼ぶ | `ParseFailureLog` に記録が無い |
| TU-35-23 | `information_length` 2148。長さ 2048 と 100 の short_ad（種別 0）の後ろに、長さ 2048 の short_ad（種別 1） | `resolve()` を呼ぶ | `ParseFailureLog` に記録が無い |
| TU-35-24 | `information_length` 0。長さ 1 MiB の short_ad（種別 1）だけ | `resolve()` を呼ぶ | `ParseFailureLog` に記録が無い |
| TU-35-25 | `information_length` 2048。長さ 2048 の short_ad（種別 0）の後ろに、長さ 2048 の short_ad（種別 0） | `resolve()` を呼ぶ | 長さの和が Information Length と合わない記録が 1 件ある |
| TU-35-26 | TU-35-22 | `resolve()` を呼ぶ | 本体のエクステントの長さが 2048、ファイル後部のエクステントのファイル内の位置が 2048、`covered_length` が 2048 + 1 MiB |
| TU-35-27 | `information_length` 2048。長さ 2048 の short_ad（種別 0）の後ろに、長さ 0 の short_ad（種別 0） | `resolve()` を呼ぶ | `ParseFailureLog` に記録が無い |
| TU-35-28 | `ReferenceFilter` を付けた`PartitionMapper`。種別 0 と種別 1 の short_ad | `resolve()` を呼ぶ | どちらの範囲も候補から除かれる（長さはブロック単位に切り上げる） |
| TU-35-29 | 同上。種別 2 の short_ad | `resolve()` を呼ぶ | 候補が変わらない |

## DirectoryTreeBuilder

`build()` は File Set Descriptor を起点にディレクトリ階層を再構築する。
子孫の破損は木の構築を止めず、当該の枝を除外・打ち切りしたうえで
`ParseFailureLog` へ積む。`build()` 自体が失敗するのは、File Set Descriptor
またはルートディレクトリの ICB が読めない場合に限る（TU-36-15〜TU-36-18）。

試験イメージは partition の開始 LBA を 0 以外（8）に置く。partition 内の Logical Block Number と
物理 LBA が一致すると、`PartitionMapper` を経由しない誤った変換をテストが
見逃すためである。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-36-01 | ルート直下にディレクトリ 1 件とファイル 1 件を持つイメージ | `build()` を呼ぶ | ルートの ino が `kRootIno`、種別が `kDirectory`、子が 2 件。`ParseFailureLog` は空 |
| TU-36-02 | 親 FID と Deleted ビットが立つ FID をルートに含むイメージ | `build()` を呼ぶ | どちらも子として現れない |
| TU-36-03 | 名前の昇順と記録順が異なるイメージ | `build()` を呼ぶ | `children()` が名前のバイト列昇順に整列している |
| TU-36-04 | uid / gid / File Link Count / Information Length / 隠しビット / Permissions を設定した通常ファイル | `build()` を呼ぶ | `InodeAttr` に同じ値が入り、`mode` が種別ビット付きの `st_mode` になり、`blocks` は 512 バイト単位、`content()` が `std::vector<FileExtent>`、`covered_length()` が Information Length と一致する |
| TU-36-05 | FID 列を immediate allocation で置いたディレクトリ（`icb_flags` の下位 3bit = 3） | `build()` を呼ぶ | embedded data から子が読み出される |
| TU-36-06 | 実体を immediate allocation で置き、Stream Directory ICB が非ゼロの Extended File Entry | `build()` を呼ぶ | `content()` が `EmbeddedData`、`has_named_streams()` が真、Creation Time が値を持つ |
| TU-36-07 | 同一 ICB を指す FID 2 件（名前だけが異なる） | `build()` を呼ぶ | 2 件の子が同じ ino を持ち、その ino のノードが 1 件だけ存在する |
| TU-36-08 | ルート自身を指すディレクトリ FID | `build()` を呼ぶ | 当該の枝が切られ、`ParseFailure.error` が `kIcbCycleDetected` |
| TU-36-09 | 未記録ブロックを指す FID | `build()` を呼ぶ | 当該の子だけが除外され、`FailureAction::kExcluded` と `path` が記録される |
| TU-36-10 | 存在しない Partition Reference Number を指す FID | `build()` を呼ぶ | 当該の子が除外され、`FailureAction::kExcluded` が記録される |
| TU-36-11 | Tag Checksum を破壊した FID を 2 件目に持つディレクトリ | `build()` を呼ぶ | 1 件目までが子になり、`FailureAction::kTruncated` が記録される（ルートの `path` は値を持たない） |
| TU-36-12 | 内容が 2 エクステントにまたがるディレクトリ | `build()` を呼ぶ | 両方のエクステントの FID が子として現れる |
| TU-36-13 | File Type が 1（Unallocated Space Entry）の ICB を指す FID | `build()` を呼ぶ | その子を木に入れず、`kUnsupportedFileType`・`kExcluded` の解析失敗を記録し、WARNING を出す |
| TU-36-14 | File Type が 6 / 7 / 9 / 10 / 12 の ICB をそれぞれ指す FID | `build()` を呼ぶ | `kBlockDevice` / `kCharDevice` / `kFifo` / `kSocket` / `kSymlink` に対応する |
| TU-36-15 | 存在しない Partition Reference Number を持つ `VolumeLayout::file_set_location` | `build()` を呼ぶ | `Result` が失敗を返す |
| TU-36-16 | 未記録ブロックを指す `file_set_location` | `build()` を呼ぶ | `Result` が失敗を返す |
| TU-36-17 | File Set Descriptor 以外の descriptor（ルートの File Entry）を指す `file_set_location` | `build()` を呼ぶ | `kUnknownDescriptor` エラーが返る |
| TU-36-18 | ルートディレクトリ ICB が未記録ブロックを指す File Set Descriptor | `build()` を呼ぶ | `Result` が失敗し、`ParseFailureLog` に記録が残る |
| TU-36-19 | 1026 段にネストしたディレクトリ（各段の FID を immediate allocation で置く） | `build()` を呼ぶ | 深さ 1024 までは辿れ、その先は打ち切られて `kIcbCycleDetected` が記録される |
| TU-36-20 | 同じ AED ブロックを継続先に持つ通常ファイル 2 件 | `build()` を呼ぶ | 両方とも AED の先まで解決される（`DirectoryTreeBuilder` の訪問済みディレクトリ集合と `AllocationDescriptorReader` の訪問済み AED ブロック集合は対象が重ならず、後者は `resolve()` ごとに独立している） |
| TU-36-21 | 未記録ブロックを指す FID。Logger のレベルを `kError` にする | `build()` を呼ぶ | ログへは出さずに `ParseFailureLog` へ記録される（記録と表示は目的が異なる） |
| TU-36-22 | 子の ICB ブロックの読み出しに MEDIUM ERROR を注入したイメージ | `build()` を呼ぶ | 当該の子だけが除外され、`kDeviceIo` が記録される |
| TU-36-23 | 記録済み終端より後ろの ICB を指す FID を持つ BD-R | `build()` を呼ぶ | 当該の子だけが除外され、記録が残る |
| TU-36-24 | 未記録(type=1)・長さ 0・実体ありの 3 本のエクステントを持つディレクトリ | `build()` を呼ぶ | 前 2 本を読み飛ばし、3 本目の FID から子を組み立てる |
| TU-36-25 | 存在しない Partition Reference Number を持つ long_ad のエクステントを持つディレクトリ | `build()` を呼ぶ | そこで読み出しを打ち切り、子が 1 件も現れない。`FileEntry`・`kTruncated` の記録が残る |
| TU-36-26 | ディレクトリのエクステントの読み出しに MEDIUM ERROR を注入したイメージ | `build()` を呼ぶ | 読み出しを打ち切り、`kDeviceIo` が記録される |
| TU-36-27 | 記録済み終端より後ろを指すディレクトリのエクステント | `build()` を呼ぶ | 読み出しを打ち切り、`FileEntry`・`kTruncated` の記録が残る |
| TU-36-28 | FID が並ぶ位置に AED を置いたディレクトリ | `build()` を呼ぶ | タグ検証は通るが FID ではないため列挙を打ち切り、`kUnknownDescriptor` が記録される |
| TU-36-29 | 4 バイト境界へ切り上げる前の長さで尽きるディレクトリ（FID 1 件） | `build()` を呼ぶ | 次の FID の位置がデータの外へ出るため打ち切り、`kTruncatedDescriptor` が記録される |
| TU-36-30 | File Entry でも Extended File Entry でもない descriptor（AED）を指す FID | `build()` を呼ぶ | 当該の子が除外され、`kUnknownDescriptor` が記録される |
| TU-36-31 | 種別 0（Recorded）と種別 2（Not Allocated）のエクステントを 1 本ずつ持つ通常ファイル | `build()` を呼ぶ | `blocks` は Recorded の分（2048 バイト = 4 ブロック）だけを数える |
| TU-36-32 | Stream Directory ICB が「Logical Block Number 0・Partition Reference Number 0」の EFE と、「Logical Block Number 0・Partition Reference Number 1」の EFE | `build()` を呼ぶ | 前者は `has_named_streams()` が偽、後者は真になる（長さ 0 の判定は双方の欄を見る） |
| TU-36-33 | Permissions が 0 のディレクトリ | `build()` を呼ぶ | `mode` が `S_IFDIR` だけになる（許可ビットは立たない） |
| TU-36-34 | File Type 6 で Device Specification EA を Extended Attributes Space に持つ ICB | `build()` を呼ぶ | `rdev` が major / minor から組み立てられ、`mode` の種別ビットが `S_IFBLK` になる |
| TU-36-35 | File Type 7 で Device Specification EA を Extended Attributes Space に持つ ICB | `build()` を呼ぶ | `rdev` が組み立てられ、種別ビットが `S_IFCHR` になる |
| TU-36-36 | File Type 6 で Device Specification EA を持たない ICB | `build()` を呼ぶ | `rdev` が 0 のまま子として現れ、WARNING が残る |
| TU-36-37 | File Type 5（通常ファイル）に Device Specification EA を Extended Attributes Space に持つ ICB | `build()` を呼ぶ | EA を無視して `rdev` が 0 になる |
| TU-36-38 | File Entry（Extended でない）の Extended Attributes Space に File Times EA を置き、生成日時を入れる | `build()` を呼ぶ | `times.create` が File Times EA の値になる |
| TU-36-39 | File Entry で File Times EA を持たない | `build()` を呼ぶ | `times.create` が Attribute Time と一致する |
| TU-36-40 | Extended File Entry の Extended Attributes Space に File Times EA を置き、Creation Time と異なる値を入れる | `build()` を呼ぶ | `times.create` が EFE の Creation Time になる（File Times EA は無視する） |
| TU-36-41 | Attribute Length が 4 の倍数でない EA を Extended Attributes Space に持つ File Entry | `build()` を呼ぶ | 子として現れ、`ParseFailureLog` に `ExtendedAttribute` の失敗が残る |
| TU-36-42 | Tag Checksum を破壊した EAHD を Extended Attributes Space に持つ File Entry | `build()` を呼ぶ | 子として現れ、EAHD の後ろの属性はそのまま読める（EAHD の中身を使わないため） |
| TU-36-43 | Extended Attribute ICB 側にだけ Device Specification EA を置いた File Type 6 の ICB | `build()` を呼ぶ | `rdev` が EA ICB 側の属性から組み立てられる |
| TU-36-44 | Device Specification 以外の EA だけを持つ File Type 6 の ICB | `build()` を呼ぶ | `rdev` が 0 のままで、装置番号が無いことを記録する |
| TU-36-45 | major / minor に足りない Device Specification EA を持つ File Type 6 の ICB | `build()` を呼ぶ | `rdev` が 0 のままで、装置番号が無いことを記録する |
| TU-36-46 | File Time Existence のビット 0 が立たない File Times EA を持つ ICB | `build()` を呼ぶ | 生成日時が Attribute Time と同じ値になり、記録は残らない |
| TU-36-47 | 可変部が File Time Existence に足りない File Times EA を持つ ICB | `build()` を呼ぶ | 生成日時が Attribute Time と同じ値になり、`kTruncatedDescriptor` を記録する |
| TU-36-48 | File Type 12 で Path Component 列を immediate allocation で置いた ICB | `build()` を呼ぶ | その節点の `content()` が `SymlinkTarget` になり、復元したパスと一致する |
| TU-36-49 | File Type 12 で Path Component 列をエクステントに置いた ICB | `build()` を呼ぶ | その節点の `content()` が `SymlinkTarget` になり、復元したパスと一致する |
| TU-36-50 | File Type 12 で Component Type 1 を含む Path Component 列 | `build()` を呼ぶ | その節点は木に残るが `content()` が `SymlinkTarget` にならず、`kUnsupportedPathComponent` を記録する |
| TU-36-51 | File Type 12 でエクステントの読み出しに MEDIUM ERROR を注入 | `build()` を呼ぶ | その節点は木に残るが `content()` が `SymlinkTarget` にならず、`FailureAction::kTruncated` を記録する |
| TU-36-52 | File Type 12 で長さ 0 の Path Component 列 | `build()` を呼ぶ | その節点の `content()` が `SymlinkTarget` になり、target が空文字列になる |
| TU-36-53 | 削除済み・CS0 圧縮 ID が 254 の FID の直後に、通常の FID が続くディレクトリ | `build()` を呼ぶ | 削除済みエントリは子に現れず、後続の通常エントリは子として現れる（圧縮 ID 254/255 の FID がディレクトリ走査全体を打ち切らないことの確認） |
| TU-36-54 | 名前を復号できない（CS0 圧縮 ID が 99 の）FID の直後に、通常の FID が続くディレクトリ | `build()` を呼ぶ | 当該エントリは子に現れず `FailureAction::kExcluded` が記録され、後続の通常エントリは子として現れる（タグが検証できる限り、名前の復号失敗 1 件がディレクトリ全体を打ち切らないことの確認） |
| TU-36-55 | 削除ビットが立っていない・CS0 圧縮 ID が 254 の FID | `build()` を呼ぶ | 子に現れず、`FailureAction::kExcluded` が記録される（規格上 254/255 は削除ビットが1のFIDにしか現れないため、削除ビットが0のときは名前が表現できないものとして扱う） |
| TU-36-56 | 名前に `/` を含む FID（CS0 圧縮 ID 8 で正常に復号できる） | `build()` を呼ぶ | 子に現れず、`FailureAction::kExcluded` が記録される |
| TU-36-57 | 名前に NUL を含む FID（CS0 圧縮 ID 8 で正常に復号できる） | `build()` を呼ぶ | 子に現れず、`FailureAction::kExcluded` が記録される |
| TU-36-58 | Type 1 で範囲外の TimeZone（1441 分）をすべての日時に持つ File Entry | `build()` を呼ぶ | 各日時が記録された時刻をそのまま UTC とした値になり、`kInvalidTimestamp`・`FailureAction::kContinued` の記録が 1 件だけ残る。`detail` に範囲外だった日時の種類と TimeZone の値が入る |
| TU-36-59 | 日時の TimeZone は範囲内で、File Times Extended Attribute の生成日時だけが範囲外（−1441 分）の File Entry | `build()` を呼ぶ | 生成日時が記録された時刻をそのまま UTC とした値になり、`kInvalidTimestamp` の記録が 1 件残る |
| TU-36-60 | Type 1・TimeZone +540 分の日時を持つ Extended File Entry | `build()` を呼ぶ | アクセス・更新・属性変更・生成日時がいずれも記録された時刻の 9 時間前の UTC になり、`ParseFailureLog` は空 |
| TU-36-61 | Type 1 で範囲外の TimeZone（1441 分）をすべての日時に持つ Extended File Entry | `build()` を呼ぶ | 記録が 1 件だけ残り、`detail` に生成日時（`creation (time zone=1441)`）を含む 4 つの日時が入る |
| TU-36-62 | 月 13 の更新日時を持つ File Entry | `build()` を呼ぶ | 更新日時が翌年 1 月の値になって無効の印が付き、他の日時には印が付かない。`kInvalidTimestamp`・`kContinued` の記録が 1 件残り、`detail` に日時の種類と元の欄の値が入る |
| TU-36-63 | 範囲外の TimeZone と範囲外の欄を両方持つ File Entry | `build()` を呼ぶ | 記録は 1 件だけで、`detail` に両方が入る |
| TU-36-64 | Attribute Time の月が 13 で、File Times Extended Attribute を持たない File Entry | `build()` を呼ぶ | 生成日時が Attribute Time の値になり、属性変更日時と生成日時の両方に無効の印が付く |
| TU-36-65 | Creation Time の月が 13 の Extended File Entry | `build()` を呼ぶ | 生成日時に無効の印が付き、他の日時には付かない |
| TU-36-66 | Metadata Partition の中に File Set Descriptor・ルートディレクトリ・File Entry 40 件を置いたイメージ。上限が Metadata File より大きい | `resolve_metadata()` 後に `build()` を呼ぶ | 40 件すべてを木に載せ、`build()` が発行する READ は Metadata File をまとめて読む分だけで、File Entry の数に比例しない |
| TU-36-67 | 同上のイメージ。上限が Metadata File より小さい（2 チャンク） | `resolve_metadata()` 後に `build()` を呼ぶ | 40 件すべてを木に載せ、`build()` が発行する READ は File Entry の数より少ない |
| TU-36-68 | ルートの 2 つのディレクトリ FID（`a`・`b`）が同じディレクトリの ICB を指す（UDF が禁じるディレクトリのハードリンク） | `build()` を呼ぶ | ルートの子は先に辿った `a` だけになり、`b` について `kIcbCycleDetected`・`kExcluded` の解析失敗が 1 件記録される |
| TU-36-69 | 各段のディレクトリが次の段のディレクトリを `a`・`b` の 2 つの名前で指す段が 40 段続く | `build()` を呼ぶ | どのディレクトリも子は 1 つで、解析失敗は 40 件記録される |
| TU-36-70 | 標準的なイメージ | `read_tree_start()` を呼ぶ | File Set Descriptor の内容（ルートの ICB の位置）を返す |
| TU-36-71 | 同上で、ルートディレクトリの File Entry の Tag Checksum を壊したイメージ | 同上 | 解析の失敗（`kBadTagChecksum`）を返す |
| TU-36-72 | File Set Descriptor のルートの ICB が File Set Descriptor 自身を指すイメージ | 同上 | `kUnknownDescriptor` を返す |
| TU-36-73 | File Set Descriptor のルートの ICB の Partition Reference Number が Partition Map に無いイメージ | 同上 | partition mapping の失敗を返す |
| TU-36-74 | File Set Descriptor を持たないイメージ | 同上 | File Set Descriptor の読み出しの失敗を返す |
| TU-36-75 | File Type が 249（Real-Time ファイル）で、Short Allocation Descriptor を 1 つ持つ ICB を指す FID | `build()` を呼ぶ | 子の種別が `kRegular`、`st_mode` の種別ビットが `S_IFREG` になり、エクステントが Allocation Descriptor どおりになる |
| TU-36-76 | ルートの ICB の File Type が 1（Unallocated Space Entry）のイメージ | `build()` を呼ぶ | `Error` を返し、`kUnsupportedFileType`・`kExcluded` の解析失敗を 1 件記録する |
| TU-36-77 | 同上 | `read_tree_start()` を呼ぶ | `kUnsupportedFileType` を返す |
| TU-36-78 | ルート直下にディレクトリ 1 件とファイル 1 件を持ち、そのディレクトリの下にファイル 1 件を持つイメージ | 同じイメージに対して、同じ `DirectoryTreeBuilder` で `build()` を 2 回呼ぶ（再マウントに当たる） | 2 つのツリーで、同じパスの節点が同じ ino を持つ |
| TU-36-79 | Metadata Partition の中の通常ファイルの File Entry が、中身を short_ad で書いているイメージ | `build()` を呼ぶ | ファイルは木に残り、大きさは Information Length のままで、エクステントが無く、読み出せる長さが 0 になる。`kCorruptExtentList`・`kTruncated` の解析失敗が記録される |
| TU-36-80 | Metadata Partition の中のシンボリックリンクの File Entry が、リンク先を short_ad で書いているイメージ | `build()` を呼ぶ | シンボリックリンクは木に残り、大きさは Information Length のままで、内容が空の埋め込みデータになり、読み出せる長さが 0 になる。`kCorruptExtentList`・`kTruncated` の解析失敗が記録される |
| TU-36-81 | Metadata Partition の中の通常ファイルの File Entry が、中身を Metadata Partition を指す記録済みの long_ad で書いているイメージ | `build()` を呼ぶ | ファイルは木に残り、大きさは Information Length のままで、エクステントが無く、読み出せる長さが 0 になる。`kCorruptExtentList`・`kTruncated` の解析失敗が記録される |
| TU-36-82 | 同じく、Metadata Partition を指す未記録のエクステントの long_ad で書いているイメージ | `build()` を呼ぶ | TU-36-81 と同じ |
| TU-36-83 | 同じく、Metadata Partition を指す未割当のエクステントの long_ad で書いているイメージ | `build()` を呼ぶ | TU-36-81 と同じ |
| TU-36-84 | Metadata Partition の中の通常ファイルの File Entry が、ICB Flags の下位 3 ビットが 0 で Allocation Descriptor を持たず、Information Length が 0 のイメージ | `build()` を呼ぶ | `kCorruptExtentList`・`kTruncated` の解析失敗が記録される |
| TU-36-85 | Metadata Partition の中の通常ファイルの File Entry が、中身を Metadata Partition が参照する partition を指す記録済みの long_ad で書いているイメージ | `build()` を呼ぶ | エクステントが 1 つ残り、読み出せる長さが Information Length になり、解析失敗が記録されない |
| TU-36-86 | Metadata Partition の中の通常ファイルの File Entry が、中身を、中身を置いてよい read-only の partition を指す記録済みの long_ad で書いているイメージ | `build()` を呼ぶ | エクステントが 1 つ残り、読み出せる長さが Information Length になり、解析失敗が記録されない |
| TU-36-87 | TU-36-86 と同じ partition を指すが、ボリュームが特別な構成に当たらない（中身を置いてよい read-only の partition が無い）イメージ | `build()` を呼ぶ | ファイルは木に残り、エクステントが無く、読み出せる長さが 0 になる。`kCorruptExtentList`・`kTruncated` の解析失敗が記録される |
| TU-36-88 | `DescriptorWriter` で書き出した File Set Descriptor、ルートの Extended File Entry（親を指す File Identifier Descriptor を埋め込む） | `build()` を呼ぶ | ルートは子を持たず、失敗の記録が無い |
| TU-36-89 | FSD の Domain Flags に Soft Write-Protect を立てたイメージ | `read_file_set()` を呼ぶ | `domain_id` の Identifier が `*OSTA UDF Compliant` で、Identifier Suffix の Domain Flags に Soft Write-Protect が立っている |
| TU-36-90 | `with_space_bitmaps()` を指定したイメージ | `build()` の後に `read_free_space()` を呼ぶ | 値があり、失敗の記録が無い |
| TU-36-91 | 10 バイトの embedded data を持つ通常のファイル | `build()` を呼ぶ | `blocks` が 1（中身の長さの分） |
| TU-36-92 | 内容が、チャンクの大きさを超える 1 つのエクステントにあるディレクトリ | `build()` を呼ぶ | すべての名前が子として現れ、`ParseFailureLog` は空 |
| TU-36-93 | TU-36-92 で、エクステントの途中から後ろが記録済み範囲の外にあるもの | `build()` を呼ぶ | 子が 1 件も現れず、`kCorruptExtentList`・`kTruncated` の記録が残る |
| TU-36-94 | Metadata File が 2 つの離れた領域に分かれ、内容の 1 つのエクステントがその境目をまたぐディレクトリ | `build()` を呼ぶ | すべての名前が子として現れ、`ParseFailureLog` は空 |
| TU-36-95 | ルートの 2 つの名前（`a`・`b`）が同じディレクトリを指す | `build()` を呼ぶ | `second_names()` がルートの `b` だけ |
| TU-36-96 | ルートの下のディレクトリの中の名前が、そのディレクトリの祖先を指す | `build()` を呼ぶ | その名前だけが `second_names()` に入り、`kIcbCycleDetected` の解析失敗が 1 件記録される |
| TU-36-97 | TU-36-95 の後に、ディレクトリを指す 2 つ目の名前の無いボリュームを読む | 同じ `DirectoryTreeBuilder` で `build()` を呼ぶ | `second_names()` は空 |
| TU-36-98 | Existence ビットの立つ FID が指すファイル | `build()` を呼ぶ | ノードの `is_hidden` が真 |
| TU-36-99 | Existence ビットの立たない FID が指すファイル | 同上 | 偽 |
| TU-36-100 | Existence ビットの立つ FID が指すディレクトリ | 同上 | 真 |
| TU-36-101 | 同じ ICB を指す FID 2 件で、先のものだけ Existence ビットが立つ | 同上 | 真 |
| TU-36-102 | 同じ ICB を指す FID 2 件で、後のものだけ Existence ビットが立つ | 同上 | 偽 |
| TU-36-103 | 標準的なイメージ | 同上 | ルートの `is_hidden` が偽 |


## DirectoryTreeBuilder（inode 番号と System Stream Directory）

対象は「DirectoryTreeBuilder」と同じクラスである。inode 番号と System Stream Directory の観点をここに分ける。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-82-01 | UniqueID 16 のファイル 1 件を持つイメージ | `build()` を呼ぶ | そのファイルの ino が 18 |
| TU-82-02 | ルートの File Entry の UniqueID が 99 のイメージ | `build()` を呼ぶ | ルートの ino が `kRootIno`、失敗の記録が無い |
| TU-82-03 | UniqueID がどちらも 16 の、別々の File Entry を持つファイル 2 件 | `build()` を呼ぶ | 2 件とも木に入り、ino が互いに違い、`kInvalidUniqueId`・`kContinued` の記録が 1 件 |
| TU-82-04 | UniqueID 0 のファイル 1 件 | `build()` を呼ぶ | 木に入り、ino に `kSubstituteBit` が立ち、`kInvalidUniqueId`・`kContinued` の記録が 1 件 |
| TU-82-05 | UniqueID `kSubstituteBit` のファイル 1 件 | `build()` を呼ぶ | 木に入り、ino に `kSubstituteBit` が立ち、`kInvalidUniqueId`・`kContinued` の記録が 1 件 |
| TU-82-06 | TU-82-03 のイメージに UniqueID 0 のファイルを足したもの | 別々の `ParseFailureLog` で `build()` を 2 回呼ぶ（再マウントに当たる） | 2 つのツリーで、同じ名前のファイルの ino が同じ |
| TU-82-07 | UniqueID 16 のファイル 1 件、LVID の Next UniqueID が 16 | `build()` を呼ぶ | `LogicalVolumeIntegrityDescriptor`・`kInvalidUniqueId`・`kContinued` の記録が 1 件 |
| TU-82-08 | UniqueID 16 のファイル 1 件、LVID の Next UniqueID が 17 | `build()` を呼ぶ | 失敗の記録が無い |
| TU-82-09 | UniqueID 16 のファイル 1 件、LVID を持たない `VolumeLayout` | `build()` を呼ぶ | 失敗の記録が無い |
| TU-82-10 | FID の UDF Unique ID が 0x12345678 のファイル 1 件 | `build()` を呼ぶ | 親の `DirEntry::unique_id` が 0x12345678 |
| TU-82-11 | ルート直下にファイル 1 件 | `build()` を呼ぶ | ルートとファイルの `Node::icb()` が、それぞれの File Entry の位置 |
| TU-82-12 | 同一 ICB を指す FID 2 件 | `build()` を呼ぶ | 失敗の記録が無い（UniqueID の重複としない） |
| TU-82-13 | FSD の System Stream Directory ICB が (0, 0) | `has_unique_id_mapping()` を呼ぶ | `false` を返し、失敗の記録が無い |
| TU-82-14 | System Stream Directory に、名前が `*UDF Unique ID Mapping Data` の FID がある | `has_unique_id_mapping()` を呼ぶ | `true` を返す |
| TU-82-15 | System Stream Directory に、別の名前の FID だけがある | `has_unique_id_mapping()` を呼ぶ | `false` を返し、失敗の記録が無い |
| TU-82-16 | System Stream Directory ICB の位置に File Entry でない descriptor がある | `has_unique_id_mapping()` を呼ぶ | `false` を返し、`SystemStreamDirectory`・`kUnknownDescriptor`・`kContinued` の記録が 1 件 |
| TU-82-17 | System Stream Directory の内容が、外のエクステントにあり、名前が `*UDF Unique ID Mapping Data` の FID を持つ | `has_unique_id_mapping()` を呼ぶ | `true` を返す |
| TU-82-18 | System Stream Directory の内容のエクステントが記録されていない | `has_unique_id_mapping()` を呼ぶ | `false` を返し、`SystemStreamDirectory`・`kContinued` の記録が 1 件 |
| TU-82-19 | System Stream Directory ICB の Partition Reference Number が存在しない | `has_unique_id_mapping()` を呼ぶ | `false` を返し、`SystemStreamDirectory`・`kContinued` の記録が 1 件 |
| TU-82-20 | System Stream Directory ICB のブロックの Descriptor Tag の Checksum が壊れている | `has_unique_id_mapping()` を呼ぶ | `false` を返し、`SystemStreamDirectory`・`kContinued` の記録が 1 件 |
| TU-82-21 | System Stream Directory の内容に、解析できない FID がある | `has_unique_id_mapping()` を呼ぶ | `false` を返し、`SystemStreamDirectory`・`kContinued` の記録が 1 件 |
| TU-82-22 | `file_set_location` が存在しない partition を指す `VolumeLayout` | `has_unique_id_mapping()` を呼ぶ | `false` を返し、`SystemStreamDirectory`・`kContinued` の記録が 1 件 |
| TU-82-23 | UniqueID 16 のファイル 1 件、LVID が Open で Implementation Identifier が `*rurifs`、Next UniqueID が 16 | `build()` を呼ぶ | 失敗の記録が無い |
| TU-82-24 | UniqueID 16 のファイル 1 件、LVID が Open で Implementation Identifier がほかの実装、Next UniqueID が 16 | `build()` を呼ぶ | `kInvalidUniqueId` の記録が 1 件 |

## TreeStartAcceptance（`tree_build_pipeline.cpp`）

TU-61。候補のセッションのボリュームから、ファイルツリーの起点（Metadata Partition・File Set Descriptor・
ルートディレクトリの File Entry）を読めるかを確かめる。`VolumeProbe::probe()` が前の候補へ移るかの判定に使う。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-61-01 | 解決できる Metadata Partition を持つ標準的なイメージ | `probe()` が返したボリュームで `accept()` を呼ぶ | 成功する |
| TU-61-02 | 同上で、Metadata File と Metadata Mirror File の両方の File Entry の Tag Checksum を壊したイメージ | 同上 | Metadata Partition を解決できない `Error`（`kBadTagChecksum`）を返す |
| TU-61-03 | 同上で、File Set Descriptor を持たないイメージ | 同上 | File Set Descriptor を読めない `Error` を返す |
| TU-61-04 | 同上で、ルートディレクトリの File Entry の Tag Checksum を壊したイメージ | 同上 | ルートを読めない `Error`（`kBadTagChecksum`）を返す |
| TU-61-05 | Metadata Partition を持たない（非対応形式の）イメージ | 同上 | 成功し、READ(10) を発行しない |
| TU-61-06 | 解決できる Metadata Partition を持つイメージと、1 コマンドの最大転送量が ECC ブロックに満たないドライブ | 同上 | 成功する（転送単位の失敗はセッションによらない） |

## TreeBuildPipeline（`tree_build_pipeline.cpp`）

TU-64。ツリーの構築に使う部品を組み立て、組み立てた `DirectoryTreeBuilder` を返す。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-64-01 | 解決できる Metadata Partition を持つ標準的なイメージ | `wire()` を呼び、返った `DirectoryTreeBuilder` で `build()` を呼ぶ | `DirectoryTreeBuilder` が返り、`build()` が成功する |
| TU-64-02 | 同上のイメージと、1 コマンドの最大転送量が ECC ブロックに満たないドライブ | `wire()` を呼ぶ | `TreeBuildFailure` が返り、`stage` が `kTransferUnit`、`error` が `kUnsupportedDevice` |
| TU-64-03 | Metadata File と Metadata Mirror File の両方の File Entry の Tag Checksum を壊したイメージ | `wire()` を呼ぶ | `TreeBuildFailure` が返り、`stage` が `kMetadataPartition`、`error` が `kBadTagChecksum` |
| TU-64-04 | 解決できる Metadata Partition を持つ標準的なイメージ | 同じ `TreeBuildPipeline` で `wire()` を 2 回呼び、2 回目に返った `DirectoryTreeBuilder` で `build()` を呼ぶ | 2 回目の `wire()` も 1 回目と同じ回数だけロックを取り（部品を組み立て直す）、`DirectoryTreeBuilder` が返り、`build()` が成功する |

## to_time_point / to_timestamp / has_out_of_range_timezone / has_out_of_range_fields（日時の変換と判定）

ディスク上の timestamp と UTC を基準にした時点を相互に変換する。
変換規則は `functional-design-udf-tree.md`「icb_reader」節が定める。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-57-01 | Type 1・TimeZone +540 分（`0x121C`）、2026-09-26 18:10:19 | `to_time_point()` を呼ぶ | UTC 2026-09-26 09:10:19 になる |
| TU-57-02 | Type 1・TimeZone −300 分 | 同上 | 記録された時刻の 5 時間後の UTC になる |
| TU-57-03 | Type 1・TimeZone −2047（指定なし） | 同上 | 記録された時刻をそのまま UTC とする |
| TU-57-04 | Type 0・TimeZone の欄に +540 分 | 同上 | TimeZone を使わず、記録された時刻をそのまま UTC とする |
| TU-57-05 | Type 2・TimeZone の欄に +540 分 | 同上 | TimeZone を使わず、記録された時刻をそのまま UTC とする |
| TU-57-06 | Type 1・TimeZone 1441 分 / −1441 分（範囲外） | 同上 | 記録された時刻をそのまま UTC とする |
| TU-57-07 | Type 1・TimeZone 1440 分 / −1440 分（範囲の端） | 同上 | 差を反映する（24 時間前 / 24 時間後の UTC になる） |
| TU-57-08 | 差を引くと日付が前日・翌日へ繰り越す日時（例: 2026-09-27 03:00 の +540 分、2026-09-26 22:00 の −300 分） | 同上 | 日付を繰り越した UTC になる |
| TU-57-09 | 秒未満の欄が 1 / 32 / 85（centiseconds / hundreds of microseconds / microseconds） | 同上 | 秒未満が 13285 マイクロ秒になる |
| TU-57-10 | 秒未満の 3 欄のいずれか 1 つが 100 | 同上 | 秒未満が 0 になる（3 欄それぞれについて確かめる） |
| TU-57-11 | Type 1・TimeZone 1441 分 / −1441 分 | `has_out_of_range_timezone()` を呼ぶ | `true` を返す |
| TU-57-12 | Type 1・TimeZone 1440 分 / −1440 分 / 0 / −2047 | 同上 | `false` を返す |
| TU-57-13 | Type 0 / Type 2・TimeZone の欄に 1441 分 | 同上 | `false` を返す（Type 1 以外は TimeZone を使わない） |
| TU-57-14 | 月 0 / 月 13 の日時（Type 1・TimeZone 0）。年 0 以下を含む（年 0・月 0、年 −401・月 3） | `to_time_point()` を呼ぶ | 月 0 は前年 12 月、月 13 は翌年 1 月の同じ日時になる。年 0 以下でも暦どおりの値になる |
| TU-57-15 | 日 32・時 24・分 60・秒 60 を含む日時 | 同上 | はみ出した分が上の単位へ繰り上がる（例: 1 月 32 日は 2 月 1 日、24:00:00 は翌日 00:00:00） |
| TU-57-16 | 年 −32768・月日時分秒 0・TimeZone +1440 の日時と、年 32767・月日時分秒 255・TimeZone −1440 の日時 | 同上 | 溢れずに値を返し、年 32767 の値が年 −32768 の値より大きい |
| TU-57-17 | 年 1 / 9999、月 1 / 12、日 1 / 31、時 23、分 59、秒 59 の日時 | `has_out_of_range_fields()` を呼ぶ | `false` を返す |
| TU-57-18 | 年 0 / 10000、月 0 / 13、日 0 / 32、時 24、分 60、秒 60 のいずれか 1 つだけが範囲外の日時 | 同上 | それぞれ `true` を返す |
| TU-57-19 | Type 2 で秒 60 の日時 / Type 2 で秒 61 の日時 | 同上 | 秒 60 は `false`、秒 61 は `true` を返す |
| TU-57-20 | 秒未満の欄だけが 100 以上の日時 | 同上 | `false` を返す（秒未満の欄は範囲の判定に含めない） |
| TU-57-21 | UTC の 2026-11-23 08:30:15.123456 | `to_timestamp(時点, 540)` | Type 1・TimeZone 540、2026-11-23 17:30:15、センチ秒 12・100 マイクロ秒 34・マイクロ秒 56 |
| TU-57-22 | UTC の 2026-01-01 02:00:00 | `to_timestamp(時点, -300)` | TimeZone が −300（12 ビットの 2 の補数）、2025-12-31 21:00:00 |
| TU-57-23 | UTC の 2026-11-23 08:30:15.123456 と差 −90 | `to_time_point(to_timestamp(時点, 差))` | 元の時点に戻る |

## ExtendedAttributeParser（Extended Attributes Space の解析）

File Entry に embedded された Extended Attributes Space、または Extended Attribute ICB が指す領域の
バイト列を `RawExtendedAttribute` の並びへ解析する。

失敗の扱いは 2 段階に分かれる。**Extended Attributes Space 全体の走査を打ち切る**もの
（Attribute Length が 12 未満・4 の倍数でない・残りを超える）と、
**その 1 件だけを捨てて走査を続ける**もの（可変部が足りない・
ヘッダチェックサムが合わない）である。いずれも `ParseFailureLog` に
コンポーネント名 `ExtendedAttribute` で記録する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-39-01 | 長さ 0 のバイト列 | `parse()` を呼ぶ | 空の並びが返り、失敗を記録しない |
| TU-39-02 | 正しい EAHD（Tag 262）だけを置いたバイト列 | `parse()` を呼ぶ | 空の並びが返る（EAHD 自体は属性ではない） |
| TU-39-03 | EAHD の後ろに Implementation Use 属性 1 件 | `parse()` を呼ぶ | 1 件返り、`type` が 2048、`identifier` が識別子文字列になる |
| TU-39-04 | 同上を 3 件連結 | `parse()` を呼ぶ | 3 件が記録順に返る |
| TU-39-05 | Device Specification 属性（型 12） | `parse()` を呼ぶ | 1 件返り、`payload` に major / minor が入る |
| TU-39-06 | File Times 属性（型 5） | `parse()` を呼ぶ | 1 件返り、`type` が 5 になる |
| TU-39-07 | Application Use 属性（型 65536） | `parse()` を呼ぶ | 1 件返り、`identifier` が入る |
| TU-39-08 | EAHD を持たないバイト列（先頭がいきなり属性） | `parse()` を呼ぶ | 属性を解析できる（EAHD は必須ではない） |
| TU-39-09 | Tag Checksum を破壊した EAHD の後ろに正しい属性 1 件 | `parse()` を呼ぶ | 1 件返る（EAHD の中身は使わないため、壊れていても後続の属性を読む） |
| TU-39-10 | Attribute Length が 11 の属性 | `parse()` を呼ぶ | そこで走査を打ち切り、それ以前の属性だけを返す |
| TU-39-11 | Attribute Length が 4 の倍数でない属性 | `parse()` を呼ぶ | 同上 |
| TU-39-12 | Attribute Length が残りバイト数を超える属性 | `parse()` を呼ぶ | 同上 |
| TU-39-13 | Attribute Length が 0 の属性 | `parse()` を呼ぶ | 同上（無限ループにならない） |
| TU-39-14 | Implementation Use 属性で、識別子を置く長さに満たないもの | `parse()` を呼ぶ | その 1 件を捨てて次へ進む |
| TU-39-15 | ヘッダチェックサムを破壊した Implementation Use 属性の後ろに正しい属性 1 件 | `parse()` を呼ぶ | 1 件（後続分）だけが返る |
| TU-39-16 | ヘッダチェックサムを破壊した Application Use 属性 | `parse()` を呼ぶ | その 1 件を捨てる |
| TU-39-17 | Alternate Permissions 属性（型 3） | `parse()` を呼ぶ | 並びに含めず、WARNING を記録する（UDF 2.60 が記録を禁じている） |
| TU-39-18 | 未知の属性型（型 99） | `parse()` を呼ぶ | 1 件返る（型と可変部をそのまま保つ） |
| TU-39-19 | 上限（1024 件）ちょうどの属性 | `parse()` を呼ぶ | 1024 件返る |
| TU-39-20 | 上限を 1 件超える属性 | `parse()` を呼ぶ | 1024 件で打ち切り、打ち切ったことを記録する |
| TU-39-21 | File Entry に embedded された Extended Attributes Space として解析 / Extended Attribute ICB が指す Extended Attributes Space として解析 | `parse()` を呼ぶ | `space` がそれぞれ `kEmbedded` / `kIcb` になる |
| TU-39-22 | Device Specification 属性 | `device_numbers_of()` を呼ぶ | major / minor が取り出せる |
| TU-39-23 | 可変部が major / minor に足りない属性 | `device_numbers_of()` を呼ぶ | 値を持たない |
| TU-39-24 | 生成日時を持つ File Times 属性 | `creation_time_of()` を呼ぶ | 生成日時のタイムスタンプが取り出せる |
| TU-39-25 | File Time Existence のビット 0 が立たない属性 | `creation_time_of()` を呼ぶ | エラーにはならず、空の値が返る |
| TU-39-26 | 可変部が File Time Existence に足りない属性 | `creation_time_of()` を呼ぶ | `kTruncatedDescriptor` のエラーが返る |
| TU-39-27 | Existence は立つが時刻 12 バイトに足りない属性 | `creation_time_of()` を呼ぶ | `kTruncatedDescriptor` のエラーが返る |
| TU-39-28 | Minor だけが 1 バイト足りない Device Specification 属性 | `device_numbers_of()` を呼ぶ | 値を持たない |
| TU-39-29 | Attribute Length が 4 の倍数でない属性、パスは空 | `parse()` を呼ぶ | 失敗を記録し、記録のパス欄が空になる |
| TU-39-30 | 同上、ログレベル `kError` | `parse()` を呼ぶ | ログを出さずに失敗を記録する |
| TU-39-31 | Implementation Use Length が 2 未満の Implementation Use 属性 | `parse()` を呼ぶ | 属性を落とし、`kTruncatedDescriptor` を記録する |
| TU-39-32 | Implementation Use Length が属性長からはみ出す Implementation Use 属性 | `parse()` を呼ぶ | 属性を落とし、`kTruncatedDescriptor` を記録する |

## ExtendedAttributeReader（Extended Attributes Space の取得）

ツリー構築時に呼ばれ、File Entry に embedded された Extended Attributes Space と Extended Attribute ICB が
指す領域を、**ディスク上のバイト列のまま** `ExtendedAttributeSpaces` へ集める。
要求時に読み直す経路は持たない（`getxattr` でディスクリードを起こさないため）。
ICB の解決には `AllocationDescriptorReader` を再利用するため、循環検出と
エクステント数の上限はそちらの規定が働く。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-40-01 | File Entry に embedded された Extended Attributes Space のバイト列と、位置欄が両方 0 の EA ICB（領域なし） | `read_spaces()` を呼ぶ | `embedded` に渡したバイト列がそのまま入り、`icb` は空 |
| TU-40-02 | 空の File Entry に embedded された Extended Attributes Space と、位置欄が両方 0 の EA ICB | `read_spaces()` を呼ぶ | 両方空が返り、失敗を記録しない |
| TU-40-03 | File Entry に embedded された Extended Attributes Space と、実体のある EA ICB の双方 | `read_spaces()` を呼ぶ | 双方にバイト列が入り、**連結されない**（それぞれが独自の EAHD を持つため） |
| TU-40-04 | 情報長が 0 の EA ICB | `read_spaces()` を呼ぶ | `icb` は空。失敗を記録しない |
| TU-40-05 | embedded 側が空で EA ICB だけが実体を持つ | `read_spaces()` を呼ぶ | `icb` だけにバイト列が入る |
| TU-40-06 | EA ICB が 2 つのエクステントに分かれている | `read_spaces()` を呼ぶ | 2 つのエクステントの内容が順に連結された 1 本のバイト列になる |
| TU-40-07 | 登録されていない Partition Reference Number を指す EA ICB | `read_spaces()` を呼ぶ | embedded 側の分だけを返し、`kSkipped` で記録する（ツリーからは除外しない） |
| TU-40-08 | descriptor として読めないブロックを指す EA ICB | `read_spaces()` を呼ぶ | embedded 側の分だけを返し、`kSkipped` で記録する |
| TU-40-09 | File Entry でない descriptor（AED）を指す EA ICB | `read_spaces()` を呼ぶ | embedded 側の分だけを返し、`kUnknownDescriptor` を `kSkipped` で記録する |
| TU-40-10 | Extended Attributes Space を immediate allocation で置いた EA ICB（ICB Flags の下位 3 bit が 3） | `read_spaces()` を呼ぶ | embedded data が `icb` になる（エクステントを解決しない） |
| TU-40-11 | 未記録と宣言されたエクステントを先頭に持つ EA ICB | `read_spaces()` を呼ぶ | そのエクステントを飛ばし、記録済みのエクステントだけを連結する |
| TU-40-12 | 解決できない Partition Reference Number のエクステントを持つ EA ICB | `read_spaces()` を呼ぶ | そこで打ち切り、`kTruncated` で記録する |
| TU-40-13 | 読み出しが失敗するエクステントを持つ EA ICB | `read_spaces()` を呼ぶ | そこで打ち切り、`kTruncated` で記録する |
| TU-40-14 | 媒体の未記録領域を指すエクステントを持つ EA ICB | `read_spaces()` を呼ぶ | そこで打ち切り、`kCorruptExtentList` を `kTruncated` で記録する |
| TU-40-15 | embedded 側と EA ICB の合計が `kMaxExtendedAttributeBytes`（256 KiB）を超える | `read_spaces()` を呼ぶ | 上限までで打ち切られ、`kTruncated` で記録する |
| TU-40-16 | File Entry に embedded された Extended Attributes Space だけで 256 KiB を超える | `read_spaces()` を呼ぶ | 上限までで打ち切られ、`icb` は読まない |
| TU-40-17 | 合計がちょうど 256 KiB | `read_spaces()` を呼ぶ | 打ち切られず、失敗も記録しない（境界値） |
| TU-40-18 | 情報長より長いエクステントを 2 本持つ EA ICB | `read_spaces()` を呼ぶ | 情報長の分だけ読み、2 本目のエクステントは読まない |
| TU-40-19 | `path` に空文字列を渡し、解決できない EA ICB を指す | `read_spaces()` を呼ぶ | 失敗を記録し、その `path` は値を持たない |
| TU-40-20 | ログ水準を `kError` にして、解決できない EA ICB を指す | `read_spaces()` を呼ぶ | 警告を出さずに失敗を記録する |
| TU-40-21 | Logical Block Number 0・Partition Reference Number が 0 でない EA ICB | `read_spaces()` を呼ぶ | ICB が「有る」と判断し、解決に失敗して記録する |
| TU-40-22 | チャンクの大きさを超える 1 つのエクステントを持つ EA ICB | `read_spaces()` を呼ぶ | `icb` にエクステントの全体が入り、失敗を記録しない |
| TU-40-23 | 合計の上限を超え、上限より後ろの読み出しが失敗するエクステントを持つ EA ICB | `read_spaces()` を呼ぶ | 上限までの分が返り、`kDeviceIo` を記録しない（超える分を読まない） |
| TU-40-24 | Metadata File が 2 つの離れた領域に分かれ、1 つのエクステントがその境目をまたぐ EA ICB | `read_spaces()` を呼ぶ | `icb` に両方の領域の内容が順に入り、失敗を記録しない |

## XattrMapper（xattr 名前空間へのマッピング）

`RawExtendedAttribute` の並びを `XattrEntry`（完全名・値・読み取り専用フラグ）へ
写す。マッピング先は本プロジェクトが定義した `*rurifs Linux XATTR` と、
UDF 2.60 が定める識別子に対応する `user.udf.*` の 2 系統である。

マッピングしない属性は無視する。Free EA Space / Free App EA Space は空き領域であり、
未知の識別子は名前を決められないためである。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-41-01 | `*rurifs Linux XATTR`（名前 `user.foo`、値 3 バイト） | `map()` を呼ぶ | 1 件返り、名前が `user.foo`、値が一致し、`read_only` が偽 |
| TU-41-02 | 同上で値が 0 バイト | `map()` を呼ぶ | 1 件返り、値が空になる |
| TU-41-03 | 同上で名前が空 | `map()` を呼ぶ | マッピングしない（名前空間を持たない名前は作れない） |
| TU-41-04 | 同上で名前長・値長が可変部の残りを超える | `map()` を呼ぶ | マッピングせず、失敗を記録する |
| TU-41-05 | 同上で値が 64 KiB ちょうど | `map()` を呼ぶ | 1 件返る |
| TU-41-06 | 同上で値が 64 KiB を 1 バイト超える | `map()` を呼ぶ | マッピングせず、失敗を記録する |
| TU-41-07 | `*UDF DVD CGMS Info` | `map()` を呼ぶ | `user.udf.dvd_cgms_info` になり、`read_only` が真 |
| TU-41-08 | `*UDF OS/2 EALength` | `map()` を呼ぶ | `user.udf.os2_ealength` になり、`read_only` が真 |
| TU-41-09 | `*UDF Mac VolumeInfo` / `*UDF Mac FinderInfo` | `map()` を呼ぶ | `user.udf.mac_volumeinfo` / `user.udf.mac_finderinfo` になる |
| TU-41-10 | `*UDF OS/400 DirInfo` | `map()` を呼ぶ | `user.udf.os400_dirinfo` になる |
| TU-41-11 | `*UDF FreeEASpace` / `*UDF FreeAppEASpace` | `map()` を呼ぶ | マッピングしない |
| TU-41-12 | 未知の識別子を持つ Implementation Use 属性 | `map()` を呼ぶ | マッピングしない |
| TU-41-13 | `identifier` を持たない属性（Device Specification など） | `map()` を呼ぶ | マッピングしない |
| TU-41-14 | 同じ名前を持つ `*rurifs Linux XATTR` 2 件 | `map()` を呼ぶ | 先に現れたほうだけを返す（名前は一意である） |
| TU-41-15 | マッピング対象と対象外を混ぜた 4 件 | `map()` を呼ぶ | 対象分だけが記録順に返る |
| TU-41-16 | 空の並び | `map()` を呼ぶ | 空の並びが返る |
| TU-41-17 | 同上で名前が `security.foo` / `trusted.foo` | `map()` を呼ぶ | どちらもマッピングする（許可する名前空間である） |
| TU-41-18 | 同上で名前が `system.posix_acl_access` | `map()` を呼ぶ | マッピングする（POSIX ACL の名前。F-29） |
| TU-41-19 | 同上で名前が 256 バイト | `map()` を呼ぶ | マッピングしない（Linux の xattr 名の上限を超える） |
| TU-41-20 | 可変部が 8 バイトに満たない `*rurifs Linux XATTR` | `map()` を呼ぶ | マッピングせず、失敗を記録する |
| TU-41-21 | 識別子を持つが型が Application Use の属性 | `map()` を呼ぶ | マッピングしない（Implementation Use だけを写す） |
| TU-41-22 | 型は Implementation Use だが識別子を持たない属性 | `map()` を呼ぶ | マッピングせず、失敗も記録しない（`InodeAttr` 側で使う属性である） |
| TU-41-23 | 既知の UDF 属性で、値が `max_value_bytes` を超える | `map()` を呼ぶ | マッピングせず、`kUnsupportedFormat` を記録する |
| TU-41-24 | `path` に空文字列を渡し、可変部が壊れた属性を写す | `map()` を呼ぶ | 失敗を記録し、その `path` は値を持たない |
| TU-41-25 | ログ水準を `kError` にして、可変部が壊れた属性を写す | `map()` を呼ぶ | 警告を出さずに失敗を記録する |
| TU-41-26 | `*rurifs Linux XATTR` で名前が `system.foo` | `map()` を呼ぶ | マッピングしない（POSIX ACL の 2 つの名前のほかの `system.` は扱わない） |

## classify_format（非対応フォーマット・ブランクの判定）・classify_write_support（記録できるかの判定）

`VolumeLayout` と `MediaInfo` から `FormatSupport` を決める (F-04)。
判定は上から順に行い、最初に該当したものを返す。ブランクを先に見るのは、
ブランク媒体には VRS も AVDP も無く、後段で見ると理由を取り違えるためである。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-42-01 | `DiscStatus` が `kEmpty` | `classify_format()` を呼ぶ | `kBlankMedium` を返す |
| TU-42-02 | `kEmpty` かつ NSR も AVDP も無い | 同上 | `kBlankMedium` を返す（ブランクの判定が先に立つ） |
| TU-42-03 | NSR02 も NSR03 も無い VRS | 同上 | `kNotUdf` を返す |
| TU-42-04 | NSR02 を持つ / NSR03 を持つ VRS、以降は健全 | 同上 | いずれも `kSupported` を返す |
| TU-42-05 | NSR はあるが AVDP が 1 つも無い | 同上 | `kNoAnchor` を返す |
| TU-42-06 | Domain Identifier が `*OSTA UDF Compliant` でない | 同上 | `kForeignDomain` を返す |
| TU-42-07 | Domain Identifier が空 | 同上 | `kForeignDomain` を返す |
| TU-42-08 | Virtual Partition Map を含む partition 一覧 | 同上 | `kVirtualPartition` を返す（A-7 により対象外） |
| TU-42-09 | Metadata Partition Map を含まない partition 一覧（物理のみ） | 同上 | `kNoMetadataPartition` を返す |
| TU-42-10 | Sparable Partition Map だけを持つ partition 一覧 | 同上 | `kSparablePartition` を返す（A-24 により対象外） |
| TU-42-11 | Metadata Partition Map を持ち、上記のいずれにも該当しない | 同上 | `kSupported` を返す |
| TU-42-12 | partition 一覧 が空 | 同上 | `kNoMetadataPartition` を返す |
| TU-42-13 | Virtual と Metadata の双方を持つ partition 一覧 | 同上 | `kVirtualPartition` を返す（判定の順序どおり） |
| TU-42-14 | `FormatSupport` の全ての値 | `to_string()` を呼ぶ | いずれも空でない、互いに異なる文字列を返す |
| TU-42-15 | 列挙にない値 | `to_string()` を呼ぶ | `unknown` を返す |
| TU-42-16 | Sparable と Metadata の双方を持つ partition 一覧 | `classify_format()` を呼ぶ | `kSparablePartition` を返す（判定の順序どおり） |
| TU-42-17 | 媒体の種類が `kDvd` で、ほかは対応する形式の `VolumeLayout` | `classify_format()` を呼ぶ | `kUnsupportedMedia` を返す |
| TU-42-18 | 媒体の種類が `kCd` で、Disc Status が `kEmpty` | 同上 | `kUnsupportedMedia` を返す（ブランクより先に判定する） |

`classify_write_support()` の行は、次の入力（既定の入力）から 1 か所だけ変えたものを渡す。媒体は BD-RE で Disc Status が Finalized、LVD と FSD の Domain Flags は 0、LVID は Close で Minimum UDF Write Revision は 0x0250、Number of Partitions は 2、Implementation Use あり、partition は Physical（Access Type 4、Unallocated Space Bitmap あり、Table なし）と Metadata（Access Type 4、Metadata Bitmap File の位置あり）の 2 件。ドライブは `WriteFeatures::can_write` が真。

BD-R の行は、次の入力（BD-R の既定の入力）から 1 か所だけ変えたものを渡す。媒体は BD-R で Disc Status が Incomplete、`has_pseudo_overwrite` が真、Minimum UDF Write Revision は 0x0260、partition は Physical と Metadata の 2 件でどちらも Access Type 0、Unallocated Space Bitmap・Unallocated Space Table・Metadata Bitmap File は持たない。そのほかは既定の入力と同じ。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-42-19 | 既定の入力 | `classify_write_support()` を呼ぶ | `kWritable` を返す |
| TU-42-20 | BD-R の既定の入力で、`has_pseudo_overwrite` が偽（SRM-POW など） | 同上 | `kUnsupportedWriteMedium` を返す |
| TU-42-21 | LVD の Domain Flags に Soft Write-Protect | 同上 | `kWriteProtected` を返す |
| TU-42-22 | FSD の Domain Flags に Hard Write-Protect | 同上 | `kWriteProtected` を返す |
| TU-42-23 | LVID が無い | 同上 | `kIntegrityNotClosed` を返す |
| TU-42-24 | LVID の Integrity Type が Open | 同上 | `kIntegrityNotClosed` を返す |
| TU-42-25 | Minimum UDF Write Revision が 0x0260 | 同上 | `kNewerWriteRevision` を返す |
| TU-42-26 | Physical の Access Type が 1 | 同上 | `kNotOverwritable` を返す |
| TU-42-27 | Physical が Unallocated Space Bitmap を持たない | 同上 | `kNoUnallocatedSpaceBitmap` を返す |
| TU-42-28 | Physical が Unallocated Space Table も持つ | 同上 | `kNoUnallocatedSpaceBitmap` を返す |
| TU-42-29 | Metadata の Metadata Bitmap File の位置が無い | 同上 | `kNoMetadataBitmap` を返す |
| TU-42-30 | Metadata が `metadata_payload` を持たない | 同上 | `kNoMetadataBitmap` を返す |
| TU-42-31 | `WriteSupport` の全列挙値 | `to_string()` を呼ぶ | すべて空でなく、互いに異なる |
| TU-42-32 | 列挙にない値 | `to_string()` を呼ぶ | `unknown` を返す |
| TU-42-33 | 記録できるボリュームで、`TreeWriteFacts::has_unique_id_mapping` が真 | `classify_write_support()` を呼ぶ | `kUniqueIdMapping` を返す |
| TU-42-34 | 記録できるボリュームで、`TreeWriteFacts::has_named_streams` が真 | `classify_write_support()` を呼ぶ | `kNamedStreams` を返す |
| TU-42-35 | LVID が Open で、Implementation Identifier が `*rurifs` | `classify_write_support()` を呼ぶ | `kWritable` を返す |
| TU-42-36 | LVID が Open で、Implementation Identifier が `*Other` | `classify_write_support()` を呼ぶ | `kIntegrityNotClosed` を返す |
| TU-42-37 | LVID が Open で、Implementation Identifier がゼロ（Implementation Use が無い） | `classify_write_support()` を呼ぶ | `kIntegrityNotClosed` を返す |
| TU-42-38 | `TreeWriteFacts` の `has_unique_id_mapping` と `has_named_streams` がどちらも真 | `classify_write_support()` を呼ぶ | `kUniqueIdMapping` を返す（宣言順で先） |
| TU-42-39 | 記録できるボリュームで、Metadata Partition Map の Duplicate Metadata Flag が立っている | `classify_write_support()` を呼ぶ | `kDuplicatedMetadata` を返す |
| TU-42-40 | 記録できるボリュームで、LVID の Number of Partitions が partition map の数より 1 少ない | `classify_write_support()` を呼ぶ | `kIntegrityNotUpdatable` を返す |
| TU-42-41 | 記録できるボリュームで、LVID の Implementation Use が 46 バイトより短い（`has_implementation_use` が偽） | `classify_write_support()` を呼ぶ | `kIntegrityNotUpdatable` を返す |
| TU-42-42 | 記録できるボリュームで、`WriteFeatures::can_write` が偽 | `classify_write_support()` を呼ぶ | `kDriveCannotWrite` を返す |
| TU-42-43 | BD-R の既定の入力（Minimum UDF Write Revision 0x0260） | `classify_write_support()` を呼ぶ | `kWritable` を返す |
| TU-42-44 | BD-R の既定の入力で、Physical Partition の Access Type が 4 | 同上 | `kNotOverwritable` を返す |
| TU-42-45 | BD-R の既定の入力で、Physical Partition に Unallocated Space Bitmap がある | 同上 | `kUnmaintainedSpaceStructure` を返す |
| TU-42-46 | BD-R の既定の入力で、Physical Partition に Unallocated Space Table がある | 同上 | `kUnmaintainedSpaceStructure` を返す |
| TU-42-47 | BD-R の既定の入力で、Metadata Partition に Metadata Bitmap File の位置がある | 同上 | `kUnmaintainedSpaceStructure` を返す |
| TU-42-48 | BD-R の既定の入力で、Minimum UDF Write Revision が 0x0261 | 同上 | `kNewerWriteRevision` を返す |
| TU-42-49 | BD-R の既定の入力で、Disc Status が Finalized | 同上 | `kFinalizedDisc` を返す |
| TU-42-50 | BD-R の既定の入力で、Disc Status が Finalized、`has_pseudo_overwrite` と `WriteFeatures::can_write` がどちらも偽 | 同上 | `kFinalizedDisc` を返す（宣言順で先） |

## decode_pathname

TU-48。Path Component 列を POSIX のパス文字列へ戻す。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-48-01 | Component Type 5 が 1 件（`foo`） | `decode_pathname()` を呼ぶ | `foo` を返す |
| TU-48-02 | Component Type 5 が 3 件（`a`・`b`・`c`） | 同上 | `a/b/c` を返す |
| TU-48-03 | 先頭が Component Type 2、続いて Type 5 が 1 件 | 同上 | `/foo` を返す |
| TU-48-04 | Type 5 の後に Component Type 2、その後に Type 5 | 同上 | 途中で `/` に戻り、`/foo` を返す |
| TU-48-05 | Component Type 3 が 1 件 | 同上 | `..` を返す |
| TU-48-06 | Component Type 4 が 1 件 | 同上 | `.` を返す |
| TU-48-07 | Component Type 1 を含む列 | 同上 | `kUnsupportedPathComponent` を返す |
| TU-48-08 | 列挙にない Component Type（6）を含む列 | 同上 | `kUnsupportedPathComponent` を返す |
| TU-48-09 | 空のバイト列 | 同上 | 空文字列を返す |
| TU-48-10 | 末尾に 4 バイト未満の端数が残る列 | 同上 | 端数の手前までを復元して終わる |
| TU-48-11 | Component Identifier Length が残りのバイト数より大きい | 同上 | `kTruncatedDescriptor` を返す |
| TU-48-12 | 16 bit の OSTA Compressed Unicode で書かれた Type 5 | 同上 | UTF-8 へ復元した名前を返す |
| TU-48-13 | Type 5 の後に長さ 0 の Type 5 | 同上 | `a/` を返す |
| TU-48-14 | 空のバイト列を渡した `ByteReader` | `read_component_header()` を呼ぶ | `kTruncatedDescriptor` を返す |
| TU-48-15 | 1 バイトだけのバイト列を渡した `ByteReader` | 同上 | `kTruncatedDescriptor` を返す |
| TU-48-16 | 3 バイトのバイト列を渡した `ByteReader` | 同上 | `kTruncatedDescriptor` を返す |
| TU-48-17 | 対応しない圧縮 ID を持つ Type 5 の Component Identifier | `decode_pathname()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-48-18 | 圧縮 ID 254 の Component Identifier を含む Type 5 の列（前後に通常の Type 5 あり） | `decode_pathname()` を呼ぶ | その要素は空になり、前後の要素だけを連結したパスを返す（254/255 の扱いは FID 名以外の CS0 欄にも及ぶことの確認） |
| TU-48-19 | `/a/../b`・`a/./b`・`a//b/` | `encode_pathname()` を `decode_pathname()` で戻す | `/a/../b`・`a/./b`・`a/b` |
| TU-48-20 | 要素の CS0 が 256 バイト | `encode_pathname()` | `kNameTooLong` |
| TU-48-21 | 空のパス | 同上 | `kInvalidOption` |
| TU-48-22 | UTF-8 として読めない要素 | 同上 | `encode_cs0()` の `Error` |
| TU-48-23 | 8 ビットで表せない文字を含む要素 | 同上 | その要素の Compression ID が 16 |

## FreeSpaceMap / spans_of / write_once_free_space_of / metadata_last_lba_of / first_free_run（`free_space.cpp`）

TU-80。partition の空き領域を ECC ブロック単位で割り当てる。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-80-01 | 64 ブロックがすべて空きのビット列、物理 LBA 288 から始まる 1 区間 | `free_ecc_blocks()` を呼ぶ | 2 を返す |
| TU-80-02 | TU-80-01 で、ブロック 33 だけ使われているビット列 | `free_ecc_blocks()` を呼ぶ | 1 を返す |
| TU-80-03 | 64 ブロックがすべて空きのビット列、物理 LBA 300 から始まる 1 区間 | `free_ecc_blocks()` を呼ぶ | 1 を返す（区間に一部しか入らない先頭と末尾の ECC ブロックは空きでない） |
| TU-80-04 | 96 ブロックがすべて空きのビット列、物理 LBA 288 から始まる 1 区間 | partition 全体・`kForward` の範囲で `allocate(2, 1)` を呼ぶ | 0 を返し、その後の `free_ecc_blocks()` が 1 |
| TU-80-05 | TU-80-02 と同じ | 同じ範囲で `allocate(2, 1)` を呼ぶ | 値を返さない |
| TU-80-06 | TU-80-04 で、`allocate(1, 1)` でブロック 0〜31 を割り当てた後 | 同じ範囲で `allocate(1, 64)` を呼ぶ | 64 を返す（32 は 64 の倍数でないので飛ばす） |
| TU-80-07 | 64 ブロックがすべて空きのビット列、ブロック 0〜15 が物理 LBA 288、ブロック 16〜63 が物理 LBA 576 から始まる 2 区間 | `free_ecc_blocks()` を呼ぶ | 1 を返す（ブロック 16〜47 の ECC ブロックだけが空き） |
| TU-80-09 | TU-80-01 で、`allocate(2, 1)` の後に `release(0, 32)` | 同じ範囲で `allocate(1, 1)` を呼ぶ | 0 を返す |
| TU-80-10 | TU-80-01 で、`allocate(2, 1)` の後に `release(32, 64)` | `free_ecc_blocks()` を呼ぶ | 1 を返す（partition の外は空きにしない） |
| TU-80-11 | 8 バイトのビット列（64 ブロック分）、ブロック数 96、物理 LBA 288 から始まる 1 区間 | `free_ecc_blocks()` を呼ぶ | 2 を返す（ビット列の無いブロックは空きでない） |
| TU-80-12 | TU-80-01 と同じ | 同じ範囲で `allocate(1, 0)` を呼ぶ | 0 を返す（`alignment_blocks` の 0 は 1 とみなす） |
| TU-80-13 | 記録済み・未記録・未割付けの 3 つの区間（それぞれ 2048 バイト・4096 バイト・2048 バイト）と、2049 バイトの記録済みの区間 | `spans_of()` を呼ぶ | 未割付けを除いた 3 つの区間になり、ブロック数がそれぞれ 1・2・2 |
| TU-80-14 | 32 ブロックがすべて空きのビット列、ブロック数 32、物理 LBA 288 から始まる 64 ブロックの 1 区間 | `free_ecc_blocks()` を呼ぶ | 1 を返す（partition の外にかかる ECC ブロックは空きでない） |
| TU-80-15 | 96 ブロックがすべて空きのビット列、物理 LBA 288 から始まる 1 区間 | 範囲 32〜96・`kForward` で `allocate(1, 1)` を呼ぶ | 32 を返す（範囲の先頭より前を返さない） |
| TU-80-16 | 同上 | 範囲 0〜96・`kBackward` で `allocate(1, 1)` を呼ぶ | 64 を返す（範囲の中で最も後ろ） |
| TU-80-17 | 同上 | 範囲 0〜48・`kForward` で `allocate(2, 1)` を呼ぶ | 値を返さない（範囲の終わりをまたがない） |
| TU-80-18 | 物理フォーマットと論理フォーマットを終えた BD-RE と同じ配置（ブロック 25,312〜25,823 が使用中で、ほかのデータとメタデータの範囲が空き）、物理 LBA 288 から始まる 1 区間 | 範囲がデータの範囲の先頭（549,600）から partition の終わりまで・`kForward` で `allocate(1, 32)` を呼ぶ | 549,600 を返す |
| TU-80-19 | 64 ブロックがすべて空きのビット列、ブロック 0〜31 が物理 LBA 288、ブロック 32〜63 が物理 LBA 576 から始まる 2 区間 | partition 全体・`kBackward` で `allocate(1, 1)` を呼ぶ | 32 を返す（後ろの区間から調べる） |
| TU-80-20 | TU-80-02 と同じ | `free_blocks()` を呼ぶ | 63 を返す |
| TU-80-21 | TU-80-01 で、`allocate(1, 1)` の後 | `to_bitmap()` を呼ぶ | 8 バイトで、ブロック 0〜31 のビットが 0、ブロック 32〜63 のビットが 1 |
| TU-80-22 | 32 ブロックがすべて空きのビット列、物理 LBA 288 から始まる 1 区間 | ブロック 32 から 32 ブロック、物理 LBA 640 の区間を `append_span()` で足す | `block_count()` が 64、`free_ecc_blocks()` が 2 |
| TU-80-23 | TU-80-19 と同じ | ブロック 40 で `lba_of()` を呼ぶ | 584 を返す |
| TU-80-24 | TU-80-01 と同じ | ブロック 64 で `lba_of()` を呼ぶ | 値を返さない |
| TU-80-25 | TU-80-19 と同じ | `spans()` を呼ぶ | 2 つの区間を返す |
| TU-80-26 | 96 ブロックがすべて空きのビット列、物理 LBA 288 から始まる 1 区間 | 範囲 0〜96・`kBackward` で `allocate(1, 64)` を呼ぶ | 64 を返す |
| TU-80-27 | TU-80-26 で、`allocate` でブロック 64〜95 を割り当てた後 | 範囲 0〜96・`kBackward` で `allocate(1, 64)` を呼ぶ | 0 を返す（32 は 64 の倍数でないので飛ばす） |
| TU-80-28 | 40 ブロックがすべて空きのビット列（ブロック数 40）、物理 LBA 288 から始まる 40 ブロックの 1 区間 | partition 全体・`kBackward` で `allocate(1, 1)` を呼ぶ | 0 を返す（区間の終わりにかかる ECC ブロックは候補でない） |
| TU-80-29 | 16 ブロックがすべて空きのビット列、物理 LBA 288 から始まる 16 ブロックの 1 区間 | partition 全体・`kBackward` で `allocate(1, 1)` を呼ぶ | 値を返さない（区間に ECC ブロックが入らない） |
| TU-80-30 | ブロック 32〜63 だけを区間に持つ 64 ブロックの空き | ブロック 5 で `lba_of()` を呼ぶ | 値を返さない |
| TU-80-31 | 64 ブロックがすべて使用中のビット列、ブロック 0〜31 の 1 区間 | ブロック 32 から 32 ブロックの区間を `append_span()` で足す | `block_count()` が 64 のままで、`free_ecc_blocks()` が 1 |
| TU-80-32 | 2 語（1 語目はすべて空き、2 語目はブロック 33 だけ使用中） | `take_blocks()` で 64 ブロックを取る（失敗する） | 取れなかったブロック（ブロック 33）を返し、2 語とも元のまま |
| TU-80-33 | 64 ブロックがすべて空きのビット列、物理 LBA 300 から始まる 1 区間 | partition 全体・`kForward` の範囲で `allocate(1, 1)` を呼ぶ | 20 を返し、`free_blocks()` が 32（ECC ブロックの境界がブロック番号の 32 の倍数に揃っていなくても割り当てる） |
| TU-80-34 | TU-80-01 の空きを写し、写した側で `allocate(1, 1)` | 元の `free_blocks()` を呼ぶ | 64 を返す |
| TU-80-35 | 1,024 ブロックがすべて空きの 1 区間 | 2 つのスレッドから `allocate(1, 0)` を 16 回ずつ呼ぶ | 32 個の先頭がすべて違う |
| TU-80-36 | TU-80-01 で、`allocate(2, 1)` の後、移し先へムーブ代入した空き | 移し先で `free_blocks()` を呼ぶ | 0 を返す |
| TU-80-37 | 128 ブロックがすべて空きで、ブロック 33 だけ使われているビット列、物理 LBA 288 から始まる 1 区間 | partition 全体・`kForward` で `allocate(2, 1)` を呼ぶ | 64 を返す（使用中のブロックを含む位置を飛ばしても、その次の空いている位置は飛ばさない） |
| TU-80-38 | 128 ブロックがすべて空きで、ブロック 70 だけ使われているビット列、物理 LBA 288 から始まる 1 区間 | partition 全体・`kBackward` で `allocate(2, 1)` を呼ぶ | 0 を返す（使用中のブロックを含む位置を飛ばしても、その手前の空いている位置は飛ばさない） |
| TU-80-39 | 160 ブロックがすべて空きで、ブロック 40 だけ使われているビット列、物理 LBA 288 から始まる 1 区間 | partition 全体・`kForward` で `allocate_scattered(3)` を呼ぶ | 3 を返し、run はブロック 0 の 1 ECC ブロックとブロック 64 の 2 ECC ブロック。その後の `free_ecc_blocks()` が 1 |
| TU-80-40 | 128 ブロックがすべて空きで、ブロック 40 だけ使われているビット列、物理 LBA 288 から始まる 1 区間 | partition 全体・`kBackward` で `allocate_scattered(3)` を呼ぶ | 3 を返し、run はブロック 64 の 2 ECC ブロックとブロック 0 の 1 ECC ブロック（この順） |
| TU-80-41 | TU-80-01 と同じ | partition 全体・`kForward` で `allocate_scattered(3)` を呼ぶ | 2 を返し、run はブロック 0 の 2 ECC ブロック |
| TU-80-42 | TU-80-19 と同じ（ブロック番号が続き、物理 LBA が続かない 2 区間） | partition 全体・`kForward` で `allocate_scattered(2)` を呼ぶ | run はブロック 0 とブロック 32 の 1 ECC ブロックずつ（区間をまたいでまとめない） |
| TU-80-43 | 96 ブロックがすべて空きのビット列、物理 LBA 288 から始まる 1 区間 | 範囲 32〜96・`kForward` で `allocate_scattered(1)` を呼ぶ | run はブロック 32 の 1 ECC ブロック（範囲の先頭より前を取らない） |
| TU-80-44 | Metadata File の 2 つの記録済みのエクステント（ファイル内の位置 0 と 65,536、長さ 65,536 と 32,768、物理 LBA 25,664 と 30,000）、Physical Partition の開始 LBA 288・ブロック数 1,000 | `write_once_free_space_of()` を呼ぶ | `metadata` の `free_blocks()` が 0、`block_count()` が 48 で、`lba_of(0)` が 25,664、`lba_of(32)` が 30,000 |
| TU-80-45 | TU-80-44 と同じ | `write_once_free_space_of()` を呼ぶ | `physical` の `free_blocks()` が 0 で、`lba_of(10)` が 298 |
| TU-80-46 | 記録済みの 1 つ目（長さ 65,536・物理 LBA 25,664）と、割り付けなしの 2 つ目を持つ Metadata File | `write_once_free_space_of()` を呼ぶ | `metadata` の `block_count()` が 32 |
| TU-80-47 | TU-80-44 の Metadata File | `metadata_last_lba_of()` を呼ぶ | 30,015 を返す |
| TU-80-48 | 割り付け済みのエクステントが無い Metadata File | `metadata_last_lba_of()` を呼ぶ | `std::nullopt` を返す |
| TU-80-49 | TU-80-46 の Metadata File | `metadata_last_lba_of()` を呼ぶ | 1 つ目の最後のブロックの LBA（25,695）を返す |
| TU-80-50 | ECC ブロックの一部が空き、32 の倍数でない位置から始まる | `free_mask()` | その 32 ブロックの空きのビット |

隙間（TU-80-51〜60）。物理 LBA 288 から始まる 1 区間とする。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-80-51 | 64 ブロック。1 つ目の ECC ブロックは全体が空き、2 つ目は 10 ブロックが空き | `gap_usage()` | 使っている ECC ブロックが 1、隙間が 10 |
| TU-80-52 | 64 ブロックがすべて使用中 | `gap_usage()` | 使っている ECC ブロックが 2、隙間が 0 |
| TU-80-53 | 33 個の ECC ブロックが 16 ブロックずつ空き | `has_many_gaps()` | 真 |
| TU-80-54 | 32 個の ECC ブロックが 16 ブロックずつ空き（合計がちょうど 512） | `has_many_gaps()` | 偽 |
| TU-80-55 | 40 個の ECC ブロックが 15 ブロックずつ空き（合計が 512 を超え、割合が 50% より低い） | `has_many_gaps()` | 偽 |
| TU-80-56 | 空きが 16・20・32・15・20 ブロックの 5 つの ECC ブロック | `half_free_ecc_blocks()` | 2 つ目・5 つ目・1 つ目の順（全体が空いたものと、16 より少ないものは入らない） |
| TU-80-57 | 96 ブロックがすべて空き | `mark_used(30, 36)` | ブロック 30〜65 だけが使用中 |
| TU-80-58 | ブロック 1・3・4・5 が空き | `first_free_run()` に 3 | 3 |
| TU-80-59 | 同上 | `first_free_run()` に 4 | 値なし |
| TU-80-60 | 32 ブロックがすべて空き | `first_free_run()` に 33 | 値なし |
| TU-80-61 | 4 ECC ブロックが空きで、2 つ目を `avoid()` した | `allocate()` で 2 ECC ブロック | 3 つ目から割り当てる |
| TU-80-62 | 同上 | `allocate_scattered()` で 4 ECC ブロック | 印の無い 3 つだけを割り当てる |
| TU-80-63 | 1 ECC ブロックが空きで、`avoid()` した | `includes_avoided` の範囲で `allocate()` | 割り当てる |
| TU-80-64 | 2 ECC ブロックが空きで、1 つ目を `avoid()` した | 空きの数と `to_bitmap()` を見る | `avoid()` の前と同じ |
| TU-80-65 | `avoid()` した ECC ブロックを割り当てて `release()` した | `is_avoided()` | 真。隣の ECC ブロックは偽 |

## FreeSpaceReader

TU-81。Unallocated Space Bitmap と Metadata Bitmap File を読む。`rurifs-format` の論理フォーマットで仮想 BD-RE をフォーマットし、
`VolumeProbe` が返した `PartitionEntry` を書き換えて読ませる。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-81-01 | 物理フォーマットと論理フォーマットを終えた BD-RE | `read()` を呼ぶ | 値があり、`physical.free_ecc_blocks()` の 32 倍が、Physical Partition の Free Space Table の値と同じ |
| TU-81-02 | 物理フォーマットと論理フォーマットを終えた BD-RE | `read()` を呼ぶ | `metadata.free_ecc_blocks()` が、Metadata File の ECC ブロックの数から 1（File Set Descriptor とルートを置いた ECC ブロック）を引いた数で、`metadata_alignment_blocks` が Metadata Partition Map の Alignment Unit Size |
| TU-81-03 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Physical Partition の `has_unallocated_space_bitmap` を偽にする | `read()` を呼ぶ | 値が無く、失敗の記録が無い |
| TU-81-04 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Metadata Partition の `metadata_bitmap_file_icb` を無くす | `read()` を呼ぶ | 値が無く、失敗の記録が無い |
| TU-81-05 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Metadata Partition を除く | `read()` を呼ぶ | 値が無く、失敗の記録が無い |
| TU-81-06 | 物理フォーマットと論理フォーマットを終えた BD-RE で、`metadata_file_icb` の Partition Reference Number がどの partition も指さない | `read()` を呼ぶ | 値が無く、失敗の記録が無い |
| TU-81-07 | 物理フォーマットと論理フォーマットを終えた BD-RE で、`unallocated_space_bitmap_block` を partition の長さにする | `read()` を呼ぶ | 値が無く、`SpaceBitmap`・`kContinued` の記録が 1 件ある |
| TU-81-08 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Unallocated Space Bitmap の読み出しに MEDIUM ERROR を返す | `read()` を呼ぶ | 値が無く、`SpaceBitmap` の `kDeviceIo` の記録が 1 件ある |
| TU-81-09 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Physical Partition の `length_blocks` を媒体の総ブロック数の 2 倍にし、`unallocated_space_bitmap_block` を媒体の終わりの位置にする（記録済み範囲の外） | `read()` を呼ぶ | 値が無く、`SpaceBitmap` の `kCorruptExtentList` の記録が 1 件ある |
| TU-81-10 | 物理フォーマットと論理フォーマットを終えた BD-RE で、`unallocated_space_bitmap_block` を Metadata File の File Entry の位置にする | `read()` を呼ぶ | 値が無く、`SpaceBitmap` の `kUnknownDescriptor` の記録が 1 件ある |
| TU-81-11 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Physical Partition の `length_blocks` を 32 増やす | `read()` を呼ぶ | 値が無く、`SpaceBitmap` の `kTruncatedDescriptor` の記録が 1 件ある |
| TU-81-12 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Unallocated Space Bitmap の Descriptor Tag の Checksum を壊す | `read()` を呼ぶ | 値が無く、`SpaceBitmap` の記録が 1 件ある |
| TU-81-13 | 物理フォーマットと論理フォーマットを終えた BD-RE で、`metadata_bitmap_file_icb` を partition の長さにする | `read()` を呼ぶ | 値が無く、`MetadataBitmap`・`kContinued` の記録が 1 件ある |
| TU-81-14 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Metadata File の File Entry の読み出しに MEDIUM ERROR を返す | `read()` を呼ぶ | 値が無く、`MetadataBitmap` の `kDeviceIo` の記録が 1 件ある |
| TU-81-15 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Metadata Bitmap File の Space Bitmap Descriptor の読み出しに MEDIUM ERROR を返す | `read()` を呼ぶ | 値が無く、`MetadataBitmap` の `kDeviceIo` の記録が 1 件ある |
| TU-81-16 | 物理フォーマットと論理フォーマットを終えた BD-RE で、`metadata_bitmap_file_icb` を Metadata Mirror File の File Entry の位置にする | `read()` を呼ぶ | 値が無く、`MetadataBitmap` の記録が 1 件ある |
| TU-81-17 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Metadata Partition の `metadata_payload` を無くす | `read()` を呼ぶ | 値が無く、失敗の記録が無い |
| TU-81-18 | 物理フォーマットと論理フォーマットを終えた BD-RE で、使っていないブロックに Allocation Descriptor を持たない File Entry を書き、`metadata_bitmap_file_icb` をそこにする | `read()` を呼ぶ | 値が無く、`MetadataBitmap` の `kCorruptExtentList` の記録が 1 件ある |
| TU-81-19 | 物理フォーマットと論理フォーマットを終えた BD-RE | `read()` を呼ぶ | `metadata_bitmap_lba` が Metadata Bitmap の Space Bitmap Descriptor の物理 LBA、`metadata_bitmap_blocks` が 1 |
| TU-81-20 | 物理フォーマットと論理フォーマットを終えた BD-RE | `read()` を呼ぶ | 正とする側が Metadata File で、作り直さない |
| TU-81-21 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Mirror の Extended File Entry の読み出しに MEDIUM ERROR を返す | `read()` を呼ぶ | 作り直すとし、失敗の記録が無い |
| TU-81-22 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Metadata Partition Map の Metadata Mirror File の位置を Metadata Bitmap File の Extended File Entry にする（区間の列が違う） | `read()` を呼ぶ | 作り直すとする |
| TU-81-23 | 物理フォーマットと論理フォーマットを終えた BD-RE で、Metadata File の Extended File Entry の Descriptor Tag の Checksum を壊し、`resolve_metadata()` の後に読む | `read()` を呼ぶ | 値があり、正とする側が Mirror で、作り直すとし、`read()` が足した失敗の記録が無い |
| TU-81-24 | 物理フォーマットと論理フォーマットを終えた BD-R（Physical Partition の Access Type が 0） | `read()` を呼ぶ | ビットマップを読まずに、partition の全体を区間とする空き領域と、Metadata File の区間の空き領域と、Metadata File の最後の位置を持つ値を返し、失敗を記録しない。`metadata_source` が Metadata File で、`should_rebuild_metadata_copy` が偽 |
| TU-81-25 | TU-81-24 の BD-R で、Metadata File の Extended File Entry の Descriptor Tag の Checksum を壊し、`resolve_metadata()` をせずに読む（正とする側は Metadata File） | 同上 | 値が無く、`MetadataFile` の失敗を記録する |
| TU-81-26 | TU-81-25 と同じく Metadata File の File Entry を壊し、`resolve_metadata()` の後に読む（正とする側は Mirror） | `FreeSpaceReader::read()` を呼ぶ | `metadata_source` が Mirror で、`should_rebuild_metadata_copy` が真 |
| TU-81-27 | TU-81-24 の BD-R で、Mirror の Extended File Entry の Descriptor Tag の Checksum を壊し、`resolve_metadata()` をせずに読む（正とする側は Metadata File） | 同上 | `metadata_source` が Metadata File で、`should_rebuild_metadata_copy` が真で、記録が 0 件 |

## TrackSpace（`track_space.cpp`）

TU-93。BD-R のトラックごとの NWA と空きを持ち、追記の書き先を返してトラックを分割する。

前提の媒体（以下「標準の BD-R」）は、全体 1,024 ブロックで、Track 1 は LBA 0〜127（NWA 32）、Track 2 は LBA 128〜639（NWA 128）、Track 3 は LBA 640〜767（NWA 640）、Track 4 は LBA 768〜1,023（閉じている）。メタデータの目印は LBA 128。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-93-01 | 標準の BD-R | `load()` した後に`free_blocks()`を呼ぶ | 640 を返す（Track 2 の 512 と Track 3 の 128。Track 1 の空きは数えない） |
| TU-93-02 | 標準の BD-R を`load()`した`TrackSpace` | メタデータ用に 3 ECC ブロックを割り当てる | LBA 128 から 3 ECC ブロックを返す |
| TU-93-03 | 標準の BD-R を`load()`した`TrackSpace` | ファイルデータ用に 2 ECC ブロックを割り当て、続けて 1 ECC ブロックを割り当てる | 1 回目は LBA 640、2 回目は LBA 704 を返す |
| TU-93-04 | 標準の BD-R を`load()`した`TrackSpace` | ファイルデータ用に 9 ECC ブロックを割り当てる | LBA 640 から 4 ECC ブロックを返す（Track 3 の空きの分だけ） |
| TU-93-05 | 標準の BD-R を`load()`した`TrackSpace` | メタデータ用に 3 ECC ブロックを割り当てた後に`free_blocks()`を呼ぶ | 544 を返す（640 から 96 ブロック減る） |
| TU-93-06 | 標準の BD-R を`load()`し、メタデータ用に 1 ECC ブロックを割り当てて LBA 128 へ記録した後、LBA 128 を上書き（POW）した`TrackSpace` | `refresh()`した後に、メタデータ用に 1 ECC ブロックを割り当てる | LBA 192 を返す（記録の 32 ブロックと上書きの 32 ブロックだけ進んだドライブの NWA に合わせる。`refresh()`しなければ 160） |
| TU-93-07 | 標準の BD-R で Track 3 を使い切ったもの（NWA 768）を`load()`した`TrackSpace` | ファイルデータ用に 1 ECC ブロックを割り当てる | LBA 384 から 1 ECC ブロックを返す。Track 3 を読むと開始 384・大きさ 256 になる（Track 2 の空き 16 ECC ブロックの後ろ 8 個を分けた） |
| TU-93-08 | 標準の BD-R で Track 2 を使い切ったもの（NWA 640）を`load()`した`TrackSpace` | メタデータ用に 1 ECC ブロックを割り当てる | LBA 640 から 1 ECC ブロックを返す。Track 3 を読むと大きさ 64、Track 4 を読むと開始 704（Track 3 の未記録の空き 4 ECC ブロックの前半 2 個を分けた） |
| TU-93-09 | TU-93-08 で、Track 3 が 1 ECC ブロック記録済み（NWA 672）のもの | メタデータ用に 1 ECC ブロックを割り当てる | LBA 672 から 1 ECC ブロックを返す。Track 3 を読むと大きさ 32（記録済みの部分を NWA で分けた）。Track 4 を読むと開始 672、Track 5 を読むと開始 704 |
| TU-93-10 | 目印のトラックより前に開いたトラックが 3 本、目印のトラックが開いていて、その後ろに開いたトラックが無いもの（開いたトラックが計 4 本） | ファイルデータ用に 1 ECC ブロックを割り当てる | `kNoSpace`で失敗し、トラックの数が変わらない |
| TU-93-11 | 標準の BD-R で Track 2 と Track 3 を使い切ったもの | ファイルデータ用に 1 ECC ブロックを割り当てる | `kNoSpace`で失敗する（メタデータ用が無い） |
| TU-93-12 | 標準の BD-R で Track 3 を使い切り、Track 2 の空きが 1 ECC ブロックのもの | ファイルデータ用に 1 ECC ブロックを割り当てる | `kNoSpace`で失敗する（メタデータ用の空きが 2 ECC ブロックに満たない） |
| TU-93-13 | 標準の BD-R で Track 2 を使い切り、Track 3 の空きが 1 ECC ブロックのもの | メタデータ用に 1 ECC ブロックを割り当てる | `kNoSpace`で失敗する（ファイルデータ用の空きが 2 ECC ブロックに満たない） |
| TU-93-14 | 標準の BD-R で Track 2 を使い切り、Track 3（LBA 640〜703）と Track 4（LBA 704〜767）が開いているもの | メタデータ用に 1 ECC ブロックを割り当て、続けてファイルデータ用に 1 ECC ブロックを割り当てる | メタデータ用は LBA 640、ファイルデータ用は LBA 704 を返す |
| TU-93-15 | 標準の BD-R | メタデータの目印を LBA 5,000 にして`load()`する | `kCorruptExtentList`で失敗する |
| TU-93-16 | 標準の BD-R で`READ DISC INFORMATION`が失敗するもの | `load()`する | 失敗する |
| TU-93-17 | TU-93-07 の前提で、`RESERVE TRACK`が失敗するもの | ファイルデータ用に 1 ECC ブロックを割り当てて失敗した後に、メタデータ用に 16 ECC ブロックを割り当てる | LBA 128 から 16 ECC ブロックを返す（失敗した分割でメタデータ用のトラックの大きさが変わらない） |
| TU-93-18 | TU-93-08 の前提で、メタデータ用に 1 ECC ブロック、ファイルデータ用に 2 ECC ブロックを割り当てて、ファイルデータ用のトラックを使い切ったもの | ファイルデータ用に 1 ECC ブロックを割り当て、失敗した後に、メタデータ用に 1 ECC ブロックを割り当てる | ファイルデータ用は`kNoSpace`で失敗する（新しいメタデータ用のトラックの空きが 2 ECC ブロックに満たない）。メタデータ用は LBA 672 を返す（分割で作ったメタデータ用のトラックが、使い切った後もメタデータ用のまま） |
| TU-93-19 | 標準の BD-R で`READ TRACK INFORMATION`が失敗するもの | `load()`する | 失敗する |
| TU-93-20 | 先頭のトラックが LBA 64 から始まる BD-R | メタデータの目印を LBA 32 にして`load()`する | `kCorruptExtentList`で失敗する |
| TU-93-21 | 標準の BD-R で Track 2 と Track 3 を使い切ったもの | メタデータ用に 1 ECC ブロックを割り当てる | `kNoSpace`で失敗する（ファイルデータ用が無い） |
| TU-93-22 | Track 1〜3 が開いていて、目印のトラック（Track 4）を使い切り、その後ろに未記録の Track 5（4 ECC ブロック）があるもの | メタデータ用に 1 ECC ブロックを割り当てる | `kNoSpace`で失敗する（開いたトラックが 4 本ある） |
| TU-93-23 | TU-93-09 の前提で、`RESERVE TRACK`が失敗するもの | メタデータ用に 1 ECC ブロックを割り当てる | 失敗する（記録済みの部分を分ける段階での失敗） |
| TU-93-24 | TU-93-08 の前提で、`RESERVE TRACK`が失敗するもの | メタデータ用に 1 ECC ブロックを割り当てる | 失敗する（未記録の部分を分ける段階での失敗） |
| TU-93-25 | 標準の BD-R で Track 2 と Track 3 を使い切ったもの | `load()`した後に`free_blocks()`を呼ぶ | 0 を返す（役割のトラックが無い。Track 1 の空きは数えない） |
| TU-93-26 | 標準の BD-R で Track 2 の NWA 200、Track 3 の NWA 700 | `load()`した後に`recorded_blocks()` | 全トラックの記録済みの長さの和（Track 1 の 32、Track 2 の 72、Track 3 の 60、閉じた Track 4 の 256） |
| TU-93-27 | ファイルデータ用のトラックに空きがある BD-R | `has_role(kData)` を呼ぶ | 真 |
| TU-93-28 | ファイルデータ用のトラックの空きをすべて `allocate()` で使った BD-R（メタデータ用のトラックは残る） | `has_role(kData)` を呼ぶ | 偽 |
| TU-93-29 | 標準の BD-R を`load()`した | `confirm(kData)` | 偽。Track 3 の NWA は 640 のまま |
| TU-93-30 | 標準の BD-R を`load()`した後、ドライブの Track 3 の NWA を 672 に進めた | `confirm(kData)`の後に`allocate(kData, 1)` | 真。割り当ての先頭が 672 |
| TU-93-31 | 標準の BD-R を`load()`した後、ドライブの Track 3 を埋めた（NWA が無効になる） | `confirm(kData)`の後に`allocate(kData, 1)` | 真。割り当ての先頭が 640 より前（ファイルデータ用のトラックが Track 3 でなくなる） |
| TU-93-32 | 標準の BD-R を`load()`し、`allocate(kData, 1)`した（ドライブには書いていない） | `confirm(kData)`の後に`allocate(kData, 1)` | 偽。2 回目の割り当ての先頭が 672（計算の NWA を保つ） |

## MetadataReads（`metadata_reads.cpp`）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-117-01 | 離れた 3 つの ECC ブロックのブロックを、LBA の順でない並びで渡す | `prepare()` | `READ(10)`が 3 回で、LBA の昇順 |
| TU-117-02 | 1 つの ECC ブロックの中の 3 ブロック | `prepare()`の後に 3 つを`take()` | `READ(10)`が 1 回で、中身が正しい |
| TU-117-03 | 番号が続く 2 つの ECC ブロックのブロック | `prepare()` | `READ(10)`が 1 回 |
| TU-117-04 | 番号が続き、最大転送量を超える数の ECC ブロックのブロック | `prepare()` | 1 回の`READ(10)`が最大転送量以下 |
| TU-117-05 | 何も渡していない | `take()` | そのブロックだけを読む`READ(10)`が 1 回で、中身が正しい |
| TU-117-06 | 同じ ECC ブロックの、渡していないブロックを読めない | `prepare()`の後に`take()` | 中身が正しい |
| TU-117-07 | 渡したブロックを読めない | `prepare()`の後に`take()` | `kDeviceIo` |
| TU-117-08 | 1 度`take()`したブロック | もう一度`take()` | ディスクから読む（手放している） |
| TU-117-09 | 空の列 | `prepare()` | コマンドを出さない |

## MetadataCommitter / commit_targets_of / write_once_targets_of（`metadata_committer.cpp`）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-83-01 | 物理フォーマットと論理フォーマットを終えた仮想 BD-RE に、ルートの下にディレクトリ dir とファイル file、dir の下にファイル inner を置いたボリューム（以下「標準のボリューム」）。ルートと dir を書き直す要求（以下「標準の要求」）。標準の要求でルートのエントリを 60 個足したもの（内容が File Entry に収まらない）を「外に置く要求」、dir だけを書き直す要求を「dir の要求」とする | `commit()` の後に読み直す | 同じ名前が同じ inode 番号で読め、file の隠しの印が保たれ、解析の失敗が無い |
| TU-83-02 | 標準のボリュームと要求 | `commit()` の後に読み直す | ルートと dir の ICB の位置が変わらない |
| TU-83-03 | 同上 | `commit()` を呼ぶ | File Set Descriptor のブロックが記録の前と同じバイト列 |
| TU-83-04 | 標準のボリュームで、dir の File Entry の Tag Serial Number を 5 にしたもの | `commit()` を呼ぶ | dir の File Entry の Tag Serial Number が 0、Tag Location が dir の位置 |
| TU-83-05 | 標準のボリュームと要求 | `commit()` の後に読み直す | ディスクの Metadata Bitmap が `free_space().metadata` と一致する |
| TU-83-06 | 標準のボリューム。要求の Next UniqueID が 40、ファイル数 7、ディレクトリ数 3 | `commit()` と `close_integrity()` の後に読み直す | LVID が Close で、Next UniqueID・ファイル数・ディレクトリ数が要求の値、Implementation Identifier が `*rurifs`、Free Space Table が `free_space()` の空きのブロック数 |
| TU-83-07 | 標準のボリュームと要求 | `commit()` を呼ぶ | ルートと dir の File Entry のブロックが使用中のまま |
| TU-83-08 | 同上 | `commit()` を呼ぶ | dir の File Entry に埋め込まれた、親を指す FID の Tag Location が dir の位置、ICB がルートの位置 |
| TU-83-09 | 同上 | `commit()` の後に読み直す | 要求に無い inner の ICB の位置が変わらない |
| TU-83-10 | 標準のボリュームで、dir と file を File Entry（Extended File Entry でない）にしたもの | `commit()` の後に読み直す | dir の下に inner が読め、解析の失敗が無い |
| TU-83-11 | 標準のボリュームと外に置く要求。最初に割り当てる ECC ブロックへの `WRITE(12)` が 1 回失敗する | `commit()` を呼ぶ | 成功し、ルートの内容がブロック 32 から始まる（同じ位置に記録し直す）。読み直すとルートの子が 62 個 |
| TU-83-12 | 標準のボリュームと外に置く要求。最初に割り当てる ECC ブロックへの `WRITE(12)` が 3 回（続けて書く 1 回と、書き直しの 2 回）失敗する | `commit()` を呼ぶ | `kDeviceIo` を返し、ブロック 32 が空き。読み直すとルートの子が 2 個で、LVID が Open で Implementation Identifier が `*rurifs` |
| TU-83-13 | 標準のボリュームと外に置く要求。内容を書いた後の `SYNCHRONIZE CACHE` が 1 回失敗する | `commit()` を呼ぶ | 成功し、読み直すとルートの子が 62 個 |
| TU-83-14 | 標準のボリューム。LVID への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返し、空きのブロック数が変わらない |
| TU-83-15 | 標準のボリューム。LVID の `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-16 | LVID の位置に AVDP がある `CommitTargets` | `commit()` を呼ぶ | `kUnknownDescriptor` を返す |
| TU-83-17 | 標準のボリュームで、LVID の Number of Partitions を 1 にしたもの | `commit()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-83-18 | 標準のボリュームで、LVID の Length of Implementation Use を 0 にしたもの | `commit()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-83-19 | 標準のボリュームと外に置く要求。Metadata Bitmap を含む ECC ブロックへの `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返し、空きのブロック数が変わらない。読み直すと記録の前の内容が読める |
| TU-83-20 | 標準のボリュームと外に置く要求。Metadata Bitmap を書いた後の `SYNCHRONIZE CACHE` が 3 回失敗し、読み直しの `READ(10)` も失敗する | `commit()` を呼ぶ | `kDeviceIo` を返し、空きのブロック数が変わらない |
| TU-83-21 | `FreeSpace::metadata_bitmap_blocks` が 0 | `commit()` を呼ぶ | `kNoSpace` を返す |
| TU-83-22 | 標準のボリュームと要求。File Entry を含む ECC ブロックの `READ(10)` が 2 回失敗する | `commit()` を呼ぶ | 成功する（もう一度読む） |
| TU-83-23 | 標準のボリュームと要求。File Entry を含む ECC ブロックへの `WRITE(12)` が 1 回失敗する | `commit()` の後に読み直す | 成功し、ルートの位置が変わらず、解析の失敗が無い |
| TU-83-24 | 標準のボリュームと要求。File Entry を含む ECC ブロックへの `WRITE(12)` が 2 回失敗する | `commit()` を呼び、読み直す | `kDeviceIo` を返し、ルートと dir の File Entry が記録の前と同じバイト列 |
| TU-83-25 | 標準のボリュームと要求。File Entry を含む ECC ブロックの `READ(10)` が 3 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-26 | 標準のボリュームと要求。File Entry を含む ECC ブロックを書いた後の `SYNCHRONIZE CACHE` が 2 回失敗する | `commit()` の後に読み直す | 成功し、ルートの位置が変わらず、解析の失敗が無い |
| TU-83-28 | TU-83-27 で、WARNING の水準を無効にしたもの | `commit()` を呼ぶ | 成功を返す |
| TU-83-29 | 標準のボリュームと外に置く要求。Metadata Bitmap への 2 回目の記録の `WRITE(12)` が 2 回失敗する | `commit()` の後に読み直す | 成功を返し、LVID が Open |
| TU-83-30 | 標準のボリュームと外に置く要求。2 回目の Metadata Bitmap の後の `SYNCHRONIZE CACHE` が 3 回失敗し、読み直しの `READ(10)` も失敗する | `commit()` の後に読み直す | 成功を返し、LVID が Open |
| TU-83-31 | 標準の要求で、dir の ICB の Partition Reference Number を Physical Partition にしたもの | `commit()` を呼ぶ | `kCorruptExtentList` を返す |
| TU-83-32 | 標準の要求で、dir の ICB を Metadata File の外のブロックにしたもの | `commit()` を呼ぶ | `kCorruptExtentList` を返す |
| TU-83-33 | 標準のボリューム。ルートの File Entry の `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-34 | 標準のボリューム。dir の File Entry の `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-35 | 標準の要求で、dir の ICB を何も記録していないブロックにしたもの | `commit()` を呼ぶ | `Error` を返す |
| TU-83-36 | 標準の要求で、dir の ICB を FSD のブロックにしたもの | `commit()` を呼ぶ | `kUnknownDescriptor` を返す |
| TU-83-37 | 標準の要求で、エントリの名前を 300 文字にしたもの | `commit()` を呼ぶ | `Error` を返す |
| TU-83-38 | 標準の要求で、ルートの親の位置を (0, 0) にしたもの | `commit()` を呼ぶ | `Error` を返す |
| TU-83-39 | 空の要求。Next UniqueID が 40 | `commit()` と `close_integrity()` の後に読み直す | 成功し、LVID が Close で Next UniqueID が 40 |
| TU-83-40 | 標準のボリュームと dir の要求。ルートの File Entry の `READ(10)` が失敗する | `commit()` を呼ぶ | 成功を返す（要求に無いディレクトリの File Entry を読まない） |
| TU-83-41 | 標準のボリュームと外に置く要求で、Metadata Partition の空きの ECC ブロックをすべて割り当て済みにしたもの | `commit()` の後に読み直す | Metadata File と Mirror の Extended File Entry の Allocation Descriptor が 1 つのまま長さ 1,024 ブロック。Metadata Partition が 1,024 ブロックで、足した領域が Unallocated Space Bitmap で使用中。ルートの子が 62 個で、解析の失敗が無い |
| TU-83-42 | TU-83-41 で、Metadata File の領域のすぐ後ろの 512 ブロックを使用中にし、データの範囲に 512 ブロックの空きがあるもの | `commit()` の後に読み直す | Metadata File と Mirror の Extended File Entry に、データの範囲の先頭（549,600）を指す 512 ブロックの Allocation Descriptor が足される。解析の失敗が無い |
| TU-83-43 | TU-83-41 で、Physical Partition に空きが無いもの | `commit()` を呼ぶ | `kNoSpace` を返す |
| TU-83-44 | 標準の要求で、ルートのエントリを 25,000 個足したもの（内容が 512 ブロックを超える） | `commit()` の後に読み直す | 成功し、ルートの 25,000 個のエントリをすべて読め、内容のエクステントがどれも 512 ブロック以下 |
| TU-83-45 | TU-83-41 で、Unallocated Space Bitmap への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-46 | TU-83-41 で、Metadata Bitmap への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-47 | TU-83-41 で、Metadata Bitmap File の Extended File Entry の `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-48 | TU-83-41 で、Metadata Bitmap File の Length of Allocation Descriptors を 0 にしたもの | `commit()` を呼ぶ | `kCorruptExtentList` を返す |
| TU-83-49 | TU-83-41 で、Metadata Bitmap File の Extended File Entry への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-50 | TU-83-41 で、伸ばすときの Metadata File の Extended File Entry の `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-51 | TU-83-41 で、Mirror の Extended File Entry への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-52 | TU-83-41 で、伸ばす途中の最初の `SYNCHRONIZE CACHE`（Unallocated Space Bitmap を書いた後）が 3 回失敗し、読み直しの `READ(10)` も失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-53 | TU-83-41 で、Metadata File の ICB Flags の Allocation Descriptor の種別を 3（埋め込み）にしたもの | `commit()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-83-54 | TU-83-42 で、Metadata File の Extended File Entry の Extended Attribute を伸ばし、Allocation Descriptor が 1 つしか入らないようにしたもの（伸ばすと Allocation Descriptor が増える） | `commit()` の後に読み直す | 成功し、Metadata File と Mirror の Extended File Entry の継続が同じ Allocation Extent Descriptor を指し、その Allocation Extent Descriptor に足した 512 ブロックの Allocation Descriptor がある。読み直すと解析の失敗が無い |
| TU-83-55 | TU-83-41 で、Metadata File の最後の Allocation Descriptor の長さを 3FFFF800h にしたもの | `commit()` を呼ぶ | 長さを増やさず、512 ブロックの Allocation Descriptor を足す |
| TU-83-56 | TU-83-42 で、Metadata File の Allocation Descriptor を `long_ad`（16 バイト、ICB Flags の種別 1）にしたもの | `commit()` の後に読み直す | 今の `long_ad` を残し、その後ろにデータの範囲の先頭を指す 512 ブロックの `long_ad` を足す |
| TU-83-57 | 標準のボリュームで、dir の File Entry が `long_ad` 4 つ（Metadata Partition の記録済み・未割付け・Physical Partition の記録済み・Metadata Partition の割付け済みで未記録）を持つもの | `commit()` を呼ぶ | Metadata Partition の記録済みと、割付け済みで未記録のエクステントのブロックだけが空きになる |
| TU-83-58 | 標準のボリュームで、dir の File Entry が 2 ブロックの `short_ad` を持つもの | `commit()` を呼ぶ | その 2 ブロックが空きになる |
| TU-83-59 | 標準のボリュームで、dir の File Entry が 1,820 バイトの Extended Attributes を持つもの | `commit()` を呼ぶ | `kNoSpace` を返し、空きのブロック数が変わらない |
| TU-83-60 | ルートに 60 個のファイルを足し、ルートの内容が File Entry に収まらないボリューム | 60 個のファイルの名前をすべて変える要求（どのブロックも変わるので全体を作り直す）で `commit()` の後に読み直す | ルートの子が 62 個で、解析の失敗が無く、前の内容のブロックが空きになる |
| TU-83-61 | LVID・Metadata Bitmap File を持つ Metadata Partition・Physical Partition を持つ `VolumeLayout` | `commit_targets_of()` を呼ぶ | 各位置が `VolumeLayout` の値 |
| TU-83-62 | LVID を持たない `VolumeLayout` | `commit_targets_of()` を呼ぶ | 値を返さない |
| TU-83-63 | Metadata Bitmap File を持たない `VolumeLayout` | `commit_targets_of()` を呼ぶ | 値を返さない |
| TU-83-64 | Metadata File の ICB が指す Physical Partition が無い `VolumeLayout` | `commit_targets_of()` を呼ぶ | 値を返さない |
| TU-83-65 | Metadata Partition が無い `VolumeLayout` | `commit_targets_of()` を呼ぶ | 値を返さない |
| TU-83-66 | 標準の要求で、ルートのエントリを 1,500 個足したもの（内容が 32 ブロックを超える） | `commit()` の後に読み直す | ルートの子が 1,502 個で、解析の失敗が無い |
| TU-83-67 | 標準のボリューム。標準の要求を 3 回続けて記録する | 3 回目の `commit()` の後に読み直す | 空きの ECC ブロックの数が、1 回目の後と同じ（RAM とディスクの両方） |
| TU-83-68 | TU-83-51 の失敗の後 | 同じ `MetadataCommitter` でもう一度 `commit()` を呼び、読み直す | `kReadOnly` を返し、解析の失敗が無く、ルートが元の位置にある |
| TU-83-69 | TU-83-45 の失敗の後 | 同上 | 同上 |
| TU-83-70 | 標準のボリュームで、Mirror の Extended File Entry の Length of Allocation Descriptors を 0 にし、空き領域を Mirror を作り直すとしたもの | `commit()` を呼ぶ（伸ばさない） | Metadata File と Mirror の Extended File Entry の Allocation Descriptor の領域が同じバイト列になる |
| TU-83-71 | TU-83-41 で、Mirror の Extended File Entry への `WRITE(12)` が 2 回失敗した後、読み直し、Metadata Partition の空きの ECC ブロックをすべて割り当て済みにしたもの | `commit()` を呼ぶ（もう一度伸ばす） | Metadata File と Mirror の Extended File Entry の Allocation Descriptor の領域が同じバイト列になる |
| TU-83-72 | TU-83-41 で、Metadata File の Extended File Entry への `WRITE(12)` が、ASC 0Ch の MEDIUM ERROR で 2 回失敗する | `commit()` を呼ぶ | `Error` の sense が注入したもの |
| TU-83-73 | TU-83-70 で、正とする側（Metadata File）の Extended File Entry の `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-74 | 標準のボリュームで 1 回記録した後、Mirror の Extended File Entry の `READ(10)` が失敗する | 同じ `MetadataCommitter` でもう一度 `commit()` を呼ぶ | 成功を返す |
| TU-83-75 | TU-83-70 で、作り直した後の `SYNCHRONIZE CACHE` が 3 回失敗し、読み直しの `READ(10)` も失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-76 | TU-83-41 で、伸ばしたときの Mirror の Extended File Entry を書いた後の `SYNCHRONIZE CACHE` が 3 回失敗し、読み直しの `READ(10)` も失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-77 | TU-83-70 で、Mirror の Extended File Entry への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-78 | TU-83-43 の失敗の後 | 同じ `MetadataCommitter` でもう一度 `commit()` を呼ぶ | `kNoSpace` を返す |
| TU-83-79 | TU-83-41 で、Metadata File の Extended File Entry への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-80 | TU-83-77 の失敗の後 | 同じ `MetadataCommitter` でもう一度 `commit()` を呼ぶ | 成功し、2 つの Extended File Entry の Allocation Descriptor の領域が同じバイト列 |
| TU-83-81 | 標準のボリュームで、Metadata File の Extended File Entry の Descriptor Tag の Checksum を壊し、空き領域を正とする側が Mirror・作り直すとしたもの | `commit()` を呼ぶ | Metadata File の Extended File Entry を読むと、Descriptor Tag が正しく、File Type が 250、Tag Location が Metadata File の位置で、Allocation Descriptor の領域が Mirror と同じバイト列 |
| TU-83-82 | TU-83-70 と同じ | `commit()` を呼ぶ | Mirror の Extended File Entry を読むと、Descriptor Tag が正しく、File Type が 251、Tag Location が Mirror の位置 |
| TU-83-83 | TU-83-24 の失敗の後 | 同じ `MetadataCommitter` でもう一度 `commit()` を呼ぶ | `kReadOnly` を返す |
| TU-83-84 | 標準のボリューム。LVID への `WRITE(12)` が 1 回失敗する | `commit()` と `close_integrity()` の後に読み直す | 成功し、LVID が Close |
| TU-83-85 | TU-83-24 で、ログを記録する Sink を足したもの | `commit()` を呼ぶ | ERROR の行に ECC ブロックの物理 LBA（25,600）が出る |
| TU-83-86 | 標準のボリューム。Metadata Bitmap を含む ECC ブロックへの `WRITE(12)` が 1 回失敗する | `commit()` の後に読み直す | 成功し、ディスクの Metadata Bitmap が `free_space().metadata` と一致する |
| TU-83-87 | TU-83-41 で、Unallocated Space Bitmap を含む ECC ブロックへの `WRITE(12)` が 1 回失敗する | `commit()` の後に読み直す | 成功し、解析の失敗が無い |
| TU-83-88 | TU-83-41 で、Metadata Bitmap File の Extended File Entry を含む ECC ブロックへの `WRITE(12)` が 1 回失敗する | `commit()` の後に読み直す | 成功し、解析の失敗が無い |
| TU-83-89 | TU-83-41 で、Metadata File の Extended File Entry を含む ECC ブロックへの `WRITE(12)` が 1 回失敗する | `commit()` の後に読み直す | 成功し、解析の失敗が無い |
| TU-83-90 | TU-83-41 で、Mirror の Extended File Entry を含む ECC ブロックへの `WRITE(12)` が 1 回失敗する | `commit()` の後に読み直す | 成功し、解析の失敗が無い |
| TU-83-91 | TU-83-70 で、Mirror の Extended File Entry を含む ECC ブロックへの `WRITE(12)` が 1 回失敗する | `commit()` を呼ぶ | 成功し、2 つの Extended File Entry の Allocation Descriptor の領域が同じバイト列 |
| TU-83-92 | 標準のボリューム。LVID を Open で書いた後の `SYNCHRONIZE CACHE` が 2 回失敗する | `commit()` と `close_integrity()` の後に読み直す | 成功し、LVID が Close（読み直して書けていれば成功） |
| TU-83-93 | TU-83-24 で、2 回目の `WRITE(12)` も失敗した後の読み直しの `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-94 | 標準のボリュームで、外に置く要求の dir にもエントリを 60 個足したもの（2 つのディレクトリの内容を外に置く） | `commit()` の後に読み直す | ルートの子が 62 個、dir の子が 61 個で、解析の失敗が無く、2 つの内容が同じ ECC ブロック（ブロック 32〜63）にある |
| TU-83-95 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ） | `allocate_data(5)` を呼ぶ | データの範囲に連続する 5 ECC ブロックの run 1 つを返し、そのブロックが空きでなくなる |
| TU-83-96 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）で、データの範囲の ECC ブロックが 1 つおきに空いているもの | `allocate_data(2)` を呼ぶ | データの範囲の 1 ECC ブロックの run を 2 つ返す |
| TU-83-97 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）で、データの範囲の ECC ブロックがすべて使われているもの | `allocate_data(1)` を呼ぶ | データの範囲より前（メタデータの範囲の後ろ側）の run を返す |
| TU-83-98 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ） | 空きの ECC ブロックより多い数で `allocate_data()` を呼ぶ | `kNoSpace` を返し、空きの ECC ブロックの数が変わらない |
| TU-83-99 | TU-83-24 で記録を止めた後 | `allocate_data()`・`write_data()`・`discard_data()` を呼ぶ | 前の 2 つは `kReadOnly` を返し、`discard_data()` は空きを変えない |
| TU-83-100 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。`allocate_data(5)` の割り当て（最大転送量 128 ブロックを超える） | 5 ECC ブロックの内容で `write_data()` を呼ぶ | 成功し、割り当てた位置から読むと書いた内容 |
| TU-83-101 | TU-83-100 で、割り当ての先頭への `WRITE(12)` が 1 回失敗する | `write_data()` を呼ぶ | 成功し、割り当てた位置から読むと書いた内容（ECC ブロックごとに記録し直す） |
| TU-83-102 | TU-83-100 で、割り当ての先頭への `WRITE(12)` が 3 回失敗する | `write_data()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-103 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。`allocate_data(1)` の割り当て | `discard_data()` を呼ぶ | そのブロックが空きに戻る |
| TU-83-104 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。`write_data()` で書いた 2 ECC ブロックを指すエクステント（長さ 70,000 バイト）で file を書き直す要求 | `commit()` の後に読み直す | 成功し、file のエクステントが書いた位置を指し、サイズが 70,000、読み直した空きでそのブロックが使用中 |
| TU-83-105 | TU-83-104 の後、file を別の 1 ECC ブロックへ書き直し、前の 2 ECC ブロックを空きに戻す範囲に入れた要求 | `commit()` の後に読み直す | 前の 2 ECC ブロックが、RAM と読み直した空きの両方で空き |
| TU-83-106 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。Next UniqueID を持たない要求 | `commit()` の後に LVID を読む | Next UniqueID が記録の前の値のまま |
| TU-83-107 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）で、Metadata Partition に空きが無く、Metadata File も伸ばせないもの（TU-83-43 と同じ）。File Entry に入らない数（200 個）のエクステントを持つ file の要求 | `commit()` を呼ぶ | `kNoSpace` を返し（Allocation Extent Descriptor を置けない）、file の File Entry が記録の前と同じ |
| TU-83-108 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。ICB が Metadata Partition にない file を書き直す要求 | `commit()` を呼ぶ | `kCorruptExtentList` を返し、LVID を書かない |
| TU-83-109 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。file の File Entry の `READ(10)` が失敗する | file を書き直す要求で `commit()` を呼ぶ | `kDeviceIo` を返し、LVID を書かない |
| TU-83-110 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。`write_data()` で書いた 1 ECC ブロックと、続く 64 KiB の `kNotAllocated` の 2 エクステントで file を書き直す要求 | `commit()` の後に読み直す | 成功し、file のエクステントが記録済みと `kNotAllocated` の 2 つで、サイズが 128 KiB |
| TU-83-111 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。Unallocated Space Bitmap の 5・6・9 番目のブロックのビットをすべて使用中にして読み直した。その 3 つのブロックのビットにかかる範囲を空きに戻す要求 | `commit()` の後に読み直す | 3 つのブロックのビットにかかる範囲が、読み直した空きで空き（続くブロックをまとめて書き、離れたブロックは別に書く） |
| TU-83-112 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。`write_data()` で書いた 1 ECC ブロックを指す file を書き直す要求。そのビットを持つ Unallocated Space Bitmap の ECC ブロックへの `WRITE(12)` がすべて失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-113 | TU-83-104 の後、file の 1 ECC ブロックを空きに戻す範囲に入れ、データを割り当てていない要求。その範囲のビットを持つ Unallocated Space Bitmap の ECC ブロックへの `WRITE(12)` がすべて失敗する | `commit()` の後に読み直す | 成功を返し（切り替えた後の失敗）、RAM ではその ECC ブロックが空き、読み直した空きでは使用中のまま |
| TU-83-114 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。file の File Entry が、Metadata Partition の中の Allocation Extent Descriptor を指す種別 3 の `short_ad` を持つ | file を書き直す要求で `commit()` を呼び、読み直す | 成功し、file のエクステントが要求のとおりで、今の Allocation Extent Descriptor のブロックが Metadata Partition の空きに戻る |
| TU-83-115 | 標準のボリューム。File Entry と Allocation Extent Descriptor 1 つに入らない数（400 個）の、互いに続かない種別 0 のエクステントを持つ file の要求 | `commit()` を呼び、読み直す | 400 個のエクステントが要求のとおりに読め、解析の失敗が無く、File Entry の継続が指す Allocation Extent Descriptor のブロックが Metadata Partition で使用中 |
| TU-83-116 | 標準のボリューム。file の File Entry の継続（種別 3 の `long_ad`）が Physical Partition を指す | file を書き直す要求で `commit()` を呼ぶ | `kUnsupportedFormat` を返し、LVID が記録の前と同じ |
| TU-83-117 | 標準のボリューム。file の Extended File Entry の Extended Attribute が長く（1,824 バイト）、Allocation Descriptor が 1 つも入らない | エクステントを 2 つ持つ file の要求で `commit()` を呼ぶ | `kNoSpace` を返し、file の File Entry が記録の前と同じ |
| TU-83-118 | 標準のボリューム。file の File Entry の継続が、自分自身を継続に持つ Allocation Extent Descriptor を指す（連鎖が終わらない） | file の要求で `commit()` を呼ぶ | `kUnsupportedFormat` を返し、LVID を書かない |
| TU-83-119 | 標準のボリューム。file の File Entry の継続が、Metadata Partition の中で Metadata File の範囲の外を指す | file の要求で `commit()` を呼ぶ | `kCorruptExtentList` を返し、LVID を書かない |
| TU-83-120 | 標準のボリューム。file の File Entry の継続が、dir の File Entry を指す | file の要求で `commit()` を呼ぶ | `kUnsupportedFormat` を返し、LVID を書かない |
| TU-83-121 | 標準のボリューム。file の File Entry の継続が、何も記録していない Metadata Partition のブロックを指す | file の要求で `commit()` を呼ぶ | 記述子の検証の失敗（`kTagLocationMismatch`）を返し、LVID を書かない |
| TU-83-122 | 標準のボリューム。Physical Partition の 1 ECC ブロックを割り当てた | file の内容をその ECC ブロックの前 16 ブロックに置き、後ろ 16 ブロックを `CommitRequest::unused_data` に入れた要求で `commit()` を呼び、読み直す | その 16 ブロックが記録の後の空き領域と再マウントした後の空き領域で空きで、前の 16 ブロックは使用中 |
| TU-83-123 | 標準のボリューム。250 個（続きがある AED 1 つに入る 125 個 × 2）の、互いに続かない種別 0 のエクステントを持つ file の要求 | `commit()` を呼び、読み直す | File Entry から辿る Allocation Extent Descriptor の連鎖が 2 つ以下で、読み直すとエクステントの数が要求と同じ |
| TU-83-125 | `kStreaming` の `MetadataCommitter`。Real Time Streaming Feature の Current と SW がどちらも真のイメージ。2 ECC ブロックの run を割り当てた | `write_data()` を呼ぶ | 成功し、仮想ディスクが受け付けた Streaming の `WRITE(12)` の開始位置が run の LBA と一致する |
| TU-83-126 | `kVerified` の `MetadataCommitter`。同じイメージ。2 ECC ブロックの run を割り当てた | `write_data()` を呼ぶ | 成功し、Streaming の `WRITE(12)` が無い |
| TU-83-127 | `kStreaming` の `MetadataCommitter`。同じイメージ。run の最初の `WRITE(12)` に MEDIUM ERROR を注入した | `write_data()` を呼び、読み直す | 成功し、Streaming の `WRITE(12)` が無く（記録し直しは Streaming 0）、書いた内容が読める |
| TU-83-128 | `kStreaming` の `MetadataCommitter`。同じイメージ。`write_data()` で file の内容を書いた | その run を指す file の要求で `commit()` を呼ぶ | Streaming の `WRITE(12)` の開始位置が、`write_data()` の run の LBA だけ |
| TU-83-129 | UTC からの差 540 の `MetadataCommitter`。`FileRewrite::times` の 3 つの日時を決まった時点にした file の要求 | `commit()` を呼び、file の File Entry を読む | 3 つの日時が Type 1・TimeZone 540 で、その時点を表す |
| TU-83-130 | 差 540。dir の File Entry の日時を Type 1・TimeZone 0 で記録したボリューム | dir の要求で `commit()` を呼ぶ | dir の日時が TimeZone 540 になり、表す時点は変わらない |
| TU-83-131 | 差 540。dir の File Entry の更新日時の月を 13（範囲外）で記録したボリューム | dir の要求で `commit()` を呼ぶ | その更新日時のバイト列が変わらない |
| TU-83-132 | 差 540 | `commit()` を呼ぶ前と後の時刻の間で、LVID を読む | Recording Date and Time が Type 1・TimeZone 540 で、前と後の時刻の間を表す |
| TU-83-133 | 差 540。file の File Entry のアクセス・更新・属性変更日時の月を 13（範囲外）で記録したボリューム。`FileRewrite::times` の 3 つの `*_invalid` を真にした file の要求 | `commit()` を呼び、file の File Entry を読む | 3 つの日時の月が 13 のまま |
| TU-83-134 | 差 540。dir の File Entry の更新日時の TimeZone を 1500（範囲外）で記録したボリューム | dir の要求で `commit()` を呼ぶ | その更新日時のバイト列が変わらない |
| TU-83-135 | 差 540。TU-83-70 と同じ（Mirror を作り直すボリューム） | `commit()` を呼ぶ | Metadata File と Mirror の Extended File Entry の日時が、どちらも Type 1・TimeZone 540 |
| TU-83-136 | 差 540。file の File Entry の更新日時の TimeZone を 1500（範囲外）で記録したボリューム。`FileRewrite::times` の更新日時をその欄を読んだ値にし、アクセス・属性変更日時を別の時点にした要求 | `commit()` を呼び、file の File Entry を読む | 更新日時のバイト列が変わらない |
| TU-83-137 | 差 540。TU-83-70 で、正とする側（Metadata File）の Extended File Entry を含む ECC ブロックへの `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す（記録し直した正とする側を書けない） |
| TU-83-138 | `FileRewrite::owner` を mode 0640・uid 1000・gid 100 にした file の要求 | `commit()` を呼び、file の File Entry を読む | uid・gid がその値で、Permissions 欄の rwx が 0640 |
| TU-83-139 | 差 540。dir の要求の `DirectoryRewrite::owner` を mode 0700・uid 7・gid 8 にし、`times` を決まった時点にした | `commit()` を呼び、dir の File Entry を読む | uid・gid・Permissions 欄の rwx がその値で、更新日時がその時点 |
| TU-83-140 | 差 540。TU-83-81 と同じ（Mirror を正として Metadata File を作り直すボリューム） | `commit()` を呼ぶ | 正とする側の Mirror の Extended File Entry の日時も Type 1・TimeZone 540 で記録し直される |
| TU-83-141 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。`allocate_data(1)` の割り当てを使用中と書く範囲に入れた要求 | `commit()` の後に読み直す | その ECC ブロックが空きでない |
| TU-83-142 | 標準のボリューム | `data_area()` を呼ぶ | Physical Partition の番号・0・ブロック数を返す |
| TU-83-143 | 標準のボリューム。`created` にファイル 1 つ（UniqueID 200）、ルートの書き直しに添字で指すエントリ | `commit()` の後に読み直す | 戻り値の位置に Extended File Entry（File Type 5、UniqueID 200）があり、ルートの FID がそこを指す |
| TU-83-144 | 同上 | 同上 | 作った File Entry のブロックが Metadata Bitmap で使用中 |
| TU-83-145 | `created` にディレクトリ 1 つ、親を指す添字 | 同上 | 作ったディレクトリの内容が親を指す FID 1 つ |
| TU-83-146 | `created` にシンボリックリンク（`../a`） | 同上 | embedded data の Path Component の列を `decode_pathname()` すると `../a` |
| TU-83-147 | `created` のファイルの生成日時を指定 | 同上 | Extended File Entry の 4 つの日時が指定どおり |
| TU-83-148 | `removed` に file（File Entry とデータのブロック） | 同上 | File Entry のブロックが Metadata Bitmap で空き、データのブロックが Unallocated Space Bitmap で空き |
| TU-83-149 | `removed` にディレクトリ（内容をブロックに持つ） | 同上 | 内容のブロックが空き |
| TU-83-150 | `removed` の File Entry の `READ(10)` が失敗する | `commit()` | `Error` を返し、ディスクは変わらない（LVID を Open にしない） |
| TU-83-151 | `entries` に embedded data のファイル（File Link Count 3） | 読み直す | File Link Count が 3、Allocation Descriptor の領域が変わらない |
| TU-83-152 | ディレクトリの書き直しに `link_count` 5 | 読み直す | File Link Count が 5 |
| TU-83-153 | 2 つのディレクトリの書き直し（物理 LBA の大きいほうに `switches_first`）。小さいほうの ECC ブロックへの `WRITE(12)` を失敗させる | `commit()` | 大きいほうが切り替わっている（先に切り替える） |
| TU-83-154 | `created` の Metadata Partition の空きが無い（伸ばせない） | `commit()` | `kNoSpace` |
| TU-83-155 | `created` のシンボリックリンクのリンク先が空 | `commit()` | `kInvalidOption` |
| TU-83-156 | `removed` の File Entry の位置が Metadata Partition に無い | `commit()` | `Error` を返す |
| TU-83-157 | File Entry と Allocation Extent Descriptor 1 つに入らない数のエクステントを記録した file を、`removed` にする | `commit()` の後に読み直す | file の Allocation Extent Descriptor のブロックが空き |
| TU-83-158 | 前提 TU-83-157 の file の Allocation Extent Descriptor の `READ(10)` が失敗する | file を `removed` にして `commit()` | `Error` を返す |
| TU-83-159 | `entries` の File Entry の位置が Metadata Partition に無い | `commit()` | `Error` を返す |
| TU-83-160 | 標準のボリュームで、dir の File Entry の Extended Attribute を、`long_ad` が 1 つだけ入る長さにしたもの。dir に、内容が 512 ブロックを超える数のエントリを足す要求 | `commit()` の後に読み直す | 成功し、dir の File Entry の継続が Allocation Extent Descriptor を指し、dir のすべてのエントリを読める |
| TU-83-161 | TU-83-160 の後 | dir のエントリを 1 つにする要求で `commit()` の後に読み直す | 前の Allocation Extent Descriptor のブロックと、それが指していた内容のブロックが Metadata Bitmap で空き |
| TU-83-162 | TU-83-160 の後 | dir を `removed` にする要求で `commit()` の後に読み直す | dir の Allocation Extent Descriptor のブロックと、それが指していた内容のブロックが Metadata Bitmap で空き |
| TU-83-163 | TU-83-160 の後、dir の Allocation Extent Descriptor の `READ(10)` が失敗する | dir を書き直す要求で `commit()` を呼ぶ | `Error` を返す |
| TU-83-164 | 標準のボリューム。File Entry に入らない数のエクステントを持つ file の要求 | `commit()` の後に読み直す | 記録した Allocation Extent Descriptor の Previous Allocation Extent Location が 0 |
| TU-83-165 | TU-83-54 の後、Metadata Partition の空きの ECC ブロックをすべて割り当て済みにしたもの | TU-83-54 の要求よりエントリが 1 つ多い要求で `commit()` の後に読み直す | 成功し、同じ Allocation Extent Descriptor にもう 1 つ 512 ブロックの Allocation Descriptor がある |
| TU-83-166 | TU-83-54 で、Physical Partition に、足す 512 ブロックのほかに空きの ECC ブロックが無いもの（Allocation Extent Descriptor を置けない） | `commit()` を呼ぶ | `kNoSpace` を返し、Physical Partition の空きのブロック数が変わらない |
| TU-83-167 | TU-83-54 で、Allocation Extent Descriptor への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-168 | 標準のボリュームで、`FreeSpace::metadata_bitmap_blocks` を 0 にし（伸ばすと Metadata Bitmap が今の領域に入らない）、Metadata Partition の空きの ECC ブロックをすべて割り当て済みにしたもの | `commit()` の後に読み直す | 成功し、Metadata Bitmap File の Allocation Descriptor が新しい領域を指し、その Space Bitmap Descriptor の Tag Location が新しい領域の先頭で、読み直した Metadata Partition の空きが `free_space().metadata` と一致する |
| TU-83-169 | TU-83-168 で、Physical Partition に、足す 512 ブロックのほかに空きの ECC ブロックが無いもの | `commit()` を呼ぶ | `kNoSpace` を返す |
| TU-83-170 | TU-83-168 で、新しい Metadata Bitmap の領域への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-171 | TU-83-165 の前提で、伸ばすときの Metadata File の Allocation Extent Descriptor の `READ(10)` が失敗する | TU-83-165 と同じ要求で `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-172 | TU-83-54 で、Metadata File の Allocation Descriptor を `long_ad` にしたもの | `commit()` の後に読み直す | 成功し、Metadata File の Extended File Entry の継続が `long_ad` で Allocation Extent Descriptor を指す |
| TU-83-173 | TU-83-41 で、Metadata File の Length of Allocation Descriptors を Extended Attributes 欄の後ろの残りすべてにしたもの（今の Allocation Descriptor の後ろはゼロ） | `commit()` の後に読み直す | 成功し、Extended File Entry の Allocation Descriptor は長さを増やした 1 つだけ（長さ 0 の項目で列を終える） |
| TU-83-174 | TU-83-54 で、Metadata File の Extended File Entry の継続が、`short_ad` で埋まった Allocation Extent Descriptor を指すもの | `commit()` の後に読み直す | 成功し、その Allocation Extent Descriptor の最後が新しい Allocation Extent Descriptor を指す継続で、新しいほうに足した Allocation Descriptor がある |
| TU-83-175 | TU-83-41 で、Metadata File の Extended File Entry の Extended Attribute を伸ばし、Allocation Descriptor が 1 つも入らないもの | `commit()` を呼ぶ | `kNoSpace` を返す |
| TU-83-176 | TU-83-54 で、`FreeSpace::metadata_bitmap_blocks` を 0 にし、Physical Partition に、足す 512 ブロックと Allocation Extent Descriptor の ECC ブロックのほかに空きが無いもの | `commit()` を呼ぶ | `kNoSpace` を返し、Physical Partition の空きのブロック数が変わらない |
| TU-83-177 | TU-83-160 の dir で、内容（後ろに 16 バイトに満たない隙間を残す FID を伸ばした長さ）がちょうど 1,024 ブロックになる数のエントリを足し、Metadata Partition と Physical Partition に、512 ブロックの領域 2 つのほかに空きが無いもの（Allocation Extent Descriptor を置けない） | `commit()` を呼ぶ | `kNoSpace` を返す |
| TU-83-178 | TU-83-174 で、新しい Allocation Extent Descriptor への `WRITE(12)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返し、今の Allocation Extent Descriptor がディスク上で変わらない |
| TU-83-179 | TU-83-54 で、Metadata File の Extended File Entry の継続が、`short_ad` 252 個（最後の 1 枠が空き）の Allocation Extent Descriptor を指すもの | `commit()` の後に読み直す | 成功し、その Allocation Extent Descriptor の 252 個の Allocation Descriptor は元の位置のままで、空いていた枠が新しい Allocation Extent Descriptor を指す継続になり、新しいほうには足した Allocation Descriptor だけがある |
| TU-83-180 | TU-83-41 で、Metadata File の Extended File Entry に、入る数 − 1 個の Allocation Descriptor があるもの（伸ばすと Allocation Descriptor が増える） | `commit()` の後に読み直す | 成功し、Extended File Entry の Allocation Descriptor は元の位置のままで、最後の枠が Allocation Extent Descriptor を指す継続になり、その Allocation Extent Descriptor には足した Allocation Descriptor だけがある |
| TU-83-181 | TU-83-168 | `commit()` の後に読み直す | 移す前の Metadata Bitmap のブロックが、読み直した Physical Partition の空きで空き |
| TU-83-182 | TU-83-168 | `commit()` の後に読み直す | 新しい Metadata Bitmap の ECC ブロックのうち、Space Bitmap Descriptor のブロックが使用中で、残りが読み直した Physical Partition の空きで空き |
| TU-83-183 | TU-83-168 | `commit()` の後に読み直す | 読み直した`FreeSpace::metadata_bitmap_blocks`が、`commit()` の後の`free_space().metadata_bitmap_blocks`と同じ |
| TU-83-184 | TU-83-168 で、移す前の Metadata Bitmap のビットを持つ Unallocated Space Bitmap のブロックへの書き込みが失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-185 | 標準のボリュームで、file の要求のエクステントが「位置 0・長さ 2048 の記録済み」と「位置 2048・長さ 64 KiB の割り当て済み・未記録」、Information Length 5 | `commit()` の後に読み直す | file の File Entry の Allocation Descriptor の長さが 5 と 64 KiB |
| TU-83-186 | 標準のボリュームで、file の要求のエクステントが「位置 0・長さ 4096 の割り当て済み・未記録」、Information Length 100 | `commit()` の後に読み直す | file の File Entry の Allocation Descriptor が、長さ 100 の種別 1 と、1 ブロック後ろからの長さ 2048 の種別 1 |
| TU-83-187 | TU-83-174 の前提で、Metadata File の連鎖の最初の Allocation Extent Descriptor が、Allocation Descriptor・長さ 0 の項目・継続を持ち、継続の先の Allocation Extent Descriptor に Allocation Descriptor があるもの | `commit()` を呼ぶ | `kUnsupportedFormat` を返す |
| TU-83-188 | TU-83-174 の前提で、Metadata File の連鎖の最初の Allocation Extent Descriptor が継続だけを持ち、その先の Allocation Extent Descriptor に Allocation Descriptor があるもの | `commit()` の後に読み直す | 成功し、最初の Allocation Extent Descriptor は継続だけのまま |
| TU-83-189 | 標準のボリュームで、file の要求のエクステントが「位置 0・長さ 2048 の割り当て済み・未記録」、Information Length 100 | `commit()` の後に読み直す | file の File Entry の Allocation Descriptor が、長さ 100 の種別 1 だけ |
| TU-83-190 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）で、データの範囲の先頭の 2 ECC ブロックが空き、その後は 1 つおきに空いているもの | `allocate_data(3)` を呼ぶ | データの範囲の先頭の 2 ECC ブロックの run と、1 ECC ブロックの run の 2 つを返す |
| TU-83-191 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）で、データの範囲の ECC ブロックがすべて使われているもの | `allocate_data(2)` を呼ぶ | データの範囲より前の、続いた 2 ECC ブロックの run 1 つを返す |
| TU-83-192 | 論理フォーマットを終えた仮想 BD-R で、ルートの下にディレクトリ dir を作る要求 | `commit()` の後に読み直す | dir が読め、Metadata File の最後の位置が前より後ろにある |
| TU-83-193 | TU-83-192 と同じ | `commit()` を呼ぶ | 記録済みの位置への WRITE(12)（上書き）の ECC ブロックが、LVID・Metadata File・Mirror・ルートの File Entry を含むものだけ |
| TU-83-194 | TU-83-192 と同じ | `commit()` と `close_integrity()` の後に LVID を読む | Close で、Free Space Table が FFFFFFFFh のまま。Size Table の Metadata Partition の値が、読み直した Metadata Partition のブロック数 |
| TU-83-195 | TU-83-192 と同じ | `commit()` を呼ぶ | Track 2 への追記の WRITE(12) がすべて、Track 2 への上書きの WRITE(12) より前に出る |
| TU-83-196 | BD-R の標準のボリューム（dir・file・inner を `commit()` で作ったもの）で、dir の子 inner の名前を変える要求（Metadata File を伸ばさない） | `commit()` を呼ぶ | 上書きの WRITE(12) が 1 回（dir の File Entry の ECC ブロック。LVID は前の `commit()` で Open になっている） |
| TU-83-197 | BD-R の標準のボリュームで、dir の子 inner を除く要求 | `commit()` の後に読み直す | dir の子に inner が無い。dir の File Entry の内容に Deleted のビットを持つ FID が無い |
| TU-83-198 | BD-R の標準のボリュームで、別の名前の dir を作る要求を 2 回続ける | `commit()` を 2 回呼ぶ | 2 回目の追記の最初の LBA が、1 回目の追記の最後の LBA より後ろ |
| TU-83-199 | BD-R の標準のボリュームで、`commit()` を呼んだ後 | 続けて `commit()` を呼ぶ | 追記した File Entry の位置が、呼ぶ前のドライブの NWA 以降。読み直した木に解析の失敗が無い |
| TU-83-200 | BD-R の標準のボリュームで、最初の追記の WRITE(12) が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-201 | TU-83-200 の後に、要求を変えずに `commit()` を呼ぶ | `commit()` の後に読み直す | 成功し、新しい子が読め、解析の失敗が無い |
| TU-83-202 | BD-R の標準のボリュームで、ルートの File Entry の ECC ブロックへの WRITE(12) が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返し、続けて `commit()` を呼ぶと `kReadOnly` を返す |
| TU-83-203 | TU-83-192 と同じ | `commit()` の後に読み直す | Metadata File のエクステントが 1 つのまま（追記の領域が直前に続く） |
| TU-83-204 | BD-R の標準のボリュームで、dir を作る要求と、ルートに子を足す要求を別々の `commit()` で出す | 両方の後に読み直す | どちらも読め、1 回目の領域のブロックの内容が 2 回目の前後で変わらない |
| TU-83-205 | 追記型の `MetadataCommitter` | `free_blocks()` を呼ぶ | 同じ前提で `TrackSpace::load()` した `TrackSpace::free_blocks()` と同じ値（Track 1 を数えない） |
| TU-83-206 | BD-RE の標準のボリューム | `free_blocks()` を呼ぶ | `free_space().physical.free_blocks()` と同じ値 |
| TU-83-207 | TU-83-192 と同じ | `commit()` の後に `free_blocks()` を呼ぶ | メタデータ用のトラックの NWA が進んだブロック数だけ、前より小さい |
| TU-83-208 | BD-R の標準のボリュームで、file を除く要求 | `commit()` の後、`free_space().metadata` の空きを調べる | 空きが 0 のまま（空きに戻らない） |
| TU-83-209 | 論理フォーマットを終えた仮想 BD-R（Metadata Bitmap File が無い） | `write_once_targets_of()` を呼ぶ | 値を返し、Metadata Bitmap File の位置が 0 |
| TU-83-210 | TU-83-209 で、LVID が無いもの | `write_once_targets_of()` を呼ぶ | `std::nullopt` を返す |
| TU-83-211 | TU-83-209 と同じ | `commit_targets_of()` を呼ぶ | `std::nullopt` を返す |
| TU-83-212 | 論理フォーマットを終えた仮想 BD-R で、ルートの File Entry の `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-213 | TU-83-212 の前提で、LVID を含む ECC ブロックへの WRITE(12) が 2 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-214 | TU-83-212 の前提で、Metadata File の File Entry を含む ECC ブロックへの WRITE(12) が 2 回失敗する | `commit()` を 2 回呼ぶ | 1 回目が `kDeviceIo`、2 回目が `kReadOnly` を返す |
| TU-83-215 | TU-83-212 の前提で、Metadata File の File Entry の `READ(10)` が失敗する | `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-217 | TU-83-216 で、Logger の水準が ERROR | `commit()` を呼ぶ | 成功し、ログに何も出ない |
| TU-83-218 | TU-83-212 の前提で、`commit()` の終わりの読み直し（READ DISC INFORMATION）が 1 回失敗する | 続けて別の要求で `commit()` を呼ぶ | 成功し、読み直した木に新しい子があり、解析の失敗が無い |
| TU-83-219 | TU-83-218 で、読み直し（READ DISC INFORMATION）が失敗し続ける | 続けて `commit()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-220 | TU-83-212 の前提で、ルートに 40 個のファイルを作る要求（1 ECC ブロックに入らない数の File Entry） | `commit()` の後に読み直す | 成功し、ルートの子が 40 個で、解析の失敗が無い |
| TU-83-221 | TU-83-212 の前提で、メタデータの位置を含むトラックが最後の記録済みトラックで、後ろに空きのあるトラックが無い | `commit()` を呼ぶ | `kNoSpace` を返す |
| TU-83-222 | 論理フォーマットを終えた仮想 BD-R で、ルートにファイルを 1 つ作る要求 | 名前を変えて `commit()` を 300 回続け、読み直す | 300 回すべて成功し、ルートの子が 300 個で、解析の失敗が無い |
| TU-83-223 | 論理フォーマットを終えた仮想 BD-R の `MetadataCommitter` | `is_write_once()` を呼ぶ | 真 |
| TU-83-224 | TU-83-223 の BD-R | `allocate_data(session, 2)` を呼ぶ | 戻りの ECC ブロック数の和が 2。先頭の LBA（`free_space().physical.lba_of()`）がファイルデータ用トラックの NWA。`READ TRACK INFORMATION`のほかにコマンドを出さない |
| TU-83-225 | TU-83-223 の BD-R で、`allocate_data(session, 1)` を呼んだ後 | `allocate_data(session, 1)` を呼ぶ | 先頭の LBA が 1 回目の戻りの終わりの次 |
| TU-83-226 | TU-83-224 の後 | `free_blocks()` を呼ぶ | 割り当て前より、割り当てた ECC ブロック × 32 だけ減っている |
| TU-83-227 | TU-83-224 の後 | `write_data()` で 2 ECC ブロックを書き、`commit()` を呼ぶ | 成功し、割り当てた LBA から書いた内容を読める |
| TU-83-228 | ファイルデータ用トラックの空きの ECC ブロック数より多く、それにメタデータ用トラックの空きの ECC ブロック数の半分（切り捨て）を足した数以下 | `allocate_data(session, 数)` を呼ぶ | 成功し、ファイルデータ用トラックの終わりまでの run と、メタデータ用トラックの後ろ側の run に分かれる（メタデータ用トラックの NWA は変わらない） |
| TU-83-229 | `TrackSpace::free_blocks()` を超える ECC ブロック数 | `allocate_data(session, 数)` を呼ぶ | `kNoSpace`、`free_blocks()` は変わらない |
| TU-83-230 | TU-83-223 の BD-R で、`allocate_data(session, 1)` を呼んだ後 | `discard_data()` にその戻り（書いていない割り当て）を渡し、`allocate_data(session, 1)` を呼ぶ | `allocate_data()` の前に `READ DISC INFORMATION` を出し（全トラックの読み直し）、先頭の LBA が 1 回目と同じで、`free_space().physical.free_blocks()` が変わらない |
| TU-83-231 | TU-83-224 の後、`write_data()` の `WRITE(12)` が失敗し続ける | `write_data()` を呼び、`WRITE(12)` を直し、`allocate_data(session, 2)` を呼ぶ | `write_data()` は失敗し、次の `allocate_data()` の先頭の LBA は TU-83-224 と同じ |
| TU-83-232 | TU-83-223 の BD-R | 割り当て用の `DeviceSession` なしの `allocate_data(1)` を呼ぶ | `kNotSupported` |
| TU-83-233 | 記録を止めた後の BD-R | `allocate_data(session, 1)` を呼ぶ | `kReadOnly`、ドライブにコマンドを出さない |
| TU-83-234 | 論理フォーマットを終えた仮想 BD-RE | `allocate_data(session, 1)` と `allocate_data(1)` を、別の割り当てとして 1 回ずつ呼ぶ | どちらも成功し、先頭の LBA は 2 回で重ならず、データの範囲の中にある |
| TU-83-235 | 論理フォーマットを終えた仮想 BD-RE の `MetadataCommitter` | `is_write_once()` を呼ぶ | 偽 |
| TU-83-236 | TU-83-224 の後、まとめての `WRITE(12)` が 1 回だけ失敗する | `write_data()` を呼び、`allocate_data(session, 1)` を呼ぶ | `write_data()` は成功し、`allocate_data()` の前に `READ DISC INFORMATION` を出す（全トラックの読み直し） |
| TU-83-237 | TU-83-236 と同じ前提の後（`TrackSpace` の NWA が古い）で、`READ TRACK INFORMATION` が失敗する | `allocate_data(session, 1)` を呼ぶ | `kDeviceIo`（`refresh()` の `Error`） |
| TU-83-238 | TU-83-223 の BD-R。ファイルデータ用トラックの空きより 1 ECC ブロック多い数を要求し、`RESERVE TRACK` が失敗する | `allocate_data(session, 数)` を呼ぶ | `kDeviceIo` |
| TU-83-239 | `kVnr` の `MetadataCommitter`（VNR は Verify Not Required）。BD Write Feature が Current で SVNR (Supports Verify Not Required) が 1 の BD-R。2 ECC ブロックの run を割り当てた | `write_data()` を呼ぶ | 成功し、仮想ディスクが受け付けた VNR の `WRITE(12)` の開始位置が run の LBA と一致し、Streaming の `WRITE(12)` が無い |
| TU-83-240 | TU-83-239 の前提で、run の最初の `WRITE(12)` に MEDIUM ERROR を注入した | `write_data()` を呼び、読み直す | 成功し、VNR の `WRITE(12)` が無く（記録し直しは VNR 0）、書いた内容が読める |
| TU-83-241 | TU-83-223 の BD-R で、`allocate_data(session, 1)` を呼んだ後 | 空の run の列を `discard_data()` に渡し、`allocate_data(session, 1)` を呼ぶ | `READ DISC INFORMATION` を出さず（全トラックを読み直さない）、先頭の LBA が 1 回目の戻りの終わりの次 |
| TU-83-242 | TU-83-239 の前提で、1 ECC ブロックの run を割り当てて `write_data()` で書いた | メタデータだけを書く要求（ディレクトリの作成）で `commit()` を呼ぶ | VNR の `WRITE(12)` の開始位置が、`write_data()` の run の LBA だけ（メタデータの `WRITE(12)` に VNR が立たない） |
| TU-83-243 | BD-R で、正とする側を Mirror にし、`should_rebuild_metadata_copy` を真にして、Metadata File の File Entry を壊した | `commit()` を呼んだ後に読み直す | 成功し、解析の失敗が無い。追記した File Entry の位置が、呼ぶ前のメタデータ用のトラックの NWA より 1 ECC ブロック以上後 |
| TU-83-244 | 同上で、Mirror の File Entry の読み出しが失敗する | `commit()` を呼ぶ | 失敗する |
| TU-83-245 | 標準のボリューム。`commit()` を 1 回呼んだ | もう 1 回 `commit()` を呼ぶ | LVID を書かない |
| TU-83-246 | 標準のボリューム。要求の Next UniqueID が 40、ファイル数 7、ディレクトリ数 3 で `commit()` を呼んだ | `close_integrity()` を呼ぶ | LVID が Close で、要求の値を持つ |
| TU-83-247 | 標準のボリューム。`commit()` を呼んでいない | `close_integrity()` を呼ぶ | 成功し、何も書かない |
| TU-83-248 | 成功した `commit()` の後の `commit()` が、File Entry の書き込みで失敗した | `close_integrity()` を呼ぶ | 何も書かず、LVID が Open のまま |
| TU-83-249 | 失敗した `commit()` の後の `commit()` が成功した | `close_integrity()` を呼ぶ | LVID が Close |
| TU-83-250 | 切り替えで失敗して記録を止めた | `close_integrity()` を呼ぶ | 何も書かない |
| TU-83-251 | `commit()` の後、LVID の `WRITE(12)` が失敗し続ける | `close_integrity()` を呼ぶ | `kDeviceIo` を返す |
| TU-83-252 | LVID の Open の書き込みに失敗して `commit()` が `Error` を返した | 失敗を解いて `commit()` を呼ぶ | LVID を Open で書く |
| TU-83-253 | 論理フォーマットを終えた仮想 BD-R | `commit()` を 2 回と `close_integrity()` を呼ぶ | Track 1 の消費が 2 ECC ブロック |
| TU-83-254 | 書き直す File Entry が隣り合う 2 つの ECC ブロックにある | `commit()` を呼ぶ | 2 つの ECC ブロックを 1 回の `WRITE(12)` で上書きする |
| TU-83-255 | TU-83-254 で、2 ECC ブロックの `WRITE(12)` だけが失敗する | `commit()` を呼ぶ | ECC ブロックごとに記録し直して成功する |
| TU-83-256 | TU-83-254 で、2 つ目の ECC ブロックへの `WRITE(12)` が失敗し続ける | `commit()` を呼ぶ | `Error` を返し、以後の `commit()` は `kReadOnly` |
| TU-83-257 | 1 ECC ブロックに収まらない数の File Entry を作る要求 | `commit()` を呼ぶ | 連続する新しい ECC ブロックを 1 回の `WRITE(12)` で書く |
| TU-83-258 | 先に切り替えるディレクトリと残りのディレクトリが、隣り合う ECC ブロックにある | `commit()` を呼ぶ | 先に切り替える組を、残りの組より先の `WRITE(12)` で書く |
| TU-83-259 | 標準のボリューム | Metadata Partition の外のブロックで `ecc_block_of()` を呼ぶ | 値が無い |
| TU-83-260 | TU-83-258 で、先に切り替える組の `WRITE(12)` が失敗し続ける | `commit()` を呼ぶ | `kDeviceIo` を返し、残りの組の File Entry が記録の前のまま |
| TU-83-261 | TU-83-254 で、まとめる先頭の ECC ブロックの `READ(10)` が 3 回失敗する | `commit()` を呼ぶ | `kDeviceIo` を返し、以後の `commit()` は `kReadOnly` |
| TU-83-262 | 標準のボリューム。切り替えの後に書く Metadata Bitmap への `WRITE(12)` が 2 回失敗する | `commit()` を呼ぶ | 成功し、WARNING を出す |
| TU-83-263 | TU-83-262 で、ログの水準が ERROR | `commit()` を呼ぶ | 成功する |
| TU-83-264 | 論理フォーマットを終えた仮想 BD-R で、Track 1 を NWA からトラックの終わりまで記録して使い切ったもの | ルートにディレクトリを作る `commit()` を呼ぶ | 成功し、LVID の次の `WRITE(12)` が、記録の前の Track 2 の NWA より 32 ブロック後ろに出る（LVID の Open のコピーの後ろへ追記する） |
| TU-83-265 | 同上 | ルートにディレクトリを作る `commit()` を呼び、再マウントする | 作ったディレクトリがルートにある |
| TU-83-266 | 論理フォーマットを終えた仮想 BD-R で、Track 2 を NWA で分割して閉じたもの（メタデータ用のトラックを使い切った） | ルートにディレクトリを作る `commit()` を呼び、再マウントする | `commit()` が成功し、作ったディレクトリがルートにある（閉じたトラックにあるルートの File Entry を上書きできる） |
| TU-83-267 | ルートの内容を File Entry の外に置いた BD-RE（足したファイル 100 個。内容 4,560 バイト、3 ブロック。伸ばさなければ後ろに 16 バイトに満たない隙間を残す f089 を Implementation Use で伸ばした形） | ルートにファイルを 1 つ足す `commit()` を呼ぶ | ルートの最初の断片の位置が記録の前と同じ |
| TU-83-268 | 同上 | ルートにファイルを 1 つ足す `commit()` を呼び、読み直す | 解析の失敗が無く、足したファイルと前からのファイルがすべてある |
| TU-83-269 | 同上 | ルートのファイルを 1 つ除く `commit()` を呼ぶ | ルートの内容の長さが記録の前と同じで、除いたファイルの FID にDeleted ビットがあり、ICB の 16 バイトがすべて 0、圧縮 ID が 254 |
| TU-83-270 | 同上 | ルートのファイルを 1 つ除く `commit()` を呼び、読み直す | 除いたファイルが無く、解析の失敗が無い |
| TU-83-271 | 同上 | ルートにファイルを 1 つ足す `commit()` を呼ぶ | 足したファイルの FID が内容の最後にある |
| TU-83-272 | 同上 | 2 つ目のブロックで始まる FID のファイルを除く `commit()` を呼び、読み直す | 解析の失敗が無い（置き換えたブロックで始まる FID の Tag Location が新しい位置） |
| TU-83-273 | 同上 | ルートのファイル f000〜f051 の 52 個を除く `commit()` を呼ぶ（1 つ目と 2 つ目のブロックだけが変わる） | ルートの内容にDeleted ビットが立つ FID が無い（詰め直し） |
| TU-83-274 | 同上 | ルートのファイルを 1 つ除く `commit()` を呼ぶ | 置き換えたブロックの古い位置が空きになり、置き換えないブロックは使用中のまま |
| TU-83-275 | ルートの内容を File Entry の外に置いた BD-RE で、ルートの内容のブロックの `READ(10)` が失敗する | ルートにファイルを 1 つ足す `commit()` を呼ぶ | 成功し、ルートの内容にDeleted ビットが立つ FID が無く、最初の断片の位置が記録の前と違う（全体の書き直し。内容の長さが要求の FID を伸ばした後の合計） |
| TU-83-276 | ルートの内容を File Entry の外に置いた BD-RE（足したファイル 100 個）で、今の内容を FID の列として解けないか、ブロック単位で表せないもの（Tag を壊した FID、FID でない descriptor、親でないのに名前の無い FID、先頭が親でない、2 つ目以降に親の FID がある、名前が Descriptor CRC Length の範囲を超える、最後の FID が 4 バイトに切り上げた長さまで内容に無い、内容が空、記録済みでない断片、途中の断片の長さがブロックの倍数でない、Metadata Partition の外を指す断片。それぞれ別の手順で確かめる） | ルートにファイルを 1 つ足す `commit()` を呼ぶ | 成功し、最初の断片の位置が記録の前と違う（全体の書き直し。内容の長さが要求の FID を伸ばした後の合計で、Deleted ビットが立つ FID が無い） |
| TU-83-277 | ルートの内容を File Entry の外に置いた BD-RE | ルートのファイルの名前をすべて変える `commit()` を呼ぶ | 最初の断片の位置が記録の前と違う（すべてのブロックが変わるので全体の書き直し。内容の長さが要求の FID を伸ばした後の合計で、Deleted ビットが立つ FID が無い） |
| TU-83-278 | 内容を File Entry の外に置いたディレクトリを持つ BD-R（ディレクトリと、その下のファイル 100 個を `commit()` で作った。内容は 3 ブロック以上） | そのディレクトリにファイルを 1 つ足す `commit()` を呼ぶ | 最初の断片の位置が記録の前と同じで、読み直すと全エントリがある |
| TU-83-279 | 内容を File Entry の外に置いたディレクトリ（dir）を持つ BD-RE で、dir を別のディレクトリの下へ移した | dir の親の FID を変える `commit()` を呼ぶ | dir の内容の先頭の FID（親）が移した先を指し、dir の内容の 2 つ目のブロックの位置が記録の前と同じ（親の FID は置き換え、ほかのブロックは今のまま） |
| TU-83-280 | ルートの内容を File Entry の外に置いた BD-RE（足したファイル 100 個）に、名前に 8 ビットで表せない文字を含むファイルを 1 つ足して記録したもの | そのファイルを除く `commit()` を呼ぶ | そのファイルの FID の名前の圧縮 ID が 255 |
| TU-83-281 | 同上の BD-RE（足したファイル 100 個）で、f010 を除いて記録したもの | f010 と f020 を除く `commit()` を呼ぶ | 内容の長さが最初の記録の前と同じで、f010 と f020 の FID に Deleted ビットが立つ |
| TU-83-282 | 同上の BD-RE（足したファイル 100 個）で、ルートの内容の親の FID が Implementation Use を 4 バイト持つもの | ルートにファイルを 1 つ足す `commit()` を呼ぶ | 最初の断片の位置が記録の前と違う（親の FID の長さが違うので全体の書き直し。内容の長さが要求の FID を伸ばした後の合計で、Deleted ビットが立つ FID が無い） |
| TU-83-283 | 同上の BD-RE（足したファイル 100 個）で、ルートの内容を、File Entry が指す断片と、継続が指す Allocation Extent Descriptor が指す断片に分けたもの | f010 を除く `commit()` を呼ぶ | 前の Allocation Extent Descriptor のブロックが空きになり、内容の 2 つ目のブロックは使用中のまま |
| TU-83-284 | ルートの内容を File Entry の外に置いた BD-RE（足したファイル 100 個。伸ばしていない今の内容で、f090 の Descriptor Tag が 4,088 バイト目からブロックの境目にまたがる） | ルートにファイルを 1 つ足す `commit()` を呼ぶ | ルートの内容に、Descriptor Tag がブロックの境目にまたがる FID が無い |
| TU-83-285 | 同上 | 同上 | 伸ばさなければ後ろに 16 バイトに満たない隙間を残す f089 の FID の Length of Implementation Use が 32 で、Implementation Use の Identifier が `*rurifs` |
| TU-83-286 | ルートの内容を伸ばした形で File Entry の外に置いた BD-RE（足したファイル 135 個。内容 6,100 バイト） | 名前 1 文字のファイルを足す `commit()` を呼ぶ（足す FID の後ろに 16 バイトに満たない隙間が残る） | 足した FID の Length of Implementation Use が 32 |
| TU-83-287 | ルートの内容を伸ばした形で File Entry の外に置いた BD-RE（足したファイル 100 個。f089 を伸ばした形） | ルートにファイルを 1 つ足す `commit()` を呼ぶ | f089 の FID に Deleted ビットが無く、最初の断片の位置が記録の前と同じ（伸ばした FID と伸ばしていない新しい FID を同じエントリとして対応させる） |
| TU-83-288 | TU-83-284 と同じ BD-RE（伸ばしていない今の内容） | ルートにファイルを 1 つ足す `commit()` を呼ぶ | 最初の断片の位置が記録の前と違う（後ろに 16 バイトに満たない隙間を残す FID があるので全体の書き直し） |
| TU-83-289 | 論理フォーマットを終えた仮想 BD-R | ディレクトリと、その下のファイル 100 個（名前 4 文字）を作る `commit()` を呼び、作ったディレクトリの内容を読む | Descriptor Tag がブロックの境目にまたがる FID が無い |
| TU-83-290 | 記録済みのファイル | `embedded` を持つ要求で`commit()`し、ツリーを読み直す | そのファイルの xattr が読める |
| TU-83-291 | 記録済みのディレクトリ | 同上 | 同上 |
| TU-83-292 | embedded data のファイル（`entries`） | 同上 | 同上 |
| TU-83-293 | 記録済みのファイル | 4 KiB の `icb` を持つ要求で`commit()`し、読み直す | xattr が読め、File Entry の Extended Attribute ICB が File Type 8 の Extended File Entry を指す |
| TU-83-294 | Extended Attribute ICB を持つファイル（BD-RE） | 空の `icb` で`commit()` | Extended Attribute ICB の欄が 0 で、前の ICB と内容のブロックが空きに戻る |
| TU-83-295 | 作るファイル | `embedded` を持つ要求で`commit()`し、読み直す | xattr が読める |
| TU-83-296 | 記録済みのファイル | File Entry に入らない `embedded` で`commit()` | `kNoSpace` |
| TU-83-297 | 追記型（BD-R）の記録済みのファイル | 4 KiB の `icb` で`commit()`し、読み直す | xattr が読める |
| TU-83-298 | Extended Attribute ICB を持つファイル（BD-RE） | そのファイルを除く`commit()` | ICB と内容のブロックが空きに戻る |
| TU-83-299 | File Entry に FID を埋め込んだディレクトリ | 1700 バイトの値の `embedded` で`commit()`し、読み直す | 記録でき、xattr が読める（作り直す今の FID を大きさに数えない） |
| TU-83-300 | エクステントを 3 つ持つファイル | 1700 バイトの値の `embedded` で`commit()`し、読み直す | 記録でき、xattr が読める（作り直す今の Allocation Descriptor を大きさに数えない） |
| TU-83-301 | File Entry（Extended でない）のファイル | 4 KiB の `icb` で`commit()`し、読み直す | xattr が読める |
| TU-83-302 | 内容を File Entry の外に置いたルート | `embedded` を持つ要求で`commit()`し、読み直す | xattr が読め、子の数が変わらない（外に置いた内容の Allocation Descriptor は捨てない） |
| TU-83-303 | Extended Attribute ICB の欄が File Entry でないブロックを指すファイル | そのファイルを除く`commit()` | `Error` |
| TU-83-304 | embedded data のファイル（`entries`） | File Entry に入らない `embedded` で`commit()` | `kNoSpace` |
| TU-83-305 | 作るファイル | File Entry に入らない `embedded` で`commit()` | `kNoSpace` |
| TU-83-306 | 記録済みのディレクトリ | File Entry に入らない `embedded` で`commit()` | `kNoSpace` |
| TU-83-307 | Extended Attribute ICB の欄が Physical Partition を指すファイル | 新しい `icb` で`commit()`し、読み直す | xattr が読める（前の ICB は空きに戻す対象にしない） |
| TU-83-308 | Extended Attribute ICB の欄が Metadata File の外を指すファイル | 空の `icb` で`commit()` | `kCorruptExtentList` |
| TU-83-309 | Extended Attribute ICB の欄が File Entry でないブロックを指すファイル | 空の `icb` で`commit()` | `Error` |
| TU-83-310 | Metadata Partition と Physical Partition に空きが無い | `icb` を持つ要求で`commit()` | `kNoSpace`（Extended File Entry を置けない） |
| TU-83-311 | 空きが ECC ブロック 1 つだけ | 64 KiB の値の `icb` で`commit()` | `kNoSpace`（内容を置けない） |
| TU-83-312 | 空きが ECC ブロック 1 つだけ | 64 KiB の値の `icb` を持つ作るファイルで`commit()` | `kNoSpace` |
| TU-83-313 | 論理フォーマットした BD-RE | `record_journal_key()` | Metadata File と Mirror のどちらの File Entry からも、その識別鍵を読める |
| TU-83-314 | 同上 | `record_journal_key()` | LVID が Open |
| TU-83-315 | `record_journal_key()` の後 | `close_integrity()` | LVID が Close（識別鍵の記録で受けた値で閉じる） |
| TU-83-316 | `OverwriteObserver` を渡した BD-RE | `record_journal_key()` | LVID と Metadata File の File Entry の ECC ブロックが`before_overwrite()`に渡り、`after_commit()`が 1 回（記録済みのブロックの数なし） |
| TU-83-317 | 同上 | `record_journal_key()` | 最後の`before_overwrite()`の中身が、その ECC ブロックのディスクの内容と同じ |
| TU-83-318 | Metadata File の File Entry が読めない BD-RE | `record_journal_key()` | `Error` |
| TU-83-319 | 記録していない BD-RE | `expect_close()` の後に`close_integrity()` | LVID が Close |
| TU-83-320 | `OverwriteObserver` を渡した BD-R | ディレクトリを作る`commit()` | `before_overwrite()`が呼ばれ、`after_commit()`が 1 回で、値が`recorded_blocks()` |
| TU-83-321 | 同上で、最初の追記が書けない | `commit()` | 失敗し、`after_commit()`を呼ばない |
| TU-83-322 | BD-RE | `recorded_blocks()` | 値なし |
| TU-83-323 | Metadata File の Extended Attributes 欄が解けない（8 バイト） | `record_journal_key()` | `kUnsupportedFormat` |
| TU-83-324 | 識別鍵の無い Metadata File の欄に属性があり、識別鍵を足すと欄には収まるが Allocation Descriptor と合わせて File Entry に収まらない | `record_journal_key()` | `kNoSpace` |
| TU-83-325 | 追記型（BD-R）の仮想ディスク | `record_journal_key()` | 成功し、記録が成功した知らせに、問い合わせ直した記録済みのブロックの数がある |
| TU-83-326 | データの範囲が広いボリューム（TU-83-42 と同じ大きさ）。`allocate_data(5)` の割り当て（最大転送量 128 ブロックを超える）。`SYNCHRONIZE CACHE` と読み直しの `READ(10)` がすべて失敗する | 5 ECC ブロックの内容で `write_data()` を呼ぶ | 成功する（`write_data()` は `SYNCHRONIZE CACHE` を出さない） |
| TU-83-327 | TU-83-238 の BD-R（ファイルデータ用トラックの空きより 1 ECC ブロック多い数を要求する）。`SYNCHRONIZE CACHE` がすべて失敗する | `allocate_data(session, 数)` を呼ぶ | `kDeviceIo` を返し、`RESERVE TRACK` を出さない |
| TU-83-328 | TU-83-223 の BD-R。`SYNCHRONIZE CACHE` がすべて失敗する | `allocate_data(session, 1)` を呼ぶ | 成功する（ファイルデータ用トラックの中で済む割り当ては `SYNCHRONIZE CACHE` を出さない） |
| TU-83-329 | TU-83-230 の BD-R で、`discard_data()` に書いていない割り当てを渡した後（NWA を読み直す状態）。`SYNCHRONIZE CACHE` がすべて失敗する | `allocate_data(session, 1)` を呼ぶ | `kDeviceIo` を返し、`READ TRACK INFORMATION` を出さない |
| TU-83-330 | TU-83-230 の BD-R で、`discard_data()`に書いていない割り当てを渡した後（NWA を読み直す状態）。`SYNCHRONIZE CACHE`がすべて失敗する | ルートにファイルを作る`commit()` | `kDeviceIo`を返し、`READ TRACK INFORMATION`を出さない |
| TU-83-331 | TU-83-223 の BD-R。ファイルデータ用トラックの NWA に、ドライブへ直接 1 ECC ブロックを書いた（`TrackSpace`の計算より 32 進んだ） | `allocate_data(session, 1)` | 割り当ての先頭の LBA が進んだ NWA で、WARNING を 1 つ出す |
| TU-83-332 | TU-83-223 の BD-R。記録の中の追記の前の`READ TRACK INFORMATION`（記録の始めの読み直しの後のもの）が失敗する | ルートにファイルを作る`commit()` | `kDeviceIo`を返す（メタデータの追記の前にも問い合わせる） |
| TU-83-333 | TU-83-223 の BD-R。ファイルデータ用トラックを、ドライブへ直接書いて埋めた（`TrackSpace`は知らない） | `allocate_data(session, 1)` | `READ TRACK INFORMATION`の後、`RESERVE TRACK`の前に`SYNCHRONIZE CACHE`を出す |
| TU-83-334 | TU-83-223 の BD-R。追記の前の`READ TRACK INFORMATION`が失敗する | `allocate_data(session, 1)` | `kDeviceIo` |
| TU-83-335 | TU-83-331 の前提で、ログの出力が ERROR 以上 | `allocate_data(session, 1)` | 割り当ての先頭の LBA が進んだ NWA で、WARNING を出さない |
| TU-83-336 | TU-83-41 で、データの範囲に空きが無く、その前に連続した 512 ブロックの空きがあるもの | `commit()` の後に読み直す | 成功し、Metadata File の Extended File Entry に、その空きを指す 512 ブロックの Allocation Descriptor が足される |
| TU-83-337 | TU-83-41 で、Physical Partition の空きが、1 つおきの ECC ブロックだけのもの | `commit()` の後に読み直す | 成功し、Metadata File の Extended File Entry に 32 ブロックの Allocation Descriptor が 16 個足され、ルートの子をすべて読める |
| TU-83-338 | 標準のボリュームで、Metadata Partition の空きが 1 つおきの ECC ブロックだけで、Physical Partition に空きが無いもの。64 KiB を超えるディレクトリを書く要求 | `commit()` の後に読み直す | 成功し、Metadata File の長さが変わらず、ディレクトリの内容が複数の断片に分かれ、すべてのエントリを読める |
| TU-83-339 | TU-83-54 で、Physical Partition の空きが、離れた 2 ECC ブロックだけのもの（集めると Allocation Extent Descriptor を置けない） | `commit()` を呼ぶ | `kNoSpace` を返し、Physical Partition の空きのブロック数が変わらない |
| TU-83-340 | TU-83-337 で、`FreeSpace::metadata_alignment_blocks` が 64 のもの | `commit()` を呼ぶ | `kNoSpace` を返す |
| TU-83-341 | TU-83-54 で、データの範囲に足す 512 ブロックのほかに空きが無く、その前に 1 ECC ブロックの空きがあるもの | `commit()` の後に読み直す | 成功し、Allocation Extent Descriptor がその空きにある |
| TU-83-342 | TU-83-337 で、Metadata Partition にも 1 つおきの空いた ECC ブロックがあるもの。64 KiB を超えるディレクトリを書く要求 | `commit()` の後に読み直す | 成功し、Metadata File の長さが変わらない |
| TU-83-343 | Physical Partition の空いた ECC ブロックが 2,047。内容が 2 ECC ブロックのディレクトリから名前を 1 つ消す要求 | `commit()` を呼ぶ | ディレクトリの内容の、前の ECC ブロックがすべて空く |
| TU-83-344 | TU-83-343 で、空いた ECC ブロックが 2,048 のもの | `commit()` を呼ぶ | 変わったブロックだけを置き換える |
| TU-83-345 | TU-83-343 で、BD-R のもの | `commit()` を呼ぶ | 変わったブロックだけを置き換える |
| TU-83-346 | 標準のボリューム。LVID への `WRITE(12)` がすべて失敗する | `record_journal_key()` を呼ぶ | `Error` を返し、Metadata File の Extended File Entry が変わらない |
| TU-83-347 | TU-83-223 の BD-R | `bitmap_areas()` を呼ぶ | 空 |
| TU-83-348 | 標準のボリュームで、Physical Partition の空いた ECC ブロックが 1 つのもの | `extension_overhead()` を呼ぶ | 0 |
| TU-83-349 | TU-83-348 で、空いた ECC ブロックのすべてを Metadata File に足すと、Metadata Bitmap の Space Bitmap Descriptor が 1 ブロック増えるもの | `extension_overhead()` を呼ぶ | 1 |
| TU-83-350 | TU-83-348 で、Metadata File の区間が 99 個のもの | `extension_overhead()` を呼ぶ | 1 |
| TU-83-351 | `FreeSpace::metadata_alignment_blocks` が 64 で、Physical Partition の空きが 1 つおきの ECC ブロックだけのもの | `extension_overhead()` を呼ぶ | 値が無い |
| TU-83-352 | TU-83-351 で、連続した 512 ブロックの空きがあるもの | `extension_overhead()` を呼ぶ | 値がある。Physical Partition の空きは変わらない |
| TU-83-353 | `OverwriteObserver` を渡した BD-RE | ディレクトリを作る`commit()` | Metadata Bitmap を上書きする前に、作った File Entry のブロックを`before_reclaimable()`で知らせる |
| TU-83-354 | 同上。1 ECC ブロックのデータを割り当てた | そのデータを指すファイルの`commit()` | Unallocated Space Bitmap を上書きする前に、そのブロックを知らせる |
| TU-83-355 | TU-83-354 で、`CommitRequest`に入れない割り当てがもう 1 つある | `commit()` | `after_commit()`の残っている候補に、その割り当てのブロックが入る |
| TU-83-356 | 作るファイルを、どのディレクトリのエントリにも入れない | `commit()` | `after_commit()`の残っている候補に、その File Entry とデータのブロックが入る |
| TU-83-357 | データを持つファイルを、別の位置のデータへ書き直す | `commit()` | File Entry を上書きする前に、前のデータのブロックを知らせる |
| TU-83-358 | 同上 | `commit()` | `after_commit()`の残っている候補に、前のデータのブロックが無い |
| TU-83-359 | 同上。切り替えの後の Unallocated Space Bitmap の書き込みがすべて失敗する | `commit()` | 成功し、`after_commit()`を呼ばない |
| TU-83-360 | リンク数が 0 になった、データを持つファイルを`orphaned`に入れた | `commit()` | File Entry を上書きする前に、その File Entry とデータのブロックを知らせる。どちらもディスクの Space Bitmap で使用中のまま |
| TU-83-361 | 伸ばすと Metadata Bitmap が今の場所に入らない | `commit()` | Metadata Bitmap File の File Entry を上書きする前に、古い表のブロックを知らせる |
| TU-83-362 | `OverwriteObserver` を渡した BD-R | ディレクトリを作る`commit()` | `before_reclaimable()`を呼ばず、残っている候補が空 |
| TU-83-363 | Physical Partition の使用中のブロック | そのブロックで`reclaim()` | 空き領域で空きになり、ディスクには何も書かない |
| TU-83-364 | Metadata Partition の使用中のブロックを`reclaim()`した | `write_recovery()` | ディスクの Metadata Bitmap で空きになる |
| TU-83-365 | 空きのブロックを`reclaim()`した | `write_recovery()` | 何も書かず、`after_recovery()`を呼ばない |
| TU-83-366 | Physical Partition の外のブロックを`reclaim()`した | `write_recovery()` | 何も書かない |
| TU-83-367 | Metadata Partition の使用中のブロックを`reclaim()`した。Metadata Bitmap に書けない | `write_recovery()` | `Error`を返し、`after_recovery()`を呼ばない |
| TU-83-368 | Physical Partition の使用中のブロックを`reclaim()`した。Unallocated Space Bitmap に書けない | `write_recovery()` | `Error`を返し、`after_recovery()`を呼ばない |
| TU-83-369 | TU-83-359 と同じ | `commit()` | `after_incomplete_commit()`を 1 回呼ぶ |
| TU-83-370 | Physical Partition のブロックを`reclaim()`した。`write_recovery()`が Unallocated Space Bitmap に 1 回書けずに失敗した | もう一度`write_recovery()` | ディスクの Unallocated Space Bitmap で空きになる |
| TU-83-371 | Metadata Partition の使用中のブロックを`reclaim()`した | ディレクトリを作る`commit()` | 残っている候補に、そのブロックが無い |
| TU-83-372 | ファイルを作る記録で、Metadata File を伸ばし、Metadata Bitmap を移す | `commit()` | Metadata Bitmap File の File Entry を上書きする前に、作った File Entry のブロックを知らせる |
| TU-83-373 | 同上 | `commit()` | 作った File Entry のブロックを 1 回だけ知らせる |
| TU-83-374 | `orphaned`に入れたノードの位置に、File Entry が無い | `commit()` | `Error`を返し、ディスクに何も書かない |
| TU-83-375 | Physical Partition の使用中のブロックを`reclaim()`した | `write_recovery()` | ディスクの Unallocated Space Bitmap で空きになり、`after_recovery()`を 1 回呼ぶ |
| TU-83-376 | 復旧した中身の表に ECC ブロックがある | `write_recovery()` | ディスクがその中身になり、表が空になり、`after_recovery()`を 1 回呼ぶ |
| TU-83-377 | 復旧した中身の表に 2 つの ECC ブロックがあり、2 つ目に書けない | `write_recovery()` | `Error`を返し、2 つ目だけが表に残り、`after_recovery()`を呼ばない |
| TU-83-378 | 復旧した中身の表に、LVID の ECC ブロックの前の中身がある | ディレクトリを作る`commit()` | 表の中身を先に書き、`commit()`が書いた LVID が残る |
| TU-83-379 | 復旧した中身の表に ECC ブロックがあり、書けない | ディレクトリを作る`commit()` | `Error`を返し、ほかに何も書かない |
| TU-83-380 | 復旧した中身の表に、割り当てたデータの ECC ブロックがある | `write_data()` | 表から無くなる |
| TU-83-381 | 復旧した中身の表に ECC ブロックがあり、`OverwriteObserver`が無い | `write_recovery()` | 成功する |
| TU-83-382 | BD-RE で、移動元と移動先の File Entry が別の ECC ブロックにあるディレクトリの移動 | `commit()` | File Entry を切り替える最初の書き込みの前に、`before_overwrite()`が、両方の ECC ブロックの中身を 1 回で受け取る |
| TU-83-383 | BD-R で、同上 | `commit()` | 同上 |
| TU-83-384 | 復旧した中身の表がある BD-R | `commit()` | 表の中身を、ほかの書き込みより先に書く |
| TU-83-385 | 切り替える 2 つ目の ECC ブロックを読めない | `commit()` | `Error`を返し、File Entry を 1 つも書かない |
| TU-83-386 | 復旧した中身の表に ECC ブロックが 2 つある BD-R で、2 つ目の書き込みが失敗し続ける | `commit()`の失敗の後に`allocate_data(session, 1)` | 割り当てる前の空きの数が、ドライブの報告する空きと同じ |
| TU-83-387 | TU-83-377 の失敗の後に、書けるようになった | もう一度`write_recovery()` | 残りを書いて表が空になり、`after_recovery()`を 1 回呼ぶ |
| TU-83-388 | ルートに 60 件のファイルを足す記録で、ディレクトリの新しい内容の WRITE(12) が失われ、続く SYNCHRONIZE CACHE が Deferred Error を返す | `commit()` の後に木を読む | `commit()` が成功し、読み直したルートが足したファイルを持つ |
| TU-83-389 | mode 0644 の作るファイル | `commit()` を呼び、作った File Entry を読む | Permissions 欄が 7884h |
| TU-83-390 | Permissions 欄が 7FFFh の file。`FileRewrite::owner` の mode が 0640 | `commit()` を呼び、file の File Entry を読む | Permissions 欄が 7880h（今の欄を引き継がない） |

使っている ECC ブロックの空いたブロックに入れる記録（TU-83-391〜443）。標準のボリュームで、ブロック 32〜63 の ECC ブロックのうち 33 と 35 だけに中身があるものを「隙間のあるボリューム」とする。`CommitRequest::fills_gaps`は真とし、隙間への`WRITE(12)`の数の上限（`CommitRequest::max_gap_writes`）は、書かなければ 8 とする。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-83-391 | 隙間のあるボリューム | ファイルを 1 つ作る`commit()` | 作った File Entry がブロック 32 にある |
| TU-83-392 | 同上 | 同上 | ブロック 33 と 35 のバイト列が変わらない |
| TU-83-393 | 同上。`fills_gaps`が偽 | 同上 | 作った File Entry が、全体が空いた ECC ブロックの先頭にある |
| TU-83-394 | ブロック 32〜63 のうち 15 ブロックが空き | 同上 | 同上 |
| TU-83-395 | 標準のボリューム（一部だけ空いた ECC ブロックは、File Set Descriptor があるものだけ） | 同上 | 同上 |
| TU-83-396 | 16 ブロック空いた ECC ブロックの後ろに、20 ブロック空いた ECC ブロック | 同上 | 作った File Entry が後ろの ECC ブロックにある |
| TU-83-397 | 隙間のあるボリューム | ファイルを 40 個作る`commit()`の後に読み直す | 30 個が隙間に、10 個が、全体が空いていた ECC ブロックにあり、すべて読める |
| TU-83-398 | 離れた 2 つの ECC ブロックが 16 ブロックずつ空き。上限 1 | ファイルを 20 個作る`commit()` | 16 個が 1 つ目に、残りが、全体が空いていた ECC ブロックにある |
| TU-83-399 | 隣り合う 2 つの ECC ブロックが 16 ブロックずつ空き。上限 1 | ファイルを 32 個作る`commit()` | どちらの隙間にも入る（続く ECC ブロックは 1 つの`WRITE(12)`で書く） |
| TU-83-400 | 離れた 2 つの ECC ブロックに隙間があり、`OverwriteObserver`を渡した | ファイルを 20 個作る`commit()` | 2 つの ECC ブロックと、File Entry を書き換える ECC ブロックの中身が、隙間への最初の書き込みの前に、`before_overwrite()`へ 1 回で渡る |
| TU-83-401 | 隙間のあるボリューム。隙間の ECC ブロックへの`WRITE(12)`が失敗し続ける | ファイルを作る`commit()`を 2 回 | 1 回目は`kDeviceIo`、2 回目は`kReadOnly` |
| TU-83-402 | 隙間のあるボリューム。Metadata Bitmap への`WRITE(12)`が 2 回失敗する | ファイルを作る`commit()` | `kDeviceIo`を返し、ブロック 32 が空きに戻り、33 と 35 は使用中のまま |
| TU-83-403 | 隙間のあるボリューム。隙間の ECC ブロックの`READ(10)`が 2 回失敗する | ファイルを作る`commit()` | 成功し、作った File Entry が、全体が空いていた ECC ブロックにあり、WARNING を 1 つ出す |
| TU-83-404 | TU-83-403 の後 | もう 1 つファイルを作る`commit()` | 作った File Entry が隙間に無い（読めなかった ECC ブロックは、読めるようになっても使わない） |
| TU-83-405 | 隙間のあるボリューム。ルートの内容が File Entry に収まらず、3 ブロックになる要求 | `commit()`の後に読み直す | 内容が、隙間の続く 3 ブロック（36〜38）にあり、すべてのエントリを読める |
| TU-83-406 | 16 ブロックが 1 つおきに空いた ECC ブロック。TU-83-405 の要求 | `commit()` | 内容が 1 つのエクステントで、全体が空いていた ECC ブロックにある |
| TU-83-407 | 隙間のあるボリューム。64 KiB より小さい`icb`を持つ要求 | `commit()`の後に読み直す | xattr が読め、Extended File Entry が隙間にある |
| TU-83-408 | 隙間のあるボリューム。エクステントが File Entry に収まらないファイル | `commit()`の後に読み直す | Allocation Extent Descriptor が隙間にあり、エクステントの列が同じ |
| TU-83-409 | 隙間の ECC ブロックに、同じ記録で切り替える File Entry がある。作るファイルを指すルートの File Entry は、続く ECC ブロックにある | `commit()`の後に読み直す | 作った File Entry が隙間に無く、切り替えた File Entry と、作った File Entry のどちらも読める |
| TU-83-410 | 隙間のあるボリューム。新しい ECC ブロックへの`WRITE(12)`が失敗し続ける | 40 個のファイルを作る`commit()` | `kDeviceIo`を返し、隙間の ECC ブロックに書かない |
| TU-83-411 | 隙間が多い（`has_many_gaps()`が真）。`OverwriteObserver`が、上書きを書けると答える | `fills_gaps()` | 真 |
| TU-83-412 | 同上。`OverwriteObserver`が無い | `fills_gaps()` | 偽 |
| TU-83-413 | 同上。`OverwriteObserver`が、上書きを書けないと答える | `fills_gaps()` | 偽 |
| TU-83-414 | 標準のボリューム。`OverwriteObserver`が、上書きを書けると答える | `fills_gaps()` | 偽 |
| TU-83-415 | 離れた 2 つの ECC ブロックに隙間がある | ファイルを 20 個作る`commit()` | `filled_ecc_blocks()`が 2 |
| TU-83-416 | File Set Descriptor が Metadata Partition に無い`CommitTargets`。標準のボリューム | ファイルを作る`commit()` | 作った File Entry が、最初の ECC ブロックの隙間にある |
| TU-83-417 | BD-R。上限 8 | ディレクトリを作る`commit()` | 作った File Entry が、メタデータ用トラックの NWA だった位置にある |
| TU-83-418 | 論理フォーマットした BD-RE | `commit_targets_of()` | `file_set_block`が 0 |
| TU-83-419 | File Set Descriptor が Physical Partition にある`VolumeLayout` | `commit_targets_of()` | `file_set_block`に値が無い |
| TU-83-420 | 隙間のあるボリューム。取るブロックに、前の中身が残っている。エクステントが File Entry に収まらないファイル | `commit()` | 隙間に置いた Allocation Extent Descriptor の、Tag の予約の欄・Implementation Use・末尾が 0（前の中身のバイトが残らない） |
| TU-83-421 | 隙間が多い。ディレクトリの File Entry の ECC ブロックに空きがある | ファイルを作る | 作った File Entry がその ECC ブロックにあり、その ECC ブロックへの`WRITE(12)`が 1 回 |
| TU-83-422 | 2 つのディレクトリの File Entry が離れた ECC ブロックにあり、空きは LBA が前のほうにだけある | 後のディレクトリにファイルを作り、前のディレクトリの属性を変える | 作った File Entry が前の ECC ブロックにあり、前の ECC ブロックを先に書く |
| TU-83-423 | 2 つのディレクトリの File Entry が続く ECC ブロックにあり、空きは前のほうにだけある | 同上 | 作った File Entry は前の ECC ブロックに無い |
| TU-83-424 | 隙間が多い | 新しいメタデータと File Entry の書き換えがある記録 | 上書きの通知は、Space Bitmap の 2 回と、残りの上書きの 1 回 |
| TU-83-425 | 同上 | 同上 | 新しいメタデータを書き始めてから記録の終わりまで、`READ(10)`が無い |
| TU-83-426 | 新しいメタデータが最大転送量を超える | 記録する | 全体が空いた ECC ブロックへの複数の`WRITE(12)`の後に、`SYNCHRONIZE CACHE`が 1 回 |
| TU-83-427 | TU-83-426 で、その`SYNCHRONIZE CACHE`が 1 回失敗する | 記録する | 成功する。新しいメタデータの ECC ブロックをすべて書き直した後に、File Entry を書き換える |
| TU-83-428 | TU-83-426 で、2 つ目の`WRITE(12)`が 1 回失敗する | 同上 | 同上 |
| TU-83-429 | 全体が空いた ECC ブロックへの書き込みが失敗し続ける | 記録する | `Error`。空きの数が記録の前と同じで、次の記録が別の ECC ブロックに書ける |
| TU-83-430 | LVID が Open になった後の記録で、書き換える ECC ブロックを読めない | 記録する | `Error`。`WRITE(12)`を 1 つも出さず、以後記録しない |
| TU-83-431 | ディレクトリを移す記録。移動元の ECC ブロックにだけ空きがある | 移動先にファイルも作る | 作った File Entry は移動元の ECC ブロックに無く、移動先を先に書く |
| TU-83-432 | 作ったディレクトリの中にファイルを作る | 記録する | 中のファイルの File Entry も、親の File Entry の ECC ブロックか、それより先に書く ECC ブロックにある |
| TU-83-433 | Metadata File を伸ばす記録で、使用中にするデータの範囲がある | 記録する | 読み直した Physical Partition で、伸ばした範囲とデータの範囲が使用中 |
| TU-83-434 | Space Bitmap の ECC ブロックを読めない | 記録する | `Error`。空きの数が記録の前と同じで、次の記録ができる |
| TU-83-435 | ディレクトリを、別の ECC ブロックにあるディレクトリの中に作るディレクトリへ移す | 移動先を`switches_first`にして記録する | 作るディレクトリの親の File Entry を、移動元より先に書く |
| TU-83-436 | 同上で、空きが、移すディレクトリより後に書く ECC ブロックにだけある | 記録する | 作るディレクトリの File Entry をその空きに置かない（移すディレクトリの内容が、親として指すため） |
| TU-83-437 | BD-R で、作るディレクトリが移動先 | 移動先を`switches_first`にして記録する | 作るディレクトリの親の File Entry がある ECC ブロックを、ほかより先に書く |
| TU-83-438 | 全体が空いた ECC ブロックが 2 か所に分かれ、1 か所目の`WRITE(12)`が失敗する | 両方に入る量を記録する | 2 か所とも書き直してから切り替え、読み直せる |
| TU-83-439 | 空きが無い | ディレクトリの Extended Attribute ICB を記録する | `kNoSpace` |
| TU-83-440 | 空きが無い | File Entry だけを書き直すファイルの Extended Attribute ICB を記録する | `kNoSpace` |
| TU-83-441 | Metadata File を伸ばす記録で、Unallocated Space Bitmap の ECC ブロックを読めない | 記録する | `Error`。以後記録しない |
| TU-83-442 | 同じく、Metadata Bitmap の ECC ブロックを読めない | 記録する | 同上 |
| TU-83-443 | 同じく、Metadata Mirror File の File Entry の ECC ブロックを読めない | 記録する | 同上 |
| TU-83-444 | BD-R で、書き換える ECC ブロックを読めない | 記録する | 同上 |
| TU-83-445 | BD-RE。空きの ECC ブロックが 3 つで、1 つに `avoid_data()` した | 3 つを `allocate_data()` する | 印の無い 2 つと、印のある 1 つを割り当てる |
| TU-83-446 | BD-RE。新しいメタデータを置いた ECC ブロックへの `WRITE(12)` が失敗し続ける | 失敗した記録を、もう一度行う | 別の ECC ブロックに書いて成功する |
| TU-83-447 | TU-83-446 で、Metadata Partition の空いた ECC ブロックが 1 つで、Metadata File を伸ばせない。失敗は 1 回の記録の分だけ | もう一度記録する | 同じ ECC ブロックに書いて成功する |
| TU-83-448 | 書き直す File Entry を読めない | 記録する | 失敗し、`failed_to_load()` が真、`has_stopped()` が偽 |
| TU-83-449 | 新しいメタデータを書けない | 記録する | 失敗し、`failed_to_load()` が偽 |
| TU-83-450 | BD-RE。新しいファイルを作る記録で、Metadata Bitmap を読めない | 記録する | 失敗し、`failed_to_load()` が真 |
| TU-83-451 | 追記型で `avoid_data()` した | `is_avoided()` | 偽 |
| TU-83-452 | BD-RE。Metadata File を伸ばす記録で、Metadata File の File Entry を読めない | 記録する | 失敗し、`failed_to_load()` が真 |
| TU-83-453 | 使っている File Entry の ECC ブロックへの `WRITE(12)` が失敗し続ける | 記録する | 失敗し、`has_stopped()` が真 |
| TU-83-454 | 複数の ECC ブロックに File Entry があるファイルを、LBA の順でない並びで`removed`にする | `commit()` | LVID を Open にする前の、Metadata Partition の`READ(10)`が LBA の昇順で、同じ ECC ブロックを 2 度読まない |
| TU-83-455 | 内容を外に置いたディレクトリが 2 つある | 両方を書き直す`commit()` | 2 つの内容を、すべての File Entry を読んだ後に、LBA の昇順に読む |
| TU-83-456 | 書き直す File Entry と同じ ECC ブロックの、記録に関係の無いブロックを、まとめて読むときだけ読めない | `commit()` | 成功する |
| TU-83-457 | Metadata Partition に空きが無く、1,024 ブロックより多く要る | `commit()`の後に読み直す | Metadata File の File Entry がある ECC ブロックへの`WRITE(12)`の数が、512 ブロックだけ伸ばす記録と同じで、足したすべてのブロックが Metadata File に入り、解析の失敗が無い |
| TU-83-458 | 同じく、Physical Partition に 512 ブロックの空きしか無い | `commit()` | `kNoSpace`。Metadata Partition と Physical Partition の空きと大きさが記録の前と同じで、Metadata File の File Entry を書かない |
| TU-83-459 | TU-83-458 の後 | 空きに入る記録を行い、読み直す | 成功し、解析の失敗が無い |
| TU-83-460 | 空きの ECC ブロックがすべて離れていて、足す範囲の Allocation Descriptor に新しい Allocation Extent Descriptor が 2 つ要る | `commit()`の後に読み直す | 成功し、作ったすべてのファイルを読め、解析の失敗が無い |
| TU-83-461 | 変えるファイルが Extended Attribute ICB を持ち、その ICB は、書き換える File Entry と別の ECC ブロックにある | Extended Attribute ICB を書き直す`commit()` | LVID を Open にする`WRITE(12)`の後に、古い ICB がある ECC ブロックを読まない |
| TU-83-462 | Allocation Extent Descriptor を持つファイルが 2 つあり、Allocation Extent Descriptor は別々の ECC ブロックにある | 両方を、LBA の順でない並びで`removed`にする`commit()` | 2 つの Allocation Extent Descriptor を、すべての File Entry を読んだ後に、LBA の昇順に読む |
| TU-83-463 | Extended Attribute ICB を持つファイルが 2 つあり、ICB は別々の ECC ブロックにある | 同上 | 2 つの ICB を、すべての File Entry を読んだ後に、LBA の昇順に読む |
| TU-83-464 | TU-83-166 と同じ | `commit()` | `kNoSpace`。Metadata Partition の空きと大きさが、記録の前と同じ |
| TU-83-465 | 8,193 個のファイル（1 度に読む File Entry より多い） | すべてを`removed`にする`commit()` | すべての File Entry のブロックが、Metadata Partition の空きに戻る |
| TU-83-466 | ルートの内容を File Entry の外に置いた BD-RE。Metadata Partition に空きが無く、Metadata File の Alignment Unit Size が 64 ブロックで、Physical Partition の空きは 1 つおきの ECC ブロックだけ（Metadata File を伸ばせない） | ルートのファイルを 1 つ除く`commit()` | `kNoSpace` |

離れた空きが多いときの記録（TU-83-467〜479）。Metadata Partition の全体が空いた ECC ブロックが 1 つおきに 120 個あり、空きのブロックは半分以下のボリュームを「離れたボリューム」とする。余裕は`CommitRequest::spare_ecc_blocks`のことで、書かなければ 4,096 とする。`fresh_blocks`は、作るファイルの数とする。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-83-467 | 離れたボリューム | 4,000 個のファイルを作る`commit()` | 新しいメタデータを書く範囲が 8 以下 |
| TU-83-468 | 同上 | 同上の後に読み直す | すべてのファイルがあり、解析の失敗が無い |
| TU-83-469 | 離れたボリューム。余裕が 0 | 640 個のファイルを作る`commit()` | Metadata Partition の大きさが変わらない |
| TU-83-470 | 離れたボリュームで、1 つおきの空きの後ろに続いた空きがある。余裕が 0 | 640 個のファイルを作る`commit()` | 作った File Entry がすべて続いた空きにあり、Metadata Partition の大きさが変わらない |
| TU-83-471 | 離れたボリューム | 4 個のファイルを作る`commit()` | 作った File Entry が最初の空きにあり、Metadata Partition の大きさが変わらない |
| TU-83-472 | 空きのブロックが半分を超える Metadata Partition | `placement_space()` | `extendable_ecc_blocks`が 0 |
| TU-83-473 | 離れたボリュームで、Physical Partition の空きが 1 つおきの ECC ブロックだけ | `placement_space()` | `extendable_ecc_blocks`が 0 |
| TU-83-474 | 離れたボリューム | 余裕 100 で`placement_space()` | `extendable_ecc_blocks`が 64 |
| TU-83-475 | 離れたボリューム。伸ばした場所への`WRITE(12)`が失敗し続ける | 640 個のファイルを作る`commit()`が失敗した後、もう一度行う | 成功し、新しいメタデータを書く範囲が 8 以下 |
| TU-83-476 | BD-R | 余裕 4,096 で`placement_space()` | `extendable_ecc_blocks`が 0 |
| TU-83-477 | 離れたボリュームで、余裕が 4,096、要る数が 4,096 より多い | `fresh_blocks`をその量にして 640 個のファイルを作る`commit()` | Metadata Partition の大きさが変わらない |
| TU-83-478 | Metadata File の領域が 3 つあり、1 つ目と 3 つ目は空いていて物理 LBA が続き、間の 2 つ目は別の場所にあって使っている | `placement_space()` | 範囲が 2 つ（1 つ目と 3 つ目） |
| TU-83-479 | Metadata File の領域が 2 つあり、どちらも空いていて、物理 LBA が続かない | `placement_space()` | 範囲が 2 つ |

> **番号 TU-83-124 は欠番とし、再利用しない。**`MetadataCommitter::max_extents_within_chain()` を削除した。

> **番号 TU-83-216 は欠番とし、再利用しない。**

> **番号 TU-83-27 は欠番とし、再利用しない。**

## BlockPlacer / write_order / FreshRanges（`block_placer.cpp`）

「列」は`write_order()`が返す、書く順番に並べたまとまりである。書かなければ、最大転送量は ECC ブロック 4 個、`max_gap_writes`は 8、指す File Entry の ECC ブロックの空きは無いとする。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-115-01 | 番号 10・11・12・50、最大転送量が ECC ブロック 4 個 | `write_order()` | まとまりは {10,11,12}・{50} |
| TU-115-02 | 番号 10〜14、最大転送量が 4 個 | 同上 | {10〜13}・{14} |
| TU-115-03 | 番号 10・11・50、`switches_first`が 11 と 50 | 同上 | {11}・{50}・{10} |
| TU-115-04 | 指す File Entry の ECC ブロックに空きがある | `take()` | その ECC ブロックに置く |
| TU-115-05 | 指す File Entry の ECC ブロックに空きが無く、列で前のまとまりに空きがある | 同上 | 前のまとまりに置く |
| TU-115-06 | 空きが、列で後のまとまりにだけある | 同上 | 値が無い |
| TU-115-07 | 空きが、同じまとまりの別の ECC ブロックにだけある | 同上 | 値が無い |
| TU-115-08 | 指す File Entry が無い。空きが最後のまとまりにだけある | 同上 | そこに置く |
| TU-115-09 | 指す File Entry が 2 つの ECC ブロックにある | 同上 | 列で前のほうに置く |
| TU-115-10 | 指す File Entry が、同じまとまりの 2 つの ECC ブロックにある | 同上 | どちらにも置かない |
| TU-115-11 | 書き換える ECC ブロックに空きが無く、半分以上空いた ECC ブロックがある | 同上 | そこに置く。`gap_writes()`が 1 |
| TU-115-12 | TU-115-11 の後、同じ ECC ブロックに空きが残る | もう一度`take()` | 同じ ECC ブロックに置く。`gap_writes()`は 1 のまま |
| TU-115-13 | `max_gap_writes`が 1。離れた半分以上空いた ECC ブロックが 2 つ | 1 つ目を埋めた後に`take()` | 値が無い |
| TU-115-14 | `max_gap_writes`が 1。続く半分以上空いた ECC ブロックが 2 つ | 同上 | 2 つ目に置く |
| TU-115-15 | 求める長さの続く空きが、どこにも無い | `take()` | 値が無い |
| TU-115-16 | 置いた ECC ブロックを`reject()`した | もう一度`take()` | 別の ECC ブロックに置く |
| TU-115-17 | 32 ブロックを超える長さ | `take()` | 値が無い |
| TU-115-18 | 列で後のまとまりの ECC ブロックが半分以上空いている。ほかに空きが無い | 同上 | 値が無い |
| TU-115-19 | 前に書く ECC ブロックが 2 つあり、1 つ目には続く空きが足りない | 続く 2 ブロックを`take()` | 2 つ目に置く |
| TU-115-20 | 上限 1。番号が続く、半分空いた ECC ブロック 5 つ。最大転送量は 4 つ分 | 4 つを埋めてから`take()` | 値が無い（5 つ目は別の`WRITE(12)`になる） |

`FreshRanges`（TU-115-21〜31）。範囲は、全体が空いた ECC ブロックの続く範囲の長さで書く。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-115-21 | 1 が 9 個 | `source_for(8)` | `kFront` |
| TU-115-22 | 1 が 9 個の後ろに 20 | `source_for(9)` | `kLongest` |
| TU-115-23 | 1 が 100 個。伸ばしてよい数が 50 | `source_for(50)` | `kExtension` |
| TU-115-24 | 同上 | `source_for(51)` | `kLongest` |
| TU-115-25 | 1 が 100 個。伸ばしてよい数が 50 | `count_for(0)` | 0 |
| TU-115-26 | 同上 | `count_for(50)` | 1 |
| TU-115-27 | 1・3・2。伸ばしてよい数が 0 | `count_for(5)` | 2（3 と 2） |
| TU-115-28 | 同上 | `count_for(7)` | 4（空きに入りきらない分を 1 と数える） |
| TU-115-29 | 2・3・2・3 | `longest_first()` | 2 つ目・4 つ目・1 つ目・3 つ目 |
| TU-115-30 | 範囲が無い | `source_for(1)` | `kFront` |
| TU-115-31 | 1 が 9 個。伸ばしてよい数が 0 | `source_for(9)` | `kLongest` |

## BlockSet（`block_set.cpp`）

範囲は「先頭+ブロック数」で書く。

| ID | 前提条件 / 入力値 | シナリオ | 期待結果 |
|----|------------------|---------|---------|
| TU-110-01 | 空の集合 | 10+5 を足す | 10+5 |
| TU-110-02 | 10+5 | 15+5 を足す | 10+10 |
| TU-110-03 | 15+5 | 10+5 を足す | 10+10 |
| TU-110-04 | 10+5 | 20+5 を足す | 10+5 と 20+5 |
| TU-110-05 | 10+5 と 20+5 | 12+10 を足す | 10+15 |
| TU-110-06 | 10+10 | 12+2 を足す | 10+10 |
| TU-110-07 | 空の集合 | 10+0 を足す | 空 |
| TU-110-08 | 10+10 | 13+4 を除く | 10+3 と 17+3 |
| TU-110-09 | 10+10 | 5+8 を除く | 13+7 |
| TU-110-10 | 10+10 | 15+10 を除く | 10+5 |
| TU-110-11 | 10+5、20+5、30+5 | 12+20 を除く | 10+2 と 32+3 |
| TU-110-12 | 10+5 と 20+5 | 15+5 を除く | 変わらない |

## RecordedBitmap / CandidateSet / ReferenceFilter（`reclaim_candidates.cpp`）

| ID | 前提条件 / 入力値 | シナリオ | 期待結果 |
|----|------------------|---------|---------|
| TU-111-01 | すべて空きの 64 ブロック | ブロック 3 を使用中にしたビット列と`compare()` | 使用中になる範囲が 3+1、空きになる範囲が無い |
| TU-111-02 | ブロック 3 が使用中の 64 ブロック | すべて空きのビット列と`compare()` | 空きになる範囲が 3+1、使用中になる範囲が無い |
| TU-111-03 | ブロック 3 が使用中の 64 ブロック | 同じビット列と`compare()` | どちらも無い |
| TU-111-04 | 使用中の 12 ブロック | 20 ブロックで、12 から後ろのブロック 15 だけが使用中のビット列と`compare()` | 使用中になる範囲が 15+1（伸ばした分は空きだったとみなす） |
| TU-111-05 | すべて空きの 64 ブロック | 3〜5 と 9 を使用中にしたビット列と、範囲 4+10 で`compare()` | 使用中になる範囲が 4+2 と 9+1（範囲の外を見ない） |
| TU-111-06 | すべて空きの 64 ブロック | ブロック 3 と 40 を使用中にしたビット列を範囲 0+32 で`assign()`し、同じビット列の全体と`compare()` | 使用中になる範囲が 40+1 |
| TU-111-07 | 使用中の 12 ブロック | 20 ブロックで 15 だけが使用中のビット列を`assign()`し、すべて使用中のビット列と`compare()` | 使用中になる範囲が 12+3 と 16+4 |
| TU-111-08 | Physical Partition 10+5、Metadata Partition 10+5 を足した`CandidateSet` | Physical Partition の 10+2 と Metadata Partition の 13+2 を除く | Physical Partition 12+3、Metadata Partition 10+3 |
| TU-111-09 | 両方の partition の 10+5 を候補にした`ReferenceFilter` | Physical Partition の 10+2 を`mark()` | Physical Partition だけが 12+3 になる |
| TU-111-10 | 同上 | Metadata Partition の 10+2 を`mark()` | Metadata Partition だけが 12+3 になる |
| TU-111-11 | 同上 | どちらでもない partition の 10+2 を`mark()` | 変わらない |
| TU-111-12 | 空の`BlockCandidates` | `empty()` | `true` |
| TU-111-13 | Physical Partition の範囲だけがある | `empty()` | `false` |
| TU-111-14 | Metadata Partition の範囲だけがある | `empty()` | `false` |

## xattr_space（`xattr_space.cpp`）

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-95-01 | 名前 `user.a`・値 3 バイト | `encode_xattr_attribute()` の結果を `ExtendedAttributeParser`・`XattrMapper` で読む | 同じ名前と値の `XattrEntry` |
| TU-95-02 | 空の空間 | `with_xattr()` で `user.a` を足す | embedded 側が Extended Attribute Header Descriptor とその属性、icb 側は空 |
| TU-95-03 | `user.a` を持つ空間 | 別の値で `with_xattr()` | `user.a` は 1 つだけで新しい値 |
| TU-95-04 | `user.a` だけを持つ空間 | 値なしで `with_xattr()` | embedded 側が空 |
| TU-95-05 | ほかの実装の Implementation Use 属性と File Times 属性と `user.a` を持つ空間 | `user.a` を除く | ほかの 2 つのバイト列が変わらない |
| TU-95-06 | `embedded_room` が属性を入れると超える | `with_xattr()` で足す | icb 側に入り、embedded 側は変わらない |
| TU-95-07 | icb 側にだけ `user.a` を持つ空間 | 値なしで `with_xattr()` | icb 側が空 |
| TU-95-08 | Application Use 属性を持つ空間 | `user.a` を足す | 新しい属性が Application Use 属性の前にあり、Header の 2 つの位置がそれぞれの最初の属性を指す |
| TU-95-09 | 合わせて 256 KiB を超える値 | `with_xattr()` | `kTooBig` |
| TU-95-10 | 属性の位置を決められない空間（長さが共通部より短い・4 の倍数でない・空間を超える、空間の終わりに共通部より短いバイト列が残る。embedded 側と icb 側） | `with_xattr()` | `kUnsupportedFormat` |
| TU-95-11 | `with_xattr()` で作った空間 | `stamp_attribute_header()` で位置 100 | 先頭の Descriptor が位置 100 として `DescriptorFactory::parse()` に受け入れられる |
| TU-95-12 | 位置と断片 1 つ | `attribute_icb_entry()` | File Type 8 の Extended File Entry で、`long_ad` が断片を指し、Information Length が断片の長さ |
| TU-95-13 | Application Use 属性を持たない空間 | `with_xattr()` で `user.a` を足す | Application Attributes Location が #FFFFFFFF |
| TU-95-14 | 短い属性を持つ icb 側 | 3000 バイトの値を icb 側に足す | 大きい属性が 2048 の倍数の位置から始まり、長さが 2048 の倍数で、前の隙間が `*UDF FreeEASpace`。2 つの属性が読める |
| TU-95-15 | icb 側の今の終わりが論理ブロックの境界まで 52 バイト未満 | 3000 バイトの値を icb 側に足す | 隙間を論理ブロックより短い 2 つの `*UDF FreeEASpace` で埋め、大きい属性が論理ブロックの境界から始まる。2 つの属性が読める |
| TU-95-16 | Implementation Use の属性で、Implementation Identifier の欄より短いもの | `with_xattr()` | その属性をバイト列のまま残す |
| TU-95-17 | 名前長が属性の長さを超える `*rurifs Linux XATTR` | その名前で値なしの`with_xattr()` | その属性を除かずに残す |
| TU-95-18 | ほかの実装の、論理ブロック以上で長さが論理ブロックの倍数でない属性 | `with_xattr()` | その属性の長さを変えない |
| TU-95-19 | 先頭が Extended Attribute Header Descriptor でない空間 | `stamp_attribute_header()` | 空間を変えない |
| TU-95-20 | 3 バイトと 3000 バイトの値 | `new_xattr_spaces()` | 小さい値は embedded 側、大きい値は icb 側に入る |
| TU-95-21 | icb 側に属性を`max_attributes`個持つ空間 | `with_xattr()`で icb 側に入る値を足す | `kTooBig` |
| TU-95-22 | embedded 側に属性を`max_attributes`個持つ空間 | `with_xattr()`で embedded 側に入る値を足す | `kTooBig` |
| TU-95-23 | icb 側に属性を`max_attributes` − 1 個持つ空間 | `with_xattr()`で icb 側に入る値を足す | 成功し、icb 側の属性が`max_attributes`個になる |
| TU-95-24 | `user.a` を持つ空間 | `find_xattr_value()` で `user.a` | その値 |
| TU-95-25 | `user.a` を持つ空間 | `find_xattr_value()` で `user.b` | 値なし |
| TU-95-26 | 属性に分けられない 8 バイト | `find_xattr_value()` | `kUnsupportedFormat` |
| TU-95-27 | 値の長さの欄が属性より長い属性 | `find_xattr_value()` | `kUnsupportedFormat` |

## journal_key（`journal_key.cpp`）

TU-106。ホスト側ジャーナルの識別鍵を作る・入れる・探す・読む。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|----------|----------|
| TU-106-01 | 16 バイトを返す乱数 | `make_journal_key()` | その 16 バイト |
| TU-106-02 | 8 バイトしか返さない乱数 | `make_journal_key()` | `kHostIo` |
| TU-106-03 | 識別鍵 | `journal_key_space()` の空間を `find_journal_key()` | 同じ識別鍵 |
| TU-106-04 | `user.a` だけを持つ空間 | `find_journal_key()` | 値なし |
| TU-106-05 | 版が 2 の識別鍵の属性 | `find_journal_key()` | `kUnsupportedFormat` |
| TU-106-06 | 値が 1 バイトの識別鍵の属性 | `find_journal_key()` | `kUnsupportedFormat` |
| TU-106-07 | 識別鍵 1 を持つ空間 | `with_journal_key()` で識別鍵 9 | 識別鍵 9 だけを持つ |
| TU-106-08 | File Entry に 1700 バイトの xattr を持つ空間 | `with_journal_key()` | `kTooBig`（File Entry に収まらない） |
| TU-106-09 | Metadata File の位置に識別鍵を持つ Extended File Entry | `read_journal_key()`（Mirror を使わない） | その識別鍵 |
| TU-106-10 | Mirror の位置に識別鍵を持つ Extended File Entry | `read_journal_key()`（Mirror を使う） | その識別鍵 |
| TU-106-11 | ゼロのブロック | `read_journal_key()` | `Error` |
| TU-106-12 | 読めないブロック | `read_journal_key()` | `Error` |
| TU-106-13 | 先頭 0xAB・末尾 0x01 の識別鍵 | `journal_key_name()` | `ab000000000000000000000000000001` |
| TU-106-14 | Terminating Descriptor のブロック | `read_journal_key()` | `kUnsupportedFormat` |
| TU-106-15 | 解けない Extended Attributes Space（8 バイト） | `with_journal_key()` | `Error` |
| TU-106-16 | 同上 | `find_journal_key()` | `kUnsupportedFormat` |
| TU-106-17 | Metadata Partition を持つ `VolumeLayout` | `metadata_entries_of()` | Metadata File・Mirror の File Entry の位置、Physical Partition の先頭、2 つの partition の参照番号 |
| TU-106-18 | Metadata Partition の無い `VolumeLayout` | `metadata_entries_of()` | 値なし |
| TU-106-19 | Metadata Partition が指す Physical Partition の無い `VolumeLayout` | `metadata_entries_of()` | 値なし |

