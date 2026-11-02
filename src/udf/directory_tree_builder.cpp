#include "blurayfs/udf/directory_tree_builder.hpp"

#include <sys/sysmacros.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "blurayfs/common/file_mode.hpp"
#include "blurayfs/fs/inode_allocator.hpp"
#include "blurayfs/udf/descriptor.hpp"
#include "blurayfs/udf/icb_reader.hpp"
#include "blurayfs/udf/pathname.hpp"

namespace blurayfs {

namespace {

// 循環参照が無くても打ち切るための深さの上限。ICB 自体が毎回異なる
// (真の循環ではない) 病的に深いツリーからも構築を守るための安全弁である。
// `seen_directories` による循環検出とは独立した防御である。
constexpr std::uint32_t kMaxDirectoryDepth = 1024;

// 走査中に積み上げる状態。`DirectoryTreeBuilder::build()` の 1 回の呼び出しに
// つき 1 つだけ生成する。
struct WalkContext {
  // 完成済みノード。ハードリンク (同一 ICB を指す複数の FID) の重複読み出しを
  // 避けるための再利用先も兼ねる。
  std::unordered_map<Ino, std::shared_ptr<const Node>> nodes;

  // 構築中 (まだ `nodes` に入っていない) ディレクトリの ICB 位置。
  // ここに既に入っている ICB へ再度たどり着いたら循環である
  // (`AllocationDescriptorReader` の AED 巡回検出用 visited 集合とは
  // 別の集合であり、両者のスコープは重ならない: こちらはディレクトリの
  // 親子関係の循環を検出し、AED 側は 1 ファイルの Allocation Descriptor 連鎖の
  // 循環を検出する)。
  std::unordered_set<LogicalBlockAddress> seen_directories;
};

// ディレクトリの生データ (FID 列) のうち、連続して読み出せた 1 範囲。
// Descriptor Tag 検証に使う partition 相対の Logical Block Number を、生データ中の
// オフセットから逆算するために保持する。
struct DirectoryByteRange {
  std::uint64_t raw_offset_start = 0;
  std::uint32_t block_partition_relative_start = 0;
};

struct DirectoryBytes {
  std::vector<std::byte> data;
  std::vector<DirectoryByteRange> ranges;
};

// 走査中に使う協力者と状態をまとめた束。`build_node()` と
// `enumerate_directory()` は相互再帰しつつ同じ 7 つを引き回すため、
// 個別の引数ではなくこの型で受け渡す。すべて参照であり、寿命は
// `DirectoryTreeBuilder::build()` の 1 回の呼び出しの中に収まる。
struct Walk {
  MetadataPrefetcher& prefetcher;
  PartitionMapper& partitions;
  AllocationDescriptorReader& reader;
  ExtendedAttributeReader& xattr_reader;
  const ExtendedAttributeParser& xattr_parser;
  InodeAllocator& inodes;
  WalkContext& ctx;
  ParseFailureLog& failures;
  Logger& logger;
};

FileKind file_kind_of(std::uint8_t file_type) noexcept {
  switch (file_type) {
    case 4:
      return FileKind::kDirectory;
    case 5:
      return FileKind::kRegular;
    case 6:
      return FileKind::kBlockDevice;
    case 7:
      return FileKind::kCharDevice;
    case 9:
      return FileKind::kFifo;
    case 10:
      return FileKind::kSocket;
    case 12:
      return FileKind::kSymlink;
    case 249:
      return FileKind::kRegular;
    default:
      return FileKind::kUnsupported;
  }
}

std::uint64_t extent_blocks(std::span<const FileExtent> extents) noexcept {
  std::uint64_t bytes = 0;
  for (const FileExtent& extent : extents) {
    if (extent.kind == ExtentKind::kRecorded || extent.kind == ExtentKind::kNotRecorded) {
      bytes += extent.length;
    }
  }
  return (bytes + 511) / 512;
}

void report_failure(Walk& walk, const LogicalBlockAddress& location,
                    std::string_view descriptor_label, ErrorCode code, FailureAction action,
                    const std::string& path, const std::string& detail) {
  walk.failures.record(
      ParseFailure{.location = location,
                   .descriptor = descriptor_label,
                   .error = code,
                   .action = action,
                   .path = path.empty() ? std::nullopt : std::optional<std::string>(path),
                   .detail = detail});
  if (!walk.logger.enabled(LogLevel::kWarn)) {
    return;
  }
  std::string message = "directory tree: ";
  message += detail;
  message += " path=";
  message += path.empty() ? "(unknown)" : path;
  walk.logger.log(LogLevel::kWarn, std::source_location::current(), message);
}

const char* unrepresentable_name_reason(std::string_view name) {
  if (name.empty()) {
    return "file name is empty, which FUSE cannot represent";
  }
  if (name.find('/') != std::string_view::npos) {
    return "file name contains '/', which FUSE cannot represent";
  }
  if (name.find('\0') != std::string_view::npos) {
    return "file name contains NUL, which FUSE cannot represent";
  }
  return nullptr;
}

std::uint32_t partition_relative_lbn_for_offset(std::span<const DirectoryByteRange> ranges,
                                                std::uint64_t raw_offset) noexcept {
  std::uint32_t result = 0;
  for (const DirectoryByteRange& range : ranges) {
    if (raw_offset >= range.raw_offset_start) {
      const std::uint64_t within = raw_offset - range.raw_offset_start;
      result = range.block_partition_relative_start +
               static_cast<std::uint32_t>(within / kLogicalBlockSize);
    }
  }
  return result;
}

DirectoryBytes read_directory_bytes(Walk& walk, std::span<const FileExtent> extents) {
  DirectoryBytes result;
  for (const FileExtent& extent : extents) {
    if (extent.kind != ExtentKind::kRecorded) {
      // 未記録・未割当のエクステントに FID は存在しない。穴として読み飛ばす。
      continue;
    }
    const Result<Lba> physical = walk.partitions.to_physical(extent.location);
    const Lba* physical_lba = physical.value_or_null();
    if (physical_lba == nullptr) {
      break;
    }
    const std::uint64_t block_count = (extent.length + kLogicalBlockSize - 1) / kLogicalBlockSize;
    if (block_count == 0) {
      continue;
    }
    const std::array<PhysicalExtent, 1> single{
        PhysicalExtent{.start_lba = *physical_lba, .block_count = block_count}};
    const std::vector<Chunk> chunks = walk.prefetcher.plan(single);
    Result<ChunkStore> store = walk.prefetcher.load(chunks);
    const ChunkStore* store_ptr = store.value_or_null();
    if (store_ptr == nullptr) {
      break;
    }
    const std::span<const std::byte> bytes = store_ptr->bytes(*physical_lba, block_count);
    if (bytes.empty()) {
      break;
    }
    const std::size_t usable =
        std::min<std::size_t>(bytes.size(), static_cast<std::size_t>(extent.length));
    result.ranges.push_back(
        DirectoryByteRange{.raw_offset_start = result.data.size(),
                           .block_partition_relative_start = extent.location.logical_block_number});
    result.data.insert(result.data.end(), bytes.begin(),
                       bytes.begin() + static_cast<std::ptrdiff_t>(usable));
  }
  return result;
}

struct BuiltNode {
  Ino ino;
  std::shared_ptr<const Node> node;
};

bool admits_kind(Walk& walk, const LogicalBlockAddress& icb_addr, std::uint8_t file_type,
                 FileKind kind, const std::string& path) {
  if (kind == FileKind::kUnsupported) {
    report_failure(walk, icb_addr, "FileEntry", ErrorCode::kUnsupportedFileType,
                   FailureAction::kExcluded, path,
                   "unsupported file type " + std::to_string(file_type));
    return false;
  }
  if (kind == FileKind::kDirectory && !walk.ctx.seen_directories.insert(icb_addr).second) {
    report_failure(walk, icb_addr, "FileEntry", ErrorCode::kIcbCycleDetected,
                   FailureAction::kExcluded, path, "directory cycle detected");
    return false;
  }
  return true;
}

// build_node() から enumerate_directory() を、enumerate_directory() から
// build_node() を呼ぶ相互再帰のため、前方宣言する。
std::optional<BuiltNode> build_node(Walk& walk, const LogicalBlockAddress& icb_addr,
                                    std::uint32_t depth, const std::string& path);

struct FidRecord {
  std::unique_ptr<Descriptor> storage;
  const FileIdentifierDescriptor* fid = nullptr;
  std::uint64_t padded_length = 0;
  ErrorCode error = ErrorCode::kCorruptExtentList;
  std::string_view reason;
};

FidRecord parse_one_fid(const DirectoryBytes& dir_bytes, std::uint64_t offset) {
  FidRecord record;
  const std::span<const std::byte> raw_bytes = dir_bytes.data;

  const std::uint32_t expected_lbn = partition_relative_lbn_for_offset(dir_bytes.ranges, offset);
  Result<std::unique_ptr<Descriptor>> parsed =
      DescriptorFactory::parse(raw_bytes.subspan(offset), expected_lbn);
  std::unique_ptr<Descriptor>* holder = parsed.value_or_null();
  if (holder == nullptr) {
    record.error = parsed.error_if_failed()->code;
    record.reason = "failed to parse a file identifier descriptor";
    // タグだけでも検証できていれば、記録長が分かるため次の FID へ進める
    // (呼び出し元の enumerate_directory() が境界を確認したうえで使う)。
    record.padded_length =
        DescriptorFactory::recover_record_length(raw_bytes.subspan(offset), expected_lbn)
            .value_or(0);
    return record;
  }
  record.storage = std::move(*holder);

  const std::uint64_t record_length =
      std::uint64_t{16} + record.storage->tag().descriptor_crc_length;
  record.padded_length = (record_length + 3) & ~std::uint64_t{3};

  const auto* fid = dynamic_cast<const FileIdentifierDescriptor*>(record.storage.get());
  if (fid == nullptr) {
    record.error = ErrorCode::kUnknownDescriptor;
    record.reason = "expected a File Identifier Descriptor";
    return record;
  }
  // `padded_length` は必ず 16 以上 (タグ 16 バイト + Descriptor CRC Length を
  // 4 バイト境界へ切り上げた値) であり、列挙は必ず前へ進む。
  if (offset + record.padded_length > raw_bytes.size()) {
    record.error = ErrorCode::kTruncatedDescriptor;
    record.reason = "file identifier descriptor record length exceeds the directory data";
    return record;
  }

  record.fid = fid;
  return record;
}

void append_child(Walk& walk, const FileIdentifierDescriptor& fid, std::uint32_t depth,
                  const std::string& parent_path, std::vector<DirEntry>& out_children) {
  if (fid.is_deleted() || fid.is_parent()) {
    return;
  }
  if (const char* reason = unrepresentable_name_reason(fid.file_identifier); reason != nullptr) {
    report_failure(walk, fid.icb, "FileIdentifierDescriptor", ErrorCode::kUnsupportedFormat,
                   FailureAction::kExcluded, parent_path, reason);
    return;
  }
  const std::string next_path =
      parent_path.empty() ? "/" + fid.file_identifier : parent_path + "/" + fid.file_identifier;
  const std::optional<BuiltNode> child = build_node(walk, fid.icb, depth + 1, next_path);
  if (!child.has_value()) {
    return;
  }
  out_children.push_back(DirEntry{
      .name = fid.file_identifier,
      .ino = child->ino,
      .kind = child->node->attr().kind,
      .hidden =
          (fid.file_characteristics & FileIdentifierDescriptor::kCharacteristicExistence) != 0});
}

void enumerate_directory(Walk& walk, const DirectoryBytes& dir_bytes,
                         const LogicalBlockAddress& dir_icb_addr, std::uint32_t depth,
                         const std::string& path, std::vector<DirEntry>& out_children) {
  std::uint64_t offset = 0;
  while (offset < dir_bytes.data.size()) {
    const FidRecord record = parse_one_fid(dir_bytes, offset);
    if (record.fid == nullptr) {
      const bool length_recovered =
          record.padded_length != 0 && offset + record.padded_length <= dir_bytes.data.size();
      const FailureAction action =
          length_recovered ? FailureAction::kExcluded : FailureAction::kTruncated;
      report_failure(walk, dir_icb_addr, "FileIdentifierDescriptor", record.error, action, path,
                     std::string(record.reason));
      if (!length_recovered) {
        break;
      }
      offset += record.padded_length;
      continue;
    }
    append_child(walk, *record.fid, depth, path, out_children);
    offset += record.padded_length;
  }

  // `Node::children()` は名前昇順に整列済みであることを前提とする
  // (lookup の二分探索のため)。整列は `Node` ではなく構築側の責務である。
  std::ranges::sort(out_children, {}, &DirEntry::name);
}

FileContent decode_symlink_content(Walk& walk, const LogicalBlockAddress& icb_addr,
                                   std::span<const std::byte> raw, const std::string& path) {
  const Result<std::string> decoded = decode_pathname(raw);
  const std::string* target = decoded.value_or_null();
  if (target == nullptr) {
    report_failure(walk, icb_addr, "Pathname", decoded.error_if_failed()->code,
                   FailureAction::kTruncated, path, "failed to decode the path component list");
    return EmbeddedData{};
  }
  return SymlinkTarget{*target};
}

FileContent read_symlink_content(Walk& walk, const LogicalBlockAddress& icb_addr,
                                 std::span<const FileExtent> extents, std::uint64_t covered_length,
                                 const std::string& path) {
  const DirectoryBytes bytes = read_directory_bytes(walk, extents);
  if (bytes.data.size() < covered_length) {
    report_failure(walk, icb_addr, "Pathname", ErrorCode::kTruncatedDescriptor,
                   FailureAction::kTruncated, path, "could not read the whole path component list");
    return EmbeddedData{};
  }
  return decode_symlink_content(
      walk, icb_addr, std::span{bytes.data}.first(static_cast<std::size_t>(covered_length)), path);
}

struct ResolvedContent {
  FileContent content = EmbeddedData{};
  std::vector<DirEntry> children;
  std::uint64_t covered_length = 0;
  std::uint64_t blocks = 0;
};

bool is_metadata_partition(const PartitionMapper& partitions, PartitionRef reference) {
  return std::ranges::any_of(partitions.entries(), [reference](const PartitionEntry& entry) {
    return entry.reference_number == reference && entry.kind == PartitionMapKind::kMetadata;
  });
}

bool has_extent_outside(std::span<const FileExtent> extents, std::optional<PartitionRef> base,
                        std::optional<PartitionRef> read_only) {
  return std::ranges::any_of(extents, [base, read_only](const FileExtent& extent) {
    return extent.location.partition_reference_number != base &&
           extent.location.partition_reference_number != read_only;
  });
}

ResolvedContent reject_content(Walk& walk, const LogicalBlockAddress& icb_addr, FileKind kind,
                               const std::string& path, const std::string& detail) {
  report_failure(walk, icb_addr, "FileEntry", ErrorCode::kCorruptExtentList,
                 FailureAction::kTruncated, path, detail);
  ResolvedContent out;
  if (kind != FileKind::kSymlink) {
    out.content = std::vector<FileExtent>{};
  }
  return out;
}

ResolvedContent resolve_content(Walk& walk, const CommonIcbFields& fields,
                                const LogicalBlockAddress& icb_addr, FileKind kind,
                                std::uint32_t depth, const std::string& path) {
  ResolvedContent out;
  out.covered_length = fields.information_length;

  if ((fields.icb_tag->flags & 0x7U) == 3) {
    // immediate allocation。ディレクトリなら ICB 内の FID 列をそのまま読む。
    // 媒体ブロックを消費しないため blocks は 0 のままにする。
    if (kind == FileKind::kSymlink) {
      out.content = decode_symlink_content(walk, icb_addr, fields.allocation_descriptors, path);
      return out;
    }
    if (kind != FileKind::kDirectory) {
      out.content =
          EmbeddedData(fields.allocation_descriptors.begin(), fields.allocation_descriptors.end());
      return out;
    }
    DirectoryBytes dir_bytes;
    dir_bytes.data.assign(fields.allocation_descriptors.begin(),
                          fields.allocation_descriptors.end());
    dir_bytes.ranges.push_back(DirectoryByteRange{
        .raw_offset_start = 0, .block_partition_relative_start = icb_addr.logical_block_number});
    enumerate_directory(walk, dir_bytes, icb_addr, depth, path, out.children);
    return out;
  }

  if (kind != FileKind::kDirectory && (fields.icb_tag->flags & 0x7U) == 0 &&
      is_metadata_partition(walk.partitions, icb_addr.partition_reference_number)) {
    return reject_content(walk, icb_addr, kind, path,
                          "short_ad file data in the metadata partition");
  }

  // short_ad (0) / long_ad (1) / extended_ad (2, 非サポート)。いずれも
  // `AllocationDescriptorReader::resolve()` へ委譲する。extended_ad は
  // その内部で kUnsupportedFormat として打ち切られ、空のエクステント列が
  // 返る (呼び出し側での特別扱いは不要)。
  const IcbEntry icb_entry{
      .partition_reference_number = icb_addr.partition_reference_number,
      .icb_flags = fields.icb_tag->flags,
      .information_length = fields.information_length,
      .allocation_descriptors_or_embedded_data = fields.allocation_descriptors};
  AllocationDescriptorReader::Resolved resolved =
      walk.reader.resolve(icb_entry, walk.failures, path);
  if (kind != FileKind::kDirectory &&
      is_metadata_partition(walk.partitions, icb_addr.partition_reference_number) &&
      has_extent_outside(resolved.extents, walk.partitions.metadata_base_partition(),
                         walk.partitions.metadata_read_only_partition())) {
    return reject_content(walk, icb_addr, kind, path,
                          "long_ad file data outside the partitions allowed for files in the "
                          "metadata partition");
  }
  out.covered_length = resolved.covered_length;
  out.blocks = extent_blocks(resolved.extents);

  if (kind == FileKind::kSymlink) {
    out.content = read_symlink_content(walk, icb_addr, resolved.extents, out.covered_length, path);
    return out;
  }
  if (kind != FileKind::kDirectory) {
    out.content = std::move(resolved.extents);
    return out;
  }
  const DirectoryBytes dir_bytes = read_directory_bytes(walk, resolved.extents);
  enumerate_directory(walk, dir_bytes, icb_addr, depth, path, out.children);
  return out;
}

std::vector<RawExtendedAttribute> parse_xattr_spaces(Walk& walk,
                                                     const ExtendedAttributeSpaces& spaces,
                                                     const LogicalBlockAddress& icb_addr,
                                                     const std::string& path) {
  std::vector<RawExtendedAttribute> attributes = walk.xattr_parser.parse(
      spaces.embedded, ExtendedAttributeSpace::kEmbedded, icb_addr, walk.failures, path);
  std::vector<RawExtendedAttribute> from_icb = walk.xattr_parser.parse(
      spaces.icb, ExtendedAttributeSpace::kIcb, icb_addr, walk.failures, path);
  attributes.insert(attributes.end(), std::make_move_iterator(from_icb.begin()),
                    std::make_move_iterator(from_icb.end()));
  return attributes;
}

std::uint64_t device_id_of(Walk& walk, FileKind kind,
                           std::span<const RawExtendedAttribute> attributes,
                           const LogicalBlockAddress& icb_addr, const std::string& path) {
  if (kind != FileKind::kBlockDevice && kind != FileKind::kCharDevice) {
    // デバイスファイル以外に付いた Device Specification EA は無視する。
    return 0;
  }
  for (const RawExtendedAttribute& attribute : attributes) {
    if (attribute.type != kDeviceSpecificationAttributeType) {
      continue;
    }
    const std::optional<DeviceNumbers> numbers = device_numbers_of(attribute);
    if (numbers.has_value()) {
      return makedev(numbers->major, numbers->minor);
    }
  }
  report_failure(walk, icb_addr, "FileEntry", ErrorCode::kUnsupportedFormat,
                 FailureAction::kContinued, path,
                 "device file has no usable device specification attribute");
  return 0;
}

std::optional<Timestamp> creation_time_from(Walk& walk,
                                            std::span<const RawExtendedAttribute> attributes,
                                            const LogicalBlockAddress& icb_addr,
                                            const std::string& path) {
  for (const RawExtendedAttribute& attribute : attributes) {
    if (attribute.type != kFileTimesAttributeType) {
      continue;
    }
    const Result<std::optional<Timestamp>> stamp = creation_time_of(attribute);
    const Error* error = stamp.error_if_failed();
    if (error != nullptr) {
      report_failure(walk, icb_addr, "ExtendedAttribute", error->code, FailureAction::kSkipped,
                     path, "file times attribute ends before the creation time");
      continue;
    }
    const std::optional<Timestamp>* recorded = stamp.value_or_null();
    if (recorded->has_value()) {
      return *recorded;
    }
  }
  return std::nullopt;
}

void report_timestamp_issues(Walk& walk, const LogicalBlockAddress& icb_addr,
                             const std::string& path, std::span<const TimestampIssue> found) {
  if (found.empty()) {
    return;
  }
  std::string detail = "timestamps out of range:";
  for (const TimestampIssue& item : found) {
    detail += ' ';
    detail += item.field;
    detail += " (";
    detail += item.description;
    detail += ')';
  }
  report_failure(walk, icb_addr, "FileEntry", ErrorCode::kInvalidTimestamp,
                 FailureAction::kContinued, path, detail);
}

std::optional<BuiltNode> build_node(Walk& walk, const LogicalBlockAddress& icb_addr,
                                    std::uint32_t depth, const std::string& path) {
  const Ino ino = walk.inodes.from_icb(icb_addr);
  if (const auto found = walk.ctx.nodes.find(ino); found != walk.ctx.nodes.end()) {
    if (found->second->attr().kind == FileKind::kDirectory) {
      report_failure(walk, icb_addr, "FileEntry", ErrorCode::kIcbCycleDetected,
                     FailureAction::kExcluded, path,
                     "directory is referenced by more than one name");
      return std::nullopt;
    }
    // 同じ ICB を指す別の FID (ハードリンク)。読み直さない。
    return BuiltNode{.ino = ino, .node = found->second};
  }

  if (depth > kMaxDirectoryDepth) {
    report_failure(walk, icb_addr, "FileEntry", ErrorCode::kIcbCycleDetected,
                   FailureAction::kExcluded, path, "directory depth exceeds the limit");
    return std::nullopt;
  }

  const Result<Lba> physical = walk.partitions.to_physical(icb_addr);
  const Lba* physical_lba = physical.value_or_null();
  if (physical_lba == nullptr) {
    report_failure(walk, icb_addr, "FileEntry", physical.error_if_failed()->code,
                   FailureAction::kExcluded, path,
                   "cannot resolve the ICB location to a physical block");
    return std::nullopt;
  }

  Result<std::unique_ptr<Descriptor>> icb_parsed =
      read_icb_descriptor(*physical_lba, icb_addr.logical_block_number, walk.prefetcher);
  std::unique_ptr<Descriptor>* icb_holder = icb_parsed.value_or_null();
  if (icb_holder == nullptr) {
    report_failure(walk, icb_addr, "FileEntry", icb_parsed.error_if_failed()->code,
                   FailureAction::kExcluded, path, "failed to read or parse the ICB");
    return std::nullopt;
  }
  const std::unique_ptr<Descriptor> storage = std::move(*icb_holder);

  const std::optional<CommonIcbFields> fields = icb_fields_of(*storage);
  if (!fields.has_value()) {
    report_failure(walk, icb_addr, "FileEntry", ErrorCode::kUnknownDescriptor,
                   FailureAction::kExcluded, path, "expected a File Entry or Extended File Entry");
    return std::nullopt;
  }

  const FileKind kind = file_kind_of(fields->icb_tag->file_type);
  if (!admits_kind(walk, icb_addr, fields->icb_tag->file_type, kind, path)) {
    return std::nullopt;
  }

  ResolvedContent resolved = resolve_content(walk, *fields, icb_addr, kind, depth, path);

  // Extended Attribute はマウント時に読み終える。要求時にディスクを読まないためである
  // (`ExtendedAttributeSpaces` の説明を参照)。
  ExtendedAttributeSpaces spaces = walk.xattr_reader.read_spaces(
      fields->extended_attributes, fields->extended_attribute_icb, walk.failures, path);
  const std::vector<RawExtendedAttribute> attributes =
      parse_xattr_spaces(walk, spaces, icb_addr, path);

  Timestamps times = fields->times;
  std::vector<TimestampIssue> issues = fields->timestamp_issues;
  if (!times.create.has_value()) {
    // Extended File Entry は自身の Creation Time を持つ。File Entry は持たないため、
    // File Times EA、それも無ければ Attribute Time を使う。
    const std::optional<Timestamp> recorded = creation_time_from(walk, attributes, icb_addr, path);
    if (recorded.has_value()) {
      times.create = to_time_point(*recorded);
      times.create_invalid = has_out_of_range_fields(*recorded);
      collect_timestamp_issues(issues, "creation", *recorded);
    } else {
      times.create = times.attribute;
      times.create_invalid = times.attribute_invalid;
    }
  }
  report_timestamp_issues(walk, icb_addr, path, issues);

  const InodeAttr attr{.ino = ino,
                       .kind = kind,
                       .size = fields->information_length,
                       .link_count = fields->link_count,
                       .mode = inode_mode_of(kind, fields->permissions),
                       .uid = fields->uid,
                       .gid = fields->gid,
                       .rdev = device_id_of(walk, kind, attributes, icb_addr, path),
                       .blocks = resolved.blocks,
                       .times = times};

  std::shared_ptr<const ExtendedAttributeSpaces> held_spaces;
  if (!spaces.embedded.empty() || !spaces.icb.empty()) {
    // Extended Attribute を持たないファイルには何も割り当てない。持つファイルだけが
    // メタデータ常駐メモリを増やす (F-08)。
    held_spaces = std::make_shared<const ExtendedAttributeSpaces>(std::move(spaces));
  }

  auto node = std::make_shared<const Node>(attr, std::move(resolved.children),
                                           std::move(resolved.content), resolved.covered_length,
                                           fields->has_named_streams, std::move(held_spaces));
  walk.ctx.nodes.emplace(ino, node);
  return BuiltNode{.ino = ino, .node = std::move(node)};
}

}  // namespace

DirectoryTreeBuilder::DirectoryTreeBuilder(MetadataPrefetcher& prefetcher,
                                           PartitionMapper& partitions,
                                           AllocationDescriptorReader& reader, Logger& log) noexcept
    : prefetcher_(prefetcher),
      partitions_(partitions),
      reader_(reader),
      logger_(log),
      xattr_reader_(prefetcher, partitions, reader, log),
      xattr_parser_(log) {}

Result<FileSetInfo> DirectoryTreeBuilder::read_file_set(const VolumeLayout& layout) {
  const Result<Lba> fsd_physical = partitions_.to_physical(layout.file_set_location);
  const Lba* fsd_physical_lba = fsd_physical.value_or_null();
  if (fsd_physical_lba == nullptr) {
    return *fsd_physical.error_if_failed();
  }

  Result<std::unique_ptr<Descriptor>> fsd_parsed = read_icb_descriptor(
      *fsd_physical_lba, layout.file_set_location.logical_block_number, prefetcher_);
  std::unique_ptr<Descriptor>* fsd_holder = fsd_parsed.value_or_null();
  if (fsd_holder == nullptr) {
    return *fsd_parsed.error_if_failed();
  }

  const auto* fsd = dynamic_cast<const FileSetDescriptor*>(fsd_holder->get());
  if (fsd == nullptr) {
    return Error{.code = ErrorCode::kUnknownDescriptor,
                 .sense = std::nullopt,
                 .lba = *fsd_physical_lba,
                 .detail = "expected a File Set Descriptor"};
  }

  return FileSetInfo{.location = layout.file_set_location,
                     .root_directory_icb = fsd->root_directory_icb,
                     .logical_volume_identifier = fsd->logical_volume_identifier,
                     .file_set_identifier = fsd->file_set_identifier,
                     .file_set_number = fsd->file_set_number};
}

Result<FileSetInfo> DirectoryTreeBuilder::read_tree_start(const VolumeLayout& layout) {
  Result<FileSetInfo> file_set = read_file_set(layout);
  const FileSetInfo* fsd = file_set.value_or_null();
  if (fsd == nullptr) {
    return file_set;
  }

  const Result<Lba> root_physical = partitions_.to_physical(fsd->root_directory_icb);
  const Lba* root_lba = root_physical.value_or_null();
  if (root_lba == nullptr) {
    return *root_physical.error_if_failed();
  }
  Result<std::unique_ptr<Descriptor>> root_parsed =
      read_icb_descriptor(*root_lba, fsd->root_directory_icb.logical_block_number, prefetcher_);
  const std::unique_ptr<Descriptor>* root = root_parsed.value_or_null();
  if (root == nullptr) {
    return *root_parsed.error_if_failed();
  }
  const std::optional<CommonIcbFields> fields = icb_fields_of(**root);
  if (!fields.has_value()) {
    return Error{.code = ErrorCode::kUnknownDescriptor,
                 .sense = std::nullopt,
                 .lba = *root_lba,
                 .detail = "expected a File Entry or Extended File Entry for the root directory"};
  }
  if (file_kind_of(fields->icb_tag->file_type) == FileKind::kUnsupported) {
    return Error{.code = ErrorCode::kUnsupportedFileType,
                 .sense = std::nullopt,
                 .lba = *root_lba,
                 .detail = "unsupported file type of the root directory"};
  }
  return file_set;
}

Result<MetadataTree> DirectoryTreeBuilder::build(const VolumeLayout& layout,
                                                 ParseFailureLog& failures) {
  prefetcher_.cache(partitions_.metadata_extents());
  Result<FileSetInfo> file_set = read_file_set(layout);
  const FileSetInfo* fsd = file_set.value_or_null();
  if (fsd == nullptr) {
    return *file_set.error_if_failed();
  }

  // ルート ICB の位置は FSD を読むまで分からないため、InodeAllocator は
  // ここで初めて構築する (`include/blurayfs/udf/directory_tree_builder.hpp`
  // のクラスコメント参照)。
  InodeAllocator inodes{fsd->root_directory_icb};

  WalkContext ctx;
  Walk walk{.prefetcher = prefetcher_,
            .partitions = partitions_,
            .reader = reader_,
            .xattr_reader = xattr_reader_,
            .xattr_parser = xattr_parser_,
            .inodes = inodes,
            .ctx = ctx,
            .failures = failures,
            .logger = logger_};
  std::optional<BuiltNode> root = build_node(walk, fsd->root_directory_icb, 0, "");
  if (!root.has_value()) {
    return Error{.code = ErrorCode::kCorruptExtentList,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "failed to build the root directory node"};
  }

  return MetadataTree{std::move(ctx.nodes), std::move(root->node)};
}

}  // namespace blurayfs
