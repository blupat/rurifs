#include "rurifs/fs/flush_selection.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/commit_load.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/flush_plan.hpp"
#include "rurifs/fs/tree_writer.hpp"

namespace rurifs {
namespace {

constexpr std::chrono::seconds kInterval{300};
constexpr int kSeeds = 1000;
constexpr Ino kFirstIno = 2;
constexpr Ino kLastIno = 40;

FlushClock::time_point at(int seconds) {
  return FlushClock::time_point{} + std::chrono::seconds{seconds};
}

TriggerState idle_trigger() {
  TriggerState state;
  state.now = at(1000);
  state.flush_interval = kInterval;
  return state;
}

WakeState idle_wake() {
  WakeState state;
  state.interval_started = at(1000);
  state.flush_interval = kInterval;
  return state;
}

bool contains(std::span<const Ino> inos, Ino ino) {
  return std::ranges::find(inos, ino) != inos.end();
}

// 種ごとに決まる、乱数で作る状態の材料。
class RandomInput {
 public:
  explicit RandomInput(std::uint32_t seed) : random_(seed) {}

  bool chance(int percent) { return pick(100) < percent; }

  int pick(int count) { return std::uniform_int_distribution<int>{0, count - 1}(random_); }

  Ino any_ino() {
    return static_cast<Ino>(std::uniform_int_distribution<Ino>{kFirstIno, kLastIno}(random_));
  }

  // それぞれの inode 番号を percent の割合で含む集合。
  std::vector<Ino> some_inos(int percent) {
    std::vector<Ino> inos;
    for (Ino ino = kFirstIno; ino <= kLastIno; ++ino) {
      if (chance(percent)) {
        inos.push_back(ino);
      }
    }
    return inos;
  }

  std::vector<NamespaceChange> changes() {
    std::vector<NamespaceChange> made;
    const int count = pick(9);
    for (int index = 0; index < count; ++index) {
      NamespaceChange change;
      change.sequence = static_cast<std::uint64_t>(index) + 1;
      change.made = at(100 + (10 * index));
      const Ino directory = any_ino();
      change.edits.push_back(EntryEdit{.directory = directory, .name = "n", .entry = std::nullopt});
      change.members.push_back(directory);
      for (int member = pick(4); member > 0; --member) {
        change.members.push_back(any_ino());
      }
      // NamespaceEditor::publish() と同じく、members を重ねない。
      std::ranges::sort(change.members);
      const auto duplicates = std::ranges::unique(change.members);
      change.members.erase(duplicates.begin(), duplicates.end());
      made.push_back(change);
    }
    return made;
  }

  std::vector<DirtyLayer::DirtyFile> files(std::span<const Ino> inos) {
    std::vector<DirtyLayer::DirtyFile> made;
    made.reserve(inos.size());
    for (const Ino ino : inos) {
      made.push_back(DirtyLayer::DirtyFile{.ino = ino,
                                           .bytes = static_cast<std::uint64_t>(1 + pick(1000)),
                                           .since = at(pick(1000))});
    }
    return made;
  }

 private:
  std::mt19937 random_;
};

std::vector<Ino> all_of(const FileChoice& choice) {
  std::vector<Ino> inos;
  inos.reserve(choice.chosen.size() + choice.deferred.size());
  inos.insert(inos.end(), choice.chosen.begin(), choice.chosen.end());
  inos.insert(inos.end(), choice.deferred.begin(), choice.deferred.end());
  return inos;
}

bool has_no_duplicates(std::vector<Ino> inos) {
  std::ranges::sort(inos);
  return std::ranges::adjacent_find(inos) == inos.end();
}

// File Entry が ECC ブロック `ecc` にあり、新しく置くものが無いノード
NodeLoad entry_in(std::uint64_t ecc) {
  return NodeLoad{.entry_block = ecc, .pieces = {}, .list_blocks = 0};
}

FileChoiceState random_file_state(RandomInput& input, FlushTrigger trigger) {
  FileChoiceState state;
  state.trigger = trigger;
  const std::vector<Ino> dirty = input.some_inos(40);
  state.files = input.files(dirty);
  state.requested = input.some_inos(10);
  state.dropped = input.some_inos(10);
  state.unrecorded = input.some_inos(50);
  for (const Ino ino : input.some_inos(10)) {
    state.unwritable.insert(ino);
  }
  state.now = at(1000);
  state.flush_interval = std::chrono::seconds{input.pick(1000)};
  state.max_files_per_round = static_cast<std::uint32_t>(1 + input.pick(8));
  state.is_half_full = input.chance(50);
  for (const Ino ino : input.some_inos(50)) {
    state.loads.emplace(ino, entry_in(static_cast<std::uint64_t>(input.pick(20))));
  }
  state.limits.max_writes = static_cast<std::uint32_t>(input.pick(4));
  state.limits.run_ecc_blocks = static_cast<std::uint32_t>(1 + input.pick(4));
  return state;
}

bool matches_trigger(const FileChoiceState& state, const DirtyLayer::DirtyFile& file) {
  if (state.trigger == FlushTrigger::kDirtyLimit) {
    return state.is_half_full || contains(state.requested, file.ino);
  }
  if (state.trigger == FlushTrigger::kInterval) {
    return file.since + state.flush_interval <= state.now || contains(state.unrecorded, file.ino);
  }
  return true;
}

EditChoiceState random_edit_state(RandomInput& input) {
  EditChoiceState state;
  for (const Ino ino : input.some_inos(20)) {
    state.written.insert(ino);
  }
  state.unrecorded = input.some_inos(50);
  state.changes = input.changes();
  for (const Ino ino : input.some_inos(40)) {
    state.edited_since.emplace(ino, at(input.pick(200)));
  }
  for (const Ino ino : input.some_inos(90)) {
    state.present.insert(ino);
  }
  for (const Ino ino : input.some_inos(30)) {
    state.dirty.insert(ino);
  }
  state.max_files_per_round = static_cast<std::uint32_t>(1 + input.pick(8));
  return state;
}

bool is_chosen(const EditChoice& choice, const NamespaceChange& change) {
  return contains(choice.changes, change.sequence);
}

// NamespaceChange が変えるディレクトリ・members・除くノード。
std::set<Ino> touched_by(const NamespaceChange& change) {
  std::set<Ino> touched(change.members.begin(), change.members.end());
  touched.insert(change.removed.begin(), change.removed.end());
  for (const EntryEdit& edit : change.edits) {
    touched.insert(edit.directory);
  }
  return touched;
}

// 選んだ NamespaceChange のどれも、選ばなかった先のものと同じノードに関わらないか。
bool keeps_order(const EditChoiceState& state, const EditChoice& choice) {
  std::set<Ino> blocked;
  for (const NamespaceChange& change : state.changes) {
    const std::set<Ino> touched = touched_by(change);
    if (!is_chosen(choice, change)) {
      blocked.insert(touched.begin(), touched.end());
    } else if (std::ranges::any_of(touched,
                                   [&blocked](Ino ino) { return blocked.contains(ino); })) {
      return false;
    }
  }
  return true;
}

// 選んだ NamespaceChange のどれも、書いていない dirty を持つ記録していない members を含まないか。
bool has_no_unwritten_dirty(const EditChoiceState& state, const EditChoice& choice) {
  for (const NamespaceChange& change : state.changes) {
    for (const Ino ino : change.members) {
      if (is_chosen(choice, change) && state.present.contains(ino) &&
          contains(state.unrecorded, ino) && state.dirty.contains(ino) &&
          !state.written.contains(ino)) {
        return false;
      }
    }
  }
  return true;
}

// 選ばなかった NamespaceChange の members とエントリを変えるディレクトリが left にあるか。
bool leaves_unchosen(const EditChoiceState& state, const EditChoice& choice) {
  for (const NamespaceChange& change : state.changes) {
    if (is_chosen(choice, change)) {
      continue;
    }
    for (const Ino ino : change.members) {
      if (!contains(choice.left, ino)) {
        return false;
      }
    }
    for (const EntryEdit& edit : change.edits) {
      if (!contains(choice.left, edit.directory)) {
        return false;
      }
    }
  }
  return true;
}

std::size_t unwritten_count(const EditChoiceState& state, const EditChoice& choice) {
  return static_cast<std::size_t>(std::ranges::count_if(
      choice.inos, [&state](Ino ino) { return !state.written.contains(ino); }));
}

// TU-92-01
TEST(FlushSelectionTest, ChoosesTheUnmountWhileFinishing) {
  TriggerState state = idle_trigger();
  state.is_finishing = true;
  state.is_half_full = true;
  state.stalled = {FlushTrigger::kUnmount};

  EXPECT_EQ(choose_trigger(state), FlushTrigger::kUnmount);
}

// TU-92-04
TEST(FlushSelectionTest, ChoosesNothingBeforeTheRetryTime) {
  TriggerState state = idle_trigger();
  state.may_retry = false;
  state.is_half_full = true;

  EXPECT_EQ(choose_trigger(state), std::nullopt);
}

// TU-92-05
TEST(FlushSelectionTest, ChoosesTheCarriedOverFilesWhenTheIntervalIsStalled) {
  TriggerState state = idle_trigger();
  state.oldest = at(0);
  state.stalled = {FlushTrigger::kInterval};
  state.has_draining = true;

  EXPECT_EQ(choose_trigger(state), FlushTrigger::kDirtyLimit);
}

// TU-92-06
TEST(FlushSelectionTest, ChoosesNothingWithoutAnyCondition) {
  TriggerState state = idle_trigger();
  state.oldest = at(900);

  EXPECT_EQ(choose_trigger(state), std::nullopt);
}

// TU-92-07
TEST(FlushSelectionTest, WakesAtTheRetryTimeAfterAFailure) {
  WakeState state = idle_wake();
  state.may_retry = false;
  state.retry_after = at(1200);
  state.oldest = at(0);

  EXPECT_EQ(wake_deadline(state), at(1200));
}

// TU-92-08
TEST(FlushSelectionTest, WakesWhenTheOldestEditIsDue) {
  WakeState state = idle_wake();
  state.oldest = at(800);

  EXPECT_EQ(wake_deadline(state), at(1100));
}

// TU-92-09
TEST(FlushSelectionTest, WakesAtTheNextDueTimeWhenTheIntervalIsStalled) {
  WakeState state = idle_wake();
  state.oldest = at(100);
  state.times = {at(100), at(900), at(800), at(950)};
  state.stalled = {FlushTrigger::kInterval};

  EXPECT_EQ(wake_deadline(state), at(1100));
}

// TU-92-10
TEST(FlushSelectionTest, WaitsOnlyForNewsWhenNothingBecomesDue) {
  WakeState state = idle_wake();
  state.oldest = at(100);
  state.times = {at(100), at(700)};
  state.stalled = {FlushTrigger::kInterval};

  EXPECT_EQ(wake_deadline(state), std::nullopt);
}

// TU-92-12
TEST(FlushSelectionTest, WritesTheMatchingFilesForOtherTriggers) {
  constexpr std::array<FlushTrigger, 3> kTriggers{FlushTrigger::kDirtyLimit,
                                                  FlushTrigger::kInterval, FlushTrigger::kUnmount};
  for (int seed = 0; seed < kSeeds; ++seed) {
    SCOPED_TRACE(seed);
    RandomInput input(static_cast<std::uint32_t>(seed));
    const FileChoiceState state =
        random_file_state(input, kTriggers[static_cast<std::size_t>(seed) % kTriggers.size()]);

    const FileChoice choice = choose_files(state);

    const std::vector<Ino> all = all_of(choice);
    EXPECT_LE(choice.chosen.size(), state.max_files_per_round);
    EXPECT_TRUE(has_no_duplicates(all));
    for (const DirtyLayer::DirtyFile& file : state.files) {
      const bool is_expected =
          contains(state.dropped, file.ino) ||
          (!state.unwritable.contains(file.ino) && matches_trigger(state, file));
      EXPECT_EQ(contains(all, file.ino), is_expected) << "file " << file.ino;
    }
  }
}

// TU-92-13
TEST(FlushSelectionTest, RecordsWholeChangesInOrderWithoutUnwrittenDirty) {
  for (int seed = 0; seed < kSeeds; ++seed) {
    SCOPED_TRACE(seed);
    RandomInput input(static_cast<std::uint32_t>(seed));
    const EditChoiceState state = random_edit_state(input);

    const EditChoice choice = choose_edits(state);

    EXPECT_TRUE(keeps_order(state, choice));
    EXPECT_TRUE(has_no_unwritten_dirty(state, choice));
    EXPECT_LE(unwritten_count(state, choice), state.max_files_per_round);
    EXPECT_TRUE(has_no_duplicates(choice.inos));
    EXPECT_TRUE(leaves_unchosen(state, choice));
  }
}

// TU-92-15
TEST(FlushSelectionTest, ChoosesTheIntervalWhenTheDirtyLimitIsStalled) {
  TriggerState state = idle_trigger();
  state.is_half_full = true;
  state.oldest = at(0);
  state.stalled = {FlushTrigger::kDirtyLimit};

  EXPECT_EQ(choose_trigger(state), FlushTrigger::kInterval);
}

// TU-92-16
TEST(FlushSelectionTest, ChoosesNothingWhenTheCarriedOverFilesAreStalled) {
  TriggerState state = idle_trigger();
  state.has_draining = true;
  state.stalled = {FlushTrigger::kDirtyLimit};

  EXPECT_EQ(choose_trigger(state), std::nullopt);
}

// TU-92-17
TEST(FlushSelectionTest, CountsAdjacentEccBlocksAsOneRewrite) {
  EXPECT_EQ(rewrite_runs({3, 4, 5, 6, 10}, 4), 2U);
}

// TU-92-18
TEST(FlushSelectionTest, SplitsARewriteAtTheTransferLength) {
  EXPECT_EQ(rewrite_runs({3, 4, 5, 6, 7}, 4), 2U);
}

// 古い順に 1・2・3 の 3 ファイルと、その File Entry の ECC ブロック。
FileChoiceState files_in_blocks(std::uint64_t first, std::uint64_t second, std::uint64_t third) {
  FileChoiceState state;
  state.trigger = FlushTrigger::kUnmount;
  state.files = {DirtyLayer::DirtyFile{.ino = 1, .bytes = 1, .since = at(1)},
                 DirtyLayer::DirtyFile{.ino = 2, .bytes = 1, .since = at(2)},
                 DirtyLayer::DirtyFile{.ino = 3, .bytes = 1, .since = at(3)}};
  state.loads = {{1, entry_in(first)}, {2, entry_in(second)}, {3, entry_in(third)}};
  state.max_files_per_round = 8;
  state.limits.run_ecc_blocks = 4;
  return state;
}

// TU-92-19
TEST(FlushSelectionTest, DefersTheFileThatWouldAddARewrite) {
  FileChoiceState state = files_in_blocks(1, 10, 2);
  state.limits.max_writes = 1;

  const FileChoice choice = choose_files(state);

  EXPECT_EQ(choice.chosen, (std::vector<Ino>{1, 3}));
  EXPECT_EQ(choice.deferred, std::vector<Ino>{2});
}

// TU-92-20
TEST(FlushSelectionTest, ChoosesTheFirstFileBeyondTheRewriteLimit) {
  FileChoiceState state = files_in_blocks(1, 10, 20);
  state.limits.max_writes = 0;

  const FileChoice choice = choose_files(state);

  EXPECT_EQ(choice.chosen, std::vector<Ino>{1});
}

// TU-92-21
TEST(FlushSelectionTest, LetsTheFirstUnwrittenNodeExceedTheRewriteLimit) {
  EditChoiceState state;
  state.written = {1};
  state.unrecorded = {2, 3, 4};
  state.edited_since = {{2, at(1)}, {3, at(2)}, {4, at(3)}};
  state.present = {2, 3, 4};
  state.loads = {{1, entry_in(1)}, {2, entry_in(10)}, {3, entry_in(20)}, {4, entry_in(1)}};
  state.max_files_per_round = 8;
  state.limits.max_writes = 1;
  state.limits.run_ecc_blocks = 4;

  const EditChoice choice = choose_edits(state);

  EXPECT_EQ(choice.inos, (std::vector<Ino>{2, 4}));
  EXPECT_EQ(choice.left, std::vector<Ino>{3});
}

// TU-92-22
TEST(FlushSelectionTest, LeavesTheChangeThatExceedsTheRewriteLimit) {
  EditChoiceState state;
  for (std::uint64_t sequence = 1; sequence <= 3; ++sequence) {
    const Ino directory = sequence + 1;
    NamespaceChange change;
    change.sequence = sequence;
    change.made = at(static_cast<int>(sequence));
    change.edits.push_back(EntryEdit{.directory = directory, .name = "n", .entry = std::nullopt});
    state.changes.push_back(change);
  }
  state.loads = {{2, entry_in(1)}, {3, entry_in(10)}, {4, entry_in(1)}};
  state.max_files_per_round = 8;
  state.limits.max_writes = 1;
  state.limits.run_ecc_blocks = 4;

  const EditChoice choice = choose_edits(state);

  EXPECT_EQ(choice.changes, (std::vector<std::uint64_t>{1, 3}));
}

// TU-92-23
TEST(FlushSelectionTest, WritesOnlyTheCarriedOverFilesBelowHalfOfTheLimit) {
  FileChoiceState state = files_in_blocks(1, 1, 1);
  state.trigger = FlushTrigger::kDirtyLimit;
  state.requested = {2};
  state.limits.max_writes = 8;

  const FileChoice choice = choose_files(state);

  EXPECT_EQ(choice.chosen, std::vector<Ino>{2});
}

// TU-92-30
TEST(FlushSelectionTest, FreesSpaceByRecordingTheEditsBeforeTheDirtyLimit) {
  TriggerState state = idle_trigger();
  state.space_need = SpaceNeed::kEdits;
  state.is_half_full = true;

  EXPECT_EQ(choose_trigger(state), FlushTrigger::kFreeEdits);
}

// TU-92-31
TEST(FlushSelectionTest, FreesSpaceByWritingTheDataBeforeTheDirtyLimit) {
  TriggerState state = idle_trigger();
  state.space_need = SpaceNeed::kAll;
  state.is_half_full = true;

  EXPECT_EQ(choose_trigger(state), FlushTrigger::kFreeAll);
}

// TU-92-32
TEST(FlushSelectionTest, ChoosesNothingWhenRecordingTheEditsIsStalled) {
  TriggerState state = idle_trigger();
  state.space_need = SpaceNeed::kEdits;
  state.stalled = {FlushTrigger::kFreeEdits};

  EXPECT_EQ(choose_trigger(state), std::nullopt);
}

// TU-92-33
TEST(FlushSelectionTest, ChoosesNothingWhenWritingTheDataIsStalled) {
  TriggerState state = idle_trigger();
  state.space_need = SpaceNeed::kAll;
  state.stalled = {FlushTrigger::kFreeAll};

  EXPECT_EQ(choose_trigger(state), std::nullopt);
}

// TU-92-34
TEST(FlushSelectionTest, DoesNotFreeSpaceBeforeTheRetryTime) {
  TriggerState state = idle_trigger();
  state.space_need = SpaceNeed::kAll;
  state.may_retry = false;

  EXPECT_EQ(choose_trigger(state), std::nullopt);
}

// TU-92-35
TEST(FlushSelectionTest, WritesOnlyTheDroppedFilesWhenRecordingTheEdits) {
  FileChoiceState state = files_in_blocks(1, 1, 1);
  state.trigger = FlushTrigger::kFreeEdits;
  state.dropped = {2};
  state.limits.max_writes = 8;

  const FileChoice choice = choose_files(state);

  EXPECT_EQ(choice.chosen, std::vector<Ino>{2});
  EXPECT_TRUE(choice.deferred.empty());
}

// TU-92-36
TEST(FlushSelectionTest, WritesEveryDirtyFileToFreeSpace) {
  FileChoiceState state = files_in_blocks(1, 1, 1);
  state.trigger = FlushTrigger::kFreeAll;
  state.limits.max_writes = 8;

  const FileChoice choice = choose_files(state);

  EXPECT_EQ(choice.chosen, (std::vector<Ino>{1, 2, 3}));
}

// TU-92-39
TEST(FlushSelectionTest, ChoosesTheLaterChangesThatDoNotTouchAnUnchosenOne) {
  // Given
  EditChoiceState state;
  for (const Ino directory : {Ino{1}, Ino{2}, Ino{1}, Ino{2}}) {
    NamespaceChange change;
    change.sequence = state.changes.size() + 1;
    change.made = at(static_cast<int>(change.sequence));
    change.edits.push_back(EntryEdit{.directory = directory, .name = "n", .entry = std::nullopt});
    change.members.push_back(directory);
    state.changes.push_back(change);
  }
  state.unrecorded = {1, 2};
  state.present = {1, 2};
  state.dirty = {1};
  state.max_files_per_round = 8;
  state.limits.max_writes = 8;

  // When
  const EditChoice choice = choose_edits(state);

  // Then
  EXPECT_EQ(choice.changes, (std::vector<std::uint64_t>{2, 4}));
  EXPECT_EQ(choice.inos, std::vector<Ino>{2});
  EXPECT_EQ(choice.left, std::vector<Ino>{1});
}

// TU-92-40
TEST(FlushSelectionTest, CountsTheRunsOfTheChosenEntries) {
  EditChoiceState state;
  state.written = {1};
  state.unrecorded = {2, 3};
  state.edited_since = {{2, at(1)}, {3, at(2)}};
  state.present = {2, 3};
  state.loads = {{1, entry_in(1)}, {2, entry_in(10)}, {3, entry_in(11)}};
  state.max_files_per_round = 8;
  state.limits.max_writes = 8;
  state.limits.run_ecc_blocks = 4;

  EXPECT_EQ(choose_edits(state).writes.rewrites, 2U);
}

// 半分空いた ECC ブロックを、離れた番号 100、102、… に `count` 個持つ、BD-RE の上限
WriteLimits with_gaps(std::uint32_t max_writes, std::uint64_t count) {
  WriteLimits limits{
      .max_writes = max_writes, .run_ecc_blocks = 4, .space = {}, .counts_new = true};
  for (std::uint64_t index = 0; index < count; ++index) {
    const std::uint64_t ecc = 100 + (index * 2);
    limits.space.add_gap(ecc, PartialEccBlock{.first_block = static_cast<std::uint32_t>(ecc) * 32,
                                              .free_mask = 0x0000FFFF});
  }
  limits.space.whole_ranges = {1000};
  return limits;
}

// 内容が File Entry に収まらないディレクトリ
NodeLoad directory_in(std::uint64_t ecc, std::uint32_t list_blocks) {
  return NodeLoad{.entry_block = ecc, .pieces = {}, .list_blocks = list_blocks};
}

NodeLoad new_file() {
  return NodeLoad{.entry_block = std::nullopt, .pieces = {1}, .list_blocks = 0};
}

// ディレクトリ `directory` に `child` を足す変更
NamespaceChange adding(std::uint64_t sequence, Ino directory, Ino child) {
  NamespaceChange change;
  change.sequence = sequence;
  change.made = at(static_cast<int>(sequence));
  change.edits.push_back(
      EntryEdit{.directory = directory, .name = "n", .entry = DirEntry{.name = "n", .ino = child}});
  change.members.push_back(child);
  return change;
}

EditChoiceState state_of(const WriteLimits& limits, std::vector<NamespaceChange> changes,
                         std::map<Ino, NodeLoad> loads) {
  EditChoiceState state;
  state.limits = limits;
  state.changes = std::move(changes);
  state.max_files_per_round = 256;
  for (const auto& [ino, load] : loads) {
    state.present.insert(ino);
    state.unrecorded.push_back(ino);
  }
  state.loads = std::move(loads);
  return state;
}

// 離れた ECC ブロックにある `count` 個の File Entry の属性を変えた状態
EditChoiceState attributes_of(std::uint32_t count, const WriteLimits& limits) {
  std::map<Ino, NodeLoad> loads;
  for (std::uint32_t index = 0; index < count; ++index) {
    loads.emplace(index + 1, entry_in(std::uint64_t{index} * 10));
  }
  EditChoiceState state = state_of(limits, {}, std::move(loads));
  for (const Ino ino : state.unrecorded) {
    state.edited_since.emplace(ino, at(static_cast<int>(ino)));
  }
  return state;
}

// TU-92-41
TEST(FlushSelectionTest, CountsTheWriteOfTheNewBlocks) {
  // Given: 属性を変えた 2 つの後に、ファイルを作った
  EditChoiceState state = attributes_of(2, with_gaps(2, 0));
  state.loads.emplace(50, directory_in(0, 0));
  state.loads.emplace(51, new_file());
  state.present.insert(51);
  state.unrecorded.push_back(51);
  state.changes = {adding(100, 50, 51)};

  // When
  const EditChoice choice = choose_edits(state);

  // Then
  EXPECT_EQ(choice.inos, (std::vector<Ino>{1, 2}));
  EXPECT_TRUE(choice.changes.empty());
}

// TU-92-42
TEST(FlushSelectionTest, RewritesUpToTheLimitWhileThereAreGaps) {
  const EditChoice choice = choose_edits(attributes_of(9, with_gaps(8, 4)));

  EXPECT_EQ(choice.inos.size(), 8U);
  EXPECT_EQ(choice.left, std::vector<Ino>{9});
}

// TU-92-43
TEST(FlushSelectionTest, CountsTheContentOfADirectory) {
  // Given: 子は File Entry を持っている
  const EditChoiceState state =
      state_of(with_gaps(8, 0), {adding(1, 1, 2)}, {{1, directory_in(0, 3)}, {2, entry_in(0)}});

  // When
  const CommitWrites writes = choose_edits(state).writes;

  // Then
  EXPECT_EQ(writes.rewrites, 1U);
  EXPECT_EQ(writes.fresh_blocks, 3U);
  EXPECT_EQ(writes.total(), 2U);
}

// 離れた 3 つの ECC ブロックのディレクトリを変える変更と、その後の `later`
EditChoiceState over_the_limit(NamespaceChange later) {
  NamespaceChange wide = adding(1, 1, 9);
  wide.edits.push_back(EntryEdit{.directory = 2, .name = "n", .entry = std::nullopt});
  wide.edits.push_back(EntryEdit{.directory = 3, .name = "n", .entry = std::nullopt});
  return state_of(with_gaps(2, 0), {std::move(wide), std::move(later)},
                  {{1, directory_in(0, 0)},
                   {2, directory_in(10, 0)},
                   {3, directory_in(20, 0)},
                   {4, directory_in(30, 0)},
                   {5, directory_in(20, 0)},
                   {9, entry_in(0)}});
}

// TU-92-44
TEST(FlushSelectionTest, ChoosesOneChangeThatExceedsTheLimit) {
  const EditChoice choice = choose_edits(over_the_limit(adding(2, 4, 9)));

  EXPECT_EQ(choice.changes, std::vector<std::uint64_t>{1});
  EXPECT_EQ(choice.writes.total(), 3U);
}

// TU-92-45
TEST(FlushSelectionTest, ChoosesTheChangesThatAddNoWriteBeyondTheLimit) {
  const EditChoice choice = choose_edits(over_the_limit(adding(2, 5, 9)));

  EXPECT_EQ(choice.changes, (std::vector<std::uint64_t>{1, 2}));
}

// 内容の全体を書き直す、同じ ECC ブロックの 2 つのディレクトリを変える状態
EditChoiceState two_lists(std::uint32_t first_blocks, std::uint32_t second_blocks) {
  WriteLimits limits = with_gaps(8, 0);
  limits.rewrites_lists = true;
  return state_of(limits, {adding(1, 1, 9), adding(2, 2, 8)},
                  {{1, directory_in(0, first_blocks)},
                   {2, directory_in(0, second_blocks)},
                   {8, entry_in(0)},
                   {9, entry_in(0)}});
}

// TU-92-46
TEST(FlushSelectionTest, LimitsTheNewBlocksOfARecord) {
  EXPECT_EQ(choose_edits(two_lists(5000, 3192)).changes, (std::vector<std::uint64_t>{1, 2}));
  EXPECT_EQ(choose_edits(two_lists(5000, 3193)).changes, std::vector<std::uint64_t>{1});
}

// TU-92-47
TEST(FlushSelectionTest, CountsNothingForANewEntryBesideItsDirectory) {
  // Given
  WriteLimits limits = with_gaps(8, 0);
  limits.space.rewritable.emplace(5, PartialEccBlock{.first_block = 160, .free_mask = 1});
  const EditChoiceState state =
      state_of(limits, {adding(1, 1, 2)}, {{1, directory_in(5, 0)}, {2, new_file()}});

  EXPECT_EQ(choose_edits(state).writes.total(), 1U);
}

// TU-92-48
TEST(FlushSelectionTest, FollowsTheParentsOfANewDirectory) {
  // Given: 書き換える祖先は、後に書く ECC ブロック 50 にある。空きは、先に書く 5 にだけある
  WriteLimits limits = with_gaps(8, 0);
  limits.space.rewritable.emplace(5, PartialEccBlock{.first_block = 160, .free_mask = 0b111});
  EditChoiceState state = state_of(limits, {adding(1, 1, 2), adding(2, 2, 3)},
                                   {{1, directory_in(50, 0)}, {2, new_file()}, {3, new_file()}});
  state.loads.emplace(4, entry_in(5));
  state.present.insert(4);
  state.unrecorded.push_back(4);
  state.edited_since.emplace(4, at(0));

  // When
  const CommitWrites writes = choose_edits(state).writes;

  // Then
  EXPECT_EQ(writes.rewrites, 2U);
  EXPECT_EQ(writes.fresh_blocks, 0U);
}

// TU-92-49
TEST(FlushSelectionTest, DoesNotCountTheNewBlocksOfAWriteOnceDisc) {
  // Given
  WriteLimits limits = with_gaps(8, 0);
  limits.counts_new = false;
  const EditChoiceState state =
      state_of(limits, {adding(1, 1, 2)}, {{1, directory_in(0, 10)}, {2, new_file()}});

  EXPECT_EQ(choose_edits(state).writes.total(), 1U);
}

// TU-92-50
TEST(FlushSelectionTest, ExpectsOnlyTheChangedPartOfALargeDirectory) {
  const EditChoiceState state =
      state_of(with_gaps(8, 0), {adding(1, 1, 2)}, {{1, directory_in(0, 3000)}, {2, entry_in(0)}});

  EXPECT_EQ(choose_edits(state).writes.fresh_blocks, 3U);
}

// TU-92-51
TEST(FlushSelectionTest, CountsTheNewEntriesOfTheWrittenFiles) {
  // Given: 新しい File Entry が 1 つ目の隙間を埋め、もう 1 つの隙間は使えない
  FileChoiceState state = files_in_blocks(0, 0, 0);
  state.trigger = FlushTrigger::kFreeAll;
  state.limits = with_gaps(1, 0);
  state.loads = {{1, new_file()}, {2, new_file()}, {3, entry_in(7)}};

  // When
  const FileChoice choice = choose_files(state);

  // Then
  EXPECT_EQ(choice.chosen, (std::vector<Ino>{1, 2}));
  EXPECT_EQ(choice.deferred, std::vector<Ino>{3});
}

// 全体が空いた ECC ブロックの範囲が `ranges` のときに、内容 64 ブロックを置く `WRITE(12)` の数
std::size_t fresh_ranges_with(const std::vector<std::uint64_t>& ranges) {
  WriteLimits limits = with_gaps(8, 0);
  limits.rewrites_lists = true;
  limits.space.whole_ranges = ranges;
  return choose_edits(
             state_of(limits, {adding(1, 1, 2)}, {{1, directory_in(0, 64)}, {2, entry_in(0)}}))
      .writes.fresh_ranges;
}

// TU-92-52
TEST(FlushSelectionTest, CountsEveryRangeOfFreeEccBlocks) {
  EXPECT_EQ(fresh_ranges_with({1, 1, 1}), 2U);
  EXPECT_EQ(fresh_ranges_with({2, 1}), 1U);
  EXPECT_EQ(fresh_ranges_with({1}), 2U);
}

// TU-92-53
TEST(FlushSelectionTest, ExpectsTheWholeDirectoryWhenThereIsLittleSpace) {
  // Given
  WriteLimits limits = with_gaps(8, 0);
  limits.rewrites_lists = true;
  const EditChoiceState state =
      state_of(limits, {adding(1, 1, 2)}, {{1, directory_in(0, 3000)}, {2, entry_in(0)}});

  EXPECT_EQ(choose_edits(state).writes.fresh_blocks, 3000U);
}

// TU-92-54
TEST(FlushSelectionTest, CountsNewDirectoriesWhoseParentAndChildWereSwapped) {
  // Given: 作った 2 つのディレクトリの、どちらも、もう一方の中に置いたことがある
  EditChoiceState state = state_of(
      with_gaps(8, 0), {adding(1, 1, 2), adding(2, 2, 3), adding(3, 1, 3), adding(4, 3, 2)},
      {{1, directory_in(0, 0)}, {2, new_file()}, {3, new_file()}});

  EXPECT_EQ(choose_edits(state).changes, (std::vector<std::uint64_t>{1, 2, 3, 4}));
}

// TU-92-55
TEST(FlushSelectionTest, ExceedsTheLimitOfNewBlocksOnlyOnceAfterAWrittenFile) {
  // Given: 書いたファイルの File Entry が、全体が空いた ECC ブロックに置かれる
  WriteLimits limits = with_gaps(8, 0);
  limits.rewrites_lists = true;
  EditChoiceState state = state_of(limits, {adding(1, 1, 9), adding(2, 2, 9), adding(3, 3, 9)},
                                   {{1, directory_in(0, 9000)},
                                    {2, directory_in(0, 9000)},
                                    {3, directory_in(0, 9000)},
                                    {9, entry_in(0)}});
  state.written = {10};
  state.loads.emplace(10, new_file());
  state.loads.emplace(11, entry_in(0));

  EXPECT_EQ(choose_edits(state).changes, std::vector<std::uint64_t>{1});
}

// TU-92-56
TEST(FlushSelectionTest, KeepsRecordingADirectoryAfterTheGapsAreUsed) {
  // Given: 大きなディレクトリの、多くのエントリを変える
  constexpr std::uint64_t kChanges = 1000;
  std::vector<NamespaceChange> changes;
  for (std::uint64_t sequence = 1; sequence <= kChanges; ++sequence) {
    changes.push_back(adding(sequence, 1, 2));
  }
  const EditChoiceState state = state_of(with_gaps(8, 20), std::move(changes),
                                         {{1, directory_in(0, 3000)}, {2, entry_in(0)}});

  // When
  const EditChoice choice = choose_edits(state);

  // Then
  EXPECT_EQ(choice.changes.size(), kChanges);
  EXPECT_EQ(choice.writes.total(), 8U);
}

// TU-92-57
TEST(FlushSelectionTest, LeavesAWriteForALargeDirectoryChosenLater) {
  // Given: 隙間 2 つを使った後に、同じ ECC ブロックの大きなディレクトリを変える
  std::map<Ino, NodeLoad> loads{
      {1, directory_in(0, 0)}, {2, directory_in(0, 3000)}, {9, entry_in(0)}};
  std::vector<NamespaceChange> changes;
  for (std::uint64_t sequence = 1; sequence <= 32; ++sequence) {
    changes.push_back(adding(sequence, 1, 100 + sequence));
    loads.emplace(100 + sequence, new_file());
  }
  changes.push_back(adding(33, 2, 9));
  const EditChoiceState state = state_of(with_gaps(3, 4), std::move(changes), std::move(loads));

  // When
  const EditChoice choice = choose_edits(state);

  // Then
  EXPECT_EQ(choice.changes.size(), 33U);
  EXPECT_EQ(choice.writes.gap_writes, 1U);
  EXPECT_EQ(choice.writes.fresh_ranges, 1U);
}

// TU-92-58
TEST(FlushSelectionTest, ChoosesAChangeWithoutNewBlocksBeyondTheLimitOfNewBlocks) {
  WriteLimits limits = with_gaps(8, 0);
  limits.rewrites_lists = true;
  const EditChoiceState state =
      state_of(limits, {adding(1, 1, 9), adding(2, 2, 9)},
               {{1, directory_in(0, 9000)}, {2, directory_in(0, 0)}, {9, entry_in(0)}});

  EXPECT_EQ(choose_edits(state).changes, (std::vector<std::uint64_t>{1, 2}));
}

// TU-92-59
TEST(FlushSelectionTest, RecordsALargeDirectoryWhereTheFreeEccBlocksAreApart) {
  // Given
  constexpr std::uint64_t kChanges = 1000;
  WriteLimits limits = with_gaps(8, 0);
  limits.space.whole_ranges.assign(100, 1);
  std::vector<NamespaceChange> changes;
  for (std::uint64_t sequence = 1; sequence <= kChanges; ++sequence) {
    changes.push_back(adding(sequence, 1, 2));
  }
  const EditChoiceState state =
      state_of(limits, std::move(changes), {{1, directory_in(0, 3000)}, {2, entry_in(0)}});

  // When
  const EditChoice choice = choose_edits(state);

  // Then
  EXPECT_EQ(choice.changes.size(), kChanges);
  EXPECT_EQ(choice.writes.fresh_ranges, 1U);
}

// TU-92-60
TEST(FlushSelectionTest, RetriesTheFailedTriggerAtOnce) {
  TriggerState state = idle_trigger();
  state.may_retry = false;
  state.retry = FlushTrigger::kFreeEdits;

  EXPECT_EQ(choose_trigger(state), FlushTrigger::kFreeEdits);
}

// TU-92-61
TEST(FlushSelectionTest, ChoosesTheUnmountBeforeTheRetry) {
  TriggerState state = idle_trigger();
  state.retry = FlushTrigger::kFreeEdits;
  state.is_finishing = true;

  EXPECT_EQ(choose_trigger(state), FlushTrigger::kUnmount);
}

// TU-92-62
TEST(FlushSelectionTest, WaitsOnlyForNewsWhenNothingWillBeRetried) {
  WakeState state = idle_wake();
  state.may_retry = false;
  state.oldest = at(0);

  EXPECT_EQ(wake_deadline(state), std::nullopt);
}

// TU-92-63
TEST(FlushSelectionTest, WakesWhenAPostponedFileComesFirst) {
  WakeState state = idle_wake();
  state.oldest = at(0);
  state.flush_interval = std::chrono::seconds{300};
  state.postponed_until = at(200);

  EXPECT_EQ(wake_deadline(state), at(200));
}

// TU-92-64
TEST(FlushSelectionTest, WakesForTheOldestDataBeforeAPostponedFile) {
  WakeState state = idle_wake();
  state.oldest = at(0);
  state.flush_interval = std::chrono::seconds{300};
  state.postponed_until = at(400);

  EXPECT_EQ(wake_deadline(state), at(300));
}

// TU-92-65
TEST(FlushSelectionTest, WakesForAPostponedFileAlone) {
  WakeState state = idle_wake();
  state.oldest.reset();
  state.postponed_until = at(400);

  EXPECT_EQ(wake_deadline(state), at(400));
}

// TU-92-66
TEST(FlushSelectionTest, DoesNotWakeForAPostponedFileWhileWaiting) {
  WakeState state = idle_wake();
  state.may_retry = false;
  state.retry_after = at(500);
  state.postponed_until = at(400);

  EXPECT_EQ(wake_deadline(state), at(500));
}

// 離れた空きが 100 個のときに、小さいディレクトリに 1,000 個のファイルを作る変更から選んだ数
std::size_t chosen_creations(std::uint64_t extendable_ecc_blocks) {
  constexpr std::uint64_t kChanges = 1000;
  WriteLimits limits = with_gaps(8, 0);
  limits.space.whole_ranges.assign(100, 1);
  limits.space.extendable_ecc_blocks = extendable_ecc_blocks;
  std::vector<NamespaceChange> changes;
  std::map<Ino, NodeLoad> loads{{1, directory_in(0, 100)}};
  for (std::uint64_t sequence = 1; sequence <= kChanges; ++sequence) {
    changes.push_back(adding(sequence, 1, sequence + 1));
    loads.emplace(sequence + 1, new_file());
  }
  EditChoiceState state = state_of(limits, std::move(changes), std::move(loads));
  state.max_files_per_round = 4096;
  return choose_edits(state).changes.size();
}

// TU-92-67
TEST(FlushSelectionTest, ChoosesEveryCreationWhenTheMetadataFileCanGrow) {
  EXPECT_EQ(chosen_creations(256), 1000U);
}

// TU-92-68
TEST(FlushSelectionTest, ChoosesSomeCreationsWhenTheMetadataFileCannotGrow) {
  const std::size_t chosen = chosen_creations(0);

  EXPECT_GE(chosen, 1U);
  EXPECT_LT(chosen, 1000U);
}

// TU-92-69
TEST(FlushSelectionTest, ExpectsNoDirectoryContentWhenNoEntryChanges) {
  EXPECT_EQ(changed_list_blocks(3000, 0, true), 0U);
}

}  // namespace
}  // namespace rurifs
