#include "blurayfs/udf/extended_attribute_reader.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <utility>
#include <vector>

#include "blurayfs/udf/icb_reader.hpp"

namespace blurayfs {

namespace {

constexpr std::string_view kDescriptorLabel = "ExtendedAttributeIcb";

// 失敗の記録に要る文脈。`read_spaces()` の 1 回の呼び出しの間、値が変わらない。
struct FailureContext {
  ParseFailureLog& failures;
  Logger& logger;
  LogicalBlockAddress location;
  std::string_view path;
};

void report(const FailureContext& context, ErrorCode code, FailureAction action,
            std::string_view detail) {
  const std::string_view path = context.path;
  context.failures.record(
      ParseFailure{.location = context.location,
                   .descriptor = kDescriptorLabel,
                   .error = code,
                   .action = action,
                   .path = path.empty() ? std::nullopt : std::make_optional(std::string(path)),
                   .detail = std::string(detail)});
  if (!context.logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "extended attribute space: path=";
  message += path.empty() ? "(unknown)" : std::string(path);
  message += " reason=";
  message += detail;
  context.logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

bool append_extent(const FileExtent& extent, std::size_t wanted, const FailureContext& context,
                   MetadataPrefetcher& prefetcher, PartitionMapper& partitions,
                   std::vector<std::byte>& space) {
  const Result<Lba> extent_physical = partitions.to_physical(extent.location);
  const Lba* extent_lba = extent_physical.value_or_null();
  if (extent_lba == nullptr) {
    report(context, extent_physical.error_if_failed()->code, FailureAction::kTruncated,
           "cannot resolve an extended attribute extent to a physical block");
    return false;
  }
  const std::uint64_t block_count = (extent.length + kLogicalBlockSize - 1) / kLogicalBlockSize;
  const std::array<PhysicalExtent, 1> single{
      PhysicalExtent{.start_lba = *extent_lba, .block_count = block_count}};
  const std::vector<Chunk> chunks = prefetcher.plan(single);
  Result<ChunkStore> store = prefetcher.load(chunks);
  const ChunkStore* store_ptr = store.value_or_null();
  if (store_ptr == nullptr) {
    report(context, store.error_if_failed()->code, FailureAction::kTruncated,
           "failed to read an extended attribute extent");
    return false;
  }
  const std::span<const std::byte> bytes = store_ptr->bytes(*extent_lba, block_count);
  if (bytes.empty()) {
    report(context, ErrorCode::kCorruptExtentList, FailureAction::kTruncated,
           "an extended attribute extent is not recorded");
    return false;
  }
  const std::size_t usable =
      std::min({bytes.size(), static_cast<std::size_t>(extent.length), wanted - space.size()});
  space.insert(space.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(usable));
  return true;
}

}  // namespace

ExtendedAttributeReader::ExtendedAttributeReader(MetadataPrefetcher& prefetcher,
                                                 PartitionMapper& partitions,
                                                 AllocationDescriptorReader& reader,
                                                 Logger& logger) noexcept
    : prefetcher_(prefetcher), partitions_(partitions), reader_(reader), logger_(logger) {}

ExtendedAttributeSpaces ExtendedAttributeReader::read_spaces(std::span<const std::byte> embedded,
                                                             const LogicalBlockAddress& ea_icb,
                                                             ParseFailureLog& failures,
                                                             std::string_view path) {
  const FailureContext context{
      .failures = failures, .logger = logger_, .location = ea_icb, .path = path};

  ExtendedAttributeSpaces spaces;
  const std::size_t embedded_size = std::min(embedded.size(), kMaxExtendedAttributeBytes);
  if (embedded_size < embedded.size()) {
    report(context, ErrorCode::kTruncatedDescriptor, FailureAction::kTruncated,
           "embedded extended attribute space exceeds the per-file limit");
  }
  spaces.embedded.assign(embedded.begin(),
                         embedded.begin() + static_cast<std::ptrdiff_t>(embedded_size));

  if (ea_icb.logical_block_number == 0 && ea_icb.partition_reference_number == 0) {
    return spaces;
  }
  const std::size_t budget = kMaxExtendedAttributeBytes - embedded_size;
  if (budget == 0) {
    report(context, ErrorCode::kTruncatedDescriptor, FailureAction::kTruncated,
           "no budget left for the extended attribute ICB space");
    return spaces;
  }
  spaces.icb = read_icb_space(ea_icb, budget, failures, path);
  return spaces;
}

std::vector<std::byte> ExtendedAttributeReader::read_icb_space(const LogicalBlockAddress& ea_icb,
                                                               std::size_t budget,
                                                               ParseFailureLog& failures,
                                                               std::string_view path) {
  const FailureContext context{
      .failures = failures, .logger = logger_, .location = ea_icb, .path = path};

  const Result<Lba> physical = partitions_.to_physical(ea_icb);
  const Lba* physical_lba = physical.value_or_null();
  if (physical_lba == nullptr) {
    report(context, physical.error_if_failed()->code, FailureAction::kSkipped,
           "cannot resolve the extended attribute ICB to a physical block");
    return {};
  }

  Result<std::unique_ptr<Descriptor>> parsed =
      read_icb_descriptor(*physical_lba, ea_icb.logical_block_number, prefetcher_);
  std::unique_ptr<Descriptor>* holder = parsed.value_or_null();
  if (holder == nullptr) {
    report(context, parsed.error_if_failed()->code, FailureAction::kSkipped,
           "failed to read or parse the extended attribute ICB");
    return {};
  }
  const std::unique_ptr<Descriptor> storage = std::move(*holder);

  const std::optional<CommonIcbFields> fields = icb_fields_of(*storage);
  if (!fields.has_value()) {
    report(context, ErrorCode::kUnknownDescriptor, FailureAction::kSkipped,
           "extended attribute ICB is not a File Entry or Extended File Entry");
    return {};
  }

  const std::size_t wanted =
      std::min<std::size_t>(budget, static_cast<std::size_t>(std::min<std::uint64_t>(
                                        fields->information_length, kMaxExtendedAttributeBytes)));
  if (fields->information_length > wanted) {
    report(context, ErrorCode::kTruncatedDescriptor, FailureAction::kTruncated,
           "extended attribute ICB space exceeds the per-file limit");
  }

  if ((fields->icb_tag->flags & 0x7U) == 3) {
    // immediate allocation。Extended Attributes Space が File Entry の中に収まっている。
    const std::span<const std::byte> data = fields->allocation_descriptors;
    const std::size_t usable = std::min(wanted, data.size());
    return {data.begin(), data.begin() + static_cast<std::ptrdiff_t>(usable)};
  }

  const IcbEntry entry{.partition_reference_number = ea_icb.partition_reference_number,
                       .icb_flags = fields->icb_tag->flags,
                       .information_length = fields->information_length,
                       .allocation_descriptors_or_embedded_data = fields->allocation_descriptors};
  const AllocationDescriptorReader::Resolved resolved = reader_.resolve(entry, failures, path);

  std::vector<std::byte> space;
  for (const FileExtent& extent : resolved.extents) {
    if (space.size() >= wanted) {
      break;
    }
    if (extent.kind != ExtentKind::kRecorded) {
      // 未記録・未割当の範囲に Extended Attribute は無い。穴として読み飛ばす。
      continue;
    }
    if (!append_extent(extent, wanted, context, prefetcher_, partitions_, space)) {
      break;
    }
  }
  return space;
}

}  // namespace blurayfs
