#ifndef RURIFS_UDF_METADATA_COMMITTER_HPP
#define RURIFS_UDF_METADATA_COMMITTER_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rurifs/common/logger.hpp"
#include "rurifs/common/result.hpp"
#include "rurifs/common/types.hpp"
#include "rurifs/device/device_io_lock.hpp"
#include "rurifs/udf/block_placer.hpp"
#include "rurifs/udf/free_space.hpp"
#include "rurifs/udf/metadata_reads.hpp"
#include "rurifs/udf/overwrite_observer.hpp"
#include "rurifs/udf/reclaim_candidates.hpp"
#include "rurifs/udf/track_space.hpp"
#include "rurifs/udf/volume_probe.hpp"

namespace rurifs {

// ディレクトリの 1 エントリ
struct DirectoryRecord {
  std::string name;
  LogicalBlockAddress icb;
  std::uint32_t unique_id = 0;
  bool is_directory = false;
  bool is_hidden = false;
  std::optional<std::size_t> created;
};

struct OwnerAttributes {
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
};

// Extended Attributes Space の変更。値の無い側は今のまま
struct AttributeChange {
  std::optional<std::vector<std::byte>> embedded;  // File Entry の Extended Attributes 欄
  std::optional<std::vector<std::byte>> icb;  // Extended Attribute ICB の内容。空なら ICB を無くす
};

struct DirectoryRewrite {
  LogicalBlockAddress icb;
  LogicalBlockAddress parent;
  std::uint32_t parent_unique_id = 0;
  std::vector<DirectoryRecord> entries;
  std::optional<OwnerAttributes> owner;
  std::optional<Timestamps> times;
  std::optional<std::size_t> created;
  std::optional<std::size_t> parent_created;
  std::optional<std::uint16_t> link_count;
  bool switches_first = false;
  AttributeChange attributes{};
};

// 書き直すファイル 1 つ
struct FileRewrite {
  LogicalBlockAddress icb;
  std::vector<FileExtent> extents;
  std::uint64_t information_length = 0;
  std::vector<BlockRange> released;
  Timestamps times;
  std::optional<OwnerAttributes> owner;
  std::optional<std::size_t> created;
  std::optional<std::uint16_t> link_count;
  AttributeChange attributes{};
};

// 作る File Entry 1 つ
struct CreatedEntry {
  FileKind kind = FileKind::kRegular;
  std::uint64_t unique_id = 0;
  OwnerAttributes owner;
  Timestamps times;
  std::uint16_t link_count = 1;
  std::string symlink_target;
  AttributeChange attributes{};
};

// エクステントの列を書き直さない File Entry 1 つ
struct EntryRewrite {
  LogicalBlockAddress icb;
  OwnerAttributes owner;
  Timestamps times;
  std::uint16_t link_count = 1;
  AttributeChange attributes{};
};

// 木から除いたノード 1 つ
struct RemovedEntry {
  std::optional<LogicalBlockAddress> icb;
  bool is_directory = false;
  std::vector<BlockRange> released;
};

struct CommitRequest {
  std::vector<DirectoryRewrite> directories;
  std::vector<FileRewrite> files;
  std::optional<std::uint64_t> next_unique_id;
  std::uint32_t file_count = 0;
  std::uint32_t directory_count = 0;
  std::vector<BlockRange> unused_data;
  std::vector<BlockRange> allocated_data;
  std::vector<CreatedEntry> created;
  std::vector<EntryRewrite> entries;
  std::vector<RemovedEntry> removed;
  std::vector<RemovedEntry> orphaned;  // どの名前も無く、File Entry をまだ残すノード
  bool fills_gaps = false;             // 使っている ECC ブロックの空いたブロックに入れてよいか
  std::uint32_t max_gap_writes = 0;    // 半分以上空いた ECC ブロックへの書き込みの数の上限
  std::uint64_t fresh_blocks = 0;      // 全体が空いた ECC ブロックに置くブロックの数の見込み
  // 空きを残したまま Metadata File を伸ばすのに使ってよい ECC ブロックの数
  std::uint64_t spare_ecc_blocks = 0;
};

// Physical Partition の番号・ECC ブロックの先頭になる最小のブロック番号・ブロック数
struct DataArea {
  PartitionRef physical = 0;
  std::uint32_t first_ecc_block = 0;
  std::uint32_t block_count = 0;
};

// LVID に入れる値。Open では next_unique_id だけを使う
struct IntegrityValues {
  std::optional<std::uint64_t> next_unique_id;
  std::uint32_t file_count = 0;
  std::uint32_t directory_count = 0;
  std::uint32_t physical_free_blocks = 0;
  std::uint32_t metadata_free_blocks = 0;
  std::uint32_t metadata_blocks = 0;
};

// まとめ書きで書けなかった ECC ブロック
struct EccWriteFailure {
  Lba ecc_lba = 0;
  Error error;
};

// マウントのときに決まる、記録で書き直す構造の位置
struct CommitTargets {
  Lba integrity_lba = 0;
  Lba partition_start = 0;
  PartitionRef physical_reference = 0;
  PartitionRef metadata_reference = 0;
  std::uint32_t unallocated_space_bitmap_block = 0;
  std::uint32_t metadata_file_block = 0;
  std::uint32_t metadata_mirror_block = 0;
  std::uint32_t metadata_bitmap_file_block = 0;
  std::uint32_t data_start_block = 0;
  // Metadata Partition の中の File Set Descriptor の位置
  std::optional<std::uint32_t> file_set_block;
};

// 受け入れたボリュームから、記録で書き直す構造の位置を求める。LVID・Metadata Partition・
// それが参照する Physical Partition・Metadata Bitmap File のどれかが無ければ値を返さない
[[nodiscard]] std::optional<CommitTargets> commit_targets_of(const VolumeLayout& layout,
                                                             std::uint32_t data_start_block);

// commit_targets_of() と同じだが、Metadata Bitmap File を持たない Metadata
// Partition（BD-R）も受け入れる。 Metadata Bitmap File の位置は 0 になる
[[nodiscard]] std::optional<CommitTargets> write_once_targets_of(const VolumeLayout& layout,
                                                                 std::uint32_t data_start_block);

// BD-RE の 2 つの Space Bitmap を置いた位置の、先頭の LBA とブロック数
[[nodiscard]] std::vector<std::pair<Lba, std::uint32_t>> bitmap_areas_of(
    const CommitTargets& targets, const FreeSpace& free_space);

enum class DataWriteMode : std::uint8_t {
  kVerified,
  kStreaming,
  kVnr,
};

class MetadataCommitter {
 public:
  MetadataCommitter(const CommitTargets& targets, FreeSpace free_space, Logger& logger,
                    DataWriteMode data_write_mode, std::int16_t utc_offset_minutes);
  // 追記型（BD-R）。tracks がメタデータの置き場所を割り当てる
  MetadataCommitter(const CommitTargets& targets, FreeSpace free_space, TrackSpace tracks,
                    Logger& logger, DataWriteMode data_write_mode, std::int16_t utc_offset_minutes);

  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit(DeviceSession& session,
                                                                const CommitRequest& request);

  // 最後の記録がすべての手順を終えていれば、LVID を Close で書く。無ければ何も書かない
  [[nodiscard]] Result<void> close_integrity(DeviceSession& session);

  [[nodiscard]] bool is_write_once() const noexcept;
  // Metadata Partition のブロックがある ECC ブロックの番号（物理 LBA ÷ 32）
  [[nodiscard]] std::optional<std::uint64_t> ecc_block_of(
      std::uint32_t metadata_block) const noexcept;
  [[nodiscard]] Result<std::vector<DataRun>> allocate_data(std::uint32_t ecc_blocks);
  [[nodiscard]] Result<std::vector<DataRun>> allocate_data(DeviceSession& session,
                                                           std::uint32_t ecc_blocks);
  [[nodiscard]] Result<void> write_data(DeviceSession& session, std::span<const DataRun> runs,
                                        std::span<const std::byte> image);
  [[nodiscard]] bool synchronize_data(DeviceSession& session);
  [[nodiscard]] Result<void> rewrite_data(DeviceSession& session, const DataRun& run,
                                          std::span<const std::byte> image);
  void abandon_data(DeviceSession& session);
  void avoid_data(std::span<const DataRun> runs) noexcept;
  [[nodiscard]] bool is_avoided(const DataRun& run) const noexcept;
  void discard_data(std::span<const DataRun> runs);
  [[nodiscard]] bool has_stopped() const noexcept;
  [[nodiscard]] bool failed_to_load() const noexcept;

  [[nodiscard]] const FreeSpace& free_space() const noexcept;
  [[nodiscard]] std::uint64_t free_blocks() const noexcept;
  [[nodiscard]] PartitionRef physical_reference() const noexcept;
  void set_observer(OverwriteObserver* observer) noexcept;
  [[nodiscard]] Result<void> record_journal_key(DeviceSession& session, const JournalKey& key,
                                                const IntegrityValues& closing);
  void expect_close(const IntegrityValues& values) noexcept;
  void reclaim(const BlockCandidates& unreferenced);
  [[nodiscard]] Result<void> write_recovery(DeviceSession& session);
  [[nodiscard]] std::optional<std::uint64_t> recorded_blocks() const;
  [[nodiscard]] IntegrityValues closing_values(const CommitRequest& request) const;
  [[nodiscard]] Lba integrity_lba() const noexcept;
  // BD-RE の Unallocated Space Bitmap と Metadata Bitmap を置いた位置（先頭の LBA とブロック数）。
  // BD-R では空
  [[nodiscard]] std::vector<std::pair<Lba, std::uint32_t>> bitmap_areas() const;
  // Metadata File を伸ばすとき、伸ばす分のほかに要る ECC ブロックの数。伸ばせなければ値が無い
  [[nodiscard]] std::optional<std::uint64_t> extension_overhead() const;
  [[nodiscard]] DataArea data_area() const noexcept;
  // ディレクトリの内容を、変わったブロックだけでなく全体で書き直すか（空きが少ない BD-RE）
  [[nodiscard]] bool rewrites_whole_lists() const noexcept;
  // 新しいメタデータの置き場所を選ぶのに使う空き。`fills_gaps`が偽なら、全体が空いたものだけ
  [[nodiscard]] PlacementSpace placement_space(bool fills_gaps,
                                               std::uint64_t spare_ecc_blocks) const;
  // 新しいメタデータを、使っている ECC ブロックの隙間に入れてよいか
  [[nodiscard]] bool fills_gaps() const;
  [[nodiscard]] std::uint64_t filled_ecc_blocks() const noexcept;

 private:
  // File Entry の外に置いた今の内容
  struct OldContent {
    std::vector<std::byte> bytes;
    std::vector<std::uint32_t> blocks;
  };

  // 一部の置き換えで書く内容
  struct PartialContent {
    std::vector<std::byte> bytes;
    std::vector<std::optional<std::uint32_t>> kept;
    std::vector<std::size_t> resealed;
    std::vector<std::uint32_t> replaced;
  };

  // 置き換えるブロックの連続 1 つの置き場所
  struct MovedPiece {
    std::uint32_t first_content_block = 0;
    std::uint32_t blocks = 0;
    std::size_t run = 0;
    std::uint32_t first_block = 0;
  };

  // 書き直すディレクトリ 1 つ
  struct Source {
    LogicalBlockAddress from;
    Lba lba = 0;
    std::vector<std::byte> block;
    std::vector<std::vector<std::byte>> identifiers;
    std::uint32_t content_bytes = 0;
    std::optional<OwnerAttributes> owner;
    std::optional<Timestamps> times;
    std::optional<std::uint16_t> link_count;
    std::optional<std::size_t> created;
    bool switches_first = false;
    std::vector<std::uint32_t> extension_blocks;
    std::vector<PhysicalExtent> chained_extents;
    std::vector<PhysicalExtent> attribute_blocks;
    std::optional<OldContent> old_content;
    std::optional<PartialContent> partial;
  };

  // エクステントの列を書き直さない File Entry 1 つ
  struct EntrySource {
    Lba lba = 0;
    std::vector<std::byte> block;
    std::vector<PhysicalExtent> attribute_blocks;
  };

  // 木から除いたノード 1 つの、空きに戻す Metadata Partition のブロック
  struct RemovedSource {
    std::vector<PhysicalExtent> blocks;
  };

  // 連続して割り当てた ECC ブロックと、そこへ書く内容。is_shared なら、使っている ECC ブロック 1 つ
  struct Run {
    std::uint32_t first_block = 0;
    Lba first_lba = 0;
    std::vector<std::byte> data;
    bool is_shared = false;
    std::uint32_t taken_mask = 0;  // 取ったブロック（is_shared だけ）
  };

  // allocate_in_track() の割り当て先の使い道
  enum class AreaUse { kMetadataFile, kDescriptor };

  // 割り当てた ECC ブロックの連続
  struct Allocated {
    std::uint32_t first_block = 0;
    Lba first_lba = 0;
    std::uint32_t ecc_blocks = 0;
  };

  // 割り当てを 1 段試した結果。割り当てた連続か、Metadata File に足す範囲
  struct AllocationStep {
    std::optional<Allocated> allocated;
    std::vector<BlockRange> added;
  };

  // Extended Attribute ICB の内容の断片 1 つの置き場所
  struct PlacedPiece {
    std::uint32_t first_block = 0;
    std::size_t run = 0;
    std::size_t bytes = 0;
  };

  // take() が置いた先頭のブロックとブロック数と run の番号
  struct Taken {
    std::uint32_t first_block = 0;
    std::uint32_t blocks = 0;
    std::size_t run = 0;
  };

  // File Entry に収まらないディレクトリの内容 1 つの置き場所
  struct ContentPlacement {
    std::vector<FileExtent> extents;
    std::vector<std::size_t> runs;
    std::size_t in_entry = 0;
    std::optional<std::uint32_t> first_aed;
    std::vector<MovedPiece> moved;
  };

  // Allocation Extent Descriptor の連鎖
  struct ExtensionChain {
    std::vector<std::uint32_t> blocks;
    std::vector<std::byte> descriptors;
    std::vector<std::size_t> item_counts;
  };

  // 辿っている Allocation Extent Descriptor の連鎖。next は次に読む位置
  struct ChainWalk {
    std::size_t entry_size = 0;
    std::optional<LogicalBlockAddress> next;
    ExtensionChain chain;
  };

  // load() が読む File Entry の、要求の中での種類
  enum class NodeKind : std::uint8_t { kDirectory, kFile, kEntry, kRemoved, kOrphaned };

  // load() が読んでいる File Entry 1 つ
  struct NodeRead {
    NodeKind kind = NodeKind::kDirectory;
    std::size_t index = 0;  // 要求の中の番号
    LogicalBlockAddress icb;
    Lba lba = 0;
    bool frees_attributes = false;  // 今の Extended Attribute ICB を空きに戻すか
    std::vector<std::byte> block;
    std::vector<PhysicalExtent> attribute_blocks;
    ChainWalk walk;
    std::optional<OldContent> old_content;
  };

  // Metadata File の Allocation Extent Descriptor 1 つの書き込み
  struct AedWrite {
    std::uint32_t block = 0;
    bool is_new = false;
    std::vector<std::byte> data;
  };

  // Metadata File を伸ばすときに書く内容
  struct ExtensionPlan {
    std::vector<BlockRange> added;
    std::vector<std::byte> metadata_entry;
    std::vector<AedWrite> aeds;
    std::vector<BlockRange> allocated;
    std::optional<BlockRange> bitmap_region;
  };

  struct Placement {
    std::vector<Run> runs;
    std::vector<ContentPlacement> contents;
    std::vector<std::vector<std::byte>> entries;
    std::vector<std::vector<std::byte>> file_entries;
    std::vector<PhysicalExtent> unused;
    std::uint32_t cursor = 0;
    std::uint32_t run_end = 0;
    std::size_t current_run = 0;
    BlockPlacer placer;
    std::vector<EccBatch> order;                  // 書き換える ECC ブロックを書く順番
    std::set<std::uint64_t> first;                // そのうち先に書くもの
    std::map<std::uint64_t, std::size_t> shared;  // 使っている ECC ブロックの番号と run の番号
    std::vector<std::uint64_t> owners;  // 次に置くものを指す File Entry がある ECC ブロック
    std::vector<std::vector<std::uint64_t>> created_owners;
    std::vector<std::size_t> created_runs;
    std::vector<std::vector<std::byte>> created_entries;
    std::vector<PhysicalExtent> released_attributes;
    std::vector<BlockRange> added;           // Metadata File に足した、まだ記録していない範囲
    std::optional<FreeSpaceMap> unextended;  // 足す前の Metadata Partition の空き
    std::vector<BlockRange> preferred;       // 先に使う、Metadata Partition のブロックの範囲
  };

  // その場で上書きする 1 ブロック
  struct BlockPatch {
    Lba lba = 0;
    std::span<const std::byte> data;
  };

  struct SwitchedEntry {
    Lba lba = 0;
    std::vector<std::byte> block;
  };

  struct SwitchGroup {
    std::vector<SwitchedEntry> entries;
    std::vector<std::uint32_t> entry_blocks;
  };
  using SwitchGroups = std::map<Lba, SwitchGroup>;
  // ECC ブロックごとの、切り替えた後の中身
  using SwitchImages = std::map<Lba, std::vector<std::byte>>;

  // 全体が空いた ECC ブロックの、LBA が続く範囲に書く中身
  struct FreshExtent {
    Lba lba = 0;
    std::vector<std::byte> bytes;
  };

  // Space Bitmap 1 つの、書く内容。blocks は、Space Bitmap Descriptor のうち書くブロック
  struct BitmapUpdate {
    Lba lba = 0;
    std::vector<std::byte> descriptor;
    std::set<std::size_t> blocks;
    std::uint32_t block_count = 0;
  };
  // Space Bitmap がある ECC ブロックの中身
  using BitmapImages = std::map<Lba, std::vector<std::byte>>;

  // 書き直すファイル 1 つ
  struct FileSource {
    LogicalBlockAddress from;
    Lba lba = 0;
    std::vector<std::byte> block;
    std::vector<std::uint32_t> extension_blocks;
    std::vector<PhysicalExtent> attribute_blocks;
    std::optional<std::size_t> created;
  };

  // 読み込んだもの（手順 1）
  struct Loaded {
    std::vector<Source> directories;
    std::vector<FileSource> files;
    std::vector<EntrySource> entries;
    std::vector<RemovedSource> removed;
    std::vector<RemovedSource> orphaned;
  };

  [[nodiscard]] Result<Loaded> load(DeviceSession& session, const CommitRequest& request) const;
  [[nodiscard]] std::vector<NodeRead> nodes_to_read(const CommitRequest& request) const;
  static void add_removed(std::vector<NodeRead>& nodes, NodeKind kind,
                          std::span<const RemovedEntry> removed);
  [[nodiscard]] static NodeRead node_at(NodeKind kind, std::size_t index,
                                        const LogicalBlockAddress& icb, bool frees_attributes);
  [[nodiscard]] Result<void> load_window(DeviceSession& session, std::span<NodeRead> nodes,
                                         const CommitRequest& request, Loaded& loaded) const;
  [[nodiscard]] static Result<void> read_entries(MetadataReads& reads, std::span<NodeRead> nodes);
  [[nodiscard]] Result<void> read_attribute_icbs(MetadataReads& reads,
                                                 std::span<NodeRead> nodes) const;
  [[nodiscard]] Result<void> read_chains(MetadataReads& reads, std::span<NodeRead> nodes) const;
  void read_contents(MetadataReads& reads, std::span<NodeRead> nodes) const;
  [[nodiscard]] Result<void> store_node(NodeRead& node, const CommitRequest& request,
                                        Loaded& loaded) const;
  [[nodiscard]] RemovedSource removed_source_of(const NodeRead& node, bool is_directory) const;
  [[nodiscard]] static ChainWalk begin_chain(std::span<const std::byte> block,
                                             PartitionRef partition);
  [[nodiscard]] Result<void> advance_chain(MetadataReads& reads, ChainWalk& walk,
                                           PartitionRef partition) const;
  [[nodiscard]] Result<ExtensionChain> extension_chain(MetadataReads& reads,
                                                       std::span<const std::byte> block,
                                                       PartitionRef partition) const;
  [[nodiscard]] std::vector<PhysicalExtent> content_extents(std::span<const std::byte> descriptors,
                                                            std::size_t entry_size,
                                                            PartitionRef default_reference) const;
  [[nodiscard]] Result<Lba> extension_lba(const LogicalBlockAddress& address,
                                          PartitionRef partition) const;
  [[nodiscard]] Result<std::vector<std::byte>> read_extension(
      MetadataReads& reads, const LogicalBlockAddress& address, PartitionRef partition,
      std::span<const std::uint32_t> walked) const;
  [[nodiscard]] Result<std::vector<std::byte>> make_file_entry(DeviceSession& session,
                                                               std::vector<std::byte> block,
                                                               const FileRewrite& file,
                                                               Placement& placement);
  [[nodiscard]] Result<std::uint32_t> write_extensions(DeviceSession& session, Placement& placement,
                                                       std::span<const FileExtent> extents);
  [[nodiscard]] std::optional<std::vector<LogicalBlockAddress>> content_locations(
      const NodeRead& node) const;
  [[nodiscard]] std::optional<OldContent> read_old_content(
      MetadataReads& reads, std::span<const LogicalBlockAddress> locations,
      std::uint64_t information_length) const;
  [[nodiscard]] static std::optional<PartialContent> plan_partial(
      const OldContent& old, std::span<const std::vector<std::byte>> identifiers);
  void plan_source(Source& source) const;

  [[nodiscard]] static Result<std::vector<std::byte>> read_verified(MetadataReads& reads, Lba lba,
                                                                    std::uint32_t tag_location);
  [[nodiscard]] static Result<std::vector<std::byte>> read_entry(MetadataReads& reads, Lba lba,
                                                                 std::uint32_t tag_location);
  [[nodiscard]] Result<Lba> lba_of(const LogicalBlockAddress& address) const;

  [[nodiscard]] Result<Allocated> allocate_ecc_blocks(DeviceSession& session, Placement& placement,
                                                      std::uint32_t ecc_blocks);
  void grow_metadata(Placement& placement, std::span<const BlockRange> added);
  void withdraw(Placement& placement);
  [[nodiscard]] Result<Allocated> allocate_in_track(DeviceSession& session, TrackSpace& tracks,
                                                    std::uint32_t ecc_blocks, AreaUse use);
  [[nodiscard]] Result<void> place(DeviceSession& session, Placement& placement,
                                   std::span<const Source> sources);
  [[nodiscard]] Result<Taken> take(DeviceSession& session, Placement& placement,
                                   std::uint32_t blocks);
  void add_whole_ranges(PlacementSpace& space, std::span<const PartialEccBlock> blocks) const;
  [[nodiscard]] bool holds_file_set(const PartialEccBlock& block) const noexcept;
  void prepare_placer(DeviceSession& session, Placement& placement, const Loaded& loaded,
                      const CommitRequest& request);
  void prefer_ranges(Placement& placement, const CommitRequest& request,
                     const PlacementSpace& space);
  static void add_owners(Placement& placement, const Loaded& loaded, const CommitRequest& request);
  static void add_created_owners(Placement& placement, const CommitRequest& request,
                                 std::span<const std::optional<std::size_t>> created_directories,
                                 std::size_t created, std::uint64_t owner);
  [[nodiscard]] std::optional<Taken> take_shared(DeviceSession& session, Placement& placement,
                                                 std::uint32_t blocks);
  [[nodiscard]] std::optional<std::size_t> open_shared(DeviceSession& session, Placement& placement,
                                                       const PlacedSpot& spot);
  [[nodiscard]] Result<ContentPlacement> place_content(DeviceSession& session, Placement& placement,
                                                       std::uint32_t content_bytes);
  [[nodiscard]] Result<ContentPlacement> place_partial(DeviceSession& session, Placement& placement,
                                                       const PartialContent& partial);
  [[nodiscard]] std::vector<FileExtent> extents_of(std::span<const std::uint32_t> locations,
                                                   std::uint32_t content_bytes) const;
  [[nodiscard]] FileExtent content_extent(std::uint32_t file_offset, std::uint32_t length,
                                          std::uint32_t block) const noexcept;
  [[nodiscard]] static std::span<std::byte> slot(Placement& placement, std::size_t run_index,
                                                 std::uint32_t block, std::size_t bytes) noexcept;
  void fill(Placement& placement, std::span<const Source> sources) const;
  static void fill_partial(Placement& placement, const PartialContent& partial,
                           const ContentPlacement& content);
  [[nodiscard]] std::vector<std::byte> make_entry(const Source& source, std::uint32_t entry_block,
                                                  const ContentPlacement& content) const;
  static void write_identifiers(const Source& source, std::uint32_t entry_block,
                                const ContentPlacement& content, std::span<std::byte> out);
  [[nodiscard]] static std::uint32_t block_of(const ContentPlacement& content,
                                              std::size_t offset) noexcept;
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> place_created(
      DeviceSession& session, Placement& placement, const CommitRequest& request);
  [[nodiscard]] Result<std::vector<PhysicalExtent>> load_attribute_icb(
      MetadataReads& reads, const LogicalBlockAddress& address) const;
  [[nodiscard]] Result<std::vector<PlacedPiece>> take_pieces(DeviceSession& session,
                                                             Placement& placement,
                                                             std::size_t bytes);
  [[nodiscard]] Result<void> place_attribute_icb(DeviceSession& session, Placement& placement,
                                                 std::vector<std::byte>& block,
                                                 std::span<const PhysicalExtent> previous,
                                                 std::span<const std::byte> content);
  [[nodiscard]] Result<void> prepare_templates(const CommitRequest& request,
                                               std::span<const LogicalBlockAddress> locations,
                                               Placement& placement) const;
  [[nodiscard]] static Result<void> prepare_files(const CommitRequest& request,
                                                  std::span<const LogicalBlockAddress> locations,
                                                  const Placement& placement, Loaded& loaded);
  [[nodiscard]] Result<void> place_created_icbs(DeviceSession& session, Placement& placement,
                                                const CommitRequest& request);
  [[nodiscard]] Result<void> place_changed_icb(DeviceSession& session, Placement& placement,
                                               std::vector<std::byte>& block,
                                               std::span<const PhysicalExtent> previous,
                                               const AttributeChange& change,
                                               std::vector<std::uint64_t> owners);
  [[nodiscard]] static std::vector<std::uint64_t> owners_of(
      const Placement& placement, const std::optional<std::size_t>& created, Lba lba);
  [[nodiscard]] Result<void> place_attribute_icbs(DeviceSession& session, Placement& placement,
                                                  Loaded& loaded, const CommitRequest& request);
  [[nodiscard]] Result<void> prepare_created(const CommitRequest& request,
                                             std::span<const LogicalBlockAddress> locations,
                                             Placement& placement, Loaded& loaded) const;
  [[nodiscard]] Result<Placement> place_all(DeviceSession& session, Loaded& loaded,
                                            const CommitRequest& request,
                                            std::vector<LogicalBlockAddress>& locations);
  [[nodiscard]] Result<void> place_in(DeviceSession& session, Placement& placement, Loaded& loaded,
                                      const CommitRequest& request,
                                      std::vector<LogicalBlockAddress>& locations);
  [[nodiscard]] Result<void> place_files(DeviceSession& session, Placement& placement,
                                         Loaded& loaded, const CommitRequest& request);
  [[nodiscard]] Result<void> write_runs(DeviceSession& session, const Placement& placement);
  [[nodiscard]] static std::vector<FreshExtent> fresh_extents(const Placement& placement);
  [[nodiscard]] static Result<void> write_fresh(DeviceSession& session, const Placement& placement);
  [[nodiscard]] static Result<void> stream_extent(DeviceSession& session,
                                                  const FreshExtent& extent);
  [[nodiscard]] static std::vector<std::uint32_t> taken_blocks(const Run& run);
  void discard(const Placement& placement);

  [[nodiscard]] SwitchGroups switch_groups_of(Loaded& loaded, Placement& placement,
                                              std::span<const EntryRewrite> rewrites) const;
  [[nodiscard]] Result<SwitchImages> load_overwrites(DeviceSession& session, Placement& placement,
                                                     SwitchGroups& groups);
  [[nodiscard]] static std::vector<std::uint32_t> blocks_in(const Placement& placement,
                                                            const SwitchGroups& groups,
                                                            Lba ecc_lba);
  [[nodiscard]] Result<void> write_overwrites(DeviceSession& session, const Placement& placement,
                                              const SwitchGroups& groups,
                                              const SwitchImages& images);
  [[nodiscard]] Result<void> write_in_place(DeviceSession& session, Lba lba,
                                            std::span<const std::byte> data) const;
  [[nodiscard]] Result<void> write_ecc_block(DeviceSession& session, Lba ecc_lba,
                                             std::span<const BlockPatch> patches) const;
  [[nodiscard]] static Result<void> record_ecc_block(DeviceSession& session, Lba ecc_lba,
                                                     std::span<const std::byte> image);
  [[nodiscard]] static Result<void> write_recovered_blocks(DeviceSession& session);
  [[nodiscard]] static std::optional<EccWriteFailure> record_ecc_blocks(
      DeviceSession& session, Lba first_lba, std::span<const std::byte> image);
  [[nodiscard]] static Result<void> read_patched(DeviceSession& session, Lba ecc_lba,
                                                 std::span<const BlockPatch> patches,
                                                 std::span<std::byte> image);
  [[nodiscard]] Result<SwitchImages> patch_groups(DeviceSession& session, SwitchGroups& groups);
  void stop(Lba ecc_lba, std::span<const std::uint32_t> entry_blocks, const Error& error);
  void notify_overwrite(std::span<const EccImage> images) const;
  void notify_switch(const SwitchImages& images) const;
  void notify_commit();
  [[nodiscard]] Result<void> record_key_in(DeviceSession& session, std::uint32_t entry_block,
                                           const JournalKey& key);

  [[nodiscard]] Result<void> extend_metadata_file(DeviceSession& session, Placement& placement);
  [[nodiscard]] std::vector<BlockRange> allocate_extension(std::uint32_t ecc_blocks,
                                                           bool includes_avoided);
  [[nodiscard]] std::vector<BlockRange> gather_extension(bool includes_avoided);
  [[nodiscard]] AllocationWindow data_window() const noexcept;
  [[nodiscard]] AllocationWindow front_window() const noexcept;
  [[nodiscard]] std::uint64_t extendable_ecc_blocks(std::uint64_t spare_ecc_blocks) const;
  [[nodiscard]] std::optional<std::uint32_t> allocate_adjacent(FreeSpaceMap& physical,
                                                               std::uint32_t ecc_blocks,
                                                               bool includes_avoided) const;
  [[nodiscard]] std::optional<Allocated> allocate_in(const AllocationWindow& window,
                                                     std::uint32_t ecc_blocks);
  [[nodiscard]] std::optional<Allocated> allocate_preferred(const Placement& placement,
                                                            std::uint32_t ecc_blocks);
  [[nodiscard]] AllocationStep allocate_step(std::uint32_t ecc_blocks, bool includes_avoided);
  [[nodiscard]] std::optional<Allocated> allocate_whole(std::uint32_t ecc_blocks,
                                                        bool includes_avoided);
  [[nodiscard]] std::optional<Allocated> allocate_up_to(std::uint32_t ecc_blocks,
                                                        bool includes_avoided);
  void avoid_fresh(const Placement& placement) noexcept;
  [[nodiscard]] Result<ExtensionPlan> plan_extension(DeviceSession& session,
                                                     std::span<const BlockRange> added,
                                                     const FreeSpaceMap& grown);
  [[nodiscard]] Result<void> plan_descriptors(DeviceSession& session, ExtensionPlan& plan,
                                              std::vector<std::byte> entry,
                                              std::vector<std::vector<std::byte>> descriptors,
                                              std::span<const std::uint32_t> chain,
                                              std::vector<std::size_t> counts,
                                              std::uint32_t added_blocks);
  [[nodiscard]] Result<Allocated> allocate_aed(DeviceSession& session, ExtensionPlan& plan);
  [[nodiscard]] std::optional<std::uint32_t> allocate_descriptor_area(ExtensionPlan& plan,
                                                                      std::uint32_t ecc_blocks);
  void release_plan(const ExtensionPlan& plan);
  [[nodiscard]] Result<void> record_extension(DeviceSession& session, const ExtensionPlan& plan,
                                              const FreeSpaceMap& grown);
  [[nodiscard]] Result<void> record_bitmap(DeviceSession& session, const ExtensionPlan& plan,
                                           const FreeSpaceMap& grown);
  [[nodiscard]] Result<void> record_moved_bitmap(DeviceSession& session, const BlockRange& region,
                                                 const FreeSpaceMap& grown);
  [[nodiscard]] Result<void> record_aeds(DeviceSession& session, const ExtensionPlan& plan) const;
  [[nodiscard]] Result<void> write_entry_copy(DeviceSession& session,
                                              std::span<const std::byte> source,
                                              MetadataEntry target) const;
  [[nodiscard]] Result<void> rebuild_metadata_copy(DeviceSession& session);
  [[nodiscard]] Result<void> write_unallocated_bits(DeviceSession& session,
                                                    std::span<const BlockRange> ranges);
  [[nodiscard]] Result<TrackRun> allocate_data_run(DeviceSession& session, TrackSpace& tracks,
                                                   std::uint32_t ecc_blocks);
  [[nodiscard]] Result<void> refresh_stale_tracks(DeviceSession& session, TrackSpace& tracks);
  [[nodiscard]] Result<void> refresh_before_data(DeviceSession& session, TrackSpace& tracks);
  [[nodiscard]] Result<void> confirm_data(DeviceSession& session);
  [[nodiscard]] Result<void> confirm_nwa(DeviceSession& session, TrackSpace& tracks,
                                         TrackRole role);
  [[nodiscard]] Result<void> record_data_run(DeviceSession& session, const DataRun& run,
                                             std::span<const std::byte> image);
  [[nodiscard]] Result<void> write_data_chunk(DeviceSession& session, Lba lba,
                                              std::span<const std::byte> chunk) const;
  [[nodiscard]] Result<void> write_metadata_bitmap(DeviceSession& session, const FreeSpaceMap& map);
  [[nodiscard]] BitmapUpdate metadata_bitmap_update(const FreeSpaceMap& map) const;
  [[nodiscard]] BitmapUpdate physical_bitmap_update(std::span<const BlockRange> ranges) const;
  [[nodiscard]] Result<void> load_bitmap(DeviceSession& session, BitmapImages& images,
                                         const BitmapUpdate& update) const;
  [[nodiscard]] Result<void> load_bitmaps(DeviceSession& session, BitmapImages& images,
                                          std::span<const BlockRange> physical) const;
  [[nodiscard]] Result<void> write_bitmaps(DeviceSession& session, BitmapImages& images,
                                           std::span<const BlockRange> physical);
  [[nodiscard]] Result<void> write_updates(DeviceSession& session, BitmapImages& images,
                                           const BitmapUpdate& metadata,
                                           const BitmapUpdate& unallocated);
  [[nodiscard]] static BitmapChange change_of(const RecordedBitmap& recorded,
                                              const BitmapUpdate& update);
  static void assign_bitmap(RecordedBitmap& recorded, const BitmapUpdate& update);
  [[nodiscard]] static std::set<Lba> patch_bitmap(BitmapImages& images, const BitmapUpdate& update);
  [[nodiscard]] Result<void> write_placed(DeviceSession& session, const Placement& placement,
                                          BitmapImages& bitmaps, const CommitRequest& request,
                                          const BlockCandidates& released);
  [[nodiscard]] Result<void> patch_bitmap_file_entry(
      DeviceSession& session, std::uint64_t descriptor_bytes,
      std::optional<std::uint32_t> first_block) const;
  [[nodiscard]] Result<void> write_integrity(DeviceSession& session, std::uint32_t integrity_type,
                                             const IntegrityValues& values) const;
  [[nodiscard]] BlockCandidates released_by(const Loaded& loaded, const Placement& placement,
                                            const CommitRequest& request) const;
  void add_released_content(BlockCandidates& released, const Source& source) const;
  void release(const BlockCandidates& released);
  [[nodiscard]] static BlockCandidates orphaned_blocks(const Loaded& loaded,
                                                       const CommitRequest& request);
  void add_candidates(const BlockCandidates& added);
  [[nodiscard]] Result<void> open_integrity(DeviceSession& session, const CommitRequest& request);
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> commit_write_once(
      DeviceSession& session, TrackSpace& tracks, const CommitRequest& request);
  [[nodiscard]] Result<std::vector<LogicalBlockAddress>> record_write_once(
      DeviceSession& session, TrackSpace& tracks, const CommitRequest& request);
  [[nodiscard]] Result<void> overwrite_before_appending(DeviceSession& session, TrackSpace& tracks,
                                                        const CommitRequest& request);
  [[nodiscard]] Result<void> extend_with_pending(DeviceSession& session);

  CommitTargets targets_;
  FreeSpace free_space_;
  Logger& logger_;
  std::optional<TrackSpace> tracks_;
  std::vector<FreeSpaceSpan> pending_;
  bool is_track_stale_ = false;
  bool has_unconfirmed_data_ = false;
  bool has_lost_data_ = false;
  std::atomic<std::uint64_t> free_blocks_{0};
  std::atomic<bool> is_stopped_{false};
  bool failed_to_load_ = false;
  bool is_integrity_open_ = false;
  std::optional<IntegrityValues> closing_;
  OverwriteObserver* observer_ = nullptr;
  // 空きに戻す候補と、ディスクにある Space Bitmap。DeviceSession を持つスレッドだけが触る
  CandidateSet candidates_;
  BlockCandidates unwritten_release_;
  RecordedBitmap recorded_physical_;
  RecordedBitmap recorded_metadata_;
  std::set<std::uint32_t> unreadable_gaps_;
  std::uint64_t filled_ecc_blocks_ = 0;
  DataWriteMode data_write_mode_;
  std::int16_t utc_offset_minutes_;
};

}  // namespace rurifs

#endif  // RURIFS_UDF_METADATA_COMMITTER_HPP
