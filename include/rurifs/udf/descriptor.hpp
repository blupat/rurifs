#ifndef RURIFS_UDF_DESCRIPTOR_HPP
#define RURIFS_UDF_DESCRIPTOR_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"

namespace rurifs {

using TagId = std::uint16_t;

struct DescriptorTag {
  std::uint16_t identifier = 0;
  std::uint16_t descriptor_version = 0;
  std::uint16_t serial_number = 0;
  std::uint16_t descriptor_crc = 0;
  std::uint16_t descriptor_crc_length = 0;
  std::uint32_t tag_location = 0;
};

struct ExtentAd {
  std::uint32_t length = 0;
  std::uint32_t location = 0;
};

struct PartitionMapRecord {
  // Metadata Bitmap File Location が「省略」を表す値。
  static constexpr std::uint32_t kUnspecifiedMetadataBitmapLocation = 0xFFFFFFFFU;

  std::uint8_t type = 0;
  std::uint8_t length = 0;
  EntityId partition_type_id;
  std::uint16_t volume_sequence_number = 0;
  std::uint16_t partition_number = 0;

  std::uint32_t metadata_file_location = 0;
  std::uint32_t metadata_mirror_file_location = 0;
  std::uint32_t metadata_bitmap_file_location = kUnspecifiedMetadataBitmapLocation;
  std::uint32_t metadata_allocation_unit_size = 0;
  std::uint16_t metadata_alignment_unit_size = 0;
  bool metadata_duplicate_flag = false;
};

class PrimaryVolumeDescriptor;
class AnchorVolumeDescriptorPointer;
class VolumeDescriptorPointer;
class ImplementationUseVolumeDescriptor;
class PartitionDescriptor;
class LogicalVolumeDescriptor;
class UnallocatedSpaceDescriptor;
class TerminatingDescriptor;
class LogicalVolumeIntegrityDescriptor;
class UnknownDescriptor;
class FileSetDescriptor;
class FileIdentifierDescriptor;
class AllocationExtentDescriptor;
class IndirectEntry;
class TerminalEntry;
class FileEntry;
class ExtendedAttributeHeaderDescriptor;
class UnallocatedSpaceEntry;
class SpaceBitmapDescriptor;
class PartitionIntegrityEntry;
class ExtendedFileEntry;

class DescriptorVisitor {
 public:
  DescriptorVisitor() = default;
  virtual ~DescriptorVisitor() = default;

  virtual void visit(const PrimaryVolumeDescriptor& descriptor) = 0;
  virtual void visit(const AnchorVolumeDescriptorPointer& descriptor) = 0;
  virtual void visit(const VolumeDescriptorPointer& descriptor) = 0;
  virtual void visit(const ImplementationUseVolumeDescriptor& descriptor) = 0;
  virtual void visit(const PartitionDescriptor& descriptor) = 0;
  virtual void visit(const LogicalVolumeDescriptor& descriptor) = 0;
  virtual void visit(const UnallocatedSpaceDescriptor& descriptor) = 0;
  virtual void visit(const TerminatingDescriptor& descriptor) = 0;
  virtual void visit(const LogicalVolumeIntegrityDescriptor& descriptor) = 0;
  virtual void visit(const UnknownDescriptor& descriptor) = 0;
  virtual void visit(const FileSetDescriptor& descriptor) = 0;
  virtual void visit(const FileIdentifierDescriptor& descriptor) = 0;
  virtual void visit(const AllocationExtentDescriptor& descriptor) = 0;
  virtual void visit(const IndirectEntry& descriptor) = 0;
  virtual void visit(const TerminalEntry& descriptor) = 0;
  virtual void visit(const FileEntry& descriptor) = 0;
  virtual void visit(const ExtendedAttributeHeaderDescriptor& descriptor) = 0;
  virtual void visit(const UnallocatedSpaceEntry& descriptor) = 0;
  virtual void visit(const SpaceBitmapDescriptor& descriptor) = 0;
  virtual void visit(const PartitionIntegrityEntry& descriptor) = 0;
  virtual void visit(const ExtendedFileEntry& descriptor) = 0;
};

class Descriptor {
 public:
  Descriptor() = delete;
  virtual ~Descriptor() = default;

  [[nodiscard]] virtual TagId tag_identifier() const noexcept = 0;

  virtual void accept(DescriptorVisitor& visitor) const = 0;

  [[nodiscard]] const DescriptorTag& tag() const noexcept { return tag_; }

 protected:
  explicit Descriptor(const DescriptorTag& tag) noexcept : tag_(tag) {}

 private:
  DescriptorTag tag_;
};

class PrimaryVolumeDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 1;

  explicit PrimaryVolumeDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t volume_descriptor_sequence_number = 0;
  std::uint32_t primary_volume_descriptor_number = 0;
  std::string volume_identifier;
  std::uint16_t volume_sequence_number = 0;
  std::uint16_t maximum_volume_sequence_number = 0;
  std::vector<std::byte> volume_set_identifier;
  EntityId application_id;
  Timestamp recording_time;
  EntityId implementation_id;
};

class AnchorVolumeDescriptorPointer final : public Descriptor {
 public:
  static constexpr TagId kTagId = 2;

  explicit AnchorVolumeDescriptorPointer(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  ExtentAd main_vds;
  ExtentAd reserve_vds;
};

class VolumeDescriptorPointer final : public Descriptor {
 public:
  static constexpr TagId kTagId = 3;

  explicit VolumeDescriptorPointer(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t volume_descriptor_sequence_number = 0;
  ExtentAd next_vds;
};

class ImplementationUseVolumeDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 4;

  explicit ImplementationUseVolumeDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t volume_descriptor_sequence_number = 0;
  EntityId implementation_id;
  std::string logical_volume_identifier;
  EntityId lv_info_implementation_id;
};

class PartitionDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 5;
  static constexpr std::size_t kPartitionContentsUseSize = 128;

  explicit PartitionDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t volume_descriptor_sequence_number = 0;
  std::uint16_t partition_flags = 0;
  std::uint16_t partition_number = 0;
  EntityId partition_contents;
  std::array<std::uint8_t, kPartitionContentsUseSize> partition_contents_use{};
  std::uint32_t access_type = 0;
  std::uint32_t starting_location = 0;
  std::uint32_t length = 0;
  std::uint32_t unallocated_space_table_length = 0;
  std::uint32_t unallocated_space_bitmap_length = 0;
  std::uint32_t unallocated_space_bitmap_position = 0;
  EntityId implementation_id;
};

class LogicalVolumeDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 6;

  // 規格に上限はないが、壊れた descriptor が数十万件を要求したときに
  // 確保だけで破綻しないようにする。BD の実ディスクで 2 を超えることはない。
  static constexpr std::uint32_t kMaxPartitionMaps = 64;

  explicit LogicalVolumeDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t volume_descriptor_sequence_number = 0;
  std::string logical_volume_identifier;
  std::uint32_t logical_block_size = 0;
  EntityId domain_id;
  LogicalBlockAddress file_set_location;
  std::uint32_t map_table_length = 0;
  std::uint32_t number_of_partition_maps = 0;
  EntityId implementation_id;
  ExtentAd integrity_sequence;
  std::vector<PartitionMapRecord> partition_maps;
};

class UnallocatedSpaceDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 7;

  // 理由は `LogicalVolumeDescriptor::kMaxPartitionMaps` と同じ。
  static constexpr std::uint32_t kMaxAllocationDescriptors = 8192;

  explicit UnallocatedSpaceDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t volume_descriptor_sequence_number = 0;
  std::uint32_t number_of_allocation_descriptors = 0;
  std::vector<ExtentAd> allocation_descriptors;
};

class TerminatingDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 8;

  explicit TerminatingDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }
};

class LogicalVolumeIntegrityDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 9;

  // 整合性種別。
  static constexpr std::uint32_t kIntegrityTypeOpen = 0;
  static constexpr std::uint32_t kIntegrityTypeClose = 1;

  // 理由は `LogicalVolumeDescriptor::kMaxPartitionMaps` と同じ。
  static constexpr std::uint32_t kMaxPartitions = 64;

  explicit LogicalVolumeIntegrityDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  Timestamp recording_time;
  std::uint32_t integrity_type = 0;
  ExtentAd next_integrity;
  std::uint64_t next_unique_id = 0;
  std::uint32_t number_of_partitions = 0;
  std::uint32_t length_of_implementation_use = 0;
  std::vector<std::uint32_t> free_space_table;
  std::vector<std::uint32_t> size_table;

  bool has_implementation_use = false;
  EntityId implementation_id;
  std::uint32_t file_count = 0;
  std::uint32_t directory_count = 0;
  std::uint16_t minimum_read_revision = 0;
  std::uint16_t minimum_write_revision = 0;
  std::uint16_t maximum_write_revision = 0;
};

struct IcbTag {
  std::uint32_t prior_recorded_number_of_direct_entries = 0;
  std::uint16_t strategy_type = 0;
  std::uint16_t strategy_parameter = 0;
  std::uint16_t maximum_number_of_entries = 0;
  std::uint8_t file_type = 0;
  LogicalBlockAddress parent_icb;
  std::uint16_t flags = 0;
};

class FileSetDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 256;

  explicit FileSetDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  Timestamp recording_time;
  std::uint32_t file_set_number = 0;
  std::uint32_t file_set_descriptor_number = 0;
  std::string logical_volume_identifier;
  std::string file_set_identifier;
  EntityId domain_id;
  LogicalBlockAddress root_directory_icb;
  LogicalBlockAddress system_stream_directory_icb;
};

class FileIdentifierDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 257;

  // File Characteristics のビット。
  static constexpr std::uint8_t kCharacteristicExistence = 0x01;
  static constexpr std::uint8_t kCharacteristicDirectory = 0x02;
  static constexpr std::uint8_t kCharacteristicDeleted = 0x04;
  static constexpr std::uint8_t kCharacteristicParent = 0x08;
  static constexpr std::uint8_t kCharacteristicMetadata = 0x10;

  explicit FileIdentifierDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  [[nodiscard]] bool is_deleted() const noexcept {
    return (file_characteristics & kCharacteristicDeleted) != 0;
  }
  [[nodiscard]] bool is_directory() const noexcept {
    return (file_characteristics & kCharacteristicDirectory) != 0;
  }
  [[nodiscard]] bool is_parent() const noexcept {
    return (file_characteristics & kCharacteristicParent) != 0;
  }

  std::uint16_t file_version_number = 0;
  std::uint8_t file_characteristics = 0;
  LogicalBlockAddress icb;
  std::uint32_t icb_unique_id = 0;
  std::string file_identifier;
};

class AllocationExtentDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 258;

  explicit AllocationExtentDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t previous_allocation_extent_location = 0;
  std::uint32_t length_of_allocation_descriptors = 0;
  std::vector<std::byte> allocation_descriptors;
};

class IndirectEntry final : public Descriptor {
 public:
  static constexpr TagId kTagId = 259;

  explicit IndirectEntry(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  IcbTag icb_tag;
  LogicalBlockAddress indirect_icb;
};

class TerminalEntry final : public Descriptor {
 public:
  static constexpr TagId kTagId = 260;

  explicit TerminalEntry(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  IcbTag icb_tag;
};

class FileEntry final : public Descriptor {
 public:
  static constexpr TagId kTagId = 261;

  explicit FileEntry(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  IcbTag icb_tag;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint32_t permissions = 0;
  std::uint16_t file_link_count = 0;
  std::uint8_t record_format = 0;
  std::uint8_t record_display_attributes = 0;
  std::uint32_t record_length = 0;
  std::uint64_t information_length = 0;
  std::uint64_t logical_blocks_recorded = 0;
  Timestamp access_time;
  Timestamp modification_time;
  Timestamp attribute_time;
  std::uint32_t checkpoint = 0;
  LogicalBlockAddress extended_attribute_icb;
  EntityId implementation_id;
  std::uint64_t unique_id = 0;
  std::uint32_t length_of_extended_attributes = 0;
  std::uint32_t length_of_allocation_descriptors = 0;
  std::vector<std::byte> extended_attributes;
  std::vector<std::byte> allocation_descriptors_or_embedded_data;
};

class ExtendedAttributeHeaderDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 262;

  explicit ExtendedAttributeHeaderDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t implementation_attributes_location = 0;
  std::uint32_t application_attributes_location = 0;
};

class UnallocatedSpaceEntry final : public Descriptor {
 public:
  static constexpr TagId kTagId = 263;

  // 理由は `UnallocatedSpaceDescriptor::kMaxAllocationDescriptors` と同じ。
  static constexpr std::uint32_t kMaxAllocationDescriptorsBytes = 1U << 20;

  explicit UnallocatedSpaceEntry(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  IcbTag icb_tag;
  std::uint32_t length_of_allocation_descriptors = 0;
  std::vector<std::byte> allocation_descriptors;
};

class SpaceBitmapDescriptor final : public Descriptor {
 public:
  static constexpr TagId kTagId = 264;

  // 理由は `UnallocatedSpaceDescriptor::kMaxAllocationDescriptors` と同じ。
  static constexpr std::uint32_t kMaxBitmapBytes = 8U * 1024U * 1024U;
  static constexpr std::size_t kHeaderSize = 24;

  explicit SpaceBitmapDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  std::uint32_t number_of_bits = 0;
  std::uint32_t number_of_bytes = 0;
  std::vector<std::byte> bitmap;
};

class PartitionIntegrityEntry final : public Descriptor {
 public:
  static constexpr TagId kTagId = 265;

  static constexpr std::uint8_t kIntegrityTypeDirty = 0;
  static constexpr std::uint8_t kIntegrityTypeClean = 1;

  explicit PartitionIntegrityEntry(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  IcbTag icb_tag;
  Timestamp recording_time;
  std::uint8_t integrity_type = 0;
  EntityId implementation_id;
};

class ExtendedFileEntry final : public Descriptor {
 public:
  static constexpr TagId kTagId = 266;

  explicit ExtendedFileEntry(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return kTagId; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }

  IcbTag icb_tag;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint32_t permissions = 0;
  std::uint16_t file_link_count = 0;
  std::uint8_t record_format = 0;
  std::uint8_t record_display_attributes = 0;
  std::uint32_t record_length = 0;
  std::uint64_t information_length = 0;
  std::uint64_t object_size = 0;
  std::uint64_t logical_blocks_recorded = 0;
  Timestamp access_time;
  Timestamp modification_time;
  Timestamp creation_time;
  Timestamp attribute_time;
  std::uint32_t checkpoint = 0;
  LogicalBlockAddress extended_attribute_icb;
  LogicalBlockAddress stream_directory_icb;
  EntityId implementation_id;
  std::uint64_t unique_id = 0;
  std::uint32_t length_of_extended_attributes = 0;
  std::uint32_t length_of_allocation_descriptors = 0;
  std::vector<std::byte> extended_attributes;
  std::vector<std::byte> allocation_descriptors_or_embedded_data;
};

class UnknownDescriptor final : public Descriptor {
 public:
  explicit UnknownDescriptor(const DescriptorTag& tag) noexcept : Descriptor(tag) {}

  [[nodiscard]] TagId tag_identifier() const noexcept override { return tag().identifier; }
  void accept(DescriptorVisitor& visitor) const override { visitor.visit(*this); }
};

inline constexpr std::size_t kDescriptorTagSize = 16;
inline constexpr std::string_view kMetadataPartitionIdentifier = "*UDF Metadata Partition";

[[nodiscard]] std::uint8_t compute_tag_checksum(
    std::span<const std::byte, kDescriptorTagSize> tag) noexcept;

class DescriptorFactory {
 public:
  [[nodiscard]] static Result<std::unique_ptr<Descriptor>> parse(std::span<const std::byte> raw,
                                                                 Lba expected_lba);

  [[nodiscard]] static std::optional<std::uint64_t> recover_record_length(
      std::span<const std::byte> raw, Lba expected_lba);

 private:
  [[nodiscard]] static Result<DescriptorTag> verify_tag(std::span<const std::byte> raw,
                                                        Lba expected_lba);
};

}  // namespace rurifs

#endif  // RURIFS_UDF_DESCRIPTOR_HPP
