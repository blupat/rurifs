# 機能設計書: UDF レイヤー

本書は [functional-design.md](../functional-design.md) のサブドキュメントであり、
UDF レイヤーのクラス図と、ボリューム構造（VRS から Partition Map と LVID まで）を読む部品、
論理フォーマットの部品のクラス詳細（責務・インターフェース・依存関係・設計上の要点）を定める。

親文書との境界は次のとおり:

- **本書に書く**: UDF レイヤーのクラス図と、ボリューム構造を読む部品、論理フォーマットの部品の設計。
  ディスク上の配置と記録の手順は [functional-design-disc-layout.md](functional-design-disc-layout.md) に書く。
  descriptor・文字列のバイト列を値へ解釈する部品と、値からバイト列へ書き出す部品は
  [functional-design-udf-descriptor.md](functional-design-udf-descriptor.md)、
  ファイル構造を読みツリーを組み立てる部品は
  [functional-design-udf-tree.md](functional-design-udf-tree.md) に書く
- **親文書に残す**: 親文書「分割方針」が親文書に残すとしたもの。横断的な話題
  （データモデル定義・アルゴリズム設計・エラーハンドリング）は
  `functional-design-data-model.md`・`functional-design-algorithms.md`・
  `functional-design-error-handling.md`にある

---

## クラス図

```mermaid
classDiagram
    class VolumeProbe {
        -DeviceIoLock& lock_
        -Logger& logger_
        -VolumeLayout attempt_
        +probe(media: MediaInfo, recorded: RecordedRangeMap, session_number: uint16, failures: ParseFailureLog&) Result~VolumeLayout~
        +probe(media: MediaInfo, recorded: RecordedRangeMap, failures: ParseFailureLog&, acceptance: VolumeAcceptance&) Result~VolumeLayout~
        +last_attempt() VolumeLayout
        -session_area(extent: SessionExtent) VolumeArea
        -probe_in_session(area: VolumeArea) Result~VolumeLayout~
        -skip_session(extent: SessionExtent, error: Error, failures: ParseFailureLog&) void
        -probe_area(area: VolumeArea) Result~VolumeLayout~
        -scan_recognition_sequence(recorded: RecordedRangeMap, area: VolumeArea) Result~void~
        -find_anchors(area: VolumeArea) Result~void~
        -try_anchor_candidate(area: VolumeArea, candidate: Lba)$ void
        -scan_descriptor_sequence(anchor: AnchorRecord) Result~void~
        -interpret_partition_maps(layout: VolumeLayout&) Result~void~
    }

    class VolumeAcceptance {
        <<interface>>
        +accept(layout: VolumeLayout) Result~void~
    }

    class TreeStartAcceptance {
        +accept(layout: VolumeLayout) Result~void~
    }

    class TreeBuildPipeline {
        -optional~RetryingBlockReader~ reader_
        -optional~MetadataPrefetcher~ prefetcher_
        -optional~AllocationDescriptorReader~ descriptors_
        -optional~DirectoryTreeBuilder~ builder_
        +wire(partitions: PartitionMapper&, failures: ParseFailureLog&) TreeBuildWiring
    }

    class DescriptorWriter
    class LogicalFormatter {
        +format(session: DeviceSession&, media: MediaType, identity: FormatIdentity) Result~void~
    }
    class DescriptorFactory {
        +parse(raw: span~const byte~, expected_lba: Lba) Result~DescriptorPtr~
        -verify_tag(raw: span~const byte~, expected_lba: Lba) Result~DescriptorTag~
    }

    class Descriptor {
        <<interface>>
        +tag_identifier() TagId
        +accept(v: DescriptorVisitor&) void
    }

    class FileEntry {
        +IcbTag icb_tag
        +uint64 information_length
        +span~const byte~ allocation_descriptors_or_embedded_data
        +tag_identifier() TagId
        +accept(v: DescriptorVisitor&) void
    }

    class FileIdentifierDescriptor {
        +uint16 file_version_number
        +uint8 file_characteristics
        +LogicalBlockAddress icb
        +uint32 icb_unique_id
        +string file_identifier
        +is_deleted() bool
        +is_directory() bool
        +is_parent() bool
        +tag_identifier() TagId
        +accept(v: DescriptorVisitor&) void
    }

    class UnknownDescriptor {
        +tag_identifier() TagId
        +accept(v: DescriptorVisitor&) void
    }

    class ByteReader {
        -span~const byte~ data_
        -size_t position_
        +u8() Result~uint8~
        +le16() Result~uint16~
        +le32() Result~uint32~
        +le64() Result~uint64~
        +bytes(n: size_t) Result~span~
        +skip(n: size_t) Result~void~
        +seek(offset: size_t) Result~void~
        +remaining() size_t
    }

    class PartitionMapper {
        -vector~PartitionEntry~ partitions_
        -optional~MetadataPartition~ metadata_partition_
        +to_physical(addr: LogicalBlockAddress) Result~Lba~
        +physical_extents(addr: LogicalBlockAddress, count: uint64) Result~vector~
        +entries() span~PartitionEntry~
        +metadata_extents() vector~PhysicalExtent~
        +metadata_base_partition() optional~PartitionRef~
        +metadata_read_only_partition() optional~PartitionRef~
        +is_using_mirror() bool
        +set_reference_filter(filter: ReferenceFilter*) void
        +mark_referenced(first: LogicalBlockAddress, count: uint32) void
        -metadata_payload() MetadataPartitionMapPayload*
        -bool is_using_mirror_
        -ReferenceFilter* filter_
    }

    class MetadataPartition {
        -vector~PhysicalRun~ runs_
        +to_physical(lbn: uint32) Result~Lba~
        +recorded_extents() vector~PhysicalExtent~
    }

    class DirectoryTreeBuilder {
        -MetadataPrefetcher& prefetcher_
        -PartitionMapper& partitions_
        -AllocationDescriptorReader& reader_
        -ExtendedAttributeReader xattr_reader_
        -FreeSpaceReader free_space_reader_
        -Logger& logger_
        +build(layout: VolumeLayout, failures: ParseFailureLog&) Result~MetadataTree~
        +read_file_set(layout: VolumeLayout) Result~FileSetInfo~
        +read_tree_start(layout: VolumeLayout) Result~FileSetInfo~
        +read_free_space(failures: ParseFailureLog&) optional~FreeSpace~
    }

    class FreeSpaceReader {
        -MetadataPrefetcher& prefetcher_
        -PartitionMapper& partitions_
        -AllocationDescriptorReader& reader_
        +read(failures: ParseFailureLog&) optional~FreeSpace~
    }

    class MetadataReads {
        -DeviceSession& session_
        -unordered_map~Lba, vector~byte~~ held_
        +prepare(lbas: vector~Lba~) void
        +take(lba: Lba) Result~vector~byte~~
    }

    class MetadataCommitter {
        -CommitTargets targets_
        -FreeSpace free_space_
        -Logger& logger_
        -atomic~bool~ is_stopped_
        -bool failed_to_load_
        -DataWriteMode data_write_mode_
        -int16 utc_offset_minutes_
        -optional~TrackSpace~ tracks_
        -vector~FreeSpaceSpan~ pending_
        -bool is_track_stale_
        -bool has_unconfirmed_data_
        -bool has_lost_data_
        -atomic~uint64~ free_blocks_
        -CandidateSet candidates_
        -RecordedBitmap recorded_physical_
        -RecordedBitmap recorded_metadata_
        -BlockCandidates unwritten_release_
        -set~uint32~ unreadable_gaps_
        -uint64 filled_ecc_blocks_
        +placement_space(fills_gaps: bool, spare_ecc_blocks: uint64) PlacementSpace
        +rewrites_whole_lists() bool
        +reclaim(unreferenced: BlockCandidates) void
        +write_recovery(session: DeviceSession&) Result~void~
        +commit(session: DeviceSession&, request: CommitRequest) Result~void~
        +close_integrity(session: DeviceSession&) Result~void~
        +ecc_block_of(metadata_block: uint32) optional~uint64~
        +is_write_once() bool
        +allocate_data(ecc_blocks: uint32) Result~vector~DataRun~~
        +allocate_data(session: DeviceSession&, ecc_blocks: uint32) Result~vector~DataRun~~
        +write_data(session: DeviceSession&, runs: span~DataRun~, image: span~byte~) Result~void~
        +synchronize_data(session: DeviceSession&) bool
        +rewrite_data(session: DeviceSession&, run: DataRun, image: span~byte~) Result~void~
        +abandon_data(session: DeviceSession&) void
        +avoid_data(runs: span~DataRun~) void
        +is_avoided(run: DataRun) bool
        +discard_data(runs: span~DataRun~) void
        +has_stopped() bool
        +failed_to_load() bool
        +data_area() DataArea
        +physical_reference() PartitionRef
        +free_space() FreeSpace
        +free_blocks() uint64
        +fills_gaps() bool
        +filled_ecc_blocks() uint64
    }

    class FreeSpaceMap {
        +free_ecc_blocks() uint64
        +free_blocks() uint64
        +block_count() uint32
        +allocate(ecc_blocks: uint32, alignment_blocks: uint32, window: AllocationWindow) optional~uint32~
        +allocate_scattered(ecc_blocks: uint32, window: AllocationWindow, runs: vector~DataRun~&) uint32
        +append_span(span: FreeSpaceSpan) void
        +lba_of(block: uint32) optional~Lba~
        +to_bitmap() vector~byte~
        +spans() span~FreeSpaceSpan~
        +release(first_block: uint32, block_count: uint32) void
        +mark_used(first_block: uint32, block_count: uint32) void
        +avoid(first_block: uint32, block_count: uint32) void
        +is_avoided(first_block: uint32, block_count: uint32) bool
        +gap_usage() GapUsage
        +has_many_gaps() bool
        +half_free_ecc_blocks() vector~PartialEccBlock~
    }

    class BlockPlacer {
        -map~uint64, size_t~ batches_
        -vector~Candidate~ rewritten_
        -shared_ptr~PlacementSpace~ space_
        -vector~Candidate~ open_gaps_
        -set~uint64~ used_gaps_
        +take(blocks: uint32, owners: span~uint64~) optional~PlacedSpot~
        +reject(ecc: uint64) void
        +gap_writes() size_t
        +is_rewritten(ecc: uint64) bool
    }

    class FreshRanges {
        -vector~uint64~ lengths_
        -uint64 extendable_ecc_blocks_
        +source_for(ecc_blocks: uint64) FreshSource
        +count_for(ecc_blocks: uint64) size_t
        +longest_first() vector~size_t~
    }

    class TrackSpace {
        +load(session: DeviceSession&, metadata_lba: Lba)$ Result~TrackSpace~
        +allocate(session: DeviceSession&, role: TrackRole, ecc_blocks: uint32) Result~TrackRun~
        +refresh(session: DeviceSession&) Result~void~
        +free_blocks() uint64
    }

    class ExtendedAttributeReader {
        -MetadataPrefetcher& prefetcher_
        -PartitionMapper& partitions_
        -AllocationDescriptorReader& reader_
        -Logger& logger_
        +read_spaces(embedded: span~const byte~, ea_icb: LogicalBlockAddress&, failures: ParseFailureLog&, path: string_view) ExtendedAttributeSpaces
        -read_icb_space(ea_icb: LogicalBlockAddress&, budget: size_t, failures: ParseFailureLog&, path: string_view) vector~byte~
    }

    class ExtendedAttributeParser {
        -Logger& logger_
        +parse(space: span~const byte~, which: ExtendedAttributeSpace, location: LogicalBlockAddress&, failures: ParseFailureLog&, path: string_view) vector~RawExtendedAttribute~
    }

    class XattrMapper {
        -Logger& logger_
        -Limits limits_
        +map(attributes: span~const RawExtendedAttribute~, location: LogicalBlockAddress&, failures: ParseFailureLog&, path: string_view) vector~XattrEntry~
    }

    Descriptor <|.. FileEntry
    Descriptor <|.. FileIdentifierDescriptor
    Descriptor <|.. UnknownDescriptor
    DescriptorFactory ..> Descriptor
    DescriptorWriter ..> Descriptor
    LogicalFormatter ..> DescriptorWriter
    DescriptorFactory ..> ByteReader
    VolumeProbe ..> DescriptorFactory
    VolumeProbe ..> VolumeAcceptance
    VolumeAcceptance <|.. TreeStartAcceptance
    TreeStartAcceptance ..> DirectoryTreeBuilder
    TreeStartAcceptance ..> TreeBuildPipeline
    TreeBuildPipeline *-- DirectoryTreeBuilder
    TreeBuildPipeline *-- AllocationDescriptorReader
    PartitionMapper *-- MetadataPartition
    DirectoryTreeBuilder ..> DescriptorFactory
    DirectoryTreeBuilder --> PartitionMapper
    DirectoryTreeBuilder --> AllocationDescriptorReader
    DirectoryTreeBuilder *-- ExtendedAttributeReader
    AllocationDescriptorReader --> PartitionMapper
    ExtendedAttributeReader --> PartitionMapper
    ExtendedAttributeReader --> AllocationDescriptorReader
    DirectoryTreeBuilder *-- FreeSpaceReader
    FreeSpaceReader --> PartitionMapper
    FreeSpaceReader --> AllocationDescriptorReader
    FreeSpaceReader ..> FreeSpaceMap
    MetadataCommitter *-- TrackSpace
    MetadataCommitter ..> BlockPlacer
    MetadataCommitter ..> FreshRanges
    MetadataCommitter ..> MetadataReads
    MetadataReads --> DeviceSession
    MetadataCommitter *-- CandidateSet
    MetadataCommitter *-- RecordedBitmap
    CandidateSet *-- BlockSet
    ReferenceFilter *-- CandidateSet
    PartitionMapper --> ReferenceFilter
    TrackSpace ..> DeviceSession
```

> `Descriptor` の具象クラスは Tag Identifier ごとに 20 種類存在する
> ([functional-design-udf-descriptor.md](functional-design-udf-descriptor.md)「Descriptor 具象クラス」の表を参照)。図には代表 3 種のみを示す。

## VolumeProbe

**説明**: VRS（Volume Recognition Sequence）→AVDP→Volume Descriptor Sequence→
Partition Map の順に読み進め、マウント時に確定するディスクの静的情報を組み立てる。
SRM-POW の BD-R では、読むセッションを選び、その開始位置を基準に読む (F-02)。
解析に失敗した descriptor は`ParseFailureLog`へ積み、可能な限り走査を継続する (F-11)。

**責務**:
- ボリューム識別 (VRS)、AVDP の位置、Volume Descriptor Sequence、Partition Map の走査を担当する。
  構造解析の入口であり、最終的に `VolumeLayout` を確定させる
- 解析に失敗した descriptor を `ParseFailureLog` へ積み、**可能な限り走査を継続する** (F-11)

**インターフェース**:
```cpp
class VolumeProbe {
 public:
  VolumeProbe(DeviceIoLock& lock, Logger& logger) noexcept;

  // media は identify_media() が確定させたもの。セッションの区切りを持たない媒体では
  // 総ブロック数を AVDP の候補 (N-256 / N) の算出に使う。READ CAPACITY をここで発行し直さない。
  // recorded は refresh() 済みの記録済み範囲 (セッションの一覧を含む)。
  // session_number は読むセッションの番号 (rurifs-dump の --session)
  [[nodiscard]] Result<VolumeLayout> probe(const MediaInfo& media,
                                           const RecordedRangeMap& recorded,
                                           std::uint16_t session_number,
                                           ParseFailureLog& failures);

  // セッションを指定せずに選ぶ。最後以外の候補は acceptance が受け入れたときだけ使う
  // (マウントと、--session を指定しない rurifs-dump)
  [[nodiscard]] Result<VolumeLayout> probe(const MediaInfo& media,
                                           const RecordedRangeMap& recorded,
                                           ParseFailureLog& failures,
                                           VolumeAcceptance& acceptance);

  [[nodiscard]] const VolumeLayout& last_attempt() const noexcept;

 private:
  struct SequenceContents;

  // 1 回の試行で読むボリュームの範囲。base は VRS と AVDP の位置の基準 (UDF の S)、
  // limit はその範囲の終わりの次の LBA (N + 1)
  struct VolumeArea {
    Lba base = 0;
    Lba limit = 0;
    bool open = false;
  };

  [[nodiscard]] static VolumeArea session_area(const SessionExtent& extent) noexcept;

  [[nodiscard]] Result<VolumeLayout> probe_in_session(const RecordedRangeMap& recorded,
                                                      const VolumeArea& area,
                                                      const std::optional<SessionExtent>& extent,
                                                      ParseFailureLog& failures);

  void skip_session(const SessionExtent& extent, const Error& error, ParseFailureLog& failures);

  [[nodiscard]] Result<VolumeLayout> probe_area(DeviceSession& session,
                                                const RecordedRangeMap& recorded,
                                                const VolumeArea& area,
                                                const std::optional<SessionExtent>& extent,
                                                ParseFailureLog& failures);

  [[nodiscard]] Result<void> scan_recognition_sequence(DeviceSession& session,
                                                       const RecordedRangeMap& recorded,
                                                       const VolumeArea& area,
                                                       VolumeLayout& layout);

  void log_uninterpreted_identifier(Lba lba, std::string_view identifier);

  // AVDP を基準 + 256 から探す。クローズしたボリュームでは N-256 と N も見て、
  // 開いたボリュームでは基準 + 256 に無いときだけ基準 + 512 を見る。
  [[nodiscard]] Result<void> find_anchors(DeviceSession& session, const RecordedRangeMap& recorded,
                                          const VolumeArea& area, VolumeLayout& layout,
                                          ParseFailureLog& failures);

  static void try_anchor_candidate(DeviceSession& session, const RecordedRangeMap& recorded,
                                   const VolumeArea& area, Lba candidate, VolumeLayout& layout,
                                   ParseFailureLog& failures, std::vector<ParseFailure>& unparsed);

  [[nodiscard]] static std::optional<AnchorRecord> read_anchor(DeviceSession& session, Lba lba,
                                                               ParseFailureLog& failures,
                                                               std::vector<ParseFailure>& unparsed);

  void log_unparsed_anchors(const std::vector<ParseFailure>& unparsed);

  [[nodiscard]] Result<void> scan_descriptor_sequence(DeviceSession& session,
                                                       const AnchorRecord& anchor,
                                                       SequenceContents& contents,
                                                       ParseFailureLog& failures);

  void scan_one_sequence(DeviceSession& session, const ExtentAd& extent,
                          SequenceContents& contents, ParseFailureLog& failures);

  void warn_unreadable_sequence(const std::string& detail);

  static void store_descriptor(std::unique_ptr<Descriptor> descriptor, Lba lba,
                                SequenceContents& contents, ParseFailureLog& failures);

  [[nodiscard]] static Result<void> interpret_partition_maps(const SequenceContents& contents,
                                                              VolumeLayout& layout);

  [[nodiscard]] static const PartitionDescriptor* find_partition(const SequenceContents& contents,
                                                                  std::uint16_t partition_number);

  [[nodiscard]] static bool has_every_partition(const SequenceContents& contents,
                                                 const LogicalVolumeDescriptor& logical_volume);

  void read_integrity(DeviceSession& session, const LogicalVolumeDescriptor& logical_volume,
                      VolumeLayout& layout, ParseFailureLog& failures);

  void warn_unreadable_integrity(const std::string& detail);

  DeviceIoLock& lock_;
  Logger& logger_;
  VolumeLayout attempt_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `VolumeProbe`(コンストラクタ) | `public` | `lock`/`logger`: 走査を通じて使い回す協力者 | - | - |
| `probe` | `public` | `media`: 識別済みの媒体情報（`total_blocks`はセッションの区切りを持たない媒体で AVDP の候補の算出に使う）。`recorded`: `refresh()`済みの記録済み範囲。`session_number`: 読むセッションの番号（`rurifs-dump` の `--session`）。`failures`: 解析に失敗した descriptor の記録先 | 確定した`VolumeLayout`。セッションの一覧から読んだときは`session`にそのセッションが入る | `is_unsupported_media(media.type)`なら READ を発行せず`unsupported_media()`の`kUnsupportedFormat`、`media.status`が`kEmpty`なら READ を発行せず`kUnsupportedFormat`（対応外の媒体の判定が先）。`session_number`がセッションの一覧に無ければ（一覧を持たない媒体では 1 以外なら）READ を発行せず`kNotFound`。そのセッションのボリュームの VRS/AVDP/descriptor 列/Partition Map のいずれかが致命的に読めなければその`Error` |
| `probe`（`acceptance`付き） | `public` | `media`/`recorded`/`failures`: 上と同じ。`acceptance`: 最後以外の候補で探索に成功したボリュームを使ってよいかの判定 | `acceptance`が受け入れた候補か、最後の候補の`VolumeLayout`。「設計上の要点」の規則で候補を並べる | `is_unsupported_media(media.type)`なら READ を発行せず`unsupported_media()`の`kUnsupportedFormat`、`media.status`が`kEmpty`なら READ を発行せず`kUnsupportedFormat`（対応外の媒体の判定が先）。最後の候補のボリュームの探索に失敗すればその`Error`。`acceptance`が拒んだ候補と探索に失敗した最後以外の候補は`skip_session()`で記録して次へ進む |
| `last_attempt` | `public` | なし | 直前の`probe`が最後に試したボリュームの、読めた段階までの`VolumeLayout`（`attempt_`）。`probe`が失敗しても読めた分を持ち、どの段階を読めたかは`stages`が示す。`rurifs-dump`が失敗したボリュームを出すのに使う。マウントは使わない | 失敗しない |
| `session_area` | `private static` | `extent`: 読むセッション | `extent`の開始位置を基準、終わりを`limit`とし、クローズドでなければ`open`にした`VolumeArea` | 失敗しない |
| `probe_in_session` | `private` | `probe_area`から`session`を除いたもの | `probe_area`の結果。`DeviceSession`を開いて`probe_area`を呼び、戻ったら閉じる | `probe_area`と同じ |
| `skip_session` | `private` | `extent`: 飛ばすセッション。`error`: 飛ばす理由。`failures`: 記録先 | なし（`void`）。`failures`へ`"VolumeLayout"`・`kSkipped`・`detail`が`session <番号>: `で始まる記録を積み、WARNING を出す。LBA は`error.lba`、無ければセッションの開始位置 | 失敗しない |
| `probe_area` | `private` | `session`: デバイスセッション。`recorded`/`failures`: `probe`と同じ。`area`: 読むボリュームの範囲。`extent`: 読むセッション（一覧を持たない媒体では`nullopt`） | 1 つのボリュームを VRS→AVDP→VDS→Partition Map→LVID の順に読んだ`VolumeLayout`。読みながら`attempt_`に書き、段階を読み終えるたびに`stages`の対応する値を立てる（VRS は`scan_recognition_sequence`が立てる） | VRS/AVDP/descriptor 列/Partition Map のいずれかが致命的に読めなければ`Error` |
| `scan_recognition_sequence` | `private` | `session`: デバイスセッション。`recorded`: 記録済み範囲。`area`: 読むボリュームの範囲。`layout`: 書き込み先 | なし（`Result<void>`）。基準 + 16 から、基準 + 256 と`area.limit`の小さい方の手前まで、記録済み範囲の中を`TEA01`まで走査し、全ゼロ以外のセクタの識別子(`volume_recognition`)を`layout`へ積む。走査が読み出しエラー以外で止まったら、NSR の有無によらず`layout.stages.recognition`を立てる | 読み出しに失敗すればその`Error`。`NSR02`/`NSR03`のいずれも見つからなければ`Error` |
| `log_uninterpreted_identifier` | `private` | `lba`: 識別子の位置。`identifier`: 意味を与えない識別子（`NSR02`/`NSR03`/`TEA01`以外） | なし（`void`）。INFO で出す | 失敗しない |
| `find_anchors` | `private` | `session`: デバイスセッション。`recorded`: 記録済み範囲。`area`: 読むボリュームの範囲。`layout`: 書き込み先。`failures`: 記録先 | なし（`Result<void>`）。閉じた範囲では基準+256/N-256/N（N は`limit - 1`）の順に、開いた範囲では基準+256、そこに無ければ基準+512 を探し、見つかった AVDP を`layout.anchors`へ積む。範囲の外と記録済み範囲の外の候補は読まない。AVDP として解析できなかった候補は、AVDP が 1 つでも見つかれば`log_unparsed_anchors()`へ渡し、`failures`へは記録しない | どの候補からも AVDP が得られなければ、解析できなかった候補を`failures`へ記録して`Error` |
| `try_anchor_candidate` | `private static` | `session`: デバイスセッション。`recorded`: 記録済み範囲。`area`: 読むボリュームの範囲。`candidate`: AVDP の候補位置。`layout`: 見つかった AVDP の積み先。`failures`/`unparsed`: `read_anchor`へ渡す記録先 | なし（`void`）。`candidate`が`area`の外（小さい範囲では N-256 が基準の手前へ回り込む）か記録済み範囲の外なら読まない。そうでなければ`read_anchor`で読み、AVDP が得られれば`layout.anchors`へ積む | 失敗しない（失敗は`read_anchor`が記録する） |
| `read_anchor` | `private static` | `session`: デバイスセッション。`lba`: 候補位置。`failures`: 読み出しの失敗の記録先。`unparsed`: AVDP として解析できなかった候補の積み先 | 読めた`AnchorRecord`。全ゼロの候補は`std::nullopt`（そこに AVDP が無いだけであり失敗として記録しない） | I/O自体の失敗は`failures`へ記録して`std::nullopt`を返す。AVDP として解析できなければ`unparsed`へ積んで`std::nullopt`を返す |
| `log_unparsed_anchors` | `private` | `unparsed`: AVDP として解析できなかった候補 | なし（`void`）。候補ごとに位置と理由を DEBUG で出す | 失敗しない |
| `scan_descriptor_sequence` | `private` | `session`: デバイスセッション。`anchor`: 対象の AVDP（Main / Reserve を含む）。`contents`: 走査結果の書き込み先。`failures`: 記録先 | なし（`Result<void>`）。Main VDS に PVD・LVD か、Main VDS の LVD の Partition Map が指す Partition Descriptor が欠けていれば、切り替えたことを`failures`へ記録して`warn_unreadable_sequence()`で WARNING を出し、Reserve VDS へフォールバックする | Main / Reserve の両方が読めなければ`Error` |
| `scan_one_sequence` | `private` | `session`: デバイスセッション。`extent`: 走査する1つのVDS範囲。`contents`/`failures`: 記録先 | なし（`void`） | 個々の descriptor の失敗は`failures`へ記録し、`warn_unreadable_sequence()`で WARNING を出して走査を続ける。ブロックを読めなければ記録と WARNING の後に走査を打ち切る |
| `store_descriptor` | `private static` | `descriptor`: 解析済みの1 descriptor（所有権を受け取る）。`lba`: その位置。`contents`/`failures`: 記録先 | なし（`void`）。`contents`へ種別ごとに振り分けて格納する | 失敗しない |
| `interpret_partition_maps` | `private static` | `contents`: 走査済みのVDS内容。`layout`: 書き込み先 | なし（`Result<void>`）。Partition Map を解釈し`layout.partitions`を確定する。Virtual Partition Map・Sparable Partition Map も種別を付けて記録する（非対応の判定は`classify_format()`が行う）。Metadata Partition Map の`metadata_payload`の`read_only_partition`には`find_read_only_partition`の結果を入れる。各`PartitionEntry`には、Partition Map が指す Partition Descriptor の Access Type と、Partition Header の Unallocated Space Table・Bitmap があるか（`has_extent`）と Unallocated Space Bitmap の位置を写す | Partition Map が指す Partition Descriptor が無ければ`kUnsupportedFormat` |
| `find_partition` | `private static` | `contents`: 走査済みのVDS内容。`partition_number`: 探したい Partition Number | 対応する`PartitionDescriptor`へのポインタ | 見つからなければ`nullptr` |
| `has_every_partition` | `private static` | `contents`: 走査済みのVDS内容。`logical_volume`: Partition Map の出どころ | LVD の全 Partition Map に対応する Partition Descriptor が`contents`にあれば真 | 失敗しない |
| `read_integrity` | `private` | `session`: デバイスセッション。`logical_volume`: Integrity Sequence Extentの出どころ。`layout`: 書き込み先。`failures`: 記録先 | なし（`void`）。読めたLVIDを`layout.integrity`へ積む | 読めなければ`layout.integrity`は`std::nullopt`のまま、`failures`へ記録し、`warn_unreadable_integrity()`で WARNING を出す |
| `warn_unreadable_integrity` | `private` | `detail`: 読めなかった理由 | なし（`void`）。WARNING の水準が有効なら、LVID を読めなかったことを WARNING に出す | 失敗しない |
| `warn_unreadable_sequence` | `private` | `detail`: 読めなかった理由 | なし（`void`）。WARNING の水準が有効なら、VDS を読めなかったことを WARNING に出す | 失敗しない |
| `to_string(PartitionMapKind)` | `-`（非メンバ関数） | 変換したい列挙値 | 空でないASCII文字列（`physical`/`sparable`/`metadata`/`virtual`/`unsupported`） | 失敗しない |
| `has_unknown_free_space` | `-`（非メンバ関数） | `partitions`: partition の一覧 | Metadata Partition 以外の partition に、Free Space Table の値が`kUnknownFreeSpace`のものがあれば真。`FileSystem::statfs()`と`MountLifecycle`が、ドライブから空きを得る条件と使う条件をそろえるために使う（functional-design-fs.md「FileSystem」の設計上の要点） | 失敗しない |
| `find_read_only_partition` | `-`（非メンバ関数） | `descriptors`: VDS から読んだ Partition Descriptor。`metadata_partition_number`: Metadata Partition Map の Partition Number。`references`: Partition Number から、それを指す Partition Map の Partition Reference Number への対応 | ボリュームが read-only の partition と overwritable の partition を 1 つずつ持つ特別な構成のとき、read-only の Partition Descriptor を指す Partition Map の Partition Reference Number。特別な構成は、Partition Number の違う Partition Descriptor がちょうど 2 つあり、範囲が重ならず、記録された Access Type が 1（read-only）のものと 4（overwritable）のものが 1 つずつあり、`metadata_partition_number` が overwritable のほうを指すこと。Access Type は記録された値で判定する。読み出しの扱いで決めると、書き込まない rurifs ではどの partition も read-only になり、この構成が成り立たないためである。同じ Partition Number の Partition Descriptor が複数あれば、先に記録されたものを使う（`first_descriptor_per_number`） | 失敗しない。特別な構成に当たらない、または read-only の Partition Descriptor を指す Partition Map が無ければ`std::nullopt` |
| `make_failure` | `-`（匿名名前空間） | `lba`: 位置。`descriptor`: descriptor 名。`code`/`action`/`detail`: 記録する内容 | Partition Reference Number 0 の位置と`path`無しの`ParseFailure` | 失敗しない |
| `record_failure`（2 つ） | `-`（匿名名前空間） | `failures`: 記録先。`lba`/`descriptor`/`action`: `make_failure`と同じ。`code`と`detail`、または`error` | なし（`void`）。`make_failure`で作った記録を`failures`へ積む。`error`を受け取る版はその`code`と`detail`を使う | 失敗しない |
| `read_block` | `-`（匿名名前空間） | `session`: デバイスセッション。`lba`: 読む位置 | 読んだ 1 論理ブロック | READ(10) の失敗はその`Error`。転送量が 1 論理ブロックに満たなければ`kDeviceIo`（ゼロ初期化バッファを読んだ内容として扱わないため） |
| `blank_medium` | `-`（匿名名前空間） | なし | `detail`が`blank medium`の`kUnsupportedFormat`の`Error` | 失敗しない |
| `unsupported_media` | `-`（匿名名前空間） | なし | `detail`が`not a Blu-ray disc`の`kUnsupportedFormat`の`Error` | 失敗しない |
| `session_not_found` | `-`（匿名名前空間） | `number`: 求めたセッション番号 | 番号を`detail`に持つ`kNotFound`の`Error` | 失敗しない |
| `candidate_sessions` | `-`（匿名名前空間） | `sessions`: セッションの一覧。`requested`: 指定されたセッション番号 | 試すセッションを試す順に並べた列。指定があればそのセッションだけ（一覧に無ければ空）。無ければクローズしたセッションを後ろから並べ、クローズしたセッションが 1 つも無ければ全セッションを後ろから並べる | 失敗しない |
| `is_all_zero` | `-`（匿名名前空間） | `block`: 読んだブロック | すべて 0 なら`true` | 失敗しない |
| `recognition_identifier_of` | `-`（匿名名前空間） | `block`: VRS の 1 セクタ | 1 バイト目からの 5 バイトの識別子。印字できないバイトは`\x`と小文字 16 進 2 桁にする | 失敗しない |
| `classify_recognition` | `-`（匿名名前空間） | `identifier`: 識別子 | `NSR02`/`NSR03`なら ECMA-167、`TEA01`なら終端、それ以外は意味を与えない識別子 | 失敗しない |
| `classify_partition_map` | `-`（匿名名前空間） | `map`: Partition Map の記録 | Type 1 なら`kPhysical`。Type 2 なら Partition Type Identifier に応じて`kSparable`/`kMetadata`/`kVirtual`、どれでもなければ`kUnsupported` | 失敗しない |
| `downcast<T>` | `-`（匿名名前空間） | `descriptor`: 解析済みの descriptor | `T`であれば所有権を移した`T`のポインタ | `T`でなければ`nullptr`（`descriptor`は手放さない） |
| `is_usable` | `-`（匿名名前空間） | `primary`/`logical_volume`: VDS から得た PVD と LVD | 両方あれば`true`（その VDS からボリュームを組み立てられる） | 失敗しない |
| `apply_volume_descriptors` | `-`（匿名名前空間） | `primary`/`logical_volume`: PVD と LVD。`layout`: 書き込み先 | なし（`void`）。ボリューム識別子・ボリュームセット識別子・Implementation Identifier（PVD）と、Domain Identifier・Logical Volume Identifier・File Set の位置（LVD）を写す | 失敗しない |
| `has_extent` | `-`（匿名名前空間） | `extent_length`: short_ad の Extent Length の欄 | 下位 30 ビットのエクステントの長さが 0 でなければ`true` | 失敗しない |
| `apply_free_space` | `-`（匿名名前空間） | `free_space_table`: LVID の Free Space Table。`partitions`: 書き込み先 | なし（`void`）。先頭から順に`free_blocks`へ写す。数が合わなければ短い方の数だけ写す | 失敗しない |
| `make_metadata_payload` | `-`（匿名名前空間） | `map`: Metadata Partition Map の記録。`underlying_reference`: 下敷きの Physical Partition の Partition Reference Number | Metadata File・Mirror File の位置（Bitmap File は「省略」の値でなければ）を下敷きの Partition Reference Number 付きで持ち、Allocation Unit Size・Alignment Unit Size・Duplicate Flag を写した`MetadataPartitionMapPayload` | 失敗しない |
| `first_descriptor_per_number` | `-`（匿名名前空間） | `descriptors`: VDS から読んだ Partition Descriptor | Partition Number ごとに、先に記録された Partition Descriptor を記録順に並べた列 | 失敗しない |
| `find_access_type` | `-`（匿名名前空間） | `descriptors`: Partition Descriptor の列。`access_type`: 探す Access Type | Access Type が`access_type`の最初の Partition Descriptor | 無ければ`nullptr` |
| `overlaps` | `-`（匿名名前空間） | `first`/`second`: Partition Descriptor | 2 つの範囲（開始位置から長さ分）が重なれば`true` | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `lock_` | `private` | コンストラクタで受け取る。`DeviceSession`を開くために使う |
| `logger_` | `private` | コンストラクタで受け取る。ログの出力先。どの出来事をどの水準で出すかはメソッド一覧の各行が定める |
| `attempt_` | `private` | 最後に試したボリュームの、読めた段階まで（`last_attempt`が返す）。`probe`の初めに既定値に戻す |

**依存関係**: `DeviceIoLock` / `DescriptorFactory` / `RecordedRangeMap` / `VolumeAcceptance` / `Logger`

`MetadataPartitionMapPayload`はMetadata Partition Map（partition mapping の1種）の中身を表す値型で、
`PartitionEntry::kind == kMetadata`のときだけ`PartitionEntry::metadata_payload`が値を持つ。
Metadata File・Metadata Mirror File・Metadata Bitmap FileそれぞれのICB位置と、
割り付け単位・整列単位のブロック数、Mirror File がデータを複製しているか共有しているか
（`duplicate_metadata_flag`。`rurifs-dump` の表示に使う）を持つ。ICB位置は、Metadata Partition Mapが写す先の
partition（`kPhysical`）を参照する`LogicalBlockAddress`として表す。
ボリュームが特別な構成（`find_read_only_partition`）に当たるときは、Metadata Partition の中のファイルが中身を置いてよい
read-only の partition の Partition Reference Number（`read_only_partition`）も持つ。

**設計上の要点**:
- VRS はボリューム空間の先頭から 32768 バイト目の直後のセクタから始まる。
  BD は 2048 バイト/セクタのため **基準 + 16 が起点**(`32768 / kLogicalBlockSize`)。
  基準はセッションの区切りを持たない媒体では LBA 0、SRM-POW の BD-R では読むセッションの開始位置である。
  1 セクタずつ進め、`TEA01` を見つけたとき、基準 + 256 に達したとき、読むボリュームの範囲の終わりに達したとき、
  記録済み範囲の外に達したとき、読み出しに失敗したとき（`Error` を返す）のいずれかで止める。基準 + 256 は読まない。
  上限を基準 + 256 にするのは、`TEA01` の無いディスクで媒体の終わりまで読み続けないためである。
  基準 + 256 は AVDP の位置であり、VRS がそこまで続くディスクは成り立たない。
  範囲の終わりでも止めるのは、記録済み範囲は後ろのセッションも含み、257 ブロック未満のセッションでは
  基準 + 256 より手前で範囲が終わるためである。
  VRS の各構造は Descriptor Tag を持たないため `DescriptorFactory` は使わず、識別子 5 バイトの直接比較で判別する
- Volume Structure Descriptor の識別子は、セクタ先頭から 1 バイト目に 5 バイト。
  オフセット・長さの値自体に意味の根拠は無く、識別子の判別はこの位置の
  5 バイトを既知の識別子と比較するだけで完結する
- `NSR02` / `NSR03` は ECMA-167 の版を示すもので、UDF リビジョンではない。
  UDF リビジョンは Logical Volume Descriptor の Domain Identifier の接尾から得る
- **UDF Bridge (F-03)**: BD-ROM では VRS に `CD001` (ISO9660) が併記される。
  `CD001` で走査を止めず、`NSR02` / `NSR03` を探し続ける。ISO9660 の内容は一切解釈しない
  (パーサーを実装しない)
- rurifs が意味を与える識別子は `NSR02` / `NSR03` / `TEA01` だけである。それ以外の識別子
  （`BEA01`・`CD001`・`BOOT2`、どの規格も割り当てていない値を含む）のセクタは、`volume_recognition` に記録して
  INFO レベルでログに残し (F-12)、読み飛ばして走査を続ける。VRS の並びが想定と違うディスクでも、
  後ろの `NSR02` / `NSR03` を見つけるためである。識別子の表示できないバイトは、無名名前空間の`recognition_identifier_of()`が
  `\xNN` にして記録する。既知でない識別子のセクタは任意のデータでありうるためである。
  全ゼロのセクタは識別子を持たないため、記録せずに読み飛ばす
- AVDP は基準+256 / N-256 / N の順に探し、最初に見つかったものを主とする。開いたセッションは N-256 / N に AVDP を
  記録せず、基準+256 か基準+512 に 1 つだけ置く（基準+512 は基準+256 に AVDP があれば無視するものである）ため、
  基準+256 に無いときだけ基準+512 を探す。
  AVDP として解析できなかった候補は、AVDP が 1 つも見つからなかったときだけ`ParseFailureLog`に記録する。
  AVDP が見つかったボリュームでは、候補の位置に AVDP 以外のデータがあっても壊れていることにはならないためである
- **SRM-POW の BD-R では読むセッションを選ぶ** (F-02)。規格は最後のセッションの UDF 構造だけを有効とするが、
  開いたままの最後のセッションは記録の途中でありうる。そのため、クローズドセッションがあれば最後のクローズドセッション
  から前へ向かって、無ければ最後のセッションから前へ向かって 1 つずつ試し、最初に読めたボリュームを使う。
  最後以外の候補は`acceptance`が受け入れたときだけ使う。マウントと`rurifs-dump`は
  `TreeStartAcceptance`（[functional-design-udf-tree.md](functional-design-udf-tree.md)「TreeStartAcceptance」）を渡し、ツリーの起点を読めない候補も飛ばす。
  飛ばした候補は理由を`ParseFailureLog`（`kSkipped`）と WARNING に残す。古い時点のボリュームを黙って見せないためである。
  最後の候補は`acceptance`に問わずに返す。使えない理由は、呼び出し側がこの後の処理で同じ失敗として得る。
  最後の候補の探索に失敗すれば失敗とし、マウントも失敗する (F-04)。基準 S は選んだセッションの開始位置、N はその終わり − 1 である。
  セッションの一覧を持たない媒体（SRM+POW の BD-R・BD-RE・BD-ROM、一覧を得られなかった場合）は、媒体全体を 1 つのボリュームとして基準 0・N を総ブロック数 − 1 とする
- **記録済み範囲の外と、Blu-ray 以外の媒体（`is_unsupported_media()`）・ブランクディスクには READ を発行しない**。VRS と AVDP の候補が`RecordedRangeMap::is_recorded()`の
  外なら読まない（何も記録されていないセッションは VRS の起点が範囲の外になり、読まずに次のセッションへ進む）。
  READ CAPACITY の総ブロック数では候補を捨てない。総ブロック数より後ろのセッションを読めるドライブがあるためである
- 候補ごとに`DeviceSession`を開き、`probe_area()`から戻ったら閉じてから`acceptance`を呼ぶ。`acceptance`は自分で
  セッションを開いてディスクを読むため、`probe()`がセッションを開いたままだと同じスレッドがロックの解放を待ち続ける
- Main VDS に PVD・LVD か、Main VDS の LVD の Partition Map が指す Partition Descriptor が無ければ Reserve VDS へフォールバックし、記録して WARNING を出す。Reserve VDS は Main と同等の内容を持つため、Main に欠けたものは Reserve から得られる
- Virtual Partition Map (A-7) と Sparable Partition Map (`*UDF Sparable Partition`、A-24) を検出しても
  **走査はエラーにせず、`kVirtual` / `kSparable` として記録する**。非対応の判定は
  `classify_format()` が `kVirtualPartition` / `kSparablePartition` として行う（「判定はエラーではなく値である」）。
  partition mapping を試みないことは、`probe()` の結果を使う側が `classify_format()` が `kSupported` を返したときだけ
  ツリー構築へ進むことと、`PartitionMapper::to_physical()` が `kVirtual` / `kSparable` の partition に `Error` を
  返すこと（`PartitionMapper` のメソッド一覧）で保たれる。
  Sparable Partition Map が指す Sparing Table は読まない
- **Partition Map の Partition Reference Number の対応表は、本体の走査より前に1度で作る**。Partition Map は規格上
  記録順に関する規定を持たないため、Metadata Partition Mapが写す先の Partition Map が
  Metadata Partition Mapより後ろに記録されている場合がある。先に全 Partition Map を走査して
  Partition Reference Number の対応表を作ってから本体を解釈することで、記録順によらず引ける

## VolumeAcceptance

**説明**: `VolumeProbe::probe()`が探索に成功した候補のボリュームを使ってよいかを、呼び出し側が判定する
インターフェース。

**責務**: 候補のボリュームを受け入れるか、使えない理由を返す。

**インターフェース**:
```cpp
class VolumeAcceptance {
 public:
  virtual ~VolumeAcceptance() = default;

  [[nodiscard]] virtual Result<void> accept(const VolumeLayout& layout) = 0;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `accept` | `public`（純粋仮想） | `layout`: 探索に成功した候補のボリューム | なし（`Result<void>`）。成功なら`probe()`がその候補を使う | 使えない理由を`Error`で返す。`probe()`はその候補を飛ばして記録する |

**フィールド一覧**: なし

**依存関係**: `VolumeLayout`

**設計上の要点**:
- 実装は`TreeStartAcceptance`（[functional-design-udf-tree.md](functional-design-udf-tree.md)「TreeStartAcceptance」）だけである。インターフェースにするのは、`VolumeProbe`が
  ツリーの構築の部品（`DirectoryTreeBuilder`・`MetadataPrefetcher`）に依存せず、テストで候補ごとの判定を差し替えられるようにするためである

## PartitionMapper

**説明**: Partition Reference Number と partition 内の Logical Block Number を物理LBAへ変換する。第一段階と
して`kPhysical`のみを解決し、`kMetadata`の解決（Metadata File自身の
エクステントを辿って物理位置を得る）は`resolve_metadata()`が第二段階として行う
（`kVirtual`と`kSparable`は非サポート。A-7・A-24）。

**責務**: Logical Volume Descriptor から得た partition 対応表を保持し、論理ブロック
アドレスを物理 LBA へ変換する。**この変換の唯一の担い手**とする。

**インターフェース**:
```cpp
class PartitionMapper {
 public:
  explicit PartitionMapper(std::vector<PartitionEntry> partitions) noexcept;

  [[nodiscard]] Result<Lba> to_physical(const LogicalBlockAddress& addr) const;

  [[nodiscard]] Result<std::vector<PhysicalExtent>> physical_extents(
      const LogicalBlockAddress& addr, std::uint64_t block_count) const;

  [[nodiscard]] Result<Lba> resolve_physical(const LogicalBlockAddress& addr) const;

  [[nodiscard]] std::span<const PartitionEntry> entries() const noexcept;

  [[nodiscard]] std::vector<PhysicalExtent> metadata_extents() const;

  [[nodiscard]] std::optional<PartitionRef> metadata_base_partition() const noexcept;

  [[nodiscard]] std::optional<PartitionRef> metadata_read_only_partition() const noexcept;

  [[nodiscard]] bool is_using_mirror() const noexcept;

  Result<void> resolve_metadata(MetadataPrefetcher& prefetcher, AllocationDescriptorReader& reader,
                                ParseFailureLog& failures, Logger& logger);

  [[nodiscard]] Result<std::vector<MetadataPartition::PhysicalRun>> resolve_file_runs(
      const LogicalBlockAddress& icb_addr, MetadataPrefetcher& prefetcher,
      AllocationDescriptorReader& reader, ParseFailureLog& failures, std::string_view path) const;

  void set_reference_filter(ReferenceFilter* filter) noexcept;
  void mark_referenced(const LogicalBlockAddress& first, std::uint32_t block_count) const;

 private:
  [[nodiscard]] const PartitionEntry* find(PartitionRef reference_number) const noexcept;

  [[nodiscard]] const MetadataPartitionMapPayload* metadata_payload() const noexcept;

  std::vector<PartitionEntry> partitions_;
  std::optional<MetadataPartition> metadata_partition_;
  bool is_using_mirror_ = false;
  ReferenceFilter* filter_ = nullptr;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `PartitionMapper`(コンストラクタ) | `public` | `partitions`: Logical Volume Descriptor から得た partition 一覧 | - | - |
| `to_physical` | `public` | `addr`: 変換したい論理アドレス | 対応する物理LBA | 対応 partition が無い・`logical_block_number`が partition の大きさを超える・partition が`kVirtual`・partition が`kSparable`・partition が`kMetadata`かつ`resolve_metadata()`未呼び出しのいずれかで`Error` |
| `physical_extents` | `public` | `addr`: 変換したい範囲の先頭の論理アドレス。`block_count`: 論理ブロック数 | 範囲の各ブロックを`to_physical()`で変換し、物理 LBA が続くブロックを 1 つにまとめた列。論理アドレスの順に並ぶ | どれか 1 ブロックでも変換できなければ、その`Error` |
| `resolve_physical` | `public` | `addr`: 変換したい論理アドレス | 対応する物理LBA（`kPhysical`のみ）。`resolve_metadata()`専用のハンドルであり`to_physical()`へ委譲しない独立した実装（型による Metadata Partition 自己参照の禁止） | `kMetadata`/`kVirtual`/`kSparable`/`kUnsupported`の partition には常に`Error` |
| `entries` | `public` | なし | 構築時に渡した partition 一覧 | 失敗しない |
| `metadata_extents` | `public` | なし | 解決済みの Metadata Partition の記録済みの物理範囲（`MetadataPartition::recorded_extents()`）。Metadata Partition が無い、または`resolve_metadata()`前なら空 | 失敗しない |
| `metadata_base_partition` | `public` | なし | Metadata Partition が参照する partition（Metadata Partition Map の Partition Number が示す partition）の Partition Reference Number。`kMetadata` の partition の`metadata_payload`にある`metadata_file_icb`の Partition Reference Numberで、`resolve_metadata()`の前後で変わらない | 失敗しない。`kMetadata` の partition が無い、または`metadata_payload`が無ければ`std::nullopt` |
| `metadata_read_only_partition` | `public` | なし | Metadata Partition の中のファイルが中身を置いてよい read-only の partition の Partition Reference Number（`kMetadata` の partition の`metadata_payload`の`read_only_partition`） | 失敗しない。`kMetadata` の partition が無い、`metadata_payload`が無い、または特別な構成でなければ`std::nullopt` |
| `resolve_metadata` | `public` | `prefetcher`/`reader`/`failures`: Metadata File・Mirror Fileを読むための部品（第二段階: `kMetadata`の Partition Map を解決する、F-02）。`logger`: Mirror File へ切り替えたときの WARNING の出力先 | なし（`Result<void>`）。`entries()`に`kMetadata`の partition が無ければ何もせず成功を返す。Metadata Fileの解決に失敗し、Mirror Fileを解決できれば、Mirror File側を主系として採用し、切り替えたことを`failures`へ 1 件記録して WARNING を出し、`is_using_mirror_`を立てる（Duplicate Metadata Flag によらない） | Metadata Fileの解決に失敗し、フォールバックもできなかった場合は`Error` |
| `is_using_mirror` | `public` | なし | `resolve_metadata()`が Metadata File を解決できず、Mirror File の列で Metadata Partition の変換を作ったか。`FreeSpaceReader`が正とする側を決めるのと、記録できるかの判定で切り替えの記録を除くのに使う | 失敗しない |
| `resolve_file_runs` | `public` | `icb_addr`: Physical Partition の中のファイル（Metadata Bitmap File など）の ICB の位置。`prefetcher`/`reader`/`failures`: `resolve_metadata`と同じ。`path`: 記録に載せる名前 | `resolve_partition_file_runs()`の結果（ファイルのエクステントを、ファイル内の位置と物理 LBA の組にした列） | `resolve_partition_file_runs()`の失敗 |
| `set_reference_filter` | `public` | `filter`: 指されているブロックを知らせる先（無ければ`nullptr`） | なし（`void`） | 失敗しない |
| `mark_referenced` | `public` | `first`: 指されている範囲の先頭。`block_count`: ブロック数 | なし（`void`）。`filter_`があれば`ReferenceFilter::mark()`へ渡す。`resolve_physical()`と、`kMetadata`の partition の`to_physical()`が、変換するブロックを知らせるのにも使う | 失敗しない |
| `find` | `private` | `reference_number`: 探したい Partition Reference Number | 対応する`PartitionEntry`へのポインタ | 見つからなければ`nullptr` |
| `metadata_payload` | `private` | なし | `kMetadata` の partition の`metadata_payload`へのポインタ。`metadata_base_partition`と`metadata_read_only_partition`が使う | `kMetadata` の partition か`metadata_payload`が無ければ`nullptr` |
| `resolve_partition_file_runs` | `-`（匿名名前空間） | `icb_addr`: Physical Partition の中のファイル（Metadata File・Mirror File・Metadata Bitmap File）の ICB の位置。`mapper`: 物理 LBA への変換。`prefetcher`/`reader`/`failures`: `resolve_metadata`と同じ。`path`: 記録に載せる名前（`$metadata_file`/`$metadata_mirror_file`/`$metadata_bitmap_file`） | ファイルのエクステントを、ファイル内の位置と物理 LBA の組（`PhysicalRun`）にした列 | ICB を読めない、またはエクステントの位置を物理 LBA へ写せなければその`Error` |
| `read_metadata_file_icb` | `-`（匿名名前空間） | `icb_addr`/`mapper`/`prefetcher`: 同上。`storage`: 解析した descriptor の置き場所 | ICB の File Entry / Extended File Entry から組み立てた`IcbEntry`。その Allocation Descriptors は`storage`の descriptor の一部を指すため、呼び出し側は`IcbEntry`を使い終えるまで`storage`を生かしておく | 位置を物理 LBA へ写せない・読めない・その位置が記録済みでない（`kCorruptExtentList`）・File Entry / Extended File Entry でない（`kUnknownDescriptor`）のいずれかで`Error` |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `partitions_` | `private` | コンストラクタで受け取った partition 一覧。`entries()`で公開する |
| `metadata_partition_` | `private` | `resolve_metadata()`成功後にのみ値を持つ。`kMetadata` partition への変換を実際に担う`MetadataPartition` |
| `is_using_mirror_` | `private` | `metadata_partition_`を Mirror File の列から作ったか |
| `filter_` | `private` | 指されているブロックを知らせる先。空きに戻す候補があるマウントの読み込みの間だけ付ける |

**依存関係**: `MetadataPartition` を所有する。UDF descriptor の解析には依存しない
(エクステント列は `VolumeProbe` が解析して渡す)。`Logger`（`resolve_metadata()` の引数）

**設計上の要点**:
- **Metadata File 自身のエクステント解決は Physical Partition 経路のみを用いる**。
  Metadata Partition を経由した自己参照を型で禁じる(セキュリティ考慮事項を参照)
- **Metadata Partition の中を指しうる 2 ブロック以上の範囲（ディレクトリの内容・Extended Attribute のエクステント）は
  `physical_extents()`で変換する**。Metadata File が離れた領域に分かれていると、
  Metadata Partition の中で Logical Block Number が続いていても、物理 LBA は続かないためである
- **指されているブロックは、位置を物理 LBA へ変換するところと、Allocation Descriptor を解決したところで集める**（`mark_referenced()`）。File Entry・Allocation Extent Descriptor・Extended Attribute ICB・File Set Descriptor は前者を、ファイル・ディレクトリ・Metadata File・Metadata Bitmap File の内容は後者を必ず通るためである。
  `filter_`は、ツリーと空き領域を読み終えたら外す。`PartitionMapper`はマウント中も要求を処理するスレッドが使うためである（functional-design-fuse.md「MountLifecycle」の`build_tree`）
- Virtual Partition と Sparable Partition に対する `to_physical()` の実装を持たない(非サポート。A-7・A-24)
- **Metadata File を解決できなければ、Duplicate Metadata Flag によらず Metadata Mirror File を試す** (F-02)。
  Flag が 0 のとき Mirror File の割り付けは Metadata File と同じデータブロックを指すが、File Entry とその割り付けは
  それぞれ別に記録され、Metadata File の File Entry と一緒に保守される。
  そのため Metadata File の File Entry が壊れていても、Mirror File の File Entry から同じメタデータにたどり着ける
- **Metadata File を解決できれば、`resolve_metadata()` は Mirror File を読まない**。Metadata Partition の変換は Metadata File の列だけで作れるためである。
  Mirror File が Metadata File と揃っているかは、`-o ro` でないマウントで空き領域を読むときに確かめる（functional-design-udf-tree.md「FreeSpaceReader」）。
  ここで読まないのは、`-o ro` のマウントで Mirror File を読む I/O を増やさないためである

## MetadataPartition

**説明**: Metadata Partition の変換を担う。物理 LBA へ解決済みのエクステント列を
1 本だけ保持する。Metadata File 側と Metadata Mirror File 側のどちらを採るかは
構築時に `PartitionMapper::resolve_metadata()` が決め、採った側の列だけを渡す
(変換結果はどちらを採ったかに依らないため、本クラスは区別を持たない)。

**責務**: Metadata Partition 内の Logical Block Number を物理LBAへ変換する。

**インターフェース**:
```cpp
class MetadataPartition {
 public:
  struct PhysicalRun {
    std::uint64_t file_offset = 0;
    std::uint64_t length = 0;
    Lba physical_start = 0;
    ExtentKind kind = ExtentKind::kNotAllocated;

    friend bool operator==(const PhysicalRun&, const PhysicalRun&) = default;
  };

  explicit MetadataPartition(std::vector<PhysicalRun> runs) noexcept;

  [[nodiscard]] Result<Lba> to_physical(std::uint32_t logical_block_number) const;

  [[nodiscard]] std::vector<PhysicalExtent> recorded_extents() const;

 private:
  std::vector<PhysicalRun> runs_;
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `MetadataPartition`(コンストラクタ) | `public` | `runs`: 物理LBA解決済みの範囲列 | - | - |
| `to_physical` | `public` | `logical_block_number`: Metadata Partition 内の Logical Block Number | 対応する物理LBA | 範囲外・未記録・打ち切り済みの場合は`Error` |
| `recorded_extents` | `public` | なし | 記録済み（`kRecorded`）の範囲だけを、長さを論理ブロック単位へ切り上げた`PhysicalExtent`の列で返す | 失敗しない |
| `PhysicalRun::operator==` | `public`（既定の比較） | 2 つの範囲 | 4 つのフィールドがすべて等しければ`true`。`FreeSpaceReader`が Metadata File と Mirror File の範囲列を比べるのに使う | 失敗しない |

**フィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `runs_` | `private` | 構築時に受け取った、物理LBA解決済みの範囲列 |

**`PhysicalRun`のフィールド一覧**:

| フィールド | アクセス | 意味 |
|---|---|---|
| `file_offset` | `public` | Metadata File内のバイトオフセット |
| `length` | `public` | この範囲のバイト長 |
| `physical_start` | `public` | この範囲が始まる物理LBA |
| `kind` | `public` | このオフセット範囲のエクステント種別（記録済み・未記録・打ち切り済み等） |

**依存関係**: なし

**設計上の要点**:
- 採る側(Metadata File / Mirror File)を区別するフィールドを持たない。
  `to_physical()`の変換結果はどちらを採ったかに依らないため

## DiscLayout

**説明**: 媒体の種類と総ブロック数から、ディスク上の配置を計算する。位置と値の意味は [functional-design-disc-layout.md](functional-design-disc-layout.md) が定める。I/O を行わない。

**インターフェース**:
```cpp
struct DiscLayout {
  MediaType media = MediaType::kUnknown;
  std::uint64_t total_blocks = 0;
  std::uint16_t udf_revision = 0;
  std::uint32_t access_type = 0;
  Lba metadata_start = 0;
  Lba data_start = 0;
  std::uint32_t partition_blocks = 0;
  std::uint32_t space_bitmap_blocks = 0;
  std::uint32_t metadata_file_block = 0;
  std::uint32_t metadata_mirror_block = 0;
  std::uint32_t metadata_bitmap_block = 0;
  std::uint32_t metadata_bitmap_sbd_block = 0;
  std::uint32_t metadata_extent_block = 0;
  std::uint32_t metadata_extent_blocks = 0;
  std::vector<Lba> track_splits;
};

[[nodiscard]] Result<DiscLayout> compute_disc_layout(MediaType media, std::uint64_t total_blocks);
[[nodiscard]] std::uint32_t data_start_block_of(MediaType media, std::uint64_t total_blocks);
```

**フィールド一覧**:

| フィールド | 意味 |
|---|---|
| `media` / `total_blocks` | 入力の媒体の種類と総ブロック数 |
| `udf_revision` / `access_type` | UDF Revision と Access Type |
| `metadata_start` / `data_start` | メタデータの範囲とファイルデータの範囲の先頭の LBA |
| `partition_blocks` | Partition の長さ |
| `space_bitmap_blocks` | Unallocated Space Bitmap の大きさ（クラスタの倍数）。BD-R は 0 |
| `metadata_file_block` / `metadata_mirror_block` | Metadata File・Mirror の Extended File Entry の、Partition の中のブロック番号 |
| `metadata_bitmap_block` | Metadata Bitmap File の Extended File Entry。BD-R は`kUnspecifiedMetadataBitmapLocation` |
| `metadata_bitmap_sbd_block` | Metadata Bitmap の Space Bitmap Descriptor。BD-R は 0 |
| `metadata_extent_block` / `metadata_extent_blocks` | Metadata File の最初の領域の位置と大きさ |
| `track_splits` | `RESERVE TRACK`を発行する LBA の列。BD-RE は空 |

**メソッド一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `compute_disc_layout` | `public`（非メンバ関数） | `media`: 媒体の種類。`total_blocks`: 総ブロック数 | 配置 | BD-R / BD-RE でない、総ブロック数が 550,240 未満か 2^32 以上か 32 の倍数でなければ`kInvalidOption`。550,240 は、配置が収まり、BD-R の Track 3 と BD-RE のファイルデータの範囲が残る最小の値である |
| `data_start_block_of` | `public`（非メンバ関数） | `compute_disc_layout`と同じ | データの範囲の先頭の、partition の中のブロック番号（`data_start` − partition の開始位置）。`MetadataCommitter`が Metadata File をデータの範囲へ伸ばすときの探し始めに使う | 配置を計算できない大きさなら 0（partition の先頭から探す） |
| `invalid_layout` | `-`（匿名名前空間） | `detail`: 説明 | `kInvalidOption`の`Error` | 失敗しない |
| `round_down_to_cluster` / `round_up_to_cluster` | `-`（匿名名前空間） | `blocks`: ブロック数 | 32 の倍数へ切り下げ・切り上げた値 | 失敗しない |
| `partition_block_of` | `-`（匿名名前空間） | `lba`: LBA | Partition の中のブロック番号 | 失敗しない |
| `lay_out_bd_r` / `lay_out_bd_re` | `-`（匿名名前空間） | `layout`: 範囲を決めた配置 | なし（`void`）。媒体ごとの値を埋める | 失敗しない |

## format_image

**説明**: 配置から、論理フォーマットで記録するバイト列を組み立てる。I/O を行わない。記録する順に領域を返すので、記録の順序はここで決まる。

**インターフェース**:
```cpp
struct FormatRegion {
  Lba start = 0;
  std::vector<std::byte> data;
  bool sync_after = false;
};

struct FormatIdentity {
  Timestamp recording_time;
  std::uint32_t volume_set_time = 0;
  std::array<std::byte, kFormatRandomBytes> random{};
  JournalKey journal_key{};
};

[[nodiscard]] Result<FormatIdentity> make_format_identity(
    const std::filesystem::path& random_source = "/dev/urandom");
[[nodiscard]] std::vector<std::byte> make_volume_set_identifier(
    std::uint32_t time, std::span<const std::byte, kFormatRandomBytes> random);
[[nodiscard]] Result<std::vector<FormatRegion>> build_format_regions(
    const DiscLayout& layout, const FormatIdentity& identity);

// format_image.cpp の匿名名前空間
class RegionWriter {
 public:
  void open(Lba start, std::uint64_t blocks);
  void sync();
  void place(Lba lba, const std::vector<std::byte>& bytes);
  void place(Lba lba, const Result<std::vector<std::byte>>& written);
  [[nodiscard]] std::vector<std::byte> take(const Result<std::vector<std::byte>>& written);
  [[nodiscard]] Result<std::vector<FormatRegion>> finish();

 private:
  std::vector<FormatRegion> regions_;
  Result<void> status_;
};

class FormatImage {
 public:
  FormatImage(const DiscLayout& layout, const FormatIdentity& identity) noexcept;
  [[nodiscard]] Result<std::vector<FormatRegion>> build_bd_r();
  [[nodiscard]] Result<std::vector<FormatRegion>> build_bd_re();

 private:
  void place_volume_recognition();
  void place_head();
  void place_tail();
  void place_anchor(Lba lba);
  void place_volume_descriptors(Lba start);
  void place_primary(Lba lba);
  void place_partition(Lba lba);
  void fill_partition_header(PartitionDescriptor& partition) const;
  void place_logical_volume(Lba lba);
  void place_unallocated_space(Lba lba);
  static void add_free_extent(UnallocatedSpaceDescriptor& space, Lba first, Lba end);
  void place_implementation_use(Lba lba);
  [[nodiscard]] std::uint32_t free_blocks_in_partition() const noexcept;
  [[nodiscard]] std::vector<std::uint32_t> free_space_table() const;
  [[nodiscard]] std::string logical_volume_identifier() const;
  void place_integrity();
  [[nodiscard]] ExtendedFileEntry system_entry(std::uint32_t block, std::uint8_t file_type,
                                               std::uint32_t extent_block,
                                               std::uint32_t information_bytes) const;
  void fill_common(ExtendedFileEntry& entry, std::uint8_t file_type) const;
  void place_metadata_file(std::uint32_t block, std::uint8_t file_type);
  [[nodiscard]] ExtendedFileEntry metadata_entry(std::uint32_t block,
                                                 std::uint8_t file_type) const;
  void place_metadata_entries();
  [[nodiscard]] std::size_t metadata_bitmap_bytes() const noexcept;
  void place_metadata_bitmap_entry();
  void place_metadata_bitmap();
  void place_space_bitmap();
  void place_file_set_and_root();

  const DiscLayout& layout_;
  const FormatIdentity& identity_;
  RegionWriter regions_;
};
```

**フィールド一覧**:

| フィールド | 意味 |
|---|---|
| `FormatRegion::start` / `data` | 記録する先頭の LBA とバイト列（論理ブロックの倍数） |
| `FormatRegion::sync_after` | 記録の後に`SYNCHRONIZE CACHE`を発行するか |
| `FormatIdentity::recording_time` | 各 descriptor の記録日時 |
| `FormatIdentity::volume_set_time` | ボリューム集合識別子の先頭と Logical Volume Identifier に使う 32 ビットの日時 |
| `FormatIdentity::random` | ボリューム集合識別子の乱数 |
| `FormatIdentity::journal_key` | ホスト側ジャーナルの識別鍵（functional-design-journal.md「識別鍵」）。Metadata File と Mirror の Extended File Entry に入れる |
| `RegionWriter::regions_` / `status_` | 組み立てた領域と、覚えた失敗 |
| `FormatImage::layout_` / `identity_` / `regions_` | 配置、識別の値、組み立て先 |

**メソッド一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `make_format_identity` | `public`（非メンバ関数） | `random_source`: 乱数を読むファイル | 現在の日時（UTC）と`random_source`の乱数（ボリューム集合識別子の分に続けて、識別鍵の 16 バイト） | 乱数を読めなければ`kDeviceIo` |
| `make_volume_set_identifier` | `public`（非メンバ関数） | `time`: 32 ビットの日時。`random`: 乱数 | 128 バイトの dstring | 失敗しない |
| `build_format_regions` | `public`（非メンバ関数） | `layout`: 配置。`identity`: 識別の値 | 記録する順の領域 | descriptor を書き出せなければその`Error` |
| `append_hex` | `-`（匿名名前空間） | `text`: 積み先。`bytes`: バイト列 | なし（`void`）。16 進の小文字で積む | 失敗しない |
| `append_time_hex` | `-`（匿名名前空間） | `text`: 積み先。`time`: 32 ビットの日時 | なし（`void`）。16 進の小文字 8 文字で積む | 失敗しない |
| `entity_of` / `implementation_entity` / `revision_entity` / `udf_entity` | `-`（匿名名前空間） | `name`: 識別子。`revision`: UDF Revision | 識別子と、それぞれの形の Suffix を持つ`EntityId` | 失敗しない |
| `tag_at` | `-`（匿名名前空間） | `location`: Tag Location | Serial Number 0 の`DescriptorTag` | 失敗しない |
| `bytes_of_blocks` / `lba_of_block` | `-`（匿名名前空間） | ブロック数、Partition の中のブロック番号 | バイト数、LBA | 失敗しない |
| `RegionWriter::open` / `sync` | `-`（匿名名前空間） | `start`/`blocks`: 新しい領域の位置と大きさ | なし（`void`）。ゼロで埋めた領域を足す。`sync`は最後の領域の`sync_after`を立てる | 失敗しない |
| `RegionWriter::place` | `-`（匿名名前空間） | `lba`: 位置。`bytes`/`written`: 置く内容 | なし（`void`）。最後の領域へ写す | `written`の失敗を覚える |
| `RegionWriter::take` | `-`（匿名名前空間） | `written`: 書き出しの結果 | 値。失敗なら空 | 失敗を覚える |
| `RegionWriter::finish` | `-`（匿名名前空間） | なし | 領域の列 | 覚えた失敗 |
| `FormatImage::build_bd_r` / `build_bd_re` | `-`（匿名名前空間） | なし | 媒体ごとの順の領域 | 覚えた失敗 |
| `FormatImage`の`place_`で始まるメンバ関数 | `private` | `lba`/`start`/`block`: 位置 | なし（`void`）。名前の構造を書き出して領域へ置く | 失敗を覚える |
| `FormatImage::fill_partition_header` | `private` | `partition`: 埋める先 | なし（`void`）。BD-RE なら Unallocated Space Bitmap の`short_ad`を Partition Header Descriptor に入れる | 失敗しない |
| `FormatImage::add_free_extent` | `private static` | `space`: 積み先。`first`/`end`: 範囲 | なし（`void`） | 失敗しない |
| `FormatImage::free_blocks_in_partition` | `private` | なし | BD-RE の Unallocated Space Bitmap の空き | 失敗しない |
| `FormatImage::free_space_table` | `private` | なし | LVID の Free Space Table。BD-R は 2 つとも FFFFFFFFh。BD-RE は`free_blocks_in_partition()`の値と Metadata Partition の空き | 失敗しない |
| `FormatImage::logical_volume_identifier` | `private` | なし | Logical Volume Identifier の文字列 | 失敗しない |
| `FormatImage::system_entry` | `private` | `block`: 位置。`file_type`: File Type。`extent_block`/`information_bytes`: 指す先 | `short_ad`を 1 つ持つ`ExtendedFileEntry` | 失敗しない |
| `FormatImage::metadata_entry` | `private` | `block`: 位置。`file_type`: Metadata File か Mirror の File Type | Metadata Partition の中身の領域を指す`system_entry()`に、識別鍵の Extended Attribute（`journal_key_space()`）を Extended Attributes 欄に入れたもの | 失敗しない |
| `FormatImage::fill_common` | `private` | `entry`: 埋める先。`file_type`: File Type | なし（`void`）。ICB Tag、uid、gid、日時、Implementation Identifier | 失敗しない |
| `FormatImage::metadata_bitmap_bytes` | `private` | なし | Metadata Bitmap のビットマップの大きさ | 失敗しない |

**設計上の要点**:
- 書き出しの`Result`は`RegionWriter`が受けて失敗を覚える。入力が固定で失敗しない descriptor に、到達できない分岐を作らないためである
- `make_format_identity`を分けて日時と乱数を外から渡せるようにし、テストで値を固定する。識別鍵も同じ乱数のファイルから読む

## journal_key（`journal_key.hpp`）

**説明**: ホスト側ジャーナルの識別鍵（functional-design-journal.md「識別鍵」）を作り、Extended Attribute のバイト列にし、Extended Attributes Space から探し、ディスクの File Entry から読む。形式は functional-design-journal-format.md「識別鍵の Extended Attribute」が定める。

**インターフェース**:
```cpp
// common/types.hpp（ファイルシステムレイヤーの journal_format も使うため共通基盤に置く）
inline constexpr std::size_t kJournalKeyBytes = 16;
using JournalKey = std::array<std::byte, kJournalKeyBytes>;

// journal_key.hpp
[[nodiscard]] Result<JournalKey> make_journal_key(FileCalls& calls);
[[nodiscard]] std::vector<std::byte> journal_key_space(const JournalKey& key);
[[nodiscard]] Result<std::vector<std::byte>> with_journal_key(std::span<const std::byte> space,
                                                              const JournalKey& key);
[[nodiscard]] Result<std::optional<JournalKey>> find_journal_key(std::span<const std::byte> space);
struct MetadataEntries {
  Lba partition_start = 0;             // Physical Partition の先頭
  std::uint32_t file_block = 0;        // Metadata File の File Entry
  std::uint32_t mirror_block = 0;      // Metadata Mirror File の File Entry
  PartitionRef physical_reference = 0;
  PartitionRef metadata_reference = 0;
};

[[nodiscard]] std::optional<MetadataEntries> metadata_entries_of(const VolumeLayout& layout);
[[nodiscard]] Result<std::optional<JournalKey>> read_journal_key(DeviceSession& session,
                                                                 const MetadataEntries& entries,
                                                                 bool is_using_mirror);
[[nodiscard]] std::string journal_key_name(const JournalKey& key);
```

**非メンバ関数一覧**:

| 関数 | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `make_journal_key` | `public` | `calls`: 乱数を取るシーム | `calls.get_random()`で取った 16 バイト | 16 バイトを取れなければ`kHostIo` |
| `journal_key_space` | `public` | `key`: 識別鍵 | 識別鍵の Extended Attribute だけを持つ Extended Attributes Space（`new_xattr_spaces()`の embedded の側） | 失敗しない |
| `with_journal_key` | `public` | `space`: 今の File Entry の Extended Attributes Space。`key`: 識別鍵 | 識別鍵の Extended Attribute を足した（あれば置き換えた）Extended Attributes Space（`with_xattr()`。File Entry に置く空間だけを使う） | `with_xattr()`の`Error` |
| `find_journal_key` | `public` | `space`: Extended Attributes Space | 名前`journal-key`の rurifs の Implementation Use Extended Attribute の識別鍵。無ければ値なし | 空間を解けない、値が 17 バイトでない、版が 1 でなければ`kUnsupportedFormat` |
| `metadata_entries_of` | `public` | `layout`: 受け入れたボリューム | Partition Map から求めた、Metadata File と Mirror の File Entry の位置と、partition の参照番号。LVID や Bitmap を読めなくても求まる | Metadata Partition か、それを置く Physical Partition が無ければ値なし |
| `read_journal_key` | `public` | `session`: 読むためのセッション。`entries`: `metadata_entries_of()`の値。`is_using_mirror`: Mirror を正とするか | 正とする側の Extended File Entry を読み、Extended Attributes 欄から`find_journal_key()`で探した識別鍵 | 読めない・解けなければその`Error`。Extended File Entry でなければ`kUnsupportedFormat`（呼び出し側はジャーナルを使わない動作で続ける） |
| `journal_key_name` | `public` | `key`: 識別鍵 | 小文字の 16 進 32 文字（ジャーナルのディレクトリの名前） | 失敗しない |
| `kJournalKeyName` / `kJournalKeyVersion` | `-`（匿名名前空間） | - | `journal-key` と 1 | - |

**依存関係**: `xattr_space`（`encode_xattr_attribute()`・`with_xattr()`・`new_xattr_spaces()`） / `ExtendedAttributeParser` / `DeviceSession` / `FileCalls` / `VolumeLayout`

**設計上の要点**:
- 識別鍵は rurifs の xattr と同じ形の Extended Attribute にする。名前で区別でき、読み書きの部品を新しく持たずに済むためである。Metadata File は利用者に見えないので、xattr として公開されない
- 版を知らない識別鍵は`kUnsupportedFormat`にし、呼び出し側はジャーナルを使わない動作で続ける（functional-design-journal.md「識別鍵を扱えないとき」）

## LogicalFormatter

**説明**: 配置を計算し、組み立てたバイト列をディスクへ記録する。手順は [functional-design-disc-layout.md](functional-design-disc-layout.md)「論理フォーマットの手順」のとおりで、順序は`build_format_regions()`が返す列で決まる。媒体で分岐しない。

**インターフェース**:
```cpp
class LogicalFormatter {
 public:
  [[nodiscard]] static Result<void> format(DeviceSession& session, MediaType media,
                                           const FormatIdentity& identity);
};
```

**メソッド一覧**:

| メソッド | アクセス | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|---|
| `format` | `public static` | `session`: デバイスセッション。`media`: 媒体の種類。`identity`: 識別の値 | なし（`Result<void>`）。READ CAPACITY、配置の計算、組み立て、転送の単位の決定の後に記録を始める | 最初の失敗で止めて返す。計算と組み立ての失敗、1 クラスタを転送できないドライブ（`kUnsupportedDevice`）では何も記録しない |
| `write_region` | `-`（匿名名前空間） | `session`: デバイスセッション。`region`: 領域。`chunk_bytes`: 転送の単位（クラスタの倍数） | なし（`Result<void>`）。`chunk_bytes`ごとに`write12()`、`sync_after`なら`synchronize_cache()` | コマンドの失敗。前に書いた領域が失われたと分かったときの`synchronize_cache()`の失敗も含む（書き直さず、論理フォーマットの失敗にする） |

**フィールド一覧**: なし

**依存関係**: `DeviceSession` / `compute_disc_layout` / `build_format_regions` / `TransferUnit`

## classify_format (F-04) / classify_write_support

**説明**: 走査そのものは変えず、走査を終えた`VolumeLayout`と識別済みの
`MediaInfo`だけを見て「読めない理由」を1つに決める。理由が決まれば、上位は
File Set の読み出しとツリー構築を行わずに済ませられる。

**責務**: 走査を終えた `VolumeLayout` と識別済みの `MediaInfo` だけを見て、
「読めない理由」を 1 つに決める。

```cpp
enum class FormatSupport : std::uint8_t {
    kSupported,            // 読み出せる
    kUnsupportedMedia,     // Blu-ray 以外の媒体（is_unsupported_media()。F-04）
    kBlankMedium,          // 記録が 1 つも無い媒体 (F-04)
    kNotUdf,               // VRS に NSR02 / NSR03 が無い
    kNoAnchor,             // AVDP が 1 つも見つからない
    kForeignDomain,        // LVD の Domain Identifier が OSTA UDF ではない
    kVirtualPartition,     // Virtual Partition Map を含む (A-7 により対象外)
    kSparablePartition,    // Sparable Partition Map を含む (A-24 により対象外)
    kNoMetadataPartition,  // Metadata Partition Map を持たない (F-04)
};

[[nodiscard]] std::string_view to_string(FormatSupport support) noexcept;

// I/O もログ出力も行わない純粋な関数。
[[nodiscard]] FormatSupport classify_format(const VolumeLayout& layout, const MediaInfo& media);
```

**非メンバ関数一覧**:

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `classify_format` | `layout`: 走査結果。`media`: 識別済みの媒体情報（対応外の媒体とブランクの判定に使う） | 該当する理由（判定は宣言順に上から行い最初に該当したものを返す）。いずれにも該当しなければ`kSupported` | 失敗しない（`FormatSupport`は値であり`Result`には載せない） |
| `to_string(FormatSupport)` | 変換したい列挙値 | 空でないASCII文字列 | 失敗しない |
| `is_nsr`（匿名名前空間） | `entry`: VRS の 1 項目 | 識別子が`NSR02`か`NSR03`（ECMA-167 のボリューム構造を宣言する）なら`true` | 失敗しない |
| `has_partition_kind`（匿名名前空間） | `partitions`: partition の一覧。`kind`: 探す種別 | `kind`の partition が 1 つでもあれば`true` | 失敗しない |

**設計上の要点**:
- **判定はエラーではなく値である**。媒体が壊れているのではなく対応範囲の外にあるだけなので
  `Result` には載せない。判定を使うのは呼び出し側（`rurifs-dump` は `format_support` に出し、
  マウント処理は理由を `kUnsupportedFormat` の `detail` にしてマウントを失敗させる）であり、
  同じ判定を 2 か所で書かないためにここへ集約する
- **判定は列挙の宣言順に上から行い、最初に該当したものを返す**。対応外の媒体とブランクを先に見るのは、
  どちらも VRS も AVDP も読まず、後段で見ると理由が「AVDP が無い」に化けるためである。対応外の媒体はブランクより先に見る
- `kVirtualPartition` は F-03 の UDF Bridge とは別物である。ISO9660 が併記された BD-ROM は
  `kSupported` になりうる。ここで弾くのは Virtual Partition Map (A-7) を含む媒体だけである
- `kSparablePartition` は Sparable Partition Map (A-24) を含む媒体である。BD は規格上これを記録しないため、
  検出したときは対応範囲外として `kVirtualPartition` と同じくマウントを失敗させる
- **走査そのものは変えない**。`VolumeProbe::probe()` が失敗したときに判定するかどうかは呼び出し側が決める
  （`rurifs-dump` は [functional-design-dump.md](functional-design-dump.md) の `classify_partial()`）。
  本当の理由は `ParseFailureLog` の記録に残る (F-11)。マウント処理は `classify_format()` を呼ばず、
  `probe()` の `Error` をそのまま返す

**`classify_write_support`**: `-o ro` でないマウントで、`classify_format()` が `kSupported` を返したボリュームに
rurifs が記録できるかを、1 つの理由に決める。`classify_format()` と同じく I/O もログ出力も行わない。
マウント処理がこの値で、読み書きできるマウントにするかを決める（[functional-design-fuse.md](functional-design-fuse.md)「MountLifecycle」の「読み書きできるマウント」）。

```cpp
enum class WriteSupport : std::uint8_t {
    kWritable,                  // 記録できる
    kFinalizedDisc,             // Finalize された BD-R
    kUnsupportedWriteMedium,    // BD-RE でも、POW でフォーマットした BD-R でもない
    kDriveCannotWrite,          // ドライブが今のディスクへ書けない（BD Write Feature が Current でない）
    kWriteProtected,            // LVD か File Set Descriptor (FSD) の Domain Flags に Hard / Soft Write-Protect
    kIntegrityNotClosed,        // LVID が無いか、Close でなく、rurifs が Open にしたものでもない
    kNewerWriteRevision,        // LVID の Minimum UDF Write Revision が、BD-RE は 2.50、BD-R は 2.60 を超える
    kIntegrityNotUpdatable,     // LVID の Number of Partitions が partition map の数より少ないか、Implementation Use が 46 バイトより短い
    kNotOverwritable,           // Access Type が、BD-RE は 4 (overwritable)、BD-R は 0 (pseudo-overwritable) でない partition がある
    kNoUnallocatedSpaceBitmap,  // Physical Partition に Unallocated Space Bitmap が無いか、Unallocated Space Table がある
    kNoMetadataBitmap,          // Metadata Partition に Metadata Bitmap File が無い
    kUnmaintainedSpaceStructure, // BD-R に Unallocated Space Bitmap・Unallocated Space Table・Metadata Bitmap File がある
    kDuplicatedMetadata,        // Metadata Partition Map の Duplicate Metadata Flag が立っている
    kUniqueIdMapping,           // System Stream Directory に Unique ID Mapping Data Stream がある
    kNamedStreams,              // Named Stream を持つファイル・ディレクトリがある
};

// ツリーを読んで分かる、記録できるかの判定の材料
struct TreeWriteFacts {
    bool has_unique_id_mapping = false;
    bool has_named_streams = false;
    bool is_using_mirror = false;  // Metadata File を読めず Mirror File へ切り替えた。classify_write_support() は見ず、check_writable() が切り替えの記録を除くのに使う
};

[[nodiscard]] bool is_left_open_by_rurifs(const LvidState& integrity) noexcept;
[[nodiscard]] std::string_view to_string(WriteSupport support) noexcept;

[[nodiscard]] WriteSupport classify_write_support(const VolumeLayout& layout, const MediaInfo& media,
                                                  const EntityId& file_set_domain,
                                                  const TreeWriteFacts& tree,
                                                  const WriteFeatures& drive);
```

| 関数 | 引数の意味 | 戻り値の意味 | 失敗時 |
|---|---|---|---|
| `classify_write_support` | `layout`: `classify_format()`が`kSupported`を返したボリューム。`media`: 媒体情報。`file_set_domain`: FSD の Domain Identifier（`FileSetInfo::domain_id`）。`tree`: ツリーを読んで分かった材料。`drive`: ドライブに問い合わせた`WriteFeatures`（`can_write`だけを見る） | 宣言順に判定し、最初に当たった理由。どれにも当たらなければ`kWritable` | 失敗しない |
| `to_string(WriteSupport)` | 変換したい列挙値 | 空でない ASCII 文字列。列挙にない値は`unknown` | 失敗しない |
| `is_write_protected`（匿名名前空間） | `domain`: Domain Identifier | Identifier Suffix の 3 バイト目（Domain Flags）の bit 0（Hard Write-Protect）か bit 1（Soft Write-Protect）が立っていれば`true` | 失敗しない |
| `is_integrity_updatable`（匿名名前空間） | `integrity`: LVID の状態。`partition_count`: partition の数 | LVID の partition の数が`partition_count`以上で、Implementation Use があれば`true` | 失敗しない |
| `classify_write_medium`（匿名名前空間） | `media`: 媒体情報。`drive`: ドライブに問い合わせた`WriteFeatures` | 媒体とドライブの条件を宣言順（`kFinalizedDisc`・`kUnsupportedWriteMedium`・`kDriveCannotWrite`）に判定し、最初に当たった理由。どれにも当たらなければ`kWritable` | 失敗しない |
| `classify_rewritable_partitions`（匿名名前空間） | `partitions`: partition の一覧 | BD-RE の partition の条件を宣言順（`kNotOverwritable`・`kNoUnallocatedSpaceBitmap`・`kNoMetadataBitmap`）に判定し、最初に当たった理由。どれにも当たらなければ`kWritable` | 失敗しない |
| `classify_write_once_partitions`（匿名名前空間） | `partitions`: partition の一覧 | BD-R の partition の条件を`kNotOverwritable`・`kUnmaintainedSpaceStructure`の順に判定し、最初に当たった理由。どれにも当たらなければ`kWritable` | 失敗しない |
| `has_space_structure`（匿名名前空間） | `entry`: partition 1 件 | Unallocated Space Bitmap・Unallocated Space Table・Metadata Bitmap File のどれかを持てば`true` | 失敗しない |
| `has_space_bitmap_only`（匿名名前空間） | `entry`: partition 1 件 | Physical Partition でないか、Unallocated Space Bitmap を持ち Unallocated Space Table を持たなければ`true` | 失敗しない |
| `has_duplicated_metadata`（匿名名前空間） | `entry`: partition 1 件 | Metadata Partition で、Duplicate Metadata Flag が立っていれば`true` | 失敗しない |
| `is_left_open_by_rurifs` | `integrity`: LVID の要約 | Integrity Type が Close でなく、Implementation Identifier が rurifs のものなら`true`（`DirectoryTreeBuilder`も使う） | 失敗しない |
| `is_rurifs`（匿名名前空間） | `id`: Entity Identifier | 識別子のバイト列が`kRurifsImplementationIdentifier`（`*rurifs`。残りはゼロ）と同じなら`true` | 失敗しない |
| `is_integrity_usable`（匿名名前空間） | `integrity`: LVID の要約 | Integrity Type が Close か、Open で Implementation Identifier が rurifs のもの（`*rurifs`）なら`true` | 失敗しない（LVID が無ければ`false`） |
| `has_metadata_bitmap`（匿名名前空間） | `entry`: partition 1 件 | Metadata Partition でないか、`metadata_payload`に Metadata Bitmap File の位置があれば`true` | 失敗しない |

**設計上の要点**:
- 判定の内容は媒体ごとの UDF の要件と、rurifs が更新する構造に合わせる。BD-RE の Access Type は 4 で、
  Unallocated Space Bitmap を記録して Unallocated Space Table を記録しない（UDF 2.50 と 2.60 で同じ）。
  Metadata Partition Map を記録するときは Metadata Bitmap File も記録して保つ。rurifs は空き領域をこの 2 つで管理する
- Disc Status が Finalized の BD-R は記録できないとし、ほかの条件より先に見る。Finalize された BD-R では POW 機能と BD Write Feature も Current でなくなりうるので、後に見ると、
  Finalize が理由だと分からないためである。BD-RE では見ない。フォーマットした BD-RE の Disc Status は、記録できるディスクでも Finalized である
- BD-R の POW の Access Type は 0 で、Unallocated Space Bitmap・Unallocated Space Table・Metadata Bitmap File を記録しない。
- Minimum UDF Write Revision の上限は、rurifs が記録する構造の版（BD-RE は UDF 2.50、BD-R は UDF 2.60）である
  （[functional-design-disc-layout.md](functional-design-disc-layout.md)）
- 作ったソフトでは分けない。ほかのソフトが作った BD-RE と BD-R も、上の構造を持っていれば記録できる
- LVID が Open のディスクと、Unique ID Mapping Data Stream・Named Stream を持つディスクの扱いの理由は、
  [functional-design-fuse.md](functional-design-fuse.md)「MountLifecycle」の「読み書きできるマウント」が持つ
