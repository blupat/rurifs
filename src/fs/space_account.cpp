#include "rurifs/fs/space_account.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/fs/commit_load.hpp"
#include "rurifs/udf/free_space.hpp"

namespace rurifs {
namespace {

constexpr std::uint64_t kReserveDivisor = 256;
constexpr std::uint64_t kMaxReserve = 1024;
constexpr std::uint64_t kTailsPerSpareBlock = 128;
constexpr std::uint64_t kMetadataBlocksPerFile = 2;
// Metadata File を伸ばすときの Metadata File・Mirror の File Entry の上書きと、追記する Allocation
// Extent Descriptor
constexpr std::uint64_t kExtensionOverwrites = 3;
constexpr std::uint64_t kSpansPerDescriptor = 100;
// アンマウントまでに LVID を Open と Close にする上書き
constexpr std::uint64_t kIntegrityOverwrites = 2;
constexpr std::uint64_t kMetadataExtensionEccBlocks = 16;
// Metadata File を伸ばすときの Allocation Extent Descriptor と、移す Metadata Bitmap
constexpr std::uint64_t kDescriptorEccBlocks = 2;
// File Entry に入るエクステントの数と、入らないときの Allocation Descriptor の量
constexpr std::uint64_t kInlineExtents = 100;
constexpr std::uint64_t kDescriptorBytes = 16;
constexpr std::uint64_t kDescriptorBlockBytes = 2000;
constexpr std::uint64_t kDescriptorBlocksPerTouched = 3;
// 半分以上空いた ECC ブロック 1 つに入るブロックの数の下限
constexpr std::uint64_t kBlocksPerGap = 16;
// 断る前に書き出しを始める条件（ECC ブロック）
constexpr std::uint64_t kEarlyReturning = 256;
constexpr std::int64_t kEarlyRoom = 4096;
// 空かなかった書き出しを繰り返すまでの時間
constexpr std::chrono::seconds kRetryInterval{1};

Error failure(ErrorCode code, std::string detail) {
  return Error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
}

std::uint64_t divide_up(std::uint64_t value, std::uint64_t divisor) noexcept {
  return (value + divisor - 1) / divisor;
}

std::uint64_t reserve_for(std::uint64_t ecc_blocks) noexcept {
  return std::min(ecc_blocks / kReserveDivisor, kMaxReserve);
}

// ファイルの 64 KiB の区切りの中の位置と、ECC ブロックの中の位置がそろうか。
bool is_aligned(const FileExtent& extent, const DataArea& area) noexcept {
  const std::uint64_t block = extent.location.logical_block_number;
  return block % kLogicalBlocksPerEccBlock ==
         (area.first_ecc_block + (extent.file_offset / kLogicalBlockSize)) %
             kLogicalBlocksPerEccBlock;
}

// 最初のものが offset より後ろで終わる、後ろのエクステント。
std::span<const FileExtent> extents_after(std::span<const FileExtent> extents,
                                          std::uint64_t offset) noexcept {
  const auto first = std::ranges::partition_point(extents, [offset](const FileExtent& each) {
    return each.file_offset + each.length <= offset;
  });
  return extents.subspan(static_cast<std::size_t>(first - extents.begin()));
}

// 64 KiB の区切りに、その区切りのための ECC ブロックを持つ予約が載るか。
bool has_promise(std::span<const FileExtent> extents, std::uint64_t offset,
                 const DataArea& area) noexcept {
  for (const FileExtent& extent : extents_after(extents, offset)) {
    if (extent.file_offset >= offset + kEccBlockSize) {
      return false;
    }
    if (extent.kind == ExtentKind::kNotRecorded &&
        extent.location.partition_reference_number == area.physical && is_aligned(extent, area)) {
      return true;
    }
  }
  return false;
}

// 新しく割り当てて書く範囲のうち、予約の ECC ブロックを持たない 64 KiB の数。
std::uint64_t unpromised_blocks(const FlushRange& range, std::span<const FileExtent> extents,
                                const DataArea& area) noexcept {
  std::uint64_t blocks = 0;
  const std::uint64_t end = range.offset + range.length;
  for (std::uint64_t offset = range.offset; offset < end; offset += kEccBlockSize) {
    blocks += has_promise(extents, offset, area) ? 0 : 1;
  }
  return blocks;
}

// 新しく割り当てて書く範囲のうち、記録すると元の ECC ブロックの全体が空く 64 KiB の数。
std::uint64_t overwritten_blocks(const FlushRange& range, std::span<const FileExtent> extents,
                                 const DataArea& area) noexcept {
  std::uint64_t blocks = 0;
  const std::uint64_t end = range.offset + range.length;
  for (const FileExtent& extent : extents_after(extents, range.offset)) {
    if (extent.file_offset >= end) {
      break;
    }
    if (extent.kind == ExtentKind::kRecorded &&
        extent.location.partition_reference_number == area.physical && is_aligned(extent, area)) {
      const std::uint64_t first =
          divide_up(std::max(extent.file_offset, range.offset), kEccBlockSize);
      const std::uint64_t last = std::min(extent.file_offset + extent.length, end) / kEccBlockSize;
      blocks += std::max(first, last) - first;
    }
  }
  return blocks;
}

// 記録した後のエクステントの一覧が、File Entry の外に使う論理ブロックの数の見積もり。
std::uint64_t descriptor_blocks(const FilePlan& plan,
                                std::span<const FileExtent> extents) noexcept {
  std::uint64_t entries = extents.size() + (plan.tail.has_value() ? 1U : 0U);
  for (const PlannedRange& planned : plan.ranges) {
    const std::uint64_t runs =
        planned.first_block.has_value() ? 0 : divide_up(planned.range.length, kEccBlockSize);
    entries += runs + 2 + (planned.kept.size() * 2);
  }
  return entries <= kInlineExtents
             ? 0
             : divide_up(entries * kDescriptorBytes, kDescriptorBlockBytes) + 1;
}

// 1 つの ECC ブロックの中の、範囲に入るブロックのビット
struct EccPart {
  std::size_t index = 0;
  std::uint32_t bits = 0;
};

// 範囲を、先頭が `first` の ECC ブロックから数えて `count` 個までの ECC ブロックごとに分ける。
std::vector<EccPart> parts_of(std::span<const BlockRange> ranges, std::uint32_t first,
                              std::size_t count) {
  std::vector<EccPart> parts;
  for (const BlockRange& range : ranges) {
    const std::uint64_t end =
        std::min<std::uint64_t>(std::uint64_t{range.first_block} + range.block_count,
                                first + (std::uint64_t{count} * kLogicalBlocksPerEccBlock));
    for (std::uint64_t block = std::max(range.first_block, first); block < end;) {
      const std::uint64_t index = (block - first) / kLogicalBlocksPerEccBlock;
      const std::uint64_t next = std::min(end, first + ((index + 1) * kLogicalBlocksPerEccBlock));
      const auto bits = static_cast<std::uint32_t>((std::uint64_t{1} << (next - block)) - 1);
      parts.push_back(EccPart{.index = static_cast<std::size_t>(index),
                              .bits = bits << ((block - first) % kLogicalBlocksPerEccBlock)});
      block = next;
    }
  }
  return parts;
}

std::uint64_t ecc_blocks_of(std::span<const ByteRange> ranges) {
  std::uint64_t blocks = 0;
  for (const ByteRange& range : ranges) {
    blocks += divide_up((range.offset % kEccBlockSize) + range.length, kEccBlockSize);
  }
  return blocks;
}

}  // namespace

SpaceAccount::SpaceAccount(const DirtyLayer& dirty, const SnapshotSource& source,
                           MetadataCommitter& committer, std::uint32_t max_extents,
                           bool packs_tails)
    : dirty_(dirty),
      source_(source),
      committer_(committer),
      max_extents_(max_extents),
      packs_tails_(packs_tails),
      reserve_(reserve_for(committer.data_area().block_count / kLogicalBlocksPerEccBlock)),
      base_(static_cast<std::int64_t>(real_free())) {
  if (!committer.is_write_once()) {
    returning_.resize(committer.data_area().block_count / kLogicalBlocksPerEccBlock);
  }
  read_metadata_space();
}

SpaceAccount::Change SpaceAccount::begin_change() { return Change{mutex_}; }

bool SpaceAccount::admits_write([[maybe_unused]] const Change& change, Ino ino,
                                std::uint64_t offset, std::uint64_t length) {
  const std::uint64_t extra = divide_up(length, kEccBlockSize) + 1;
  if (!has_uncounted_ && files_.contains(ino) && most_needed(extra) <= room()) {
    const std::uint64_t touched = dirty_.touched_ecc_blocks() + extra;
    const std::optional<std::uint64_t> most = recorded_need(
        load_, Usage{.data = touched * 2,
                     .descriptors = descriptors_ + (touched * kDescriptorBlocksPerTouched),
                     .entry_blocks = touched});
    if (std::cmp_less_equal(most.value_or(std::numeric_limits<std::uint64_t>::max()), base_)) {
      return true;
    }
  }
  settle();
  return admits(ino, demand_of(ino, nullptr, ByteRange{.offset = offset, .length = length}, {}), 0);
}

bool SpaceAccount::admits_node([[maybe_unused]] const Change& change, Ino ino, const Node& edited,
                               std::span<const DirtyLayer::DirtyStep> steps, std::uint64_t placed) {
  settle();
  return admits(ino, demand_of(ino, &edited, std::nullopt, steps), placed);
}

bool SpaceAccount::admits_load([[maybe_unused]] const Change& change, const UnrecordedLoad& added) {
  settle();
  UnrecordedLoad load = load_;
  load.nodes += added.nodes;
  load.attribute_ecc_blocks += added.attribute_ecc_blocks;
  load.name_bytes += added.name_bytes;
  return accepts(load, 0, measure());
}

bool SpaceAccount::admits_edit([[maybe_unused]] const Change& change, const UnrecordedLoad& load) {
  settle();
  if (is_recordable(load, 0, measure())) {
    return true;
  }
  is_refused_ = true;
  has_refused_edit_ = true;
  return false;
}

// 入らなければ、数えた量を元に戻す。
bool SpaceAccount::admits(Ino ino, const FileDemand& wanted, std::uint64_t placed) {
  const Before before = measure();
  const auto found = files_.find(ino);
  const FileDemand previous = found == files_.end() ? FileDemand{} : found->second;
  put(ino, wanted);
  if (accepts(load_, placed, before)) {
    return true;
  }
  put(ino, previous);
  return false;
}

SpaceAccount::Before SpaceAccount::measure() const {
  return Before{.logical = logical_blocks(load_), .recorded = recorded_blocks(load_, usage())};
}

bool SpaceAccount::accepts(const UnrecordedLoad& load, std::uint64_t placed, const Before& before) {
  const bool keeps_reserve =
      needed(load) <= room() ||
      logical_blocks(load) + (placed * kLogicalBlocksPerEccBlock) <= before.logical;
  if (keeps_reserve && is_recordable(load, placed, before)) {
    return true;
  }
  is_refused_ = true;
  return false;
}

bool SpaceAccount::is_recordable(const UnrecordedLoad& load, std::uint64_t placed,
                                 const Before& before) const {
  const std::optional<std::uint64_t> need = recorded_need(load, usage());
  if (need.has_value() && std::cmp_less_equal(*need, base_)) {
    return true;
  }
  return recorded_blocks(load, usage()) + (placed * kLogicalBlocksPerEccBlock) <= before.recorded;
}

SpaceAccount::Usage SpaceAccount::usage() const {
  return Usage{.data = data_.ecc_blocks() + (data_.tails() / kTailsPerSpareBlock),
               .descriptors = descriptors_,
               .entry_blocks = entry_blocks_.size()};
}

std::uint64_t SpaceAccount::recorded_blocks(const UnrecordedLoad& load,
                                            const Usage& usage) const noexcept {
  // Metadata Partition の空きは引かない。引くと、切り上げで入らなくなる編集が、増えないと見える。
  const std::uint64_t entries =
      committer_.is_write_once() ? load.entry_ecc_blocks + usage.entry_blocks : 0;
  return ((usage.data + entries + load.recording_ecc_blocks) * kLogicalBlocksPerEccBlock) +
         load.single_blocks + usage.descriptors + load.piece_blocks;
}

// WRITE(12) の数の上限で、2 回目より後に分かれる記録の数の見込み。`new_blocks` は新しく置く
// ブロックの数。多めに見る。
std::uint64_t SpaceAccount::extra_commits(const UnrecordedLoad& load,
                                          std::uint64_t new_blocks) const noexcept {
  if (committer_.is_write_once()) {
    return load.entry_ecc_blocks > kMaxCommitWrites ? load.entry_ecc_blocks / kMaxCommitWrites : 0;
  }
  // 1 つは、全体が空いた ECC ブロックに書く分。隙間が多ければ、使いきらない隙間の分も 1 つ引く。
  std::uint64_t writes = load.entry_ecc_blocks;
  std::uint64_t per_commit = kMaxCommitWrites - 1;
  if (has_many_gaps_) {
    writes += new_blocks / kBlocksPerGap;
    --per_commit;
  }
  return (writes > per_commit ? writes / per_commit : 0) + (new_blocks / kMaxFreshBlocks);
}

std::optional<std::uint64_t> SpaceAccount::recorded_need(const UnrecordedLoad& load,
                                                         const Usage& usage) const noexcept {
  const std::uint64_t singles = load.single_blocks + usage.descriptors;
  std::uint64_t metadata = placed_ecc_blocks(load, singles);
  const std::uint64_t extra = extra_commits(load, singles + load.piece_blocks);
  if (extra > 0) {
    // 複数の記録に分かれると、まとめて詰められない。
    metadata = divide_up(singles, kLogicalBlocksPerEccBlock) + load.piece_ecc_blocks + extra;
  }
  metadata = load.single_blocks + load.piece_blocks + usage.descriptors == 0 ? 0 : metadata;
  metadata += load.recording_ecc_blocks;
  if (committer_.is_write_once()) {
    const std::uint64_t entries = load.entry_ecc_blocks + usage.entry_blocks;
    const bool records = usage.data + metadata + entries > 0;
    return usage.data + metadata + entries +
           (records ? kExtensionOverwrites + kIntegrityOverwrites +
                          (metadata_spans_ / kSpansPerDescriptor)
                    : 0);
  }
  if (metadata <= metadata_free_) {
    return usage.data;
  }
  if (!extension_overhead_.has_value()) {
    return std::nullopt;
  }
  metadata -= metadata_free_;
  if (usage.data + *extension_overhead_ > 0) {
    metadata = divide_up(metadata, kMetadataExtensionEccBlocks) * kMetadataExtensionEccBlocks;
  }
  return usage.data + metadata + *extension_overhead_;
}

SpaceNeed SpaceAccount::flush_need() {
  if (committer_.is_write_once()) {
    return SpaceNeed::kNone;
  }
  const Change change = begin_change();
  const QuietPoint now{.returning = returning_count_ + dirty_.touched_ecc_blocks(), .base = base_};
  const bool has_little = now.returning < kEarlyReturning;
  const bool is_roomy = !has_uncounted_ && room() - most_needed(0) >= kEarlyRoom;
  if (!is_refused_ && (has_little || is_roomy || quiet_ == now)) {
    return SpaceNeed::kNone;
  }
  settle();
  // 編集を断った後は、記録していないものを記録すれば、書き直したディレクトリの前の場所が空く。
  const bool has_unrecorded =
      load_.single_blocks + load_.piece_blocks + data_.ecc_blocks() + data_.tails() > 0;
  const std::uint64_t pending = has_refused_edit_ && has_unrecorded ? 1 : 0;
  const std::uint64_t returning = returning_total() + pending;
  if (returning == 0) {
    is_refused_ = false;
    has_refused_edit_ = false;
    quiet_ = now;
    return SpaceNeed::kNone;
  }
  const bool is_early = returning >= kEarlyReturning && room() - needed(load_) < kEarlyRoom;
  if (is_repeated(returning) || (!is_refused_ && !is_early)) {
    quiet_ = now;
    return SpaceNeed::kNone;
  }
  const std::uint64_t enough = is_refused_ ? 1 : kEarlyReturning;
  return !has_tried_edits_ && returning_count_ + pending >= enough ? SpaceNeed::kEdits
                                                                   : SpaceNeed::kAll;
}

// 空かなかった書き出しを、同じ理由で繰り返すことになるか。
bool SpaceAccount::is_repeated(std::uint64_t returning) const {
  return returning < retry_returning_ && std::chrono::steady_clock::now() < retry_at_;
}

void SpaceAccount::note_flush([[maybe_unused]] const Change& change, SpaceNeed tried,
                              bool was_freed) {
  if (was_freed) {
    // 削除などの記録だけで一部が空いても、空く場所が残っていれば、断ったことを忘れない。
    is_refused_ = is_refused_ && tried != SpaceNeed::kAll && returning_count_ > 0;
    has_refused_edit_ = has_refused_edit_ && is_refused_;
    has_tried_edits_ = false;
    retry_returning_ = 0;
    return;
  }
  if (tried == SpaceNeed::kEdits) {
    has_tried_edits_ = true;
  } else if (tried == SpaceNeed::kAll) {
    has_tried_edits_ = false;
    is_refused_ = false;
    has_refused_edit_ = false;
    settle();
    retry_returning_ = returning_total() + kEarlyReturning;
    retry_at_ = std::chrono::steady_clock::now() + kRetryInterval;
  }
}

std::uint64_t SpaceAccount::free_blocks() {
  const Change change = begin_change();
  settle();
  const std::int64_t usable = std::max<std::int64_t>(room() - needed(load_), 0);
  return static_cast<std::uint64_t>(usable) * kLogicalBlocksPerEccBlock;
}

std::uint64_t SpaceAccount::round_limit() const {
  const std::uint64_t free = real_free();
  return free - std::min(free, round_reserve());
}

bool SpaceAccount::is_tight() const { return real_free() < reserve_; }

void SpaceAccount::touch([[maybe_unused]] const Change& change, Ino ino) {
  stale_.insert(ino);
  has_uncounted_ = has_uncounted_ || !files_.contains(ino);
}

void SpaceAccount::replace(const Change& change, const Snapshot& before, const MetadataTree& next,
                           std::span<const Ino> changed, const UnrecordedLoad& load) {
  for (const Ino ino : changed) {
    add_returning(released_blocks(extents_of(before.node(ino)), extents_of(next.node(ino)),
                                  committer_.physical_reference()));
    held_.erase(ino);
    edited_.insert(ino);
    touch(change, ino);
  }
  load_ = load;
}

void SpaceAccount::add_unused([[maybe_unused]] const Change& change,
                              std::span<const BlockRange> unused) {
  add_returning(unused);
}

void SpaceAccount::hold_node([[maybe_unused]] const Change& change, Ino ino,
                             std::shared_ptr<const Node> node) {
  held_.insert_or_assign(ino, std::move(node));
}

void SpaceAccount::take([[maybe_unused]] const Change& change, std::uint64_t ecc_blocks) {
  base_ -= static_cast<std::int64_t>(ecc_blocks);
}

std::uint64_t SpaceAccount::take_moved(const Change& change, std::span<const FileExtent> extents,
                                       const FlushRange& range) {
  const DataArea area = committer_.data_area();
  const std::uint64_t end = range.offset + range.length;
  std::uint64_t moved = 0;
  for (std::uint64_t offset = range.offset; offset < end; offset += kEccBlockSize) {
    moved += has_promise(extents, offset, area) ? 1 : 0;
  }
  take(change, moved);
  return moved;
}

void SpaceAccount::refresh(const Change& change, std::span<const BlockRange> released,
                           const UnrecordedLoad& load, std::span<const Ino> unrecorded) {
  for (const EccPart& part :
       parts_of(released, committer_.data_area().first_ecc_block, returning_.size())) {
    returning_[part.index] &= ~part.bits;
  }
  returning_count_ = 0;
  for (std::size_t index = 0; index < returning_.size(); ++index) {
    returning_count_ += will_be_free(index) ? 1 : 0;
  }
  base_ = static_cast<std::int64_t>(real_free());
  quiet_.reset();
  read_metadata_space();
  load_ = load;
  for (const auto& [ino, node] : std::exchange(held_, {})) {
    touch(change, ino);
  }
  for (const Ino ino : std::exchange(edited_, {unrecorded.begin(), unrecorded.end()})) {
    touch(change, ino);
  }
  for (const Ino ino : unrecorded) {
    touch(change, ino);
  }
}

Result<PlacedReservation> SpaceAccount::place([[maybe_unused]] const Change& change,
                                              std::span<const ByteRange> ranges) {
  const std::uint64_t wanted = ecc_blocks_of(ranges);
  if (wanted + kept() > real_free()) {
    is_refused_ = true;
    return failure(ErrorCode::kNoSpace, "no space for the reservation");
  }
  PlacedReservation placed;
  for (const ByteRange& range : ranges) {
    // 書くときに 64 KiB の区切りごと移せるよう、ECC
    // ブロックの中の位置を区切りの中の位置とそろえる。
    auto lead = static_cast<std::uint32_t>((range.offset % kEccBlockSize) / kLogicalBlockSize);
    const Result<std::vector<DataRun>> taken = committer_.allocate_data(
        static_cast<std::uint32_t>(ecc_blocks_of(std::span<const ByteRange>{&range, 1})));
    const std::vector<DataRun>* runs = taken.value_or_null();
    if (runs == nullptr) {
      committer_.discard_data(placed.runs);
      return *taken.error_if_failed();
    }
    placed.runs.insert(placed.runs.end(), runs->begin(), runs->end());
    std::uint64_t cursor = 0;
    for (const DataRun& run : *runs) {
      const std::uint32_t first_block = run.first_block + lead;
      const std::uint32_t run_blocks = (run.ecc_blocks * kLogicalBlocksPerEccBlock) - lead;
      const std::uint64_t length = std::min<std::uint64_t>(
          std::uint64_t{run_blocks} * kLogicalBlockSize, range.length - cursor);
      const auto used = static_cast<std::uint32_t>(divide_up(length, kLogicalBlockSize));
      placed.extents.push_back(FileExtent{
          .file_offset = range.offset + cursor,
          .length = length,
          .location =
              LogicalBlockAddress{.logical_block_number = first_block,
                                  .partition_reference_number = committer_.physical_reference()},
          .kind = ExtentKind::kNotRecorded});
      cursor += length;
      if (lead > 0) {
        placed.unused.push_back(BlockRange{.first_block = run.first_block, .block_count = lead});
        lead = 0;
      }
      if (used < run_blocks) {
        placed.unused.push_back(
            BlockRange{.first_block = first_block + used, .block_count = run_blocks - used});
      }
    }
  }
  base_ -= static_cast<std::int64_t>(wanted);
  return placed;
}

void SpaceAccount::give_back([[maybe_unused]] const Change& change, std::span<const DataRun> runs) {
  committer_.discard_data(runs);
  for (const DataRun& run : runs) {
    base_ += run.ecc_blocks;
  }
}

SpaceAccount::FileDemand SpaceAccount::demand_of(
    Ino ino, const Node* edited, std::optional<ByteRange> extra,
    std::span<const DirtyLayer::DirtyStep> steps) const {
  DirtyLayer::Ranges dirty = dirty_.ranges_of(ino, source_);
  const auto held = held_.find(ino);
  const Node* node = held == held_.end() ? dirty.snapshot.node(ino) : held->second.get();
  node = edited == nullptr ? node : edited;
  FileDemand demand;
  if (node == nullptr || node->attr().kind != FileKind::kRegular) {
    return demand;
  }
  if (extra.has_value()) {
    const auto position =
        std::ranges::upper_bound(dirty.ranges, extra->offset, {}, &ByteRange::offset);
    dirty.ranges.insert(position, *extra);
    dirty.end = std::max(dirty.end, extra->offset + extra->length);
  }
  if (!steps.empty()) {
    dirty = DirtyLayer::apply_steps(std::move(dirty), steps);
  }
  const std::vector<FileExtent> extents = extents_of(node);
  demand.is_dirty = !dirty.ranges.empty();
  if (!demand.is_dirty) {
    const bool is_edited = edited != nullptr || edited_.contains(ino);
    demand.descriptors = is_edited ? descriptor_blocks(FilePlan{}, extents) : 0;
    return demand;
  }
  if (node->icb() != LogicalBlockAddress{}) {
    demand.entry_block = node->icb().logical_block_number / kLogicalBlocksPerEccBlock;
  }
  const FilePlan plan =
      plan_file(*node, dirty.ranges, dirty.end, committer_.data_area(), packs_tails_, max_extents_);
  demand.descriptors = descriptor_blocks(plan, extents);
  count_data(demand, plan, extents, dirty.covering, committer_.data_area());
  return demand;
}

void SpaceAccount::count_data(FileDemand& demand, const FilePlan& plan,
                              std::span<const FileExtent> extents,
                              std::span<const std::uint64_t> covering, const DataArea& area) {
  for (const PlannedRange& planned : plan.ranges) {
    if (!planned.first_block.has_value()) {
      demand.data.add_blocks(unpromised_blocks(planned.range, extents, area));
      demand.overwritten += overwritten_blocks(planned.range, extents, area);
    }
  }
  for (const std::uint64_t block : covering) {
    demand.data.add_blocks(has_promise(extents, block * kEccBlockSize, area) ? 1 : 0);
  }
  if (plan.tail.has_value()) {
    demand.data.add_tail(plan.tail->length);
  }
}

void SpaceAccount::put(Ino ino, const FileDemand& demand) {
  const auto found = files_.find(ino);
  if (found != files_.end()) {
    data_.remove(found->second.data);
    descriptors_ -= found->second.descriptors;
    overwritten_ -= found->second.overwritten;
    count_entry(found->second, false);
    files_.erase(found);
  }
  if (!demand.is_dirty && demand.descriptors == 0) {
    return;
  }
  data_.add(demand.data);
  descriptors_ += demand.descriptors;
  overwritten_ += demand.overwritten;
  count_entry(demand, true);
  files_.emplace(ino, demand);
}

void SpaceAccount::count_entry(const FileDemand& demand, bool is_added) {
  if (!demand.is_dirty) {
    return;
  }
  dirty_files_ += is_added ? 1 : std::numeric_limits<std::uint64_t>::max();
  if (!demand.entry_block.has_value()) {
    return;
  }
  if (is_added) {
    ++entry_blocks_[*demand.entry_block];
    return;
  }
  const auto counted = entry_blocks_.find(*demand.entry_block);
  if (--counted->second == 0) {
    entry_blocks_.erase(counted);
  }
}

void SpaceAccount::settle() {
  for (const Ino ino : std::exchange(stale_, {})) {
    put(ino, demand_of(ino, nullptr, std::nullopt, {}));
  }
  has_uncounted_ = false;
}

std::int64_t SpaceAccount::room() const noexcept {
  return base_ - static_cast<std::int64_t>(kept());
}

// 新しい内容を受け付けるときに残す ECC ブロックの数。ジャーナルから戻す間は、書き出しが使わない分
// だけを残す。止まったときに使用中のまま残った場所の分、前に受け付けたときより空きが少ないためである。
std::uint64_t SpaceAccount::kept() const noexcept {
  return is_restoring_ ? round_reserve() : reserve_;
}

std::uint64_t SpaceAccount::round_reserve() const noexcept {
  return std::min(reserve_, (reserve_ / 2) + kDescriptorEccBlocks);
}

void SpaceAccount::set_restoring(bool is_restoring) {
  const std::scoped_lock held(mutex_);
  is_restoring_ = is_restoring;
}

std::int64_t SpaceAccount::needed(const UnrecordedLoad& load) const {
  return static_cast<std::int64_t>(
      data_.ecc_blocks() + (data_.tails() / kTailsPerSpareBlock) +
      metadata_ecc_blocks(load, dirty_files_, entry_blocks_.size(), descriptors_));
}

std::int64_t SpaceAccount::most_needed(std::uint64_t extra_touched) const noexcept {
  const std::uint64_t touched = dirty_.touched_ecc_blocks() + extra_touched;
  return static_cast<std::int64_t>(
      (touched * 2) + metadata_ecc_blocks(load_, touched, touched,
                                          descriptors_ + (touched * kDescriptorBlocksPerTouched)));
}

std::uint64_t SpaceAccount::logical_blocks(const UnrecordedLoad& load) const {
  return ((data_.ecc_blocks() + (data_.tails() / kTailsPerSpareBlock)) *
          kLogicalBlocksPerEccBlock) +
         metadata_blocks(load, dirty_files_, entry_blocks_.size(), descriptors_);
}

std::uint64_t SpaceAccount::metadata_blocks(const UnrecordedLoad& load, std::uint64_t files,
                                            std::uint64_t entry_blocks,
                                            std::uint64_t descriptors) const noexcept {
  // BD-RE は、すでにある File Entry を同じ位置に書き直す。作ったファイルは編集の数に入っている。
  const std::uint64_t nodes = load.nodes + (committer_.is_write_once() ? files : 0);
  const std::uint64_t appended = (nodes * kMetadataBlocksPerFile) +
                                 (load.name_bytes / kLogicalBlockSize) + descriptors +
                                 (load.attribute_ecc_blocks * kLogicalBlocksPerEccBlock);
  if (committer_.is_write_once()) {
    return appended + ((load.entry_ecc_blocks + entry_blocks) * kLogicalBlocksPerEccBlock);
  }
  return appended - std::min(appended, metadata_free_ * kLogicalBlocksPerEccBlock);
}

std::uint64_t SpaceAccount::metadata_ecc_blocks(const UnrecordedLoad& load, std::uint64_t files,
                                                std::uint64_t entry_blocks,
                                                std::uint64_t descriptors) const noexcept {
  const std::uint64_t blocks =
      divide_up(metadata_blocks(load, files, entry_blocks, descriptors), kLogicalBlocksPerEccBlock);
  if (blocks == 0) {
    return 0;
  }
  if (committer_.is_write_once()) {
    return blocks + kExtensionOverwrites + (metadata_spans_ / kSpansPerDescriptor);
  }
  return divide_up(blocks, kMetadataExtensionEccBlocks) * kMetadataExtensionEccBlocks;
}

std::uint64_t SpaceAccount::returning_total() const noexcept {
  return returning_count_ + overwritten_;
}

std::uint64_t SpaceAccount::real_free() const noexcept {
  if (committer_.is_write_once()) {
    return committer_.free_blocks() / kLogicalBlocksPerEccBlock;
  }
  return committer_.free_space().physical.free_ecc_blocks();
}

void SpaceAccount::read_metadata_space() {
  const FreeSpaceMap& metadata = committer_.free_space().metadata;
  metadata_free_ = metadata.free_ecc_blocks();
  metadata_spans_ = metadata.spans().size();
  has_many_gaps_ = metadata.has_many_gaps();
  extension_overhead_ = committer_.extension_overhead();
}

// 外れたブロックは空きでも数え済みでもないので、ECC ブロックの全体がそろうのは 1 度だけである。
void SpaceAccount::add_returning(std::span<const BlockRange> blocks) {
  for (const EccPart& part :
       parts_of(blocks, committer_.data_area().first_ecc_block, returning_.size())) {
    returning_[part.index] |= part.bits;
    returning_count_ += will_be_free(part.index) ? 1 : 0;
  }
}

bool SpaceAccount::will_be_free(std::size_t index) const noexcept {
  const std::uint32_t returning = returning_[index];
  if (returning == 0) {
    return false;
  }
  const auto block = static_cast<std::uint32_t>(committer_.data_area().first_ecc_block +
                                                (index * kLogicalBlocksPerEccBlock));
  return (returning | committer_.free_space().physical.free_mask(block)) ==
         std::numeric_limits<std::uint32_t>::max();
}

}  // namespace rurifs
