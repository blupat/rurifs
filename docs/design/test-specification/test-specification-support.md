# テスト仕様書: 仮想ディスクイメージ生成器

本書は [test-specification.md](../test-specification.md) のサブドキュメントであり、
仮想ディスクイメージ生成器（`tests/support/image/`）の観点を定める。

番号体系とテスト方針は親文書を参照する。
どう検証するか（手順）はテストコードが定め、本書には書かない。

---

## 仮想ディスクイメージ生成器

`tests/support/image/` は `src/` に依存しない独立実装である（生成器とパーサが同じ
バグを共有することを避けるための意図的な重複）。生成器自身にもテストを置き、
`src/udf/` の実装と独立に正しさを担保する。

| # | 前提条件/入力値 | シナリオ | 期待結果 |
|---|----------------|---------|---------|
| TU-22-01 | `"123456789"` | 生成器側の CRC-CCITT を呼ぶ | 既知ベクタと一致する |
| TU-22-02 | 16 バイトの Tag | 生成器側の Tag Checksum を計算する | バイト 4 を除く 15 バイトの総和になる |
| TU-22-56 | 全バイトが FFh の 16 バイトの Tag | 生成器側の Tag Checksum を計算する | 総和の下位 8 bit になる |
| TU-22-57 | 16 バイトより長いバイト列（17 バイト目以降だけが 0 でない） | 生成器側の Tag Checksum を計算する | 先頭 16 バイトだけから計算した値（0）になる |
| TU-22-03 | ASCII 文字列 | 生成器側の CS0 エンコードを呼ぶ | 圧縮 ID 8 で符号化される |
| TU-22-58 | U+00FF までの文字（Latin-1）だけの文字列 | 生成器側の CS0 エンコードを呼ぶ | 圧縮 ID 8 で符号化される |
| TU-22-04 | 非 ASCII を含む文字列 | 生成器側の CS0 エンコードを呼ぶ | 圧縮 ID 16 で符号化される |
| TU-22-05 | 既定の `ImageBuilder` | `build()` を呼ぶ | VRS + AVDP + VDS を含むイメージが得られる |
| TU-22-59 | 既定の `ImageBuilder` | `build()` を呼ぶ | AVDP の Main / Reserve VDS Extent が、2 つの VDS の位置と長さを指す |
| TU-22-06 | `build()` したイメージ | 全 descriptor の Tag Checksum と CRC を再計算する | すべて一致する（自己検証） |
| TU-22-07 | `with_avdp_at()` で位置を指定 | `build()` を呼ぶ | 指定位置に AVDP が置かれ、Tag Location が一致する |
| TU-22-60 | `with_tail_avdp()` を指定 | `build()` を呼ぶ | 最後のブロックに AVDP が置かれ、Tag Location が一致する |
| TU-22-08 | `corrupt_crc_at()` を指定 | `build()` を呼ぶ | 指定位置の CRC のみが不一致になり、他は正しいまま |
| TU-22-09 | `corrupt_tag_location_at()` を指定 | `build()` を呼ぶ | 指定位置の Tag Location のみが不一致になる |
| TU-22-10 | `truncate_at()` を指定 | `build()` を呼ぶ | 指定位置の descriptor が途中で切れる |
| TU-22-11 | `with_unknown_descriptor()` を指定 | `build()` を呼ぶ | VDS に未知 Tag Id の descriptor が入る |
| TU-22-12 | `without_vrs()` | `build()` を呼ぶ | VRS が存在しないイメージが得られる |
| TU-22-61 | `without_avdp()` と `with_tail_avdp()` を指定 | `build()` を呼ぶ | 既定の位置にも最後のブロックにも AVDP が置かれない |
| TU-22-62 | `without_vds()` | `build()` を呼ぶ | Main / Reserve の VDS と LVID が存在せず、AVDP は残るイメージが得られる |
| TU-22-13 | `with_partition_map(kind)` を Physical で指定 | `build()` を呼ぶ | LVD の Partition Map が Type 1 になる |
| TU-22-63 | `with_partition_map(kind)` を Physical 以外の各種別で指定 | `build()` を呼ぶ | LVD の Partition Map が Type 2 になり、種別ごとの Partition Type Identifier を持つ |
| TU-22-14 | 空のバイト列 / 1 バイト `0x00` | 生成器側の CRC-CCITT を呼ぶ | いずれも 0 を返す（初期値 0・最終 XOR なし） |
| TU-22-15 | 最上位ビットが立つ入力（`0x80` 始まり） | 生成器側の CRC-CCITT を呼ぶ | 多項式の XOR を経た値になり、`0x00` 始まりと異なる |
| TU-22-16 | 空文字列 | 生成器側の CS0 エンコードを呼ぶ | 空のバイト列を返す（圧縮 ID を付けない） |
| TU-22-17 | BMP 外の符号位置を含む文字列 | 生成器側の CS0 エンコードを呼ぶ | 圧縮 ID 16 でサロゲートペア（4 バイト）として符号化される |
| TU-22-18 | 固定長の領域と収まる文字列 | 生成器側の dstring エンコードを呼ぶ | 先頭に CS0、末尾 1 バイトに CS0 の長さが入り、間はゼロ埋めされる |
| TU-22-64 | 固定長の領域と空文字列 | 生成器側の dstring エンコードを呼ぶ | 領域全体がゼロになる（末尾の長さも 0） |
| TU-22-19 | `with_iso9660_bridge()` を指定 | `build()` を呼ぶ | VRS が `BEA01` / `CD001` / `NSR03` / `TEA01` の順に並ぶ (F-03) |
| TU-22-20 | `with_total_blocks()` と `with_tail_avdp()` を指定 | `build()` を呼ぶ | イメージ長が指定どおりになり、末尾ブロックに AVDP が置かれる |
| TU-22-21 | `with_volume_identifier()` を指定 | `build()` を呼ぶ | PVD の Volume Identifier が指定文字列の dstring になる |
| TU-22-22 | `without_main_vds()` を指定 | `build()` を呼ぶ | Main VDS だけが空になり、Reserve VDS は健全なまま残る |
| TU-22-23 | `with_boot_sectors()` を指定 | `build()` を呼ぶ | VRS に `BOOT2` / `CDW02` が `NSR03` の手前に並ぶ |
| TU-22-24 | `with_unknown_vrs_identifier()` を指定 | `build()` を呼ぶ | `NSR03` の直前に未知の識別子が入り、`TEA01` は `NSR03` の後ろに来る |
| TU-22-25 | `with_nsr02()` を指定 | `build()` を呼ぶ | `NSR03` の代わりに `NSR02` が置かれる |
| TU-22-26 | `with_extra_avdp_at()` を指定 | `build()` を呼ぶ | 主・末尾に加えて指定 LBA にも AVDP が置かれる |
| TU-22-27 | `without_pd()` を指定 | `build()` を呼ぶ | Partition Descriptor が VDS から抜け、後続の descriptor が繰り上がる |
| TU-22-65 | `without_lvd()` を指定 | `build()` を呼ぶ | Logical Volume Descriptor が VDS から抜け、後続の descriptor が繰り上がる |
| TU-22-66 | `with_free_space(blocks)` を指定 | `build()` を呼ぶ | LVID の Free Space Table の値が `blocks` になる |
| TU-22-28 | `without_lvid()` を指定 | `build()` を呼ぶ | LVID が置かれず、LVD の Integrity Sequence Extent が長さ 0 になる |
| TU-22-29 | `with_integrity_at()` を指定 | `build()` を呼ぶ | LVD の Integrity Sequence Extent が指定 LBA を指し、長さは変わらない |
| TU-22-30 | `with_partition_map_number()` を指定 | `build()` を呼ぶ | すべての Partition Map の Partition Number だけが変わり、Partition Descriptor の番号は 0 のまま |
| TU-22-31 | `with_vds_extent_blocks()` を指定 | `build()` を呼ぶ | AVDP の Main / Reserve VDS の長さが指定ブロック数になり、位置は変わらない |
| TU-22-32 | `with_partition_map(kSparable)` を指定 | `build()` を呼ぶ | LVD に長さ 64 の Sparable Partition Map（Partition Type Identifier が `*UDF Sparable Partition`）が入る |
| TU-22-37 | `FileEntryParams::permissions` に値を指定 | `build_file_entry()` / `build_extended_file_entry()` を呼ぶ | Permissions 欄（File Entry BP44）に指定した値が入る |
| TU-22-38 | `FileEntryParams::extended_attributes` にバイト列を指定 | 同上 | L_EA に長さが入り、Extended Attributes 欄に同じバイト列が並び、割り当て descriptor はその後ろに続く |
| TU-22-39 | `extended_attribute_icb_block` / `_partition` を指定 | 同上 | Extended Attribute ICB 欄（BP112 / EFE の対応欄）に long_ad が入る |
| TU-22-40 | `build_extended_attribute_header()` | 生成物の Tag を検証する | Tag Identifier が 262、Tag Checksum と CRC が正しい |
| TU-22-41 | `corrupt_checksum = true` の `build_extended_attribute_header()` | 同上 | Tag Checksum だけが 1 ずれる |
| TU-22-42 | `encode_implementation_use_attribute()` | 生成物を解析する | Attribute Type が 2048、Attribute Length が 4 の倍数、識別子と Implementation Use が入り、ヘッダチェックサムが正しい |
| TU-22-43 | `corrupt_header_checksum = true` の同関数 | 同上 | ヘッダチェックサムだけが一致しなくなる |
| TU-22-44 | `encode_device_specification_attribute()` | 生成物を解析する | Attribute Type が 12、major / minor が指定値になる |
| TU-22-45 | `encode_file_times_attribute()` | 生成物を解析する | Attribute Type が 5、File Time Existence と時刻列が入る |
| TU-22-46 | `encode_rurifs_xattr_attribute()` | 生成物を解析する | 名前長・値長・名前・値がこの順に並び、ヘッダチェックサムが正しい |
| TU-22-47 | `encode_generic_extended_attribute()` に 4 の倍数でない長さのペイロード | 生成物を解析する | Attribute Length が 4 の倍数へ切り上げられ、末尾がゼロで埋まる |
| TU-22-48 | `encode_application_use_attribute()` | 生成物を解析する | Attribute Type が 65536、ヘッダチェックサムが正しい |
| TU-22-51 | `encode_timestamp()` に `TypeAndTimezone` を与える | 生成物を解析する | 先頭 2 バイトが与えた値になり、既定では Type 1・TimeZone 0（`0x1000`）になる |
| TU-22-52 | `build_file_entry()` / `build_extended_file_entry()` に Modification Time・Attribute Time・Creation Time だけの月を与える | 生成物を解析する | 与えた日時の月だけがその値になり、他の日時の月は `month` のまま |
| TU-22-53 | `with_extra_vrs_at()` を指定 | `build()` を呼ぶ | 既定の LBA 16 に加えて、指定 LBA から `BEA01` / `NSR03` / `TEA01` が置かれる |
| TU-22-54 | `with_blank_vrs_sector()` を指定 | `build()` を呼ぶ | `NSR03` の直前に全ゼロのセクタが 1 つ入り、`TEA01` は `NSR03` の後ろに来る |
| TU-22-55 | `without_terminator()` を指定 | `build()` を呼ぶ | VRS が `BEA01` / `NSR03` で終わり、`TEA01` が置かれない |
| TU-22-67 | 既定の `ImageBuilder` | `build()` を呼ぶ | File Set Descriptor・ルートと `FILE.TXT`・`DIR`・`EXTERN.TXT` の File Entry・ディレクトリの中身が Metadata File の実体のブロックにあり、Tag Location が Metadata Partition の中のブロック番号である |
| TU-22-68 | 既定の `ImageBuilder` | `build()` を呼ぶ | LVD の File Set Descriptor の位置と、ルートの中身の FID の ICB の位置が、Partition Reference Number 1（Metadata Partition）を指す |
| TU-22-69 | 既定の `ImageBuilder` | `build()` を呼ぶ | Partition Map が Type 1・Metadata Partition Map の順に 2 件あり、Metadata Partition Map が Metadata File・Metadata Mirror File の File Entry の位置を指し、Metadata Bitmap File の位置は指定なしである |
| TU-22-70 | 既定の `ImageBuilder` | `build()` を呼ぶ | `EXTERN.TXT` の File Entry が Partition Reference Number 0 を指す long_ad を持ち、その位置に中身がある |
| TU-22-71 | 既定の `ImageBuilder` | `build()` を呼ぶ | Metadata Mirror File の File Entry が Metadata File と別のエクステントを指し、その中身が Metadata File の中身と同じで、Duplicate Metadata Flag が立つ |
| TU-22-72 | `with_large_tree()` を指定 | `build()` を呼ぶ | Metadata Mirror File の File Entry が Metadata File と同じエクステントを指し、Duplicate Metadata Flag が立たない |
| TU-22-73 | `with_partition_map(kind)` を Physical で指定 | `build()` を呼ぶ | Metadata File の File Entry が置かれず、LVD の File Set Descriptor の位置が Partition Reference Number 0 の、File Set Descriptor を置いた物理 LBA から partition の開始位置を引いたブロックを指す |
| TU-22-74 | `with_regular_file_extended_attributes()` に属性のバイト列を指定 | `build()` を呼ぶ | `FILE.TXT` の File Entry の Extended Attributes フィールドが、Extended Attribute Header Descriptor と指定したバイト列になる |
| TU-22-75 | `with_character_device()` に major・minor を指定 | `build()` を呼ぶ | ルートの中身に `CHARDEV` の FID が足され、その File Entry の File Type が 7 で、Device Specification の属性が指定した major・minor を持つ |
| TU-22-76 | `with_large_tree()` に 0 でない `file_content_size` を指定 | `build()` を呼ぶ | 末端のファイルの File Entry が Partition Reference Number 0 を指す long_ad を持ち、その位置に中身がある |
| TU-22-77 | `with_second_partition(1)` を指定 | `build()` を呼ぶ | 既定の Partition Descriptor の Access Type が 4 で LBA 700 の手前で終わり、Partition Number 1・Access Type 1・LBA 700 から始まる Partition Descriptor があり、LVD の最後の Partition Map が Partition Number 1 を指す Type 1 である |
| TU-22-78 | `with_partition_access_type(4)` を指定 | `build()` を呼ぶ | 1 つ目の Partition Descriptor の Access Type が 4 |
| TU-22-79 | `with_unallocated_space(2048, 4096)` を指定 | `build()` を呼ぶ | 1 つ目の Partition Descriptor の Partition Contents Use の 0 バイト目の short_ad の長さが 2048、8 バイト目が 4096 |
| TU-22-80 | `with_domain_flags(1, 2)` を指定 | `build()` を呼ぶ | LVD の Domain Identifier の Identifier Suffix の 3 バイト目が 1、FSD のものが 2 |
| TU-22-81 | `with_space_bitmaps()` を指定 | `build()` を呼ぶ | 1 つ目の Partition Descriptor の Partition Contents Use の 8 バイト目の short_ad が、Space Bitmap Descriptor を置いた位置と長さを指し、Metadata Partition Map の Metadata Bitmap File の位置に、Space Bitmap Descriptor を中身に持つ File Entry がある |
| TU-22-82 | `FileEntryParams::unique_id` を指定しない、Tag Location が 5 | `build_file_entry()` と `build_extended_file_entry()` を呼ぶ | UniqueID の欄が 21（16 + Tag Location） |
| TU-22-83 | `FileEntryParams::unique_id` に 77 を指定 | 同上 | UniqueID の欄が 77 |
| TU-22-84 | 既定の `ImageBuilder` | `build()` を呼ぶ | LVID の Next UniqueID が 2^32 + 16（どの `16 + Tag Location` よりも大きい） |
| TU-22-85 | `with_next_unique_id(17)` を指定 | `build()` を呼ぶ | LVID の Next UniqueID が 17 |
| TU-22-86 | `FileSetParams` に System Stream Directory ICB の位置（ブロック 7、Partition Reference Number 1）を指定 | `build_file_set_descriptor()` を呼ぶ | System Stream Directory ICB の `long_ad` が長さ 2048 でその位置を指す |
| TU-22-87 | `FileSetParams` に System Stream Directory ICB を指定しない | `build_file_set_descriptor()` を呼ぶ | System Stream Directory ICB の `long_ad` がすべてゼロ |
| TU-22-88 | `FileIdentifierParams::icb_unique_id` に 0x12345678 を指定 | `build_file_identifier()` を呼ぶ | ICB の `long_ad` の Implementation Use の後ろ 4 バイトが、その値のリトルエンディアン |
| TU-22-89 | 既定のイメージと、`with_space_bitmaps()` を指定したイメージ | `build()` を呼ぶ | Metadata Partition Map の Duplicate Metadata Flag が、既定では 1、`with_space_bitmaps()` では 0 |
| TU-22-90 | `with_regular_file_content()` に 1,000 バイトの内容を指定 | `build()` を呼ぶ | `FILE.TXT` の File Entry の Information Length と embedded data が、指定した内容になる |

> **番号 TU-22-33〜36 / TU-22-49 / TU-22-50 は欠番とし、再利用しない。**生成器から Sparing Table を
> 書き出す機能を削除した（A-24）。TU-22-32 は Sparable Partition Map を識別子だけで置く形に書き換えた。
