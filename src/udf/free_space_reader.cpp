#include "rurifs/udf/free_space_reader.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/udf/descriptor.hpp"

namespace rurifs {

namespace {

constexpr std::string_view kSpaceBitmap = "SpaceBitmap";
constexpr std::string_view kMetadataBitmap = "MetadataBitmap";
constexpr std::string_view kMetadataFile = "MetadataFile";
constexpr std::string_view kMetadataFilePath = "$metadata_file";
constexpr std::string_view kMetadataMirrorFilePath = "$metadata_mirror_file";
constexpr std::size_t kDiscardedFailureCapacity = 1;
constexpr std::string_view kMetadataBitmapFilePath = "$metadata_bitmap_file";
constexpr std::uint64_t kBitsPerByte = 8;
constexpr std::uint32_t kAccessTypePseudoOverwritable = 0;

void record(ParseFailureLog& failures, const LogicalBlockAddress& location,
            std::string_view descriptor, const Error& error) {
  failures.record(ParseFailure{.location = location,
                               .descriptor = descriptor,
                               .error = error.code,
                               .action = FailureAction::kContinued,
                               .path = std::nullopt,
                               .detail = error.detail});
}

[[nodiscard]] std::uint64_t blocks_of(std::uint64_t bytes) noexcept {
  return (bytes + kLogicalBlockSize - 1) / kLogicalBlockSize;
}

// Space Bitmap Descriptor が block_count 個のビットを持つのに要るブロック数
[[nodiscard]] std::uint64_t descriptor_blocks(std::uint64_t block_count) noexcept {
  return blocks_of(SpaceBitmapDescriptor::kHeaderSize +
                   ((block_count + kBitsPerByte - 1) / kBitsPerByte));
}

[[nodiscard]] std::uint32_t file_blocks(
    std::span<const MetadataPartition::PhysicalRun> runs) noexcept {
  std::uint64_t blocks = 0;
  for (const MetadataPartition::PhysicalRun& run : runs) {
    blocks = std::max(blocks, blocks_of(run.file_offset + run.length));
  }
  return static_cast<std::uint32_t>(blocks);
}

}  // namespace

FreeSpaceReader::FreeSpaceReader(MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                                 AllocationDescriptorReader& reader) noexcept
    : prefetcher_(prefetcher), partitions_(partitions), reader_(reader) {}

std::optional<FreeSpace> FreeSpaceReader::read(ParseFailureLog& failures) {
  const std::span<const PartitionEntry> entries = partitions_.entries();
  const auto metadata =
      std::ranges::find(entries, PartitionMapKind::kMetadata, &PartitionEntry::kind);
  if (metadata == entries.end()) {
    return std::nullopt;
  }
  const std::optional<MetadataPartitionMapPayload>& recorded_payload = metadata->metadata_payload;
  if (!recorded_payload.has_value()) {
    return std::nullopt;
  }
  const MetadataPartitionMapPayload& payload = *recorded_payload;
  const auto physical =
      std::ranges::find(entries, payload.metadata_file_icb.partition_reference_number,
                        &PartitionEntry::reference_number);
  if (physical == entries.end()) {
    return std::nullopt;
  }
  if (physical->access_type == kAccessTypePseudoOverwritable) {
    return read_write_once(*physical, payload, failures);
  }
  if (!physical->has_unallocated_space_bitmap || !payload.metadata_bitmap_file_icb.has_value()) {
    return std::nullopt;
  }

  std::optional<FreeSpaceMap> physical_space = read_physical(*physical, failures);
  if (!physical_space.has_value()) {
    return std::nullopt;
  }
  std::optional<MetadataSpace> metadata_space =
      read_metadata(*physical, payload, *payload.metadata_bitmap_file_icb, failures);
  if (!metadata_space.has_value()) {
    return std::nullopt;
  }
  return FreeSpace{
      .physical = std::move(*physical_space),
      .metadata = std::move(metadata_space->map),
      .metadata_alignment_blocks = payload.alignment_unit_size,
      .metadata_bitmap_lba = metadata_space->bitmap.start_lba,
      .metadata_bitmap_blocks = static_cast<std::uint32_t>(metadata_space->bitmap.block_count),
      .metadata_source = metadata_space->source,
      .should_rebuild_metadata_copy = metadata_space->is_copy_stale};
}

std::optional<FreeSpace> FreeSpaceReader::read_write_once(
    const PartitionEntry& physical, const MetadataPartitionMapPayload& payload,
    ParseFailureLog& failures) {
  const bool is_using_mirror = partitions_.is_using_mirror();
  const LogicalBlockAddress& source_icb =
      is_using_mirror ? payload.metadata_mirror_file_icb : payload.metadata_file_icb;
  const LogicalBlockAddress& copy_icb =
      is_using_mirror ? payload.metadata_file_icb : payload.metadata_mirror_file_icb;
  const Result<std::vector<MetadataPartition::PhysicalRun>> file_runs =
      partitions_.resolve_file_runs(source_icb, prefetcher_, reader_, failures,
                                    is_using_mirror ? kMetadataMirrorFilePath : kMetadataFilePath);
  const std::vector<MetadataPartition::PhysicalRun>* file = file_runs.value_or_null();
  if (file == nullptr) {
    record(failures, source_icb, kMetadataFile, *file_runs.error_if_failed());
    return std::nullopt;
  }
  FreeSpace space = write_once_free_space_of(*file, physical.starting_location,
                                             static_cast<std::uint32_t>(physical.length_blocks));
  space.metadata_source = is_using_mirror ? MetadataEntry::kMirror : MetadataEntry::kMetadataFile;
  space.should_rebuild_metadata_copy = is_copy_stale(copy_icb, *file);
  return space;
}

std::optional<FreeSpaceMap> FreeSpaceReader::read_physical(const PartitionEntry& entry,
                                                           ParseFailureLog& failures) {
  const LogicalBlockAddress location{.logical_block_number = entry.unallocated_space_bitmap_block,
                                     .partition_reference_number = entry.reference_number};
  const Result<Lba> start = partitions_.resolve_physical(location);
  const Lba* start_lba = start.value_or_null();
  if (start_lba == nullptr) {
    record(failures, location, kSpaceBitmap, *start.error_if_failed());
    return std::nullopt;
  }
  const auto block_count = static_cast<std::uint32_t>(entry.length_blocks);
  const std::array<PhysicalExtent, 1> extents{
      PhysicalExtent{.start_lba = *start_lba, .block_count = descriptor_blocks(block_count)}};
  Result<std::vector<std::byte>> bitmap =
      read_bitmap(extents, entry.unallocated_space_bitmap_block, block_count);
  std::vector<std::byte>* bits = bitmap.value_or_null();
  if (bits == nullptr) {
    record(failures, location, kSpaceBitmap, *bitmap.error_if_failed());
    return std::nullopt;
  }
  return FreeSpaceMap(
      *bits, block_count,
      {FreeSpaceSpan{
          .first_block = 0, .block_count = block_count, .first_lba = entry.starting_location}});
}

std::optional<FreeSpaceReader::MetadataSpace> FreeSpaceReader::read_metadata(
    const PartitionEntry& physical, const MetadataPartitionMapPayload& payload,
    const LogicalBlockAddress& bitmap_icb, ParseFailureLog& failures) {
  const bool is_using_mirror = partitions_.is_using_mirror();
  const LogicalBlockAddress& source_icb =
      is_using_mirror ? payload.metadata_mirror_file_icb : payload.metadata_file_icb;
  const LogicalBlockAddress& copy_icb =
      is_using_mirror ? payload.metadata_file_icb : payload.metadata_mirror_file_icb;
  Result<std::vector<MetadataPartition::PhysicalRun>> file_runs =
      partitions_.resolve_file_runs(source_icb, prefetcher_, reader_, failures,
                                    is_using_mirror ? kMetadataMirrorFilePath : kMetadataFilePath);
  const std::vector<MetadataPartition::PhysicalRun>* file = file_runs.value_or_null();
  if (file == nullptr) {
    record(failures, bitmap_icb, kMetadataBitmap, *file_runs.error_if_failed());
    return std::nullopt;
  }
  Result<std::vector<MetadataPartition::PhysicalRun>> bitmap_runs = partitions_.resolve_file_runs(
      bitmap_icb, prefetcher_, reader_, failures, kMetadataBitmapFilePath);
  std::vector<MetadataPartition::PhysicalRun>* bitmap_file = bitmap_runs.value_or_null();
  if (bitmap_file == nullptr) {
    record(failures, bitmap_icb, kMetadataBitmap, *bitmap_runs.error_if_failed());
    return std::nullopt;
  }
  const std::vector<PhysicalExtent> extents =
      MetadataPartition(std::move(*bitmap_file)).recorded_extents();
  if (extents.empty()) {
    record(failures, bitmap_icb, kMetadataBitmap,
           Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the metadata bitmap file has no recorded extent"});
    return std::nullopt;
  }

  const std::uint32_t block_count = file_blocks(*file);
  const auto tag_location =
      static_cast<std::uint32_t>(extents.front().start_lba - physical.starting_location);
  Result<std::vector<std::byte>> bitmap = read_bitmap(extents, tag_location, block_count);
  std::vector<std::byte>* bits = bitmap.value_or_null();
  if (bits == nullptr) {
    record(failures, bitmap_icb, kMetadataBitmap, *bitmap.error_if_failed());
    return std::nullopt;
  }
  return MetadataSpace{
      .map = FreeSpaceMap(*bits, block_count, spans_of(*file)),
      .bitmap = extents.front(),
      .source = is_using_mirror ? MetadataEntry::kMirror : MetadataEntry::kMetadataFile,
      .is_copy_stale = is_copy_stale(copy_icb, *file)};
}

bool FreeSpaceReader::is_copy_stale(const LogicalBlockAddress& copy_icb,
                                    std::span<const MetadataPartition::PhysicalRun> source) {
  ParseFailureLog discarded(kDiscardedFailureCapacity);
  const Result<std::vector<MetadataPartition::PhysicalRun>> copy =
      partitions_.resolve_file_runs(copy_icb, prefetcher_, reader_, discarded, "");
  const std::vector<MetadataPartition::PhysicalRun>* runs = copy.value_or_null();
  if (runs == nullptr) {
    return true;
  }
  return !std::ranges::equal(*runs, source);
}

Result<std::vector<std::byte>> FreeSpaceReader::read_bitmap(std::span<const PhysicalExtent> extents,
                                                            std::uint32_t tag_location,
                                                            std::uint32_t block_count) {
  const std::vector<Chunk> chunks = prefetcher_.plan(extents);
  Result<ChunkStore> store = prefetcher_.load(chunks);
  const ChunkStore* loaded = store.value_or_null();
  if (loaded == nullptr) {
    return *store.error_if_failed();
  }
  std::vector<std::byte> raw;
  for (const PhysicalExtent& extent : extents) {
    for (std::uint64_t index = 0; index < extent.block_count; ++index) {
      const std::span<const std::byte> block = loaded->bytes(extent.start_lba + index, 1);
      if (block.empty()) {
        return Error{.code = ErrorCode::kCorruptExtentList,
                     .sense = std::nullopt,
                     .lba = extent.start_lba + index,
                     .detail = "the space bitmap is not recorded"};
      }
      raw.insert(raw.end(), block.begin(), block.end());
    }
  }

  Result<std::unique_ptr<Descriptor>> parsed = DescriptorFactory::parse(raw, tag_location);
  std::unique_ptr<Descriptor>* descriptor = parsed.value_or_null();
  if (descriptor == nullptr) {
    return *parsed.error_if_failed();
  }
  auto* bitmap = dynamic_cast<SpaceBitmapDescriptor*>(descriptor->get());
  if (bitmap == nullptr) {
    return Error{.code = ErrorCode::kUnknownDescriptor,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "expected a Space Bitmap Descriptor"};
  }
  if (bitmap->number_of_bits < block_count) {
    return Error{.code = ErrorCode::kTruncatedDescriptor,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the space bitmap has fewer bits than the partition has blocks"};
  }
  return std::move(bitmap->bitmap);
}

}  // namespace rurifs
