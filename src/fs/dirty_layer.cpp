#include "rurifs/fs/dirty_layer.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <ranges>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace rurifs {
namespace {

std::uint64_t end_after(std::uint64_t offset, std::uint64_t length) {
  return offset + std::min(length, std::numeric_limits<std::uint64_t>::max() - offset);
}

std::uint64_t end_of_step(const DirtyLayer::DirtyStep& step) {
  switch (step.kind) {
    case DirtyLayer::DirtyStep::Kind::kDiscard:
      return end_after(step.first, step.second);
    case DirtyLayer::DirtyStep::Kind::kZero:
      return step.second;
    default:
      return step.first + step.content.size();
  }
}

void add_blocks(std::set<std::uint64_t>& blocks, std::uint64_t begin, std::uint64_t end) {
  for (std::uint64_t block = begin / kEccBlockSize; block * kEccBlockSize < end; ++block) {
    blocks.insert(block);
  }
}

void append_range(std::vector<ByteRange>& ranges, std::uint64_t begin, std::uint64_t end) {
  if (begin >= end) {
    return;
  }
  if (!ranges.empty() && ranges.back().offset + ranges.back().length == begin) {
    ranges.back().length += end - begin;
    return;
  }
  ranges.push_back(ByteRange{.offset = begin, .length = end - begin});
}

// 区間から [begin, end) を除き、is_loaded ならその範囲を 1 つの区間として足す
std::vector<ByteRange> replace_range(std::span<const ByteRange> ranges, std::uint64_t begin,
                                     std::uint64_t end, bool is_loaded) {
  std::vector<ByteRange> replaced;
  for (const ByteRange& range : ranges) {
    append_range(replaced, range.offset, std::min(range.offset + range.length, begin));
  }
  if (is_loaded) {
    append_range(replaced, begin, end);
  }
  for (const ByteRange& range : ranges) {
    append_range(replaced, std::max(range.offset, end), range.offset + range.length);
  }
  return replaced;
}

bool overlaps_block(std::span<const ByteRange> ranges, std::uint64_t block) {
  const std::uint64_t begin = block * kEccBlockSize;
  const std::uint64_t end = begin + kEccBlockSize;
  return std::ranges::any_of(ranges, [begin, end](const ByteRange& range) {
    return range.offset < end && range.offset + range.length > begin;
  });
}

}  // namespace

void DirtyLayer::set_journal(JournalSink* journal) noexcept { journal_ = journal; }

DirtyLayer::WriteEffect DirtyLayer::write(Ino ino, std::uint64_t offset,
                                          std::span<const std::byte> data) {
  if (data.empty()) {
    return {};
  }
  File& file = find_or_add(ino);
  const std::scoped_lock held(file.lock);
  const bool starts_dirty = file.ranges.empty();
  put(file, offset, data);
  if (journal_ != nullptr) {
    journal_->on_write(ino, offset, data);
  }
  return WriteEffect{.starts_dirty = starts_dirty};
}

DirtyLayer::View DirtyLayer::collect(Ino ino, std::uint64_t offset, std::uint64_t size,
                                     const SnapshotSource& source) const {
  View view;
  const File* file = find(ino);
  if (file == nullptr) {
    view.snapshot = source.acquire();
    return view;
  }
  const std::uint64_t stop =
      offset + std::min(size, std::numeric_limits<std::uint64_t>::max() - offset);
  const std::scoped_lock held(file->lock);
  // 区間と同じロックの中でスナップショットを取る。書き出しは publish() の後に、このロックの中で
  // 区間を外すので、外した後の dirty 層を古いバージョンと組み合わせて見ることが無い。
  view.snapshot = source.acquire();
  view.end = end_of(*file);
  view.layout = file->layout;
  auto range = file->ranges.upper_bound(offset);
  if (range != file->ranges.begin()) {
    --range;
  }
  for (; range != file->ranges.end() && range->first < stop; ++range) {
    const std::uint64_t range_end = range->first + range->second.size();
    const std::uint64_t from = std::max(offset, range->first);
    const std::uint64_t until = std::min(stop, range_end);
    if (from >= until) {
      continue;
    }
    const auto first = range->second.begin() + static_cast<std::ptrdiff_t>(from - range->first);
    view.pieces.push_back(Piece{
        .offset = from,
        .bytes = std::vector<std::byte>(first, first + static_cast<std::ptrdiff_t>(until - from))});
  }
  return view;
}

DirtyLayer::End DirtyLayer::end_of(Ino ino, const SnapshotSource& source) const {
  const File* file = find(ino);
  if (file == nullptr) {
    return End{.end = 0, .snapshot = source.acquire()};
  }
  const std::scoped_lock held(file->lock);
  return End{.end = end_of(*file), .snapshot = source.acquire()};
}

DirtyLayer::Ranges DirtyLayer::ranges_of(Ino ino, const SnapshotSource& source) const {
  Ranges found;
  const File* file = find(ino);
  if (file == nullptr) {
    found.snapshot = source.acquire();
    return found;
  }
  const std::scoped_lock held(file->lock);
  found.snapshot = source.acquire();
  found.end = end_of(*file);
  found.layout = file->layout;
  found.covering.assign(file->covering.begin(), file->covering.end());
  found.ranges.reserve(file->ranges.size());
  for (const auto& [offset, bytes] : file->ranges) {
    found.ranges.push_back(ByteRange{.offset = offset, .length = bytes.size()});
  }
  return found;
}

DirtyLayer::Ranges DirtyLayer::apply_steps(Ranges ranges, std::span<const DirtyStep> steps) {
  std::set<std::uint64_t> covering(ranges.covering.begin(), ranges.covering.end());
  for (const DirtyStep& step : steps) {
    const std::uint64_t end = end_of_step(step);
    const bool is_loaded = step.kind != DirtyStep::Kind::kDiscard;
    ranges.ranges = replace_range(ranges.ranges, step.first, end, is_loaded);
    if (is_loaded) {
      add_blocks(covering, step.first, end);
    }
  }
  ranges.covering.clear();
  for (const std::uint64_t block : covering) {
    if (overlaps_block(ranges.ranges, block)) {
      ranges.covering.push_back(block);
    }
  }
  ranges.end =
      ranges.ranges.empty() ? 0 : ranges.ranges.back().offset + ranges.ranges.back().length;
  return ranges;
}

DirtyLayer::Next DirtyLayer::next_range(Ino ino, std::uint64_t offset,
                                        const SnapshotSource& source) const {
  Next next;
  const File* file = find(ino);
  if (file == nullptr) {
    next.snapshot = source.acquire();
    return next;
  }
  const std::scoped_lock held(file->lock);
  next.snapshot = source.acquire();
  next.end = end_of(*file);
  if (offset >= next.end) {
    return next;
  }
  auto range = file->ranges.upper_bound(offset);
  if (range != file->ranges.begin()) {
    const auto before = std::prev(range);
    if (before->first + before->second.size() > offset) {
      range = before;
    }
  }
  next.begin = range->first;
  next.stop = range->first + range->second.size();
  return next;
}

void DirtyLayer::forget(Ino ino, std::uint64_t offset, std::span<const std::byte> flushed,
                        Clock::time_point flushed_since, std::uint64_t layout) {
  File* file = find(ino);
  if (file == nullptr) {
    return;
  }
  const std::scoped_lock held(file->lock);
  if (file->layout != layout) {
    return;
  }
  const std::uint64_t removed = drop_equal(*file, offset, flushed);
  file->bytes -= removed;
  total_bytes_.fetch_sub(removed, std::memory_order_relaxed);
  const std::uint64_t end = offset + flushed.size();
  for (std::uint64_t block = offset / kEccBlockSize; block * kEccBlockSize < end; ++block) {
    if (overlaps(*file, block)) {
      file->dirtied_at.insert_or_assign(block, flushed_since);
    } else {
      touched_ecc_blocks_.fetch_sub(file->dirtied_at.erase(block), std::memory_order_relaxed);
      file->covering.erase(block);
    }
  }
}

void DirtyLayer::mark_modified(Ino ino, FileTime time) {
  File& file = find_or_add(ino);
  const std::scoped_lock held(file.lock);
  if (!file.modified.has_value() || *file.modified < time) {
    file.modified = time;
  }
}

std::optional<FileTime> DirtyLayer::modified_of(Ino ino) const {
  const File* file = find(ino);
  if (file == nullptr) {
    return std::nullopt;
  }
  const std::scoped_lock held(file->lock);
  return file->modified;
}

void DirtyLayer::edit(Ino ino, std::span<const DirtyStep> steps, SnapshotSource& source,
                      std::shared_ptr<const MetadataTree> next, std::optional<FileTime> taken,
                      const ChangeRecord* record) {
  const bool writes_record = journal_ != nullptr && record != nullptr;
  File* file = steps.empty() && !writes_record ? find(ino) : &find_or_add(ino);
  if (file == nullptr) {
    source.publish(std::move(next));
    return;
  }
  const std::scoped_lock held(file->lock);
  for (const DirtyStep& step : steps) {
    apply(*file, step);
  }
  if (!steps.empty()) {
    ++file->layout;
  }
  if (file->modified == taken) {
    file->modified.reset();
  }
  if (writes_record) {
    journal_->on_change(*record);
  }
  source.publish(std::move(next));
}

std::uint64_t DirtyLayer::layout_of(Ino ino) const {
  const File* file = find(ino);
  if (file == nullptr) {
    return 0;
  }
  const std::scoped_lock held(file->lock);
  return file->layout;
}

std::uint64_t DirtyLayer::total_bytes() const noexcept {
  return total_bytes_.load(std::memory_order_relaxed);
}

std::uint64_t DirtyLayer::touched_ecc_blocks() const noexcept {
  return touched_ecc_blocks_.load(std::memory_order_relaxed);
}

std::optional<DirtyLayer::Clock::time_point> DirtyLayer::since_of(Ino ino) const {
  const File* file = find(ino);
  if (file == nullptr) {
    return std::nullopt;
  }
  const std::scoped_lock held(file->lock);
  if (file->dirtied_at.empty()) {
    return std::nullopt;
  }
  return std::ranges::min(file->dirtied_at | std::views::values);
}

std::vector<DirtyLayer::DirtyFile> DirtyLayer::dirty_files() const {
  std::vector<std::pair<Ino, const File*>> listed;
  {
    const std::scoped_lock held(files_lock_);
    listed.reserve(files_.size());
    for (const auto& [ino, file] : files_) {
      listed.emplace_back(ino, file.get());
    }
  }
  std::vector<DirtyFile> dirty;
  for (const auto& [ino, file] : listed) {
    const std::scoped_lock held(file->lock);
    if (file->ranges.empty()) {
      continue;
    }
    dirty.push_back(DirtyFile{.ino = ino,
                              .bytes = file->bytes,
                              .since = std::ranges::min(file->dirtied_at | std::views::values)});
  }
  std::ranges::stable_sort(dirty, {}, &DirtyFile::since);
  return dirty;
}

// File は表から外さないので、files_lock_ を放した後も指す先が変わらない。
DirtyLayer::File* DirtyLayer::find(Ino ino) const {
  const std::scoped_lock held(files_lock_);
  const auto found = files_.find(ino);
  if (found == files_.end()) {
    return nullptr;
  }
  return found->second.get();
}

DirtyLayer::File& DirtyLayer::find_or_add(Ino ino) {
  const std::scoped_lock held(files_lock_);
  std::unique_ptr<File>& file = files_[ino];
  if (file == nullptr) {
    file = std::make_unique<File>();
  }
  return *file;
}

void DirtyLayer::put(File& file, std::uint64_t offset, std::span<const std::byte> data) {
  const std::uint64_t added = overlay(file, offset, data);
  file.bytes += added;
  total_bytes_.fetch_add(added, std::memory_order_relaxed);
  const Clock::time_point now = Clock::now();
  const std::uint64_t end = offset + data.size();
  for (std::uint64_t block = offset / kEccBlockSize; block * kEccBlockSize < end; ++block) {
    if (file.dirtied_at.try_emplace(block, now).second) {
      touched_ecc_blocks_.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

void DirtyLayer::apply(File& file, const DirtyStep& step) {
  switch (step.kind) {
    case DirtyStep::Kind::kDiscard:
      discard(file, step.first, step.second);
      return;
    case DirtyStep::Kind::kZero:
      put(file, step.first,
          std::vector<std::byte>(static_cast<std::size_t>(step.second - step.first)));
      cover(file, step.first, step.second);
      return;
    default:
      fill(file, step.first, step.content);
      cover(file, step.first, step.first + step.content.size());
      return;
  }
}

void DirtyLayer::cover(File& file, std::uint64_t begin, std::uint64_t end) {
  add_blocks(file.covering, begin, end);
}

void DirtyLayer::discard(File& file, std::uint64_t offset, std::uint64_t length) {
  const std::uint64_t end = end_after(offset, length);
  split_at(file, offset);
  split_at(file, end);
  std::uint64_t removed = 0;
  for (auto range = file.ranges.lower_bound(offset);
       range != file.ranges.end() && range->first < end;) {
    removed += range->second.size();
    range = file.ranges.erase(range);
  }
  file.bytes -= removed;
  total_bytes_.fetch_sub(removed, std::memory_order_relaxed);
  redate(file);
  std::erase_if(file.covering, [&file](std::uint64_t block) { return !overlaps(file, block); });
}

void DirtyLayer::fill(File& file, std::uint64_t offset, std::span<const std::byte> content) {
  const std::uint64_t end = offset + content.size();
  // 載せると表が変わるので、区間のある部分を先に集める。
  std::vector<std::pair<std::uint64_t, std::uint64_t>> covered;
  auto range = file.ranges.upper_bound(offset);
  if (range != file.ranges.begin()) {
    --range;
  }
  for (; range != file.ranges.end() && range->first < end; ++range) {
    covered.emplace_back(range->first, range->first + range->second.size());
  }
  covered.emplace_back(end, end);
  std::uint64_t cursor = offset;
  for (const auto& [first, last] : covered) {
    if (cursor < first) {
      put(file, cursor, content.subspan(cursor - offset, first - cursor));
    }
    cursor = std::max(cursor, last);
  }
}

std::uint64_t DirtyLayer::overlay(File& file, std::uint64_t offset,
                                  std::span<const std::byte> data) {
  const std::uint64_t end = offset + data.size();
  std::uint64_t cursor = offset;
  std::uint64_t added = 0;
  // 書く範囲の先頭以前に始まる最後の区間から、書く範囲に重なる区間を昇順にたどる。
  auto range = file.ranges.upper_bound(offset);
  if (range != file.ranges.begin()) {
    --range;
  }
  for (; range != file.ranges.end() && range->first < end; ++range) {
    const std::uint64_t range_end = range->first + range->second.size();
    if (range_end <= cursor) {
      continue;
    }
    if (range->first > cursor) {
      const auto gap = data.subspan(cursor - offset, range->first - cursor);
      file.ranges.emplace_hint(range, cursor, std::vector<std::byte>(gap.begin(), gap.end()));
      added += gap.size();
      cursor = range->first;
    }
    const std::uint64_t until = std::min(end, range_end);
    std::ranges::copy(data.subspan(cursor - offset, until - cursor),
                      range->second.begin() + static_cast<std::ptrdiff_t>(cursor - range->first));
    cursor = until;
  }
  if (cursor < end) {
    const auto rest = data.subspan(cursor - offset);
    file.ranges.emplace_hint(range, cursor, std::vector<std::byte>(rest.begin(), rest.end()));
    added += rest.size();
  }
  return added;
}

std::uint64_t DirtyLayer::drop_equal(File& file, std::uint64_t offset,
                                     std::span<const std::byte> flushed) {
  const std::uint64_t end = offset + flushed.size();
  // 書き出した範囲に重なる区間を先に集める。区間を分けると表が変わるため。
  std::vector<std::uint64_t> starts;
  auto range = file.ranges.upper_bound(offset);
  if (range != file.ranges.begin()) {
    --range;
  }
  for (; range != file.ranges.end() && range->first < end; ++range) {
    if (range->first + range->second.size() > offset) {
      starts.push_back(range->first);
    }
  }
  std::uint64_t removed = 0;
  for (const std::uint64_t start : starts) {
    const auto node = file.ranges.extract(start);
    removed += keep_differing(file, start, node.mapped(), offset, flushed);
  }
  return removed;
}

// 外した区間 1 つのうち、書き出した内容と違うバイトと、書き出した範囲の外のバイトを、続く部分ごとに
// 区間として戻す。戻さなかったバイト数を返す。
std::uint64_t DirtyLayer::keep_differing(File& file, std::uint64_t start,
                                         const std::vector<std::byte>& bytes, std::uint64_t offset,
                                         std::span<const std::byte> flushed) {
  const std::uint64_t end = offset + flushed.size();
  std::uint64_t removed = 0;
  std::uint64_t kept_from = 0;
  bool is_keeping = false;
  for (std::uint64_t index = 0; index <= bytes.size(); ++index) {
    const std::uint64_t position = start + index;
    const bool keeps = index < bytes.size() && (position < offset || position >= end ||
                                                bytes[index] != flushed[position - offset]);
    if (keeps && !is_keeping) {
      kept_from = index;
    }
    if (!keeps && is_keeping) {
      const auto first = bytes.begin() + static_cast<std::ptrdiff_t>(kept_from);
      file.ranges.emplace(
          start + kept_from,
          std::vector<std::byte>(first, bytes.begin() + static_cast<std::ptrdiff_t>(index)));
    }
    if (!keeps && index < bytes.size()) {
      ++removed;
    }
    is_keeping = keeps;
  }
  return removed;
}

void DirtyLayer::split_at(File& file, std::uint64_t offset) {
  auto range = file.ranges.upper_bound(offset);
  if (range == file.ranges.begin()) {
    return;
  }
  --range;
  const std::uint64_t start = range->first;
  if (start == offset || start + range->second.size() <= offset) {
    return;
  }
  std::vector<std::byte>& bytes = range->second;
  const auto cut = bytes.begin() + static_cast<std::ptrdiff_t>(offset - start);
  std::vector<std::byte> rest(cut, bytes.end());
  bytes.erase(cut, bytes.end());
  file.ranges.emplace(offset, std::move(rest));
}

void DirtyLayer::redate(File& file) {
  if (file.dirtied_at.empty()) {
    return;
  }
  Clock::time_point earliest = file.dirtied_at.begin()->second;
  for (const auto& [block, dirtied] : file.dirtied_at) {
    earliest = std::min(earliest, dirtied);
  }
  touched_ecc_blocks_.fetch_sub(file.dirtied_at.size(), std::memory_order_relaxed);
  file.dirtied_at.clear();
  for (const auto& [start, bytes] : file.ranges) {
    for (std::uint64_t block = start / kEccBlockSize; block * kEccBlockSize < start + bytes.size();
         ++block) {
      file.dirtied_at.emplace(block, earliest);
    }
  }
  touched_ecc_blocks_.fetch_add(file.dirtied_at.size(), std::memory_order_relaxed);
}

bool DirtyLayer::overlaps(const File& file, std::uint64_t block) {
  const std::uint64_t begin = block * kEccBlockSize;
  const std::uint64_t end = begin + kEccBlockSize;
  auto range = file.ranges.upper_bound(begin);
  if (range != file.ranges.begin() &&
      std::prev(range)->first + std::prev(range)->second.size() > begin) {
    return true;
  }
  return range != file.ranges.end() && range->first < end;
}

std::uint64_t DirtyLayer::end_of(const File& file) {
  if (file.ranges.empty()) {
    return 0;
  }
  const auto& last = *file.ranges.rbegin();
  return last.first + last.second.size();
}

}  // namespace rurifs
