// ICB (File Entry 系 descriptor) と Allocation Descriptor の列を合成するテスト用生成器。
//
// `image_builder.hpp` が扱う VRS/AVDP/VDS/LVID の合成とは独立に、
// ディレクトリツリー (M2-b) のテストで必要な Allocation Extent Descriptor
// (AED) と short_ad / long_ad Allocation Descriptor の合成だけを提供する。
//
// `src/` に依存しない。CRC・Tag Checksum は `udf_crc.hpp` を典拠とする。
#ifndef RURIFS_TESTS_SUPPORT_IMAGE_ICB_BUILDER_HPP
#define RURIFS_TESTS_SUPPORT_IMAGE_ICB_BUILDER_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace rurifs::image {

// 1 論理ブロック (2048 バイト) の大きさ。`src/common/types.hpp` の
// `kLogicalBlockSize` と意図的に重複する定数 (生成器は `src/` に依存しない)。
inline constexpr std::size_t kIcbLogicalBlockSize = 2048;

// short_ad 1 件、8 バイトを符号化する。
//
// length: バイト長 (下位 30 bit に収まる値であること)
// type:   上位 2 bit。0=recorded, 1=not recorded, 2=not allocated, 3=継続
// block:  partition 内の Logical Block Number
[[nodiscard]] std::vector<std::byte> encode_short_ad(std::uint32_t length, std::uint8_t type,
                                                     std::uint32_t block);

// long_ad 1 件、16 バイトを符号化する。
// Implementation Use (6 バイト) はゼロで埋める。
[[nodiscard]] std::vector<std::byte> encode_long_ad(std::uint32_t length, std::uint8_t type,
                                                    std::uint32_t block,
                                                    std::uint16_t partition_reference_number);

// Allocation Extent Descriptor (Tag 258) を 1 論理ブロック分
// (`kIcbLogicalBlockSize` バイト) 合成する。末尾はゼロで埋める。
//
// tag_location:    Descriptor Tag の Tag Location。この descriptor を記録する partition 内に
//        おける Logical Block Number。物理 LBA ではない
// previous_location: Previous Allocation Extent Location フィールド
// allocation_descriptors: 後続の Allocation Descriptor の列の生バイト列
// corrupt_checksum: true なら Tag Checksum を 1 加算して破壊する
//        (タグ検証失敗のテスト用)
[[nodiscard]] std::vector<std::byte> build_allocation_extent_descriptor(
    std::uint32_t tag_location, std::uint32_t previous_location,
    std::span<const std::byte> allocation_descriptors, bool corrupt_checksum = false);

// Space Bitmap Descriptor (Tag 264) を 1 論理ブロック分合成する。末尾はゼロで埋める。
// number_of_bits: Number of Bits。bitmap: ビット列 (長さが Number of Bytes になる)。
// ヘッダ (24 バイト) とビット列が 1 論理ブロックに収まること (16,192 ブロック分まで)
[[nodiscard]] std::vector<std::byte> build_space_bitmap_descriptor(
    std::uint32_t tag_location, std::uint32_t number_of_bits, std::span<const std::byte> bitmap);

// Type=1 (現地時刻)、TimeZone=0 (UTC からの差なし) の Type and Timezone。
inline constexpr std::uint16_t kLocalTimeUtc = 0x1000;

// UDF タイムスタンプ 1 件、12 バイトを符号化する。
// 値の妥当性は検証しない (暦として不正な年月日の組でもそのまま書く)。
[[nodiscard]] std::vector<std::byte> encode_timestamp(
    std::int16_t year, std::uint8_t month, std::uint8_t day, std::uint8_t hour, std::uint8_t minute,
    std::uint8_t second, std::uint16_t type_and_timezone = kLocalTimeUtc);

// File Entry (Tag 261) / Extended File Entry (Tag 266) の合成パラメータ。
struct FileEntryParams {
  std::uint32_t tag_location =
      0;  // Descriptor Tag の Tag Location (partition 相対の Logical Block Number)
  std::uint8_t file_type = 5;  // 4=ディレクトリ、5=通常ファイル
  std::uint16_t icb_flags =
      0;  // 下位 3 bit が AD 種別。0=short_ad、1=long_ad、3=immediate allocation
  std::uint64_t information_length = 0;
  std::uint16_t file_link_count = 1;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::int16_t year = 2026;
  std::uint8_t month = 8;
  std::uint8_t day = 29;
  // すべての日時に書く Type and Timezone。
  std::uint16_t type_and_timezone = kLocalTimeUtc;
  // その日時だけに書く月。空なら `month` を書く。Creation Time は Extended File Entry だけが持つ。
  std::optional<std::uint8_t> modification_month{};
  std::optional<std::uint8_t> attribute_month{};
  std::optional<std::uint8_t> creation_month{};
  // Allocation Descriptor の列。`icb_flags` の下位 3 bit が 3 のときは embedded data そのもの。
  std::span<const std::byte> allocation_descriptors;
  // Extended File Entry のみ有効。Stream Directory ICB の位置 (0/0 なら「無し」)。
  std::uint32_t stream_directory_block = 0;
  std::uint16_t stream_directory_partition = 0;
  // Permissions 欄。`mode` の出どころになる。
  std::uint32_t permissions = 0;
  // File Entry に embedded された Extended Attributes Space の生バイト列。長さがそのまま L_EA
  // になる。
  std::span<const std::byte> extended_attributes{};
  // Extended Attribute ICB の位置と長さ。長さ 0 なら「無し」。
  std::uint32_t extended_attribute_icb_block = 0;
  std::uint16_t extended_attribute_icb_partition = 0;
  std::uint32_t extended_attribute_icb_length = 0;
  // UniqueID の欄。空なら `16 + tag_location` を書く (File Entry ごとに別の値になる)。
  std::optional<std::uint64_t> unique_id{};
  bool corrupt_checksum = false;
};

// UDF Permissions の全ビットを立てた値 (rwxrwxrwx 相当)。
//
// E2Eテストがマウントを検証するプロセスのuid/gidに関わらずアクセスできるよう、
// `ImageBuilder::with_permissions()` に渡す既定候補として用意する。
inline constexpr std::uint32_t kAllPermissionsGranted = 0x1CE7;

// File Entry (Tag 261) を 1 論理ブロック分合成する。末尾はゼロで埋める。
[[nodiscard]] std::vector<std::byte> build_file_entry(const FileEntryParams& params);

// Extended File Entry (Tag 266) を 1 論理ブロック分合成する。末尾はゼロで埋める。
[[nodiscard]] std::vector<std::byte> build_extended_file_entry(const FileEntryParams& params);

// `*rurifs Linux XATTR` の識別子。`src/udf/xattr_mapper.cpp` が同じ文字列を
// 持つが、生成器は `src/` に依存しないため意図的に重複させる。
inline constexpr std::string_view kRurifsXattrIdentifier = "*rurifs Linux XATTR";

// Extended Attribute Header Descriptor (Tag 262) を合成する。
//
// 戻り値は 24 バイトである。Extended Attributes Space の先頭に置き、後ろへ属性を連結する。
//
// tag_location:            Descriptor Tag の Tag Location (partition 相対の Logical Block Number)
// implementation_location: Implementation Attributes Location
// application_location:    Application Attributes Location
[[nodiscard]] std::vector<std::byte> build_extended_attribute_header(
    std::uint32_t tag_location, std::uint32_t implementation_location,
    std::uint32_t application_location, bool corrupt_checksum = false);

// 共通部 (Type / Subtype / Attribute Length) だけを持つ Extended Attribute を合成する。
//
// 戻り値は 4 バイト境界へパディング済みであり、そのまま次の属性を連結できる。
[[nodiscard]] std::vector<std::byte> encode_generic_extended_attribute(
    std::uint32_t type, std::uint8_t subtype, std::span<const std::byte> payload);

// Implementation Use Extended Attribute (Type 2048) を合成する。
//
// ヘッダチェックサムは算出して書き込む。
// `corrupt_header_checksum` を真にすると、算出値と異なる値を書く。
[[nodiscard]] std::vector<std::byte> encode_implementation_use_attribute(
    std::string_view identifier, std::span<const std::byte> use,
    bool corrupt_header_checksum = false);

// Application Use Extended Attribute (Type 65536) を合成する。
// ヘッダチェックサムの扱いは `encode_implementation_use_attribute()` と同じ。
[[nodiscard]] std::vector<std::byte> encode_application_use_attribute(
    std::string_view identifier, std::span<const std::byte> use,
    bool corrupt_header_checksum = false);

// Device Specification Extended Attribute (Type 12) を合成する。
[[nodiscard]] std::vector<std::byte> encode_device_specification_attribute(std::uint32_t major,
                                                                           std::uint32_t minor);

// File Times Extended Attribute (Type 5) を合成する。
//
// existence: File Time Existence。ビット 0 が生成日時の有無
// times:     File Times 本体 (`encode_timestamp()` の連結)
[[nodiscard]] std::vector<std::byte> encode_file_times_attribute(std::uint32_t existence,
                                                                 std::span<const std::byte> times);

// `*rurifs Linux XATTR` 形式の Implementation Use Extended Attribute を合成する。
//
// 可変部は 名前長 (Uint32) / 値長 (Uint32) / 名前 / 値 の順に並ぶ。
[[nodiscard]] std::vector<std::byte> encode_rurifs_xattr_attribute(
    std::string_view name, std::span<const std::byte> value);

// File Identifier Descriptor (Tag 257) の合成パラメータ。
struct FileIdentifierParams {
  std::uint32_t tag_location =
      0;  // Descriptor Tag の Tag Location (partition 相対の Logical Block Number)
  std::uint8_t file_characteristics = 0;  // 0x02=ディレクトリ、0x04=削除済み、0x08=親
  std::uint32_t icb_block = 0;
  std::uint16_t icb_partition = 0;
  std::string_view name;  // 空なら Parent FID (L_FI=0)
  std::uint16_t length_of_implementation_use = 0;
  bool corrupt_checksum = false;
  // ICB の long_ad の Implementation Use に書く UDF Unique ID。
  std::uint32_t icb_unique_id = 0;
  // 値があれば name の代わりにこのバイト列をそのまま識別子領域へ書き込む。
  // 削除済みエントリの圧縮ID 254/255 は encode_cs0() の対象 (UTF-8→CS0) 外であるため
  std::optional<std::vector<std::byte>> raw_identifier = std::nullopt;
};

// File Identifier Descriptor (Tag 257) を 1 件合成する。
//
// 戻り値は 4 バイト境界へパディング済みであり、そのまま次の FID を連結できる。
// Descriptor CRC Length にはパディングを含めない。
[[nodiscard]] std::vector<std::byte> build_file_identifier(const FileIdentifierParams& params);

// File Set Descriptor (Tag 256) の合成パラメータ。
struct FileSetParams {
  std::uint32_t tag_location =
      0;  // Descriptor Tag の Tag Location (partition 相対の Logical Block Number)
  std::uint32_t root_icb_block = 0;      // Root Directory ICB の Logical Block Number
  std::uint16_t root_icb_partition = 0;  // Root Directory ICB の Partition Reference Number
  std::string_view logical_volume_identifier;
  std::string_view file_set_identifier;
  // 値があれば Domain Identifier に `*OSTA UDF Compliant`（UDF 2.60）と、この Domain Flags を書く。
  // 無ければ Domain Identifier はゼロのまま。
  std::optional<std::uint8_t> domain_flags{};
  // System Stream Directory ICB の位置。ブロックと partition がどちらも 0 なら「無し」。
  std::uint32_t system_stream_icb_block = 0;
  std::uint16_t system_stream_icb_partition = 0;
  bool corrupt_checksum = false;
};

// File Set Descriptor (Tag 256) を 1 論理ブロック分合成する。末尾はゼロで埋める。
[[nodiscard]] std::vector<std::byte> build_file_set_descriptor(const FileSetParams& params);

}  // namespace rurifs::image

#endif  // RURIFS_TESTS_SUPPORT_IMAGE_ICB_BUILDER_HPP
