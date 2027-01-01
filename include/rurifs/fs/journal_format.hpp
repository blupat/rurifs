#ifndef RURIFS_FS_JOURNAL_FORMAT_HPP
#define RURIFS_FS_JOURNAL_FORMAT_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/fs/attr_change.hpp"
#include "rurifs/fs/metadata_tree.hpp"
#include "rurifs/udf/overwrite_observer.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"

namespace rurifs {

inline constexpr std::size_t kSegmentHeaderBytes = 64;
inline constexpr std::size_t kRecordHeaderBytes = 32;

enum class JournalLog : std::uint8_t { kChanges = 1, kDisc = 2 };

enum class StopReason : std::uint8_t { kLimit = 1, kHostIo = 2, kNotReplayed = 3 };

// ノードの値（操作の後の値）
struct NodeValue {
  Ino ino = 0;
  FileKind kind = FileKind::kRegular;
  std::uint64_t unique_id = 0;
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint32_t link_count = 0;
  std::uint64_t size = 0;
  Timestamps times;
  std::string symlink_target;
  ExtendedAttributeSpaces spaces;
};

// ディレクトリの名前 1 つの操作の後の値。entry が無ければ名前を除いた
struct EntryValue {
  Ino directory = 0;
  std::string name;
  std::optional<DirEntry> entry;
};

struct DataRecord {
  Ino ino = 0;
  std::uint64_t offset = 0;
  std::vector<std::byte> bytes;
};

struct NamespaceRecord {
  std::vector<EntryValue> entries;
  std::vector<NodeValue> nodes;
  std::vector<Ino> removed;
};

struct AttributeRecord {
  Ino ino = 0;
  AttrChange change;
};

struct AllocateRecord {
  Ino ino = 0;
  FallocateMode mode = FallocateMode::kReserve;
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

struct NodeRecord {
  NodeValue node;
};

struct BeginMarker {
  bool is_resumed = false;
};

struct StopMarker {
  StopReason reason = StopReason::kLimit;
};

// 記録していない変更が残る inode と、残っている最初の通し番号
struct UnrecordedFrom {
  Ino ino = 0;
  std::uint64_t first = 0;
};

// 記録した印。through 以下のレコードは、関わる inode がどれも unrecorded に無いか、どの first
// より前なら、 ディスクに記録済みである
struct RecordedMarker {
  std::uint64_t through = 0;
  std::vector<UnrecordedFrom> unrecorded;
};

struct WatchedBlock {
  Lba lba = 0;
  std::uint64_t crc = 0;
};

struct StateRecord {
  std::vector<WatchedBlock> blocks;
  std::optional<std::uint64_t> recorded_blocks;
  bool is_applicable = true;
  BlockCandidates candidates{};  // 残っている空きに戻す候補（BD-RE）
};

struct AppendNotice {
  Lba first = 0;
  std::uint32_t blocks = 0;
};

struct OverwriteImage {
  Lba lba = 0;
  std::vector<std::byte> bytes;
};

struct OverwriteRecord {
  std::vector<OverwriteImage> images;
};

// 空きに戻す候補に足すブロック
struct CandidateRecord {
  BlockCandidates added;
};

using ChangeRecord = std::variant<DataRecord, NamespaceRecord, AttributeRecord, AllocateRecord,
                                  NodeRecord, BeginMarker, StopMarker, RecordedMarker>;
using DiscRecord = std::variant<StateRecord, AppendNotice, OverwriteRecord, CandidateRecord>;

template <typename Record>
struct Sequenced {
  std::uint64_t sequence = 0;
  Record record;
};

struct SegmentHeader {
  JournalLog log = JournalLog::kChanges;
  std::uint32_t number = 0;
  JournalKey key{};
  std::uint64_t first_sequence = 0;
};

struct RecordPart {
  std::vector<std::byte> fields;
  std::span<const std::byte> borrowed;
};

class EncodedRecord {
 public:
  explicit EncodedRecord(std::vector<RecordPart> parts) noexcept;

  [[nodiscard]] std::vector<std::span<const std::byte>> pieces() const&;
  [[nodiscard]] std::vector<std::span<const std::byte>> pieces() const&& = delete;

 private:
  std::vector<RecordPart> parts_;
};

[[nodiscard]] NodeValue node_value_of(const Node& node);
[[nodiscard]] std::vector<std::byte> encode_segment_header(const SegmentHeader& header);
[[nodiscard]] Result<SegmentHeader> decode_segment_header(std::span<const std::byte> bytes,
                                                          JournalLog log, const JournalKey& key);
[[nodiscard]] EncodedRecord encode_change(std::uint64_t sequence, const ChangeRecord& record);
EncodedRecord encode_change(std::uint64_t sequence, const ChangeRecord&& record) = delete;
[[nodiscard]] EncodedRecord encode_disc(std::uint64_t sequence, const DiscRecord& record);
EncodedRecord encode_disc(std::uint64_t sequence, const DiscRecord&& record) = delete;
[[nodiscard]] EncodedRecord encode_overwrite(std::uint64_t sequence,
                                             std::span<const EccImage> images);
[[nodiscard]] Result<std::vector<Sequenced<ChangeRecord>>> decode_changes(
    std::span<const std::byte> segment, const JournalKey& key);
[[nodiscard]] Result<std::vector<Sequenced<DiscRecord>>> decode_discs(
    std::span<const std::byte> segment, const JournalKey& key);

}  // namespace rurifs

#endif  // RURIFS_FS_JOURNAL_FORMAT_HPP
