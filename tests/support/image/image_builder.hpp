// 仮想ディスクイメージ生成器 (VRS + AVDP + VDS)。
//
// **`src/` を include しない。** CRC・Tag Checksum・CS0 はこのディレクトリの
// 独自実装を使う（理由は udf_crc.hpp を参照）。
//
// メモリ上に組み立てた `std::vector<std::byte>` を返す。`ImageOpticalDevice` が
// そのまま読めるので、実機なしで `VolumeProbe` の全経路を通せる。
#ifndef RURIFS_TESTS_SUPPORT_IMAGE_IMAGE_BUILDER_HPP
#define RURIFS_TESTS_SUPPORT_IMAGE_IMAGE_BUILDER_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rurifs::image {

// ImageBuilder が生成するバイト列の書式を表す版。tests/support/image/ 配下の
// いずれかの実装を変更し、同じ入力パラメータでも ImageBuilder::build() の
// 出力バイト列が変わる場合はこの値を上げる。
// E2E テストの .cache/e2e-images/ キャッシュキーに組み込まれるため
// (tests/support/e2e/cached_image.hpp)、上げ忘れると古いキャッシュが再利用され続ける。
inline constexpr std::string_view kGeneratorFormatVersion = "g6";

// LVID の Next UniqueID の既定値。`build_file_entry()` が既定で書く UniqueID
// (`16 + tag_location`。tag_location は 32 ビット) のどれよりも大きい。
inline constexpr std::uint64_t kDefaultNextUniqueId = (std::uint64_t{1} << 32) + 16;

// Logical Block Size。BD は 2048 バイト固定。
inline constexpr std::size_t kLogicalBlockSize = 2048;

// VRS の開始 LBA。ボリューム空間の先頭から 32768 バイト目 (= 16 ブロック目)。
inline constexpr std::uint32_t kVrsStartLba = 16;

// 先頭候補の AVDP の既定位置 (3 候補 256 / N-256 / N のうち先頭)。
inline constexpr std::uint32_t kDefaultAnchorLba = 256;

// Main VDS の位置と長さ (ブロック数)。
inline constexpr std::uint32_t kMainVdsLba = 32;
inline constexpr std::uint32_t kVdsBlocks = 16;

// Reserve VDS の位置。Main VDS の解析に失敗したときのフォールバック先。
inline constexpr std::uint32_t kReserveVdsLba = 48;

// LVID (Logical Volume Integrity Descriptor) の位置と長さ。
inline constexpr std::uint32_t kLvidLba = 64;
inline constexpr std::uint32_t kLvidBlocks = 8;

// partition の開始 LBA。
inline constexpr std::uint32_t kPartitionStartLba = 80;

// `with_second_partition()` で置く 2 つ目の partition の開始 LBA と Partition Number。
inline constexpr std::uint32_t kSecondPartitionStartLba = 700;
inline constexpr std::uint16_t kSecondPartitionNumber = 1;

// 既定のボリューム全体のブロック数。
//
// AVDP の 3 候補 (256 / N-256 / N) が互いに重ならない大きさにしてある。
inline constexpr std::uint64_t kDefaultTotalBlocks = 1024;

// Descriptor Tag の大きさ。
inline constexpr std::size_t kDescriptorTagSize = 16;

// `truncate_at()` が残す先頭バイト数。タグ (16 バイト) は残り、本体が切れる。
inline constexpr std::size_t kTruncatedPrefixBytes = 64;

// `with_unknown_descriptor()` が書き込む Tag Identifier。
//
// ECMA-167 が割り当てていない値。`DescriptorFactory` が
// `UnknownDescriptor` を返すことの確認に使う。
inline constexpr std::uint16_t kUnknownTagId = 0x7FFF;

// `with_unknown_vrs_identifier()` が書き込む VRS 識別子。
//
// ECMA-167 と UDF のどちらも割り当てていない 5 文字。
// `VolumeProbe` がこれを読み飛ばして走査を続けることの確認に使う。
inline constexpr std::string_view kUnknownVrsIdentifier = "ZZZZZ";

// Metadata File の File Entry を置く LBA (partition 内の Logical Block Number 10)。
inline constexpr std::uint32_t kMetadataFileIcbLba = kPartitionStartLba + 10;

// Metadata Mirror File の File Entry を置く LBA (partition 内の Logical Block Number 11)。
inline constexpr std::uint32_t kMetadataMirrorFileIcbLba = kPartitionStartLba + 11;

// 固定の配置で、ツリー (File Set Descriptor から下の descriptor) を置くブロックの数。
// 既定のイメージでは Metadata File の大きさ (= Metadata Partition の大きさ) になる。
inline constexpr std::uint32_t kMetadataPartitionBlocks = 8;

// 固定の配置で、ツリーの先頭のブロックを置く LBA (partition 内の Logical Block Number 12)。
// 既定のイメージでは Metadata File の実体の先頭である。
inline constexpr std::uint32_t kMetadataDataLba = kPartitionStartLba + 12;

// 既定のイメージで Metadata Mirror File の実体を置く LBA。Metadata File の実体の直後に、
// 同じ中身を複製して置く。
inline constexpr std::uint32_t kMetadataMirrorDataLba = kMetadataDataLba + kMetadataPartitionBlocks;

// 固定の配置のツリーの各 descriptor の、ツリーの中での位置。既定のイメージでは、
// descriptor が記録する Metadata Partition の中の Logical Block Number そのものである。
// `with_partition_map()` を指定したイメージでは、記録するのは partition 内の番号
// (物理 LBA - `kPartitionStartLba`) になる。
inline constexpr std::uint32_t kFileSetBlock = 0;
inline constexpr std::uint32_t kRootIcbBlock = 1;
inline constexpr std::uint32_t kRootContentBlock = 2;
inline constexpr std::uint32_t kRegularFileIcbBlock = 3;
inline constexpr std::uint32_t kSubDirectoryIcbBlock = 4;
inline constexpr std::uint32_t kSubDirectoryContentBlock = 5;
inline constexpr std::uint32_t kExternalFileIcbBlock = 6;
inline constexpr std::uint32_t kCharacterDeviceIcbBlock = 7;

// 上の各 descriptor を置く物理 LBA。どちらの配置でも同じである。
inline constexpr std::uint32_t kFileSetLba = kMetadataDataLba + kFileSetBlock;
inline constexpr std::uint32_t kRootIcbLba = kMetadataDataLba + kRootIcbBlock;
// ルートディレクトリの内容 (FID 列)。
inline constexpr std::uint32_t kRootContentLba = kMetadataDataLba + kRootContentBlock;
// 通常ファイル (`kRegularFileName`) の File Entry。
inline constexpr std::uint32_t kRegularFileIcbLba = kMetadataDataLba + kRegularFileIcbBlock;
// 子ディレクトリ (`kSubDirectoryName`) の File Entry と内容 (親 FID のみ)。
inline constexpr std::uint32_t kSubDirectoryIcbLba = kMetadataDataLba + kSubDirectoryIcbBlock;
inline constexpr std::uint32_t kSubDirectoryContentLba =
    kMetadataDataLba + kSubDirectoryContentBlock;
// 外部エクステントのファイル (`kExternalFileName`) の File Entry。
inline constexpr std::uint32_t kExternalFileIcbLba = kMetadataDataLba + kExternalFileIcbBlock;
// `with_character_device()` が足すキャラクタデバイスの File Entry。
inline constexpr std::uint32_t kCharacterDeviceIcbLba = kMetadataDataLba + kCharacterDeviceIcbBlock;

// ルート直下の通常ファイルの名前。内容は immediate allocation で置く。
inline constexpr std::string_view kRegularFileName = "FILE.TXT";

// `kRegularFileName` の中身 (Embedded Data)。
inline constexpr std::string_view kRegularFileContent = "hello";

// ルート直下の子ディレクトリの名前。中身は親 FID だけである。
inline constexpr std::string_view kSubDirectoryName = "DIR";

// `kExternalFileName` の実体 (生バイト列) を置く LBA (partition 内の Logical Block Number 7)。
// File Entry は partition 0 を指す long_ad でここを指す。
inline constexpr std::uint32_t kExternalFileDataLba = kPartitionStartLba + 7;

// ルート直下の、中身を ICB の外 (`kExternalFileDataLba`) に持つファイルの名前。
inline constexpr std::string_view kExternalFileName = "EXTERN.TXT";

// `with_space_bitmaps()` が置く Unallocated Space Bitmap の Space Bitmap Descriptor の LBA。
inline constexpr std::uint32_t kSpaceBitmapLba = kPartitionStartLba + 30;

// `with_space_bitmaps()` が置く Metadata Bitmap File の File Entry と、その中身の
// Space Bitmap Descriptor の LBA。
inline constexpr std::uint32_t kMetadataBitmapFileIcbLba = kPartitionStartLba + 31;
inline constexpr std::uint32_t kMetadataBitmapLba = kPartitionStartLba + 32;

// `kExternalFileName` の中身。
inline constexpr std::string_view kExternalFileContent =
    "content stored outside the ICB, read via BlockCache";

// `with_character_device()` が足すキャラクタデバイスの名前。
inline constexpr std::string_view kCharacterDeviceName = "CHARDEV";

// File Set Descriptor に書く File Set Identifier。
inline constexpr std::string_view kFileSetIdentifier = "RURIFS TEST FILE SET";

// Metadata Partition Map の後半に書く値。
//
// `with_metadata_partition_map()` で指定する。指定しなければ、既定のイメージでは
// Metadata File・Mirror File の File Entry の位置などを指す値を書く。
// `with_partition_map(kMetadata)` だけを指定したときは後半がゼロのままになる。
struct MetadataPartitionMapSpec {
  std::uint32_t metadata_file_location = 0;
  std::uint32_t metadata_mirror_file_location = 0;
  // `std::nullopt` は Metadata Bitmap File ICB の省略を表す。
  // 省略時は sentinel 値 0xFFFFFFFF を書く。
  std::optional<std::uint32_t> metadata_bitmap_file_location = 0;
  std::uint32_t metadata_allocation_unit_size = 0;
  std::uint16_t metadata_alignment_unit_size = 0;
  bool metadata_duplicate_flag = false;
  // 真にすると Metadata Partition Map を下敷きの Type 1 Partition Map より前に置く。
  // 記録順は規格が定めないため、逆順のイメージも作れるようにしてある。
  bool record_metadata_map_first = false;
};

// Partition Map の種別。
//
// `src/` の `PartitionMapKind` とは別の型である（生成器は `src/` に依存しない）。
// 値の意味は Partition Map 種別ごとに対応する。
enum class PartitionMapKind : std::uint8_t {
  kPhysical,  // Type 1
  kSparable,  // Type 2 `*UDF Sparable Partition`
  kMetadata,  // Type 2 `*UDF Metadata Partition`
  kVirtual,   // Type 2 `*UDF Virtual Partition`
  kUnknown,   // Type 2 だが識別子が未知。`kUnsupported` の経路を作る
};

// 仮想ディスクイメージを組み立てるビルダ。
//
// 既定では「VRS + 先頭候補の AVDP + Main VDS + Reserve VDS + LVID」に加え、
// ツリーを Metadata Partition の中に置いた健全なイメージを作る。Partition Map は 2 件で、
// Physical (Partition Reference Number 0) と Metadata (Partition Reference Number 1) である。
// File Set Descriptor から下の descriptor は Metadata File の実体
// (`kMetadataDataLba` から `kMetadataPartitionBlocks` ブロック) に置き、
// Metadata Partition の中の番号を記録する。ルート直下は `FILE.TXT` (immediate allocation)・
// `DIR`・`EXTERN.TXT` (中身は partition 0 を指す long_ad) である。
// Metadata Mirror File は別のエクステントに同じ中身を複製して置き、Duplicate Metadata Flag を
// 立てる。Metadata Bitmap File は置かない (位置は指定なし)。
//
// `without_*` / `corrupt_*` / `truncate_at` で個別に崩す。
//
// 崩す指定はすべて LBA で行う。どの descriptor を壊したいかは
// `main_vds_lba_of()` などの位置取得関数で引ける。
class ImageBuilder {
 public:
  // ボリューム全体のブロック数を変える。N-256 / N の AVDP 探索に使う。
  ImageBuilder& with_total_blocks(std::uint64_t blocks);

  // 先頭候補の AVDP の位置を変える (既定は 256)。
  ImageBuilder& with_avdp_at(std::uint32_t lba);

  // 末尾 (N) にも AVDP を置く。256 を消したときの探索順の確認に使う。
  ImageBuilder& with_tail_avdp();

  // 先頭候補と末尾 (N) の AVDP に加えて、指定 LBA にも AVDP を置く。
  //
  // 3 候補 (256 / N-256 / N) すべてに AVDP があるイメージを作るために使う。
  // 呼ぶたびに 1 か所ずつ増える。
  ImageBuilder& with_extra_avdp_at(std::uint32_t lba);

  // 既定の VRS (LBA 16) に加えて、指定 LBA から `BEA01` / `NSR03` / `TEA01` を置く。
  //
  // 2 つ目以降のセッションの S+16 に VRS を持つイメージを作るために使う。
  // 呼ぶたびに 1 か所ずつ増える。
  ImageBuilder& with_extra_vrs_at(std::uint32_t lba);

  // VRS を置かない。
  ImageBuilder& without_vrs();

  // AVDP を 1 つも置かない。
  ImageBuilder& without_avdp();

  // VDS (Main / Reserve の両方) を置かない。
  ImageBuilder& without_vds();

  // Main VDS だけを置かない。Reserve VDS へのフォールバックを起こす。
  ImageBuilder& without_main_vds();

  // VDS に Partition Descriptor を置かない。
  //
  // Main / Reserve の双方に効く。partition が確定できないイメージを作る。
  ImageBuilder& without_pd();

  // VDS に Logical Volume Descriptor を置かない。Main / Reserve の双方に効く。
  ImageBuilder& without_lvd();

  // File Set Descriptor とルートディレクトリを置かない。
  //
  // partition の中身がゼロのままになり、File Set を読めないイメージになる。
  ImageBuilder& without_file_set();

  // LVID を置かない。
  //
  // LVD の Integrity Sequence Extent も長さ 0 にする。
  // 「読みに行った先が空」ではなく「参照そのものがない」状態を作るためである。
  ImageBuilder& without_lvid();

  // LVD の Integrity Sequence Extent が指す LBA を変える (既定は `kLvidLba`)。
  //
  // LVID 以外の descriptor を指すイメージを作るために使う。長さは変えない。
  ImageBuilder& with_integrity_at(std::uint32_t lba);

  // LVID の Free Space Table の値を変える (既定は 0)。
  //
  // 0xFFFFFFFF は「空きが不明」を表す。Pseudo OverWrite の partition を模擬するために使う。
  ImageBuilder& with_free_space(std::uint32_t blocks);

  // LVID の Next UniqueID の値を変える (既定は `kDefaultNextUniqueId`)。
  ImageBuilder& with_next_unique_id(std::uint64_t value);

  // Partition Descriptor を 2 つにする。既定の Partition Descriptor は Access Type を
  // overwritable (4) にして `kSecondPartitionStartLba` の手前で終わらせ、そこから最後までを
  // Access Type が `access_type` の 2 つ目 (`kSecondPartitionNumber`) にする。LVD の
  // Partition Map の最後に、2 つ目を指す Type 1 を足す。
  ImageBuilder& with_second_partition(std::uint32_t access_type);

  // 既定の (1 つ目の) Partition Descriptor の Access Type を変える。既定は read-only (1)、
  // `with_second_partition()` を指定したときは overwritable (4)。
  ImageBuilder& with_partition_access_type(std::uint32_t access_type);

  // 既定の (1 つ目の) Partition Descriptor の Partition Header に、Unallocated Space Table と
  // Unallocated Space Bitmap の short_ad の長さ (バイト) を書く。0 は記録しないことを表す。
  // 中身 (Space Bitmap Descriptor など) は置かない。既定はどちらも 0。
  ImageBuilder& with_unallocated_space(std::uint32_t table_bytes, std::uint32_t bitmap_bytes);

  // LVD と File Set Descriptor の Domain Identifier の Domain Flags を変える。既定では LVD は 0
  // で、 File Set Descriptor は Domain Identifier を書かない (ゼロのまま)。指定すると File Set
  // Descriptor にも `*OSTA UDF Compliant` の Domain Identifier を書く。 `with_large_tree()` の木の
  // File Set Descriptor には効かない。
  ImageBuilder& with_domain_flags(std::uint8_t lvd_flags, std::uint8_t fsd_flags);

  // 既定の (1 つ目の) partition に Unallocated Space Bitmap (`kSpaceBitmapLba`) を、Metadata
  // Partition に Metadata Bitmap File (`kMetadataBitmapFileIcbLba`) を置き、Partition Header と
  // Metadata Partition Map からそれぞれを指す。Unallocated Space Bitmap は partition の先頭の
  // 40 ブロックを使用中、残りを空きとし、Metadata Bitmap File は Metadata File の全ブロックを
  // 使用中とする。既定の配置 (Physical + Metadata) の固定のツリーで使う。partition は
  // 16,192 ブロックまで (Space Bitmap Descriptor が 1 論理ブロックに収まる大きさ)。
  // `with_unallocated_space()` の Unallocated Space Bitmap の長さより優先する。
  // Metadata Partition Map の Duplicate Metadata Flag は立てない (Mirror File
  // の実体は別に置いたまま)。
  ImageBuilder& with_space_bitmaps();

  // VRS に `CD001` を併記する (UDF Bridge / F-03)。
  ImageBuilder& with_iso9660_bridge();

  // VRS に `BOOT2` と `CDW02` を併記する。
  //
  // どちらも ECMA-167 が定める識別子だが rurifs は解釈しない。
  // 受理して走査を継続することの確認に使う。
  ImageBuilder& with_boot_sectors();

  // `NSR03` の手前に未知の識別子を持つセクタを置く。
  ImageBuilder& with_unknown_vrs_identifier();

  // `NSR03` の手前に全ゼロのセクタを 1 つ挟む。
  ImageBuilder& with_blank_vrs_sector();

  // VRS に `TEA01` を置かない。
  ImageBuilder& without_terminator();

  // `NSR03` の代わりに `NSR02` (ECMA-167 第2版の識別子) を置く。
  // `VolumeProbe` が旧版の識別子も受理することの確認に使う。
  ImageBuilder& with_nsr02();

  // LVD の Partition Map を `kind` の 1 件だけにする。
  //
  // Metadata File を置かず、ツリーは既定と同じ物理 LBA に置いて partition 0 の中の番号
  // (物理 LBA - `kPartitionStartLba`) を記録する。`kPhysical` を指定すると Metadata Partition
  // を持たないイメージになる。`kMetadata` を指定すると、下敷きの Type 1 の無い Metadata
  // Partition Map 1 件になる。
  ImageBuilder& with_partition_map(PartitionMapKind kind);

  // 既定の Metadata Partition Map の後半 (Metadata File Location 等) を `spec` の値にする。
  //
  // ツリーと Metadata File の配置は変えない。`with_partition_map()` と併せたときは、
  // 種別が `kMetadata` なら下敷きの Type 1 と併せて 2 件を置き、それ以外なら `spec` を使わない。
  ImageBuilder& with_metadata_partition_map(MetadataPartitionMapSpec spec);

  // Partition Map が指す Partition Number を変える (既定は 0)。すべての Partition Map に効く。
  //
  // Partition Descriptor 側の番号は 0 のままなので、既定以外を指定すると
  // 「マップが指す partition が VDS に存在しない」イメージになる。
  ImageBuilder& with_partition_map_number(std::uint16_t number);

  // AVDP が指す VDS の長さ (ブロック数) を変える (既定は `kVdsBlocks`)。
  //
  // descriptor の並びより短くすると、Terminating Descriptor に当たる前に
  // 走査範囲が尽きるイメージになる。Main / Reserve の双方に効く。
  ImageBuilder& with_vds_extent_blocks(std::uint32_t blocks);

  // Main VDS に未知 Tag Id の descriptor を 1 つ挿入する。
  ImageBuilder& with_unknown_descriptor();

  // ボリューム識別子 (PVD の Volume Identifier) を指定する。
  ImageBuilder& with_volume_identifier(std::string identifier);

  // ルート直下の通常ファイルと各ディレクトリ (root / DIR) の Permissions 欄に
  // 値を書く (既定は両方 0。UDF の許可ビットが1つも立たない)。
  //
  // E2Eテストが実際のカーネル `default_permissions` 判定を通るために使う
  // (`kAllPermissionsGranted` 等)。ユニット/統合テストはFUSEを経由せず直接
  // 呼び出すため影響を受けない。
  ImageBuilder& with_permissions(std::uint32_t file_permissions,
                                 std::uint32_t directory_permissions);

  // `FILE.TXT` の File Entry の Extended Attributes フィールドに、
  // Extended Attribute Header Descriptor と `attributes`
  // (`encode_*_attribute()` で作ったバイト列を並べたもの) を置く (既定は無し)。
  ImageBuilder& with_regular_file_extended_attributes(std::vector<std::byte> attributes);

  // `FILE.TXT` の中身 (Embedded Data) を `content` にする (既定は `kRegularFileContent`)。
  // File Entry の 1 ブロックに収まる長さにする。
  ImageBuilder& with_regular_file_content(std::string content);

  // ルート直下にキャラクタデバイスのファイル (`kCharacterDeviceName`) を足す (既定は無し)。
  //
  // File Type は 7 で、デバイス番号を Device Specification の Extended Attribute に置く。
  ImageBuilder& with_character_device(std::uint32_t major, std::uint32_t minor);

  // ルートディレクトリの中身を、`branch_factor` 分岐 × `depth` 階層
  // （root自身を含む）のディレクトリ木へ差し替える。`FILE.TXT`/`DIR`/`EXTERN.TXT` の
  // 固定の配置とは排他であり、`build()` はこちらを優先する。
  //
  // 各ディレクトリの中身 (FID列) が1ブロック(2048バイト)に収まるよう、
  // `branch_factor` は45以下を推奨する(メタデータ常駐メモリの実測用の
  // 大規模イメージ生成に使う)。末端の階層の子は、`file_content_size` (既定0) バイトの
  // ファイルにする。0 なら Allocation Descriptor を持たず、0 でなければ中身を
  // ツリーの後ろの物理ブロックに置き、partition 0 を指す long_ad で指す。0バイトのファイルは
  // サイズをカーネルが把握しているため`read(2)`がFUSEの`READ`要求を発行せず、
  // 実際のREAD経路を検証できない(TE-03の並行E2Eが対象とする経路)。
  // メタデータ常駐メモリの実測のようにメモリ量だけを見たい場合は既定の
  // 0のまま使う。
  //
  // 既定の配置では、ツリーを Metadata File の実体に置き、Metadata File の大きさはツリーの
  // ブロック数になる。Metadata Mirror File は Metadata File と同じエクステントを指し、
  // Duplicate Metadata Flag を立てない (複製するとイメージの大きさがほぼ倍になるため)。
  //
  // 木は先頭候補の AVDP (`kDefaultAnchorLba` = 256) より後ろに置かれる
  // (`with_avdp_at()` で先頭候補の AVDP を既定位置から動かしていても、木の開始位置は
  // 追随しない。既定位置より前へ動かした場合は呼び出し側の責務で重なりを
  // 避けること)。
  ImageBuilder& with_large_tree(std::uint32_t branch_factor, std::uint32_t depth,
                                std::uint32_t file_content_size = 0);

  // `with_large_tree(branch_factor, depth)` が生成する末端ファイル数
  // (`branch_factor` の `depth` 乗)。イメージを構築せずに期待値を求めるために使う。
  [[nodiscard]] static std::uint64_t large_tree_file_count(std::uint32_t branch_factor,
                                                           std::uint32_t depth) noexcept;

  // `with_large_tree(branch_factor, depth)` が生成するディレクトリ数
  // (root を含む各階層の合計。`sum_{k=0}^{depth-1} branch_factor^k`)。
  [[nodiscard]] static std::uint64_t large_tree_directory_count(std::uint32_t branch_factor,
                                                                std::uint32_t depth) noexcept;

  // `with_large_tree(branch_factor, depth, file_content_size)` を使う場合に
  // `with_total_blocks()` へ渡すべき最小のブロック数（安全余白なし）。
  [[nodiscard]] static std::uint64_t large_tree_required_blocks(
      std::uint32_t branch_factor, std::uint32_t depth,
      std::uint32_t file_content_size = 0) noexcept;

  // 指定 LBA の descriptor の CRC だけを不一致にする。Checksum と Tag Location は正しいまま。
  //
  // 呼ぶたびに対象が増える。
  ImageBuilder& corrupt_crc_at(std::uint32_t lba);

  // 指定 LBA の descriptor の Tag Location だけを不一致にする。Checksum と CRC は正しいまま。
  ImageBuilder& corrupt_tag_location_at(std::uint32_t lba);

  // 指定 LBA でイメージを打ち切る。その descriptor は本体の途中で切れる。
  ImageBuilder& truncate_at(std::uint32_t lba);

  // イメージを組み立てる。
  [[nodiscard]] std::vector<std::byte> build() const;

  // Main VDS 内で `index` 番目に置かれる descriptor の LBA。
  //
  // VDS は 1 ブロックに 1 descriptor ずつ、次の順で隙間なく並ぶ:
  // 0=PVD / 1=IUVD / 2=PD / 3=LVD / 4=USD / 5=TD。
  // `with_unknown_descriptor()` を指定した場合のみ 5=未知 descriptor / 6=TD となる
  // （TD より後ろの descriptor は読まれないため、未知 descriptor は TD の手前に入れる）。
  // `without_pd()` / `without_lvd()` を指定すると、その分だけ後続が繰り上がる。
  [[nodiscard]] static std::uint32_t main_vds_lba_of(std::uint32_t index);

  // Reserve VDS 内で `index` 番目に置かれる descriptor の LBA。並び順は Main VDS と同じ。
  [[nodiscard]] static std::uint32_t reserve_vds_lba_of(std::uint32_t index);

  // 現在の設定での先頭候補の AVDP の LBA。
  [[nodiscard]] std::uint32_t avdp_lba() const;

  // 現在の設定での末尾 AVDP の LBA (`with_total_blocks()` に追随する)。
  [[nodiscard]] std::uint32_t tail_avdp_lba() const;

 private:
  std::uint64_t total_blocks_ = kDefaultTotalBlocks;
  std::uint32_t avdp_lba_ = kDefaultAnchorLba;
  std::vector<std::uint32_t> extra_avdp_lbas_;
  std::vector<std::uint32_t> extra_vrs_lbas_;
  bool tail_avdp_ = false;
  bool has_vrs_ = true;
  bool has_avdp_ = true;
  bool has_main_vds_ = true;
  bool has_reserve_vds_ = true;
  bool has_pd_ = true;
  bool has_lvd_ = true;
  bool has_lvid_ = true;
  bool has_file_set_ = true;
  std::optional<std::uint32_t> integrity_lba_;
  std::uint32_t free_space_ = 0;
  std::uint64_t next_unique_id_ = kDefaultNextUniqueId;
  std::optional<std::uint32_t> second_partition_access_type_;
  std::optional<std::uint32_t> partition_access_type_;
  std::uint32_t unallocated_space_table_bytes_ = 0;
  std::uint32_t unallocated_space_bitmap_bytes_ = 0;
  std::uint8_t lvd_domain_flags_ = 0;
  bool space_bitmaps_ = false;
  std::optional<std::uint8_t> file_set_domain_flags_;
  bool iso9660_bridge_ = false;
  bool boot_sectors_ = false;
  bool unknown_vrs_identifier_ = false;
  bool blank_vrs_sector_ = false;
  bool has_terminator_ = true;
  bool nsr02_ = false;
  bool unknown_descriptor_ = false;
  // `std::nullopt` は既定 (Physical + Metadata の 2 件) を表す。
  std::optional<PartitionMapKind> partition_map_;
  std::optional<MetadataPartitionMapSpec> metadata_partition_map_;
  std::uint16_t partition_map_number_ = 0;
  std::uint32_t vds_extent_blocks_ = kVdsBlocks;
  std::string volume_identifier_ = "RURIFS TEST";
  std::vector<std::uint32_t> corrupt_crc_lbas_;
  std::optional<std::uint32_t> corrupt_location_lba_;
  std::optional<std::uint32_t> truncate_lba_;
  std::uint32_t file_permissions_ = 0;
  std::uint32_t directory_permissions_ = 0;
  std::optional<std::vector<std::byte>> regular_file_extended_attributes_;
  std::string regular_file_content_{kRegularFileContent};
  std::optional<std::pair<std::uint32_t, std::uint32_t>> character_device_;
  std::uint32_t large_tree_branch_factor_ = 0;
  std::uint32_t large_tree_depth_ = 0;
  std::uint32_t large_tree_file_content_size_ = 0;
};

}  // namespace rurifs::image

#endif  // RURIFS_TESTS_SUPPORT_IMAGE_IMAGE_BUILDER_HPP
