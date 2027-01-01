#ifndef RURIFS_DUMP_REPORTER_HPP
#define RURIFS_DUMP_REPORTER_HPP

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rurifs/common/error.hpp"
#include "rurifs/common/parse_failure.hpp"
#include "rurifs/common/statistics.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/udf/format_support.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

enum class Section : std::uint8_t {
  kVrs,
  kAnchor,
  kVds,
  kPartition,
  kFileSet,
  kTree,
  kXattr,
  kCapacity,
  kSummary,
};

inline constexpr std::array<Section, 9> kAllSections{
    Section::kVrs,  Section::kAnchor, Section::kVds,      Section::kPartition, Section::kFileSet,
    Section::kTree, Section::kXattr,  Section::kCapacity, Section::kSummary,
};

[[nodiscard]] std::string_view to_string(Section section) noexcept;

[[nodiscard]] std::optional<Section> parse_section(std::string_view name) noexcept;

[[nodiscard]] bool is_mapped(PartitionMapKind kind) noexcept;

[[nodiscard]] std::string to_hex(std::span<const std::byte> bytes);

[[nodiscard]] std::string to_hex(std::uint64_t value, std::size_t digits);

[[nodiscard]] std::string to_octal(std::uint32_t value, std::size_t digits);

[[nodiscard]] std::string format_iso8601(FileTime time);

enum class Format : std::uint8_t { kText, kJson };

struct HexdumpRequest {
  std::uint64_t lba = 0;
  std::uint32_t count = 1;
  bool annotate = false;
};

struct DumpOptions {
  std::string target;
  Section section = Section::kSummary;
  Format format = Format::kText;
  std::optional<HexdumpRequest> hexdump;

  std::optional<std::string> path;

  std::optional<std::uint16_t> session = std::nullopt;

  bool exclusive = true;

  // F-30。ジャーナルのディレクトリ。あればディスクを開かずにジャーナルを出す
  std::optional<std::string> journal;
};

struct RecordedTrackView {
  std::uint16_t session = 0;
  Lba start = 0;
  std::optional<Lba> last_recorded_address;
  std::optional<Lba> recorded_end;
};

struct RecordedRange {
  std::optional<Lba> last_recorded_address;
  std::optional<Lba> recorded_end;

  std::vector<RecordedTrackView> tracks;
};

struct ReadSession {
  std::uint16_t number = 0;
  Lba start = 0;
};

struct TreeNode {
  std::string name;
  Ino ino = 0;
  FileKind kind = FileKind::kUnsupported;
  std::uint64_t size = 0;
  bool hidden = false;
  std::uint32_t link_count = 1;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
  std::uint32_t mode = 0;
  std::uint64_t blocks = 0;
  bool has_named_streams = false;
  std::uint64_t covered_length = 0;
  bool extents_truncated = false;
  bool refers_to_unrecorded = false;
  Timestamps times;
  std::vector<FileExtent> extents;
  std::optional<std::string> symlink_target;
  std::vector<TreeNode> children;
};

struct CapacityStats {
  std::uint64_t unrecoverable_bytes = 0;
  std::uint64_t padding_bytes = 0;
  std::uint64_t file_count = 0;
  std::uint64_t extent_count = 0;
  std::uint64_t max_extents = 0;
};

struct XattrTarget {
  std::string path;
  Ino ino = 0;
  FileKind kind = FileKind::kUnsupported;
  std::vector<RawExtendedAttribute> raw;
  std::vector<XattrEntry> mapped;
};

struct XattrDump {
  std::vector<XattrTarget> targets;

  std::uint64_t scanned_files = 0;
};

struct AnnotatedField {
  std::size_t offset = 0;
  std::size_t length = 0;
  std::string name;
  std::optional<std::string> value;
};

struct AnnotatedBlock {
  Lba lba = 0;
  std::size_t offset = 0;
  std::string_view descriptor;
  bool all_zero = false;
  std::optional<Error> problem;
  std::vector<AnnotatedField> fields;
};

[[nodiscard]] std::span<const std::byte> block_bytes(std::span<const std::byte> hexdump,
                                                     const AnnotatedBlock& block,
                                                     const HexdumpRequest& request) noexcept;

struct DumpResult {
  std::optional<MediaInfo> media;

  std::optional<VolumeLayout> layout;

  std::optional<RecordedRange> recorded_range;

  std::optional<ReadSession> session;

  std::optional<FileSetInfo> file_set;

  std::optional<TreeNode> tree;

  std::optional<std::uint64_t> files_referencing_unrecorded;

  std::optional<FormatSupport> format_support;

  std::optional<XattrDump> xattr;

  std::optional<CapacityStats> capacity;

  ParseFailureLog failures{0};
  StatisticsView statistics;
  std::vector<std::byte> hexdump;
  std::optional<std::vector<AnnotatedBlock>> annotated;
};

class Reporter {
 public:
  Reporter() = default;
  // コピーを delete すると、ムーブは暗黙にも宣言されなくなる。右辺値はここで
  // delete したコピーに束縛されるため、ムーブ側を書かなくても複製は防げる。
  // ムーブ用の `Type&&` をあえて書かないのは、`&&` の字面が構造カバレッジの
  // 計装漏れ検知（論理演算子の個数と MC/DC 条件数の突き合わせ）を誤検知させるためである。
  Reporter(const Reporter&) = delete;
  Reporter& operator=(const Reporter&) = delete;
  virtual ~Reporter() = default;

  virtual void render(const DumpResult& result, const DumpOptions& options, std::ostream& out) = 0;
};

}  // namespace rurifs

#endif  // RURIFS_DUMP_REPORTER_HPP
