#ifndef RURIFS_FS_FLUSH_SELECTION_HPP
#define RURIFS_FS_FLUSH_SELECTION_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "rurifs/common/types.hpp"
#include "rurifs/fs/commit_load.hpp"
#include "rurifs/fs/dirty_layer.hpp"
#include "rurifs/fs/flush_plan.hpp"
#include "rurifs/fs/tree_writer.hpp"

// 書き出しのスレッドが、写した状態から、次の契機・眠る期限・書くファイル・記録するノードと
// NamespaceChange を決める関数。I/O をせず、ロックを持たない。
namespace rurifs {

using FlushClock = std::chrono::steady_clock;

// 次の契機を決めるための状態の写し
struct TriggerState {
  bool is_finishing = false;
  std::optional<FlushTrigger> retry;
  bool may_retry = true;
  bool is_half_full = false;
  SpaceNeed space_need = SpaceNeed::kNone;
  std::optional<FlushClock::time_point> oldest;
  FlushClock::time_point now;
  std::chrono::seconds flush_interval{0};
  bool has_draining = false;
  std::set<FlushTrigger> stalled;
};

// 眠る期限を決めるための状態の写し
struct WakeState {
  bool may_retry = true;
  std::optional<FlushClock::time_point> retry_after;
  std::optional<FlushClock::time_point> postponed_until;
  std::optional<FlushClock::time_point> oldest;
  std::vector<FlushClock::time_point> times;
  FlushClock::time_point interval_started;
  std::chrono::seconds flush_interval{0};
  std::set<FlushTrigger> stalled;
};

// 書くファイルを選ぶための状態の写し
struct FileChoiceState {
  FlushTrigger trigger = FlushTrigger::kInterval;
  std::vector<Ino> requested;
  std::vector<Ino> dropped;
  std::vector<Ino> unrecorded;
  std::vector<DirtyLayer::DirtyFile> files;
  bool is_half_full = false;
  std::set<Ino> unwritable;
  FlushClock::time_point now;
  std::chrono::seconds flush_interval{0};
  std::uint32_t max_files_per_round = 0;
  std::vector<NamespaceChange> changes;
  std::map<Ino, NodeLoad> loads;
  WriteLimits limits;
};

// このラウンドで書くファイル（選んだ順）と、データを次のラウンドに回すファイル
struct FileChoice {
  std::vector<Ino> chosen;
  std::vector<Ino> deferred;
};

// 記録するノードと NamespaceChange を選ぶための状態の写し
struct EditChoiceState {
  std::set<Ino> written;
  std::vector<Ino> unrecorded;
  std::vector<NamespaceChange> changes;
  std::map<Ino, FlushClock::time_point> edited_since;
  std::set<Ino> present;
  std::set<Ino> dirty;
  std::uint32_t max_files_per_round = 0;
  std::map<Ino, NodeLoad> loads;
  WriteLimits limits;
};

// 記録するノードと NamespaceChange の通し番号と、記録を次のラウンドに回すノード
struct EditChoice {
  std::vector<Ino> inos;
  std::vector<std::uint64_t> changes;
  std::vector<Ino> left;
  CommitWrites writes;
};

[[nodiscard]] std::optional<FlushTrigger> choose_trigger(const TriggerState& state);
[[nodiscard]] std::optional<FlushClock::time_point> wake_deadline(const WakeState& state);
[[nodiscard]] FileChoice choose_files(const FileChoiceState& state);
[[nodiscard]] EditChoice choose_edits(const EditChoiceState& state);

}  // namespace rurifs

#endif
