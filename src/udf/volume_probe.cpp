#include "rurifs/udf/volume_probe.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <source_location>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rurifs/common/error.hpp"

namespace rurifs {

struct VolumeProbe::SequenceContents {
  std::unique_ptr<PrimaryVolumeDescriptor> primary;
  std::unique_ptr<ImplementationUseVolumeDescriptor> implementation_use;
  std::unique_ptr<LogicalVolumeDescriptor> logical_volume;
  std::vector<std::unique_ptr<PartitionDescriptor>> partitions;
};

namespace {

// --- VRS ------------------------------------------------------------------------

// VRS の位置。ボリュームの基準 (UDF の S) から 32768 バイト目のセクタ。
constexpr Lba kRecognitionOffset = 32768 / kLogicalBlockSize;

constexpr std::size_t kRecognitionIdentifierOffset = 1;
constexpr std::size_t kRecognitionIdentifierSize = 5;

enum class RecognitionKind : std::uint8_t {
  kEcma167,
  kTerminator,
  kUninterpreted,
};

struct RecognitionIdentifier {
  std::string_view text;
  RecognitionKind kind;
};

constexpr std::array<RecognitionIdentifier, 3> kRecognitionIdentifiers{{
    {.text = "NSR02", .kind = RecognitionKind::kEcma167},
    {.text = "NSR03", .kind = RecognitionKind::kEcma167},
    {.text = "TEA01", .kind = RecognitionKind::kTerminator},
}};

// --- AVDP --------------------------------------------------------------------

// 最初に探す AVDP の基準からの位置。クローズしたボリュームでは残る候補が N-256 と N
// (N はボリュームの最終 LBA)。開いたボリュームでは、基準 + 256 に無いときに限り
// 基準 + 512 に置かれうる。
constexpr Lba kAnchorOffset = 256;
constexpr Lba kIntermediateAnchorOffset = 512;

constexpr Lba kRecognitionLimit = kAnchorOffset;

// --- Partition Map ------------------------------------------------------------------

constexpr std::uint8_t kPartitionMapTypeOne = 1;

struct PartitionMapIdentifier {
  std::string_view identifier;
  PartitionMapKind kind;
};

constexpr std::array<PartitionMapIdentifier, 3> kPartitionMapIdentifiers{{
    {.identifier = "*UDF Sparable Partition", .kind = PartitionMapKind::kSparable},
    {.identifier = "*UDF Metadata Partition", .kind = PartitionMapKind::kMetadata},
    {.identifier = "*UDF Virtual Partition", .kind = PartitionMapKind::kVirtual},
}};

// --- ParseFailureLog に載せる descriptor 名 -----------------------------------------

constexpr std::string_view kAnchorName = "AnchorVolumeDescriptorPointer";
constexpr std::string_view kSequenceName = "VolumeDescriptorSequence";
constexpr std::string_view kIntegrityName = "LogicalVolumeIntegrityDescriptor";
constexpr std::string_view kLayoutName = "VolumeLayout";

ParseFailure make_failure(Lba lba, std::string_view descriptor, ErrorCode code,
                          FailureAction action, std::string detail) {
  return ParseFailure{
      .location = LogicalBlockAddress{.logical_block_number = static_cast<std::uint32_t>(lba),
                                      .partition_reference_number = 0},
      .descriptor = descriptor,
      .error = code,
      .action = action,
      .path = std::nullopt,
      .detail = std::move(detail)};
}

void record_failure(ParseFailureLog& failures, Lba lba, std::string_view descriptor, ErrorCode code,
                    FailureAction action, std::string detail) {
  failures.record(make_failure(lba, descriptor, code, action, std::move(detail)));
}

void record_failure(ParseFailureLog& failures, Lba lba, std::string_view descriptor,
                    const Error& error, FailureAction action) {
  record_failure(failures, lba, descriptor, error.code, action, error.detail);
}

Result<std::vector<std::byte>> read_block(DeviceSession& session, Lba lba) {
  std::vector<std::byte> block(kLogicalBlockSize, std::byte{0});
  const Result<std::size_t> transferred = session.read10(lba, 1, block);
  const std::size_t* count = transferred.value_or_null();
  if (count == nullptr) {
    return *transferred.error_if_failed();
  }
  if (*count < block.size()) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = lba,
                 .detail = "READ(10) transferred less than one block"};
  }
  return block;
}

bool has_extent(std::uint32_t extent_length) noexcept {
  constexpr std::uint32_t kExtentLengthMask = 0x3FFFFFFFU;
  return (extent_length & kExtentLengthMask) != 0;
}

Error blank_medium() {
  return Error{.code = ErrorCode::kUnsupportedFormat,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "blank medium"};
}

Error unsupported_media() {
  return Error{.code = ErrorCode::kUnsupportedFormat,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "not a Blu-ray disc"};
}

Error session_not_found(std::uint16_t number) {
  return Error{.code = ErrorCode::kNotFound,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "no such session on the medium: " + std::to_string(number)};
}

std::vector<SessionExtent> candidate_sessions(std::span<const SessionExtent> sessions,
                                              std::optional<std::uint16_t> requested) {
  if (requested.has_value()) {
    std::vector<SessionExtent> requested_session;
    std::ranges::copy_if(
        sessions, std::back_inserter(requested_session),
        [&requested](const SessionExtent& extent) { return extent.number == *requested; });
    return requested_session;
  }
  std::vector<SessionExtent> candidates;
  for (const SessionExtent& extent : std::ranges::reverse_view(sessions)) {
    if (extent.closed) {
      candidates.push_back(extent);
    }
  }
  if (candidates.empty()) {
    candidates.assign(sessions.rbegin(), sessions.rend());
  }
  return candidates;
}

bool is_all_zero(std::span<const std::byte> block) noexcept {
  return std::ranges::all_of(block, [](std::byte value) { return value == std::byte{0}; });
}

std::string recognition_identifier_of(std::span<const std::byte> block) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string identifier;
  for (const std::byte value :
       block.subspan(kRecognitionIdentifierOffset, kRecognitionIdentifierSize)) {
    const auto code = std::to_integer<std::uint8_t>(value);
    if (code >= 0x20 && code < 0x7F) {
      identifier.push_back(static_cast<char>(code));
      continue;
    }
    identifier.append("\\x");
    identifier.push_back(kDigits[code >> 4U]);
    identifier.push_back(kDigits[code & 0x0FU]);
  }
  return identifier;
}

RecognitionKind classify_recognition(std::string_view identifier) noexcept {
  for (const RecognitionIdentifier& entry : kRecognitionIdentifiers) {
    if (identifier == entry.text) {
      return entry.kind;
    }
  }
  return RecognitionKind::kUninterpreted;
}

PartitionMapKind classify_partition_map(const PartitionMapRecord& map) {
  if (map.type == kPartitionMapTypeOne) {
    return PartitionMapKind::kPhysical;
  }
  const std::string identifier = map.partition_type_id.identifier_string();
  for (const PartitionMapIdentifier& entry : kPartitionMapIdentifiers) {
    if (identifier == entry.identifier) {
      return entry.kind;
    }
  }
  return PartitionMapKind::kUnsupported;
}

template <typename T>
std::unique_ptr<T> downcast(std::unique_ptr<Descriptor>& descriptor) {
  if (dynamic_cast<T*>(descriptor.get()) == nullptr) {
    return nullptr;
  }
  return std::unique_ptr<T>(static_cast<T*>(descriptor.release()));
}

bool is_usable(const std::unique_ptr<PrimaryVolumeDescriptor>& primary,
               const std::unique_ptr<LogicalVolumeDescriptor>& logical_volume) noexcept {
  if (primary == nullptr) {
    return false;
  }
  return logical_volume != nullptr;
}

void apply_volume_descriptors(const PrimaryVolumeDescriptor& primary,
                              const LogicalVolumeDescriptor& logical_volume, VolumeLayout& layout) {
  layout.volume_identifier = primary.volume_identifier;
  layout.volume_set_identifier = primary.volume_set_identifier;
  layout.implementation_id = primary.implementation_id;
  layout.domain_id = logical_volume.domain_id;
  layout.logical_volume_identifier = logical_volume.logical_volume_identifier;
  layout.file_set_location = logical_volume.file_set_location;
}

void apply_free_space(const std::vector<std::uint32_t>& free_space_table,
                      std::vector<PartitionEntry>& partitions) {
  const std::size_t count = std::min(partitions.size(), free_space_table.size());
  for (std::size_t index = 0; index < count; ++index) {
    partitions[index].free_blocks = free_space_table[index];
  }
}

MetadataPartitionMapPayload make_metadata_payload(const PartitionMapRecord& map,
                                                  PartitionRef underlying_reference) {
  MetadataPartitionMapPayload payload;
  payload.metadata_file_icb =
      LogicalBlockAddress{.logical_block_number = map.metadata_file_location,
                          .partition_reference_number = underlying_reference};
  payload.metadata_mirror_file_icb =
      LogicalBlockAddress{.logical_block_number = map.metadata_mirror_file_location,
                          .partition_reference_number = underlying_reference};
  if (map.metadata_bitmap_file_location != PartitionMapRecord::kUnspecifiedMetadataBitmapLocation) {
    payload.metadata_bitmap_file_icb =
        LogicalBlockAddress{.logical_block_number = map.metadata_bitmap_file_location,
                            .partition_reference_number = underlying_reference};
  }
  payload.allocation_unit_size = map.metadata_allocation_unit_size;
  payload.alignment_unit_size = map.metadata_alignment_unit_size;
  payload.duplicate_metadata_flag = map.metadata_duplicate_flag;
  return payload;
}

constexpr std::uint32_t kAccessTypeReadOnly = 1;
constexpr std::uint32_t kAccessTypeOverwritable = 4;

std::vector<const PartitionDescriptor*> first_descriptor_per_number(
    std::span<const std::unique_ptr<PartitionDescriptor>> descriptors) {
  std::vector<const PartitionDescriptor*> unique;
  for (const std::unique_ptr<PartitionDescriptor>& descriptor : descriptors) {
    if (std::ranges::none_of(unique, [&descriptor](const PartitionDescriptor* kept) {
          return kept->partition_number == descriptor->partition_number;
        })) {
      unique.push_back(descriptor.get());
    }
  }
  return unique;
}

const PartitionDescriptor* find_access_type(std::span<const PartitionDescriptor* const> descriptors,
                                            std::uint32_t access_type) {
  const auto found = std::ranges::find(descriptors, access_type, &PartitionDescriptor::access_type);
  return found == descriptors.end() ? nullptr : *found;
}

bool overlaps(const PartitionDescriptor& first, const PartitionDescriptor& second) {
  return std::uint64_t{first.starting_location} <
             std::uint64_t{second.starting_location} + second.length &&
         std::uint64_t{second.starting_location} <
             std::uint64_t{first.starting_location} + first.length;
}

}  // namespace

// --- 表示名 -------------------------------------------------------------------

bool has_unknown_free_space(std::span<const PartitionEntry> partitions) noexcept {
  return std::ranges::any_of(partitions, [](const PartitionEntry& entry) {
    return entry.kind != PartitionMapKind::kMetadata && entry.free_blocks == kUnknownFreeSpace;
  });
}

std::optional<PartitionRef> find_read_only_partition(
    std::span<const std::unique_ptr<PartitionDescriptor>> descriptors,
    std::uint16_t metadata_partition_number,
    const std::unordered_map<std::uint16_t, PartitionRef>& references) {
  const std::vector<const PartitionDescriptor*> unique = first_descriptor_per_number(descriptors);
  if (unique.size() != 2) {
    return std::nullopt;
  }
  const PartitionDescriptor* read_only = find_access_type(unique, kAccessTypeReadOnly);
  const PartitionDescriptor* overwritable = find_access_type(unique, kAccessTypeOverwritable);
  if (read_only == nullptr || overwritable == nullptr) {
    return std::nullopt;
  }
  if (overlaps(*read_only, *overwritable)) {
    return std::nullopt;
  }
  if (overwritable->partition_number != metadata_partition_number) {
    return std::nullopt;
  }
  const auto reference = references.find(read_only->partition_number);
  if (reference == references.end()) {
    return std::nullopt;
  }
  return reference->second;
}

std::string_view to_string(PartitionMapKind kind) noexcept {
  switch (kind) {
    case PartitionMapKind::kPhysical:
      return "physical";
    case PartitionMapKind::kSparable:
      return "sparable";
    case PartitionMapKind::kMetadata:
      return "metadata";
    case PartitionMapKind::kVirtual:
      return "virtual";
    case PartitionMapKind::kUnsupported:
      return "unsupported";
  }
  return "unsupported";
}

// --- VolumeProbe --------------------------------------------------------------

VolumeProbe::VolumeProbe(DeviceIoLock& lock, Logger& logger) noexcept
    : lock_(lock), logger_(logger) {}

Result<VolumeLayout> VolumeProbe::probe(const MediaInfo& media, const RecordedRangeMap& recorded,
                                        std::uint16_t session_number, ParseFailureLog& failures) {
  attempt_ = VolumeLayout{};
  if (is_unsupported_media(media.type)) {
    return unsupported_media();
  }
  if (media.status == DiscStatus::kEmpty) {
    return blank_medium();
  }

  const std::span<const SessionExtent> sessions = recorded.sessions();
  if (sessions.empty()) {
    if (session_number != 1) {
      return session_not_found(session_number);
    }
    return probe_in_session(recorded,
                            VolumeArea{.base = 0, .limit = media.total_blocks, .open = false},
                            std::nullopt, failures);
  }

  const std::vector<SessionExtent> candidates = candidate_sessions(sessions, session_number);
  if (candidates.empty()) {
    return session_not_found(session_number);
  }
  const SessionExtent& requested = candidates.front();
  return probe_in_session(recorded, session_area(requested), requested, failures);
}

Result<VolumeLayout> VolumeProbe::probe(const MediaInfo& media, const RecordedRangeMap& recorded,
                                        ParseFailureLog& failures, VolumeAcceptance& acceptance) {
  attempt_ = VolumeLayout{};
  if (is_unsupported_media(media.type)) {
    return unsupported_media();
  }
  if (media.status == DiscStatus::kEmpty) {
    return blank_medium();
  }

  const std::span<const SessionExtent> sessions = recorded.sessions();
  if (sessions.empty()) {
    return probe_in_session(recorded,
                            VolumeArea{.base = 0, .limit = media.total_blocks, .open = false},
                            std::nullopt, failures);
  }

  const std::vector<SessionExtent> candidates = candidate_sessions(sessions, std::nullopt);
  for (std::size_t index = 0; index + 1 < candidates.size(); ++index) {
    const SessionExtent& extent = candidates[index];
    Result<VolumeLayout> layout =
        probe_in_session(recorded, session_area(extent), extent, failures);
    const VolumeLayout* probed = layout.value_or_null();
    if (probed == nullptr) {
      skip_session(extent, *layout.error_if_failed(), failures);
      continue;
    }
    const Result<void> accepted = acceptance.accept(*probed);
    const Error* rejected = accepted.error_if_failed();
    if (rejected == nullptr) {
      return layout;
    }
    skip_session(extent, *rejected, failures);
  }
  return probe_in_session(recorded, session_area(candidates.back()), candidates.back(), failures);
}

const VolumeLayout& VolumeProbe::last_attempt() const noexcept { return attempt_; }

VolumeProbe::VolumeArea VolumeProbe::session_area(const SessionExtent& extent) noexcept {
  return VolumeArea{.base = extent.start, .limit = extent.end, .open = !extent.closed};
}

Result<VolumeLayout> VolumeProbe::probe_in_session(const RecordedRangeMap& recorded,
                                                   const VolumeArea& area,
                                                   const std::optional<SessionExtent>& extent,
                                                   ParseFailureLog& failures) {
  DeviceSession session = lock_.begin_session("probe");
  return probe_area(session, recorded, area, extent, failures);
}

void VolumeProbe::skip_session(const SessionExtent& extent, const Error& error,
                               ParseFailureLog& failures) {
  const std::string session_label = "session " + std::to_string(extent.number);
  record_failure(failures, error.lba.value_or(extent.start), kLayoutName, error.code,
                 FailureAction::kSkipped, session_label + ": " + error.detail);
  if (!logger_.enabled(LogLevel::kWarn)) {
    return;
  }
  logger_.log(LogLevel::kWarn, std::source_location::current(),
              "volume of " + session_label + " skipped: " + error.detail);
}

Result<VolumeLayout> VolumeProbe::probe_area(DeviceSession& session,
                                             const RecordedRangeMap& recorded,
                                             const VolumeArea& area,
                                             const std::optional<SessionExtent>& extent,
                                             ParseFailureLog& failures) {
  attempt_ = VolumeLayout{};
  VolumeLayout& layout = attempt_;
  layout.session = extent;

  Result<void> recognition = scan_recognition_sequence(session, recorded, area, layout);
  const Error* unreadable = recognition.error_if_failed();
  if (unreadable != nullptr) {
    return *unreadable;
  }

  Result<void> anchors = find_anchors(session, recorded, area, layout, failures);
  const Error* no_anchor = anchors.error_if_failed();
  if (no_anchor != nullptr) {
    return *no_anchor;
  }
  layout.stages.anchors = true;

  SequenceContents contents;
  Result<void> sequence =
      scan_descriptor_sequence(session, layout.anchors.front(), contents, failures);
  const Error* incomplete = sequence.error_if_failed();
  if (incomplete != nullptr) {
    return *incomplete;
  }

  apply_volume_descriptors(*contents.primary, *contents.logical_volume, layout);
  layout.stages.descriptors = true;

  Result<void> maps = interpret_partition_maps(contents, layout);
  const Error* unmapped = maps.error_if_failed();
  if (unmapped != nullptr) {
    return *unmapped;
  }
  layout.stages.partition_maps = true;

  read_integrity(session, *contents.logical_volume, layout, failures);
  return layout;
}

Result<void> VolumeProbe::scan_recognition_sequence(DeviceSession& session,
                                                    const RecordedRangeMap& recorded,
                                                    const VolumeArea& area, VolumeLayout& layout) {
  const Lba start = area.base + kRecognitionOffset;
  const Lba limit = std::min(area.base + kRecognitionLimit, area.limit);
  bool ecma167_found = false;
  for (Lba lba = start; lba < limit; ++lba) {
    if (!recorded.is_recorded(lba, 1)) {
      break;
    }
    Result<std::vector<std::byte>> block = read_block(session, lba);
    const std::vector<std::byte>* content = block.value_or_null();
    if (content == nullptr) {
      return *block.error_if_failed();
    }
    if (is_all_zero(*content)) {
      continue;
    }

    const std::string identifier = recognition_identifier_of(*content);
    const RecognitionKind kind = classify_recognition(identifier);
    if (kind == RecognitionKind::kUninterpreted) {
      log_uninterpreted_identifier(lba, identifier);
    }
    if (kind == RecognitionKind::kEcma167) {
      ecma167_found = true;
    }
    layout.volume_recognition.push_back(
        VolumeRecognitionEntry{.lba = lba, .identifier = identifier});
    if (kind == RecognitionKind::kTerminator) {
      break;
    }
  }
  layout.stages.recognition = true;

  if (!ecma167_found) {
    return Error{.code = ErrorCode::kUnsupportedFormat,
                 .sense = std::nullopt,
                 .lba = start,
                 .detail = "no ECMA-167 volume recognition sequence found"};
  }
  return {};
}

void VolumeProbe::log_uninterpreted_identifier(Lba lba, std::string_view identifier) {
  if (!logger_.enabled(LogLevel::kInfo)) {
    return;
  }
  std::string message = "volume recognition sequence: accepted but not interpreted: ";
  message.append(identifier);
  message.append(" at LBA ");
  message.append(std::to_string(lba));
  logger_.log(LogLevel::kInfo, std::source_location::current(), message);
}

Result<void> VolumeProbe::find_anchors(DeviceSession& session, const RecordedRangeMap& recorded,
                                       const VolumeArea& area, VolumeLayout& layout,
                                       ParseFailureLog& failures) {
  std::vector<ParseFailure> unparsed;
  const Lba first = area.base + kAnchorOffset;
  try_anchor_candidate(session, recorded, area, first, layout, failures, unparsed);
  if (area.open) {
    if (layout.anchors.empty()) {
      try_anchor_candidate(session, recorded, area, area.base + kIntermediateAnchorOffset, layout,
                           failures, unparsed);
    }
  } else {
    const Lba last_lba = area.limit - 1;
    try_anchor_candidate(session, recorded, area, last_lba - kAnchorOffset, layout, failures,
                         unparsed);
    try_anchor_candidate(session, recorded, area, last_lba, layout, failures, unparsed);
  }

  if (layout.anchors.empty()) {
    for (ParseFailure& failure : unparsed) {
      failures.record(std::move(failure));
    }
    return Error{.code = ErrorCode::kUnsupportedFormat,
                 .sense = std::nullopt,
                 .lba = first,
                 .detail = "no anchor volume descriptor pointer found"};
  }
  log_unparsed_anchors(unparsed);
  return {};
}

void VolumeProbe::try_anchor_candidate(DeviceSession& session, const RecordedRangeMap& recorded,
                                       const VolumeArea& area, Lba candidate, VolumeLayout& layout,
                                       ParseFailureLog& failures,
                                       std::vector<ParseFailure>& unparsed) {
  if (candidate < area.base) {
    return;
  }
  if (candidate >= area.limit) {
    return;
  }
  if (!recorded.is_recorded(candidate, 1)) {
    return;
  }
  std::optional<AnchorRecord> anchor = read_anchor(session, candidate, failures, unparsed);
  if (anchor.has_value()) {
    layout.anchors.push_back(*anchor);
  }
}

void VolumeProbe::log_unparsed_anchors(const std::vector<ParseFailure>& unparsed) {
  if (!logger_.enabled(LogLevel::kDebug)) {
    return;
  }
  for (const ParseFailure& failure : unparsed) {
    logger_.log(LogLevel::kDebug, std::source_location::current(),
                "anchor candidate at LBA " + std::to_string(failure.location.logical_block_number) +
                    " is not an anchor volume descriptor pointer: " + failure.detail);
  }
}

std::optional<AnchorRecord> VolumeProbe::read_anchor(DeviceSession& session, Lba lba,
                                                     ParseFailureLog& failures,
                                                     std::vector<ParseFailure>& unparsed) {
  Result<std::vector<std::byte>> block = read_block(session, lba);
  const std::vector<std::byte>* content = block.value_or_null();
  if (content == nullptr) {
    record_failure(failures, lba, kAnchorName, *block.error_if_failed(), FailureAction::kSkipped);
    return std::nullopt;
  }
  if (is_all_zero(*content)) {
    return std::nullopt;
  }

  Result<std::unique_ptr<Descriptor>> descriptor = DescriptorFactory::parse(*content, lba);
  const std::unique_ptr<Descriptor>* parsed = descriptor.value_or_null();
  if (parsed == nullptr) {
    const Error& error = *descriptor.error_if_failed();
    unparsed.push_back(
        make_failure(lba, kAnchorName, error.code, FailureAction::kSkipped, error.detail));
    return std::nullopt;
  }

  const auto* anchor = dynamic_cast<const AnchorVolumeDescriptorPointer*>(parsed->get());
  if (anchor == nullptr) {
    unparsed.push_back(make_failure(lba, kAnchorName, ErrorCode::kUnknownDescriptor,
                                    FailureAction::kSkipped,
                                    "anchor candidate holds another descriptor"));
    return std::nullopt;
  }
  return AnchorRecord{.lba = lba, .main_vds = anchor->main_vds, .reserve_vds = anchor->reserve_vds};
}

Result<void> VolumeProbe::scan_descriptor_sequence(DeviceSession& session,
                                                   const AnchorRecord& anchor,
                                                   SequenceContents& contents,
                                                   ParseFailureLog& failures) {
  scan_one_sequence(session, anchor.main_vds, contents, failures);
  if (!is_usable(contents.primary, contents.logical_volume) ||
      !has_every_partition(contents, *contents.logical_volume)) {
    record_failure(failures, anchor.main_vds.location, kSequenceName, ErrorCode::kUnsupportedFormat,
                   FailureAction::kSkipped, "main volume descriptor sequence is incomplete");
    warn_unreadable_sequence("main volume descriptor sequence is incomplete");
    contents = SequenceContents{};
    scan_one_sequence(session, anchor.reserve_vds, contents, failures);
  }

  if (!is_usable(contents.primary, contents.logical_volume)) {
    record_failure(failures, anchor.reserve_vds.location, kSequenceName,
                   ErrorCode::kUnsupportedFormat, FailureAction::kSkipped,
                   "reserve volume descriptor sequence is incomplete");
    return Error{.code = ErrorCode::kUnsupportedFormat,
                 .sense = std::nullopt,
                 .lba = anchor.main_vds.location,
                 .detail = "no usable volume descriptor sequence"};
  }
  return {};
}

void VolumeProbe::scan_one_sequence(DeviceSession& session, const ExtentAd& extent,
                                    SequenceContents& contents, ParseFailureLog& failures) {
  const std::uint32_t block_count = extent.length / kLogicalBlockSize;
  for (std::uint32_t index = 0; index < block_count; ++index) {
    const Lba lba = static_cast<Lba>(extent.location) + index;

    Result<std::vector<std::byte>> block = read_block(session, lba);
    const std::vector<std::byte>* content = block.value_or_null();
    if (content == nullptr) {
      record_failure(failures, lba, kSequenceName, *block.error_if_failed(),
                     FailureAction::kTruncated);
      warn_unreadable_sequence(block.error_if_failed()->detail);
      return;
    }
    if (is_all_zero(*content)) {
      return;
    }

    Result<std::unique_ptr<Descriptor>> descriptor = DescriptorFactory::parse(*content, lba);
    std::unique_ptr<Descriptor>* parsed = descriptor.value_or_null();
    if (parsed == nullptr) {
      record_failure(failures, lba, kSequenceName, *descriptor.error_if_failed(),
                     FailureAction::kSkipped);
      warn_unreadable_sequence(descriptor.error_if_failed()->detail);
      continue;
    }
    if ((*parsed)->tag_identifier() == TerminatingDescriptor::kTagId) {
      return;
    }
    store_descriptor(std::move(*parsed), lba, contents, failures);
  }
}

void VolumeProbe::store_descriptor(std::unique_ptr<Descriptor> descriptor, Lba lba,
                                   SequenceContents& contents, ParseFailureLog& failures) {
  if (std::unique_ptr<PrimaryVolumeDescriptor> primary =
          downcast<PrimaryVolumeDescriptor>(descriptor)) {
    contents.primary = std::move(primary);
    return;
  }
  if (std::unique_ptr<ImplementationUseVolumeDescriptor> implementation_use =
          downcast<ImplementationUseVolumeDescriptor>(descriptor)) {
    contents.implementation_use = std::move(implementation_use);
    return;
  }
  if (std::unique_ptr<LogicalVolumeDescriptor> logical_volume =
          downcast<LogicalVolumeDescriptor>(descriptor)) {
    contents.logical_volume = std::move(logical_volume);
    return;
  }
  if (std::unique_ptr<PartitionDescriptor> partition = downcast<PartitionDescriptor>(descriptor)) {
    contents.partitions.push_back(std::move(partition));
    return;
  }
  if (dynamic_cast<const UnknownDescriptor*>(descriptor.get()) != nullptr) {
    record_failure(failures, lba, kSequenceName, ErrorCode::kUnknownDescriptor,
                   FailureAction::kContinued, "unknown tag identifier in descriptor sequence");
    return;
  }
  // 既知だが M1 で使わない descriptor (Unallocated Space Descriptor など) は読み飛ばす。
}

Result<void> VolumeProbe::interpret_partition_maps(const SequenceContents& contents,
                                                   VolumeLayout& layout) {
  // Partition Number (Partition Descriptor 由来の生の値) から、この関数がここまでに
  // 組み立てた `PartitionEntry` の `reference_number` への対応。Metadata Partition
  // Map が指す下敷きの partition (kPhysical) を引くために使う。
  //
  // Partition Map は記録順に Partition Reference Number 0, 1, ... を受け取る。
  // 下敷きの Partition Map が Metadata Partition Map より後ろに記録されていても
  // 引けるよう、対応表は本体の走査より前に 1 度で作る。
  std::unordered_map<std::uint16_t, PartitionRef> reference_by_partition_number;
  for (std::size_t index = 0; index < contents.logical_volume->partition_maps.size(); ++index) {
    const PartitionMapRecord& map = contents.logical_volume->partition_maps[index];
    if (classify_partition_map(map) == PartitionMapKind::kMetadata) {
      continue;
    }
    reference_by_partition_number.emplace(map.partition_number, static_cast<PartitionRef>(index));
  }

  for (const PartitionMapRecord& map : contents.logical_volume->partition_maps) {
    const PartitionMapKind kind = classify_partition_map(map);

    const PartitionDescriptor* partition = find_partition(contents, map.partition_number);
    if (partition == nullptr) {
      return Error{.code = ErrorCode::kUnsupportedFormat,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "no partition descriptor for the partition map"};
    }

    const auto reference_number = static_cast<PartitionRef>(layout.partitions.size());

    std::optional<MetadataPartitionMapPayload> metadata_payload;
    if (kind == PartitionMapKind::kMetadata) {
      const auto underlying = reference_by_partition_number.find(map.partition_number);
      if (underlying != reference_by_partition_number.end()) {
        metadata_payload = make_metadata_payload(map, underlying->second);
        metadata_payload->read_only_partition = find_read_only_partition(
            contents.partitions, map.partition_number, reference_by_partition_number);
      }
      // 下敷きの Partition Map が見つからない場合は payload を持たせない。走査自体は
      // 続ける (F-11)。Metadata Partition の解決は PartitionMapper::resolve_metadata()
      // が担い、そこで改めて失敗として扱われる。
    }

    layout.partitions.push_back(PartitionEntry{
        .reference_number = reference_number,
        .kind = kind,
        .starting_location = partition->starting_location,
        .length_blocks = partition->length,
        .free_blocks = 0,
        .metadata_payload = metadata_payload,
        .access_type = partition->access_type,
        .has_unallocated_space_table = has_extent(partition->unallocated_space_table_length),
        .has_unallocated_space_bitmap = has_extent(partition->unallocated_space_bitmap_length),
        .unallocated_space_bitmap_block = partition->unallocated_space_bitmap_position});
  }
  return {};
}

const PartitionDescriptor* VolumeProbe::find_partition(const SequenceContents& contents,
                                                       std::uint16_t partition_number) {
  for (const std::unique_ptr<PartitionDescriptor>& partition : contents.partitions) {
    if (partition->partition_number == partition_number) {
      return partition.get();
    }
  }
  return nullptr;
}

bool VolumeProbe::has_every_partition(const SequenceContents& contents,
                                      const LogicalVolumeDescriptor& logical_volume) {
  return std::ranges::all_of(logical_volume.partition_maps,
                             [&contents](const PartitionMapRecord& map) {
                               return find_partition(contents, map.partition_number) != nullptr;
                             });
}

void VolumeProbe::read_integrity(DeviceSession& session,
                                 const LogicalVolumeDescriptor& logical_volume,
                                 VolumeLayout& layout, ParseFailureLog& failures) {
  if (logical_volume.integrity_sequence.length == 0) {
    return;
  }
  const Lba lba = logical_volume.integrity_sequence.location;

  Result<std::vector<std::byte>> block = read_block(session, lba);
  const std::vector<std::byte>* content = block.value_or_null();
  if (content == nullptr) {
    record_failure(failures, lba, kIntegrityName, *block.error_if_failed(),
                   FailureAction::kContinued);
    warn_unreadable_integrity(block.error_if_failed()->detail);
    return;
  }

  Result<std::unique_ptr<Descriptor>> descriptor = DescriptorFactory::parse(*content, lba);
  const std::unique_ptr<Descriptor>* parsed = descriptor.value_or_null();
  if (parsed == nullptr) {
    record_failure(failures, lba, kIntegrityName, *descriptor.error_if_failed(),
                   FailureAction::kContinued);
    warn_unreadable_integrity(descriptor.error_if_failed()->detail);
    return;
  }

  const auto* integrity = dynamic_cast<const LogicalVolumeIntegrityDescriptor*>(parsed->get());
  if (integrity == nullptr) {
    record_failure(failures, lba, kIntegrityName, ErrorCode::kUnknownDescriptor,
                   FailureAction::kContinued, "integrity sequence holds another descriptor");
    warn_unreadable_integrity("integrity sequence holds another descriptor");
    return;
  }

  layout.integrity = LvidState{.location = lba,
                               .recording_time = integrity->recording_time,
                               .integrity_type = integrity->integrity_type,
                               .next_unique_id = integrity->next_unique_id,
                               .file_count = integrity->file_count,
                               .directory_count = integrity->directory_count,
                               .minimum_read_revision = integrity->minimum_read_revision,
                               .minimum_write_revision = integrity->minimum_write_revision,
                               .maximum_write_revision = integrity->maximum_write_revision,
                               .implementation_id = integrity->implementation_id,
                               .number_of_partitions = integrity->number_of_partitions,
                               .has_implementation_use = integrity->has_implementation_use};
  apply_free_space(integrity->free_space_table, layout.partitions);
}

void VolumeProbe::warn_unreadable_sequence(const std::string& detail) {
  if (!logger_.enabled(LogLevel::kWarn)) {
    return;
  }
  logger_.log(LogLevel::kWarn, std::source_location::current(),
              "volume descriptor sequence: " + detail);
}

void VolumeProbe::warn_unreadable_integrity(const std::string& detail) {
  if (!logger_.enabled(LogLevel::kWarn)) {
    return;
  }
  logger_.log(LogLevel::kWarn, std::source_location::current(),
              "logical volume integrity descriptor is unreadable: " + detail);
}

}  // namespace rurifs
