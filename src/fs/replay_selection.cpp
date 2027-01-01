#include "rurifs/fs/replay_selection.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <utility>
#include <variant>

namespace rurifs {
namespace {

// レコードが変えた inode 番号。印は空
class ChangedInos {
 public:
  std::vector<Ino> operator()(const DataRecord& record) const { return {record.ino}; }
  std::vector<Ino> operator()(const NamespaceRecord& record) const {
    std::vector<Ino> inos = record.removed;
    for (const EntryValue& value : record.entries) {
      inos.push_back(value.directory);
    }
    for (const NodeValue& node : record.nodes) {
      inos.push_back(node.ino);
    }
    return inos;
  }
  std::vector<Ino> operator()(const AttributeRecord& record) const { return {record.ino}; }
  std::vector<Ino> operator()(const AllocateRecord& record) const { return {record.ino}; }
  std::vector<Ino> operator()(const NodeRecord& record) const { return {record.node.ino}; }
  std::vector<Ino> operator()(const BeginMarker& /*record*/) const { return {}; }
  std::vector<Ino> operator()(const StopMarker& /*record*/) const { return {}; }
  std::vector<Ino> operator()(const RecordedMarker& /*record*/) const { return {}; }
};

// inode ごとの、戻す最初の通し番号
class ReplayStart {
 public:
  // 記録した印で、記録済みの部分を除く
  void skip(const RecordedMarker& marker);
  // 戻すレコードか。戻すなら、同じ inode に関わる後のレコードも戻すようにする
  [[nodiscard]] bool takes(const Sequenced<ChangeRecord>& record);

 private:
  [[nodiscard]] std::uint64_t first_of(Ino ino) const;

  std::uint64_t first_ = 0;  // firsts_ に無い inode の、戻す最初の通し番号
  std::map<Ino, std::uint64_t> firsts_;
};

// 一度記録したものは記録済みのままなので、前の印で分かった位置より前には戻さない。
void ReplayStart::skip(const RecordedMarker& marker) {
  std::map<Ino, std::uint64_t> firsts;
  for (const UnrecordedFrom& from : marker.unrecorded) {
    firsts.insert_or_assign(from.ino, std::max(first_of(from.ino), from.first));
  }
  firsts_ = std::move(firsts);
  first_ = std::max(first_, marker.through + 1);
}

std::uint64_t ReplayStart::first_of(Ino ino) const {
  const auto found = firsts_.find(ino);
  return found == firsts_.end() ? first_ : found->second;
}

// 戻したレコードは、関わる inode をその時点の値に戻す。後のレコードを飛ばすと、記録済みの新しい値が
// 古い値に置き換わったまま残る。
bool ReplayStart::takes(const Sequenced<ChangeRecord>& record) {
  const std::vector<Ino> changed = std::visit(ChangedInos{}, record.record);
  if (std::ranges::all_of(changed,
                          [this, &record](Ino ino) { return record.sequence < first_of(ino); })) {
    return false;
  }
  for (const Ino ino : changed) {
    firsts_.insert_or_assign(ino, std::min(first_of(ino), record.sequence));
  }
  return true;
}

}  // namespace

std::vector<Sequenced<ChangeRecord>> select_replayed(std::vector<Sequenced<ChangeRecord>> records) {
  ReplayStart start;
  for (const Sequenced<ChangeRecord>& record : records) {
    const auto* marker = std::get_if<RecordedMarker>(&record.record);
    if (marker != nullptr) {
      start.skip(*marker);
    }
  }
  std::vector<Sequenced<ChangeRecord>> selected;
  for (Sequenced<ChangeRecord>& record : records) {
    if (start.takes(record)) {
      selected.push_back(std::move(record));
    }
  }
  return selected;
}

// 縮めた後に伸ばしても、縮めたサイズより後ろの内容は戻らない。
void ReplacedParts::add(const ChangeRecord& record) {
  const auto* data = std::get_if<DataRecord>(&record);
  if (data != nullptr) {
    add_range(data->ino, data->offset, data->offset + data->bytes.size());
  }
  const auto* attributes = std::get_if<AttributeRecord>(&record);
  if (attributes != nullptr && attributes->change.size.has_value()) {
    add_range(attributes->ino, *attributes->change.size, std::numeric_limits<std::uint64_t>::max());
  }
  const auto* names = std::get_if<NamespaceRecord>(&record);
  if (names != nullptr) {
    removed_.insert(names->removed.begin(), names->removed.end());
  }
}

void ReplacedParts::add_range(Ino ino, std::uint64_t begin, std::uint64_t end) {
  std::map<std::uint64_t, std::uint64_t>& ranges = ranges_[ino];
  auto next = ranges.upper_bound(begin);
  if (next != ranges.begin() && std::prev(next)->second >= begin) {
    --next;
    begin = next->first;
  }
  while (next != ranges.end() && next->first <= end) {
    end = std::max(end, next->second);
    next = ranges.erase(next);
  }
  ranges.emplace(begin, end);
}

bool ReplacedParts::removes(Ino ino) const { return removed_.contains(ino); }

std::vector<ByteRange> ReplacedParts::remaining_of(const DataRecord& record) const {
  if (removes(record.ino)) {
    return {};
  }
  const std::uint64_t end = record.offset + record.bytes.size();
  std::uint64_t begin = record.offset;
  std::vector<ByteRange> remaining;
  const auto found = ranges_.find(record.ino);
  if (found != ranges_.end()) {
    for (const auto& [replaced_begin, replaced_end] : found->second) {
      if (replaced_begin > begin && begin < end) {
        remaining.push_back(
            ByteRange{.offset = begin, .length = std::min(replaced_begin, end) - begin});
      }
      begin = std::max(begin, replaced_end);
    }
  }
  if (begin < end) {
    remaining.push_back(ByteRange{.offset = begin, .length = end - begin});
  }
  return remaining;
}

}  // namespace rurifs
