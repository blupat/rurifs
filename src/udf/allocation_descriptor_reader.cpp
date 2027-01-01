#include "rurifs/udf/allocation_descriptor_reader.hpp"

#include <array>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "rurifs/udf/descriptor.hpp"

namespace rurifs {

namespace {

constexpr std::string_view kDescriptorLabel = "AllocationDescriptorReader";

constexpr std::size_t kShortAdSize = 8;
constexpr std::size_t kLongAdSize = 16;

// Allocation Descriptor の上位 2 bit が示す種別のうち、次の descriptor 列への継続を表す値。
constexpr std::uint8_t kContinuationType = 3;

// AED を格納するエクステントの長さの上限 (バイト)。1 論理ブロックに
// 収まらない AED は打ち切る。
constexpr std::uint32_t kMaxAedExtentBytes = 2048;

std::uint32_t read_le32(std::span<const std::byte> data, std::size_t offset) {
  return static_cast<std::uint32_t>(data[offset]) |
         (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
         (static_cast<std::uint32_t>(data[offset + 2]) << 16U) |
         (static_cast<std::uint32_t>(data[offset + 3]) << 24U);
}

struct DecodedAd {
  std::uint8_t type = 0;     // 上位 2 bit: 0=recorded, 1=not recorded, 2=not allocated, 3=継続
  std::uint32_t length = 0;  // 下位 30 bit (バイト長)
  LogicalBlockAddress location;
};

DecodedAd decode_short_ad(std::span<const std::byte> data, std::size_t offset,
                          PartitionRef implicit_partition) {
  const std::uint32_t raw_length = read_le32(data, offset);
  DecodedAd decoded;
  decoded.type = static_cast<std::uint8_t>((raw_length >> 30U) & 0x3U);
  decoded.length = raw_length & 0x3FFFFFFFU;
  decoded.location.logical_block_number = read_le32(data, offset + 4);
  decoded.location.partition_reference_number = implicit_partition;
  return decoded;
}

DecodedAd decode_long_ad(std::span<const std::byte> data, std::size_t offset) {
  const std::uint32_t raw_length = read_le32(data, offset);
  DecodedAd decoded;
  decoded.type = static_cast<std::uint8_t>((raw_length >> 30U) & 0x3U);
  decoded.length = raw_length & 0x3FFFFFFFU;
  decoded.location.logical_block_number = read_le32(data, offset + 4);
  decoded.location.partition_reference_number =
      static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 8]) |
                                 (static_cast<std::uint16_t>(data[offset + 9]) << 8U));
  return decoded;
}

DecodedAd decode_ad(std::span<const std::byte> data, std::size_t offset, std::size_t entry_size,
                    PartitionRef implicit_partition) {
  if (entry_size == kShortAdSize) {
    return decode_short_ad(data, offset, implicit_partition);
  }
  return decode_long_ad(data, offset);
}

std::optional<std::size_t> entry_size_of(std::uint16_t icb_flags) noexcept {
  switch (icb_flags & 0x7U) {
    case 0:
      return kShortAdSize;
    case 1:
      return kLongAdSize;
    default:
      return std::nullopt;
  }
}

std::uint32_t blocks_of(std::uint64_t bytes) {
  return static_cast<std::uint32_t>((bytes + kLogicalBlockSize - 1) / kLogicalBlockSize);
}

ExtentKind kind_of(std::uint8_t type) noexcept {
  switch (type) {
    case 0:
      return ExtentKind::kRecorded;
    case 1:
      return ExtentKind::kNotRecorded;
    default:
      return ExtentKind::kNotAllocated;
  }
}

}  // namespace

AllocationDescriptorReader::AllocationDescriptorReader(MetadataPrefetcher& prefetcher,
                                                       PartitionMapper& partitions,
                                                       Logger& logger) noexcept
    : AllocationDescriptorReader(prefetcher, partitions, logger, Limits{}) {}

AllocationDescriptorReader::AllocationDescriptorReader(MetadataPrefetcher& prefetcher,
                                                       PartitionMapper& partitions, Logger& logger,
                                                       Limits limits) noexcept
    : prefetcher_(prefetcher), partitions_(partitions), logger_(logger), limits_(limits) {}

namespace {

// 失敗の記録に要る文脈。`resolve()` の 1 回の呼び出しの間、値が変わらない。
struct FailureContext {
  ParseFailureLog& failures;
  Logger& logger;
  std::string_view path;
};

void report_truncation(const FailureContext& context, const LogicalBlockAddress& location,
                       ErrorCode code, std::size_t resolved_extent_count, std::string_view detail) {
  const std::string_view path = context.path;
  context.failures.record(
      ParseFailure{.location = location,
                   .descriptor = kDescriptorLabel,
                   .error = code,
                   .action = FailureAction::kTruncated,
                   .path = path.empty() ? std::nullopt : std::make_optional(std::string(path)),
                   .detail = std::string(detail)});
  if (!context.logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "allocation descriptor chain truncated: path=";
  message += path.empty() ? "(unknown)" : std::string(path);
  message += " reason=";
  message += detail;
  message += " resolved_extents=";
  message += std::to_string(resolved_extent_count);
  context.logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

void report_warning(const FailureContext& context, const LogicalBlockAddress& location,
                    std::string_view detail) {
  const std::string_view path = context.path;
  context.failures.record(
      ParseFailure{.location = location,
                   .descriptor = kDescriptorLabel,
                   .error = ErrorCode::kCorruptExtentList,
                   .action = FailureAction::kContinued,
                   .path = path.empty() ? std::nullopt : std::make_optional(std::string(path)),
                   .detail = std::string(detail)});
  if (!context.logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "allocation descriptor warning: path=";
  message += path.empty() ? "(unknown)" : std::string(path);
  message += " reason=";
  message += detail;
  context.logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

struct ChainWalk {
  MetadataPrefetcher& prefetcher;
  PartitionMapper& partitions;
  const AllocationDescriptorReader::Limits& limits;
  const FailureContext& context;

  std::span<const std::byte> current;
  std::size_t cursor;
  std::vector<std::unique_ptr<Descriptor>> storage;
  std::unordered_set<Lba> visited;
  std::uint32_t chain_length;
};

bool follow_continuation(ChainWalk& walk, const DecodedAd& decoded,
                         std::size_t resolved_extent_count) {
  if (decoded.length > kMaxAedExtentBytes) {
    report_truncation(walk.context, decoded.location, ErrorCode::kCorruptExtentList,
                      resolved_extent_count, "AED extent exceeds one logical block");
    return false;
  }
  if (walk.chain_length + 1 > walk.limits.max_chain_length) {
    report_truncation(walk.context, decoded.location, ErrorCode::kCorruptExtentList,
                      resolved_extent_count, "AED chain length limit exceeded");
    return false;
  }

  const Result<Lba> physical = walk.partitions.to_physical(decoded.location);
  const Lba* physical_lba = physical.value_or_null();
  if (physical_lba == nullptr) {
    report_truncation(walk.context, decoded.location, physical.error_if_failed()->code,
                      resolved_extent_count, "AED location cannot be resolved");
    return false;
  }
  if (walk.visited.contains(*physical_lba)) {
    report_truncation(walk.context, decoded.location, ErrorCode::kIcbCycleDetected,
                      resolved_extent_count, "AED chain cycle detected");
    return false;
  }
  walk.visited.insert(*physical_lba);
  ++walk.chain_length;

  const std::array<PhysicalExtent, 1> extents{
      PhysicalExtent{.start_lba = *physical_lba, .block_count = 1}};
  const std::vector<Chunk> chunks = walk.prefetcher.plan(extents);
  Result<ChunkStore> store = walk.prefetcher.load(chunks);
  const ChunkStore* store_ptr = store.value_or_null();
  if (store_ptr == nullptr) {
    report_truncation(walk.context, decoded.location, store.error_if_failed()->code,
                      resolved_extent_count, "failed to read AED");
    return false;
  }
  const std::span<const std::byte> block_bytes = store_ptr->bytes(*physical_lba, 1);
  if (block_bytes.empty()) {
    report_truncation(walk.context, decoded.location, ErrorCode::kCorruptExtentList,
                      resolved_extent_count, "AED location is not recorded");
    return false;
  }

  Result<std::unique_ptr<Descriptor>> parsed =
      DescriptorFactory::parse(block_bytes, decoded.location.logical_block_number);
  std::unique_ptr<Descriptor>* holder = parsed.value_or_null();
  if (holder == nullptr) {
    report_truncation(walk.context, decoded.location, parsed.error_if_failed()->code,
                      resolved_extent_count, "AED tag verification failed");
    return false;
  }
  auto* aed = dynamic_cast<AllocationExtentDescriptor*>(holder->get());
  if (aed == nullptr) {
    report_truncation(walk.context, decoded.location, ErrorCode::kUnknownDescriptor,
                      resolved_extent_count, "expected an AllocationExtentDescriptor");
    return false;
  }

  // 移すのは所有権だけで、指す先のオブジェクトは動かない。`aed` はそのまま使える。
  walk.storage.push_back(std::move(*holder));
  walk.current = std::span<const std::byte>(aed->allocation_descriptors);
  walk.cursor = 0;
  return true;
}

void walk_descriptors(ChainWalk& walk, std::size_t entry_size, PartitionRef implicit_partition,
                      const LogicalBlockAddress& icb_location,
                      AllocationDescriptorReader::Resolved& result) {
  std::uint64_t running_offset = 0;
  while (true) {
    if (walk.cursor == walk.current.size()) {
      break;  // このチャンクを使い切った。継続が無かったので正常終了。
    }
    if (walk.cursor + entry_size > walk.current.size()) {
      report_truncation(walk.context, icb_location, ErrorCode::kCorruptExtentList,
                        result.extents.size(), "trailing partial allocation descriptor");
      result.truncated = true;
      break;
    }

    const DecodedAd decoded = decode_ad(walk.current, walk.cursor, entry_size, implicit_partition);
    walk.cursor += entry_size;

    if (decoded.type == kContinuationType) {
      if (!follow_continuation(walk, decoded, result.extents.size())) {
        result.truncated = true;
        break;
      }
      continue;
    }

    if (result.extents.size() >= walk.limits.max_extents_per_file) {
      report_truncation(walk.context, decoded.location, ErrorCode::kCorruptExtentList,
                        result.extents.size(), "extent count limit exceeded");
      result.truncated = true;
      break;
    }

    const ExtentKind kind = kind_of(decoded.type);
    if (kind != ExtentKind::kNotAllocated) {
      walk.partitions.mark_referenced(decoded.location, blocks_of(decoded.length));
    }
    result.extents.push_back(FileExtent{.file_offset = running_offset,
                                        .length = decoded.length,
                                        .location = decoded.location,
                                        .kind = kind});
    running_offset += decoded.length;
  }
  result.covered_length = running_offset;
}

void report_non_final_extent_lengths(const FailureContext& context,
                                     std::span<const FileExtent> extents) {
  for (std::size_t index = 0; index + 1 < extents.size(); ++index) {
    if (extents[index].length % kLogicalBlockSize != 0) {
      report_warning(context, extents[index].location,
                     "non-final extent length is not a multiple of the logical block size");
    }
  }
}

std::optional<std::size_t> body_extent_count(std::span<const FileExtent> extents,
                                             std::uint64_t information_length) {
  std::uint64_t length = 0;
  std::size_t count = 0;
  while (length < information_length && count < extents.size()) {
    length += extents[count].length;
    ++count;
  }
  if (length != information_length) {
    return std::nullopt;
  }
  for (std::size_t index = count; index < extents.size(); ++index) {
    if (extents[index].length != 0 && extents[index].kind != ExtentKind::kNotRecorded) {
      return std::nullopt;
    }
  }
  return count;
}

void align_file_tail(AllocationDescriptorReader::Resolved& result, std::size_t body) {
  if (body == 0 || body == result.extents.size()) {
    return;
  }
  FileExtent& last = result.extents[body - 1];
  const std::uint64_t remainder = last.length % kLogicalBlockSize;
  if (remainder == 0) {
    return;
  }
  const std::uint64_t padding = kLogicalBlockSize - remainder;
  last.length += padding;
  for (std::size_t index = body; index < result.extents.size(); ++index) {
    result.extents[index].file_offset += padding;
  }
  result.covered_length += padding;
}

}  // namespace

AllocationDescriptorReader::Resolved AllocationDescriptorReader::resolve(const IcbEntry& icb,
                                                                         ParseFailureLog& failures,
                                                                         std::string_view path) {
  Resolved result;
  const FailureContext context{.failures = failures, .logger = logger_, .path = path};
  const LogicalBlockAddress icb_location{
      .logical_block_number = 0, .partition_reference_number = icb.partition_reference_number};

  const std::optional<std::size_t> entry_size = entry_size_of(icb.icb_flags);
  if (!entry_size.has_value()) {
    report_truncation(context, icb_location, ErrorCode::kUnsupportedFormat, 0,
                      "unsupported allocation descriptor format");
    result.truncated = true;
    return result;
  }

  ChainWalk walk{.prefetcher = prefetcher_,
                 .partitions = partitions_,
                 .limits = limits_,
                 .context = context,
                 .current = icb.allocation_descriptors_or_embedded_data,
                 .cursor = 0,
                 .storage = {},
                 .visited = {},
                 .chain_length = 0};
  walk_descriptors(walk, *entry_size, icb.partition_reference_number, icb_location, result);

  const std::optional<std::size_t> body = body_extent_count(result.extents, icb.information_length);
  report_non_final_extent_lengths(
      context, std::span{result.extents}.first(body.value_or(result.extents.size())));

  // 打ち切りが無く終わった場合のみ、Information Length との整合を確認する。
  // 打ち切り時は不一致が自明であり、警告を重ねても意味が無い。
  if (!result.truncated && !body.has_value()) {
    report_warning(context, icb_location,
                   "resolved extent length does not match the Information Length");
  }
  if (body.has_value()) {
    align_file_tail(result, *body);
  }

  return result;
}

}  // namespace rurifs
