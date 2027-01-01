#ifndef RURIFS_TESTS_SUPPORT_FIXTURE_WRITABLE_VOLUME_HPP
#define RURIFS_TESTS_SUPPORT_FIXTURE_WRITABLE_VOLUME_HPP

// 製品のフォーマットで作った仮想 BD-RE に、ディレクトリとファイルを置いて読み直す支援コード。
// メタデータの記録のテストが使う。

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/device/media_probe.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/crc_ccitt.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/directory_tree_builder.hpp"
#include "rurifs/udf/disc_layout.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/logical_formatter.hpp"
#include "rurifs/udf/metadata_committer.hpp"
#include "rurifs/udf/partition_mapper.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"
#include "rurifs/udf/tree_build_pipeline.hpp"
#include "rurifs/udf/volume_probe.hpp"
#include "rurifs/virtual_disc/image_optical_device.hpp"
#include "support/image/icb_builder.hpp"

namespace rurifs::fixture {

// フォーマットした BD-RE の配置 (functional-design-disc-layout.md)。
inline constexpr std::uint64_t kSmallDiscBlocks = 550240;
// データの範囲に Metadata File を伸ばす 512 ブロックが入る大きさ。
inline constexpr std::uint64_t kRoomyDiscBlocks = 551264;
inline constexpr Lba kPartitionStartLba = 288;
inline constexpr Lba kMetadataLba = 25600;
inline constexpr std::uint32_t kMetadataExtentBlock = 25312;
inline constexpr std::uint32_t kDataStartBlock = 549600;
inline constexpr Lba kIntegrityLba = 64;
inline constexpr PartitionRef kPhysicalReference = 0;
inline constexpr PartitionRef kMetadataReference = 1;

// 置くディレクトリとファイルの ICB (Metadata Partition の中のブロック) と UniqueID。
inline constexpr std::uint32_t kFileSetBlock = 0;
inline constexpr std::uint32_t kRootBlock = 1;
inline constexpr std::uint32_t kDirBlock = 2;
inline constexpr std::uint32_t kFileBlock = 3;
inline constexpr std::uint32_t kInnerBlock = 4;
inline constexpr std::uint64_t kDirUniqueId = 16;
inline constexpr std::uint64_t kFileUniqueId = 17;
inline constexpr std::uint64_t kInnerUniqueId = 18;
inline constexpr std::uint64_t kNextUniqueId = 19;

// 隙間が 1 MiB を超え、割合が 50% 以上の Metadata Partition にする。ブロック kFirstGapBlock
// から後ろに、 31 ブロックが空いた ECC ブロックと 4 ブロックが空いた ECC ブロックを、交互に 20
// 個ずつ置く。 足した範囲はディスクの Metadata File には無いので、読み直せない。
inline constexpr std::uint32_t kFirstGapBlock = 512;
inline void leave_many_gaps(FreeSpaceMap& metadata) {
  constexpr std::uint32_t kPairs = 20;
  constexpr std::uint32_t kBlocksInPair = 2 * kLogicalBlocksPerEccBlock;
  metadata.append_span(FreeSpaceSpan{.first_block = kFirstGapBlock,
                                     .block_count = kPairs * kBlocksInPair,
                                     .first_lba = kMetadataLba + kFirstGapBlock});
  for (std::uint32_t pair = 0; pair < kPairs; ++pair) {
    const std::uint32_t first = kFirstGapBlock + (pair * kBlocksInPair);
    metadata.mark_used(first + kLogicalBlocksPerEccBlock - 1, 1);
    metadata.mark_used(first + kLogicalBlocksPerEccBlock + 4, kLogicalBlocksPerEccBlock - 4);
  }
}

struct MountedVolume {
  VolumeLayout layout;
  MetadataTree tree;
  std::optional<FreeSpace> free_space;
  std::size_t failures = 0;
};

class WritableVolume {
 public:
  explicit WritableVolume(std::uint64_t total_blocks = kSmallDiscBlocks,
                          std::optional<RealTimeStreaming> streaming = std::nullopt)
      : device_(total_blocks, config(streaming)), lock_(device_, statistics_, logger_) {}

  [[nodiscard]] ImageOpticalDevice& device() noexcept { return device_; }
  [[nodiscard]] DeviceIoLock& lock() noexcept { return lock_; }
  [[nodiscard]] Logger& logger() noexcept { return logger_; }
  // 装置へのコマンドの数を数える統計。
  [[nodiscard]] const Statistics& statistics() const noexcept { return statistics_; }

  // 物理フォーマットと論理フォーマットを行う。
  [[nodiscard]] bool format() {
    DeviceSession session = lock_.begin_session("format");
    if (!session.format_unit()) {
      return false;
    }
    bool in_progress = true;
    while (in_progress) {
      const Result<DriveSense> sense = session.request_sense();
      if (sense.value_or_null() == nullptr) {
        return false;
      }
      in_progress = is_format_in_progress(sense.value_or_null()->sense);
    }
    FormatIdentity identity;
    identity.recording_time = Timestamp{.type_and_timezone = 0x1000,
                                        .year = 2026,
                                        .month = 11,
                                        .day = 14,
                                        .hour = 1,
                                        .minute = 2,
                                        .second = 3,
                                        .centiseconds = 0,
                                        .hundreds_of_microseconds = 0,
                                        .microseconds = 0};
    identity.volume_set_time = 0x12345678;
    return static_cast<bool>(LogicalFormatter::format(session, MediaType::kBdRe, identity));
  }

  // ルートの下に dir と file、dir の下に inner を置く。`extra_files` 個のファイルを
  // ルートに足す (名前は f000 から。ICB はブロック 5 から)。ルートの内容が File Entry に
  // 収まらなければ、ファイルの ICB の後ろのブロックに置く。
  [[nodiscard]] bool populate(std::uint32_t extra_files = 0) {
    constexpr std::size_t kEmbeddedLimit = kLogicalBlockSize - 216;
    const std::uint32_t content_block = kInnerBlock + 1 + extra_files;
    std::vector<std::byte> root_content = root_content_of(extra_files, kRootBlock, false);
    const bool is_external = root_content.size() > kEmbeddedLimit;
    if (is_external) {
      root_content = root_content_of(extra_files, content_block, true);
    }
    DeviceSession session = lock_.begin_session("populate");
    for (std::uint32_t index = 0; index < extra_files; ++index) {
      const std::uint32_t block = kInnerBlock + 1 + index;
      if (!write(session, block, file_entry(block, kNextUniqueId + index))) {
        return false;
      }
    }
    std::vector<std::byte> dir_content = parent_fid(kDirBlock, kRootBlock, 0);
    append(dir_content, named_fid(kDirBlock, "inner", kInnerBlock, kInnerUniqueId, 0));
    std::uint32_t used_blocks = content_block;
    bool is_written = true;
    if (is_external) {
      const auto blocks = static_cast<std::uint32_t>((root_content.size() + kLogicalBlockSize - 1) /
                                                     kLogicalBlockSize);
      const std::vector<std::byte> allocation =
          image::encode_short_ad(static_cast<std::uint32_t>(root_content.size()), 0, content_block);
      std::vector<std::byte> padded = root_content;
      padded.resize(std::size_t{blocks} * kLogicalBlockSize);
      used_blocks = content_block + blocks;
      is_written =
          write(session, content_block, padded) &&
          write(session, kRootBlock,
                image::build_extended_file_entry({.tag_location = kRootBlock,
                                                  .file_type = 4,
                                                  .icb_flags = 0,
                                                  .information_length = root_content.size(),
                                                  .allocation_descriptors = allocation,
                                                  .permissions = image::kAllPermissionsGranted,
                                                  .unique_id = 0}));
    } else {
      is_written = write(session, kRootBlock, directory_entry(kRootBlock, 0, root_content));
    }
    is_written = is_written &&
                 write(session, kDirBlock, directory_entry(kDirBlock, kDirUniqueId, dir_content));
    is_written = is_written && write(session, kFileBlock, file_entry(kFileBlock, kFileUniqueId));
    is_written = is_written && write(session, kInnerBlock, file_entry(kInnerBlock, kInnerUniqueId));
    return is_written && mark_used(session, used_blocks) &&
           set_next_unique_id(session, kNextUniqueId + extra_files) &&
           static_cast<bool>(session.synchronize_cache());
  }

  [[nodiscard]] static std::string extra_name(std::uint32_t index) {
    std::string name = "f000";
    name[1] = static_cast<char>('0' + ((index / 100) % 10));
    name[2] = static_cast<char>('0' + ((index / 10) % 10));
    name[3] = static_cast<char>('0' + (index % 10));
    return name;
  }

  // ボリュームを読み直す。読めなければ値を返さない。`filter`
  // があれば、指されているブロックを知らせる。
  [[nodiscard]] std::optional<MountedVolume> mount(ReferenceFilter* filter = nullptr) {
    const Result<MediaInfo> media = identify_media(lock_, logger_);
    const MediaInfo* identified = media.value_or_null();
    if (identified == nullptr) {
      return std::nullopt;
    }
    RecordedRangeMap range(*identified);
    {
      DeviceSession session = lock_.begin_session("refresh");
      if (!range.refresh(session)) {
        return std::nullopt;
      }
    }
    ParseFailureLog failures(64);
    VolumeProbe probe(lock_, logger_);
    Result<VolumeLayout> layout = probe.probe(*identified, range, 1, failures);
    VolumeLayout* probed = layout.value_or_null();
    if (probed == nullptr) {
      return std::nullopt;
    }
    PartitionMapper partitions(probed->partitions);
    partitions.set_reference_filter(filter);
    const TreeBuildConfig tree_config{};
    TreeBuildPipeline pipeline(lock_, range, statistics_, logger_, tree_config);
    const TreeBuildWiring wiring = pipeline.wire(partitions, failures);
    const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
    if (wired == nullptr) {
      return std::nullopt;
    }
    Result<MetadataTree> built = wired->get().build(*probed, failures);
    MetadataTree* tree = built.value_or_null();
    if (tree == nullptr) {
      return std::nullopt;
    }
    std::optional<FreeSpace> free_space = wired->get().read_free_space(failures);
    return MountedVolume{.layout = std::move(*probed),
                         .tree = std::move(*tree),
                         .free_space = std::move(free_space),
                         .failures = failures.total()};
  }

  // Metadata Partition のブロックへ書く。
  [[nodiscard]] bool write_metadata_block(std::uint32_t block, const std::vector<std::byte>& data) {
    DeviceSession session = lock_.begin_session("write-metadata");
    return write(session, block, data) && static_cast<bool>(session.synchronize_cache());
  }

  // Metadata Bitmap の先頭の `count` ブロックを使用中にする。
  [[nodiscard]] bool mark_metadata_used(std::uint32_t count) {
    DeviceSession session = lock_.begin_session("mark-used");
    return mark_used(session, count) && static_cast<bool>(session.synchronize_cache());
  }

  // dir の下に、空のディレクトリ sub を足す (ICB はブロック 5、UniqueID は kNextUniqueId)。
  [[nodiscard]] bool add_subdirectory() {
    constexpr std::uint32_t kSubBlock = kInnerBlock + 1;
    std::vector<std::byte> dir_content = parent_fid(kDirBlock, kRootBlock, 0);
    append(dir_content, named_fid(kDirBlock, "inner", kInnerBlock, kInnerUniqueId, 0));
    append(dir_content, named_fid(kDirBlock, "sub", kSubBlock, kNextUniqueId, 0x02));
    const std::vector<std::byte> sub_content =
        parent_fid(kSubBlock, kDirBlock, static_cast<std::uint32_t>(kDirUniqueId));
    if (!write_metadata_block(kDirBlock, directory_entry(kDirBlock, kDirUniqueId, dir_content)) ||
        !write_metadata_block(kSubBlock, directory_entry(kSubBlock, kNextUniqueId, sub_content)) ||
        !mark_metadata_used(kSubBlock + 1)) {
      return false;
    }
    DeviceSession session = lock_.begin_session("next-unique-id");
    return set_next_unique_id(session, kNextUniqueId + 1) &&
           static_cast<bool>(session.synchronize_cache());
  }

  // dir と file を、Extended File Entry ではなく File Entry で書き直す。
  [[nodiscard]] bool rewrite_as_file_entries() {
    std::vector<std::byte> dir_content = parent_fid(kDirBlock, kRootBlock, 0);
    append(dir_content, named_fid(kDirBlock, "inner", kInnerBlock, kInnerUniqueId, 0));
    return write_metadata_block(
               kDirBlock, image::build_file_entry({.tag_location = kDirBlock,
                                                   .file_type = 4,
                                                   .icb_flags = 3,
                                                   .information_length = dir_content.size(),
                                                   .allocation_descriptors = dir_content,
                                                   .permissions = image::kAllPermissionsGranted,
                                                   .unique_id = kDirUniqueId})) &&
           write_metadata_block(
               kFileBlock, image::build_file_entry({.tag_location = kFileBlock,
                                                    .file_type = 5,
                                                    .icb_flags = 3,
                                                    .allocation_descriptors = {},
                                                    .permissions = image::kAllPermissionsGranted,
                                                    .unique_id = kFileUniqueId}));
  }

  // 物理 LBA のブロックの `offset` から `width` バイトを書き換え、Descriptor CRC と Tag Checksum を
  // 入れ直す。
  [[nodiscard]] bool patch(Lba lba, std::size_t offset, std::uint64_t value, std::size_t width) {
    std::vector<std::byte> block = read_lba(lba);
    for (std::size_t index = 0; index < width; ++index) {
      block[offset + index] = static_cast<std::byte>((value >> (8 * index)) & 0xFFU);
    }
    reseal(block);
    return write_lba(lba, block);
  }

  // 物理 LBA のブロックを読む。
  [[nodiscard]] std::vector<std::byte> read_lba(Lba lba) {
    std::vector<std::byte> block(kLogicalBlockSize);
    DeviceSession session = lock_.begin_session("read");
    static_cast<void>(session.read10(lba, 1, block));
    return block;
  }

  [[nodiscard]] bool write_lba(Lba lba, const std::vector<std::byte>& data) {
    DeviceSession session = lock_.begin_session("write");
    return static_cast<bool>(session.write12(lba, data)) &&
           static_cast<bool>(session.synchronize_cache());
  }

 private:
  [[nodiscard]] static ImageOpticalDevice::Config config(
      std::optional<RealTimeStreaming> streaming) {
    ImageOpticalDevice::Config value;
    value.media.real_time_streaming = streaming;
    value.media.current_profile = 0x0043;
    value.media.disc_status = 0;
    value.media.last_session_state = 0;
    value.media.unrecorded_read = MediaProfile::UnrecordedRead::kZeros;
    return value;
  }

  static void append(std::vector<std::byte>& out, const std::vector<std::byte>& tail) {
    out.insert(out.end(), tail.begin(), tail.end());
  }

  [[nodiscard]] static std::vector<std::byte> parent_fid(std::uint32_t tag_location,
                                                         std::uint32_t parent_block,
                                                         std::uint32_t unique_id) {
    return image::build_file_identifier({.tag_location = tag_location,
                                         .file_characteristics = 0x0A,
                                         .icb_block = parent_block,
                                         .icb_partition = kMetadataReference,
                                         .name = {},
                                         .icb_unique_id = unique_id});
  }

  [[nodiscard]] static std::vector<std::byte> named_fid(std::uint32_t tag_location,
                                                        std::string_view name,
                                                        std::uint32_t icb_block,
                                                        std::uint64_t unique_id,
                                                        std::uint8_t characteristics) {
    return image::build_file_identifier({.tag_location = tag_location,
                                         .file_characteristics = characteristics,
                                         .icb_block = icb_block,
                                         .icb_partition = kMetadataReference,
                                         .name = name,
                                         .icb_unique_id = static_cast<std::uint32_t>(unique_id)});
  }

  [[nodiscard]] static std::vector<std::byte> file_entry(std::uint32_t block,
                                                         std::uint64_t unique_id) {
    return image::build_extended_file_entry({.tag_location = block,
                                             .file_type = 5,
                                             .icb_flags = 3,
                                             .allocation_descriptors = {},
                                             .permissions = image::kAllPermissionsGranted,
                                             .unique_id = unique_id});
  }

  [[nodiscard]] static std::vector<std::byte> directory_entry(
      std::uint32_t block, std::uint64_t unique_id, const std::vector<std::byte>& content) {
    return image::build_extended_file_entry({.tag_location = block,
                                             .file_type = 4,
                                             .icb_flags = 3,
                                             .information_length = content.size(),
                                             .allocation_descriptors = content,
                                             .permissions = image::kAllPermissionsGranted,
                                             .unique_id = unique_id});
  }

  // ルートの内容 (FID の列)。`is_external` なら、Tag Location を FID が始まるブロックにする。
  [[nodiscard]] static std::vector<std::byte> root_content_of(std::uint32_t extra_files,
                                                              std::uint32_t tag_base,
                                                              bool is_external) {
    std::vector<std::byte> content = parent_fid(tag_base, kRootBlock, 0);
    append(content,
           named_fid(tag_of(content, tag_base, is_external), "dir", kDirBlock, kDirUniqueId, 0x02));
    append(content, named_fid(tag_of(content, tag_base, is_external), "file", kFileBlock,
                              kFileUniqueId, 0x01));
    for (std::uint32_t index = 0; index < extra_files; ++index) {
      append(content, named_fid(tag_of(content, tag_base, is_external), extra_name(index),
                                kInnerBlock + 1 + index, kNextUniqueId + index, 0));
    }
    return content;
  }

  [[nodiscard]] static std::uint32_t tag_of(const std::vector<std::byte>& content,
                                            std::uint32_t first_block, bool is_external) {
    if (!is_external) {
      return first_block;
    }
    return first_block + static_cast<std::uint32_t>(content.size() / kLogicalBlockSize);
  }

  [[nodiscard]] static bool write(DeviceSession& session, std::uint32_t block,
                                  const std::vector<std::byte>& data) {
    return static_cast<bool>(session.write12(kMetadataLba + block, data));
  }

  // Metadata Bitmap の先頭の `count` ブロックを使用中にする。
  [[nodiscard]] static bool mark_used(DeviceSession& session, std::uint32_t count) {
    const Result<DiscLayout> layout = compute_disc_layout(MediaType::kBdRe, total_blocks(session));
    const DiscLayout* planned = layout.value_or_null();
    if (planned == nullptr) {
      return false;
    }
    const Lba lba = kPartitionStartLba + planned->metadata_bitmap_sbd_block;
    std::vector<std::byte> block(kLogicalBlockSize);
    if (!session.read10(lba, 1, block)) {
      return false;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
      block[24 + (index / 8)] &= static_cast<std::byte>(~(1U << (index % 8)));
    }
    return static_cast<bool>(session.write12(lba, block));
  }

  static void reseal(std::vector<std::byte>& block) {
    const std::size_t crc_length =
        std::to_integer<std::size_t>(block[10]) | (std::to_integer<std::size_t>(block[11]) << 8U);
    const std::uint16_t crc = crc_ccitt(std::span{block}.subspan(16, crc_length));
    block[8] = static_cast<std::byte>(crc & 0xFFU);
    block[9] = static_cast<std::byte>(crc >> 8U);
    block[4] = static_cast<std::byte>(compute_tag_checksum(std::span{block}.first<16>()));
  }

  // LVID の Next UniqueID を書き換える。
  [[nodiscard]] static bool set_next_unique_id(DeviceSession& session, std::uint64_t value) {
    constexpr std::size_t kNextUniqueIdOffset = 40;
    std::vector<std::byte> block(kLogicalBlockSize);
    if (!session.read10(kIntegrityLba, 1, block)) {
      return false;
    }
    for (std::size_t index = 0; index < 8; ++index) {
      block[kNextUniqueIdOffset + index] = static_cast<std::byte>((value >> (8 * index)) & 0xFFU);
    }
    reseal(block);
    return static_cast<bool>(session.write12(kIntegrityLba, block));
  }

  [[nodiscard]] static std::uint64_t total_blocks(DeviceSession& session) {
    const Result<Capacity> capacity = session.read_capacity();
    const Capacity* read = capacity.value_or_null();
    return read == nullptr ? 0 : read->last_lba + 1;
  }

  ImageOpticalDevice device_;
  Statistics statistics_;
  Logger logger_;
  DeviceIoLock lock_;
};

}  // namespace rurifs::fixture

#endif  // RURIFS_TESTS_SUPPORT_FIXTURE_WRITABLE_VOLUME_HPP
