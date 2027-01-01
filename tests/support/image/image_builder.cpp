// image_builder.hpp の実装。`src/` を include しない（理由はヘッダを参照）。
#include "support/image/image_builder.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <span>
#include <string>
#include <string_view>

#include "support/image/icb_builder.hpp"
#include "support/image/udf_crc.hpp"
#include "support/image/udf_unicode.hpp"

namespace rurifs::image {
namespace {

// File Type。
constexpr std::uint8_t kFileTypeDirectory = 4;
constexpr std::uint8_t kFileTypeRegular = 5;
constexpr std::uint8_t kFileTypeCharDevice = 7;

// ICB Flags の下位 3 bit。
constexpr std::uint16_t kAdTypeShort = 0;
constexpr std::uint16_t kAdTypeLong = 1;
constexpr std::uint16_t kAdTypeEmbedded = 3;

// File Characteristics。
constexpr std::uint8_t kCharacteristicDirectory = 0x02;
constexpr std::uint8_t kCharacteristicParent = 0x08;

// partition 内の Logical Block Number を返す。partition の開始 LBA を引くだけである。
[[nodiscard]] constexpr std::uint32_t partition_block_of(std::uint32_t lba) {
  return lba - kPartitionStartLba;
}

void append_bytes(std::vector<std::byte>& out, const std::vector<std::byte>& tail) {
  out.insert(out.end(), tail.begin(), tail.end());
}

[[nodiscard]] std::vector<std::byte> to_bytes(std::string_view text) {
  std::vector<std::byte> out;
  out.reserve(text.size());
  for (const char letter : text) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(letter)));
  }
  return out;
}

// 組み立て中のイメージへ、ブロック単位でバイト列を書き込む。
class BlockWriter {
 public:
  explicit BlockWriter(std::vector<std::byte>& image) : image_(image) {}

  // `lba` のブロックの先頭から `bytes` を書く。イメージの終わりを越えてはならない。
  void operator()(std::uint32_t lba, std::span<const std::byte> bytes) const {
    const std::size_t offset = static_cast<std::size_t>(lba) * kLogicalBlockSize;
    assert(offset + bytes.size() <= image_.size());
    std::ranges::copy(bytes, image_.begin() + static_cast<std::ptrdiff_t>(offset));
  }

  // `from_lba` から `blocks` ブロックを `to_lba` へ写す。
  void copy_blocks(std::uint32_t from_lba, std::uint32_t to_lba, std::uint32_t blocks) const {
    const std::size_t from = std::size_t{from_lba} * kLogicalBlockSize;
    const std::size_t length = std::size_t{blocks} * kLogicalBlockSize;
    (*this)(to_lba, std::span<const std::byte>(image_).subspan(from, length));
  }

 private:
  std::vector<std::byte>& image_;
};

// ツリー (File Set Descriptor から下の descriptor) を置く空間。
//
// ツリーの中の位置 (`kFileSetBlock` など) から、置く物理 LBA と、descriptor が記録する
// Logical Block Number・Partition Reference Number を決める。既定の配置では
// Metadata File の実体を空間にし、Metadata Partition の中の番号を記録する
// (Partition Reference Number 1)。`with_partition_map()` の配置では、同じ物理 LBA を
// partition 0 のブロックとして記録する。
struct TreeSpace {
  std::uint32_t base_lba = kMetadataDataLba;
  std::uint32_t block_offset = 0;
  std::uint16_t partition = 1;
  // ファイルの中身を置く Physical Partition の Partition Reference Number。
  std::uint16_t data_partition = 0;

  [[nodiscard]] std::uint32_t lba_of(std::uint32_t block) const { return base_lba + block; }
  [[nodiscard]] std::uint32_t recorded(std::uint32_t block) const { return block_offset + block; }
};

// 既定の配置の空間。`base_lba` から始まる Metadata File の実体の中の番号を記録する。
// Metadata Partition Map を先に記録するときは、Metadata が Partition Reference Number 0、
// Physical が 1 になる。
[[nodiscard]] TreeSpace metadata_space(std::uint32_t base_lba, bool metadata_map_first) {
  return TreeSpace{.base_lba = base_lba,
                   .block_offset = 0,
                   .partition = metadata_map_first ? std::uint16_t{0} : std::uint16_t{1},
                   .data_partition = metadata_map_first ? std::uint16_t{1} : std::uint16_t{0}};
}

// `with_partition_map()` の配置の空間。partition 0 の中の番号を記録する。
[[nodiscard]] TreeSpace physical_space(std::uint32_t base_lba) {
  return TreeSpace{.base_lba = base_lba,
                   .block_offset = partition_block_of(base_lba),
                   .partition = 0,
                   .data_partition = 0};
}

// File Set Descriptor を空間のブロック 0 に、ルートの File Entry を指す形で置く。
void place_file_set_descriptor(const BlockWriter& place_block, const TreeSpace& space,
                               std::string_view logical_volume_identifier,
                               std::optional<std::uint8_t> domain_flags) {
  place_block(space.lba_of(kFileSetBlock),
              build_file_set_descriptor({.tag_location = space.recorded(kFileSetBlock),
                                         .root_icb_block = space.recorded(kRootIcbBlock),
                                         .root_icb_partition = space.partition,
                                         .logical_volume_identifier = logical_volume_identifier,
                                         .file_set_identifier = kFileSetIdentifier,
                                         .domain_flags = domain_flags}));
}

// ディレクトリの File Entry と中身 (FID 列) を置く。中身の位置は short_ad で書く。
void place_directory(const BlockWriter& place_block, const TreeSpace& space,
                     std::uint32_t icb_block, std::uint32_t content_block,
                     const std::vector<std::byte>& content, std::uint32_t directory_permissions) {
  const std::vector<std::byte> allocation =
      encode_short_ad(static_cast<std::uint32_t>(content.size()), 0, space.recorded(content_block));
  place_block(space.lba_of(icb_block), build_file_entry({.tag_location = space.recorded(icb_block),
                                                         .file_type = kFileTypeDirectory,
                                                         .icb_flags = kAdTypeShort,
                                                         .information_length = content.size(),
                                                         .allocation_descriptors = allocation,
                                                         .permissions = directory_permissions}));
  place_block(space.lba_of(content_block), content);
}

// FID 1 件を作る。ICB は空間の中のブロックを指す。
[[nodiscard]] std::vector<std::byte> make_fid(const TreeSpace& space, std::uint32_t content_block,
                                              std::uint8_t characteristics, std::uint32_t icb_block,
                                              std::string_view name) {
  return build_file_identifier({.tag_location = space.recorded(content_block),
                                .file_characteristics = characteristics,
                                .icb_block = space.recorded(icb_block),
                                .icb_partition = space.partition,
                                .name = name});
}

// 固定の配置の中身。
struct FixedTreeSpec {
  std::string_view logical_volume_identifier;
  std::uint32_t file_permissions = 0;
  std::uint32_t directory_permissions = 0;
  // `FILE.TXT` の Extended Attributes フィールドに置く属性の列。
  // 無ければ Extended Attributes フィールドを持たない。
  const std::vector<std::byte>* regular_file_attributes = nullptr;
  std::string_view regular_file_content = kRegularFileContent;
  // `with_character_device()` の major / minor。
  std::optional<std::pair<std::uint32_t, std::uint32_t>> character_device;
  // File Set Descriptor の Domain Flags。無ければ Domain Identifier を書かない。
  std::optional<std::uint8_t> file_set_domain_flags{};
};

// `FILE.TXT` の Extended Attributes フィールド。
// Extended Attribute Header Descriptor の後ろに属性を並べる。
[[nodiscard]] std::vector<std::byte> extended_attribute_space(
    std::uint32_t icb_tag_location, std::span<const std::byte> attributes) {
  std::vector<std::byte> space = build_extended_attribute_header(icb_tag_location, 0, 0);
  space.insert(space.end(), attributes.begin(), attributes.end());
  return space;
}

// File Set とルートディレクトリを置く (固定の配置)。
//
// ルート直下は「通常ファイル `FILE.TXT` (中身は immediate allocation)、空のディレクトリ `DIR`、
// 中身を partition 0 に持つファイル `EXTERN.TXT` (long_ad)」で、`with_character_device()` を
// 指定したときはキャラクタデバイス `CHARDEV` が加わる。
void place_fixed_tree(const BlockWriter& place_block, const TreeSpace& space,
                      const FixedTreeSpec& spec) {
  place_file_set_descriptor(place_block, space, spec.logical_volume_identifier,
                            spec.file_set_domain_flags);

  std::vector<std::byte> root_content =
      make_fid(space, kRootContentBlock, kCharacteristicParent, kRootIcbBlock, {});
  append_bytes(root_content,
               make_fid(space, kRootContentBlock, 0, kRegularFileIcbBlock, kRegularFileName));
  append_bytes(root_content, make_fid(space, kRootContentBlock, kCharacteristicDirectory,
                                      kSubDirectoryIcbBlock, kSubDirectoryName));
  append_bytes(root_content,
               make_fid(space, kRootContentBlock, 0, kExternalFileIcbBlock, kExternalFileName));
  if (spec.character_device.has_value()) {
    append_bytes(root_content, make_fid(space, kRootContentBlock, 0, kCharacterDeviceIcbBlock,
                                        kCharacterDeviceName));
  }
  place_directory(place_block, space, kRootIcbBlock, kRootContentBlock, root_content,
                  spec.directory_permissions);

  const std::vector<std::byte> file_content = to_bytes(spec.regular_file_content);
  const std::vector<std::byte> regular_attributes =
      spec.regular_file_attributes == nullptr
          ? std::vector<std::byte>{}
          : extended_attribute_space(space.recorded(kRegularFileIcbBlock),
                                     *spec.regular_file_attributes);
  place_block(space.lba_of(kRegularFileIcbBlock),
              build_file_entry({.tag_location = space.recorded(kRegularFileIcbBlock),
                                .file_type = kFileTypeRegular,
                                .icb_flags = kAdTypeEmbedded,
                                .information_length = file_content.size(),
                                .allocation_descriptors = file_content,
                                .permissions = spec.file_permissions,
                                .extended_attributes = regular_attributes}));

  const std::vector<std::byte> sub_content =
      make_fid(space, kSubDirectoryContentBlock, kCharacteristicParent, kRootIcbBlock, {});
  place_directory(place_block, space, kSubDirectoryIcbBlock, kSubDirectoryContentBlock, sub_content,
                  spec.directory_permissions);

  const std::vector<std::byte> external_content = to_bytes(kExternalFileContent);
  const std::vector<std::byte> external_allocation =
      encode_long_ad(static_cast<std::uint32_t>(external_content.size()), 0,
                     partition_block_of(kExternalFileDataLba), space.data_partition);
  place_block(space.lba_of(kExternalFileIcbBlock),
              build_file_entry({.tag_location = space.recorded(kExternalFileIcbBlock),
                                .file_type = kFileTypeRegular,
                                .icb_flags = kAdTypeLong,
                                .information_length = external_content.size(),
                                .allocation_descriptors = external_allocation,
                                .permissions = spec.file_permissions}));
  place_block(kExternalFileDataLba, external_content);

  if (spec.character_device.has_value()) {
    const std::vector<std::byte> device_attributes =
        extended_attribute_space(space.recorded(kCharacterDeviceIcbBlock),
                                 encode_device_specification_attribute(
                                     spec.character_device->first, spec.character_device->second));
    place_block(space.lba_of(kCharacterDeviceIcbBlock),
                build_file_entry({.tag_location = space.recorded(kCharacterDeviceIcbBlock),
                                  .file_type = kFileTypeCharDevice,
                                  .icb_flags = kAdTypeEmbedded,
                                  .information_length = 0,
                                  .allocation_descriptors = {},
                                  .permissions = spec.file_permissions,
                                  .extended_attributes = device_attributes}));
  }
}

// `with_large_tree()` のツリーの空間の開始 LBA。固定の配置 (Metadata Mirror File の実体まで)
// だけでなく、**LBA 256 の AVDP (`kDefaultAnchorLba`、partition に依存しない絶対 LBA)
// より後ろ**に置く。
//
// 分岐数・階層数を増やすと木の内容は AVDP を含む後続の descriptor を上書きしうる
// (`large_tree_required_blocks()` を参照)。この定数を `kPartitionStartLba`
// 起点にしていた版では、大きな木 (5×3 分岐以上) が LBA 256 の AVDP を
// 上書きし、`VolumeProbe` が解析できないイメージに
// なることを実測で確認した (2026-09-13、design-reviewer 指摘)。
constexpr std::uint32_t kLargeTreeStartLba = kDefaultAnchorLba + 1;

// `with_large_tree()` のツリーのブロック数。File Set Descriptor 1 ブロック、各ディレクトリが
// File Entry と内容の 2 ブロック、各ファイルが File Entry の 1 ブロックを使う。
[[nodiscard]] std::uint64_t large_tree_blocks(std::uint64_t directory_count,
                                              std::uint64_t file_count) {
  return 1 + (directory_count * 2) + file_count;
}

// `with_large_tree()` の木を組み立てる途中の状態。
struct LargeTreeWalk {
  const TreeSpace& space;
  std::uint32_t next_block = 0;     // 次に使うツリーの中の位置
  std::uint32_t next_data_lba = 0;  // 次に使う、ファイルの中身を置く物理 LBA
  std::uint32_t branch_factor = 0;
  std::uint32_t file_permissions = 0;
  std::uint32_t directory_permissions = 0;
  std::uint32_t file_content_size = 0;
};

// 末端のファイル 1 件の File Entry と中身を置く。中身が 0 バイトなら Allocation Descriptor を
// 持たない。0 でなければ中身を `next_data_lba` に置き、partition 0 を指す long_ad で書く。
void place_large_tree_file(const BlockWriter& place_block, LargeTreeWalk& walk,
                           std::uint32_t block) {
  // 0バイトの場合、`read(2)` はカーネルがサイズから即座にEOFと判断するため
  // FUSEのREAD要求が発生しない(with_large_tree()のdocコメント参照)。
  std::vector<std::byte> allocation;
  if (walk.file_content_size > 0) {
    const std::uint32_t data_lba = walk.next_data_lba;
    walk.next_data_lba += static_cast<std::uint32_t>(
        (std::uint64_t{walk.file_content_size} + kLogicalBlockSize - 1) / kLogicalBlockSize);
    place_block(data_lba, std::vector<std::byte>(walk.file_content_size, std::byte{'x'}));
    allocation = encode_long_ad(walk.file_content_size, 0, partition_block_of(data_lba),
                                walk.space.data_partition);
  }
  place_block(walk.space.lba_of(block),
              build_file_entry({.tag_location = walk.space.recorded(block),
                                .file_type = kFileTypeRegular,
                                .icb_flags = kAdTypeLong,
                                .information_length = walk.file_content_size,
                                .allocation_descriptors = allocation,
                                .permissions = walk.file_permissions}));
}

// `branch_factor` 分岐のディレクトリ木を1段分構築する。子を先にすべて構築し
// (`remaining_levels > 0` ならディレクトリ、`0` ならファイル)、続いて自分自身の
// FID列 (子への参照 + 親への参照) と File Entry を書く。
//
// 各ディレクトリの中身は必ず1ブロックに収まる (`branch_factor` を45以下に
// 保つ呼び出し側の責務)。そのため FID の Tag Location は常に単一の内容のブロックになる。
void build_large_tree_directory(const BlockWriter& place_block, LargeTreeWalk& walk,
                                std::uint32_t own_icb_block, std::uint32_t parent_icb_block,
                                std::uint32_t remaining_levels) {
  std::vector<std::uint32_t> child_blocks;
  child_blocks.reserve(walk.branch_factor);
  for (std::uint32_t i = 0; i < walk.branch_factor; ++i) {
    const std::uint32_t child_block = walk.next_block++;
    child_blocks.push_back(child_block);
    if (remaining_levels > 0) {
      build_large_tree_directory(place_block, walk, child_block, own_icb_block,
                                 remaining_levels - 1);
    } else {
      place_large_tree_file(place_block, walk, child_block);
    }
  }

  const std::uint32_t content_block = walk.next_block++;
  std::vector<std::byte> content =
      make_fid(walk.space, content_block, kCharacteristicParent, parent_icb_block, {});
  for (std::uint32_t i = 0; i < walk.branch_factor; ++i) {
    const std::uint8_t characteristics =
        remaining_levels > 0 ? kCharacteristicDirectory : static_cast<std::uint8_t>(0);
    append_bytes(content, make_fid(walk.space, content_block, characteristics, child_blocks[i],
                                   std::to_string(i)));
  }
  place_directory(place_block, walk.space, own_icb_block, content_block, content,
                  walk.directory_permissions);
}

// File Set とルートディレクトリを置く (`with_large_tree()` 版)。
// 固定の配置 (FILE.TXT/DIR/EXTERN.TXT) の代わりに、`branch_factor` 分岐 × `depth` 階層
// (root自身を含む) の木を構築する。ファイルの中身は `data_lba` から順に置く。
void place_large_tree(const BlockWriter& place_block, const TreeSpace& space,
                      std::string_view logical_volume_identifier, std::uint32_t data_lba,
                      const LargeTreeWalk& settings, std::uint32_t depth) {
  place_file_set_descriptor(place_block, space, logical_volume_identifier, std::nullopt);
  LargeTreeWalk walk = settings;
  walk.next_block = kRootIcbBlock + 1;
  walk.next_data_lba = data_lba;
  // root は "depth - 1" 個の下位ディレクトリ階層を持つ (depth は root 自身を
  // 含む階層数)。呼び出し側 (with_large_tree()) が depth >= 1 を保証する。
  build_large_tree_directory(place_block, walk, kRootIcbBlock, kRootIcbBlock, depth - 1);
}

// Metadata File または Metadata Mirror File の Extended File Entry を `icb_lba` に置く。
//
// short_ad 1 件で、`extent_lba` から `blocks` ブロックの実体を指す (partition 0 の中の番号)。
void place_metadata_file_entry(const BlockWriter& place_block, std::uint32_t icb_lba,
                               std::uint32_t extent_lba, std::uint32_t blocks) {
  const auto length = static_cast<std::uint32_t>(blocks * kLogicalBlockSize);
  // Metadata File の File Type。規格が Metadata File に定める値ではないが、partition の
  // 解決に使わない欄であるため、既存のイメージと同じ値を書く。
  constexpr std::uint8_t kFileTypeByteSequence = 5;
  place_block(icb_lba, build_extended_file_entry({.tag_location = partition_block_of(icb_lba),
                                                  .file_type = kFileTypeByteSequence,
                                                  .icb_flags = kAdTypeShort,
                                                  .information_length = length,
                                                  .allocation_descriptors = encode_short_ad(
                                                      length, 0, partition_block_of(extent_lba))}));
}

// --- Descriptor Tag ----------------------------------------------------------------

constexpr std::size_t kTagIdOffset = 0;
constexpr std::size_t kTagVersionOffset = 2;
constexpr std::size_t kTagSerialOffset = 6;
constexpr std::size_t kTagCrcOffset = 8;
constexpr std::size_t kTagCrcLengthOffset = 10;
constexpr std::size_t kTagLocationOffset = 12;

// UDF 2.00 以降が要求する Descriptor Version。
constexpr std::uint16_t kDescriptorVersion = 3;

// `corrupt_crc_at()` が CRC に加える差分。0 以外なら何でもよい。
constexpr std::uint16_t kCrcCorruption = 0x5A5A;

// `corrupt_tag_location_at()` が Tag Location に加える差分。
constexpr std::uint32_t kLocationCorruption = 7;

// --- descriptor の大きさ -----------------------------------------------------------

constexpr std::size_t kFixedDescriptorSize = 512;
constexpr std::size_t kAvdpSize = 512;
constexpr std::size_t kLvdBaseSize = 440;
constexpr std::size_t kUsdSize = 32;

// --- 構成要素の大きさ ---------------------------------------------------------

constexpr std::size_t kEntityIdentifierSize = 23;
[[maybe_unused]] constexpr std::size_t kEntitySuffixSize = 8;
constexpr std::size_t kExtentAdSize = 8;
constexpr std::size_t kPartitionMapType1Size = 6;
constexpr std::size_t kPartitionMapType2Size = 64;

// Metadata Partition Map の後半の欄の位置。
constexpr std::size_t kMetadataFileLocationOffset = 40;
constexpr std::size_t kMetadataMirrorFileLocationOffset = 44;
constexpr std::size_t kMetadataBitmapFileLocationOffset = 48;
constexpr std::size_t kMetadataAllocationUnitSizeOffset = 52;
constexpr std::size_t kMetadataAlignmentUnitSizeOffset = 56;
constexpr std::size_t kMetadataFlagsOffset = 58;
constexpr std::uint8_t kMetadataDuplicateFlagBit = 0x01;

// Space Bitmap Descriptor のビット列より前の大きさ (タグ・Number of Bits・Number of Bytes)。
constexpr std::size_t kSpaceBitmapHeaderBytes = 24;

// Metadata Bitmap File Location が「省略」を表す値。
constexpr std::uint32_t kUnspecifiedMetadataBitmapLocation = 0xFFFFFFFFU;

// --- Tag Identifier --------------------------------------------------------

constexpr std::uint16_t kTagPrimaryVolume = 1;
constexpr std::uint16_t kTagAnchorVolumePointer = 2;
constexpr std::uint16_t kTagImplementationUse = 4;
constexpr std::uint16_t kTagPartition = 5;
constexpr std::uint16_t kTagLogicalVolume = 6;
constexpr std::uint16_t kTagUnallocatedSpace = 7;
constexpr std::uint16_t kTagTerminating = 8;
constexpr std::uint16_t kTagLogicalVolumeIntegrity = 9;

// --- VRS -----------------------------------------------------------------------

constexpr std::size_t kVrsIdentifierOffset = 1;
constexpr std::size_t kVrsVersionOffset = 6;

// バイト列を組み立てる小さな書き込み器。
//
// オンディスク構造はすべてリトルエンディアンなので、バイト単位で置く。
// `reinterpret_cast` も `memcpy` も使わない。
class Writer {
 public:
  explicit Writer(std::size_t size) : bytes_(size, std::byte{0}) {}

  void u8(std::size_t offset, std::uint8_t value) {
    assert(offset < bytes_.size());
    bytes_[offset] = static_cast<std::byte>(value);
  }

  void le16(std::size_t offset, std::uint16_t value) {
    u8(offset, static_cast<std::uint8_t>(value & 0xFFU));
    u8(offset + 1, static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
  }

  void le32(std::size_t offset, std::uint32_t value) {
    le16(offset, static_cast<std::uint16_t>(value & 0xFFFFU));
    le16(offset + 2, static_cast<std::uint16_t>((value >> 16U) & 0xFFFFU));
  }

  void le64(std::size_t offset, std::uint64_t value) {
    le32(offset, static_cast<std::uint32_t>(value & 0xFFFFFFFFU));
    le32(offset + 4, static_cast<std::uint32_t>((value >> 32U) & 0xFFFFFFFFU));
  }

  void raw(std::size_t offset, std::span<const std::byte> data) {
    assert(offset + data.size() <= bytes_.size());
    std::ranges::copy(data, bytes_.begin() + static_cast<std::ptrdiff_t>(offset));
  }

  void ascii(std::size_t offset, std::string_view text) {
    for (std::size_t index = 0; index < text.size(); ++index) {
      u8(offset + index, static_cast<std::uint8_t>(text[index]));
    }
  }

  [[nodiscard]] std::vector<std::byte> take() { return std::move(bytes_); }

 private:
  std::vector<std::byte> bytes_;
};

// EntityID。フラグ 1 + 識別子 23 + 接尾 8。
void write_entity_id(Writer& writer, std::size_t offset, std::string_view identifier,
                     std::span<const std::byte> suffix) {
  assert(identifier.size() <= kEntityIdentifierSize);
  assert(suffix.size() <= kEntitySuffixSize);
  writer.u8(offset, 0);
  writer.ascii(offset + 1, identifier);
  writer.raw(offset + 1 + kEntityIdentifierSize, suffix);
}

void write_entity_id(Writer& writer, std::size_t offset, std::string_view identifier) {
  write_entity_id(writer, offset, identifier, {});
}

// charspec。UDF は CS0 のみを使う。
void write_charspec(Writer& writer, std::size_t offset) {
  writer.u8(offset, 0);
  writer.ascii(offset + 1, "OSTA Compressed Unicode");
}

// timestamp。値そのものは検査対象ではないので固定値でよい。
void write_timestamp(Writer& writer, std::size_t offset) {
  writer.le16(offset, 0x1000);  // 型 1 (現地時間) / タイムゾーン 0
  writer.le16(offset + 2, 2026);
  writer.u8(offset + 4, 8);
  writer.u8(offset + 5, 15);
}

// extent_ad。長さ (バイト) + 位置 (LBA)。
void write_extent_ad(Writer& writer, std::size_t offset, std::uint32_t length_bytes,
                     std::uint32_t location) {
  writer.le32(offset, length_bytes);
  writer.le32(offset + 4, location);
}

// long_ad。長さ + (LBA + Partition Reference Number) + 実装用 6 バイト。
void write_long_ad(Writer& writer, std::size_t offset, std::uint32_t length_bytes,
                   std::uint32_t block, std::uint16_t partition) {
  writer.le32(offset, length_bytes);
  writer.le32(offset + 4, block);
  writer.le16(offset + 8, partition);
}

void write_dstring(Writer& writer, std::size_t offset, std::string_view text,
                   std::size_t field_size) {
  writer.raw(offset, encode_dstring(text, field_size));
}

// Descriptor Tag を書き、Checksum と CRC を確定させる。
//
// 崩す指定は「1 つの検査だけが落ちる」ように順序を組んである:
// Tag Location を崩す場合はその値の上で Checksum を計算するため Checksum は一致し、
// CRC を崩す場合は Checksum を最後に計算するため Checksum は一致する。
void finalize_tag(std::vector<std::byte>& descriptor, std::uint16_t tag_id, std::uint32_t location,
                  bool corrupt_crc, bool corrupt_location) {
  assert(descriptor.size() > kDescriptorTagSize);

  const std::span<std::byte> whole{descriptor};
  const std::span<const std::byte> body = whole.subspan(kDescriptorTagSize);
  const auto crc_length = static_cast<std::uint16_t>(body.size());

  Writer tag(kDescriptorTagSize);
  tag.le16(kTagIdOffset, tag_id);
  tag.le16(kTagVersionOffset, kDescriptorVersion);
  tag.le16(kTagSerialOffset, 1);
  tag.le16(kTagCrcLengthOffset, crc_length);

  std::uint32_t written_location = location;
  if (corrupt_location) {
    written_location += kLocationCorruption;
  }
  tag.le32(kTagLocationOffset, written_location);

  std::uint16_t crc = crc_ccitt(body);
  if (corrupt_crc) {
    crc = static_cast<std::uint16_t>(crc ^ kCrcCorruption);
  }
  tag.le16(kTagCrcOffset, crc);

  std::vector<std::byte> tag_bytes = tag.take();
  tag_bytes[kTagChecksumOffset] = static_cast<std::byte>(tag_checksum(tag_bytes));
  std::ranges::copy(tag_bytes, descriptor.begin());
}

// VRS の 1 セクタ。構造型 + 識別子 5 バイト + 構造版。
std::vector<std::byte> make_vrs_sector(std::uint8_t structure_type, std::string_view identifier) {
  Writer writer(kLogicalBlockSize);
  writer.u8(0, structure_type);
  writer.ascii(kVrsIdentifierOffset, identifier);
  writer.u8(kVrsVersionOffset, 1);
  return writer.take();
}

// --- 各 Volume Descriptor -------------------------------------------------------

std::vector<std::byte> make_avdp(std::uint32_t main_vds_lba, std::uint32_t reserve_vds_lba,
                                 std::uint32_t vds_blocks) {
  Writer writer(kAvdpSize);
  const auto extent_bytes = static_cast<std::uint32_t>(vds_blocks * kLogicalBlockSize);
  write_extent_ad(writer, 16, extent_bytes, main_vds_lba);
  write_extent_ad(writer, 16 + kExtentAdSize, extent_bytes, reserve_vds_lba);
  return writer.take();
}

std::vector<std::byte> make_pvd(std::string_view volume_identifier) {
  Writer writer(kFixedDescriptorSize);
  writer.le32(16, 1);  // Volume Descriptor Sequence Number
  writer.le32(20, 0);  // Primary Volume Descriptor Number
  write_dstring(writer, 24, volume_identifier, 32);
  writer.le16(56, 1);  // Volume Sequence Number
  writer.le16(58, 1);  // Maximum Volume Sequence Number
  writer.le16(60, 2);  // Interchange Level
  writer.le16(62, 3);  // Maximum Interchange Level
  writer.le32(64, 1);  // Character Set List
  writer.le32(68, 1);  // Maximum Character Set List
  write_dstring(writer, 72, "RURIFS VOLUME SET", 128);
  write_charspec(writer, 200);  // Descriptor Character Set
  write_charspec(writer, 264);  // Explanatory Character Set
  write_extent_ad(writer, 328, 0, 0);
  write_extent_ad(writer, 336, 0, 0);
  write_entity_id(writer, 344, "*rurifs test");  // Application Identifier
  write_timestamp(writer, 376);
  write_entity_id(writer, 388, "*rurifs test");  // Implementation Identifier
  writer.le32(484, 0);                           // Predecessor VDS Location
  writer.le16(488, 1);                           // Flags (Volume Set Identification)
  return writer.take();
}

std::vector<std::byte> make_iuvd() {
  Writer writer(kFixedDescriptorSize);
  writer.le32(16, 2);
  write_entity_id(writer, 20, "*UDF LV Info");
  write_charspec(writer, 52);  // LVI Charset
  write_dstring(writer, 116, "RURIFS LOGICAL VOLUME", 128);
  write_dstring(writer, 244, "", 36);  // LV Info1
  write_dstring(writer, 280, "", 36);  // LV Info2
  write_dstring(writer, 316, "", 36);  // LV Info3
  write_entity_id(writer, 352, "*rurifs test");
  return writer.take();
}

constexpr std::uint32_t kAccessTypeReadOnly = 1;
constexpr std::uint32_t kAccessTypeOverwritable = 4;

// Partition Header Descriptor の Unallocated Space Table・Bitmap の short_ad の長さ (バイト)。0
// は記録しない。
struct PartitionHeaderLengths {
  std::uint32_t table_bytes = 0;
  std::uint32_t bitmap_bytes = 0;
  std::uint32_t bitmap_position = 0;
};

std::vector<std::byte> make_pd(std::uint16_t partition_number, std::uint32_t access_type,
                               std::uint32_t start_lba, std::uint64_t blocks,
                               PartitionHeaderLengths header = {}) {
  Writer writer(kFixedDescriptorSize);
  writer.le32(16, 3);
  writer.le16(20, 1);  // Partition Flags (領域が割り当て済み)
  writer.le16(22, partition_number);
  write_entity_id(writer, 24, "+NSR03");
  writer.le32(56, header.table_bytes);      // Partition Header: Unallocated Space Table の長さ
  writer.le32(64, header.bitmap_bytes);     // Partition Header: Unallocated Space Bitmap の長さ
  writer.le32(68, header.bitmap_position);  // Partition Header: Unallocated Space Bitmap の位置
  writer.le32(184, access_type);
  writer.le32(188, start_lba);
  writer.le32(192, static_cast<std::uint32_t>(blocks));
  write_entity_id(writer, 196, "*rurifs test");
  return writer.take();
}

// Partition Map Type 2 の識別子。
std::string_view type2_identifier(PartitionMapKind kind) {
  switch (kind) {
    case PartitionMapKind::kSparable:
      return "*UDF Sparable Partition";
    case PartitionMapKind::kMetadata:
      return "*UDF Metadata Partition";
    case PartitionMapKind::kVirtual:
      return "*UDF Virtual Partition";
    default:
      return "*UDF Unknown Partition";
  }
}

// Partition Map 1 件を組み立てる。
//
// Type 2 は識別子までの共通部分だけを埋め、種別固有の後半はゼロのままにする。
// `VolumeProbe` が見るのは識別子であり、後半の解釈は M1 の範囲外であるため。
std::vector<std::byte> make_partition_map(PartitionMapKind kind, std::uint16_t partition_number,
                                          const std::optional<MetadataPartitionMapSpec>& metadata) {
  if (kind == PartitionMapKind::kPhysical) {
    Writer writer(kPartitionMapType1Size);
    writer.u8(0, 1);
    writer.u8(1, kPartitionMapType1Size);
    writer.le16(2, 1);                 // Volume Sequence Number
    writer.le16(4, partition_number);  // Partition Number
    return writer.take();
  }

  Writer writer(kPartitionMapType2Size);
  writer.u8(0, 2);
  writer.u8(1, kPartitionMapType2Size);
  write_entity_id(writer, 4, type2_identifier(kind));
  writer.le16(36, 1);                 // Volume Sequence Number
  writer.le16(38, partition_number);  // Partition Number

  if (kind == PartitionMapKind::kMetadata && metadata.has_value()) {
    writer.le32(kMetadataFileLocationOffset, metadata->metadata_file_location);
    writer.le32(kMetadataMirrorFileLocationOffset, metadata->metadata_mirror_file_location);
    writer.le32(kMetadataBitmapFileLocationOffset, metadata->metadata_bitmap_file_location.value_or(
                                                       kUnspecifiedMetadataBitmapLocation));
    writer.le32(kMetadataAllocationUnitSizeOffset, metadata->metadata_allocation_unit_size);
    writer.le16(kMetadataAlignmentUnitSizeOffset, metadata->metadata_alignment_unit_size);
    writer.u8(kMetadataFlagsOffset,
              metadata->metadata_duplicate_flag ? kMetadataDuplicateFlagBit : 0U);
  }
  return writer.take();
}

std::vector<std::byte> make_lvd(PartitionMapKind kind, std::uint16_t partition_number,
                                bool has_lvid, std::uint32_t integrity_lba,
                                const std::optional<MetadataPartitionMapSpec>& metadata,
                                std::uint32_t file_set_block, std::uint16_t file_set_partition,
                                bool has_second_partition, std::uint8_t domain_flags) {
  // Metadata Partition Map は、実データを収める下敷きの Physical Partition の
  // 上に重なるものであり、単独では現れない。
  // `with_metadata_partition_map()` が指定された場合だけ、下敷きの Partition Map を
  // 併せて置き、同じ Partition Number を持たせる。両方とも既定の PD (Partition
  // Number 0) を指すことで、`VolumeProbe` が下敷きを解決できるようにする。
  // 2 つの並び順は `MetadataPartitionMapSpec::record_metadata_map_first` で選ぶ。
  std::vector<std::byte> map;
  std::uint32_t map_count = 1;
  if (kind == PartitionMapKind::kMetadata && metadata.has_value()) {
    std::vector<std::byte> underlying =
        make_partition_map(PartitionMapKind::kPhysical, partition_number, std::nullopt);
    std::vector<std::byte> metadata_map = make_partition_map(kind, partition_number, metadata);
    if (metadata->record_metadata_map_first) {
      map = std::move(metadata_map);
      map.insert(map.end(), underlying.begin(), underlying.end());
    } else {
      map = std::move(underlying);
      map.insert(map.end(), metadata_map.begin(), metadata_map.end());
    }
    map_count = 2;
  } else {
    map = make_partition_map(kind, partition_number, metadata);
  }
  if (has_second_partition) {
    std::vector<std::byte> second =
        make_partition_map(PartitionMapKind::kPhysical, kSecondPartitionNumber, std::nullopt);
    map.insert(map.end(), second.begin(), second.end());
    ++map_count;
  }

  Writer writer(kLvdBaseSize + map.size());
  writer.le32(16, 4);
  write_charspec(writer, 20);
  write_dstring(writer, 84, "RURIFS LOGICAL VOLUME", 128);
  writer.le32(212, static_cast<std::uint32_t>(kLogicalBlockSize));

  // Domain Identifier の接尾は UDF リビジョン (2.60) とドメインフラグ。
  const std::array<std::byte, 3> domain_suffix{std::byte{0x60}, std::byte{0x02},
                                               std::byte{domain_flags}};
  write_entity_id(writer, 216, "*OSTA UDF Compliant", domain_suffix);

  // Logical Volume Contents Use: File Set Descriptor を指す long_ad。
  write_long_ad(writer, 248, static_cast<std::uint32_t>(kLogicalBlockSize), file_set_block,
                file_set_partition);

  writer.le32(264, static_cast<std::uint32_t>(map.size()));  // Map Table Length
  writer.le32(268, map_count);                               // Number of Partition Maps
  write_entity_id(writer, 272, "*rurifs test");

  // LVID を置かない場合は Integrity Sequence Extent を長さ 0 にする。
  // 「参照はあるが中身が空」ではなく「参照そのものがない」状態を表す。
  const auto integrity_bytes =
      has_lvid ? static_cast<std::uint32_t>(kLvidBlocks * kLogicalBlockSize) : 0U;
  write_extent_ad(writer, 432, integrity_bytes, has_lvid ? integrity_lba : 0U);

  writer.raw(kLvdBaseSize, map);
  return writer.take();
}

std::vector<std::byte> make_usd(std::uint64_t total_blocks) {
  Writer writer(kUsdSize);
  writer.le32(16, 5);
  writer.le32(20, 1);  // Number of Allocation Descriptors
  write_extent_ad(writer, 24, static_cast<std::uint32_t>(kLogicalBlockSize),
                  static_cast<std::uint32_t>(total_blocks - 1));
  return writer.take();
}

std::vector<std::byte> make_td() { return std::vector<std::byte>(kFixedDescriptorSize); }

std::vector<std::byte> make_unknown() { return std::vector<std::byte>(kFixedDescriptorSize); }

std::vector<std::byte> make_lvid(std::uint64_t total_blocks, std::uint32_t free_space,
                                 std::uint64_t next_unique_id, std::uint32_t partitions) {
  const std::size_t sizes = 80 + (std::size_t{partitions} * 4);
  const std::size_t use = sizes + (std::size_t{partitions} * 4);
  Writer writer(use + 46);
  write_timestamp(writer, 16);
  writer.le32(28, 1);  // Integrity Type: close
  write_extent_ad(writer, 32, 0, 0);
  writer.le64(40, next_unique_id);  // Logical Volume Contents Use: Next Unique Id
  writer.le32(72, partitions);      // Number of Partitions
  writer.le32(76, 46);              // Length of Implementation Use
  writer.le32(80, free_space);      // Free Space Table（1 つ目の partition。ほかは 0）
  writer.le32(sizes, static_cast<std::uint32_t>(total_blocks - kPartitionStartLba));  // Size Table
  write_entity_id(writer, use, "*rurifs test");
  writer.le32(use + 32, 0);      // Number of Files
  writer.le32(use + 36, 1);      // Number of Directories
  writer.le16(use + 40, 0x250);  // Minimum UDF Read Revision
  writer.le16(use + 42, 0x250);  // Minimum UDF Write Revision
  writer.le16(use + 44, 0x260);  // Maximum UDF Write Revision
  return writer.take();
}

// 1 つの descriptor とその配置先。
struct PlacedDescriptor {
  std::uint32_t lba = 0;
  std::uint16_t tag_id = 0;
  std::vector<std::byte> body;  // タグ 16 バイトを先頭に含む（中身は finalize_tag が埋める）
};

// ツリーの配置。`build()` が設定から 1 度だけ決める。
struct TreeLayout {
  TreeSpace space;
  // ツリーのブロック数。既定の配置では Metadata File の大きさにもなる。
  std::uint32_t tree_blocks = 0;
  // LVD に置く Partition Map の種別と、Metadata Partition Map の後半に書く値。
  PartitionMapKind map_kind = PartitionMapKind::kMetadata;
  std::optional<MetadataPartitionMapSpec> map_spec;
  // Metadata File / Metadata Mirror File の File Entry を置くか。
  bool has_metadata_files = false;
  // Metadata Mirror File の実体の開始 LBA。Metadata File と同じなら共有する。
  std::uint32_t mirror_lba = 0;
};

// 既定の Metadata Partition Map の後半。Metadata File / Mirror File の File Entry の位置を指し、
// Metadata Bitmap File は置かない。Mirror File を複製する配置だけ Duplicate Metadata Flag
// を立てる。
[[nodiscard]] MetadataPartitionMapSpec default_metadata_spec(bool duplicated) {
  return MetadataPartitionMapSpec{
      .metadata_file_location = partition_block_of(kMetadataFileIcbLba),
      .metadata_mirror_file_location = partition_block_of(kMetadataMirrorFileIcbLba),
      .metadata_bitmap_file_location = std::nullopt,
      .metadata_allocation_unit_size = 1,
      .metadata_alignment_unit_size = 1,
      .metadata_duplicate_flag = duplicated,
      .record_metadata_map_first = false};
}

// 設定からツリーの配置を決める。
//
// Partition Map を指定していなければ (または `kMetadata` と後半の値を併せて指定していれば)、
// 既定の配置 (Physical + Metadata の 2 件) にする。固定の配置では Mirror File を別の
// エクステントへ複製し、`with_large_tree()` では Metadata File と同じエクステントを指す。
// それ以外は Partition Map 1 件の配置で、Metadata File を置かない。
[[nodiscard]] TreeLayout make_tree_layout(const std::optional<PartitionMapKind>& partition_map,
                                          const std::optional<MetadataPartitionMapSpec>& spec,
                                          std::uint32_t branch_factor, std::uint32_t depth,
                                          bool declares_duplicate) {
  const bool is_large = depth > 0;
  const std::uint32_t base_lba = is_large ? kLargeTreeStartLba : kMetadataDataLba;
  const auto tree_blocks = is_large
                               ? static_cast<std::uint32_t>(large_tree_blocks(
                                     ImageBuilder::large_tree_directory_count(branch_factor, depth),
                                     ImageBuilder::large_tree_file_count(branch_factor, depth)))
                               : kMetadataPartitionBlocks;
  const bool is_default_layout =
      !partition_map.has_value() ||
      (*partition_map == PartitionMapKind::kMetadata && spec.has_value());
  if (!is_default_layout) {
    return TreeLayout{.space = physical_space(base_lba),
                      .tree_blocks = tree_blocks,
                      .map_kind = *partition_map,
                      .map_spec = spec,
                      .has_metadata_files = false,
                      .mirror_lba = 0};
  }
  const MetadataPartitionMapSpec resolved =
      spec.value_or(default_metadata_spec(!is_large && declares_duplicate));
  return TreeLayout{.space = metadata_space(base_lba, resolved.record_metadata_map_first),
                    .tree_blocks = tree_blocks,
                    .map_kind = PartitionMapKind::kMetadata,
                    .map_spec = resolved,
                    .has_metadata_files = true,
                    .mirror_lba = is_large ? base_lba : kMetadataMirrorDataLba};
}
// `with_space_bitmaps()` が置く 2 つの Space Bitmap のビット列。
struct SpaceBitmaps {
  std::uint32_t physical_blocks = 0;
  std::vector<std::byte> physical;
  std::uint32_t metadata_blocks = 0;
  std::vector<std::byte> metadata;

  [[nodiscard]] std::uint32_t physical_descriptor_bytes() const {
    return static_cast<std::uint32_t>(kSpaceBitmapHeaderBytes + physical.size());
  }
};

// partition の先頭の `kUsedPartitionBlocks` ブロックを使用中、残りを空きとし、Metadata File の
// ブロックはすべて使用中とする。
[[nodiscard]] SpaceBitmaps make_space_bitmaps(std::uint32_t partition_blocks,
                                              std::uint32_t metadata_blocks) {
  constexpr std::uint32_t kBitsPerByte = 8;
  constexpr std::uint32_t kUsedPartitionBlocks = 40;
  SpaceBitmaps bitmaps{.physical_blocks = partition_blocks,
                       .physical = std::vector<std::byte>(
                           (partition_blocks + kBitsPerByte - 1) / kBitsPerByte, std::byte{0}),
                       .metadata_blocks = metadata_blocks,
                       .metadata = std::vector<std::byte>(
                           (metadata_blocks + kBitsPerByte - 1) / kBitsPerByte, std::byte{0})};
  for (std::uint32_t block = kUsedPartitionBlocks; block < partition_blocks; ++block) {
    bitmaps.physical[block / kBitsPerByte] |= std::byte{1} << (block % kBitsPerByte);
  }
  return bitmaps;
}

// Unallocated Space Bitmap と、Metadata Bitmap File の File Entry と中身を置く。
void place_space_bitmaps(const BlockWriter& place_block, const SpaceBitmaps& bitmaps) {
  place_block(kSpaceBitmapLba,
              build_space_bitmap_descriptor(partition_block_of(kSpaceBitmapLba),
                                            bitmaps.physical_blocks, bitmaps.physical));
  constexpr std::uint8_t kFileTypeMetadataBitmap = 252;
  const auto length = static_cast<std::uint32_t>(kSpaceBitmapHeaderBytes + bitmaps.metadata.size());
  const std::vector<std::byte> extent =
      encode_short_ad(length, 0, partition_block_of(kMetadataBitmapLba));
  place_block(kMetadataBitmapFileIcbLba,
              build_file_entry({.tag_location = partition_block_of(kMetadataBitmapFileIcbLba),
                                .file_type = kFileTypeMetadataBitmap,
                                .icb_flags = kAdTypeShort,
                                .information_length = length,
                                .allocation_descriptors = extent}));
  place_block(kMetadataBitmapLba,
              build_space_bitmap_descriptor(partition_block_of(kMetadataBitmapLba),
                                            bitmaps.metadata_blocks, bitmaps.metadata));
}
}  // namespace

// --- ビルダの設定 -------------------------------------------------------------

ImageBuilder& ImageBuilder::with_total_blocks(std::uint64_t blocks) {
  total_blocks_ = blocks;
  return *this;
}

ImageBuilder& ImageBuilder::with_avdp_at(std::uint32_t lba) {
  avdp_lba_ = lba;
  return *this;
}

ImageBuilder& ImageBuilder::with_tail_avdp() {
  tail_avdp_ = true;
  return *this;
}

ImageBuilder& ImageBuilder::with_extra_avdp_at(std::uint32_t lba) {
  extra_avdp_lbas_.push_back(lba);
  return *this;
}

ImageBuilder& ImageBuilder::with_extra_vrs_at(std::uint32_t lba) {
  extra_vrs_lbas_.push_back(lba);
  return *this;
}

ImageBuilder& ImageBuilder::without_vrs() {
  has_vrs_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::without_avdp() {
  has_avdp_ = false;
  tail_avdp_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::without_vds() {
  has_main_vds_ = false;
  has_reserve_vds_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::without_main_vds() {
  has_main_vds_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::without_pd() {
  has_pd_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::without_lvd() {
  has_lvd_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::without_file_set() {
  has_file_set_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::without_lvid() {
  has_lvid_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::with_integrity_at(std::uint32_t lba) {
  integrity_lba_ = lba;
  return *this;
}

ImageBuilder& ImageBuilder::with_free_space(std::uint32_t blocks) {
  free_space_ = blocks;
  return *this;
}

ImageBuilder& ImageBuilder::with_next_unique_id(std::uint64_t value) {
  next_unique_id_ = value;
  return *this;
}

ImageBuilder& ImageBuilder::with_second_partition(std::uint32_t access_type) {
  second_partition_access_type_ = access_type;
  return *this;
}

ImageBuilder& ImageBuilder::with_partition_access_type(std::uint32_t access_type) {
  partition_access_type_ = access_type;
  return *this;
}

ImageBuilder& ImageBuilder::with_unallocated_space(std::uint32_t table_bytes,
                                                   std::uint32_t bitmap_bytes) {
  unallocated_space_table_bytes_ = table_bytes;
  unallocated_space_bitmap_bytes_ = bitmap_bytes;
  return *this;
}

ImageBuilder& ImageBuilder::with_space_bitmaps() {
  space_bitmaps_ = true;
  return *this;
}

ImageBuilder& ImageBuilder::with_domain_flags(std::uint8_t lvd_flags, std::uint8_t fsd_flags) {
  lvd_domain_flags_ = lvd_flags;
  file_set_domain_flags_ = fsd_flags;
  return *this;
}

ImageBuilder& ImageBuilder::with_iso9660_bridge() {
  iso9660_bridge_ = true;
  return *this;
}

ImageBuilder& ImageBuilder::with_boot_sectors() {
  boot_sectors_ = true;
  return *this;
}

ImageBuilder& ImageBuilder::with_unknown_vrs_identifier() {
  unknown_vrs_identifier_ = true;
  return *this;
}

ImageBuilder& ImageBuilder::with_blank_vrs_sector() {
  blank_vrs_sector_ = true;
  return *this;
}

ImageBuilder& ImageBuilder::without_terminator() {
  has_terminator_ = false;
  return *this;
}

ImageBuilder& ImageBuilder::with_nsr02() {
  nsr02_ = true;
  return *this;
}

ImageBuilder& ImageBuilder::with_partition_map(PartitionMapKind kind) {
  partition_map_ = kind;
  return *this;
}

ImageBuilder& ImageBuilder::with_metadata_partition_map(MetadataPartitionMapSpec spec) {
  metadata_partition_map_ = spec;
  return *this;
}

ImageBuilder& ImageBuilder::with_partition_map_number(std::uint16_t number) {
  partition_map_number_ = number;
  return *this;
}

ImageBuilder& ImageBuilder::with_vds_extent_blocks(std::uint32_t blocks) {
  vds_extent_blocks_ = blocks;
  return *this;
}

ImageBuilder& ImageBuilder::with_unknown_descriptor() {
  unknown_descriptor_ = true;
  return *this;
}

ImageBuilder& ImageBuilder::with_volume_identifier(std::string identifier) {
  volume_identifier_ = std::move(identifier);
  return *this;
}

ImageBuilder& ImageBuilder::with_permissions(std::uint32_t file_permissions,
                                             std::uint32_t directory_permissions) {
  file_permissions_ = file_permissions;
  directory_permissions_ = directory_permissions;
  return *this;
}

ImageBuilder& ImageBuilder::with_regular_file_extended_attributes(
    std::vector<std::byte> attributes) {
  regular_file_extended_attributes_ = std::move(attributes);
  return *this;
}

ImageBuilder& ImageBuilder::with_regular_file_content(std::string content) {
  regular_file_content_ = std::move(content);
  return *this;
}

ImageBuilder& ImageBuilder::with_character_device(std::uint32_t major, std::uint32_t minor) {
  character_device_ = std::make_pair(major, minor);
  return *this;
}

ImageBuilder& ImageBuilder::with_large_tree(std::uint32_t branch_factor, std::uint32_t depth,
                                            std::uint32_t file_content_size) {
  large_tree_branch_factor_ = branch_factor;
  large_tree_depth_ = depth;
  large_tree_file_content_size_ = file_content_size;
  return *this;
}

std::uint64_t ImageBuilder::large_tree_file_count(std::uint32_t branch_factor,
                                                  std::uint32_t depth) noexcept {
  std::uint64_t count = 1;
  for (std::uint32_t level = 0; level < depth; ++level) {
    count *= branch_factor;
  }
  return count;
}

std::uint64_t ImageBuilder::large_tree_directory_count(std::uint32_t branch_factor,
                                                       std::uint32_t depth) noexcept {
  std::uint64_t directory_count = 0;
  std::uint64_t level_count = 1;
  for (std::uint32_t level = 0; level < depth; ++level) {
    directory_count += level_count;
    level_count *= branch_factor;
  }
  return directory_count;
}

std::uint64_t ImageBuilder::large_tree_required_blocks(std::uint32_t branch_factor,
                                                       std::uint32_t depth,
                                                       std::uint32_t file_content_size) noexcept {
  const std::uint64_t file_count = large_tree_file_count(branch_factor, depth);
  const std::uint64_t data_blocks_per_file =
      (std::uint64_t{file_content_size} + kLogicalBlockSize - 1) / kLogicalBlockSize;
  return std::uint64_t{kLargeTreeStartLba} +
         large_tree_blocks(large_tree_directory_count(branch_factor, depth), file_count) +
         (file_count * data_blocks_per_file);
}

ImageBuilder& ImageBuilder::corrupt_crc_at(std::uint32_t lba) {
  corrupt_crc_lbas_.push_back(lba);
  return *this;
}

ImageBuilder& ImageBuilder::corrupt_tag_location_at(std::uint32_t lba) {
  corrupt_location_lba_ = lba;
  return *this;
}

ImageBuilder& ImageBuilder::truncate_at(std::uint32_t lba) {
  truncate_lba_ = lba;
  return *this;
}

// --- 位置の取得 ---------------------------------------------------------------

std::uint32_t ImageBuilder::main_vds_lba_of(std::uint32_t index) { return kMainVdsLba + index; }

std::uint32_t ImageBuilder::reserve_vds_lba_of(std::uint32_t index) {
  return kReserveVdsLba + index;
}

std::uint32_t ImageBuilder::avdp_lba() const { return avdp_lba_; }

std::uint32_t ImageBuilder::tail_avdp_lba() const {
  return static_cast<std::uint32_t>(total_blocks_ - 1);
}

// --- 組み立て -----------------------------------------------------------------

std::vector<std::byte> ImageBuilder::build() const {
  std::vector<std::byte> image(static_cast<std::size_t>(total_blocks_) * kLogicalBlockSize,
                               std::byte{0});
  TreeLayout layout =
      make_tree_layout(partition_map_, metadata_partition_map_, large_tree_branch_factor_,
                       large_tree_depth_, !space_bitmaps_);
  if (space_bitmaps_ && layout.map_spec.has_value()) {
    layout.map_spec->metadata_bitmap_file_location = partition_block_of(kMetadataBitmapFileIcbLba);
  }
  const std::uint32_t partition_blocks =
      (second_partition_access_type_.has_value() ? kSecondPartitionStartLba
                                                 : static_cast<std::uint32_t>(total_blocks_)) -
      kPartitionStartLba;
  const SpaceBitmaps bitmaps = make_space_bitmaps(partition_blocks, layout.tree_blocks);

  const BlockWriter place_block(image);

  if (has_vrs_) {
    std::uint32_t lba = kVrsStartLba;
    const auto place_vrs = [&](std::uint8_t structure_type, std::string_view identifier) {
      place_block(lba, make_vrs_sector(structure_type, identifier));
      ++lba;
    };

    place_vrs(0, "BEA01");
    if (iso9660_bridge_) {
      // ISO9660 の Primary Volume Descriptor。読み飛ばされることの確認に使う (F-03)。
      place_vrs(1, "CD001");
    }
    if (boot_sectors_) {
      place_vrs(0, "BOOT2");
      place_vrs(0, "CDW02");
    }
    if (unknown_vrs_identifier_) {
      place_vrs(0, kUnknownVrsIdentifier);
    }
    if (blank_vrs_sector_) {
      // イメージは全ゼロで始まるため、位置を 1 つ進めるだけで全ゼロのセクタになる。
      ++lba;
    }
    place_vrs(0, nsr02_ ? "NSR02" : "NSR03");
    if (has_terminator_) {
      place_vrs(0, "TEA01");
    }
  }

  for (const std::uint32_t base : extra_vrs_lbas_) {
    place_block(base, make_vrs_sector(0, "BEA01"));
    place_block(base + 1, make_vrs_sector(0, "NSR03"));
    place_block(base + 2, make_vrs_sector(0, "TEA01"));
  }

  // VDS の中身は Main / Reserve で同じにする。位置だけが異なる。
  std::vector<PlacedDescriptor> descriptors;
  const auto add_vds = [&](std::uint32_t base) {
    std::uint32_t lba = base;
    const auto push = [&](std::uint16_t tag_id, std::vector<std::byte> body) {
      descriptors.push_back(
          PlacedDescriptor{.lba = lba, .tag_id = tag_id, .body = std::move(body)});
      ++lba;
    };
    push(kTagPrimaryVolume, make_pvd(volume_identifier_));
    push(kTagImplementationUse, make_iuvd());
    if (has_pd_) {
      const bool second = second_partition_access_type_.has_value();
      const std::uint32_t end_lba =
          second ? kSecondPartitionStartLba : static_cast<std::uint32_t>(total_blocks_);
      const std::uint32_t access_type =
          partition_access_type_.value_or(second ? kAccessTypeOverwritable : kAccessTypeReadOnly);
      push(kTagPartition,
           make_pd(
               0, access_type, kPartitionStartLba, end_lba - kPartitionStartLba,
               PartitionHeaderLengths{
                   .table_bytes = unallocated_space_table_bytes_,
                   .bitmap_bytes = space_bitmaps_ ? bitmaps.physical_descriptor_bytes()
                                                  : unallocated_space_bitmap_bytes_,
                   .bitmap_position = space_bitmaps_ ? partition_block_of(kSpaceBitmapLba) : 0}));
      if (second) {
        push(kTagPartition,
             make_pd(kSecondPartitionNumber, *second_partition_access_type_,
                     kSecondPartitionStartLba, total_blocks_ - kSecondPartitionStartLba));
      }
    }
    if (has_lvd_) {
      push(kTagLogicalVolume,
           make_lvd(layout.map_kind, partition_map_number_, has_lvid_,
                    integrity_lba_.value_or(kLvidLba), layout.map_spec,
                    layout.space.recorded(kFileSetBlock), layout.space.partition,
                    second_partition_access_type_.has_value(), lvd_domain_flags_));
    }
    push(kTagUnallocatedSpace, make_usd(total_blocks_));
    if (unknown_descriptor_) {
      push(kUnknownTagId, make_unknown());
    }
    push(kTagTerminating, make_td());
  };

  if (has_main_vds_) {
    add_vds(kMainVdsLba);
  }
  if (has_reserve_vds_) {
    add_vds(kReserveVdsLba);
  }
  if (has_main_vds_) {
    if (has_lvid_) {
      descriptors.push_back(PlacedDescriptor{
          .lba = kLvidLba,
          .tag_id = kTagLogicalVolumeIntegrity,
          .body = make_lvid(total_blocks_, free_space_, next_unique_id_,
                            1U + (second_partition_access_type_.has_value() ? 1U : 0U) +
                                (layout.map_spec.has_value() ? 1U : 0U))});
    }
  }

  if (has_avdp_) {
    const auto add_avdp = [&descriptors, this](std::uint32_t lba) {
      descriptors.push_back(
          PlacedDescriptor{.lba = lba,
                           .tag_id = kTagAnchorVolumePointer,
                           .body = make_avdp(kMainVdsLba, kReserveVdsLba, vds_extent_blocks_)});
    };
    add_avdp(avdp_lba_);
    for (const std::uint32_t lba : extra_avdp_lbas_) {
      add_avdp(lba);
    }
    if (tail_avdp_) {
      add_avdp(tail_avdp_lba());
    }
  }

  for (PlacedDescriptor& descriptor : descriptors) {
    const bool corrupt_crc =
        std::ranges::find(corrupt_crc_lbas_, descriptor.lba) != corrupt_crc_lbas_.end();
    const bool corrupt_location = (corrupt_location_lba_ == descriptor.lba);
    finalize_tag(descriptor.body, descriptor.tag_id, descriptor.lba, corrupt_crc, corrupt_location);
    place_block(descriptor.lba, descriptor.body);
  }

  if (has_file_set_) {
    if (large_tree_depth_ > 0) {
      const LargeTreeWalk settings{.space = layout.space,
                                   .next_block = 0,
                                   .next_data_lba = 0,
                                   .branch_factor = large_tree_branch_factor_,
                                   .file_permissions = file_permissions_,
                                   .directory_permissions = directory_permissions_,
                                   .file_content_size = large_tree_file_content_size_};
      place_large_tree(place_block, layout.space, volume_identifier_,
                       layout.space.lba_of(layout.tree_blocks), settings, large_tree_depth_);
    } else {
      place_fixed_tree(
          place_block, layout.space,
          FixedTreeSpec{.logical_volume_identifier = volume_identifier_,
                        .file_permissions = file_permissions_,
                        .directory_permissions = directory_permissions_,
                        .regular_file_attributes = regular_file_extended_attributes_.has_value()
                                                       ? &*regular_file_extended_attributes_
                                                       : nullptr,
                        .regular_file_content = regular_file_content_,
                        .character_device = character_device_,
                        .file_set_domain_flags = file_set_domain_flags_});
    }
  }

  if (layout.has_metadata_files) {
    place_metadata_file_entry(place_block, kMetadataFileIcbLba, layout.space.base_lba,
                              layout.tree_blocks);
    place_metadata_file_entry(place_block, kMetadataMirrorFileIcbLba, layout.mirror_lba,
                              layout.tree_blocks);
    if (layout.mirror_lba != layout.space.base_lba) {
      place_block.copy_blocks(layout.space.base_lba, layout.mirror_lba, layout.tree_blocks);
    }
  }

  if (space_bitmaps_) {
    place_space_bitmaps(place_block, bitmaps);
  }

  if (truncate_lba_.has_value()) {
    const std::size_t cut =
        (static_cast<std::size_t>(*truncate_lba_) * kLogicalBlockSize) + kTruncatedPrefixBytes;
    assert(cut <= image.size());
    image.resize(cut);
  }
  return image;
}

}  // namespace rurifs::image
