#include "blurayfs/dump/dump_cli.hpp"

#include <unistd.h>

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "blurayfs/block/recorded_range_map.hpp"
#include "blurayfs/block/retrying_block_reader.hpp"
#include "blurayfs/common/error.hpp"
#include "blurayfs/common/logger.hpp"
#include "blurayfs/common/parse_failure.hpp"
#include "blurayfs/common/statistics.hpp"
#include "blurayfs/common/types.hpp"
#include "blurayfs/common/version.hpp"
#include "blurayfs/device/device_io_lock.hpp"
#include "blurayfs/device/image_optical_device.hpp"
#include "blurayfs/device/media_probe.hpp"
#include "blurayfs/device/scsi_optical_device.hpp"
#include "blurayfs/dump/descriptor_layout.hpp"
#include "blurayfs/dump/json_reporter.hpp"
#include "blurayfs/dump/text_reporter.hpp"
#include "blurayfs/dump/tree_view.hpp"
#include "blurayfs/fs/metadata_tree.hpp"
#include "blurayfs/udf/allocation_descriptor_reader.hpp"
#include "blurayfs/udf/directory_tree_builder.hpp"
#include "blurayfs/udf/format_support.hpp"
#include "blurayfs/udf/partition_mapper.hpp"
#include "blurayfs/udf/tree_build_pipeline.hpp"
#include "blurayfs/udf/volume_probe.hpp"

namespace blurayfs {

namespace {

[[nodiscard]] Error invalid_option(std::string detail) {
  return Error{.code = ErrorCode::kInvalidOption,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = std::move(detail)};
}

// --- 解析の途中状態 ----------------------------------------------------------

struct ParseState {
  ParsedCommand command;
  bool has_target = false;
  bool hexdump_requested = false;
  bool annotate_requested = false;
  std::optional<std::uint64_t> lba;
  std::optional<std::uint32_t> count;
};

[[nodiscard]] Result<std::uint64_t> to_number(std::string_view text) {
  std::uint64_t value = 0;
  const char* const begin = text.data();
  const char* const end = std::to_address(text.end());
  const std::from_chars_result parsed = std::from_chars(begin, end, value);
  if (parsed.ec != std::errc{}) {
    return invalid_option("not a number: " + std::string{text});
  }
  if (parsed.ptr != end) {
    return invalid_option("not a number: " + std::string{text});
  }
  return value;
}

// --- オプションのハンドラ ----------------------------------------------------

[[nodiscard]] Result<void> handle_format(ParseState& state, std::string_view value) {
  if (value == "text") {
    state.command.options.format = Format::kText;
    return {};
  }
  if (value == "json") {
    state.command.options.format = Format::kJson;
    return {};
  }
  return invalid_option("unknown --format value: " + std::string{value} +
                        " (allowed values: text, json)");
}

[[nodiscard]] Result<void> handle_section(ParseState& state, std::string_view value) {
  const std::optional<Section> section = parse_section(value);
  if (!section.has_value()) {
    return invalid_option("unknown --section value: " + std::string{value});
  }
  state.command.options.section = *section;
  return {};
}

[[nodiscard]] Result<void> handle_path(ParseState& state, std::string_view value) {
  if (!value.starts_with('/')) {
    return invalid_option("--path must be absolute: " + std::string{value});
  }
  // 区間との組み合わせはここでは見ない。オプションの並び順に依存させないため、
  // 全オプションを読み終えた `finish()` でまとめて判定する。
  state.command.options.path = std::string{value};
  return {};
}

[[nodiscard]] Result<void> handle_lba(ParseState& state, std::string_view value) {
  const Result<std::uint64_t> number = to_number(value);
  const std::uint64_t* parsed = number.value_or_null();
  if (parsed == nullptr) {
    return *number.error_if_failed();
  }
  state.lba = *parsed;
  return {};
}

[[nodiscard]] Result<void> handle_count(ParseState& state, std::string_view value) {
  const Result<std::uint64_t> number = to_number(value);
  const std::uint64_t* parsed = number.value_or_null();
  if (parsed == nullptr) {
    return *number.error_if_failed();
  }
  if (*parsed == 0) {
    return invalid_option("--count must be at least 1");
  }
  if (*parsed > kMaxHexdumpBlocks) {
    return invalid_option("--count exceeds the per-command transfer limit");
  }
  state.count = static_cast<std::uint32_t>(*parsed);
  return {};
}

[[nodiscard]] Result<void> handle_session(ParseState& state, std::string_view value) {
  const Result<std::uint64_t> number = to_number(value);
  const std::uint64_t* parsed = number.value_or_null();
  if (parsed == nullptr) {
    return *number.error_if_failed();
  }
  if (*parsed == 0) {
    return invalid_option("--session must be at least 1");
  }
  if (*parsed > std::numeric_limits<std::uint16_t>::max()) {
    return invalid_option("--session exceeds the largest session number (65535)");
  }
  state.command.options.session = static_cast<std::uint16_t>(*parsed);
  return {};
}

[[nodiscard]] Result<void> handle_hexdump(ParseState& state, std::string_view /*value*/) {
  state.hexdump_requested = true;
  return {};
}

[[nodiscard]] Result<void> handle_annotate(ParseState& state, std::string_view /*value*/) {
  state.annotate_requested = true;
  return {};
}

[[nodiscard]] Result<void> handle_no_exclusive(ParseState& state, std::string_view /*value*/) {
  state.command.options.exclusive = false;
  return {};
}

[[nodiscard]] Result<void> handle_help(ParseState& state, std::string_view /*value*/) {
  state.command.help_requested = true;
  return {};
}

[[nodiscard]] Result<void> handle_version(ParseState& state, std::string_view /*value*/) {
  state.command.version_requested = true;
  return {};
}

struct OptionSpec {
  std::string_view name;
  bool takes_value;
  Result<void> (*handler)(ParseState&, std::string_view);
};

constexpr std::array<OptionSpec, 13> kOptions{{
    {.name = "--format", .takes_value = true, .handler = handle_format},
    {.name = "--section", .takes_value = true, .handler = handle_section},
    {.name = "--path", .takes_value = true, .handler = handle_path},
    {.name = "--lba", .takes_value = true, .handler = handle_lba},
    {.name = "--count", .takes_value = true, .handler = handle_count},
    {.name = "--session", .takes_value = true, .handler = handle_session},
    {.name = "--hexdump", .takes_value = false, .handler = handle_hexdump},
    {.name = "--annotate", .takes_value = false, .handler = handle_annotate},
    {.name = "--no-exclusive", .takes_value = false, .handler = handle_no_exclusive},
    {.name = "--help", .takes_value = false, .handler = handle_help},
    {.name = "-h", .takes_value = false, .handler = handle_help},
    {.name = "--version", .takes_value = false, .handler = handle_version},
    {.name = "-V", .takes_value = false, .handler = handle_version},
}};

[[nodiscard]] const OptionSpec* find_option(std::string_view name) noexcept {
  for (const OptionSpec& spec : kOptions) {
    if (spec.name == name) {
      return &spec;
    }
  }
  return nullptr;
}

// --- 引数の畳み込み ----------------------------------------------------------

[[nodiscard]] Result<void> set_target(ParseState& state, std::string_view argument) {
  if (state.has_target) {
    return invalid_option("more than one target given: " + std::string{argument});
  }
  state.command.options.target = std::string{argument};
  state.has_target = true;
  return {};
}

[[nodiscard]] Result<void> invoke_option(const OptionSpec& spec, ParseState& state,
                                         std::string_view argument, std::size_t separator) {
  const bool has_value = separator != std::string_view::npos;
  if (spec.takes_value != has_value) {
    return invalid_option("malformed option: " + std::string{argument});
  }
  if (!has_value) {
    return spec.handler(state, std::string_view{});
  }
  return spec.handler(state, argument.substr(separator + 1));
}

[[nodiscard]] Result<void> apply_argument(ParseState& state, std::string_view argument) {
  const std::size_t separator = argument.find('=');
  const OptionSpec* const spec = find_option(argument.substr(0, separator));
  if (spec != nullptr) {
    return invoke_option(*spec, state, argument, separator);
  }
  if (!argument.starts_with("--")) {
    return set_target(state, argument);
  }
  return invalid_option("unknown option: " + std::string{argument});
}

[[nodiscard]] Result<void> reject_stray_hexdump_options(const ParseState& state) {
  if (state.lba.has_value()) {
    return invalid_option("--lba requires --hexdump");
  }
  if (state.count.has_value()) {
    return invalid_option("--count requires --hexdump");
  }
  if (state.annotate_requested) {
    return invalid_option("--annotate requires --hexdump");
  }
  return {};
}

[[nodiscard]] Result<void> finish_hexdump(ParseState& state) {
  if (!state.hexdump_requested) {
    return reject_stray_hexdump_options(state);
  }
  if (!state.lba.has_value()) {
    return invalid_option("--hexdump requires --lba");
  }
  if (state.command.options.session.has_value()) {
    return invalid_option("--session cannot be combined with --hexdump");
  }
  state.command.options.hexdump = HexdumpRequest{
      .lba = *state.lba, .count = state.count.value_or(1), .annotate = state.annotate_requested};
  return {};
}

[[nodiscard]] bool accepts_path(Section section) noexcept {
  if (section == Section::kXattr) {
    return true;
  }
  return section == Section::kTree;
}

[[nodiscard]] Result<void> reject_stray_path(const ParseState& state) {
  if (!state.command.options.path.has_value()) {
    return {};
  }
  if (accepts_path(state.command.options.section)) {
    return {};
  }
  return invalid_option("--path requires --section=xattr or --section=tree");
}

[[nodiscard]] Result<void> finish(ParseState& state) {
  if (state.command.help_requested || state.command.version_requested) {
    return {};
  }
  if (!state.has_target) {
    return invalid_option("no target given");
  }
  const Result<void> path_checked = reject_stray_path(state);
  if (path_checked.error_if_failed() != nullptr) {
    return *path_checked.error_if_failed();
  }
  return finish_hexdump(state);
}

// --- 走査 --------------------------------------------------------------------

void record_error(ParseFailureLog& failures, std::string_view descriptor, const Error& error) {
  failures.record(ParseFailure{
      .location = LogicalBlockAddress{.logical_block_number =
                                          static_cast<std::uint32_t>(error.lba.value_or(0)),
                                      .partition_reference_number = 0},
      .descriptor = descriptor,
      .error = error.code,
      .action = FailureAction::kExcluded,
      .path = std::nullopt,
      .detail = error.detail});
}

[[nodiscard]] Result<void> collect_recorded_range(DeviceIoLock& lock, RecordedRangeMap& range,
                                                  DumpResult& result) {
  {
    DeviceSession session = lock.begin_session("recorded-range");
    const Result<void> refreshed = range.refresh(session);
    const Error* failure = refreshed.error_if_failed();
    if (failure != nullptr) {
      record_error(result.failures, "RecordedRange", *failure);
      return *failure;
    }
  }
  std::vector<RecordedTrackView> tracks;
  tracks.reserve(range.tracks().size());
  for (const RecordedTrack& track : range.tracks()) {
    tracks.push_back(RecordedTrackView{.session = track.session,
                                       .start = track.start,
                                       .last_recorded_address = track.last_recorded,
                                       .recorded_end = track.recorded_end});
  }
  result.recorded_range = RecordedRange{.last_recorded_address = range.last_recorded_address(),
                                        .recorded_end = range.recorded_end(),
                                        .tracks = std::move(tracks)};
  return {};
}

void collect_session(DeviceIoLock& lock, const VolumeLayout& layout, DumpResult& result) {
  if (layout.session.has_value()) {
    result.session = ReadSession{.number = layout.session->number, .start = layout.session->start};
    return;
  }
  DeviceSession session = lock.begin_session("session");
  const Result<TrackInformation> track = session.read_track_information(1);
  const TrackInformation* value = track.value_or_null();
  if (value == nullptr) {
    record_error(result.failures, "Session", *track.error_if_failed());
    return;
  }
  result.session = ReadSession{.number = value->session, .start = value->track_start};
}

[[nodiscard]] std::optional<FormatSupport> classify_partial(const VolumeLayout& attempt,
                                                            const MediaInfo& media) {
  if (is_unsupported_media(media.type)) {
    return FormatSupport::kUnsupportedMedia;
  }
  if (media.status == DiscStatus::kEmpty) {
    return FormatSupport::kBlankMedium;
  }
  if (!attempt.stages.recognition) {
    return std::nullopt;
  }
  if (attempt.stages.anchors) {
    return std::nullopt;
  }
  return classify_format(attempt, media);
}

constexpr std::uint64_t kDumpMetadataCacheBytes = std::uint64_t{256} * 1024 * 1024;

[[nodiscard]] TreeBuildConfig dump_tree_build_config() {
  return TreeBuildConfig{.retry = RetryingBlockReader::Config{},
                         .limits = AllocationDescriptorReader::Limits{},
                         .metadata_cache_bytes = kDumpMetadataCacheBytes};
}

[[nodiscard]] bool wants_tree(Section section) noexcept {
  if (section == Section::kTree) {
    return true;
  }
  return section == Section::kXattr;
}

[[nodiscard]] bool wants_file_set(Section section) noexcept {
  if (section == Section::kFileSet) {
    return true;
  }
  if (wants_tree(section)) {
    return true;
  }
  return section == Section::kSummary;
}

[[nodiscard]] Result<void> probe_volume(const DumpOptions& options, DeviceIoLock& lock,
                                        Statistics& statistics, Logger& logger,
                                        DumpResult& result) {
  Result<MediaInfo> media = identify_media(lock, logger);
  const MediaInfo* identified = media.value_or_null();
  if (identified == nullptr) {
    record_error(result.failures, "MediaInfo", *media.error_if_failed());
    return {};
  }
  result.media = *identified;
  RecordedRangeMap range(*identified);
  const Result<void> collected = collect_recorded_range(lock, range, result);
  if (options.session.has_value()) {
    if (!range.has_session(*options.session)) {
      const Error* unread = collected.error_if_failed();
      if (unread != nullptr) {
        return Error{.code = unread->code,
                     .sense = unread->sense,
                     .lba = unread->lba,
                     .detail = "cannot read the session list of the medium: " + unread->detail};
      }
      return Error{.code = ErrorCode::kNotFound,
                   .sense = std::nullopt,
                   .lba = std::nullopt,
                   .detail = "no such session on the medium: " + std::to_string(*options.session)};
    }
  }

  VolumeProbe probe(lock, logger);
  const TreeBuildConfig config = dump_tree_build_config();
  TreeStartAcceptance acceptance(lock, range, statistics, logger, *identified, config);
  Result<VolumeLayout> layout =
      options.session.has_value()
          ? probe.probe(*identified, range, *options.session, result.failures)
          : probe.probe(*identified, range, result.failures, acceptance);
  VolumeLayout* probed = layout.value_or_null();
  if (probed == nullptr) {
    record_error(result.failures, "VolumeLayout", *layout.error_if_failed());
    result.layout = probe.last_attempt();
    result.format_support = classify_partial(*result.layout, *identified);
    if (options.section == Section::kSummary) {
      collect_session(lock, *result.layout, result);
    }
    return {};
  }
  result.layout = std::move(*probed);
  result.format_support = classify_format(*result.layout, *identified);
  if (options.section == Section::kSummary) {
    collect_session(lock, *result.layout, result);
  }
  if (*result.format_support != FormatSupport::kSupported) {
    // 対応範囲の外にあるだけで媒体が壊れているわけではない。`ParseFailureLog` へは
    // 積まず、File Set の読み出しとツリー構築を行わない。
    return {};
  }
  if (!wants_file_set(options.section)) {
    return {};
  }
  const FileTreeInputs inputs{.lock = lock,
                              .range = range,
                              .statistics = statistics,
                              .logger = logger,
                              .layout = *result.layout};
  return collect_file_tree(inputs, options, result);
}

void annotate_blocks(const HexdumpRequest& request, DumpResult& result) {
  std::vector<AnnotatedBlock> blocks;
  const std::span<const std::byte> data(result.hexdump);
  for (std::size_t offset = 0; offset < data.size(); offset += kLogicalBlockSize) {
    const std::size_t length = std::min<std::size_t>(kLogicalBlockSize, data.size() - offset);
    for (AnnotatedBlock& block :
         annotate_block(data.subspan(offset, length), request.lba + (offset / kLogicalBlockSize))) {
      if (block.problem.has_value()) {
        record_error(result.failures, block.descriptor.empty() ? "Descriptor" : block.descriptor,
                     *block.problem);
      }
      blocks.push_back(std::move(block));
    }
  }
  result.annotated = std::move(blocks);
}

void read_hexdump(DeviceIoLock& lock, const HexdumpRequest& request, DumpResult& result) {
  DeviceSession session = lock.begin_session("hexdump");
  std::vector<std::byte> buffer(static_cast<std::size_t>(request.count) * kLogicalBlockSize);
  const Result<std::size_t> read =
      session.read10(request.lba, static_cast<std::uint16_t>(request.count), buffer);
  const std::size_t* transferred = read.value_or_null();
  if (transferred == nullptr) {
    record_error(result.failures, "HexDump", *read.error_if_failed());
    return;
  }
  buffer.resize(*transferred);
  result.hexdump = std::move(buffer);
  if (request.annotate) {
    annotate_blocks(request, result);
  }
}

[[nodiscard]] Result<void> collect(const DumpOptions& options, DeviceIoLock& lock,
                                   Statistics& statistics, Logger& logger, DumpResult& result) {
  if (options.hexdump.has_value()) {
    read_hexdump(lock, *options.hexdump, result);
    return {};
  }
  return probe_volume(options, lock, statistics, logger, result);
}

// --- 出力 --------------------------------------------------------------------

void render(const DumpOptions& options, const DumpResult& result, std::ostream& out) {
  if (options.format == Format::kJson) {
    JsonReporter reporter;
    reporter.render(result, options, out);
    return;
  }
  TextReporter reporter(should_colorize(options.format, ::isatty(STDOUT_FILENO) != 0,
                                        std::getenv("NO_COLOR") != nullptr));
  reporter.render(result, options, out);
}

[[nodiscard]] int exit_status(const ParseFailureLog& failures) noexcept {
  if (failures.empty()) {
    return kExitSuccess;
  }
  return kExitParseFailures;
}

[[nodiscard]] int analyse(const DumpOptions& options, TargetKind kind, OpticalDevice& device,
                          std::ostream& out, std::ostream& err) {
  Statistics statistics;
  Logger logger;
  DeviceIoLock lock(device, statistics, logger);
  DumpResult result{.media = std::nullopt,
                    .layout = std::nullopt,
                    .recorded_range = std::nullopt,
                    .session = std::nullopt,
                    .file_set = std::nullopt,
                    .tree = std::nullopt,
                    .files_referencing_unrecorded = std::nullopt,
                    .format_support = std::nullopt,
                    .xattr = std::nullopt,
                    .target_kind = kind,
                    .failures = ParseFailureLog{kMaxRecordedFailures},
                    .statistics = StatisticsView{},
                    .hexdump = {},
                    .annotated = std::nullopt};
  const Result<void> collected = collect(options, lock, statistics, logger, result);
  const Error* rejected = collected.error_if_failed();
  if (rejected != nullptr) {
    // 出力すべき対象が決まらなかった。区間を出せないため、解析結果は書き出さない。
    err << "blurayfs-dump: " << to_string(rejected->code) << ": " << rejected->detail << '\n';
    return kExitFailure;
  }
  result.statistics = statistics.snapshot();
  render(options, result, out);
  return exit_status(result.failures);
}

[[nodiscard]] const RecordedRangeMap* range_if_known(const RecordedRangeMap& range,
                                                     const DumpResult& result) {
  if (!result.recorded_range.has_value()) {
    return nullptr;
  }
  return &range;
}

void store_tree(TreeView view, DumpResult& result) {
  result.tree = std::move(view.root);
  if (result.recorded_range.has_value()) {
    result.files_referencing_unrecorded = view.files_referencing_unrecorded;
  }
}

[[nodiscard]] Error path_not_found(const std::string& path) {
  return Error{.code = ErrorCode::kNotFound,
               .sense = std::nullopt,
               .lba = std::nullopt,
               .detail = "no such path on the medium: " + path};
}

[[nodiscard]] Result<void> collect_tree(const MetadataTree& tree, const PartitionMapper& partitions,
                                        const RecordedRangeMap& range, const DumpOptions& options,
                                        DumpResult& result) {
  const RecordedRangeMap* known = range_if_known(range, result);
  if (!options.path.has_value()) {
    store_tree(build_tree_view(tree, partitions, known), result);
    return {};
  }
  const Node* root = resolve_path(tree, *options.path);
  if (root == nullptr) {
    return path_not_found(*options.path);
  }
  store_tree(build_tree_view(tree, partitions, known, *root, *options.path), result);
  return {};
}

[[nodiscard]] Result<void> collect_xattr(const MetadataTree& tree, const DumpOptions& options,
                                         Logger& logger, DumpResult& result) {
  if (!options.path.has_value()) {
    result.xattr = build_xattr_dump(tree, logger);
    return {};
  }
  const Node* node = resolve_path(tree, *options.path);
  if (node == nullptr) {
    return path_not_found(*options.path);
  }
  // 1 件だけを指定した場合は、Extended Attribute が無くても対象として出す。指定した対象に
  // 何も無かったことを、パスの綴り誤りと区別できるようにするためである。
  result.xattr =
      XattrDump{.targets = {build_xattr_target(*node, *options.path, logger)}, .scanned_files = 1};
  return {};
}

}  // namespace

Result<void> collect_file_tree(const FileTreeInputs& inputs, const DumpOptions& options,
                               DumpResult& result) {
  // 第一段階の partition mapping は走査が確定させている。ここで第二段階 (Metadata Partition の
  // 解決) を行い、以降の論理位置をすべて写せる状態にする (F-02)。
  PartitionMapper partitions(inputs.layout.partitions);
  const TreeBuildConfig config = dump_tree_build_config();
  TreeBuildPipeline pipeline(inputs.lock, inputs.range, inputs.statistics, inputs.logger, config);
  const TreeBuildWiring wiring = pipeline.wire(partitions, result.failures);
  const auto* wired = std::get_if<std::reference_wrapper<DirectoryTreeBuilder>>(&wiring);
  if (wired == nullptr) {
    const TreeBuildFailure* failure = std::get_if<TreeBuildFailure>(&wiring);
    const char* label =
        (failure->stage == TreeBuildStage::kTransferUnit) ? "TransferUnit" : "MetadataPartition";
    record_error(result.failures, label, failure->error);
    return {};
  }
  DirectoryTreeBuilder& builder = wired->get();

  const Result<FileSetInfo> file_set = builder.read_file_set(inputs.layout);
  const FileSetInfo* read = file_set.value_or_null();
  if (read == nullptr) {
    record_error(result.failures, "FileSetDescriptor", *file_set.error_if_failed());
    return {};
  }
  result.file_set = *read;
  if (!wants_tree(options.section)) {
    return {};
  }

  Result<MetadataTree> built = builder.build(inputs.layout, result.failures);
  const MetadataTree* tree = built.value_or_null();
  if (tree == nullptr) {
    record_error(result.failures, "DirectoryTree", *built.error_if_failed());
    return {};
  }
  if (options.section == Section::kXattr) {
    return collect_xattr(*tree, options, inputs.logger, result);
  }
  return collect_tree(*tree, partitions, inputs.range, options, result);
}

bool is_block_device_path(const std::string& path) {
  std::error_code code;
  return std::filesystem::is_block_file(path, code);
}

bool should_colorize(Format format, bool tty, bool no_color) noexcept {
  if (format != Format::kText) {
    return false;
  }
  if (!tty) {
    return false;
  }
  return !no_color;
}

DumpCli::DumpCli(SystemCalls& calls) noexcept : DumpCli(calls, &is_block_device_path) {}

DumpCli::DumpCli(SystemCalls& calls, DeviceDetector detect_device) noexcept
    : calls_(calls), detect_device_(detect_device) {}

Result<ParsedCommand> DumpCli::parse(int argc, const char* const* argv) {
  ParseState state;
  // ポインタ演算を書かずに済ませるため span で包む。先頭はプログラム名なので飛ばす。
  const std::span<const char* const> arguments(argv, static_cast<std::size_t>(argc));
  for (std::size_t index = 1; index < arguments.size(); ++index) {
    const Result<void> applied = apply_argument(state, std::string_view{arguments[index]});
    const Error* rejected = applied.error_if_failed();
    if (rejected != nullptr) {
      return *rejected;
    }
  }
  const Result<void> finished = finish(state);
  const Error* incomplete = finished.error_if_failed();
  if (incomplete != nullptr) {
    return *incomplete;
  }
  return std::move(state.command);
}

void DumpCli::write_usage(std::ostream& out) {
  out << "usage: blurayfs-dump [options] <device-or-image>\n"
         "       blurayfs-dump -h | --help | -V | --version\n"
         "\n"
         "options:\n"
         "  --section=<name>  vrs | anchor | vds | partition | fileset | tree\n"
         "                    | xattr | summary (default: summary)\n"
         "  --path=<path>     limit tree or xattr to one absolute path\n"
         "  --format=<name>   text | json (default: text)\n"
         "  --hexdump         dump raw blocks instead of parsing\n"
         "  --lba=<number>    first logical block to dump (requires --hexdump)\n"
         "  --count=<number>  number of logical blocks to dump (default: 1)\n"
         "  --annotate        with --hexdump, show each field of the descriptors\n"
         "  --session=<n>     read the volume of this session\n"
         "                    (default: the session blurayfs mounts)\n"
         "  --no-exclusive    do not open the device exclusively\n"
         "  -h, --help        show this message\n"
         "  -V, --version     show the version\n"
         "\n"
         "exit status:\n"
         "  0  no parse failures, or -h / -V\n"
         "  1  bad options, the target could not be opened, or the --path or --session\n"
         "     target is not on the medium (or the session list could not be read)\n"
         "  3  the target was read, but some descriptors could not be parsed\n";
}

void DumpCli::write_version(std::ostream& out) { out << "blurayfs-dump " << kVersion << '\n'; }

Result<std::unique_ptr<OpticalDevice>> DumpCli::open_device(const DumpOptions& options) {
  auto device = std::make_unique<ScsiOpticalDevice>(calls_);
  const Result<void> opened = device->open(options.target, options.exclusive);
  const Error* failure = opened.error_if_failed();
  if (failure != nullptr) {
    return *failure;
  }
  return std::unique_ptr<OpticalDevice>{std::move(device)};
}

Result<std::unique_ptr<OpticalDevice>> DumpCli::open_target(const DumpOptions& options,
                                                            TargetKind kind) {
  if (kind == TargetKind::kDevice) {
    return open_device(options);
  }
  Result<std::vector<std::byte>> image = load_image_file(options.target);
  std::vector<std::byte>* loaded = image.value_or_null();
  if (loaded == nullptr) {
    return *image.error_if_failed();
  }
  return std::unique_ptr<OpticalDevice>{std::make_unique<ImageOpticalDevice>(std::move(*loaded))};
}

int DumpCli::run(const DumpOptions& options, std::ostream& out, std::ostream& err) {
  const TargetKind kind = detect_device_(options.target) ? TargetKind::kDevice : TargetKind::kImage;
  Result<std::unique_ptr<OpticalDevice>> device = open_target(options, kind);
  std::unique_ptr<OpticalDevice>* opened = device.value_or_null();
  if (opened == nullptr) {
    const Error& error = *device.error_if_failed();
    err << "blurayfs-dump: " << to_string(error.code) << ": " << error.detail << '\n';
    return kExitFailure;
  }
  return analyse(options, kind, **opened, out, err);
}

}  // namespace blurayfs
