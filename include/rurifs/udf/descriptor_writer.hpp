#ifndef RURIFS_UDF_DESCRIPTOR_WRITER_HPP
#define RURIFS_UDF_DESCRIPTOR_WRITER_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/descriptor.hpp"

namespace rurifs {

enum class VolumeStructureId : std::uint8_t { kBea01, kNsr03, kTea01 };

class DescriptorWriter {
 public:
  [[nodiscard]] static std::vector<std::byte> write_volume_structure(VolumeStructureId identifier);
  [[nodiscard]] static Result<std::vector<std::byte>> write(
      const PrimaryVolumeDescriptor& descriptor);
  [[nodiscard]] static std::vector<std::byte> write(
      const AnchorVolumeDescriptorPointer& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(
      const ImplementationUseVolumeDescriptor& descriptor);
  [[nodiscard]] static std::vector<std::byte> write(const PartitionDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(
      const LogicalVolumeDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(
      const UnallocatedSpaceDescriptor& descriptor);
  [[nodiscard]] static std::vector<std::byte> write(const TerminatingDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(
      const LogicalVolumeIntegrityDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const FileSetDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(
      const FileIdentifierDescriptor& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const FileEntry& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(const ExtendedFileEntry& descriptor);
  [[nodiscard]] static std::vector<std::byte> write_attribute_icb(
      const ExtendedFileEntry& descriptor);
  [[nodiscard]] static Result<std::vector<std::byte>> write(
      const SpaceBitmapDescriptor& descriptor);
  [[nodiscard]] static std::vector<std::byte> write_short_ad(std::uint32_t extent_length,
                                                             std::uint32_t extent_position);
  [[nodiscard]] static std::vector<std::byte> write_long_ad(std::uint32_t extent_length,
                                                            const LogicalBlockAddress& location);
};

}  // namespace rurifs

#endif  // RURIFS_UDF_DESCRIPTOR_WRITER_HPP
