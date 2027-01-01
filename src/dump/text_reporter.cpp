#include "rurifs/dump/text_reporter.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>

#include "rurifs/common/error.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/format_support.hpp"

namespace rurifs {

namespace {

constexpr std::size_t kHexdumpColumns = 16;

// `mode` の 8 進表記の桁数。種別ビット (`S_IFMT`) まで書くため 6 桁とする。
constexpr std::size_t kModeDigits = 6;

constexpr std::size_t kXattrValuePreviewBytes = 32;

struct Palette {
  std::string_view heading;
  std::string_view failure;
  std::string_view reset;
};

constexpr Palette kColored{
    .heading = "\x1b[32m",
    .failure = "\x1b[31m",
    .reset = "\x1b[0m",
};

constexpr Palette kPlain{.heading = "", .failure = "", .reset = ""};

[[nodiscard]] char printable(std::byte value) noexcept {
  const auto code = std::to_integer<std::uint8_t>(value);
  if (code < 0x20) {
    return '.';
  }
  if (code >= 0x7F) {
    return '.';
  }
  return static_cast<char>(code);
}

void write_heading(std::ostream& out, const Palette& palette, std::string_view title) {
  out << palette.heading << title << palette.reset << '\n';
}

[[nodiscard]] std::string_view integrity_type_name(std::uint32_t type) noexcept {
  if (type == 0) {
    return "open";
  }
  if (type == 1) {
    return "close";
  }
  return "unknown";
}

void write_support_note(std::ostream& out, PartitionMapKind kind) {
  if (is_mapped(kind)) {
    return;
  }
  out << "  (not supported)";
}

void write_media(std::ostream& out, const std::optional<MediaInfo>& media) {
  if (!media.has_value()) {
    out << "Media       : (not read)\n";
    return;
  }
  out << "Media       : " << to_string(media->type) << ", blocks=" << media->total_blocks << '\n';
  out << "Disc status : " << to_string(media->status) << '\n';
}

void write_not_read(std::ostream& out) { out << "  (not read)\n"; }

void write_format_support(std::ostream& out, const Palette& palette,
                          const std::optional<FormatSupport>& support) {
  if (!support.has_value()) {
    return;
  }
  if (*support == FormatSupport::kSupported) {
    out << "Format      : supported\n";
    return;
  }
  out << "Format      : " << palette.failure << "not supported" << palette.reset << " ("
      << to_string(*support) << ")\n";
}

void write_skipped_reason(std::ostream& out, const Palette& palette,
                          const std::optional<FormatSupport>& support) {
  if (support == FormatSupport::kSupported) {
    return;
  }
  write_format_support(out, palette, support);
}

void write_session(std::ostream& out, const std::optional<ReadSession>& session) {
  if (!session.has_value()) {
    return;
  }
  out << "Session     : " << session->number << " (start=" << session->start << ")\n";
}

void write_optional_lba(std::ostream& out, std::optional<Lba> value) {
  if (!value.has_value()) {
    out << "unknown";
    return;
  }
  out << *value;
}

void write_recorded(std::ostream& out, const std::optional<RecordedRange>& range) {
  if (!range.has_value()) {
    return;
  }
  out << "Recorded    : lra=";
  write_optional_lba(out, range->last_recorded_address);
  out << "  recorded_end=";
  write_optional_lba(out, range->recorded_end);
  out << '\n';
  std::size_t number = 0;
  for (const RecordedTrackView& track : range->tracks) {
    ++number;
    out << "  track " << number << " (session " << track.session << "): start=" << track.start
        << " lra=";
    write_optional_lba(out, track.last_recorded_address);
    out << " recorded_end=";
    if (track.recorded_end.has_value()) {
      out << *track.recorded_end;
    } else {
      out << "whole track";
    }
    out << '\n';
  }
}

void write_recognition(std::ostream& out, const Palette& palette, const VolumeLayout& layout) {
  write_heading(out, palette, "[Volume Recognition Sequence]");
  if (!layout.stages.recognition) {
    write_not_read(out);
    return;
  }
  for (const VolumeRecognitionEntry& entry : layout.volume_recognition) {
    out << "  " << entry.identifier << " @ " << entry.lba << '\n';
  }
}

void write_anchors(std::ostream& out, const Palette& palette, const VolumeLayout& layout) {
  write_heading(out, palette, "[Anchor Volume Descriptor Pointer]");
  if (!layout.stages.anchors) {
    write_not_read(out);
    return;
  }
  for (const AnchorRecord& anchor : layout.anchors) {
    out << "  found @ " << anchor.lba << "  main VDS: " << anchor.main_vds.length << " bytes @ "
        << anchor.main_vds.location << "  reserve VDS: " << anchor.reserve_vds.length << " bytes @ "
        << anchor.reserve_vds.location << '\n';
  }
}

void write_partition_line(std::ostream& out, const PartitionEntry& partition) {
  out << "  Partition #" << partition.reference_number
      << "                     kind=" << to_string(partition.kind)
      << "  start=" << partition.starting_location << "  blocks=" << partition.length_blocks
      << "  free=" << partition.free_blocks;
  write_support_note(out, partition.kind);
  out << '\n';
}

void write_partitions(std::ostream& out, const VolumeLayout& layout) {
  for (const PartitionEntry& partition : layout.partitions) {
    write_partition_line(out, partition);
  }
}

void write_logical_address(std::ostream& out, const LogicalBlockAddress& address) {
  out << '(' << address.partition_reference_number << ", " << address.logical_block_number << ')';
}

void write_bitmap_icb(std::ostream& out, const std::optional<LogicalBlockAddress>& icb) {
  if (!icb.has_value()) {
    return;
  }
  out << "        metadata bitmap    ICB @ ";
  write_logical_address(out, *icb);
  out << '\n';
}

void write_metadata_payload(std::ostream& out,
                            const std::optional<MetadataPartitionMapPayload>& payload) {
  if (!payload.has_value()) {
    return;
  }
  out << "        metadata file      ICB @ ";
  write_logical_address(out, payload->metadata_file_icb);
  out << "  allocation unit=" << payload->allocation_unit_size
      << " blocks  alignment unit=" << payload->alignment_unit_size << " blocks\n";
  out << "        metadata mirror    ICB @ ";
  write_logical_address(out, payload->metadata_mirror_file_icb);
  out << '\n';
  write_bitmap_icb(out, payload->metadata_bitmap_file_icb);
  out << "        duplicate flag=" << static_cast<unsigned>(payload->duplicate_metadata_flag)
      << '\n';
}

void write_partition_maps(std::ostream& out, const Palette& palette, const VolumeLayout& layout) {
  write_heading(out, palette, "[Partition Maps]");
  if (!layout.stages.partition_maps) {
    write_not_read(out);
    return;
  }
  for (const PartitionEntry& partition : layout.partitions) {
    write_partition_line(out, partition);
    write_metadata_payload(out, partition.metadata_payload);
  }
}

void write_file_set(std::ostream& out, const Palette& palette,
                    const std::optional<FileSetInfo>& file_set) {
  write_heading(out, palette, "[File Set Descriptor]");
  if (!file_set.has_value()) {
    write_not_read(out);
    return;
  }
  out << "  @ ";
  write_logical_address(out, file_set->location);
  out << "   root directory ICB @ ";
  write_logical_address(out, file_set->root_directory_icb);
  out << '\n';
  out << R"(  fileset=")" << file_set->file_set_identifier << R"("  lvol=")"
      << file_set->logical_volume_identifier << R"("  number=)" << file_set->file_set_number
      << '\n';
}

void write_integrity(std::ostream& out, const VolumeLayout& layout) {
  if (!layout.integrity.has_value()) {
    return;
  }
  const LvidState& integrity = *layout.integrity;
  out << "  Logical Volume Integrity Desc.   type=" << integrity_type_name(integrity.integrity_type)
      << "  files=" << integrity.file_count << "  dirs=" << integrity.directory_count
      << "  next_unique_id=" << integrity.next_unique_id << '\n';
}

void write_descriptors(std::ostream& out, const Palette& palette, const VolumeLayout& layout) {
  write_heading(out, palette, "[Volume Descriptor Sequence]");
  if (!layout.stages.descriptors) {
    write_not_read(out);
    return;
  }
  out << R"(  Primary Volume Descriptor        vol=")" << layout.volume_identifier
      << R"("  volset=)";
  out << to_hex(layout.volume_set_identifier);
  out << R"(  impl=")" << layout.implementation_id.identifier_string() << "\"\n";
  out << R"(  Logical Volume Descriptor        lvol=")" << layout.logical_volume_identifier
      << R"("  fileset=()" << layout.file_set_location.partition_reference_number << ", "
      << layout.file_set_location.logical_block_number << ")\n";
  write_partitions(out, layout);
  write_integrity(out, layout);
}

constexpr std::size_t kNameColumnWidth = 40;

constexpr std::size_t kKindColumnWidth = 6;

constexpr std::size_t kSizeColumnWidth = 9;
constexpr std::size_t kIsoTimeWidth = 20;

constexpr std::size_t kExtentCountThreshold = 2;

[[nodiscard]] std::string_view short_kind_name(FileKind kind) noexcept {
  switch (kind) {
    case FileKind::kDirectory:
      return "dir";
    case FileKind::kRegular:
      return "file";
    case FileKind::kBlockDevice:
      return "blk";
    case FileKind::kCharDevice:
      return "chr";
    case FileKind::kFifo:
      return "fifo";
    case FileKind::kSocket:
      return "sock";
    case FileKind::kSymlink:
      return "link";
    case FileKind::kUnsupported:
      return "?";
  }
  // 列挙にない値を渡された場合。`-Wswitch` を効かせるため default ラベルは書かない。
  return "?";
}

[[nodiscard]] std::string format_scaled(std::uint64_t bytes, std::uint64_t unit,
                                        std::string_view suffix) {
  std::string text = std::to_string(bytes / unit);
  text += '.';
  text += static_cast<char>('0' + (((bytes % unit) * 10) / unit));
  text += ' ';
  text += suffix;
  return text;
}

[[nodiscard]] std::string format_size(std::uint64_t bytes) {
  constexpr std::uint64_t kMebibyte = 1024ULL * 1024ULL;
  constexpr std::uint64_t kGibibyte = kMebibyte * 1024ULL;
  constexpr std::uint64_t kTebibyte = kGibibyte * 1024ULL;
  if (bytes < kMebibyte) {
    return std::to_string(bytes);
  }
  if (bytes < kGibibyte) {
    return format_scaled(bytes, kMebibyte, "MiB");
  }
  if (bytes < kTebibyte) {
    return format_scaled(bytes, kGibibyte, "GiB");
  }
  return format_scaled(bytes, kTebibyte, "TiB");
}

[[nodiscard]] std::size_t display_width(std::string_view text) noexcept {
  std::size_t width = 0;
  for (const char letter : text) {
    if ((static_cast<std::uint8_t>(letter) & 0xC0U) == 0x80U) {
      continue;
    }
    ++width;
  }
  return width;
}

void pad_to(std::string& text, std::size_t width) {
  const std::size_t current = display_width(text);
  if (current >= width) {
    text += ' ';
    return;
  }
  text.append(width - current, ' ');
}

std::string modify_column(const Timestamps& times) {
  if (!times.modify_invalid) {
    return format_iso8601(times.modify);
  }
  std::string column = "-";
  pad_to(column, kIsoTimeWidth);
  return column;
}

void append_escaped(std::string& text, std::string_view name) {
  for (const char letter : name) {
    const auto code = static_cast<std::uint8_t>(letter);
    if (code < 0x20) {
      text += "\\x";
      text += to_hex(code, 2);
      continue;
    }
    if (code == 0x7F) {
      text += "\\x7f";
      continue;
    }
    text += letter;
  }
}

void append_directory_mark(std::string& text, const TreeNode& node) {
  if (node.kind != FileKind::kDirectory) {
    return;
  }
  if (node.name == "/") {
    return;
  }
  text += '/';
}

void append_symlink_target(std::string& text, const std::optional<std::string>& target) {
  if (!target.has_value()) {
    return;
  }
  text += " -> ";
  append_escaped(text, *target);
}

void append_hidden_mark(std::string& text, bool hidden) {
  if (!hidden) {
    return;
  }
  text += " [hidden]";
}

void append_unrecorded_mark(std::string& text, bool refers_to_unrecorded) {
  if (!refers_to_unrecorded) {
    return;
  }
  text += " [unrecorded]";
}

[[nodiscard]] std::string name_column(const TreeNode& node, std::string_view prefix) {
  std::string text(prefix);
  append_escaped(text, node.name);
  append_directory_mark(text, node);
  append_symlink_target(text, node.symlink_target);
  append_hidden_mark(text, node.hidden);
  append_unrecorded_mark(text, node.refers_to_unrecorded);
  return text;
}

[[nodiscard]] std::string size_column(const TreeNode& node) {
  if (node.kind == FileKind::kSymlink) {
    return "-";
  }
  return format_size(node.size);
}

void write_right_aligned(std::ostream& out, const std::string& text, std::size_t width) {
  if (text.size() < width) {
    out << std::string(width - text.size(), ' ');
  }
  out << text;
}

void write_extent_count(std::ostream& out, const TreeNode& node) {
  if (node.extents.size() < kExtentCountThreshold) {
    return;
  }
  out << "  extents=" << node.extents.size();
}

void write_owner_id(std::ostream& out, std::uint32_t identifier) {
  if (identifier == kUnsetOwnerId) {
    out << '-';
    return;
  }
  out << identifier;
}

void write_tree_line(std::ostream& out, const TreeNode& node, std::string_view prefix) {
  std::string name = name_column(node, prefix);
  pad_to(name, kNameColumnWidth);
  out << name;
  std::string kind{short_kind_name(node.kind)};
  pad_to(kind, kKindColumnWidth);
  out << kind;
  write_right_aligned(out, size_column(node), kSizeColumnWidth);
  out << "  " << modify_column(node.times) << "  ino=" << node.ino;
  write_extent_count(out, node);
  out << "  " << to_octal(node.mode, kModeDigits) << ' ';
  write_owner_id(out, node.uid);
  out << ':';
  write_owner_id(out, node.gid);
  out << '\n';
}

void write_tree_children(std::ostream& out, const TreeNode& node, const std::string& prefix);

void write_tree_node(std::ostream& out, const TreeNode& node, std::string_view line_prefix,
                     const std::string& child_prefix) {
  write_tree_line(out, node, line_prefix);
  write_tree_children(out, node, child_prefix);
}

void write_tree_children(std::ostream& out, const TreeNode& node, const std::string& prefix) {
  const std::size_t count = node.children.size();
  for (std::size_t index = 0; index < count; ++index) {
    const bool last = index + 1 == count;
    const std::string line_prefix = prefix + (last ? "└── " : "├── ");
    const std::string child_prefix = prefix + (last ? "    " : "│   ");
    write_tree_node(out, node.children[index], line_prefix, child_prefix);
  }
}

struct TreeCounts {
  std::uint64_t files = 0;
  std::uint64_t directories = 0;
};

void count_tree(const TreeNode& node, TreeCounts& counts) {
  if (node.kind == FileKind::kDirectory) {
    ++counts.directories;
  } else {
    ++counts.files;
  }
  for (const TreeNode& child : node.children) {
    count_tree(child, counts);
  }
}

void write_failure_count(std::ostream& out, const ParseFailureLog& failures) {
  if (failures.total() == 0) {
    return;
  }
  out << ", " << failures.total() << " parse failures (see below)";
}

void write_unrecorded_note(std::ostream& out, const std::optional<std::uint64_t>& count) {
  if (!count.has_value()) {
    return;
  }
  out << *count << " files reference unrecorded areas\n";
}

void write_tree(std::ostream& out, const Palette& palette, const DumpResult& result) {
  if (!result.tree.has_value()) {
    out << palette.failure << "No directory tree could be read." << palette.reset << '\n';
    return;
  }
  write_tree_node(out, *result.tree, "", "");
  TreeCounts counts;
  count_tree(*result.tree, counts);
  out << '\n' << counts.files << " files, " << counts.directories << " directories";
  write_failure_count(out, result.failures);
  out << '\n';
  write_unrecorded_note(out, result.files_referencing_unrecorded);
}

void write_xattr_identifier(std::ostream& out, const std::optional<std::string>& identifier) {
  if (!identifier.has_value()) {
    out << '-';
    return;
  }
  out << '"' << *identifier << '"';
}

void write_raw_attribute(std::ostream& out, const RawExtendedAttribute& attribute) {
  out << "    type=" << attribute.type << "  subtype=" << static_cast<unsigned>(attribute.subtype)
      << "  len=" << attribute.length << "  space=" << to_string(attribute.space) << "  id=";
  write_xattr_identifier(out, attribute.identifier);
  out << "  payload=" << attribute.payload.size() << " bytes\n";
}

void write_xattr_value(std::ostream& out, std::span<const std::byte> value) {
  const std::size_t shown = std::min(value.size(), kXattrValuePreviewBytes);
  out << to_hex(value.first(shown));
  if (shown < value.size()) {
    out << "...";
  }
}

void write_mapped_attribute(std::ostream& out, const XattrEntry& entry) {
  out << "    " << entry.name << "  " << entry.value.size() << " bytes"
      << (entry.read_only ? "  read-only" : "") << "  ";
  write_xattr_value(out, entry.value);
  out << '\n';
}

void write_xattr_target(std::ostream& out, const XattrTarget& target) {
  out << "  " << target.path << "  ino=" << target.ino << "  " << to_string(target.kind) << '\n';
  out << "  raw (" << target.raw.size() << "):\n";
  for (const RawExtendedAttribute& attribute : target.raw) {
    write_raw_attribute(out, attribute);
  }
  out << "  mapped (" << target.mapped.size() << "):\n";
  for (const XattrEntry& entry : target.mapped) {
    write_mapped_attribute(out, entry);
  }
}

void write_xattr(std::ostream& out, const Palette& palette, const DumpResult& result) {
  write_heading(out, palette, "[Extended Attributes]");
  if (!result.xattr.has_value()) {
    out << "  (not read)\n";
    return;
  }
  const XattrDump& dump = *result.xattr;
  for (const XattrTarget& target : dump.targets) {
    write_xattr_target(out, target);
  }
  out << '\n'
      << dump.targets.size() << " of " << dump.scanned_files
      << " files carry extended attributes\n";
}

void write_extents_average(std::ostream& out, const CapacityStats& stats) {
  std::uint64_t hundredths = 0;
  if (stats.file_count != 0) {
    hundredths = (stats.extent_count * 100 + stats.file_count / 2) / stats.file_count;
  }
  out << hundredths / 100 << '.' << (hundredths % 100) / 10 << hundredths % 10;
}

void write_capacity(std::ostream& out, const Palette& palette, const DumpResult& result) {
  write_heading(out, palette, "[Capacity]");
  if (!result.capacity.has_value()) {
    const bool is_bdr = result.media.has_value() && result.media->type == MediaType::kBdR;
    out << (is_bdr ? "  (not read)\n" : "  (BD-R only)\n");
    return;
  }
  const CapacityStats& stats = *result.capacity;
  out << "  Unrecoverable : " << stats.unrecoverable_bytes << " bytes\n"
      << "  Padding       : " << stats.padding_bytes << " bytes\n"
      << "  Extents/file  : avg ";
  write_extents_average(out, stats);
  out << ", max " << stats.max_extents << " (" << stats.file_count << " files)\n";
}

void write_summary(std::ostream& out, const Palette& palette, const DumpResult& result,
                   const VolumeLayout& layout, const DumpOptions& options) {
  out << "Target      : " << options.target << "\n";
  write_media(out, result.media);
  write_format_support(out, palette, result.format_support);
  write_session(out, result.session);
  write_recorded(out, result.recorded_range);
  out << '\n';
  write_recognition(out, palette, layout);
  out << '\n';
  write_anchors(out, palette, layout);
  out << '\n';
  write_descriptors(out, palette, layout);
  out << '\n';
  write_partition_maps(out, palette, layout);
  out << '\n';
  write_file_set(out, palette, result.file_set);
}

void write_section(std::ostream& out, const Palette& palette, const DumpResult& result,
                   const VolumeLayout& layout, const DumpOptions& options) {
  switch (options.section) {
    case Section::kVrs:
      write_skipped_reason(out, palette, result.format_support);
      write_recognition(out, palette, layout);
      return;
    case Section::kAnchor:
      write_skipped_reason(out, palette, result.format_support);
      write_anchors(out, palette, layout);
      return;
    case Section::kVds:
      write_skipped_reason(out, palette, result.format_support);
      write_descriptors(out, palette, layout);
      return;
    case Section::kSummary:
      write_summary(out, palette, result, layout, options);
      return;
    case Section::kPartition:
      write_skipped_reason(out, palette, result.format_support);
      write_partition_maps(out, palette, layout);
      return;
    case Section::kFileSet:
      write_skipped_reason(out, palette, result.format_support);
      write_file_set(out, palette, result.file_set);
      return;
    case Section::kTree:
      write_skipped_reason(out, palette, result.format_support);
      write_tree(out, palette, result);
      return;
    case Section::kXattr:
      write_skipped_reason(out, palette, result.format_support);
      write_xattr(out, palette, result);
      return;
    case Section::kCapacity:
      write_skipped_reason(out, palette, result.format_support);
      write_capacity(out, palette, result);
      return;
  }
  // 列挙にない値。`parse_section()` は作らないが、値として渡すことはできる。
  out << palette.failure << "Section " << to_string(options.section)
      << " is not available in this build." << palette.reset << '\n';
}

void write_body(std::ostream& out, const Palette& palette, const DumpResult& result,
                const DumpOptions& options) {
  if (!result.layout.has_value()) {
    write_section(out, palette, result, VolumeLayout{}, options);
    return;
  }
  write_section(out, palette, result, *result.layout, options);
}

void write_detail(std::ostream& out, const std::string& detail) {
  if (detail.empty()) {
    return;
  }
  out << ": " << detail;
}

void write_failure(std::ostream& out, const Palette& palette, const ParseFailure& failure) {
  out << "  " << palette.failure << '(' << failure.location.partition_reference_number << ", "
      << failure.location.logical_block_number << ')' << palette.reset << "  " << failure.descriptor
      << "  " << to_string(failure.error) << " -> " << to_string(failure.action);
  write_detail(out, failure.detail);
  out << '\n';
}

void write_truncation(std::ostream& out, const ParseFailureLog& failures) {
  if (!failures.truncated()) {
    return;
  }
  out << "  ... " << failures.total() << " failures recorded, " << failures.entries().size()
      << " shown\n";
}

void write_failures(std::ostream& out, const Palette& palette, const ParseFailureLog& failures) {
  if (failures.empty()) {
    return;
  }
  out << '\n';
  write_heading(out, palette, "[Parse failures]");
  for (const ParseFailure& failure : failures.entries()) {
    write_failure(out, palette, failure);
  }
  write_truncation(out, failures);
}

[[nodiscard]] std::size_t offset_digits(std::uint64_t last_offset) noexcept {
  std::size_t digits = 1;
  for (std::uint64_t rest = last_offset >> 4U; rest != 0; rest >>= 4U) {
    ++digits;
  }
  return std::max<std::size_t>(digits, 8);
}

void write_hexdump_line(std::ostream& out, std::uint64_t offset, std::span<const std::byte> line,
                        std::size_t digits) {
  out << to_hex(offset, digits);
  for (const std::byte value : line) {
    out << ' ' << to_hex(std::to_integer<std::uint8_t>(value), 2);
  }
  out << "  |";
  for (const std::byte value : line) {
    out << printable(value);
  }
  out << "|\n";
}

void write_hexdump_lines(std::ostream& out, std::span<const std::byte> data, std::uint64_t base) {
  const std::size_t last_line =
      (std::max<std::size_t>(data.size(), 1) - 1) / kHexdumpColumns * kHexdumpColumns;
  const std::size_t digits = offset_digits(base + last_line);
  for (std::size_t offset = 0; offset < data.size(); offset += kHexdumpColumns) {
    const std::size_t length = std::min(kHexdumpColumns, data.size() - offset);
    write_hexdump_line(out, base + offset, data.subspan(offset, length), digits);
  }
}

void write_hexdump(std::ostream& out, const Palette& palette, std::span<const std::byte> data,
                   const HexdumpRequest& request) {
  write_heading(out, palette, "[Hex dump]");
  write_hexdump_lines(out, data, request.lba * kLogicalBlockSize);
}

constexpr std::size_t kAnnotatedBytesShown = 8;
constexpr std::size_t kAnnotatedBytesWidth = 28;
constexpr std::size_t kAnnotatedNameWidth = 50;

[[nodiscard]] std::string field_bytes(std::span<const std::byte> bytes) {
  std::string text;
  for (const std::byte value : bytes.first(std::min(bytes.size(), kAnnotatedBytesShown))) {
    text += to_hex(std::to_integer<std::uint8_t>(value), 2);
    text += ' ';
  }
  if (bytes.size() > kAnnotatedBytesShown) {
    text += "...";
  }
  return text;
}

void write_annotated_field(std::ostream& out, std::span<const std::byte> block,
                           const AnnotatedField& field) {
  std::string line = "  " + to_hex(field.offset, 4) + "  " +
                     field_bytes(block.subspan(field.offset, field.length));
  pad_to(line, kAnnotatedBytesWidth + 8);
  line += field.name;
  pad_to(line, kAnnotatedBytesWidth + 8 + kAnnotatedNameWidth);
  out << line << field.value.value_or("(invalid)") << '\n';
}

void write_block_heading(std::ostream& out, const Palette& palette, const AnnotatedBlock& block) {
  out << "LBA " << block.lba;
  if (block.offset != 0) {
    out << " +" << to_hex(block.offset, 4);
  }
  out << ": ";
  if (block.all_zero) {
    out << "(all zero)\n";
    return;
  }
  out << (block.descriptor.empty() ? "(not a descriptor)" : block.descriptor);
  if (block.problem.has_value()) {
    out << "  " << palette.failure << to_string(block.problem->code) << ": "
        << block.problem->detail << palette.reset;
  }
  out << '\n';
}

void write_annotated(std::ostream& out, const Palette& palette, const DumpResult& result,
                     const HexdumpRequest& request) {
  write_heading(out, palette, "[Annotated dump]");
  if (!result.annotated.has_value()) {
    write_not_read(out);
    return;
  }
  for (const AnnotatedBlock& block : *result.annotated) {
    const std::span<const std::byte> bytes = block_bytes(result.hexdump, block, request);
    write_block_heading(out, palette, block);
    if (block.fields.empty()) {
      if (!block.all_zero) {
        write_hexdump_lines(out, bytes, block.lba * kLogicalBlockSize);
      }
      continue;
    }
    for (const AnnotatedField& field : block.fields) {
      write_annotated_field(out, bytes, field);
    }
  }
}

}  // namespace

TextReporter::TextReporter(bool color) noexcept : color_(color) {}

void TextReporter::render(const DumpResult& result, const DumpOptions& options, std::ostream& out) {
  const Palette& palette = color_ ? kColored : kPlain;
  if (options.hexdump.has_value()) {
    if (options.hexdump->annotate) {
      write_annotated(out, palette, result, *options.hexdump);
    } else {
      write_hexdump(out, palette, result.hexdump, *options.hexdump);
    }
    write_failures(out, palette, result.failures);
    return;
  }
  write_body(out, palette, result, options);
  write_failures(out, palette, result.failures);
}

}  // namespace rurifs
