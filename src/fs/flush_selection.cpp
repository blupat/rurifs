#include "rurifs/fs/flush_selection.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace rurifs {
namespace {

bool contains(std::span<const Ino> inos, Ino ino) {
  return std::ranges::find(inos, ino) != inos.end();
}

std::set<Ino> grouped_inos(std::span<const NamespaceChange> changes) {
  std::set<Ino> grouped;
  for (const NamespaceChange& change : changes) {
    for (const EntryEdit& edit : change.edits) {
      grouped.insert(edit.directory);
    }
    grouped.insert(change.members.begin(), change.members.end());
    grouped.insert(change.removed.begin(), change.removed.end());
  }
  return grouped;
}

// 選ばなかった NamespaceChange のエントリを変えるディレクトリと members。選んだ NamespaceChange
// で記録しても、後の NamespaceChange が残る間は記録していない編集を持つ。
std::set<Ino> left_inos(std::span<const NamespaceChange> changes) {
  std::set<Ino> left;
  for (const NamespaceChange& change : changes) {
    for (const EntryEdit& edit : change.edits) {
      left.insert(edit.directory);
    }
    left.insert(change.members.begin(), change.members.end());
  }
  return left;
}

// dirty を持つファイルのうち、書いた範囲を捨てたもの（files の順）。
std::vector<Ino> dropped_files(std::span<const DirtyLayer::DirtyFile> files,
                               std::span<const Ino> dropped) {
  std::vector<Ino> chosen;
  for (const DirtyLayer::DirtyFile& file : files) {
    if (contains(dropped, file.ino)) {
      chosen.push_back(file.ino);
    }
  }
  return chosen;
}

bool matches(const FileChoiceState& state, const DirtyLayer::DirtyFile& file) {
  if (state.trigger == FlushTrigger::kInterval) {
    return file.since + state.flush_interval <= state.now || contains(state.unrecorded, file.ino);
  }
  if (state.trigger == FlushTrigger::kDirtyLimit) {
    return state.is_half_full || contains(state.requested, file.ino);
  }
  return state.trigger != FlushTrigger::kFreeEdits;
}

std::vector<Ino> matching_files(const FileChoiceState& state,
                                std::span<const DirtyLayer::DirtyFile> files) {
  std::vector<Ino> matched;
  for (const DirtyLayer::DirtyFile& file : files) {
    if (!state.unwritable.contains(file.ino) && matches(state, file)) {
      matched.push_back(file.ino);
    }
  }
  return matched;
}

// choose_edits() が選んでいる途中の状態
struct EditPick {
  CommitLoad load;
  EditChoice choice;
  std::set<Ino> chosen;
  std::uint32_t unwritten = 0;
  // 書いていないものが、WRITE(12) の数を増やしたか、上限を超えて足されたか
  bool has_unwritten_writes = false;
  std::set<Ino> blocked;  // 選ばなかった NamespaceChange が関わるノード
  std::vector<NamespaceChange> unchosen;
};

// 書いていないものを足してよいか。上限に入らない最初の 1 つは、まだ何も増やしていなければ足す。
// 書いたファイルが上限を使い切っても、ほかの編集の記録が進むようにするためである。
bool take_writes(std::span<const Ino> inos, const NamespaceChange* change, EditPick& pick) {
  const std::size_t before = pick.load.writes().total();
  if (!pick.load.add(inos, change)) {
    if (pick.has_unwritten_writes) {
      return false;
    }
    pick.load.force(inos, change);
    pick.has_unwritten_writes = true;
  }
  pick.has_unwritten_writes = pick.has_unwritten_writes || pick.load.writes().total() > before;
  return true;
}

// NamespaceChange を選べたら真。members のうち今のバージョンにあり、まだ選んでおらず、記録して
// いない編集を持つもの（作ったファイルの File Entry だけを先に記録した後の NamespaceChange では、
// そのファイルは数えない）に dirty を持つものが無く、その数が残りの枠に入れば選ぶ。
bool pick_change(const EditChoiceState& state, const NamespaceChange& change,
                 const std::set<Ino>& unrecorded, EditPick& pick) {
  std::vector<Ino> added;
  for (const Ino ino : change.members) {
    if (!state.present.contains(ino) || pick.chosen.contains(ino) || !unrecorded.contains(ino)) {
      continue;
    }
    if (state.dirty.contains(ino)) {
      return false;
    }
    added.push_back(ino);
  }
  if (pick.unwritten + added.size() > state.max_files_per_round) {
    return false;
  }
  if (!take_writes(added, &change, pick)) {
    return false;
  }
  pick.unwritten += static_cast<std::uint32_t>(added.size());
  pick.chosen.insert(added.begin(), added.end());
  pick.choice.inos.insert(pick.choice.inos.end(), added.begin(), added.end());
  pick.choice.changes.push_back(change.sequence);
  return true;
}

// 単独の列のノードを、枠が残り、dirty を持たなければ選ぶ。選ばなければ次のラウンドに回す。
void pick_single(const EditChoiceState& state, Ino ino, EditPick& pick) {
  if (pick.unwritten < state.max_files_per_round && !state.dirty.contains(ino) &&
      take_writes(std::span{&ino, 1}, nullptr, pick)) {
    pick.choice.inos.push_back(ino);
    pick.chosen.insert(ino);
    ++pick.unwritten;
    return;
  }
  pick.choice.left.push_back(ino);
}

// NamespaceChange が関わるノードを足す。
void add_touched(const NamespaceChange& change, std::set<Ino>& touched) {
  for (const EntryEdit& edit : change.edits) {
    touched.insert(edit.directory);
  }
  touched.insert(change.members.begin(), change.members.end());
  touched.insert(change.removed.begin(), change.removed.end());
}

// NamespaceChange を選ぶ。選ばなかったものと同じノードに関わる後のものは、行った順に当てるために
// 選ばない。ほかは選ぶ。同じディレクトリの内容を、何回もの記録で書き直さないためである。
void pick_or_leave(const EditChoiceState& state, const NamespaceChange& change,
                   const std::set<Ino>& unrecorded, EditPick& pick) {
  std::set<Ino> touched;
  add_touched(change, touched);
  const bool is_blocked =
      std::ranges::any_of(touched, [&pick](Ino ino) { return pick.blocked.contains(ino); });
  if (is_blocked || !pick_change(state, change, unrecorded, pick)) {
    pick.blocked.insert(touched.begin(), touched.end());
    pick.unchosen.push_back(change);
  }
}

// 単独の列と NamespaceChange の列を古い順に混ぜて選ぶ。
void pick_in_order(const EditChoiceState& state, std::span<const Ino> singles,
                   const std::map<Ino, FlushClock::time_point>& edited_since,
                   const std::set<Ino>& unrecorded, EditPick& pick) {
  std::size_t next_single = 0;
  for (const NamespaceChange& change : state.changes) {
    while (next_single < singles.size() && edited_since.at(singles[next_single]) <= change.made) {
      pick_single(state, singles[next_single], pick);
      ++next_single;
    }
    pick_or_leave(state, change, unrecorded, pick);
  }
  for (const Ino ino : singles.subspan(next_single)) {
    pick_single(state, ino, pick);
  }
}

// dirty と編集の時刻から決まる期限
std::optional<FlushClock::time_point> interval_deadline(const WakeState& state) {
  if (state.stalled.contains(FlushTrigger::kInterval)) {
    // 後に回した kInterval の条件は、まだ古くなっていない時刻が古くなったときにだけ変わる。
    std::optional<FlushClock::time_point> next;
    for (const FlushClock::time_point time : state.times) {
      const FlushClock::time_point due = time + state.flush_interval;
      if (due > state.interval_started && (!next.has_value() || due < *next)) {
        next = due;
      }
    }
    return next;
  }
  if (!state.oldest.has_value()) {
    return std::nullopt;
  }
  return *state.oldest + state.flush_interval;
}

}  // namespace

std::optional<FlushTrigger> choose_trigger(const TriggerState& state) {
  if (state.is_finishing) {
    return FlushTrigger::kUnmount;
  }
  if (state.retry.has_value()) {
    return state.retry;
  }
  if (!state.may_retry) {
    return std::nullopt;
  }
  if (state.space_need == SpaceNeed::kEdits && !state.stalled.contains(FlushTrigger::kFreeEdits)) {
    return FlushTrigger::kFreeEdits;
  }
  if (state.space_need == SpaceNeed::kAll && !state.stalled.contains(FlushTrigger::kFreeAll)) {
    return FlushTrigger::kFreeAll;
  }
  const bool limit_allowed = !state.stalled.contains(FlushTrigger::kDirtyLimit);
  if (state.is_half_full && limit_allowed) {
    return FlushTrigger::kDirtyLimit;
  }
  const bool is_due = state.oldest.has_value() && *state.oldest + state.flush_interval <= state.now;
  if (is_due && !state.stalled.contains(FlushTrigger::kInterval)) {
    return FlushTrigger::kInterval;
  }
  if (state.has_draining && limit_allowed) {
    return FlushTrigger::kDirtyLimit;
  }
  return std::nullopt;
}

std::optional<FlushClock::time_point> wake_deadline(const WakeState& state) {
  if (!state.may_retry) {
    return state.retry_after;
  }
  const std::optional<FlushClock::time_point> deadline = interval_deadline(state);
  if (!deadline.has_value() || !state.postponed_until.has_value()) {
    return deadline.has_value() ? deadline : state.postponed_until;
  }
  return std::min(*deadline, *state.postponed_until);
}
FileChoice choose_files(const FileChoiceState& state) {
  std::vector<DirtyLayer::DirtyFile> files = state.files;
  std::ranges::sort(files, {}, &DirtyLayer::DirtyFile::since);
  std::vector<Ino> chosen = dropped_files(files, state.dropped);
  for (const Ino ino : matching_files(state, files)) {
    if (!contains(state.dropped, ino)) {
      chosen.push_back(ino);
    }
  }
  FileChoice choice;
  CommitLoad load(state.limits, state.loads, state.changes);
  for (const Ino ino : chosen) {
    const std::span<const Ino> file{&ino, 1};
    if (choice.chosen.empty()) {
      load.force(file, nullptr);
      choice.chosen.push_back(ino);
    } else if (choice.chosen.size() < state.max_files_per_round && load.add(file, nullptr)) {
      choice.chosen.push_back(ino);
    } else {
      choice.deferred.push_back(ino);
    }
  }
  return choice;
}

EditChoice choose_edits(const EditChoiceState& state) {
  EditPick pick{.load = CommitLoad(state.limits, state.loads, state.changes),
                .choice = {},
                .chosen = state.written,
                .unwritten = 0,
                .has_unwritten_writes = false,
                .blocked = {},
                .unchosen = {}};
  const std::vector<Ino> written(state.written.begin(), state.written.end());
  pick.load.force(written, nullptr);
  const std::set<Ino> grouped = grouped_inos(state.changes);
  const std::set<Ino> unrecorded(state.unrecorded.begin(), state.unrecorded.end());
  std::map<Ino, FlushClock::time_point> edited_since = state.edited_since;
  // 公開した編集を on_edited() がまだ知らせていないファイルは、最も新しい編集として扱う。
  for (const Ino ino : state.unrecorded) {
    edited_since.try_emplace(ino, FlushClock::time_point::max());
  }
  std::vector<Ino> candidates = state.unrecorded;
  std::ranges::stable_sort(candidates, {},
                           [&edited_since](Ino ino) { return edited_since.at(ino); });
  std::vector<Ino> singles;
  for (const Ino ino : candidates) {
    if (pick.chosen.contains(ino)) {
      pick.choice.inos.push_back(ino);
    } else if (!grouped.contains(ino)) {
      singles.push_back(ino);
    }
  }
  pick_in_order(state, singles, edited_since, unrecorded, pick);
  const std::set<Ino> unchosen = left_inos(pick.unchosen);
  pick.choice.left.insert(pick.choice.left.end(), unchosen.begin(), unchosen.end());
  pick.choice.writes = pick.load.writes();
  return std::move(pick.choice);
}

}  // namespace rurifs
