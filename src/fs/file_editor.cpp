#include "rurifs/fs/file_editor.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/extent_edit.hpp"
#include "rurifs/fs/flush_plan.hpp"
#include "rurifs/fs/posix_acl.hpp"
#include "rurifs/fs/xattr_editor.hpp"
#include "rurifs/fs/xattr_view.hpp"
#include "rurifs/udf/xattr_space.hpp"

namespace rurifs {
namespace {

constexpr std::uint32_t kPermissionBits = 0777;

FileTime now_file_time() {
  return std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
}

Error failure(ErrorCode code, std::string detail) {
  return Error{
      .code = code, .sense = std::nullopt, .lba = std::nullopt, .detail = std::move(detail)};
}

std::uint64_t round_down(std::uint64_t offset) noexcept {
  return offset / kLogicalBlockSize * kLogicalBlockSize;
}

std::uint64_t round_up(std::uint64_t offset) noexcept {
  return round_down(offset + kLogicalBlockSize - 1);
}

bool is_reservation(FallocateMode mode) noexcept {
  return mode == FallocateMode::kReserve || mode == FallocateMode::kReserveKeepSize;
}

bool needs_space(const AttrChange& change, const Node& node) noexcept {
  // ディレクトリの内容も embedded data として持つので、種類も見る。
  return change.size.has_value() || (node.attr().kind == FileKind::kRegular &&
                                     std::holds_alternative<EmbeddedData>(node.content()));
}

void set_time(FileTime& time, bool& is_invalid, std::optional<FileTime> value) noexcept {
  if (value.has_value()) {
    time = *value;
    is_invalid = false;
  }
}

// 積んだ手順の、内容を持たない範囲をサイズで切り、空になったものを除く。
std::vector<DirtyLayer::DirtyStep> finished_steps(std::span<const DirtyLayer::DirtyStep> steps,
                                                  std::uint64_t size) {
  std::vector<DirtyLayer::DirtyStep> finished;
  for (DirtyLayer::DirtyStep step : steps) {
    const bool is_fill = step.kind == DirtyLayer::DirtyStep::Kind::kFill && step.content.empty();
    if (is_fill || step.kind == DirtyLayer::DirtyStep::Kind::kZero) {
      step.second = std::min(step.second, size);
      if (step.first >= step.second) {
        continue;
      }
    }
    if (is_fill) {
      step.content.resize(static_cast<std::size_t>(step.second - step.first));
    }
    finished.push_back(std::move(step));
  }
  return finished;
}

}  // namespace

FileEditor::FileEditor(SnapshotSource& source, DirtyLayer& dirty, TreeWriter& writer,
                       MetadataCommitter& committer, SpaceAccount& space, FileSystem& filesystem,
                       Statistics& statistics, std::uint32_t max_extents) noexcept
    : source_(source),
      dirty_(dirty),
      writer_(writer),
      committer_(committer),
      space_(space),
      fs_(filesystem),
      statistics_(statistics),
      max_extents_(max_extents) {}

Result<InodeAttr> FileEditor::set_attributes(Ino ino, const AttrChange& change) {
  {
    const EditGuard edits = writer_.hold_edits();
    const Snapshot snap = source_.acquire();
    const Node* node = snap.node(ino);
    if (node == nullptr) {
      return failure(ErrorCode::kNotFound, "no such inode");
    }
    Result<Draft> drafted = draft_of(ino, *node, change.size.has_value());
    Draft* draft = drafted.value_or_null();
    if (draft == nullptr) {
      return *drafted.error_if_failed();
    }
    const FileTime now = now_file_time();
    if (change.size.has_value()) {
      const Result<void> resized = resize(*draft, *change.size);
      const Error* unresized = resized.error_if_failed();
      if (unresized != nullptr) {
        return *unresized;
      }
      draft->access = now;
      draft->modify = now;
      draft->attribute = now;
    }
    if (change.mode.has_value()) {
      draft->attr.mode = (draft->attr.mode & ~kPermissionBits) | (*change.mode & kPermissionBits);
      draft->attribute = now;
      const Result<void> synced = sync_acl(*node, *change.mode, *draft);
      const Error* unsynced = synced.error_if_failed();
      if (unsynced != nullptr) {
        return *unsynced;
      }
    }
    if (change.uid.has_value()) {
      draft->attr.uid = *change.uid;
      draft->attribute = now;
    }
    if (change.gid.has_value()) {
      draft->attr.gid = *change.gid;
      draft->attribute = now;
    }
    if (change.access.has_value()) {
      draft->access = change.access;
      draft->attribute = now;
    }
    if (change.modify.has_value()) {
      draft->modify = change.modify;
      draft->attribute = now;
    }
    // 戻したときに同じ日時になるように、決めたアクセス日時・更新日時をレコードに入れる
    AttrChange recorded = change;
    recorded.access = draft->access;
    recorded.modify = draft->modify;
    const ChangeRecord record = AttributeRecord{.ino = ino, .change = recorded};
    const SpaceAccount::Change space = space_.begin_change();
    const Result<void> admitted = needs_space(change, *node)
                                      ? admit_or_recount(space, ino, *node, *draft)
                                      : admit_attributes(edits, space, *node, *draft);
    const Error* full = admitted.error_if_failed();
    if (full != nullptr) {
      return *full;
    }
    publish(edits, space, snap, ino, *node, *draft, node->attr().kind == FileKind::kRegular,
            record);
  }
  return fs_.getattr(source_.acquire(), ino);
}

Result<void> FileEditor::allocate(Ino ino, FallocateMode mode, std::uint64_t offset,
                                  std::uint64_t length) {
  add_counter(statistics_.fallocate_calls, 1);
  add_counter(statistics_.fallocate_bytes, length);
  if (length == 0 || length > std::numeric_limits<std::uint64_t>::max() - offset) {
    return failure(ErrorCode::kInvalidOption, "the fallocate range is empty or too large");
  }
  const EditGuard edits = writer_.hold_edits();
  const Snapshot snap = source_.acquire();
  const Node* node = snap.node(ino);
  if (node == nullptr) {
    return failure(ErrorCode::kNotFound, "no such inode");
  }
  Result<Draft> drafted = draft_of(ino, *node, true);
  Draft* draft = drafted.value_or_null();
  if (draft == nullptr) {
    return *drafted.error_if_failed();
  }
  const std::uint64_t size = draft->size;
  const Result<void> applied = apply_allocate(*draft, mode, offset, length);
  const Error* refused = applied.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  // 追記型では容量の検査だけを行う。日時だけを記録すると、ディスクの空きを使うためである。
  if (committer_.is_write_once() && is_reservation(mode) && draft->size == size) {
    return {};
  }
  const SpaceAccount::Change change = space_.begin_change();
  const Result<void> admitted = admit_or_recount(change, ino, *node, *draft);
  const Error* full = admitted.error_if_failed();
  if (full != nullptr) {
    writer_.add_allocated(edits, draft->runs);
    return *full;
  }
  const FileTime now = now_file_time();
  draft->access = now;
  draft->modify = now;
  draft->attribute = now;
  ChangeRecord record =
      AllocateRecord{.ino = ino, .mode = mode, .offset = offset, .length = length};
  if (committer_.is_write_once() && is_reservation(mode)) {
    // 追記型の予約が残すのはサイズだけである。予約として戻すと、書き終えた後の空きで断ってしまう。
    AttrChange grown;
    grown.size = draft->size;
    record = AttributeRecord{.ino = ino, .change = grown};
  }
  publish(edits, change, snap, ino, *node, *draft, true, record);
  return {};
}

Result<FileEditor::Draft> FileEditor::draft_of(Ino ino, const Node& node, bool is_resize) {
  const FileKind kind = node.attr().kind;
  if (is_resize && kind == FileKind::kDirectory) {
    return failure(ErrorCode::kIsDirectory, "the inode is a directory");
  }
  if (is_resize && kind != FileKind::kRegular) {
    return failure(ErrorCode::kPermissionDenied, "only regular files can be resized");
  }
  Draft draft;
  draft.attr = node.attr();
  if (kind != FileKind::kRegular) {
    draft.size = node.attr().size;
    return draft;
  }
  draft.size = std::max(node.attr().size, dirty_.end_of(ino, source_).end);
  const auto* extents = std::get_if<std::vector<FileExtent>>(&node.content());
  if (extents != nullptr) {
    draft.extents = *extents;
    cover_tail(draft, node.attr().size);
    const std::uint64_t covered = covered_end(draft.extents);
    if (covered % kLogicalBlockSize != 0 && covered < draft.size) {
      draft.extents = extend_last_to_block(draft.extents);
    }
    if (covered_end(draft.extents) < draft.size) {
      const Result<void> checked = check_growth(draft, draft.size - covered_end(draft.extents));
      const Error* refused = checked.error_if_failed();
      if (refused != nullptr) {
        return *refused;
      }
      draft.extents = set_hole(draft.extents, covered_end(draft.extents), draft.size);
    }
    return draft;
  }
  const auto& embedded = std::get<EmbeddedData>(node.content());
  const std::span<const std::byte> content = std::span<const std::byte>{embedded}.first(
      std::min<std::size_t>(embedded.size(), static_cast<std::size_t>(node.attr().size)));
  if (!content.empty()) {
    draft.steps.push_back(
        DirtyLayer::DirtyStep{.kind = DirtyLayer::DirtyStep::Kind::kFill,
                              .first = 0,
                              .second = 0,
                              .content = std::vector<std::byte>(content.begin(), content.end())});
  }
  draft.extents = set_hole({}, 0, draft.size);
  return draft;
}

void FileEditor::cover_tail(Draft& draft, std::uint64_t recorded) {
  if (recorded % kLogicalBlockSize == 0 || recorded >= draft.size) {
    return;
  }
  const std::uint64_t end = std::min(round_up(recorded), draft.size);
  draft.steps.push_back(DirtyLayer::DirtyStep{
      .kind = DirtyLayer::DirtyStep::Kind::kFill,
      .first = recorded,
      .second = 0,
      .content = std::vector<std::byte>(static_cast<std::size_t>(end - recorded))});
}

Result<void> FileEditor::check_growth(const Draft& draft, std::uint64_t length) const {
  const std::uint64_t pieces = (length + kMaxExtentLength - 1) / kMaxExtentLength;
  if (draft.extents.size() + pieces > max_extents_) {
    return failure(ErrorCode::kNoSpace, "the file would exceed the extent limit");
  }
  return {};
}

Result<void> FileEditor::grow(Draft& draft, std::uint64_t size) const {
  if (size <= draft.size) {
    return {};
  }
  return resize(draft, size);
}

Result<void> FileEditor::resize(Draft& draft, std::uint64_t size) const {
  if (size > draft.size) {
    const Result<void> checked =
        check_growth(draft, size - std::min(size, covered_end(draft.extents)));
    const Error* refused = checked.error_if_failed();
    if (refused != nullptr) {
      return *refused;
    }
  }
  if (size < draft.size) {
    draft.steps.push_back(DirtyLayer::DirtyStep{.kind = DirtyLayer::DirtyStep::Kind::kDiscard,
                                                .first = size,
                                                .second = std::numeric_limits<std::uint64_t>::max(),
                                                .content = {}});
    draft.extents = cut_extents(draft.extents, size);
  } else if (size > draft.size) {
    prepare_tail(draft);
    if (covered_end(draft.extents) < size) {
      draft.extents = set_hole(draft.extents, covered_end(draft.extents), size);
    }
  }
  draft.size = size;
  return {};
}

void FileEditor::prepare_tail(Draft& draft) {
  const std::uint64_t old = draft.size;
  if (old % kLogicalBlockSize != 0) {
    draft.steps.push_back(DirtyLayer::DirtyStep{.kind = DirtyLayer::DirtyStep::Kind::kFill,
                                                .first = old,
                                                .second = round_up(old),
                                                .content = {}});
  }
  if (covered_end(draft.extents) % kLogicalBlockSize != 0) {
    draft.extents = extend_last_to_block(draft.extents);
  }
}

Result<void> FileEditor::reserve_write_once(std::uint64_t begin, std::uint64_t end) const {
  const std::uint64_t wanted_blocks =
      ((round_up(end) - round_down(begin) + kEccBlockSize - 1) / kEccBlockSize) *
      kLogicalBlocksPerEccBlock;
  if (wanted_blocks > committer_.free_blocks()) {
    return failure(ErrorCode::kNoSpace, "no space for the reservation");
  }
  return {};
}

Result<void> FileEditor::reserve(Draft& draft, std::uint64_t begin, std::uint64_t end) const {
  if (round_up(end) > covered_end(draft.extents)) {
    prepare_tail(draft);
  }
  if (committer_.is_write_once()) {
    return reserve_write_once(begin, end);
  }
  const std::uint64_t last = round_up(end);
  const Result<void> checked =
      check_growth(draft, last - std::min(last, covered_end(draft.extents)));
  const Error* refused = checked.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  // サイズより後ろに種別 2 があると、次のマウントで誤りとして扱うので、間も予約する。
  const std::uint64_t first = std::min(round_down(begin), round_up(draft.size));
  draft.reserved = holes_in(draft.extents, first, last);
  return {};
}

// 予約する穴に ECC ブロックを割り当て、下書きが使える空きに入るかを確かめる。
Result<void> FileEditor::admit(const SpaceAccount::Change& change, Ino ino, const Node& node,
                               Draft& draft) {
  std::uint64_t taken = 0;
  if (!draft.reserved.empty()) {
    Result<PlacedReservation> result = space_.place(change, draft.reserved);
    PlacedReservation* placed = result.value_or_null();
    if (placed == nullptr) {
      return *result.error_if_failed();
    }
    draft.extents = place_extents(draft.extents, placed->extents);
    draft.runs = std::move(placed->runs);
    draft.unused = std::move(placed->unused);
    for (const DataRun& run : draft.runs) {
      taken += run.ecc_blocks;
    }
  }
  if (draft.extents.size() > max_extents_) {
    space_.give_back(change, draft.runs);
    return failure(ErrorCode::kNoSpace, "the file would exceed the extent limit");
  }
  InodeAttr attr = draft.attr;
  attr.size = draft.size;
  const Node edited(attr, {}, draft.extents, draft.size, node.has_named_streams(), nullptr,
                    node.icb());
  if (!space_.admits_node(change, ino, edited, finished_steps(draft.steps, draft.size), taken)) {
    space_.give_back(change, draft.runs);
    return failure(ErrorCode::kNoSpace, "no space for the edited file");
  }
  return {};
}

void FileEditor::zero(Draft& draft, std::uint64_t begin, std::uint64_t end) {
  if (begin >= end) {
    return;
  }
  const std::uint64_t first = round_up(begin);
  const std::uint64_t last = round_down(end);
  if (first >= last) {
    draft.steps.push_back(DirtyLayer::DirtyStep{
        .kind = DirtyLayer::DirtyStep::Kind::kZero, .first = begin, .second = end, .content = {}});
    return;
  }
  draft.extents = set_hole(draft.extents, first, last);
  draft.steps.push_back(DirtyLayer::DirtyStep{.kind = DirtyLayer::DirtyStep::Kind::kDiscard,
                                              .first = first,
                                              .second = last - first,
                                              .content = {}});
  draft.steps.push_back(DirtyLayer::DirtyStep{
      .kind = DirtyLayer::DirtyStep::Kind::kZero, .first = begin, .second = first, .content = {}});
  draft.steps.push_back(DirtyLayer::DirtyStep{
      .kind = DirtyLayer::DirtyStep::Kind::kZero, .first = last, .second = end, .content = {}});
}

Result<void> FileEditor::apply_allocate(Draft& draft, FallocateMode mode, std::uint64_t offset,
                                        std::uint64_t length) {
  const Result<void> applied = apply_mode(draft, mode, offset, length);
  const Error* refused = applied.error_if_failed();
  if (refused != nullptr) {
    return *refused;
  }
  if (draft.extents.size() > max_extents_) {
    return failure(ErrorCode::kNoSpace, "the file would exceed the extent limit");
  }
  return {};
}

Result<void> FileEditor::apply_mode(Draft& draft, FallocateMode mode, std::uint64_t offset,
                                    std::uint64_t length) {
  const std::uint64_t end = offset + length;
  switch (mode) {
    case FallocateMode::kReserve: {
      const Result<void> grown = grow(draft, end);
      const Error* ungrown = grown.error_if_failed();
      if (ungrown != nullptr) {
        return *ungrown;
      }
      return reserve(draft, offset, end);
    }
    case FallocateMode::kReserveKeepSize:
      return reserve(draft, offset, end);
    case FallocateMode::kPunchHole:
    case FallocateMode::kZeroRangeKeepSize:
      zero(draft, offset, std::min(end, draft.size));
      return {};
    case FallocateMode::kZeroRange: {
      const Result<void> grown = grow(draft, end);
      const Error* ungrown = grown.error_if_failed();
      if (ungrown != nullptr) {
        return *ungrown;
      }
      zero(draft, offset, end);
      return {};
    }
    case FallocateMode::kUnsupported:
      break;
  }
  return failure(ErrorCode::kNotSupported, "the fallocate mode is not supported");
}

void FileEditor::publish(const EditGuard& edits, const SpaceAccount::Change& change,
                         const Snapshot& snap, Ino ino, const Node& node, Draft& draft,
                         bool has_content, const ChangeRecord& record) {
  const std::vector<DirtyLayer::DirtyStep> steps = finished_steps(draft.steps, draft.size);
  InodeAttr attr = draft.attr;
  const std::optional<FileTime> written = dirty_.modified_of(ino);
  set_time(attr.times.access, attr.times.access_invalid, written);
  set_time(attr.times.modify, attr.times.modify_invalid, written);
  set_time(attr.times.attribute, attr.times.attribute_invalid, written);
  set_time(attr.times.access, attr.times.access_invalid, draft.access);
  set_time(attr.times.modify, attr.times.modify_invalid, draft.modify);
  set_time(attr.times.attribute, attr.times.attribute_invalid, draft.attribute);
  FileContent content = node.content();
  std::uint64_t covered = node.covered_length();
  if (has_content) {
    attr.size = draft.size;
    attr.blocks = st_blocks_of(draft.extents);
    covered = std::max(draft.size, covered_end(draft.extents));
    content = std::move(draft.extents);
  }
  std::shared_ptr<const ExtendedAttributeSpaces> spaces;
  if (draft.spaces.has_value()) {
    spaces = *draft.spaces;
  } else if (node.xattr_spaces() != nullptr) {
    spaces = std::make_shared<const ExtendedAttributeSpaces>(*node.xattr_spaces());
  }
  const std::span<const DirEntry> children = node.children();
  auto edited = std::make_shared<const Node>(
      attr, std::vector<DirEntry>(children.begin(), children.end()), std::move(content), covered,
      node.has_named_streams(), std::move(spaces), node.icb());
  const std::array<std::shared_ptr<const Node>, 1> replaced{edited};
  const std::array<Ino, 1> changed{ino};
  auto next = std::make_shared<const MetadataTree>(snap.version()->with_nodes(replaced));
  writer_.add_abandoned(edits, *next, changed);
  const std::optional<DirtyLayer::Clock::time_point> dirtied = dirty_.since_of(ino);
  if (dirtied.has_value()) {
    writer_.date_back(edits, ino, *dirtied);
  }
  writer_.add_unused(edits, draft.unused);
  writer_.add_allocated(edits, draft.runs);
  space_.replace(change, snap, *next, changed, writer_.unrecorded_load(edits));
  space_.add_unused(change, draft.unused);
  dirty_.edit(ino, steps, source_, std::move(next), written, &record);
}

// 断ったら、そのファイルの量を次の判定で数え直させる。
Result<void> FileEditor::admit_or_recount(const SpaceAccount::Change& change, Ino ino,
                                          const Node& node, Draft& draft) {
  Result<void> admitted = admit(change, ino, node, draft);
  if (admitted.error_if_failed() != nullptr) {
    space_.touch(change, ino);
  }
  return admitted;
}

// 属性だけの変更を記録できるか。ディレクトリは、内容の全体を書き直すことがある。
Result<void> FileEditor::admit_attributes(const EditGuard& edits,
                                          const SpaceAccount::Change& change, const Node& node,
                                          const Draft& draft) {
  std::shared_ptr<const ExtendedAttributeSpaces> spaces;
  if (draft.spaces.has_value()) {
    spaces = *draft.spaces;
  } else if (node.xattr_spaces() != nullptr) {
    spaces = std::make_shared<const ExtendedAttributeSpaces>(*node.xattr_spaces());
  }
  const std::span<const DirEntry> children = node.children();
  const std::array<std::shared_ptr<const Node>, 1> edited{std::make_shared<const Node>(
      draft.attr, std::vector<DirEntry>(children.begin(), children.end()), node.content(),
      node.covered_length(), node.has_named_streams(), std::move(spaces), node.icb())};
  if (!space_.admits_edit(change, writer_.load_after(edits, edited, {}, {}))) {
    return failure(ErrorCode::kNoSpace, "no space to record the attributes");
  }
  return {};
}

// ノードが Access ACL を持てば、許可を `mode` に合わせた ACL の空間を下書きに入れる
Result<void> FileEditor::sync_acl(const Node& node, std::uint32_t mode, Draft& draft) {
  Logger quiet;
  const std::vector<XattrEntry> stored = collect_xattrs(node.xattr_spaces(), quiet);
  const auto found = std::ranges::find(stored, kAccessAclName, &XattrEntry::name);
  if (found == stored.end()) {
    return {};
  }
  const Result<std::vector<AclEntry>> parsed = parse_acl(found->value);
  const std::vector<AclEntry>* entries = parsed.value_or_null();
  if (entries == nullptr) {
    return *parsed.error_if_failed();
  }
  const std::vector<std::byte> value = encode_acl(with_permission_bits(*entries, mode));
  Result<ExtendedAttributeSpaces> edited =
      with_xattr(*node.xattr_spaces(), kAccessAclName, std::span<const std::byte>{value},
                 attribute_room(node));
  const ExtendedAttributeSpaces* spaces = edited.value_or_null();
  if (spaces == nullptr) {
    return *edited.error_if_failed();
  }
  draft.spaces = std::make_shared<const ExtendedAttributeSpaces>(*spaces);
  return {};
}

}  // namespace rurifs
