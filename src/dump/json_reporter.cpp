#include "rurifs/dump/json_reporter.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/dump/json_writer.hpp"
#include "rurifs/dump/reporter.hpp"
#include "rurifs/udf/descriptor.hpp"
#include "rurifs/udf/format_support.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

namespace {

// `mode` の 8 進表記の桁数。種別ビット (`S_IFMT`) まで書くため 6 桁とする。
constexpr std::size_t kModeDigits = 6;

void entry_number(ObjectScope& scope, std::string_view key, std::uint64_t number) {
  scope.entry(key, number);
}

void entry_text(ObjectScope& scope, std::string_view key, std::string_view text) {
  scope.entry(key, text);
}

void entry_flag(ObjectScope& scope, std::string_view key, bool flag) { scope.entry(key, flag); }

[[nodiscard]] bool wants(Section section, Section wanted) noexcept {
  if (section == Section::kSummary) {
    return true;
  }
  return section == wanted;
}

void write_block_address(ObjectScope& parent, std::string_view key,
                         const LogicalBlockAddress& address) {
  ObjectScope scope = parent.object(key);
  entry_number(scope, "partition", address.partition_reference_number);
  entry_number(scope, "block", address.logical_block_number);
}

void write_extent(ObjectScope& parent, std::string_view key, const ExtentAd& extent) {
  ObjectScope scope = parent.object(key);
  entry_number(scope, "location", extent.location);
  entry_number(scope, "length", extent.length);
}

void write_source(ObjectScope& root, const DumpOptions& options) {
  ObjectScope scope = root.object("source");
  entry_text(scope, "path", options.target);
}

void write_media(ObjectScope& root, const std::optional<MediaInfo>& media, Section section) {
  if (!wants(section, Section::kSummary)) {
    return;
  }
  if (!media.has_value()) {
    root.null_entry("media");
    return;
  }
  ObjectScope scope = root.object("media");
  entry_text(scope, "type", to_string(media->type));
  entry_text(scope, "disc_status", to_string(media->status));
  entry_number(scope, "total_blocks", media->total_blocks);
}

[[nodiscard]] const VolumeLayout* read_stage(const std::optional<VolumeLayout>& layout,
                                             bool VolumeStages::* stage) noexcept {
  if (!layout.has_value()) {
    return nullptr;
  }
  if (!(layout->stages.*stage)) {
    return nullptr;
  }
  return &*layout;
}

void entry_optional_lba(ObjectScope& scope, std::string_view key, std::optional<Lba> value) {
  if (!value.has_value()) {
    scope.null_entry(key);
    return;
  }
  entry_number(scope, key, *value);
}

void write_recorded_tracks(ObjectScope& scope, const std::vector<RecordedTrackView>& tracks) {
  ArrayScope entries = scope.array("tracks");
  for (const RecordedTrackView& track : tracks) {
    ObjectScope item = entries.object();
    entry_number(item, "session", track.session);
    entry_number(item, "start", track.start);
    entry_optional_lba(item, "lra", track.last_recorded_address);
    entry_optional_lba(item, "recorded_end", track.recorded_end);
  }
}

void write_recorded_range(ObjectScope& root, const std::optional<RecordedRange>& range,
                          Section section) {
  if (!wants(section, Section::kSummary)) {
    return;
  }
  if (!range.has_value()) {
    root.null_entry("recorded_range");
    return;
  }
  ObjectScope scope = root.object("recorded_range");
  entry_optional_lba(scope, "lra", range->last_recorded_address);
  entry_optional_lba(scope, "recorded_end", range->recorded_end);
  write_recorded_tracks(scope, range->tracks);
}

void write_session(ObjectScope& root, const std::optional<ReadSession>& session, Section section) {
  if (section != Section::kSummary) {
    return;
  }
  if (!session.has_value()) {
    root.null_entry("session");
    return;
  }
  ObjectScope scope = root.object("session");
  entry_number(scope, "number", session->number);
  entry_number(scope, "start", session->start);
}

void write_recognition(ObjectScope& root, const std::optional<VolumeLayout>& layout,
                       Section section) {
  if (!wants(section, Section::kVrs)) {
    return;
  }
  const VolumeLayout* read = read_stage(layout, &VolumeStages::recognition);
  if (read == nullptr) {
    root.null_entry("volume_recognition_sequence");
    return;
  }
  ArrayScope entries = root.array("volume_recognition_sequence");
  for (const VolumeRecognitionEntry& entry : read->volume_recognition) {
    ObjectScope item = entries.object();
    entry_number(item, "lba", entry.lba);
    entry_text(item, "identifier", entry.identifier);
  }
}

void write_anchors(ObjectScope& root, const std::optional<VolumeLayout>& layout, Section section) {
  if (!wants(section, Section::kAnchor)) {
    return;
  }
  const VolumeLayout* read = read_stage(layout, &VolumeStages::anchors);
  if (read == nullptr) {
    root.null_entry("anchors");
    return;
  }
  ArrayScope entries = root.array("anchors");
  for (const AnchorRecord& anchor : read->anchors) {
    ObjectScope item = entries.object();
    entry_number(item, "lba", anchor.lba);
    write_extent(item, "main_vds", anchor.main_vds);
    write_extent(item, "reserve_vds", anchor.reserve_vds);
  }
}

void write_integrity(ObjectScope& parent, const std::optional<LvidState>& integrity) {
  if (!integrity.has_value()) {
    parent.null_entry("logical_volume_integrity");
    return;
  }
  ObjectScope scope = parent.object("logical_volume_integrity");
  entry_number(scope, "integrity_type", integrity->integrity_type);
  entry_number(scope, "file_count", integrity->file_count);
  entry_number(scope, "directory_count", integrity->directory_count);
  entry_number(scope, "next_unique_id", integrity->next_unique_id);
  entry_number(scope, "minimum_read_revision", integrity->minimum_read_revision);
  entry_number(scope, "minimum_write_revision", integrity->minimum_write_revision);
  entry_number(scope, "maximum_write_revision", integrity->maximum_write_revision);
}

void write_primary(ObjectScope& root, const std::optional<VolumeLayout>& layout, Section section) {
  if (!wants(section, Section::kVds)) {
    return;
  }
  const VolumeLayout* read = read_stage(layout, &VolumeStages::descriptors);
  if (read == nullptr) {
    root.null_entry("primary_volume_descriptor");
    return;
  }
  ObjectScope scope = root.object("primary_volume_descriptor");
  entry_text(scope, "volume_identifier", read->volume_identifier);
  // Volume Set Identifier は生の 128 バイトである。文字として解釈せず 16 進で開示する。
  entry_text(scope, "volume_set_identifier_hex", to_hex(read->volume_set_identifier));
  entry_text(scope, "implementation_id", read->implementation_id.identifier_string());
  entry_text(scope, "logical_volume_identifier", read->logical_volume_identifier);
  write_block_address(scope, "file_set_location", read->file_set_location);
  write_integrity(scope, read->integrity);
}

[[nodiscard]] std::uint64_t map_type(PartitionMapKind kind) noexcept {
  if (kind == PartitionMapKind::kPhysical) {
    return 1;
  }
  return 2;
}

[[nodiscard]] bool wants_partition_maps(Section section) noexcept {
  if (section == Section::kPartition) {
    return true;
  }
  return wants(section, Section::kVds);
}

void write_metadata_payload(ObjectScope& item,
                            const std::optional<MetadataPartitionMapPayload>& payload) {
  if (!payload.has_value()) {
    return;
  }
  write_block_address(item, "metadata_file_icb", payload->metadata_file_icb);
  write_block_address(item, "metadata_mirror_icb", payload->metadata_mirror_file_icb);
  if (payload->metadata_bitmap_file_icb.has_value()) {
    write_block_address(item, "metadata_bitmap_icb", *payload->metadata_bitmap_file_icb);
  }
  entry_number(item, "allocation_unit_size", payload->allocation_unit_size);
  entry_number(item, "alignment_unit_size", payload->alignment_unit_size);
  entry_flag(item, "duplicate_flag", payload->duplicate_metadata_flag);
}

void write_partition_maps(ObjectScope& root, const std::optional<VolumeLayout>& layout,
                          Section section) {
  if (!wants_partition_maps(section)) {
    return;
  }
  const VolumeLayout* read = read_stage(layout, &VolumeStages::partition_maps);
  if (read == nullptr) {
    root.null_entry("partition_maps");
    return;
  }
  ArrayScope entries = root.array("partition_maps");
  std::uint64_t index = 0;
  for (const PartitionEntry& partition : read->partitions) {
    ObjectScope item = entries.object();
    entry_number(item, "index", index);
    entry_number(item, "type", map_type(partition.kind));
    entry_text(item, "kind", to_string(partition.kind));
    // 非サポートの Partition Map も列挙する。落とすと構成が読み取れなくなる。
    entry_flag(item, "supported", is_mapped(partition.kind));
    entry_number(item, "reference_number", partition.reference_number);
    entry_number(item, "starting_location", partition.starting_location);
    entry_number(item, "length_blocks", partition.length_blocks);
    entry_number(item, "free_blocks", partition.free_blocks);
    write_metadata_payload(item, partition.metadata_payload);
    ++index;
  }
}

[[nodiscard]] bool wants_file_set(Section section) noexcept {
  if (section == Section::kTree) {
    return true;
  }
  if (section == Section::kXattr) {
    return true;
  }
  return wants(section, Section::kFileSet);
}

void write_file_set(ObjectScope& root, const std::optional<FileSetInfo>& file_set,
                    Section section) {
  if (!wants_file_set(section)) {
    return;
  }
  if (!file_set.has_value()) {
    root.null_entry("file_set");
    return;
  }
  ObjectScope scope = root.object("file_set");
  write_block_address(scope, "location", file_set->location);
  write_block_address(scope, "root_directory_icb", file_set->root_directory_icb);
  entry_text(scope, "logical_volume_identifier", file_set->logical_volume_identifier);
  entry_text(scope, "file_set_identifier", file_set->file_set_identifier);
  entry_number(scope, "file_set_number", file_set->file_set_number);
}

void entry_time(ObjectScope& scope, std::string_view key, FileTime time, bool invalid) {
  if (invalid) {
    scope.null_entry(key);
    return;
  }
  entry_text(scope, key, format_iso8601(time));
}

void entry_optional_time(ObjectScope& scope, std::string_view key,
                         const std::optional<FileTime>& time, bool invalid) {
  if (!time.has_value()) {
    scope.null_entry(key);
    return;
  }
  entry_time(scope, key, *time, invalid);
}

void write_times(ObjectScope& parent, const Timestamps& times) {
  ObjectScope scope = parent.object("times");
  entry_time(scope, "access", times.access, times.access_invalid);
  entry_time(scope, "modify", times.modify, times.modify_invalid);
  entry_time(scope, "attribute", times.attribute, times.attribute_invalid);
  entry_optional_time(scope, "create", times.create, times.create_invalid);
}

void entry_owner_id(ObjectScope& scope, std::string_view key, std::uint32_t identifier) {
  if (identifier == kUnsetOwnerId) {
    scope.null_entry(key);
    return;
  }
  entry_number(scope, key, identifier);
}

void write_extents(ObjectScope& parent, const std::vector<FileExtent>& extents) {
  ArrayScope entries = parent.array("extents");
  for (const FileExtent& extent : extents) {
    ObjectScope item = entries.object();
    entry_number(item, "file_offset", extent.file_offset);
    entry_number(item, "length", extent.length);
    entry_number(item, "partition", extent.location.partition_reference_number);
    entry_number(item, "block", extent.location.logical_block_number);
    entry_text(item, "kind", to_string(extent.kind));
  }
}

void entry_symlink_target(ObjectScope& scope, const std::optional<std::string>& target) {
  if (!target.has_value()) {
    scope.null_entry("symlink_target");
    return;
  }
  entry_text(scope, "symlink_target", *target);
}

void write_tree_node(ObjectScope& item, const TreeNode& node);

void write_tree_children(ObjectScope& item, const TreeNode& node) {
  ArrayScope children = item.array("children");
  for (const TreeNode& child : node.children) {
    ObjectScope entry = children.object();
    write_tree_node(entry, child);
  }
}

void write_tree_node(ObjectScope& item, const TreeNode& node) {
  entry_text(item, "name", node.name);
  entry_number(item, "ino", node.ino);
  entry_text(item, "kind", to_string(node.kind));
  entry_number(item, "size", node.size);
  entry_flag(item, "hidden", node.hidden);
  entry_number(item, "nlink", node.link_count);
  entry_owner_id(item, "uid", node.uid);
  entry_owner_id(item, "gid", node.gid);
  // 先頭のゼロを保つため文字列にする。種別ビットは `kind` が別に伝えている。
  entry_text(item, "mode", to_octal(node.mode, kModeDigits));
  entry_number(item, "blocks", node.blocks);
  entry_flag(item, "has_named_streams", node.has_named_streams);
  write_times(item, node.times);
  entry_symlink_target(item, node.symlink_target);
  write_extents(item, node.extents);
  entry_number(item, "extent_count", node.extents.size());
  entry_number(item, "covered_length", node.covered_length);
  entry_flag(item, "extents_truncated", node.extents_truncated);
  entry_flag(item, "refers_to_unrecorded", node.refers_to_unrecorded);
  write_tree_children(item, node);
}

void write_tree(ObjectScope& root, const std::optional<TreeNode>& tree, Section section) {
  if (section != Section::kTree) {
    return;
  }
  if (!tree.has_value()) {
    root.null_entry("tree");
    return;
  }
  ObjectScope scope = root.object("tree");
  write_tree_node(scope, *tree);
}

void write_unrecorded_count(ObjectScope& root, const std::optional<std::uint64_t>& count,
                            Section section) {
  if (section != Section::kTree) {
    return;
  }
  if (!count.has_value()) {
    root.null_entry("files_referencing_unrecorded");
    return;
  }
  entry_number(root, "files_referencing_unrecorded", *count);
}

void write_raw_attribute(ObjectScope& item, const RawExtendedAttribute& attribute) {
  entry_number(item, "type", attribute.type);
  entry_number(item, "subtype", attribute.subtype);
  entry_number(item, "length", attribute.length);
  entry_text(item, "space", to_string(attribute.space));
  if (attribute.identifier.has_value()) {
    entry_text(item, "identifier", *attribute.identifier);
  } else {
    item.null_entry("identifier");
  }
  entry_number(item, "payload_length", attribute.payload.size());
  entry_text(item, "payload_hex", to_hex(attribute.payload));
}

void write_mapped_attribute(ObjectScope& item, const XattrEntry& entry) {
  entry_text(item, "name", entry.name);
  entry_number(item, "value_length", entry.value.size());
  entry_text(item, "value_hex", to_hex(entry.value));
  entry_flag(item, "read_only", entry.read_only);
}

void write_xattr_target(ObjectScope& item, const XattrTarget& target) {
  entry_text(item, "path", target.path);
  entry_number(item, "ino", target.ino);
  entry_text(item, "kind", to_string(target.kind));
  {
    ArrayScope raw = item.array("raw");
    for (const RawExtendedAttribute& attribute : target.raw) {
      ObjectScope entry = raw.object();
      write_raw_attribute(entry, attribute);
    }
  }
  ArrayScope mapped = item.array("mapped");
  for (const XattrEntry& entry : target.mapped) {
    ObjectScope object = mapped.object();
    write_mapped_attribute(object, entry);
  }
}

void write_xattr(ObjectScope& root, const std::optional<XattrDump>& xattr, Section section) {
  if (section != Section::kXattr) {
    return;
  }
  if (!xattr.has_value()) {
    root.null_entry("xattr");
    return;
  }
  ObjectScope scope = root.object("xattr");
  entry_number(scope, "scanned_files", xattr->scanned_files);
  ArrayScope targets = scope.array("targets");
  for (const XattrTarget& target : xattr->targets) {
    ObjectScope item = targets.object();
    write_xattr_target(item, target);
  }
}

void write_capacity(ObjectScope& root, const std::optional<CapacityStats>& capacity,
                    Section section) {
  if (section != Section::kCapacity) {
    return;
  }
  if (!capacity.has_value()) {
    root.null_entry("capacity");
    return;
  }
  ObjectScope scope = root.object("capacity");
  entry_number(scope, "unrecoverable_bytes", capacity->unrecoverable_bytes);
  entry_number(scope, "padding_bytes", capacity->padding_bytes);
  entry_number(scope, "files", capacity->file_count);
  entry_number(scope, "extents", capacity->extent_count);
  entry_number(scope, "extents_max", capacity->max_extents);
}

void write_format_support(ObjectScope& root, const std::optional<FormatSupport>& support) {
  if (!support.has_value()) {
    root.null_entry("format_support");
    return;
  }
  ObjectScope scope = root.object("format_support");
  entry_flag(scope, "supported", *support == FormatSupport::kSupported);
  entry_text(scope, "reason", to_string(*support));
}

void write_path(ObjectScope& parent, const std::optional<std::string>& path) {
  if (!path.has_value()) {
    parent.null_entry("path");
    return;
  }
  entry_text(parent, "path", *path);
}

void write_failures(ObjectScope& root, const ParseFailureLog& failures) {
  {
    ArrayScope entries = root.array("parse_failures");
    for (const ParseFailure& failure : failures.entries()) {
      ObjectScope item = entries.object();
      write_block_address(item, "location", failure.location);
      entry_text(item, "descriptor", failure.descriptor);
      entry_text(item, "error", to_string(failure.error));
      entry_text(item, "action", to_string(failure.action));
      write_path(item, failure.path);
      entry_text(item, "detail", failure.detail);
    }
  }
  entry_number(root, "parse_failures_total", failures.total());
  entry_flag(root, "parse_failures_truncated", failures.truncated());
}

void write_statistics(ObjectScope& root, const StatisticsView& statistics) {
  ObjectScope scope = root.object("statistics");
  entry_number(scope, "commands_issued", statistics.commands_issued);
  entry_number(scope, "bytes_read", statistics.bytes_read);
  entry_number(scope, "bytes_used", statistics.bytes_used);
  entry_number(scope, "cache_hits", statistics.cache_hits);
  entry_number(scope, "cache_misses", statistics.cache_misses);
  entry_number(scope, "retries", statistics.retries);
  entry_number(scope, "unit_attention_retries", statistics.unit_attention_retries);
  entry_number(scope, "metadata_extent_bytes", statistics.metadata_extent_bytes);
  entry_number(scope, "chunk_bytes", statistics.chunk_bytes);
  entry_number(scope, "transfer_bytes", statistics.transfer_bytes);
}

void write_hexdump(ObjectScope& root, const DumpResult& result, const DumpOptions& options) {
  if (!options.hexdump.has_value()) {
    return;
  }
  ObjectScope scope = root.object("hexdump");
  entry_number(scope, "lba", options.hexdump->lba);
  entry_number(scope, "block_count", options.hexdump->count);
  entry_text(scope, "data_hex", to_hex(result.hexdump));
}

void write_annotated_fields(ObjectScope& item, std::span<const std::byte> block,
                            const std::vector<AnnotatedField>& fields) {
  ArrayScope entries = item.array("fields");
  for (const AnnotatedField& field : fields) {
    ObjectScope entry = entries.object();
    entry_number(entry, "offset", field.offset);
    entry_number(entry, "length", field.length);
    entry_text(entry, "bytes_hex", to_hex(block.subspan(field.offset, field.length)));
    entry_text(entry, "name", field.name);
    if (field.value.has_value()) {
      entry_text(entry, "value", *field.value);
    } else {
      entry.null_entry("value");
    }
  }
}

void write_annotated(ObjectScope& root, const DumpResult& result, const DumpOptions& options) {
  if (!options.hexdump.has_value() || !options.hexdump->annotate) {
    return;
  }
  if (!result.annotated.has_value()) {
    root.null_entry("annotated");
    return;
  }
  ArrayScope blocks = root.array("annotated");
  for (const AnnotatedBlock& block : *result.annotated) {
    const std::span<const std::byte> bytes = block_bytes(result.hexdump, block, *options.hexdump);
    ObjectScope item = blocks.object();
    entry_number(item, "lba", block.lba);
    entry_number(item, "offset", block.offset);
    if (block.descriptor.empty()) {
      item.null_entry("descriptor");
    } else {
      entry_text(item, "descriptor", block.descriptor);
    }
    entry_flag(item, "all_zero", block.all_zero);
    if (block.problem.has_value()) {
      entry_text(item, "problem",
                 std::string{to_string(block.problem->code)} + ": " + block.problem->detail);
    } else {
      item.null_entry("problem");
    }
    write_annotated_fields(item, bytes, block.fields);
  }
}

}  // namespace

void JsonReporter::render(const DumpResult& result, const DumpOptions& options, std::ostream& out) {
  JsonWriter writer(out);
  {
    ObjectScope root = writer.object();
    entry_number(root, "schema_version", kSchemaVersion);
    write_source(root, options);
    write_media(root, result.media, options.section);
    write_recorded_range(root, result.recorded_range, options.section);
    write_session(root, result.session, options.section);
    write_recognition(root, result.layout, options.section);
    write_anchors(root, result.layout, options.section);
    write_primary(root, result.layout, options.section);
    write_partition_maps(root, result.layout, options.section);
    write_file_set(root, result.file_set, options.section);
    write_tree(root, result.tree, options.section);
    write_unrecorded_count(root, result.files_referencing_unrecorded, options.section);
    write_xattr(root, result.xattr, options.section);
    write_capacity(root, result.capacity, options.section);
    write_format_support(root, result.format_support);
    write_failures(root, result.failures);
    write_statistics(root, result.statistics);
    write_hexdump(root, result, options);
    write_annotated(root, result, options);
  }
  out << '\n';
}

}  // namespace rurifs
