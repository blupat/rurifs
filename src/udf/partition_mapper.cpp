#include "rurifs/udf/partition_mapper.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rurifs/common/parse_failure.hpp"
#include "rurifs/udf/allocation_descriptor_reader.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"

namespace rurifs {

// --- MetadataPartition -----------------------------------------------------

MetadataPartition::MetadataPartition(std::vector<PhysicalRun> runs) noexcept
    : runs_(std::move(runs)) {}

Result<Lba> MetadataPartition::to_physical(std::uint32_t logical_block_number) const {
  const auto byte_offset = static_cast<std::uint64_t>(logical_block_number) * kLogicalBlockSize;

  for (const PhysicalRun& run : runs_) {
    if (byte_offset < run.file_offset || byte_offset >= run.file_offset + run.length) {
      continue;
    }
    if (run.kind != ExtentKind::kRecorded) {
      return Error{.code = ErrorCode::kCorruptExtentList,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "metadata partition block is not recorded"};
    }
    const std::uint64_t offset_within_run = byte_offset - run.file_offset;
    const std::uint64_t block_within_run = offset_within_run / kLogicalBlockSize;
    return run.physical_start + block_within_run;
  }
  return Error{.code = ErrorCode::kCorruptExtentList,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "logical block number exceeds metadata partition extent list"};
}

std::vector<PhysicalExtent> MetadataPartition::recorded_extents() const {
  std::vector<PhysicalExtent> extents;
  for (const PhysicalRun& run : runs_) {
    if (run.kind != ExtentKind::kRecorded) {
      continue;
    }
    extents.push_back(
        PhysicalExtent{.start_lba = run.physical_start,
                       .block_count = (run.length + kLogicalBlockSize - 1) / kLogicalBlockSize});
  }
  return extents;
}

PartitionMapper::PartitionMapper(std::vector<PartitionEntry> partitions) noexcept
    : partitions_(std::move(partitions)) {}

const PartitionEntry* PartitionMapper::find(PartitionRef reference_number) const noexcept {
  const auto found =
      std::ranges::find(partitions_, reference_number, &PartitionEntry::reference_number);
  if (found == partitions_.end()) {
    return nullptr;
  }
  return &(*found);
}

void PartitionMapper::set_reference_filter(ReferenceFilter* filter) noexcept { filter_ = filter; }

void PartitionMapper::mark_referenced(const LogicalBlockAddress& first,
                                      std::uint32_t block_count) const {
  if (filter_ != nullptr) {
    filter_->mark(first, block_count);
  }
}

Result<Lba> PartitionMapper::resolve_physical(const LogicalBlockAddress& addr) const {
  const PartitionEntry* entry = find(addr.partition_reference_number);
  if (entry == nullptr) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "unknown partition reference number"};
  }
  if (entry->kind != PartitionMapKind::kPhysical) {
    return Error{.code = ErrorCode::kUnsupportedFormat,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "expected a physical partition"};
  }
  if (addr.logical_block_number >= entry->length_blocks) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "logical block number exceeds partition length"};
  }
  mark_referenced(addr, 1);
  return entry->starting_location + addr.logical_block_number;
}

Result<Lba> PartitionMapper::to_physical(const LogicalBlockAddress& addr) const {
  const PartitionEntry* entry = find(addr.partition_reference_number);
  if (entry == nullptr) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "unknown partition reference number"};
  }

  switch (entry->kind) {
    case PartitionMapKind::kPhysical:
      return resolve_physical(addr);
    case PartitionMapKind::kMetadata:
      if (!metadata_partition_.has_value()) {
        return Error{.code = ErrorCode::kUnsupportedFormat,
                     .sense = std::nullopt,
                     .lba = std::nullopt,
                     .detail = "metadata partition is not resolved yet"};
      }
      mark_referenced(addr, 1);
      return metadata_partition_->to_physical(addr.logical_block_number);
    case PartitionMapKind::kSparable:
    case PartitionMapKind::kVirtual:
    case PartitionMapKind::kUnsupported:
      return Error{.code = ErrorCode::kUnsupportedFormat,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "unsupported partition map kind"};
  }
  return Error{.code = ErrorCode::kUnsupportedFormat,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "unrecognized partition map kind"};
}

Result<std::vector<PhysicalExtent>> PartitionMapper::physical_extents(
    const LogicalBlockAddress& addr, std::uint64_t block_count) const {
  std::vector<PhysicalExtent> extents;
  LogicalBlockAddress block = addr;
  for (std::uint64_t index = 0; index < block_count; ++index) {
    block.logical_block_number = addr.logical_block_number + static_cast<std::uint32_t>(index);
    const Result<Lba> physical = to_physical(block);
    const Lba* lba = physical.value_or_null();
    if (lba == nullptr) {
      return *physical.error_if_failed();
    }
    if (extents.empty() || extents.back().start_lba + extents.back().block_count != *lba) {
      extents.push_back(PhysicalExtent{.start_lba = *lba, .block_count = 0});
    }
    ++extents.back().block_count;
  }
  return extents;
}

std::span<const PartitionEntry> PartitionMapper::entries() const noexcept { return partitions_; }

std::vector<PhysicalExtent> PartitionMapper::metadata_extents() const {
  if (!metadata_partition_.has_value()) {
    return {};
  }
  return metadata_partition_->recorded_extents();
}

const MetadataPartitionMapPayload* PartitionMapper::metadata_payload() const noexcept {
  const auto metadata_entry =
      std::ranges::find(partitions_, PartitionMapKind::kMetadata, &PartitionEntry::kind);
  if (metadata_entry == partitions_.end()) {
    return nullptr;
  }
  const std::optional<MetadataPartitionMapPayload>& payload = metadata_entry->metadata_payload;
  if (!payload.has_value()) {
    return nullptr;
  }
  return &*payload;
}

std::optional<PartitionRef> PartitionMapper::metadata_base_partition() const noexcept {
  const MetadataPartitionMapPayload* payload = metadata_payload();
  if (payload == nullptr) {
    return std::nullopt;
  }
  return payload->metadata_file_icb.partition_reference_number;
}

std::optional<PartitionRef> PartitionMapper::metadata_read_only_partition() const noexcept {
  const MetadataPartitionMapPayload* payload = metadata_payload();
  if (payload == nullptr) {
    return std::nullopt;
  }
  return payload->read_only_partition;
}

namespace {

constexpr std::string_view kMetadataFilePath = "$metadata_file";
constexpr std::string_view kMetadataMirrorFilePath = "$metadata_mirror_file";

Result<IcbEntry> read_metadata_file_icb(const LogicalBlockAddress& icb_addr,
                                        const PartitionMapper& mapper,
                                        MetadataPrefetcher& prefetcher,
                                        std::unique_ptr<Descriptor>& storage) {
  const Result<Lba> physical = mapper.resolve_physical(icb_addr);
  const Lba* physical_lba = physical.value_or_null();
  if (physical_lba == nullptr) {
    return *physical.error_if_failed();
  }

  const std::array<PhysicalExtent, 1> extents{
      PhysicalExtent{.start_lba = *physical_lba, .block_count = 1}};
  const std::vector<Chunk> chunks = prefetcher.plan(extents);
  Result<ChunkStore> store = prefetcher.load(chunks);
  const ChunkStore* store_ptr = store.value_or_null();
  if (store_ptr == nullptr) {
    return *store.error_if_failed();
  }
  const std::span<const std::byte> block_bytes = store_ptr->bytes(*physical_lba, 1);
  if (block_bytes.empty()) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = *physical_lba,
                 .detail = "metadata file ICB location is not recorded"};
  }

  Result<std::unique_ptr<Descriptor>> parsed =
      DescriptorFactory::parse(block_bytes, icb_addr.logical_block_number);
  std::unique_ptr<Descriptor>* holder = parsed.value_or_null();
  if (holder == nullptr) {
    return *parsed.error_if_failed();
  }
  storage = std::move(*holder);

  if (auto* file_entry = dynamic_cast<FileEntry*>(storage.get()); file_entry != nullptr) {
    return IcbEntry{.partition_reference_number = icb_addr.partition_reference_number,
                    .icb_flags = file_entry->icb_tag.flags,
                    .information_length = file_entry->information_length,
                    .allocation_descriptors_or_embedded_data =
                        file_entry->allocation_descriptors_or_embedded_data};
  }
  if (auto* extended = dynamic_cast<ExtendedFileEntry*>(storage.get()); extended != nullptr) {
    return IcbEntry{.partition_reference_number = icb_addr.partition_reference_number,
                    .icb_flags = extended->icb_tag.flags,
                    .information_length = extended->information_length,
                    .allocation_descriptors_or_embedded_data =
                        extended->allocation_descriptors_or_embedded_data};
  }
  return Error{.code = ErrorCode::kUnknownDescriptor,
               .sense = std::nullopt,
               .lba = *physical_lba,
               .detail = "expected a File Entry or Extended File Entry for the metadata file"};
}

Result<std::vector<MetadataPartition::PhysicalRun>> resolve_partition_file_runs(
    const LogicalBlockAddress& icb_addr, const PartitionMapper& mapper,
    MetadataPrefetcher& prefetcher, AllocationDescriptorReader& reader, ParseFailureLog& failures,
    std::string_view path) {
  std::unique_ptr<Descriptor> storage;
  Result<IcbEntry> icb = read_metadata_file_icb(icb_addr, mapper, prefetcher, storage);
  const IcbEntry* icb_ptr = icb.value_or_null();
  if (icb_ptr == nullptr) {
    return *icb.error_if_failed();
  }
  const AllocationDescriptorReader::Resolved resolved = reader.resolve(*icb_ptr, failures, path);

  std::vector<MetadataPartition::PhysicalRun> runs;
  runs.reserve(resolved.extents.size());
  for (const FileExtent& extent : resolved.extents) {
    const Result<Lba> physical = mapper.resolve_physical(extent.location);
    const Lba* physical_lba = physical.value_or_null();
    if (physical_lba == nullptr) {
      return *physical.error_if_failed();
    }
    runs.push_back(MetadataPartition::PhysicalRun{.file_offset = extent.file_offset,
                                                  .length = extent.length,
                                                  .physical_start = *physical_lba,
                                                  .kind = extent.kind});
  }
  return runs;
}

}  // namespace

Result<void> PartitionMapper::resolve_metadata(MetadataPrefetcher& prefetcher,
                                               AllocationDescriptorReader& reader,
                                               ParseFailureLog& failures, Logger& logger) {
  const auto metadata_entry =
      std::ranges::find(partitions_, PartitionMapKind::kMetadata, &PartitionEntry::kind);
  if (metadata_entry == partitions_.end()) {
    return {};  // このボリュームは Metadata Partition を使わない。
  }
  if (!metadata_entry->metadata_payload.has_value()) {
    return Error{.code = ErrorCode::kUnsupportedFormat,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "metadata partition map has no resolved payload"};
  }
  const MetadataPartitionMapPayload& payload = *metadata_entry->metadata_payload;

  Result<std::vector<MetadataPartition::PhysicalRun>> metadata_runs_result =
      resolve_partition_file_runs(payload.metadata_file_icb, *this, prefetcher, reader, failures,
                                  kMetadataFilePath);
  if (auto* metadata_runs = metadata_runs_result.value_or_null(); metadata_runs != nullptr) {
    metadata_partition_.emplace(std::move(*metadata_runs));
    return {};
  }

  const Error metadata_error = *metadata_runs_result.error_if_failed();

  Result<std::vector<MetadataPartition::PhysicalRun>> mirror_runs_result =
      resolve_partition_file_runs(payload.metadata_mirror_file_icb, *this, prefetcher, reader,
                                  failures, kMetadataMirrorFilePath);
  auto* mirror_runs = mirror_runs_result.value_or_null();
  if (mirror_runs == nullptr) {
    return metadata_error;  // 両方失敗。Metadata File 側の元エラーを報告する。
  }

  std::string detail = "metadata file is unreadable (" + metadata_error.detail +
                       "); falling back to the metadata mirror file";
  if (logger.enabled(LogLevel::kWarn)) {
    logger.log(LogLevel::kWarn, std::source_location::current(), detail);
  }
  failures.record(ParseFailure{.location = payload.metadata_file_icb,
                               .descriptor = kMetadataFilePath,
                               .error = metadata_error.code,
                               .action = FailureAction::kContinued,
                               .path = std::string(kMetadataFilePath),
                               .detail = std::move(detail)});
  metadata_partition_.emplace(std::move(*mirror_runs));
  is_using_mirror_ = true;
  return {};
}

bool PartitionMapper::is_using_mirror() const noexcept { return is_using_mirror_; }

Result<std::vector<MetadataPartition::PhysicalRun>> PartitionMapper::resolve_file_runs(
    const LogicalBlockAddress& icb_addr, MetadataPrefetcher& prefetcher,
    AllocationDescriptorReader& reader, ParseFailureLog& failures, std::string_view path) const {
  return resolve_partition_file_runs(icb_addr, *this, prefetcher, reader, failures, path);
}

}  // namespace rurifs
