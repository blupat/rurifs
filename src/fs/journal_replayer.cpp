#include "rurifs/fs/journal_replayer.hpp"

#include <cstddef>
#include <set>
#include <source_location>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/fs/replay_selection.hpp"

namespace rurifs {
namespace {

// レコードの対象の inode 番号
class TargetOf {
 public:
  Ino operator()(const DataRecord& record) const noexcept { return record.ino; }
  Ino operator()(const NamespaceRecord& record) const noexcept {
    return record.entries.empty() ? 0 : record.entries.front().directory;
  }
  Ino operator()(const AttributeRecord& record) const noexcept { return record.ino; }
  Ino operator()(const AllocateRecord& record) const noexcept { return record.ino; }
  Ino operator()(const NodeRecord& record) const noexcept { return record.node.ino; }
  Ino operator()(const BeginMarker& /*record*/) const noexcept { return 0; }
  Ino operator()(const StopMarker& /*record*/) const noexcept { return 0; }
  Ino operator()(const RecordedMarker& /*record*/) const noexcept { return 0; }
};

// メタデータの見込み。Metadata File を伸ばす単位と、1 ECC ブロックに入る、変えた名前とノードの数
constexpr std::uint64_t kMetadataMargin = 16;
constexpr std::uint64_t kEditsPerMetadataEccBlock = 16;

DataRecord part_of(const DataRecord& record, const ByteRange& part) {
  const std::span<const std::byte> bytes =
      std::span{record.bytes}.subspan(part.offset - record.offset, part.length);
  return DataRecord{
      .ino = record.ino, .offset = part.offset, .bytes = {bytes.begin(), bytes.end()}};
}

// 戻すレコードが使う ECC ブロックの数。書き込まれたデータは touch() で足す
class ReplayDemand {
 public:
  explicit ReplayDemand(std::uint64_t room) noexcept : room_(room) {}

  void touch(Ino ino, std::uint64_t offset, std::uint64_t length) {
    if (length / kEccBlockSize > room_) {
      others_ += room_ + 1;
      return;
    }
    for (std::uint64_t block = offset / kEccBlockSize; block * kEccBlockSize < offset + length;
         ++block) {
      touched_.emplace(ino, block);
    }
  }

  // サイズか領域を変えるレコードがあったか。その後は、ディスクと同じ内容にも場所が要る
  [[nodiscard]] bool is_edited(Ino ino) const { return edited_.contains(ino); }
  [[nodiscard]] std::uint64_t ecc_blocks() const {
    return touched_.size() + others_ + kMetadataMargin + (edits_ / kEditsPerMetadataEccBlock);
  }

  // 書き込まれたデータのほかのレコードの分を足す
  void add(const ChangeRecord& record) {
    const auto* names = std::get_if<NamespaceRecord>(&record);
    if (names != nullptr) {
      edits_ += names->entries.size() + names->nodes.size();
    }
    const auto* node = std::get_if<NodeRecord>(&record);
    if (node != nullptr) {
      others_ += (node->node.spaces.icb.size() + kEccBlockSize - 1) / kEccBlockSize;
    }
    const auto* attributes = std::get_if<AttributeRecord>(&record);
    if (attributes != nullptr && attributes->change.size.has_value()) {
      edited_.insert(attributes->ino);
      others_ += kEdgeEccBlocks;
    }
    const auto* range = std::get_if<AllocateRecord>(&record);
    if (range != nullptr) {
      edited_.insert(range->ino);
      touch(range->ino, range->offset, range->length);
      others_ += kEdgeEccBlocks;
    }
  }

 private:
  // サイズか領域を変えると、前の終わりと新しい終わりの区切りにゼロを載せることがある
  static constexpr std::uint64_t kEdgeEccBlocks = 2;

  std::uint64_t room_;
  std::set<std::pair<Ino, std::uint64_t>> touched_;
  std::set<Ino> edited_;
  std::uint64_t others_ = 0;
  std::uint64_t edits_ = 0;  // 変えた名前とノードの数
};

}  // namespace

Ino target_of(const ChangeRecord& record) { return std::visit(TargetOf{}, record); }

JournalReplayer::JournalReplayer(FileSystem& filesystem, FileEditor& files,
                                 NamespaceEditor& namespaces, XattrEditor& xattrs, Flusher& flusher,
                                 SpaceAccount& space, Logger& logger) noexcept
    : fs_(filesystem),
      files_(files),
      namespaces_(namespaces),
      xattrs_(xattrs),
      flusher_(flusher),
      space_(space),
      logger_(logger) {}

void JournalReplayer::note_failure(const Sequenced<ChangeRecord>& record,
                                   const std::string& reason) {
  const std::string message = "cannot replay the journal record " +
                              std::to_string(record.sequence) + " (inode " +
                              std::to_string(target_of(record.record)) + "): " + reason;
  if (outcome_.failed == 0) {
    outcome_.first_failure = message;
  }
  ++outcome_.failed;
  if (logger_.enabled(LogLevel::kWarn)) {
    logger_.log(LogLevel::kWarn, std::source_location::current(), message);
  }
}

// 書き込まれたデータの全体が、使える空きに入らないことがあるか。1 つのレコードが触れる ECC
// ブロックは、 長さから求めた数より 1 つまで多い。
bool JournalReplayer::may_run_short(std::span<const Sequenced<ChangeRecord>> records) {
  std::uint64_t ecc_blocks = 0;
  for (const Sequenced<ChangeRecord>& record : records) {
    const auto* data = std::get_if<DataRecord>(&record.record);
    if (data != nullptr) {
      ecc_blocks += (data->bytes.size() / kEccBlockSize) + 2;
    }
  }
  return ecc_blocks * kLogicalBlocksPerEccBlock > space_.free_blocks();
}

// レコードごとに、後のレコードの後にも残る部分と、後でファイルが除かれるかを求める。
std::vector<JournalReplayer::Outlook> JournalReplayer::outlook_of(
    std::span<const Sequenced<ChangeRecord>> records) {
  ReplacedParts parts;
  std::vector<Outlook> outlook(records.size());
  for (std::size_t index = records.size(); index > 0; --index) {
    const ChangeRecord& record = records[index - 1].record;
    const auto* data = std::get_if<DataRecord>(&record);
    if (data != nullptr) {
      outlook[index - 1].remaining = parts.remaining_of(*data);
    }
    outlook[index - 1].is_removed_later = parts.removes(target_of(record));
    parts.add(record);
  }
  return outlook;
}

// 最後まで残る内容だけを載せれば、すべてのレコードが使える空きに入るか。何も載せないうちに呼ぶ。
// 真を返して入らないと内容が失われるので、多めに数える。
bool JournalReplayer::fits_when_skipping(std::span<const Sequenced<ChangeRecord>> records,
                                         std::span<const Outlook> outlook) {
  const std::uint64_t room = space_.free_blocks() / kLogicalBlocksPerEccBlock;
  ReplayDemand demand(room);
  for (std::size_t index = 0; index < records.size(); ++index) {
    const auto* data = std::get_if<DataRecord>(&records[index].record);
    if (data == nullptr) {
      demand.add(records[index].record);
      continue;
    }
    for (const ByteRange& part : outlook[index].remaining) {
      if (demand.is_edited(data->ino) || !is_already_there(part_of(*data, part))) {
        demand.touch(data->ino, part.offset, part.length);
      }
    }
  }
  return demand.ecc_blocks() <= room;
}

Result<void> JournalReplayer::write_parts(const DataRecord& record,
                                          std::span<const ByteRange> parts) {
  for (const ByteRange& part : parts) {
    Result<void> outcome = (*this)(part_of(record, part));
    if (outcome.error_if_failed() != nullptr) {
      return outcome;
    }
  }
  return {};
}

// 後で無くなる内容まで順に載せると、最後の状態は空きに入るのに、途中で入らなくなることがある。
// すべて入ると分かっているときだけ飛ばす。途中でやめるときに飛ばすと、置き換えるはずのレコードを
// 戻さないので、ファイルの内容が失われる。
ReplayOutcome JournalReplayer::replay(std::span<const Sequenced<ChangeRecord>> records,
                                      std::span<const DirectoryName> second_names) {
  outcome_.second_names.assign(second_names.begin(), second_names.end());
  space_.set_restoring(true);
  const std::vector<Outlook> outlook = outlook_of(records);
  compares_ = may_run_short(records);
  const bool skips = compares_ && fits_when_skipping(records, outlook);
  std::size_t replayed = 0;
  bool has_room = true;
  for (std::size_t index = 0; index < records.size(); ++index) {
    const Sequenced<ChangeRecord>& record = records[index];
    if (!has_room) {
      // 後ろの操作だけを戻すと、ディスクに残っていたファイルを壊すことがある。
      note_failure(record, "an earlier record did not fit in the free space");
      continue;
    }
    const auto* data = skips ? std::get_if<DataRecord>(&record.record) : nullptr;
    const Result<void> outcome = data != nullptr ? write_parts(*data, outlook[index].remaining)
                                                 : std::visit(*this, record.record);
    const Error* failed = outcome.error_if_failed();
    if (failed == nullptr) {
      ++replayed;
    } else if (!outlook[index].is_removed_later || failed->code != ErrorCode::kNotFound) {
      // 後で除かれるファイルは、除いたことが記録済みなら、もう無い。
      note_failure(record, failed->detail);
      has_room = failed->code != ErrorCode::kNoSpace;
    }
  }
  space_.set_restoring(false);
  if (logger_.enabled(LogLevel::kInfo)) {
    logger_.log(LogLevel::kInfo, std::source_location::current(),
                "replayed the journal: " + std::to_string(replayed) + " records, " +
                    std::to_string(written_files_.size()) + " files written, " +
                    std::to_string(written_bytes_) + " bytes");
  }
  outcome_.is_complete = has_room;
  return outcome_;
}

// 最後の記録が、記録した印を書く前に止まると、記録済みの書き込みも戻す。空きが少ないときに同じ内容を
// もう一度載せると、まだ記録していないものが入らなくなる。
bool JournalReplayer::is_already_there(const DataRecord& record) {
  std::vector<std::byte> current(record.bytes.size());
  const Result<std::size_t> read = fs_.read_file(record.ino, record.offset, current);
  const std::size_t* filled = read.value_or_null();
  return filled != nullptr && *filled == current.size() && current == record.bytes;
}

Result<void> JournalReplayer::operator()(const DataRecord& record) {
  if (compares_ && is_already_there(record)) {
    return {};
  }
  const Result<FileSystem::WriteOutcome> written =
      fs_.write_file(record.ino, record.offset, record.bytes);
  const FileSystem::WriteOutcome* outcome = written.value_or_null();
  if (outcome == nullptr) {
    return *written.error_if_failed();
  }
  written_files_.insert(record.ino);
  written_bytes_ += outcome->written;
  flusher_.on_written(outcome->effect);
  return {};
}

Result<void> JournalReplayer::operator()(const NamespaceRecord& record) {
  const Result<void> replayed = namespaces_.replay(record);
  const Error* failed = replayed.error_if_failed();
  if (failed != nullptr) {
    return *failed;
  }
  for (const NodeValue& node : record.nodes) {
    flusher_.on_edited(node.ino);
  }
  for (const EntryValue& entry : record.entries) {
    std::erase(outcome_.second_names,
               DirectoryName{.directory = entry.directory, .name = entry.name});
  }
  return {};
}

Result<void> JournalReplayer::operator()(const AttributeRecord& record) {
  const Result<InodeAttr> changed = files_.set_attributes(record.ino, record.change);
  const Error* failed = changed.error_if_failed();
  if (failed != nullptr) {
    return *failed;
  }
  flusher_.on_edited(record.ino);
  return {};
}

Result<void> JournalReplayer::operator()(const AllocateRecord& record) {
  const Result<void> allocated =
      files_.allocate(record.ino, record.mode, record.offset, record.length);
  const Error* failed = allocated.error_if_failed();
  if (failed != nullptr) {
    return *failed;
  }
  flusher_.on_edited(record.ino);
  return {};
}

Result<void> JournalReplayer::operator()(const NodeRecord& record) {
  const Result<void> replayed = xattrs_.replay(record);
  const Error* failed = replayed.error_if_failed();
  if (failed != nullptr) {
    return *failed;
  }
  flusher_.on_edited(record.node.ino);
  return {};
}

Result<void> JournalReplayer::operator()(const BeginMarker& /*record*/) { return {}; }

Result<void> JournalReplayer::operator()(const StopMarker& /*record*/) { return {}; }

Result<void> JournalReplayer::operator()(const RecordedMarker& /*record*/) { return {}; }

}  // namespace rurifs
