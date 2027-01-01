#include "rurifs/dump/journal_report.hpp"

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/device/file_calls.hpp"
#include "rurifs/dump/dump_cli.hpp"
#include "rurifs/dump/json_writer.hpp"
#include "rurifs/fs/journal_format.hpp"
#include "rurifs/fs/journal_store.hpp"

namespace rurifs {
namespace {

constexpr std::size_t kKeyNameLength = 32;
constexpr std::string_view kRejectedInfix = ".rejected-";

// 1 レコードの欄 1 つ
struct Field {
  using Value = std::variant<std::uint64_t, bool, std::string, std::vector<std::string>>;

  Field(std::string field_name, Value field_value)
      : name(std::move(field_name)), value(std::move(field_value)) {}

  std::string name;
  Value value;
};

// 1 レコードの表示
struct Line {
  std::uint64_t sequence = 0;
  std::string kind;
  std::vector<Field> fields;
};

std::uint64_t blocks_in(const std::vector<BlockRange>& ranges) {
  std::uint64_t blocks = 0;
  for (const BlockRange& range : ranges) {
    blocks += range.block_count;
  }
  return blocks;
}

// 空きに戻す候補のブロックの数の欄を足す
void append_candidates(Line& line, const BlockCandidates& candidates) {
  line.fields.emplace_back("physical_blocks", blocks_in(candidates.physical));
  line.fields.emplace_back("metadata_blocks", blocks_in(candidates.metadata));
}

std::string stop_reason_name(StopReason reason) {
  if (reason == StopReason::kLimit) {
    return "limit";
  }
  return reason == StopReason::kHostIo ? "host_io" : "not_replayed";
}

std::string mode_name(FallocateMode mode) {
  switch (mode) {
    case FallocateMode::kReserve:
      return "reserve";
    case FallocateMode::kReserveKeepSize:
      return "reserve_keep_size";
    case FallocateMode::kPunchHole:
      return "punch_hole";
    case FallocateMode::kZeroRange:
      return "zero";
    case FallocateMode::kZeroRangeKeepSize:
      return "zero_keep_size";
    default:
      return "unsupported";
  }
}

std::vector<std::string> changed_names(const AttrChange& change) {
  std::vector<std::string> names;
  if (change.size.has_value()) {
    names.emplace_back("size");
  }
  if (change.mode.has_value()) {
    names.emplace_back("mode");
  }
  if (change.uid.has_value()) {
    names.emplace_back("uid");
  }
  if (change.gid.has_value()) {
    names.emplace_back("gid");
  }
  if (change.access.has_value()) {
    names.emplace_back("atime");
  }
  if (change.modify.has_value()) {
    names.emplace_back("mtime");
  }
  return names;
}

// レコードの種類ごとの表示の欄
class Describe {
 public:
  Line operator()(const DataRecord& record) const {
    return Line{.sequence = 0,
                .kind = "data",
                .fields = {{"ino", record.ino},
                           {"offset", record.offset},
                           {"length", std::uint64_t{record.bytes.size()}}}};
  }
  Line operator()(const NamespaceRecord& record) const {
    return Line{.sequence = 0,
                .kind = "namespace",
                .fields = {{"entries", std::uint64_t{record.entries.size()}},
                           {"nodes", std::uint64_t{record.nodes.size()}},
                           {"removed", std::uint64_t{record.removed.size()}}}};
  }
  Line operator()(const AttributeRecord& record) const {
    return Line{.sequence = 0,
                .kind = "attributes",
                .fields = {{"ino", record.ino}, {"changed", changed_names(record.change)}}};
  }
  Line operator()(const AllocateRecord& record) const {
    return Line{.sequence = 0,
                .kind = "allocate",
                .fields = {{"ino", record.ino},
                           {"mode", mode_name(record.mode)},
                           {"offset", record.offset},
                           {"length", record.length}}};
  }
  Line operator()(const NodeRecord& record) const {
    return Line{.sequence = 0, .kind = "node", .fields = {{"ino", record.node.ino}}};
  }
  Line operator()(const BeginMarker& record) const {
    return Line{.sequence = 0, .kind = "begin", .fields = {{"resumed", record.is_resumed}}};
  }
  Line operator()(const StopMarker& record) const {
    return Line{
        .sequence = 0, .kind = "stop", .fields = {{"reason", stop_reason_name(record.reason)}}};
  }
  Line operator()(const RecordedMarker& record) const {
    return Line{.sequence = 0,
                .kind = "recorded",
                .fields = {{"through", record.through},
                           {"unrecorded", std::uint64_t{record.unrecorded.size()}}}};
  }
  Line operator()(const StateRecord& record) const {
    Line line{.sequence = 0,
              .kind = "state",
              .fields = {{"blocks", std::uint64_t{record.blocks.size()}}}};
    if (record.recorded_blocks.has_value()) {
      line.fields.emplace_back("recorded_blocks", *record.recorded_blocks);
    }
    line.fields.emplace_back("applicable", record.is_applicable);
    if (!record.candidates.empty()) {
      append_candidates(line, record.candidates);
    }
    return line;
  }
  Line operator()(const AppendNotice& record) const {
    return Line{.sequence = 0,
                .kind = "append",
                .fields = {{"lba", record.first}, {"blocks", std::uint64_t{record.blocks}}}};
  }
  Line operator()(const OverwriteRecord& record) const {
    Line line{.sequence = 0,
              .kind = "overwrite",
              .fields = {{"ecc_blocks", std::uint64_t{record.images.size()}}}};
    if (!record.images.empty()) {
      line.fields.emplace_back("lba", record.images.front().lba);
    }
    return line;
  }
  Line operator()(const CandidateRecord& record) const {
    Line line{.sequence = 0, .kind = "candidates", .fields = {}};
    append_candidates(line, record.added);
    return line;
  }
};

// テキストの欄の値
class TextValue {
 public:
  std::string operator()(std::uint64_t value) const { return std::to_string(value); }
  std::string operator()(bool value) const { return value ? "yes" : "no"; }
  std::string operator()(const std::string& value) const { return value; }
  std::string operator()(const std::vector<std::string>& values) const {
    std::string joined;
    for (const std::string& value : values) {
      joined += joined.empty() ? value : "," + value;
    }
    return joined;
  }
};

// JSON の欄の値
class JsonValue {
 public:
  JsonValue(ObjectScope& object, const std::string& name) noexcept : object_(object), name_(name) {}
  void operator()(std::uint64_t value) const { object_.entry(name_, value); }
  void operator()(bool value) const { object_.entry(name_, value); }
  void operator()(const std::string& value) const { object_.entry(name_, value); }
  void operator()(const std::vector<std::string>& values) const {
    ArrayScope array = object_.array(name_);
    for (const std::string& value : values) {
      array.value(value);
    }
  }

 private:
  ObjectScope& object_;
  const std::string& name_;
};

template <typename Record>
std::vector<Line> lines_of(const std::vector<Sequenced<Record>>& records) {
  std::vector<Line> lines;
  for (const Sequenced<Record>& record : records) {
    Line line = std::visit(Describe{}, record.record);
    line.sequence = record.sequence;
    lines.push_back(std::move(line));
  }
  return lines;
}

void write_text(std::ostream& out, const std::string& directory, const std::vector<Line>& changes,
                const std::vector<Line>& discs) {
  out << "journal: " << directory << '\n';
  for (const auto& [title, lines] : {std::pair{"changes", &changes}, std::pair{"disc", &discs}}) {
    out << title << ":\n";
    for (const Line& line : *lines) {
      out << "  #" << line.sequence << ' ' << line.kind;
      for (const Field& field : line.fields) {
        out << ' ' << field.name << '=' << std::visit(TextValue{}, field.value);
      }
      out << '\n';
    }
  }
}

void write_lines(ObjectScope& root, std::string_view name, const std::vector<Line>& lines) {
  ArrayScope array = root.array(name);
  for (const Line& line : lines) {
    ObjectScope object = array.object();
    object.entry("sequence", line.sequence);
    object.entry("kind", line.kind);
    for (const Field& field : line.fields) {
      std::visit(JsonValue{object, field.name}, field.value);
    }
  }
}

void write_json(std::ostream& out, const std::string& directory, const std::vector<Line>& changes,
                const std::vector<Line>& discs) {
  {
    JsonWriter writer(out);
    ObjectScope root = writer.object();
    root.entry("journal", directory);
    write_lines(root, "changes", changes);
    write_lines(root, "disc", discs);
  }
  out << '\n';
}

// 1 本のログの全 .seg を読む。先頭が合わなければ値が無い
template <typename Record, typename Decode>
std::optional<std::vector<Sequenced<Record>>> read_records(JournalStore& store, JournalLog log,
                                                           const JournalKey& key, Decode decode) {
  const Result<std::vector<std::vector<std::byte>>> read = store.read_log(log);
  const std::vector<std::vector<std::byte>>* segments = read.value_or_null();
  if (segments == nullptr) {
    return std::nullopt;
  }
  std::vector<Sequenced<Record>> records;
  for (const std::vector<std::byte>& segment : *segments) {
    const Result<std::vector<Sequenced<Record>>> decoded = decode(segment, key);
    const std::vector<Sequenced<Record>>* values = decoded.value_or_null();
    if (values == nullptr) {
      return std::nullopt;
    }
    records.insert(records.end(), values->begin(), values->end());
  }
  return records;
}

}  // namespace

std::optional<JournalKey> journal_key_of_directory(std::string_view name) {
  const std::string_view key_text = name.substr(0, name.find(kRejectedInfix));
  if (key_text.size() != kKeyNameLength) {
    return std::nullopt;
  }
  JournalKey key{};
  for (std::size_t index = 0; index < key.size(); ++index) {
    std::uint8_t value = 0;
    const std::string_view digits = key_text.substr(index * 2, 2);
    const char* const last = std::to_address(digits.end());
    const auto [end, error] = std::from_chars(std::to_address(digits.begin()), last, value, 16);
    if (error != std::errc{} || end != last) {
      return std::nullopt;
    }
    key.at(index) = std::byte{value};
  }
  return key;
}

int report_journal(const std::string& directory, Format format, std::ostream& out,
                   std::ostream& err) {
  const std::filesystem::path path = std::filesystem::path(directory).lexically_normal();
  const std::string name =
      (path.has_filename() ? path.filename() : path.parent_path().filename()).string();
  const std::optional<JournalKey> key = journal_key_of_directory(name);
  std::error_code ignored;
  if (!key.has_value() || !std::filesystem::is_directory(path, ignored)) {
    err << "rurifs-dump: not a journal directory: " << directory << '\n';
    return kExitFailure;
  }
  PosixFileCalls calls;
  Logger quiet;
  JournalStore store(calls, quiet, path.parent_path().string(), 0);
  store.open_for_reading(directory, *key);
  const std::optional<std::vector<Sequenced<ChangeRecord>>> changes =
      read_records<ChangeRecord>(store, JournalLog::kChanges, *key, decode_changes);
  const std::optional<std::vector<Sequenced<DiscRecord>>> discs =
      read_records<DiscRecord>(store, JournalLog::kDisc, *key, decode_discs);
  if (!changes.has_value() || !discs.has_value()) {
    err << "rurifs-dump: the journal cannot be read: " << directory << '\n';
    return kExitFailure;
  }
  if (format == Format::kJson) {
    write_json(out, directory, lines_of(*changes), lines_of(*discs));
  } else {
    write_text(out, directory, lines_of(*changes), lines_of(*discs));
  }
  return kExitSuccess;
}

}  // namespace rurifs
