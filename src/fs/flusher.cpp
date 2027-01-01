#include "rurifs/fs/flusher.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <source_location>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/fs/commit_load.hpp"

namespace rurifs {
namespace {

std::size_t ecc_blocks_of(std::uint64_t bytes) noexcept {
  return static_cast<std::size_t>((bytes + kEccBlockSize - 1) / kEccBlockSize);
}

// 記録していない変更の時刻を足す。古いほうを残す。
void add_time(std::map<Ino, FlushClock::time_point>& left, Ino ino, FlushClock::time_point since) {
  const auto [found, is_new] = left.try_emplace(ino, since);
  if (!is_new) {
    found->second = std::min(found->second, since);
  }
}

std::shared_ptr<const Node> with_extents(const Node& node, std::vector<FileExtent> extents,
                                         std::uint64_t size, std::optional<FileTime> modified) {
  InodeAttr attr = node.attr();
  attr.size = size;
  attr.blocks = st_blocks_of(extents);
  if (modified.has_value()) {
    attr.times.access = *modified;
    attr.times.modify = *modified;
    attr.times.attribute = *modified;
    attr.times.access_invalid = false;
    attr.times.modify_invalid = false;
    attr.times.attribute_invalid = false;
  }
  std::shared_ptr<const ExtendedAttributeSpaces> spaces;
  if (node.xattr_spaces() != nullptr) {
    spaces = std::make_shared<const ExtendedAttributeSpaces>(*node.xattr_spaces());
  }
  return std::make_shared<const Node>(attr, std::vector<DirEntry>{}, std::move(extents), size,
                                      node.has_named_streams(), std::move(spaces), node.icb());
}

std::vector<PlannedRange> bundles_of(const PlannedRange& planned, std::uint32_t bundle_ecc_blocks) {
  const std::uint64_t bundle_bytes = std::uint64_t{bundle_ecc_blocks} * kEccBlockSize;
  std::vector<PlannedRange> bundles;
  for (std::uint64_t done = 0; done < planned.range.length; done += bundle_bytes) {
    const std::uint64_t offset = planned.range.offset + done;
    PlannedRange bundle{
        .range = FlushRange{.offset = offset,
                            .length = std::min(bundle_bytes, planned.range.length - done)},
        .first_block = planned.first_block,
        .kept = kept_within(planned.kept, offset, offset + bundle_bytes)};
    if (bundle.first_block.has_value()) {
      *bundle.first_block += static_cast<std::uint32_t>(done / kLogicalBlockSize);
    }
    bundles.push_back(bundle);
  }
  return bundles;
}

constexpr std::uint32_t kMinFilesPerRound = 4;
// Metadata File を伸ばすときに残す、使える空きの ECC ブロックの数
constexpr std::uint64_t kSpareEccBlocks = 4096;

bool contains(std::span<const Ino> inos, Ino ino) {
  return std::ranges::find(inos, ino) != inos.end();
}

// ノードごとの、残った NamespaceChange のうち最も古いものの時刻
std::map<Ino, FlushClock::time_point> oldest_changes(std::span<const NamespaceChange> changes) {
  std::map<Ino, FlushClock::time_point> oldest;
  for (const NamespaceChange& change : changes) {
    // 積んだ順なので、先に入れた時刻のほうが古い。
    for (const EntryEdit& edit : change.edits) {
      oldest.try_emplace(edit.directory, change.made);
    }
    for (const Ino ino : change.members) {
      oldest.try_emplace(ino, change.made);
    }
  }
  return oldest;
}

// 記録に選ぶかを調べるノード。記録していない編集を持つもの、NamespaceChange
// が変えたもの、書いたもの。
std::set<Ino> touched_inos(const EditChoiceState& state) {
  std::set<Ino> touched(state.unrecorded.begin(), state.unrecorded.end());
  for (const NamespaceChange& change : state.changes) {
    touched.insert(change.members.begin(), change.members.end());
    for (const EntryEdit& edit : change.edits) {
      touched.insert(edit.directory);
    }
  }
  touched.insert(state.written.begin(), state.written.end());
  return touched;
}

constexpr std::uint64_t kPaddingWarningPercent = 25;

std::atomic<std::uint64_t>& padding_counter(Statistics& statistics, FlushTrigger trigger) noexcept {
  if (trigger == FlushTrigger::kInterval) {
    return statistics.padding_flush_interval;
  }
  if (trigger == FlushTrigger::kDirtyLimit) {
    return statistics.padding_dirty_limit;
  }
  if (trigger == FlushTrigger::kFreeEdits || trigger == FlushTrigger::kFreeAll) {
    return statistics.padding_low_space;
  }
  return statistics.padding_unmount;
}

std::uint64_t total_padding(const StatisticsView& view) noexcept {
  return view.padding_flush_interval + view.padding_dirty_limit + view.padding_low_space +
         view.padding_unmount;
}

std::string padding_breakdown(const StatisticsView& view) {
  return "flush_interval=" + std::to_string(view.padding_flush_interval) +
         " dirty_limit=" + std::to_string(view.padding_dirty_limit) +
         " low_space=" + std::to_string(view.padding_low_space) +
         " unmount=" + std::to_string(view.padding_unmount);
}

// 契機が、空きのために行う書き出し。
SpaceNeed need_of(FlushTrigger trigger) noexcept {
  if (trigger == FlushTrigger::kFreeEdits) {
    return SpaceNeed::kEdits;
  }
  return trigger == FlushTrigger::kFreeAll ? SpaceNeed::kAll : SpaceNeed::kNone;
}

std::string average_extents(const Snapshot& snapshot) {
  std::uint64_t files = 0;
  std::uint64_t extents = 0;
  const std::shared_ptr<const MetadataTree> version = snapshot.version();
  for (const std::shared_ptr<const MetadataTree::NodeMap>& bucket : version->buckets()) {
    for (const auto& [ino, node] : *bucket) {
      if (node->attr().kind == FileKind::kRegular) {
        ++files;
        extents += extents_of(node.get()).size();
      }
    }
  }
  const std::uint64_t divisor = std::max<std::uint64_t>(files, 1);
  return std::to_string(extents / divisor) + "." + std::to_string((extents * 10 / divisor) % 10);
}

std::uint64_t gap_percent(const GapUsage& usage) {
  return usage.used_ecc_blocks == 0
             ? 0
             : usage.free_blocks * 100 / (usage.used_ecc_blocks * kLogicalBlocksPerEccBlock);
}

// 選んだノードと、選んだ NamespaceChange が変えたノード
std::vector<Ino> selected_inos(const EditChoice& choice, std::span<const NamespaceChange> changes) {
  std::vector<Ino> inos = choice.inos;
  for (const NamespaceChange& change : changes) {
    if (std::ranges::find(choice.changes, change.sequence) == choice.changes.end()) {
      continue;
    }
    for (const EntryEdit& edit : change.edits) {
      inos.push_back(edit.directory);
    }
    inos.insert(inos.end(), change.members.begin(), change.members.end());
    inos.insert(inos.end(), change.removed.begin(), change.removed.end());
  }
  return inos;
}

void answer(std::span<const std::unique_ptr<PendingReply>> completed,
            std::span<const std::unique_ptr<ThrottledReply>> refused) {
  for (const std::unique_ptr<PendingReply>& reply : completed) {
    reply->complete();
  }
  for (const std::unique_ptr<ThrottledReply>& reply : refused) {
    reply->refuse();
  }
}

}  // namespace

Flusher::Flusher(FileSystem& file_system, DirtyLayer& dirty, SnapshotSource& source,
                 BlockCache& cache, ReadOrder& order, DeviceIoLock& lock, TreeWriter& writer,
                 MetadataCommitter& committer, SpaceAccount& space, Statistics& statistics,
                 Logger& logger, Config config)
    : fs_(file_system),
      dirty_(dirty),
      source_(source),
      cache_(cache),
      order_(order),
      lock_(lock),
      writer_(writer),
      committer_(committer),
      space_(space),
      statistics_(statistics),
      logger_(logger),
      config_(config),
      failures_(config.flush_interval) {
  config_.max_files_per_round = std::max(config_.max_files_per_round, kMinFilesPerRound);
}

void Flusher::set_journal(Journal* journal) noexcept { journal_ = journal; }

Result<void> Flusher::record_journal_key(const JournalKey& key) {
  ReadOrder::Turn turn = order_.begin();
  return writer_.record_journal_key(key, turn);
}

// 集めている間とその後に来た変更を記録済みとしないように、時刻と通し番号を先に取る。
Journal::Unrecorded Flusher::unrecorded() {
  Journal::Unrecorded left{
      .gathered_at = Clock::now(), .through = journal_->position(), .since = {}};
  left.since = oldest_unrecorded();
  return left;
}

// まだ記録していない変更の、inode ごとの最も古い時刻。ロックを持たずに呼ぶ。
std::map<Ino, Flusher::Clock::time_point> Flusher::oldest_unrecorded() {
  std::map<Ino, Clock::time_point> left;
  for (const DirtyLayer::DirtyFile& file : dirty_.dirty_files()) {
    add_time(left, file.ino, file.since);
  }
  const EditGuard edits = writer_.hold_edits();
  for (const auto& [ino, since] : writer_.edit_times(edits)) {
    add_time(left, ino, since);
  }
  for (const NamespaceChange& change : writer_.pending_changes(edits)) {
    for (const Ino ino : change.members) {
      add_time(left, ino, change.made);
    }
    for (const Ino ino : change.removed) {
      add_time(left, ino, change.made);
    }
    for (const EntryEdit& edit : change.edits) {
      add_time(left, edit.directory, change.made);
    }
  }
  return left;
}

void Flusher::start() { worker_ = std::jthread(&Flusher::work, this); }

void Flusher::work(const std::stop_token& token, Flusher* self) { self->run(token); }

void Flusher::reply_when_admitted(std::unique_ptr<ThrottledReply> reply) {
  {
    const std::scoped_lock guard(mutex_);
    if (!throttled_.empty() || is_over_limit()) {
      add_counter(statistics_.flush_throttles, 1);
      throttled_.push_back(std::move(reply));
      has_news_ = true;
      changed_.notify_all();
      return;
    }
  }
  reply->complete();
}

void Flusher::reply_to_edit(Ino ino, std::unique_ptr<PendingReply> reply) {
  {
    const std::scoped_lock guard(mutex_);
    if (dropped_.contains(ino)) {
      held_edits_.push_back(HeldEdit{.ino = ino, .reply = std::move(reply)});
      return;
    }
  }
  reply->complete();
}

void Flusher::wake() {
  const std::scoped_lock guard(mutex_);
  has_news_ = true;
  changed_.notify_all();
}

void Flusher::on_refused() {
  if (space_.flush_need() != SpaceNeed::kNone) {
    wake();
  }
}

void Flusher::on_edited(Ino ino) {
  const bool needs_space = space_.flush_need() != SpaceNeed::kNone;
  const std::scoped_lock guard(mutex_);
  // 後から始まった編集は最も古い時刻を変えないので、書き出しのスレッドを起こさない。
  const bool is_first = edited_since_.empty();
  edited_since_.try_emplace(ino, Clock::now());
  if (is_first || needs_space) {
    has_news_ = true;
    changed_.notify_all();
  }
}

void Flusher::on_written(DirtyLayer::WriteEffect effect) {
  if (effect.starts_dirty || is_half_full() || space_.flush_need() != SpaceNeed::kNone) {
    wake();
  }
}

bool Flusher::is_over_limit() const noexcept { return dirty_.total_bytes() > config_.dirty_limit; }

// 後に回したファイルの分は、書き出しても減らないので数えない。
bool Flusher::is_half_full() const noexcept {
  const std::uint64_t total = dirty_.total_bytes();
  const std::uint64_t active = total - std::min(total, postponed_bytes_.load());
  return active * 2 >= config_.dirty_limit || total > config_.dirty_limit;
}

void Flusher::close_replies() {
  std::unique_lock guard(mutex_);
  replies_closed_ = true;
  changed_.wait(guard, [this] { return !is_replying_; });
}

bool Flusher::has_failed() const noexcept { return failures_.has_failed(); }

bool Flusher::refuses_changes() const noexcept { return failures_.refuses_changes(); }

Result<void> Flusher::finish() {
  {
    const std::scoped_lock guard(mutex_);
    is_finishing_ = true;
    has_news_ = true;
  }
  changed_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  } else {
    run(std::stop_token{});
  }
  close_integrity();
  {
    const std::scoped_lock guard(mutex_);
    throttled_.clear();
    held_edits_.clear();
  }
  if (finish_error_.has_value()) {
    return *finish_error_;
  }
  return {};
}

void Flusher::close_integrity() {
  ReadOrder::Turn turn = order_.begin();
  turn.wait();
  DeviceSession session = lock_.begin_session("close-integrity");
  const Result<void> recovered = committer_.write_recovery(session);
  const Error* unrecovered = recovered.error_if_failed();
  if (unrecovered != nullptr) {
    // ジャーナルを残して、次のマウントでやり直す
    logger_.log(
        LogLevel::kError, std::source_location::current(),
        "the recovered blocks were not recorded: " + std::string(to_string(unrecovered->code)));
    finish_error_ = *unrecovered;
    return;
  }
  const Result<void> closed = committer_.close_integrity(session);
  const Error* refused = closed.error_if_failed();
  if (refused != nullptr && logger_.enabled(LogLevel::kWarn)) {
    logger_.log(LogLevel::kWarn, std::source_location::current(),
                "the logical volume integrity descriptor was left open: " +
                    std::string(to_string(refused->code)));
  }
}

void Flusher::run(const std::stop_token& token) {
  {
    const DeviceSession session = lock_.begin_session("flush-plan");
    run_ecc_blocks_ =
        std::max<std::uint32_t>(1, session.max_transfer_blocks() / kLogicalBlocksPerEccBlock);
  }
  std::unique_lock guard(mutex_);
  for (std::optional<FlushTrigger> trigger = next_trigger(guard, token); trigger.has_value();
       trigger = next_trigger(guard, token)) {
    const std::vector<Ino> requested = take_requests();
    const std::vector<Ino> dropped(dropped_.begin(), dropped_.end());
    // mutex_ を持ったままほかのロックを取らないので、dirty 層は放してから引く。
    guard.unlock();
    failures_.begin_round();
    add_counter(statistics_.flush_rounds_started, 1);
    const Clock::time_point started = Clock::now();
    FileChoice selection = files_for(*trigger, requested, dropped);
    // 空きに入らないファイルと、run_round() が足す、捨てたファイルは含めない。
    const std::vector<Ino> over_limit = selection.deferred;
    std::vector<FlushTarget> targets = targets_of(selection.chosen);
    const std::vector<Ino> short_files = fit_targets(targets);
    selection.deferred.insert(selection.deferred.end(), short_files.begin(), short_files.end());
    std::vector<Ino> left;
    const RoundOutcome outcome =
        run_round(*trigger, targets, !short_files.empty(), selection.deferred, left, started);
    settle_space(*trigger, outcome);
    const bool succeeded = outcome.succeeded;
    settle_edits();
    failures_.settle(oldest_unrecorded());
    std::erase_if(selection.deferred, [this](Ino ino) { return unwritable_.contains(ino); });
    std::erase_if(left, [this](Ino ino) { return unwritable_.contains(ino); });
    std::vector<Ino> postponed = selection.deferred;
    postponed.insert(postponed.end(), left.begin(), left.end());
    if (journal_ != nullptr) {
      journal_->prune(unrecorded(), outcome.committed);
    }
    guard.lock();
    // 失敗したラウンドの要求は、次のラウンドに回さない。
    const std::span<const Ino> deferred =
        succeeded ? std::span<const Ino>{postponed} : std::span<const Ino>{};
    settle_requests(*trigger, selection.chosen, over_limit, succeeded);
    settle_dropped(deferred);
    note_round(*trigger, outcome, started);
    changed_.notify_all();
    // アンマウントの間は新しい編集が来ないので、進まなかったラウンドの次のラウンドも進まない。
    if (*trigger == FlushTrigger::kUnmount && !failures_.retry().has_value() &&
        (!succeeded || postponed.empty() || !outcome.progressed)) {
      return;
    }
  }
}

// 何も書かず何も記録しなかった成功したラウンドの契機は、状態が変わるまで選ばない。mutex_
// の中で呼ぶ。
void Flusher::note_round(FlushTrigger trigger, const RoundOutcome& outcome,
                         Clock::time_point started) {
  if (trigger == FlushTrigger::kInterval) {
    interval_started_ = started;
  }
  if (outcome.progressed) {
    stalled_.clear();
  } else if (outcome.succeeded) {
    stalled_.insert(trigger);
  }
}

void Flusher::settle_edits() {
  const std::vector<Ino> taken = std::exchange(taken_, {});
  const EditGuard edits = writer_.hold_edits();
  const std::map<Ino, Clock::time_point> remaining = oldest_changes(writer_.pending_changes(edits));
  // 編集のロックを持ったまま変える。放した後に公開された編集の時刻を消さないためである。
  const std::scoped_lock guard(mutex_);
  for (const Ino ino : taken) {
    const auto edited = edited_since_.find(ino);
    if (edited != edited_since_.end()) {
      const auto oldest = remaining.find(ino);
      const Clock::time_point since =
          oldest == remaining.end() ? taken_at_ : std::min(taken_at_, oldest->second);
      edited->second = std::max(edited->second, since);
    }
  }
  std::erase_if(edited_since_, [this, &edits](const auto& edited) {
    return !writer_.is_unrecorded(edits, edited.first);
  });
}

std::vector<Ino> Flusher::take_requests() const { return {draining_.begin(), draining_.end()}; }

// kDirtyLimit と kFreeAll のラウンドが上限で残したファイルは、条件が無くなっても続けて書く。
void Flusher::settle_requests(FlushTrigger trigger, std::span<const Ino> chosen,
                              std::span<const Ino> deferred, bool succeeded) {
  if (failures_.retry().has_value()) {
    // 総量が半分を下回っても、同じファイルを書き直す。
    if (trigger == FlushTrigger::kDirtyLimit) {
      draining_.insert(chosen.begin(), chosen.end());
    }
    return;
  }
  if (!succeeded) {
    draining_.clear();
    return;
  }
  if (trigger == FlushTrigger::kDirtyLimit || trigger == FlushTrigger::kFreeAll) {
    draining_ = std::set<Ino>(deferred.begin(), deferred.end());
    return;
  }
  for (const Ino ino : chosen) {
    draining_.erase(ino);
  }
}

// 後に回したファイルを残すと、期限の前にも先に選び続ける。
void Flusher::settle_dropped(std::span<const Ino> deferred) {
  const std::set<Ino> postponed = failures_.postponed();
  std::erase_if(dropped_, [deferred, &postponed](Ino ino) {
    return !contains(deferred, ino) || postponed.contains(ino);
  });
}

std::optional<FlushTrigger> Flusher::next_trigger(std::unique_lock<std::mutex>& guard,
                                                  const std::stop_token& token) {
  while (true) {
    // ラウンドの間に来た知らせも、後に回した契機を選び直す理由になる。
    if (has_news_) {
      stalled_.clear();
    }
    has_news_ = false;
    guard.unlock();
    const bool has_expired = failures_.expire_postponed(Clock::now());
    const std::vector<Clock::time_point> times = survey_dirty();
    const SpaceNeed space_need = space_.flush_need();
    guard.lock();
    if (has_expired) {
      stalled_.clear();
    }
    const ReadyReplies replies = take_replies();
    if (!replies.empty()) {
      guard.unlock();
      answer(replies.completed, replies.refused);
      guard.lock();
      is_replying_ = false;
      changed_.notify_all();
    }
    const std::optional<Clock::time_point> oldest = oldest_of(times);
    const std::optional<FlushTrigger> ready = ready_trigger(oldest, space_need);
    if (ready.has_value()) {
      return ready;
    }
    if (token.stop_requested()) {
      return std::nullopt;
    }
    // 次のラウンドがすぐには来ないので、保留した編集に応答する。
    if (!dropped_.empty()) {
      dropped_.clear();
      continue;
    }
    wait_for_news(guard, token, next_deadline(oldest, times));
    stalled_.clear();
  }
}

// dirty データの時刻と記録していない編集の時刻のうち、最も古いもの（記録していない編集も経過時間の
// 契機にする）。mutex_ の中で呼ぶ。
std::optional<Flusher::Clock::time_point> Flusher::oldest_of(
    std::span<const Clock::time_point> times) const {
  std::optional<Clock::time_point> oldest = oldest_edit();
  for (const Clock::time_point time : times) {
    if (!oldest.has_value() || time < *oldest) {
      oldest = time;
    }
  }
  return oldest;
}

std::optional<Flusher::Clock::time_point> Flusher::oldest_edit() const {
  if (edited_since_.empty()) {
    return std::nullopt;
  }
  return std::ranges::min(edited_since_ | std::views::values);
}

void Flusher::wait_for_news(std::unique_lock<std::mutex>& guard, const std::stop_token& token,
                            std::optional<Clock::time_point> deadline) {
  if (deadline.has_value()) {
    changed_.wait_until(guard, token, *deadline, [this] { return has_news_; });
  } else {
    changed_.wait(guard, token, [this] { return has_news_; });
  }
}

Flusher::ReadyReplies Flusher::take_replies() {
  ReadyReplies replies;
  if (replies_closed_ || is_finishing_) {
    return replies;
  }
  while (!throttled_.empty() && !is_over_limit()) {
    replies.completed.push_back(std::move(throttled_.front()));
    throttled_.pop_front();
  }
  if (failures_.refuses_waiting()) {
    std::ranges::move(throttled_, std::back_inserter(replies.refused));
    throttled_.clear();
  }
  const auto first_held = std::ranges::stable_partition(
      held_edits_, [this](const HeldEdit& edit) { return !dropped_.contains(edit.ino); });
  for (auto edit = held_edits_.begin(); edit != first_held.begin(); ++edit) {
    replies.completed.push_back(std::move(edit->reply));
  }
  held_edits_.erase(held_edits_.begin(), first_held.begin());
  is_replying_ = !replies.empty();
  return replies;
}

std::optional<FlushTrigger> Flusher::ready_trigger(std::optional<Clock::time_point> oldest,
                                                   SpaceNeed space_need) const {
  TriggerState state;
  state.is_finishing = is_finishing_;
  state.retry = failures_.retry();
  state.now = Clock::now();
  state.may_retry = failures_.may_flush(state.now);
  state.is_half_full = is_half_full();
  state.space_need = space_need;
  state.oldest = oldest;
  state.flush_interval = config_.flush_interval;
  state.has_draining = !draining_.empty();
  state.stalled = stalled_;
  return choose_trigger(state);
}

std::optional<Flusher::Clock::time_point> Flusher::next_deadline(
    std::optional<Clock::time_point> oldest, std::vector<Clock::time_point> times) const {
  WakeState state;
  state.may_retry = failures_.may_flush(Clock::now());
  state.retry_after = failures_.retry_after();
  state.postponed_until = failures_.next_postponed();
  state.oldest = oldest;
  for (const auto& [ino, edited] : edited_since_) {
    times.push_back(edited);
  }
  state.times = std::move(times);
  state.interval_started = interval_started_;
  state.flush_interval = config_.flush_interval;
  state.stalled = stalled_;
  return wake_deadline(state);
}

// dirty データの時刻を集め、後に回したファイルの dirty の量を求める。mutex_ を持たずに呼ぶ。
std::vector<Flusher::Clock::time_point> Flusher::survey_dirty() {
  const std::set<Ino> postponed = failures_.postponed();
  std::vector<Clock::time_point> times;
  std::uint64_t bytes = 0;
  for (const DirtyLayer::DirtyFile& file : dirty_.dirty_files()) {
    times.push_back(file.since);
    bytes += postponed.contains(file.ino) ? file.bytes : 0;
  }
  postponed_bytes_.store(bytes);
  failures_.set_postponed_over_limit(bytes > config_.dirty_limit);
  return times;
}

std::optional<Flusher::Clock::time_point> Flusher::oldest_since() const {
  const std::vector<DirtyLayer::DirtyFile> files = dirty_.dirty_files();
  if (files.empty()) {
    return std::nullopt;
  }
  return std::ranges::min(files, {}, &DirtyLayer::DirtyFile::since).since;
}

std::map<Ino, Flusher::Clock::time_point> Flusher::edit_times() const {
  const std::scoped_lock guard(mutex_);
  return edited_since_;
}

FileChoice Flusher::files_for(FlushTrigger trigger, std::span<const Ino> requested,
                              std::span<const Ino> dropped) {
  FileChoiceState state;
  state.trigger = trigger;
  state.requested.assign(requested.begin(), requested.end());
  state.dropped.assign(dropped.begin(), dropped.end());
  {
    const EditGuard edits = writer_.hold_edits();
    state.unrecorded = writer_.unrecorded_inos(edits);
  }
  state.files = dirty_.dirty_files();
  state.is_half_full = is_half_full();
  state.limits = write_limits(trigger, spare_ecc_blocks());
  {
    const EditGuard edits = writer_.hold_edits();
    for (const DirtyLayer::DirtyFile& file : state.files) {
      state.loads.emplace(file.ino, writer_.node_load(edits, file.ino));
    }
    state.changes = writer_.pending_changes(edits);
  }
  state.unwritable = unwritable_;
  if (trigger != FlushTrigger::kUnmount) {
    state.unwritable.merge(failures_.postponed());
  }
  state.now = Clock::now();
  state.flush_interval = config_.flush_interval;
  state.max_files_per_round = files_limit(trigger);
  return choose_files(state);
}

std::vector<Flusher::FlushTarget> Flusher::targets_of(std::span<const Ino> inos) {
  std::vector<FlushTarget> targets;
  for (const Ino ino : inos) {
    const DirtyLayer::Ranges dirty = dirty_.ranges_of(ino, source_);
    const Node* node = dirty.snapshot.node(ino);
    if (node == nullptr) {
      continue;
    }
    FlushTarget target{.ino = ino,
                       .layout = dirty.layout,
                       .plan = plan_file(*node, dirty.ranges, dirty.end, committer_.data_area(),
                                         config_.packs_tails, config_.max_extents),
                       .required = std::nullopt};
    if (!target.plan.moving.empty() && !committer_.is_write_once()) {
      // 区間を写した後に見る。先に見ると、間に公開された編集の区間だけを書いて記録することがある。
      const EditGuard edits = writer_.hold_edits();
      target.required =
          writer_.is_unrecorded(edits, ino) ? dirty.covering : std::vector<std::uint64_t>{};
    }
    targets.push_back(std::move(target));
  }
  return targets;
}

// 先頭から順に、空きに入る分だけを残す。全体が入らないファイルを返す。
std::vector<Ino> Flusher::fit_targets(std::vector<FlushTarget>& targets) const {
  const std::uint64_t limit = space_.round_limit();
  EccDemand taken;
  std::vector<FlushTarget> fitting;
  std::vector<Ino> short_files;
  for (FlushTarget& target : targets) {
    std::optional<FilePlan> moved = moved_plan(target.plan);
    if (moved.has_value()) {
      EccDemand elsewhere = taken;
      elsewhere.add(*moved);
      if (elsewhere.ecc_blocks() <= limit) {
        target.plan = std::move(*moved);
      }
    }
    EccDemand wanted = taken;
    wanted.add(target.plan);
    if (wanted.ecc_blocks() > std::max(limit, taken.ecc_blocks())) {
      short_files.push_back(target.ino);
      if (!cut_to_fit(target, limit - std::min(limit, taken.ecc_blocks()))) {
        continue;
      }
      wanted = taken;
      wanted.add(target.plan);
    }
    taken = wanted;
    fitting.push_back(std::move(target));
  }
  targets = std::move(fitting);
  return short_files;
}

// 書けなかった予約へ書く範囲を、新しい場所へ書くように替えた計画。替えるものが無ければ値が無い。
std::optional<FilePlan> Flusher::moved_plan(const FilePlan& plan) const {
  std::set<std::size_t> moved;
  for (std::size_t index = 0; index < plan.ranges.size(); ++index) {
    const PlannedRange& planned = plan.ranges[index];
    if (planned.first_block.has_value() &&
        committer_.is_avoided(DataRun{
            .first_block = *planned.first_block,
            .ecc_blocks = static_cast<std::uint32_t>(ecc_blocks_of(planned.range.length))})) {
      moved.insert(index);
    }
  }
  if (moved.empty()) {
    return std::nullopt;
  }
  return move_reserved(plan, moved);
}

// 予約を埋める書き込みは空きの判定で数えていないので、合計がラウンドで使える量を超えることがある。
bool Flusher::cut_to_fit(FlushTarget& target, std::uint64_t ecc_blocks) {
  if (!target.required.has_value()) {
    return false;
  }
  FilePlan part = leading_part(target.plan, ecc_blocks, *target.required);
  if (part.ranges.empty() && !part.tail.has_value()) {
    return false;
  }
  target.plan = std::move(part);
  return true;
}

void Flusher::settle_space(FlushTrigger trigger, const RoundOutcome& outcome) {
  const EditGuard edits = writer_.hold_edits();
  const SpaceAccount::Change change = space_.begin_change();
  writer_.settle_recorded(edits);
  space_.refresh(change, outcome.released, writer_.unrecorded_load(edits),
                 writer_.unrecorded_inos(edits));
  const bool was_freed = !outcome.released.empty();
  // 次のラウンドで空くことがあるので、進まなくなるまでは空かなかったとしない。
  const bool continues = trigger == FlushTrigger::kFreeAll && !was_freed && outcome.progressed;
  if (outcome.succeeded && !continues) {
    space_.note_flush(change, need_of(trigger), was_freed);
  }
}

Flusher::RoundOutcome Flusher::run_round(FlushTrigger trigger, std::span<const FlushTarget> targets,
                                         bool has_short, std::vector<Ino>& deferred,
                                         std::vector<Ino>& left, Clock::time_point started) {
  std::vector<WrittenRange> written;
  std::vector<DataRun> allocated;
  const Result<void> data = write_data(targets, written, allocated);
  const Error* unwritten = data.error_if_failed();
  if (unwritten != nullptr) {
    abandon_round(trigger, targets, written, allocated, *unwritten);
    return RoundOutcome{};
  }
  drop_unreadable(trigger, written, allocated, deferred);
  // 捨てたファイルは次のラウンドで先に書き直す状態に変わるので、書いた後に捨てた範囲も、書かずに
  // 捨てたファイルも、進んだとする。
  bool progressed = !written.empty();
  bool was_accepted = true;
  std::optional<Recording> recording;
  std::vector<Ino> recorded_inos;
  bool precedes_content = false;
  const std::uint64_t spare = spare_ecc_blocks();
  WriteLimits limits = write_limits(trigger, spare);
  {
    const EditGuard edits = writer_.hold_edits();
    const std::size_t deferred_before = deferred.size();
    drop_edited(targets, written, allocated, deferred);
    progressed = progressed || deferred.size() > deferred_before;
    was_accepted = publish_written(edits, trigger, written, allocated);
    const auto [selected, precedes] =
        select_edits(edits, trigger, written, has_short, std::move(limits));
    precedes_content = precedes;
    left.insert(left.end(), selected.left.begin(), selected.left.end());
    if (!selected.inos.empty() || !selected.changes.empty()) {
      recorded_inos = selected_inos(selected, writer_.pending_changes(edits));
      taken_ = selected.inos;
      taken_at_ = Clock::now();
      const std::uint64_t fresh_blocks = fresh_blocks_of(edits, trigger, selected.writes);
      recording = writer_.begin_record(edits, selected.inos, selected.changes);
      recording->fills_gaps = committer_.fills_gaps();
      recording->max_gap_writes = gap_writes_limit(trigger, selected.writes);
      recording->fresh_blocks = fresh_blocks;
      recording->spare_ecc_blocks = spare;
    }
  }
  if (!recording.has_value()) {
    if (!progressed && has_short) {
      fail(trigger,
           Error{.code = ErrorCode::kNoSpace,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "no space for the written data"},
           FailureKind::kNoSpace, deferred);
      return RoundOutcome{};
    }
    return RoundOutcome{
        .succeeded = was_accepted, .progressed = progressed, .committed = false, .released = {}};
  }
  if (precedes_content && journal_ != nullptr) {
    // 記録すると古い中身がディスクから無くなるので、新しい中身を先にホストのストレージへ届ける。
    journal_->sync();
  }
  RoundOutcome outcome;
  if (!record(trigger, *recording, recorded_inos, outcome)) {
    taken_.clear();
    return outcome;
  }
  failures_.on_recorded();
  forget_written(written, started);
  outcome.succeeded = was_accepted;
  outcome.progressed = true;
  outcome.committed = true;
  if (!was_accepted || written.empty()) {
    return outcome;
  }
  count_padding(trigger, written);
  add_counter(statistics_.flush_rounds, 1);
  log_statistics();
  return outcome;
}

// データを書く段の失敗を片付ける。
void Flusher::abandon_round(FlushTrigger trigger, std::span<const FlushTarget> targets,
                            std::span<const WrittenRange> written,
                            std::span<const DataRun> allocated, const Error& error) {
  abandon_data();
  const bool is_short = error.code == ErrorCode::kNoSpace;
  if (!is_short) {
    committer_.avoid_data(allocated);
    for (const WrittenRange& range : written) {
      committer_.avoid_data(range.reserved);
    }
  }
  discard(allocated);
  unreadable_.clear();
  std::vector<Ino> inos;
  inos.reserve(targets.size());
  for (const FlushTarget& target : targets) {
    inos.push_back(target.ino);
  }
  fail(trigger, error, is_short ? FailureKind::kNoSpace : FailureKind::kWrite, inos);
}

// 中身を読めなかったファイルの書いた範囲を捨て、後に回す。
void Flusher::drop_unreadable(FlushTrigger trigger, std::vector<WrittenRange>& written,
                              std::vector<DataRun>& allocated, std::vector<Ino>& deferred) {
  for (const auto& [ino, error] : unreadable_) {
    drop_file(ino, written, allocated);
    deferred.push_back(ino);
    set_aside(trigger, ino, error);
  }
  unreadable_.clear();
}

// そのファイルだけを書き出せない失敗。ほかのファイルは続ける。
void Flusher::set_aside(FlushTrigger trigger, Ino ino, const Error& error) {
  const Clock::time_point now = Clock::now();
  failures_.add_failed(std::span{&ino, 1}, now);
  failures_.postpone(ino, now);
  if (trigger == FlushTrigger::kUnmount) {
    unwritable_.insert(ino);
    finish_error_ = error;
  }
  log_failure(error, "The data of ino " + std::to_string(ino) + " stays in memory.");
}

// 書いた内容を dirty 層から外すのと同じロックの中で、その場所を実際の空きから引く。
void Flusher::forget_written(std::span<const WrittenRange> written, Clock::time_point started) {
  std::set<std::uint32_t> packed;
  for (const WrittenRange& range : written) {
    const SpaceAccount::Change change = space_.begin_change();
    for (const DataPlacement& placed : range.placement) {
      // 種別 1 のまま残した部分に後から書かれたデータは、ディスクからは読めないので外さない。
      if (placed.kind == ExtentKind::kRecorded) {
        dirty_.forget(
            range.ino, placed.file_offset,
            std::span{range.content}.subspan(placed.file_offset - range.offset, placed.length),
            started, range.layout);
      }
    }
    std::uint64_t ecc_blocks = 0;
    for (const DataRun& run : range.runs) {
      ecc_blocks += run.ecc_blocks;
    }
    space_.take(change, ecc_blocks - range.moved);
    if (range.packed_run.has_value() && packed.insert(*range.packed_run).second) {
      space_.take(change, 1);
    }
    space_.touch(change, range.ino);
  }
}

void Flusher::drop_file(Ino ino, std::vector<WrittenRange>& written,
                        std::vector<DataRun>& allocated) {
  const auto first_kept = std::ranges::stable_partition(
      written, [ino](const WrittenRange& range) { return range.ino != ino; });
  const std::vector<WrittenRange> dropped(std::make_move_iterator(first_kept.begin()),
                                          std::make_move_iterator(first_kept.end()));
  written.erase(first_kept.begin(), first_kept.end());
  release_dropped(dropped, written, allocated);
}

// 写したときから配置の版が変わったファイルの範囲を捨てる。
void Flusher::drop_edited(std::span<const FlushTarget> targets, std::vector<WrittenRange>& written,
                          std::vector<DataRun>& allocated, std::vector<Ino>& deferred) {
  for (const FlushTarget& target : targets) {
    if (!is_edited(target.ino, target.layout)) {
      continue;
    }
    drop_file(target.ino, written, allocated);
    deferred.push_back(target.ino);
    const std::scoped_lock guard(mutex_);
    dropped_.insert(target.ino);
  }
}

// 書いたファイルのノードだけを差し替えた次のバージョンを、記録せずに公開する。
// エクステントの数が上限を超えるファイルは差し替えず、書いた範囲から外して空きに戻す。
bool Flusher::publish_written(const EditGuard& edits, FlushTrigger trigger,
                              std::vector<WrittenRange>& written, std::vector<DataRun>& allocated) {
  const Snapshot base = source_.acquire();
  std::map<Ino, std::vector<const WrittenRange*>> by_file;
  for (const WrittenRange& range : written) {
    by_file[range.ino].push_back(&range);
  }
  std::vector<std::shared_ptr<const Node>> replaced;
  std::vector<Ino> changed;
  std::vector<Ino> refused;
  for (const auto& [ino, ranges] : by_file) {
    const Node& node = *base.node(ino);
    std::vector<DataPlacement> placement;
    std::uint64_t size = node.attr().size;
    for (const WrittenRange* range : ranges) {
      placement.insert(placement.end(), range->placement.begin(), range->placement.end());
      size = std::max<std::uint64_t>(size, range->offset + range->content.size());
    }
    std::vector<FileExtent> extents =
        replace_extents(extents_of(&node), placement, committer_.physical_reference(), size);
    if (extents.size() > config_.max_extents) {
      refused.push_back(ino);
      continue;
    }
    replaced.push_back(with_extents(node, std::move(extents), size, dirty_.modified_of(ino)));
    changed.push_back(ino);
  }
  for (const Ino ino : refused) {
    drop_file(ino, written, allocated);
    set_aside(trigger, ino,
              Error{.code = ErrorCode::kNoSpace,
                    .sense = std::nullopt,
                    .lba = std::nullopt,
                    .detail = "the file would exceed the extent limit"});
  }
  if (!replaced.empty()) {
    auto next = std::make_shared<const MetadataTree>(base.version()->with_nodes(replaced));
    const std::vector<BlockRange> unused = unused_blocks_of(allocated, written);
    writer_.add_abandoned(edits, *next, changed);
    writer_.add_unused(edits, unused);
    writer_.add_allocated(edits, allocated);
    const SpaceAccount::Change change = space_.begin_change();
    space_.replace(change, base, *next, changed, writer_.unrecorded_load(edits));
    space_.add_unused(change, unused);
    hold_published(change, base, changed, written);
    source_.publish(std::move(next));
  }
  return refused.empty() || trigger == FlushTrigger::kUnmount;
}

// 記録が終わるまで、書いたファイルを公開する前のノードで数える。
void Flusher::hold_published(const SpaceAccount::Change& change, const Snapshot& before,
                             std::span<const Ino> changed, std::span<WrittenRange> written) {
  std::map<Ino, std::vector<FileExtent>> extents;
  for (const Ino ino : changed) {
    space_.hold_node(change, ino, before.version()->shared_node(ino));
    extents.emplace(ino, extents_of(before.node(ino)));
  }
  for (WrittenRange& range : written) {
    if (!range.runs.empty()) {
      range.moved =
          space_.take_moved(change, extents.at(range.ino),
                            FlushRange{.offset = range.offset, .length = range.content.size()});
    }
  }
}

// 空きが少ない間は、同じディレクトリの内容を何度も書き直して場所を減らさないよう、数で区切らない。
std::uint32_t Flusher::files_limit(FlushTrigger trigger) const {
  return trigger == FlushTrigger::kUnmount || space_.is_tight()
             ? std::numeric_limits<std::uint32_t>::max()
             : config_.max_files_per_round;
}

std::uint64_t Flusher::spare_ecc_blocks() const {
  const std::uint64_t free = space_.free_blocks() / kLogicalBlocksPerEccBlock;
  return free - std::min(free, kSpareEccBlocks);
}

// 全体が空いた ECC ブロックに置くブロックの数の見込み。アンマウントでは選ぶときに数えない。
std::uint64_t Flusher::fresh_blocks_of(const EditGuard& edits, FlushTrigger trigger,
                                       const CommitWrites& writes) const {
  if (trigger != FlushTrigger::kUnmount) {
    return writes.fresh_blocks;
  }
  std::map<Ino, std::uint32_t> list_edits;
  for (const NamespaceChange& change : writer_.pending_changes(edits)) {
    for (const EntryEdit& edit : change.edits) {
      ++list_edits[edit.directory];
    }
  }
  const bool rewrites_lists = committer_.rewrites_whole_lists();
  std::uint64_t blocks = 0;
  for (const Ino ino : writer_.unrecorded_inos(edits)) {
    const NodeLoad load = writer_.node_load(edits, ino);
    blocks = std::accumulate(load.pieces.begin(), load.pieces.end(), blocks);
    blocks += changed_list_blocks(load.list_blocks, list_edits[ino], rewrites_lists);
  }
  return blocks;
}

WriteLimits Flusher::write_limits(FlushTrigger trigger, std::uint64_t spare_ecc_blocks) const {
  if (trigger == FlushTrigger::kUnmount) {
    return WriteLimits{};
  }
  return WriteLimits{.max_writes = config_.max_writes,
                     .run_ecc_blocks = run_ecc_blocks_,
                     .space = committer_.placement_space(committer_.fills_gaps(), spare_ecc_blocks),
                     .counts_new = !committer_.is_write_once(),
                     .rewrites_lists = committer_.rewrites_whole_lists()};
}

// 半分以上空いた ECC ブロックへの書き込みに使ってよい、WRITE(12) の数
std::uint32_t Flusher::gap_writes_limit(FlushTrigger trigger, const CommitWrites& writes) const {
  if (trigger == FlushTrigger::kUnmount) {
    return config_.max_writes;
  }
  const std::size_t others = writes.rewrites + writes.fresh_ranges;
  return config_.max_writes -
         static_cast<std::uint32_t>(std::min<std::size_t>(others, config_.max_writes));
}

// 記録するノードを選ぶ。dirty を持ち、このラウンドで書いていないファイルは選ばない。縮小で消した
// 内容を覆うゼロを書かないまま、伸びたサイズを記録しないためである。
Flusher::Selection Flusher::select_edits(const EditGuard& edits, FlushTrigger trigger,
                                         std::span<const WrittenRange> written, bool has_short,
                                         WriteLimits limits) {
  EditChoiceState state;
  std::set<Ino> preceding;
  for (const WrittenRange& range : written) {
    state.written.insert(range.ino);
  }
  state.changes = writer_.pending_changes(edits);
  state.unrecorded = writer_.unrecorded_inos(edits);
  state.edited_since = edit_times();
  const Snapshot snapshot = source_.acquire();
  for (const Ino ino : touched_inos(state)) {
    state.loads.emplace(ino, writer_.node_load(edits, ino));
    const Node* node = snapshot.node(ino);
    if (node == nullptr) {
      continue;
    }
    state.present.insert(ino);
    const DirtyLayer::Ranges dirty = dirty_.ranges_of(ino, source_);
    if (dirty.ranges.empty() || state.written.contains(ino)) {
      continue;
    }
    if (has_short && can_precede_content(edits, *node, dirty.ranges)) {
      preceding.insert(ino);
    } else {
      state.dirty.insert(ino);
    }
  }
  state.max_files_per_round = files_limit(trigger);
  state.limits = std::move(limits);
  Selection selection{.choice = choose_edits(state)};
  selection.precedes_content = std::ranges::any_of(
      selection.choice.inos, [&preceding](Ino ino) { return preceding.contains(ino); });
  return selection;
}

// dirty の全体が今のノードの領域に重ならず、消した中身を覆うゼロを含まないか。最後に記録した
// ノードが embedded data を持てば、その中身が dirty 層へ移っていて、変更のログに無いことがある。
bool Flusher::can_precede_content(const EditGuard& edits, const Node& node,
                                  std::span<const ByteRange> dirty) const {
  if (writer_.has_embedded_record(edits, node.attr().ino)) {
    return false;
  }
  std::uint64_t bytes = 0;
  for (const ByteRange& range : dirty) {
    bytes += range.length;
  }
  return unplaced_in(node, dirty) == bytes;
}

bool Flusher::record(FlushTrigger trigger, const Recording& recording, std::span<const Ino> failed,
                     RoundOutcome& outcome) {
  ReadOrder::Turn turn = order_.begin();
  const Result<RecordOutcome> recorded = writer_.record(recording, turn);
  const Error* unrecorded = recorded.error_if_failed();
  {
    const EditGuard edits = writer_.hold_edits();
    writer_.end_record(edits, recording, recorded.value_or_null());
  }
  if (unrecorded != nullptr) {
    FailureKind kind = FailureKind::kWrite;
    if (unrecorded->code == ErrorCode::kNoSpace) {
      kind = FailureKind::kNoSpace;
    } else if (committer_.failed_to_load()) {
      kind = FailureKind::kUnreadableMetadata;
    }
    fail(trigger, *unrecorded, kind, failed);
    return false;
  }
  outcome.released = recorded.value_or_null()->released;
  return true;
}

Result<void> Flusher::write_data(std::span<const FlushTarget> targets,
                                 std::vector<WrittenRange>& written,
                                 std::vector<DataRun>& allocated) {
  if (targets.empty()) {
    return {};
  }
  std::uint32_t bundle_ecc_blocks = 1;
  {
    const DeviceSession session = lock_.begin_session("flush-plan");
    bundle_ecc_blocks =
        std::max<std::uint32_t>(1, session.max_transfer_blocks() / kLogicalBlocksPerEccBlock);
  }
  std::vector<Bundle> bundles;
  for (const FlushTarget& target : targets) {
    for (const PlannedRange& range : target.plan.ranges) {
      for (const PlannedRange& planned : bundles_of(range, bundle_ecc_blocks)) {
        bundles.push_back(Bundle{.ino = target.ino, .layout = target.layout, .planned = planned});
      }
    }
  }
  const Result<void> ranges = write_bundles(bundles, written, allocated);
  const Error* unwritten = ranges.error_if_failed();
  if (unwritten != nullptr) {
    return *unwritten;
  }
  const Result<void> tails = write_tails(targets, written, allocated);
  const Error* untailed = tails.error_if_failed();
  if (untailed != nullptr) {
    return *untailed;
  }
  return synchronize_data(written);
}

Result<void> Flusher::write_bundles(std::span<const Bundle> bundles,
                                    std::vector<WrittenRange>& written,
                                    std::vector<DataRun>& allocated) {
  std::size_t next = 0;
  while (next < bundles.size()) {
    ReadOrder::Turn turn = order_.begin();
    turn.wait();
    const Clock::time_point started = Clock::now();
    for (bool is_first = true;
         next < bundles.size() && (is_first || Clock::now() - started < config_.hold_limit);
         is_first = false) {
      const Bundle& bundle = bundles[next];
      ++next;
      if (unreadable_.contains(bundle.ino)) {
        continue;
      }
      const Result<void> one = write_range(bundle, turn, written, allocated);
      const Error* failed = one.error_if_failed();
      if (failed != nullptr) {
        return *failed;
      }
    }
  }
  return {};
}

Result<void> Flusher::synchronize_data(std::span<const WrittenRange> written) {
  {
    ReadOrder::Turn turn = order_.begin();
    turn.wait();
    DeviceSession session = lock_.begin_session("flush-sync");
    if (committer_.synchronize_data(session)) {
      return {};
    }
  }
  logger_.log(LogLevel::kWarn, std::source_location::current(),
              "the drive did not confirm that the written data was recorded; writing it again");
  return rewrite_data(written);
}

Result<void> Flusher::rewrite_data(std::span<const WrittenRange> written) {
  const std::map<std::uint32_t, RewriteUnit> units = rewrite_units_of(written);
  auto next = units.begin();
  while (next != units.end()) {
    ReadOrder::Turn turn = order_.begin();
    turn.wait();
    const Clock::time_point started = Clock::now();
    for (bool is_first = true;
         next != units.end() && (is_first || Clock::now() - started < config_.hold_limit);
         is_first = false) {
      const auto& [first_block, unit] = *next;
      const std::vector<std::byte> image = image_of(first_block, unit);
      DeviceSession session = lock_.begin_session("flush-rewrite");
      const Result<void> one = committer_.rewrite_data(
          session, DataRun{.first_block = first_block, .ecc_blocks = unit.ecc_blocks}, image);
      const Error* failed = one.error_if_failed();
      if (failed != nullptr) {
        return *failed;
      }
      ++next;
    }
  }
  return {};
}

std::map<std::uint32_t, Flusher::RewriteUnit> Flusher::rewrite_units_of(
    std::span<const WrittenRange> written) {
  std::map<std::uint32_t, RewriteUnit> units;
  for (const WrittenRange& range : written) {
    std::vector<DataRun> runs = range.runs;
    runs.insert(runs.end(), range.reserved.begin(), range.reserved.end());
    if (range.packed_run.has_value()) {
      runs.push_back(DataRun{.first_block = *range.packed_run, .ecc_blocks = 1});
    }
    for (const DataRun& run : runs) {
      RewriteUnit& unit = units[run.first_block];
      unit.ecc_blocks = run.ecc_blocks;
      unit.ranges.push_back(&range);
    }
  }
  return units;
}

std::vector<std::byte> Flusher::image_of(std::uint32_t first_block, const RewriteUnit& unit) {
  std::vector<std::byte> image(std::size_t{unit.ecc_blocks} * kEccBlockSize);
  const std::uint32_t end = first_block + (unit.ecc_blocks * kLogicalBlocksPerEccBlock);
  for (const WrittenRange* range : unit.ranges) {
    for (const DataPlacement& placed : range->placement) {
      if (placed.first_block < first_block || placed.first_block >= end) {
        continue;
      }
      const std::span<const std::byte> content =
          std::span{range->content}.subspan(placed.file_offset - range->offset, placed.length);
      std::ranges::copy(content, image.begin() + static_cast<std::ptrdiff_t>(
                                                     std::size_t{placed.first_block - first_block} *
                                                     kLogicalBlockSize));
    }
  }
  return image;
}

void Flusher::abandon_data() {
  ReadOrder::Turn turn = order_.begin();
  turn.wait();
  DeviceSession session = lock_.begin_session("flush-abandon");
  committer_.abandon_data(session);
}

Result<void> Flusher::write_range(const Bundle& bundle, ReadOrder::Turn& turn,
                                  std::vector<WrittenRange>& written,
                                  std::vector<DataRun>& allocated) {
  const FlushRange& range = bundle.planned.range;
  Result<std::vector<std::byte>> composed = compose(bundle.ino, range, turn);
  std::vector<std::byte>* image = composed.value_or_null();
  if (image == nullptr) {
    // 写した後に縮められた範囲は、読めなくても失敗ではない。どちらも、公開する前にこのファイルを
    // 捨てる。
    if (!is_edited(bundle.ino, bundle.layout)) {
      unreadable_.insert_or_assign(bundle.ino, *composed.error_if_failed());
    }
    return {};
  }
  WrittenRange whole{
      .ino = bundle.ino,
      .layout = bundle.layout,
      .offset = range.offset,
      .content = std::vector<std::byte>(image->begin(),
                                        image->begin() + static_cast<std::ptrdiff_t>(range.length)),
      .placement = {},
      .runs = {},
      .reserved = {},
      .packed_run = std::nullopt};
  const auto ecc_blocks = static_cast<std::uint32_t>(image->size() / kEccBlockSize);
  std::vector<DataRun> runs;
  if (bundle.planned.first_block.has_value()) {
    runs.push_back(DataRun{.first_block = *bundle.planned.first_block, .ecc_blocks = ecc_blocks});
    whole.reserved = runs;
  } else {
    const Result<std::vector<DataRun>> taken = allocate(ecc_blocks);
    const std::vector<DataRun>* taken_runs = taken.value_or_null();
    if (taken_runs == nullptr) {
      return *taken.error_if_failed();
    }
    runs = *taken_runs;
    allocated.insert(allocated.end(), runs.begin(), runs.end());
    whole.runs = runs;
  }
  whole.placement = place_range(bundle.planned, runs);
  for (const DataRun& run : runs) {
    forget_cached(run);
  }
  written.push_back(std::move(whole));
  DeviceSession session = lock_.begin_session("flush-data");
  return committer_.write_data(session, runs, *image);
}

// BD-RE は、失敗する予約が途中まで取った空きを足りないと見なさないように、
// 編集のロックの中で割り当てる。
Result<std::vector<DataRun>> Flusher::allocate(std::uint32_t ecc_blocks) {
  if (committer_.is_write_once()) {
    DeviceSession session = lock_.begin_session("flush-allocate");
    return committer_.allocate_data(session, ecc_blocks);
  }
  const EditGuard edits = writer_.hold_edits();
  return committer_.allocate_data(ecc_blocks);
}

void Flusher::forget_cached(const DataRun& run) {
  const Lba lba = committer_.free_space().physical.lba_of(run.first_block).value_or(0);
  cache_.forget(lba / kLogicalBlocksPerEccBlock, run.ecc_blocks);
}

Result<void> Flusher::write_tails(std::span<const FlushTarget> targets,
                                  std::vector<WrittenRange>& written,
                                  std::vector<DataRun>& allocated) {
  std::vector<Tail> tails;
  std::vector<std::uint64_t> lengths;
  for (const FlushTarget& target : targets) {
    if (target.plan.tail.has_value()) {
      tails.push_back(Tail{.ino = target.ino, .layout = target.layout, .range = *target.plan.tail});
      lengths.push_back(target.plan.tail->length);
    }
  }
  const std::vector<TailSlot> slots = pack_tails(lengths);
  std::size_t blocks = 0;
  for (const TailSlot& slot : slots) {
    blocks = std::max(blocks, slot.ecc_block + 1);
  }
  std::size_t next = 0;
  while (next < blocks) {
    ReadOrder::Turn turn = order_.begin();
    turn.wait();
    const Clock::time_point started = Clock::now();
    for (bool is_first = true;
         next < blocks && (is_first || Clock::now() - started < config_.hold_limit);
         is_first = false) {
      const Result<void> one = write_packed(tails, slots, next, turn, written, allocated);
      const Error* failed = one.error_if_failed();
      if (failed != nullptr) {
        return *failed;
      }
      ++next;
    }
  }
  return {};
}

Result<void> Flusher::write_packed(std::span<const Tail> tails, std::span<const TailSlot> slots,
                                   std::size_t ecc_block, ReadOrder::Turn& turn,
                                   std::vector<WrittenRange>& written,
                                   std::vector<DataRun>& allocated) {
  const std::vector<std::byte> image = compose_tails(tails, slots, ecc_block, turn);
  const Result<std::vector<DataRun>> taken = allocate(1);
  const std::vector<DataRun>* runs = taken.value_or_null();
  if (runs == nullptr) {
    return *taken.error_if_failed();
  }
  const DataRun& run = runs->front();
  allocated.push_back(run);
  for (const TailSlot& slot : slots) {
    if (slot.ecc_block != ecc_block) {
      continue;
    }
    const auto& [ino, layout, range] = tails[slot.tail];
    const auto first = image.begin() + static_cast<std::ptrdiff_t>(std::size_t{slot.block_offset} *
                                                                   kLogicalBlockSize);
    written.push_back(WrittenRange{
        .ino = ino,
        .layout = layout,
        .offset = range.offset,
        .content = std::vector<std::byte>(first, first + static_cast<std::ptrdiff_t>(range.length)),
        .placement = {DataPlacement{.file_offset = range.offset,
                                    .length = range.length,
                                    .first_block = run.first_block + slot.block_offset}},
        .runs = {},
        .reserved = {},
        .packed_run = run.first_block});
  }
  forget_cached(run);
  DeviceSession session = lock_.begin_session("flush-data");
  return committer_.write_data(session, *runs, image);
}

// 読めない端数はゼロのままにする。公開する前に、そのファイルを捨てる。
std::vector<std::byte> Flusher::compose_tails(std::span<const Tail> tails,
                                              std::span<const TailSlot> slots,
                                              std::size_t ecc_block, ReadOrder::Turn& turn) {
  std::vector<std::byte> image(kEccBlockSize);
  for (const TailSlot& slot : slots) {
    if (slot.ecc_block != ecc_block) {
      continue;
    }
    const Tail& tail = tails[slot.tail];
    Result<std::vector<std::byte>> composed = compose(tail.ino, tail.range, turn);
    const std::vector<std::byte>* content = composed.value_or_null();
    if (content != nullptr) {
      std::ranges::copy(std::span{*content}.first(tail.range.length),
                        image.begin() + static_cast<std::ptrdiff_t>(std::size_t{slot.block_offset} *
                                                                    kLogicalBlockSize));
      continue;
    }
    if (!is_edited(tail.ino, tail.layout)) {
      unreadable_.insert_or_assign(tail.ino, *composed.error_if_failed());
    }
  }
  return image;
}

bool Flusher::is_edited(Ino ino, std::uint64_t layout) const {
  return dirty_.layout_of(ino) != layout;
}

Result<std::vector<std::byte>> Flusher::compose(Ino ino, const FlushRange& range,
                                                ReadOrder::Turn& turn) {
  std::vector<std::byte> image(ecc_blocks_of(range.length) * kEccBlockSize);
  const Result<std::size_t> read =
      fs_.read_file(ino, range.offset, std::span{image}.first(range.length), turn);
  const std::size_t* filled = read.value_or_null();
  if (filled == nullptr) {
    return *read.error_if_failed();
  }
  // read_file() は途中の区間で読めないと、そこまでの長さを返して成功する。足りないまま書くと、
  // 読めなかった部分をゼロで上書きする。
  if (*filled < range.length) {
    return Error{.code = ErrorCode::kDeviceIo,
                 .sense = std::nullopt,
                 .lba = std::nullopt,
                 .detail = "the current content of the range could not be read"};
  }
  return image;
}

std::vector<BlockRange> Flusher::unused_blocks_of(std::span<const DataRun> allocated,
                                                  std::span<const WrittenRange> written) {
  std::vector<BlockRange> occupied;
  for (const WrittenRange& range : written) {
    for (const DataPlacement& placement : range.placement) {
      occupied.push_back(BlockRange{
          .first_block = placement.first_block,
          .block_count = static_cast<std::uint32_t>((placement.length + kLogicalBlockSize - 1) /
                                                    kLogicalBlockSize)});
    }
  }
  std::ranges::sort(occupied, {}, &BlockRange::first_block);
  std::vector<BlockRange> unused;
  for (const DataRun& run : allocated) {
    const std::uint32_t run_end = run.first_block + (run.ecc_blocks * kLogicalBlocksPerEccBlock);
    std::uint32_t cursor = run.first_block;
    for (auto next =
             std::ranges::lower_bound(occupied, run.first_block, {}, &BlockRange::first_block);
         next != occupied.end() && next->first_block < run_end; ++next) {
      unused.push_back(
          BlockRange{.first_block = cursor, .block_count = next->first_block - cursor});
      cursor = next->first_block + next->block_count;
    }
    unused.push_back(BlockRange{.first_block = cursor, .block_count = run_end - cursor});
  }
  std::erase_if(unused, [](const BlockRange& range) { return range.block_count == 0; });
  return unused;
}

void Flusher::discard(std::span<const DataRun> runs) { committer_.discard_data(runs); }

void Flusher::release_dropped(std::span<const WrittenRange> dropped,
                              std::span<const WrittenRange> kept, std::vector<DataRun>& allocated) {
  std::vector<DataRun> released;
  for (const WrittenRange& range : dropped) {
    released.insert(released.end(), range.runs.begin(), range.runs.end());
    if (range.packed_run.has_value() &&
        std::ranges::find(kept, range.packed_run, &WrittenRange::packed_run) == kept.end()) {
      released.push_back(DataRun{.first_block = *range.packed_run, .ecc_blocks = 1});
    }
  }
  std::ranges::sort(released, {}, &DataRun::first_block);
  const auto duplicates = std::ranges::unique(released, {}, &DataRun::first_block);
  released.erase(duplicates.begin(), duplicates.end());
  for (const DataRun& run : released) {
    std::erase_if(allocated,
                  [&run](const DataRun& one) { return one.first_block == run.first_block; });
  }
  discard(released);
}

void Flusher::fail(FlushTrigger trigger, const Error& error, FailureKind kind,
                   std::span<const Ino> inos) {
  const Clock::time_point now = Clock::now();
  failures_.add_failed(inos, now);
  if (committer_.has_stopped()) {
    failures_.give_up();
  } else if (kind == FailureKind::kWrite) {
    failures_.on_write_failure(trigger);
  } else if (kind == FailureKind::kUnreadableMetadata) {
    failures_.on_unreadable_metadata(now);
  } else {
    failures_.on_no_space(now);
  }
  if (failures_.retry().has_value()) {
    log_failure(error, "The data stays in memory and is written again now.");
    return;
  }
  if (trigger == FlushTrigger::kUnmount) {
    finish_error_ = error;
  }
  log_failure(error, failures_.refuses_changes()
                         ? "The data stays in memory. Changes are refused until the unmount, which "
                           "writes it once more."
                         : "The data stays in memory and is written again later.");
}

void Flusher::log_failure(const Error& error, std::string_view what) const {
  logger_.log(LogLevel::kError, std::source_location::current(),
              "flushing written data failed (" + std::string(to_string(error.code)) +
                  "): " + error.detail + ". " + std::string(what));
}

void Flusher::count_padding(FlushTrigger trigger, std::span<const WrittenRange> written) {
  std::uint64_t data_bytes = 0;
  std::uint64_t ecc_blocks = 0;
  std::vector<std::uint32_t> packed;
  for (const WrittenRange& range : written) {
    data_bytes += range.content.size();
    for (const DataRun& run : range.runs) {
      ecc_blocks += run.ecc_blocks;
    }
    for (const DataRun& run : range.reserved) {
      ecc_blocks += run.ecc_blocks;
    }
    if (range.packed_run.has_value() &&
        std::ranges::find(packed, *range.packed_run) == packed.end()) {
      packed.push_back(*range.packed_run);
    }
  }
  ecc_blocks += packed.size();
  const std::uint64_t padding_bytes = (ecc_blocks * kEccBlockSize) - data_bytes;
  add_counter(statistics_.flushed_ecc_blocks, ecc_blocks);
  add_counter(statistics_.flushed_data_bytes, data_bytes);
  add_counter(padding_counter(statistics_, trigger), padding_bytes);
  data_since_warning_ += data_bytes;
  if (data_since_warning_ < config_.warning_interval_bytes) {
    return;
  }
  data_since_warning_ %= config_.warning_interval_bytes;
  const StatisticsView view = statistics_.snapshot();
  const std::uint64_t wasted = total_padding(view);
  if (wasted * 100 <= view.flushed_data_bytes * kPaddingWarningPercent) {
    return;
  }
  logger_.log(LogLevel::kWarn, std::source_location::current(),
              "zero padding wasted " + std::to_string(wasted) + " bytes for " +
                  std::to_string(view.flushed_data_bytes) + " bytes of data (" +
                  std::to_string(wasted * 100 / view.flushed_data_bytes) + "%, threshold " +
                  std::to_string(kPaddingWarningPercent) + "%): " + padding_breakdown(view));
}

void Flusher::log_statistics() const {
  if (!logger_.enabled(LogLevel::kDebug)) {
    return;
  }
  const std::optional<Clock::time_point> oldest = oldest_since();
  const std::int64_t age_ms =
      oldest.has_value()
          ? std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - *oldest).count()
          : 0;
  const StatisticsView view = statistics_.snapshot();
  const FreeSpaceMap& physical = committer_.free_space().physical;
  const std::uint64_t unusable =
      physical.free_blocks() - (physical.free_ecc_blocks() * kLogicalBlocksPerEccBlock);
  logger_.log(LogLevel::kDebug, std::source_location::current(),
              "flush statistics: dirty_bytes=" + std::to_string(dirty_.total_bytes()) +
                  " rounds=" + std::to_string(view.flush_rounds) +
                  " throttles=" + std::to_string(view.flush_throttles) +
                  " oldest_dirty_age_ms=" + std::to_string(age_ms) +
                  " ecc_blocks=" + std::to_string(view.flushed_ecc_blocks) +
                  " data_bytes=" + std::to_string(view.flushed_data_bytes) + " padding_bytes=" +
                  std::to_string(total_padding(view)) + " (" + padding_breakdown(view) + ")" +
                  " average_extents=" + average_extents(source_.acquire()) +
                  " unusable_free_blocks=" + std::to_string(unusable) + " metadata_gap_percent=" +
                  std::to_string(gap_percent(committer_.free_space().metadata.gap_usage())) +
                  " filled_metadata_ecc_blocks=" + std::to_string(committer_.filled_ecc_blocks()) +
                  " rounds_started=" + std::to_string(view.flush_rounds_started));
}

}  // namespace rurifs
