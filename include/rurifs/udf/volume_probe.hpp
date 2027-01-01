#ifndef RURIFS_UDF_VOLUME_PROBE_HPP
#define RURIFS_UDF_VOLUME_PROBE_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "rurifs/block/recorded_range_map.hpp"
#include "rurifs/common/logger.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/device/media_info.hpp"
#include "rurifs/udf/descriptor.hpp"

namespace rurifs {

enum class PartitionMapKind : std::uint8_t {
  kPhysical,
  kSparable,
  kMetadata,
  kVirtual,
  kUnsupported,
};

[[nodiscard]] std::string_view to_string(PartitionMapKind kind) noexcept;

struct MetadataPartitionMapPayload {
  LogicalBlockAddress metadata_file_icb;
  LogicalBlockAddress metadata_mirror_file_icb;
  std::optional<LogicalBlockAddress> metadata_bitmap_file_icb;
  std::uint32_t allocation_unit_size = 0;
  std::uint16_t alignment_unit_size = 0;
  bool duplicate_metadata_flag = false;
  std::optional<PartitionRef> read_only_partition;
};

struct PartitionEntry {
  PartitionRef reference_number = 0;
  PartitionMapKind kind = PartitionMapKind::kPhysical;
  Lba starting_location = 0;
  std::uint64_t length_blocks = 0;
  std::uint64_t free_blocks = 0;

  std::optional<MetadataPartitionMapPayload> metadata_payload;

  std::uint32_t access_type = 0;
  bool has_unallocated_space_table = false;
  bool has_unallocated_space_bitmap = false;
  std::uint32_t unallocated_space_bitmap_block = 0;
};

inline constexpr std::uint64_t kUnknownFreeSpace = 0xFFFFFFFF;

[[nodiscard]] bool has_unknown_free_space(std::span<const PartitionEntry> partitions) noexcept;

[[nodiscard]] std::optional<PartitionRef> find_read_only_partition(
    std::span<const std::unique_ptr<PartitionDescriptor>> descriptors,
    std::uint16_t metadata_partition_number,
    const std::unordered_map<std::uint16_t, PartitionRef>& references);

struct LvidState {
  Lba location = 0;
  Timestamp recording_time;
  std::uint32_t integrity_type = 0;
  std::uint64_t next_unique_id = 0;
  std::uint32_t file_count = 0;
  std::uint32_t directory_count = 0;
  std::uint16_t minimum_read_revision = 0;
  std::uint16_t minimum_write_revision = 0;
  std::uint16_t maximum_write_revision = 0;
  EntityId implementation_id{};
  std::uint32_t number_of_partitions = 0;
  bool has_implementation_use = false;
};

struct VolumeRecognitionEntry {
  Lba lba = 0;
  std::string identifier;
};

struct AnchorRecord {
  Lba lba = 0;
  ExtentAd main_vds;
  ExtentAd reserve_vds;
};

struct VolumeStages {
  bool recognition = false;
  bool anchors = false;
  bool descriptors = false;
  bool partition_maps = false;
};

struct VolumeLayout {
  VolumeStages stages;

  std::vector<VolumeRecognitionEntry> volume_recognition;

  std::vector<AnchorRecord> anchors;

  std::string volume_identifier;

  std::vector<std::byte> volume_set_identifier;

  EntityId implementation_id;

  // `*OSTA UDF Compliant` でなければ UDF ではない媒体である (F-04)。
  // LVD が読めなかった場合は既定値 (識別子部が全ゼロ) のまま残る。
  EntityId domain_id;
  std::string logical_volume_identifier;
  std::vector<PartitionEntry> partitions;
  LogicalBlockAddress file_set_location;
  std::optional<LvidState> integrity;

  // セッションの一覧から選んだセッション。一覧を持たない媒体では nullopt。
  std::optional<SessionExtent> session;
};

struct FileSetInfo {
  LogicalBlockAddress location;
  LogicalBlockAddress root_directory_icb;
  std::string logical_volume_identifier;
  std::string file_set_identifier;
  std::uint32_t file_set_number = 0;
  EntityId domain_id{};
  LogicalBlockAddress system_stream_directory_icb{};
};

class VolumeAcceptance {
 public:
  virtual ~VolumeAcceptance() = default;

  [[nodiscard]] virtual Result<void> accept(const VolumeLayout& layout) = 0;
};

class VolumeProbe {
 public:
  VolumeProbe(DeviceIoLock& lock, Logger& logger) noexcept;

  [[nodiscard]] Result<VolumeLayout> probe(const MediaInfo& media, const RecordedRangeMap& recorded,
                                           std::uint16_t session_number, ParseFailureLog& failures);

  [[nodiscard]] Result<VolumeLayout> probe(const MediaInfo& media, const RecordedRangeMap& recorded,
                                           ParseFailureLog& failures, VolumeAcceptance& acceptance);

  [[nodiscard]] const VolumeLayout& last_attempt() const noexcept;

 private:
  struct SequenceContents;

  // 1 回の試行で読むボリュームの範囲。base は VRS と AVDP の位置の基準 (UDF の S)、
  // limit はその範囲の終わりの次の LBA (N + 1)。
  struct VolumeArea {
    Lba base = 0;
    Lba limit = 0;
    bool open = false;
  };

  [[nodiscard]] static VolumeArea session_area(const SessionExtent& extent) noexcept;

  [[nodiscard]] Result<VolumeLayout> probe_in_session(const RecordedRangeMap& recorded,
                                                      const VolumeArea& area,
                                                      const std::optional<SessionExtent>& extent,
                                                      ParseFailureLog& failures);

  void skip_session(const SessionExtent& extent, const Error& error, ParseFailureLog& failures);

  [[nodiscard]] Result<VolumeLayout> probe_area(DeviceSession& session,
                                                const RecordedRangeMap& recorded,
                                                const VolumeArea& area,
                                                const std::optional<SessionExtent>& extent,
                                                ParseFailureLog& failures);

  [[nodiscard]] Result<void> scan_recognition_sequence(DeviceSession& session,
                                                       const RecordedRangeMap& recorded,
                                                       const VolumeArea& area,
                                                       VolumeLayout& layout);

  void log_uninterpreted_identifier(Lba lba, std::string_view identifier);

  // AVDP を基準 + 256 から探す。クローズしたボリュームでは N-256 と N も見て、
  // 開いたボリュームでは基準 + 256 に無いときだけ基準 + 512 を見る。
  [[nodiscard]] Result<void> find_anchors(DeviceSession& session, const RecordedRangeMap& recorded,
                                          const VolumeArea& area, VolumeLayout& layout,
                                          ParseFailureLog& failures);

  static void try_anchor_candidate(DeviceSession& session, const RecordedRangeMap& recorded,
                                   const VolumeArea& area, Lba candidate, VolumeLayout& layout,
                                   ParseFailureLog& failures, std::vector<ParseFailure>& unparsed);

  [[nodiscard]] static std::optional<AnchorRecord> read_anchor(DeviceSession& session, Lba lba,
                                                               ParseFailureLog& failures,
                                                               std::vector<ParseFailure>& unparsed);

  void log_unparsed_anchors(const std::vector<ParseFailure>& unparsed);

  [[nodiscard]] Result<void> scan_descriptor_sequence(DeviceSession& session,
                                                      const AnchorRecord& anchor,
                                                      SequenceContents& contents,
                                                      ParseFailureLog& failures);

  void scan_one_sequence(DeviceSession& session, const ExtentAd& extent, SequenceContents& contents,
                         ParseFailureLog& failures);

  void warn_unreadable_sequence(const std::string& detail);

  static void store_descriptor(std::unique_ptr<Descriptor> descriptor, Lba lba,
                               SequenceContents& contents, ParseFailureLog& failures);

  [[nodiscard]] static Result<void> interpret_partition_maps(const SequenceContents& contents,
                                                             VolumeLayout& layout);

  [[nodiscard]] static const PartitionDescriptor* find_partition(const SequenceContents& contents,
                                                                 std::uint16_t partition_number);

  [[nodiscard]] static bool has_every_partition(const SequenceContents& contents,
                                                const LogicalVolumeDescriptor& logical_volume);

  void read_integrity(DeviceSession& session, const LogicalVolumeDescriptor& logical_volume,
                      VolumeLayout& layout, ParseFailureLog& failures);

  void warn_unreadable_integrity(const std::string& detail);

  DeviceIoLock& lock_;
  Logger& logger_;
  VolumeLayout attempt_;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_VOLUME_PROBE_HPP
