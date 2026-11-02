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

> **TU-16-20 を削除した。**Tag Id 261 (File Entry) は M2-b で `FileEntry` として
> 解析するようになり、「未対応の Tag Id が `UnknownDescriptor` になる」ことを
> Tag 261 で検証できなくなったためである。同じ検証は、どの descriptor にも割り当てられて
> いない Tag Id 300 を使う TU-16-75 が受け持つ。
> **番号 TU-16-20 は欠番とし、再利用しない。**過去のコミットと作業記録に残る ID が
> 別のテストを指すことになるのを避ける。

## VolumeProbe

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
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
| TU-36-25 | 存在しない Partition Reference Number を持つ long_ad のエクステントを持つディレクトリ | `build()` を呼ぶ | そこで読み出しを打ち切り、子が 1 件も現れない |
| TU-36-26 | ディレクトリのエクステントの読み出しに MEDIUM ERROR を注入したイメージ | `build()` を呼ぶ | 読み出しを打ち切り、`kDeviceIo` が記録される |
| TU-36-27 | 記録済み終端より後ろを指すディレクトリのエクステント | `build()` を呼ぶ | 読み出しを打ち切り、記録が残る |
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

## to_time_point / has_out_of_range_timezone / has_out_of_range_fields（日時の変換と判定）

ディスク上の timestamp を UTC を基準にした時点へ変換する。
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

## XattrMapper（xattr 名前空間へのマッピング）

`RawExtendedAttribute` の並びを `XattrEntry`（完全名・値・読み取り専用フラグ）へ
写す。マッピング先は本プロジェクトが定義した `*blurayfs Linux XATTR` と、
UDF 2.60 が定める識別子に対応する `user.udf.*` の 2 系統である。

マッピングしない属性は無視する。Free EA Space / Free App EA Space は空き領域であり、
未知の識別子は名前を決められないためである。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-41-01 | `*blurayfs Linux XATTR`（名前 `user.foo`、値 3 バイト） | `map()` を呼ぶ | 1 件返り、名前が `user.foo`、値が一致し、`read_only` が偽 |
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
| TU-41-14 | 同じ名前を持つ `*blurayfs Linux XATTR` 2 件 | `map()` を呼ぶ | 先に現れたほうだけを返す（名前は一意である） |
| TU-41-15 | マッピング対象と対象外を混ぜた 4 件 | `map()` を呼ぶ | 対象分だけが記録順に返る |
| TU-41-16 | 空の並び | `map()` を呼ぶ | 空の並びが返る |
| TU-41-17 | 同上で名前が `security.foo` / `trusted.foo` | `map()` を呼ぶ | どちらもマッピングする（許可する名前空間である） |
| TU-41-18 | 同上で名前が `system.posix_acl_access` | `map()` を呼ぶ | マッピングしない（`system.` は MVP では扱わない） |
| TU-41-19 | 同上で名前が 256 バイト | `map()` を呼ぶ | マッピングしない（Linux の xattr 名の上限を超える） |
| TU-41-20 | 可変部が 8 バイトに満たない `*blurayfs Linux XATTR` | `map()` を呼ぶ | マッピングせず、失敗を記録する |
| TU-41-21 | 識別子を持つが型が Application Use の属性 | `map()` を呼ぶ | マッピングしない（Implementation Use だけを写す） |
| TU-41-22 | 型は Implementation Use だが識別子を持たない属性 | `map()` を呼ぶ | マッピングせず、失敗も記録しない（`InodeAttr` 側で使う属性である） |
| TU-41-23 | 既知の UDF 属性で、値が `max_value_bytes` を超える | `map()` を呼ぶ | マッピングせず、`kUnsupportedFormat` を記録する |
| TU-41-24 | `path` に空文字列を渡し、可変部が壊れた属性を写す | `map()` を呼ぶ | 失敗を記録し、その `path` は値を持たない |
| TU-41-25 | ログ水準を `kError` にして、可変部が壊れた属性を写す | `map()` を呼ぶ | 警告を出さずに失敗を記録する |

## classify_format（非対応フォーマット・ブランクの判定）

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

